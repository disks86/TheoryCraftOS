/*
 * TheoryCraftOS - a minimal UEFI x86_64 operating system.
 * Copyright (C) 2026 Christopher Schaefer
 *
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU Affero General Public License as published
 * by the Free Software Foundation, either version 3 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU Affero General Public License for more details.
 *
 * You should have received a copy of the GNU Affero General Public License
 * along with this program.  If not, see <https://www.gnu.org/licenses/>.
 */

#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraNvdec.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraOpcodes.hpp"
#include "Utility/CacheLine.hpp"

namespace hardware::nv_tegra {

namespace {

namespace M = nvdec_method;
namespace F = nvdec_field;

constexpr uint64_t kSliceStep = 64 * 1024;    // the slice-data buffer grows in these steps
constexpr uint64_t kOffsetStep = 4096;
constexpr uint64_t kMaxSetupBytes = 64 * 1024;   // (the default 4096 holds every picture structure of nvdec_drv.h; VIC 3.0's ConfigStruct is 9152)
constexpr uint64_t kStatusBytes = 256;        // nvdec_status_s (56 bytes), rounded to the method alignment

uint64_t round_up(uint64_t value, uint64_t step) { return (value + step - 1) / step * step; }

// The zones of the Tegra DRM buffers (9.1): below 4 GiB where host1x fetches gathers with 32-bit addresses (HW01-05) or the DMA mask is 32 bits.
driver::DmaZone buffer_zone(const NvTegraSocInfo& soc) {
  return soc.dma_bits <= 32 || !soc.wide() ? driver::DmaZone::Below4G : driver::DmaZone::Anywhere;
}
driver::DmaZone gather_zone(const NvTegraSocInfo& soc) { return soc.wide() ? driver::DmaZone::Anywhere : driver::DmaZone::Below4G; }

}  // namespace

bool video_put(ByteView structure, const NvTegraVideoField& field, uint32_t value) {
  if (field.width != 0) {
    if (field.width < 32 && (value >> field.width) != 0) [[unlikely]] return false;
    const uint32_t span = (uint32_t{field.shift} + field.width + 7) / 8;
    ByteView bytes;
    if (!structure.try_subview(field.offset, span, &bytes)) [[unlikely]] return false;
    // Bit b of the field is bit (shift + b) of the little-endian bytes from `offset` on.
    for (uint32_t b = 0; b < field.width; ++b) {
      const uint32_t at = field.shift + b;
      const uint8_t mask = static_cast<uint8_t>(1u << (at % 8));
      const uint8_t bit = static_cast<uint8_t>(0u - ((value >> b) & 1u)) & mask;
      bytes[at / 8] = static_cast<uint8_t>((bytes[at / 8] & ~mask) | bit);
    }
    return true;
  }
  if (field.bytes != 1 && field.bytes != 2 && field.bytes != 4) [[unlikely]] return false;
  if (field.bytes < 4 && (value >> (field.bytes * 8)) != 0) [[unlikely]] return false;
  ByteView bytes;
  if (!structure.try_subview(field.offset, field.bytes, &bytes)) [[unlikely]] return false;
  for (uint32_t i = 0; i < field.bytes; ++i) bytes[i] = static_cast<uint8_t>(value >> (8 * i));
  return true;
}

bool video_put_bytes(ByteView structure, const NvTegraVideoField& field, ConstByteView bytes) {
  if (field.width != 0 || bytes.size() != field.bytes) [[unlikely]] return false;
  ByteView target;
  if (!structure.try_subview(field.offset, field.bytes, &target)) [[unlikely]] return false;
  return target.copy_from(bytes);
}

Optional<uint32_t> video_get(ConstByteView structure, const NvTegraVideoField& field) {
  if (field.width != 0) {
    const uint32_t span = (uint32_t{field.shift} + field.width + 7) / 8;
    ConstByteView bytes;
    if (!structure.try_subview(field.offset, span, &bytes)) [[unlikely]] return {};
    uint32_t value = 0;
    for (uint32_t b = 0; b < field.width; ++b) {
      const uint32_t at = field.shift + b;
      value |= static_cast<uint32_t>((bytes[at / 8] >> (at % 8)) & 1u) << b;
    }
    return value;
  }
  if (field.bytes != 1 && field.bytes != 2 && field.bytes != 4) [[unlikely]] return {};
  ConstByteView bytes;
  if (!structure.try_subview(field.offset, field.bytes, &bytes)) [[unlikely]] return {};
  uint32_t value = 0;
  for (uint32_t i = 0; i < field.bytes; ++i) value |= static_cast<uint32_t>(bytes[i]) << (8 * i);
  return value;
}

const char* nvdec_error_name(uint32_t value) {
  for (const NvTegraNvdecErrorName& e : kNvdecErrors) {
    if (e.value == value) return e.name;
  }
  return nullptr;
}

Optional<NvTegraNvdecSurface> nvdec_surface(uint32_t mb_width, uint32_t mb_height) {
  if (mb_width == 0 || mb_height == 0 || mb_width > kNvdecMaxMbWidth || mb_height > kNvdecMaxMbHeight) [[unlikely]] return {};
  NvTegraNvdecSurface s;
  s.pitch = static_cast<uint32_t>(round_up(uint64_t{mb_width} * 16, kNvdecAlignment));
  s.rows = mb_height * 16;
  s.chroma_offset = uint64_t{s.pitch} * s.rows;   // a multiple of 256: the chroma plane is aligned for its method
  s.bytes = s.chroma_offset + s.chroma_offset / 2;
  return s;
}

Optional<uint32_t> nvdec_address(uint64_t address) {
  if ((address & (kNvdecAlignment - 1)) != 0 || (address >> 40) != 0) [[unlikely]] return {};
  return static_cast<uint32_t>(address >> 8);
}

uint32_t nvdec_program(ArrayView<const NvTegraNvdecMethod> methods, uint32_t syncpoint, const NvTegraHost1xLayout& layout, ArrayView<uint32_t> out) {
  if (methods.size() > kNvdecMaxMethods) [[unlikely]] return 0;
  const uint64_t words = methods.size() * kNvdecWordsPerMethod + 2;
  if (out.size() < words) [[unlikely]] return 0;
  uint32_t n = 0;
  for (const NvTegraNvdecMethod& m : methods) {
    out[n++] = op::incr(kNvdecMethodOffsetWord, 2);
    out[n++] = m.method >> 2;
    out[n++] = m.value;
  }
  out[n++] = op::nonincr(host_method::kIncrSyncpt, 1);
  out[n++] = op::incr_syncpt(syncpoint, syncpt_cond::kOpDone, layout.incr_cond_shift, layout.incr_index_mask);
  return n;
}

uint32_t nvdec_control_params(uint32_t codec_type) {
  return (codec_type << F::kSetControlParamsCodecTypeShift) | (1u << F::kSetControlParamsGptimerOnShift) | (1u << F::kSetControlParamsErrConcealOnShift) |
         (0u << F::kSetControlParamsErrorFrmIdxShift);
}

Optional<NvTegraNvdecStatus> nvdec_read_status(ConstByteView status) {
  namespace L = nvdec_layout::nvdec_status_s;
  const Optional<uint32_t> good = video_get(status, L::mbs_correctly_decoded), bad = video_get(status, L::mbs_in_error),
                           cycles = video_get(status, L::cycle_count), error = video_get(status, L::error_status),
                           slice = video_get(status, L::slice_header_error_code);
  if (!good || !bad || !cycles || !error || !slice) [[unlikely]] return {};
  NvTegraNvdecStatus s;
  s.mbs_correctly_decoded = *good;
  s.mbs_in_error = *bad;
  s.cycle_count = *cycles;
  s.error_status = *error;
  s.slice_header_error_code = *slice;
  return s;
}

bool nvdec_mpeg2_picture_setup(const mpeg2::OffloadPicture& picture, const NvTegraNvdecSurface& surface, uint32_t stream_bytes, uint32_t slice_count,
                               ByteView out) {
  namespace L = nvdec_layout::nvdec_mpeg2_pic_s;
  if (out.size() < L::kSize || picture.seq == nullptr || picture.pic == nullptr) [[unlikely]] return false;
  const ByteView s = out.first(L::kSize);
  s.fill(0);   // the encryption parameters, the EOS bytes, the display parameters and the SSM block stay zero: clear content, no display output
  const mpeg2::SequenceHeader& seq = *picture.seq;
  const mpeg2::PictureHeader& pic = *picture.pic;
  const auto u = [](int v) { return static_cast<uint32_t>(v); };
  const auto b = [](bool v) { return static_cast<uint32_t>(v); };
  bool ok = true;
  ok &= video_put(s, L::stream_len, stream_bytes);
  ok &= video_put(s, L::slice_count, slice_count);
  ok &= video_put(s, L::FrameWidth, u(seq.horizontal_size));
  ok &= video_put(s, L::FrameHeight, u(seq.vertical_size));
  ok &= video_put(s, L::picture_structure, u(pic.structure));
  ok &= video_put(s, L::picture_coding_type, u(pic.type));
  ok &= video_put(s, L::intra_dc_precision, u(pic.intra_dc_precision));
  ok &= video_put(s, L::frame_pred_frame_dct, b(pic.frame_pred_frame_dct));
  ok &= video_put(s, L::concealment_motion_vectors, b(pic.concealment_motion_vectors));
  ok &= video_put(s, L::intra_vlc_format, b(pic.intra_vlc_format));
  ok &= video_put(s, L::tileFormat, 0);   // pitch linear
  ok &= video_put(s, L::gob_height, 0);
  const uint8_t f_code[4] = {static_cast<uint8_t>(pic.f_code[0][0]), static_cast<uint8_t>(pic.f_code[0][1]), static_cast<uint8_t>(pic.f_code[1][0]),
                             static_cast<uint8_t>(pic.f_code[1][1])};
  ok &= video_put_bytes(s, L::f_code, ConstByteView(f_code, 4));
  ok &= video_put(s, L::PicWidthInMbs, u(seq.mb_width));
  ok &= video_put(s, L::FrameHeightInMbs, u(seq.mb_height));
  ok &= video_put(s, L::pitch_luma, surface.pitch);
  ok &= video_put(s, L::pitch_chroma, surface.pitch);
  // The plane offsets inside the surfaces stay 0: each surface address is sent by its method, and a field picture is written into its frame.
  ok &= video_put(s, L::output_memory_layout, 0);
  ok &= video_put(s, L::alternate_scan, b(pic.alternate_scan));
  ok &= video_put(s, L::secondfield, b(picture.second_field));
  ok &= video_put(s, L::q_scale_type, b(pic.q_scale_type));
  ok &= video_put(s, L::top_field_first, b(pic.top_field_first));
  ok &= video_put(s, L::full_pel_fwd_vector, b(pic.full_pel[0]));
  ok &= video_put(s, L::full_pel_bwd_vector, b(pic.full_pel[1]));
  // The matrices by position (row * 8 + column), as the Tegra programs give the default ones (status file: the order of loaded matrices).
  ok &= video_put_bytes(s, L::quant_mat_8x8intra, ConstByteView(picture.intra_matrix, 64));
  ok &= video_put_bytes(s, L::quant_mat_8x8nonintra, ConstByteView(picture.non_intra_matrix, 64));
  return ok;
}

// --- the link

void NvTegraNvdecLink::shut_down() {
  kernel::ScopedMutex guard(mutex_);
  alive_ = false;
  for (NvTegraNvdecSession*& session : sessions_) {
    if (session == nullptr) continue;
    session->release_locked();
    session->open_ = false;
    session = nullptr;
  }
  session_count_ = 0;
}

// --- the session

const char* nvdec_session_error_name(NvTegraNvdecSession::Error error) {
  using E = NvTegraNvdecSession::Error;
  switch (error) {
    case E::None: return "none";
    case E::Closed: return "closed";
    case E::TooMany: return "too many sessions";
    case E::Power: return "engine power";
    case E::NoChannel: return "no channel";
    case E::NoSyncpoint: return "no syncpoint";
    case E::OutOfMemory: return "out of memory";
    case E::BadAddress: return "buffer address";
    case E::Submit: return "submit";
    case E::Timeout: return "timeout";
  }
  return "?";
}

NvTegraNvdecSession::Error NvTegraNvdecSession::open() {
  if (!link_) [[unlikely]] return Error::Closed;
  NvTegraNvdecLink& link = *link_;
  const NvTegraNvdecLink::Config& c = link.config_;
  kernel::ScopedMutex guard(link.mutex_);
  if (open_) return Error::None;
  if (!link.alive_ || c.host1x == nullptr || c.allocator == nullptr || !c.host1x->started()) [[unlikely]] return Error::Closed;
  NvTegraNvdecSession** free_slot = nullptr;
  for (NvTegraNvdecSession*& s : link.sessions_) {
    if (s == nullptr) {
      free_slot = &s;
      break;
    }
  }
  if (free_slot == nullptr) [[unlikely]] return Error::TooMany;
  if (c.client.engine != nullptr && c.client.engine->get() != 0) [[unlikely]] return Error::Power;
  powered_ = c.client.engine != nullptr;
  Error error = Error::None;
  channel_ = c.host1x->acquire_channel();
  if (channel_ == nullptr) [[unlikely]] {
    error = Error::NoChannel;
  } else {
    const Optional<uint32_t> id = c.host1x->allocate_syncpoint();
    if (!id) [[unlikely]] {
      error = Error::NoSyncpoint;
    } else {
      syncpoint_ = *id;
      has_syncpoint_ = true;
      if (c.setup_bytes == 0 || c.setup_bytes > kMaxSetupBytes) [[unlikely]] {
        error = Error::OutOfMemory;
      } else if (allocate_locked(setup_, round_up(c.setup_bytes, kNvdecAlignment), false) != Error::None || allocate_locked(status_, kStatusBytes, false) != Error::None ||
          allocate_locked(gather_, round_up(uint64_t{kNvdecProgramWords} * 4, kNvdecAlignment), true) != Error::None) [[unlikely]] {
        error = Error::OutOfMemory;
      }
    }
  }
  if (error != Error::None) [[unlikely]] {
    release_locked();
    return error;
  }
  *free_slot = this;
  ++link.session_count_;
  open_ = true;
  return Error::None;
}

void NvTegraNvdecSession::close() {
  if (!link_) return;
  NvTegraNvdecLink& link = *link_;
  kernel::ScopedMutex guard(link.mutex_);
  if (!open_) return;
  release_locked();
  for (NvTegraNvdecSession*& s : link.sessions_) {
    if (s == this) {
      s = nullptr;
      --link.session_count_;
    }
  }
  open_ = false;
}

void NvTegraNvdecSession::release_locked() {
  const NvTegraNvdecLink::Config& c = link_->config_;
  for (UniquePointer<NvTegraBuffer>& surface : surfaces_) surface.reset();
  for (UniquePointer<NvTegraBuffer>& b : buffers_) b.reset();
  setup_.reset();
  status_.reset();
  gather_.reset();
  slices_.reset();
  offsets_.reset();
  layout_ = NvTegraNvdecSurface();
  if (has_syncpoint_) c.host1x->free_syncpoint(syncpoint_);
  has_syncpoint_ = false;
  syncpoint_ = 0;
  if (channel_ != nullptr) c.host1x->release_channel(channel_);
  channel_ = nullptr;
  if (powered_) c.client.engine->put();
  powered_ = false;
}

NvTegraNvdecSession::Error NvTegraNvdecSession::allocate_locked(UniquePointer<NvTegraBuffer>& buffer, uint64_t bytes, bool gather) {
  const NvTegraNvdecLink::Config& c = link_->config_;
  const NvTegraSocInfo& soc = *c.host1x->soc();
  UniquePointer<NvTegraBuffer> made = UniquePointer<NvTegraBuffer>::make(*c.allocator);
  if (!made) [[unlikely]] return Error::OutOfMemory;
  // The gathers are fetched by host1x at their bus address (as the DRM's are); everything else is seen by the engine, in the shared domain when it is
  // attached there.
  NvTegraIovaSpace* shared = gather || !c.client.shared_domain ? nullptr : c.shared;
  if (!made->create(*c.allocator, bytes, gather ? gather_zone(soc) : buffer_zone(soc), 0, shared)) [[unlikely]] return Error::OutOfMemory;
  if (shared != nullptr && !made->in_shared_domain()) [[unlikely]] return Error::OutOfMemory;
  buffer = util::move(made);
  return Error::None;
}

UniquePointer<NvTegraBuffer> NvTegraNvdecSession::allocate(uint64_t bytes) {
  UniquePointer<NvTegraBuffer> buffer;
  if (!open_ || bytes == 0 || bytes > ~uint64_t{0} - kNvdecAlignment) [[unlikely]] return buffer;
  if (allocate_locked(buffer, round_up(bytes, kNvdecAlignment), false) != Error::None) [[unlikely]] buffer.reset();
  return buffer;
}

NvTegraBuffer* NvTegraNvdecSession::buffer(uint32_t index, uint64_t bytes) {
  if (!open_ || index >= kMaxBuffers || bytes == 0 || bytes > ~uint64_t{0} - kNvdecAlignment) [[unlikely]] return nullptr;
  UniquePointer<NvTegraBuffer>& b = buffers_[index];
  if (b && b->size() >= bytes) return b.get();
  b.reset();
  if (allocate_locked(b, round_up(bytes, kNvdecAlignment), false) != Error::None) [[unlikely]] {
    b.reset();
    return nullptr;
  }
  return b.get();
}

uint64_t NvTegraNvdecSession::address(const NvTegraBuffer& buffer) const { return buffer.device_address(link_->config_.client.shared_domain); }

bool NvTegraNvdecSession::is_open() {
  if (!link_) return false;
  kernel::ScopedMutex guard(link_->mutex_);
  return open_;
}

NvTegraNvdecSession::Use::Use(NvTegraNvdecSession& session) {
  if (!session.link_) return;
  mutex_ = &session.link_->mutex_;
  mutex_->lock();
  ok_ = session.link_->alive_ && session.open_;
}

NvTegraNvdecSession::Use::~Use() {
  if (mutex_ != nullptr) mutex_->unlock();
}

NvTegraNvdecSession::Error NvTegraNvdecSession::set_layout(const NvTegraNvdecSurface& layout) {
  if (!open_) [[unlikely]] return Error::Closed;
  if (layout == layout_) return Error::None;
  for (UniquePointer<NvTegraBuffer>& surface : surfaces_) surface.reset();
  layout_ = layout;
  return Error::None;
}

NvTegraBuffer* NvTegraNvdecSession::surface(uint32_t slot) {
  if (!open_ || slot >= kMaxSlots || layout_.bytes == 0) [[unlikely]] return nullptr;
  if (surfaces_[slot]) return surfaces_[slot].get();
  if (allocate_locked(surfaces_[slot], layout_.bytes, false) != Error::None) [[unlikely]] return nullptr;
  return surfaces_[slot].get();
}

NvTegraNvdecSession::Error NvTegraNvdecSession::grow(UniquePointer<NvTegraBuffer>& buffer, uint64_t bytes, uint64_t step) {
  if (buffer && buffer->size() >= bytes) {
    buffer->view().fill(0);
    return Error::None;
  }
  if (bytes > ~uint64_t{0} - step) [[unlikely]] return Error::OutOfMemory;
  buffer.reset();
  return allocate_locked(buffer, round_up(bytes, step), false);   // (created zeroed)
}

NvTegraNvdecSession::Error NvTegraNvdecSession::reserve(uint64_t bytes, uint32_t offsets) {
  if (!open_) [[unlikely]] return Error::Closed;
  if (bytes == 0 || offsets == 0) [[unlikely]] return Error::OutOfMemory;
  const Error e = grow(slices_, bytes, kSliceStep);
  if (e != Error::None) [[unlikely]] return e;
  return grow(offsets_, uint64_t{offsets} * 4, kOffsetStep);
}

NvTegraNvdecSession::Error NvTegraNvdecSession::run(ArrayView<const NvTegraNvdecMethod> methods, ArrayView<NvTegraBuffer* const> written,
                                                    NvTegraNvdecStatus* status) {
  if (!link_) [[unlikely]] return Error::Closed;
  const NvTegraNvdecLink::Config& c = link_->config_;
  if (!link_->alive_ || !open_) [[unlikely]] return Error::Closed;
  if (!has_syncpoint_) [[unlikely]] {   // (lost with a cancelled job, and not to be had again then)
    const Optional<uint32_t> id = c.host1x->allocate_syncpoint();
    if (!id) [[unlikely]] return Error::NoSyncpoint;
    syncpoint_ = *id;
    has_syncpoint_ = true;
  }
  if (methods.size() + 2 > kNvdecMaxMethods) [[unlikely]] return Error::Submit;
  const Optional<uint32_t> status_address = nvdec_address(address(*status_));
  if (!status_address) [[unlikely]] return Error::BadAddress;
  NvTegraNvdecMethod all[kNvdecMaxMethods];
  uint32_t n = 0;
  for (const NvTegraNvdecMethod& m : methods) all[n++] = m;
  if (c.status_method != 0) all[n++] = NvTegraNvdecMethod{c.status_method, *status_address};
  all[n++] = NvTegraNvdecMethod{M::kExecute, F::kExecuteAwakenEnable << F::kExecuteAwakenShift};
  ArrayView<uint32_t> words;
  if (!gather_->view().try_cast<uint32_t>(&words)) [[unlikely]] return Error::OutOfMemory;
  const uint32_t count = nvdec_program(ArrayView<const NvTegraNvdecMethod>(all, n), syncpoint_, host1x_layout(*c.host1x->soc()), words);
  if (count == 0) [[unlikely]] return Error::Submit;
  status_->view().fill(0);
  status_->clean();
  setup_->clean();
  gather_->clean();
  if (slices_) slices_->clean();
  if (offsets_) offsets_->clean();
  for (NvTegraBuffer* surface : written) surface->clean();   // (the CPU's zeroes or an earlier read; nothing dirty may be written back over the picture)

  NvTegraCommand command;
  command.kind = NvTegraCommandKind::Gather;
  command.words = count;
  command.address = gather_->bus();
  NvTegraJob job;
  job.engine_class = c.client.host1x_class;
  job.syncpoint = syncpoint_;
  job.increments = 1;
  job.commands = ArrayView<const NvTegraCommand>(&command, 1);
  job.serialize = true;
  job.stream_id = c.client.fallback_stream_id;
  job.engine_stream_id_offset = c.client.stream_id_offset;
  job.timeout_us = c.job_timeout_us;
  NvTegraJobHandle handle;
  if (channel_->submit(job, &handle) != NvTegraSubmitError::None) [[unlikely]] return Error::Submit;
  ++jobs_;
  // The channel's own timeout recovery ends a hung job: the wait gives it the job's timeout and a second more.
  if (channel_->wait(handle, c.job_timeout_us + 1'000'000, c.host1x->needs_pump()) != driver::FenceStatus::Done) [[unlikely]] {
    // The recovery cancelled the job and locked its syncpoint (10.3): it is freed, and the next job takes a new one. (A syncpoint that is not locked
    // still counts a job the channel holds: it is kept.)
    if (!c.host1x->syncpoints().locked(syncpoint_)) return Error::Timeout;
    c.host1x->free_syncpoint(syncpoint_);
    has_syncpoint_ = false;
    const Optional<uint32_t> id = c.host1x->allocate_syncpoint();
    if (id) {
      syncpoint_ = *id;
      has_syncpoint_ = true;
    }
    return Error::Timeout;
  }
  status_->invalidate();
  for (NvTegraBuffer* surface : written) surface->invalidate();
  const Optional<NvTegraNvdecStatus> s = nvdec_read_status(status_->view());
  if (!s) [[unlikely]] return Error::OutOfMemory;
  *status = *s;
  return Error::None;
}

}  // namespace hardware::nv_tegra
