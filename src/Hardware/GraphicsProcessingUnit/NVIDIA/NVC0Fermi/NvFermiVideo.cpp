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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiVideo.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiBlockLinear.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiFifo.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiPush.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiVideoSessions.hpp"

#if defined(NVF_VIDEO_CODEC)

namespace hardware::nv_fermi {

namespace mf = nv_memfifo;
using S = NvFermiStatus;

namespace {

constexpr uint64_t kPage = 4096;
constexpr uint64_t kVramAlign = 128 * 1024;   // the big page: every block may be mapped with it
constexpr uint64_t kFenceBytes = 4096;
constexpr uint8_t kHostSubchannel = kNvfSubcBsp;   // host methods (10.6: 0x0000-0x00ff) go on any subchannel

constexpr uint64_t round_up(uint64_t x, uint64_t a) { return (x + a - 1) & ~(a - 1); }

uint32_t load32(ConstByteView v, uint64_t at) {
  return uint32_t{v[at]} | uint32_t{v[at + 1]} << 8 | uint32_t{v[at + 2]} << 16 | uint32_t{v[at + 3]} << 24;
}

// The index of a codec's vuc family (Video.md 2: one file for MPEG-1 and MPEG-2).
uint32_t family(NvFermiVpCodec codec) {
  return codec == NvFermiVpCodec::Vc1 ? 1 : codec == NvFermiVpCodec::H264 ? 2 : 0;
}

// A host semaphore acquire (10.10: SEMAPHOREA-D, ACQ_GEQ with the switch): the channel waits until the word at `va` reaches `payload`.
uint32_t put_acquire(NvFermiPushMethod* out, uint64_t va, uint32_t payload) {
  out[0] = NvFermiPushMethod{0x0010, static_cast<uint32_t>(va >> 32) & 0xff, kHostSubchannel};
  out[1] = NvFermiPushMethod{0x0014, static_cast<uint32_t>(va), kHostSubchannel};
  out[2] = NvFermiPushMethod{0x0018, payload, kHostSubchannel};
  out[3] = NvFermiPushMethod{0x001c, kNvfSemaphoreAcquireGeq, kHostSubchannel};
  return 4;
}

}  // namespace

const char* nvf_vd_failure_name(NvFermiVdFailure failure) {
  static constexpr const char* kNames[] = {"none",          "detached",   "not open",    "bad argument",
                                           "out of memory", "gpu failed", "unsupported", "decode error"};
  const uint32_t index = static_cast<uint32_t>(failure);
  return index < sizeof(kNames) / sizeof(kNames[0]) ? kNames[index] : "?";
}

bool NvFermiVdShared::configure(uint64_t bar1_start, uint64_t bar1_bytes, uint64_t wait_us, uint32_t max_sessions) {
  if (max_sessions == 0 || max_sessions > kNvfVdMaxSessions || wait_us == 0 || (bar1_start % kPage) != 0 || (bar1_bytes % kPage) != 0 || bar1_bytes == 0) [[unlikely]] return false;
  // The BAR1 range is the open engines' (their CPU mappings are in it): not while one is open.
  for (const NvFermiVdEngine* e : open_) {
    if (e != nullptr) [[unlikely]] return false;
  }
  wait_us_ = wait_us;
  max_sessions_ = max_sessions;
  return bar1_.reset(bar1_start, bar1_bytes);
}

// ---- The engine of one session ----

bool NvFermiVdEngine::fail(NvFermiVdFailure failure) {
  failure_ = failure;
  return false;
}

bool NvFermiVdEngine::lose(NvFermiVdFailure failure) {
  lost_ = true;
  return fail(failure);
}

bool NvFermiVdEngine::allocate(uint64_t bytes, bool cpu, NvFermiVdArea& area) {
  NvFermiDevice& device = *shared_->device();
  const uint64_t rounded = round_up(bytes, kPage);
  mf::NvMemFifoVramRequest request;
  request.bytes = round_up(rounded, kVramAlign);
  request.page_bytes = kVramAlign;
  const Optional<mf::NvMemFifoVramBlock> block = device.allocate_vram(request);
  if (!block.has_value()) [[unlikely]] return false;
  area.block = block.value();
  area.allocated = true;
  area.bytes = rounded;
  NvFermiMapping mapping;
  mapping.bytes = rounded;
  mapping.aperture = mf::NvMemFifoAperture::Vram;
  mapping.physical = area.block.address;
  mapping.page_shift = 12;
  mapping.kind = kNvfVpKind;
  if (device.map_channel(channel_, mapping, &area.gpu, &area.va) != S::Ok) [[unlikely]] {
    release(area);
    return false;
  }
  area.gpu_mapped = true;
  // Every engine address is in 256-byte units (Kepler 3): a 4 KiB mapping start always is.
  if (!cpu) return true;
  const Optional<uint64_t> at = shared_->bar1().allocate(rounded, kPage);
  if (!at.has_value()) [[unlikely]] {
    release(area);
    return false;
  }
  area.bar1 = at.value();
  NvFermiMapping bar1 = mapping;
  bar1.va = area.bar1;
  if (device.map_bar1(bar1, &area.bar1_map) != S::Ok) [[unlikely]] {
    (void)shared_->bar1().release(area.bar1);
    area.bar1 = 0;
    release(area);
    return false;
  }
  area.bar1_mapped = true;
  area.cpu = shared_->window().bar1_view(area.bar1, rounded);
  if (area.cpu.size() != rounded) [[unlikely]] {
    release(area);
    return false;
  }
  area.cpu.fill(0);
  return true;
}

void NvFermiVdEngine::release(NvFermiVdArea& area) {
  NvFermiDevice* device = shared_->device();
  if (device != nullptr) {
    if (area.bar1_mapped) {
      (void)device->unmap_bar1(area.bar1, area.bytes, area.bar1_map);
      (void)shared_->bar1().release(area.bar1);
    }
    if (area.gpu_mapped && channel_live_) (void)device->unmap_channel(channel_, area.va, area.bytes, area.gpu);
    if (area.allocated) (void)device->release_vram(area.block.address);
  }
  area = NvFermiVdArea{};
}

bool NvFermiVdEngine::open(NvFermiVpCodec codec, uint32_t width, uint32_t height, uint32_t max_references, ConstByteView ucode,
                           uint32_t ucode_sizes) {
  close();
  kernel::ScopedMutex guard(shared_->lock());
  failure_ = NvFermiVdFailure::None;
  lost_ = false;
  NvFermiDevice* device = shared_->device();
  if (device == nullptr) [[unlikely]] return fail(NvFermiVdFailure::Detached);
  if (device->tier() != NvFermiTier::Driving || (device->engines_up().video & kNvfVdEnginesUp) != kNvfVdEnginesUp) [[unlikely]] {
    return fail(NvFermiVdFailure::Unsupported);
  }
  const NvFermiVideo generation = device->chip().video;
  if (nvf_vp_layout(generation, codec, width, height, max_references, &layout_) != S::Ok ||
      nvf_vp_output_layout(width, height, &output_) != S::Ok) [[unlikely]] {
    return fail(NvFermiVdFailure::Unsupported);
  }
  const bool vp4 = generation == NvFermiVideo::Vp4;
  if (vp4 && (ucode.empty() || ucode.size() >= kNvfVpUcodeBytes)) [[unlikely]] return fail(NvFermiVdFailure::Unsupported);
  uint32_t slot = kNvfVdMaxSessions;
  for (uint32_t i = 0; i < shared_->max_sessions(); ++i) {
    if (shared_->open_[i] == nullptr) {
      slot = i;
      break;
    }
  }
  if (slot == kNvfVdMaxSessions) [[unlikely]] return fail(NvFermiVdFailure::OutOfMemory);
  codec_ = codec;
  ucode_sizes_ = vp4 ? ucode_sizes : 0;

  NvFermiChannelConfig cc;
  cc.gpfifo_entries = 32;
  cc.push_bytes = 0x4000;
  cc.software_object = false;
  cc.engines = kNvfVdChannelEngines;
  if (device->create_channel(cc, &channel_) != S::Ok) [[unlikely]] return fail(NvFermiVdFailure::OutOfMemory);
  channel_live_ = true;
  shared_->open_[slot] = this;
  registered_ = true;

  const bool ok = allocate(layout_.bitstream_bytes, true, bits_[0]) && allocate(layout_.bitstream_bytes, true, bits_[1]) &&
                  allocate(layout_.inter_bytes, false, inter_[0]) && allocate(layout_.inter_bytes, false, inter_[1]) &&
                  allocate(layout_.ref_bytes, false, ref_) && (!layout_.bitplane || allocate(kNvfVpBitplaneBytes, true, bitplane_)) &&
                  (!vp4 || allocate(kNvfVpUcodeBytes, true, ucode_)) && allocate(2 * output_.luma_layer, true, luma_) &&
                  allocate(2 * output_.chroma_layer, true, chroma_) && allocate(kFenceBytes, true, fence_);
  if (!ok) [[unlikely]] {
    close_locked();
    return fail(NvFermiVdFailure::OutOfMemory);
  }
  if (vp4) (void)ucode_.cpu.copy_from(ucode);

  // Video.md 3: the objects and the codec, run to the channel's fence.
  uint32_t n = 0;
  if (nvf_vp_setup_methods(codec, ArrayView<NvFermiPushMethod>(methods_), &n) != S::Ok) [[unlikely]] {
    close_locked();
    return fail(NvFermiVdFailure::BadArgument);
  }
  open_ = true;
  if (!submit_and_wait(ArrayView<const NvFermiPushMethod>(methods_, n))) [[unlikely]] {
    const NvFermiVdFailure why = failure_;
    close_locked();
    return fail(why);
  }
  sequence_ = 0;
  decoded_ = false;
  return true;
}

bool NvFermiVdEngine::submit_and_wait(ArrayView<const NvFermiPushMethod> methods) {
  NvFermiDevice& device = *shared_->device();
  uint32_t words = 0;
  if (nvf_push_pack(methods, ArrayView<uint32_t>(words_), &words) != S::Ok) [[unlikely]] return lose(NvFermiVdFailure::GpuFailed);
  // 9.5: what the CPU wrote through BAR1 (bitstream, parameters, microcode) reaches VRAM before the engines read it.
  if (device.bar_flush() != S::Ok) [[unlikely]] return lose(NvFermiVdFailure::GpuFailed);
  NvFermiSubmission submission;
  submission.kernel = ArrayView<const uint32_t>(words_, words);
  uint64_t fence = 0;
  if (device.submit(channel_, submission, &fence) != S::Ok) [[unlikely]] return lose(NvFermiVdFailure::GpuFailed);
  if (device.wait_fence(channel_, fence, shared_->wait_us()) != driver::FenceStatus::Done) [[unlikely]] {
    return lose(NvFermiVdFailure::GpuFailed);
  }
  return true;
}

bool NvFermiVdEngine::grow_bitstream(uint64_t stream_bytes) {
  const uint64_t need = nvf_vp_bitstream_size_for(bits_[0].bytes, stream_bytes);
  if (need == 0) [[unlikely]] return fail(NvFermiVdFailure::BadArgument);
  if (need == bits_[0].bytes) return true;
  // Both bitstream buffers and, at 4x their size, both intermediate buffers (Kepler 4). The engines are idle: every picture ran to its fence.
  const uint64_t inter = nvf_vp_inter_size_for(inter_[0].bytes, need);
  NvFermiVdArea bits[2], inters[2];
  const bool ok = allocate(need, true, bits[0]) && allocate(need, true, bits[1]) &&
                  (inter == inter_[0].bytes || (allocate(inter, false, inters[0]) && allocate(inter, false, inters[1])));
  if (!ok) [[unlikely]] {
    for (NvFermiVdArea& a : bits) release(a);
    for (NvFermiVdArea& a : inters) release(a);
    return fail(NvFermiVdFailure::OutOfMemory);
  }
  for (uint32_t i = 0; i < 2; ++i) {
    release(bits_[i]);
    bits_[i] = bits[i];
    if (inter != inter_[i].bytes) {
      release(inter_[i]);
      inter_[i] = inters[i];
    }
  }
  layout_.bitstream_bytes = need;
  layout_.inter_bytes = inter_[0].bytes;
  return true;
}

bool NvFermiVdEngine::decode(const NvFermiVdPicture& picture) {
  kernel::ScopedMutex guard(shared_->lock());
  if (shared_->device() == nullptr) [[unlikely]] return lose(NvFermiVdFailure::Detached);
  if (!open_) [[unlikely]] return fail(NvFermiVdFailure::NotOpen);
  if (lost_) [[unlikely]] return fail(NvFermiVdFailure::GpuFailed);
  const bool h264 = codec_ == NvFermiVpCodec::H264;
  const bool mpeg = codec_ == NvFermiVpCodec::Mpeg1 || codec_ == NvFermiVpCodec::Mpeg2;
  if ((h264 && picture.h264 == nullptr) || (mpeg && picture.mpeg12 == nullptr) || (codec_ == NvFermiVpCodec::Vc1 && picture.vc1 == nullptr))
      [[unlikely]] {
    return fail(NvFermiVdFailure::BadArgument);
  }
  uint64_t stream = 0;
  for (const ConstByteView& s : picture.slices) stream += s.size() + (picture.add_start_codes ? 3 : 0);
  if (picture.slices.empty()) [[unlikely]] return fail(NvFermiVdFailure::BadArgument);
  if (!grow_bitstream(stream)) [[unlikely]] return false;   // (BadArgument or OutOfMemory, set by it)

  const uint32_t sequence = sequence_ + 1;
  const uint32_t parity = sequence & 1;
  NvFermiVpFrame frame;
  frame.layout = &layout_;
  if (nvf_vp_frame_sizes(layout_, inter_[parity].bytes, picture.slice_count, &frame.sizes) != S::Ok) [[unlikely]] {
    return fail(NvFermiVdFailure::BadArgument);
  }
  frame.sequence = sequence;
  frame.bitstream_va = bits_[parity].va;
  frame.inter_va = inter_[parity].va;
  frame.bitplane_va = bitplane_.va;
  frame.ref_va = ref_.va;
  frame.target_slot = picture.target_slot;
  for (uint32_t r = 0; r < kNvfVpMaxReferences; ++r) frame.ref_slots[r] = picture.ref_slots[r];
  frame.mpeg2_frame_structure_4 = picture.mpeg2_frame_structure_4;
  frame.vc1_profile = picture.vc1 != nullptr ? picture.vc1->profile : 1;
  frame.ucode_sizes = ucode_sizes_;
  frame.ucode_va = ucode_.va;

  // The bitstream buffer: data, stream parameters, the status area cleared, then both parameter blocks.
  const ByteView buffer = bits_[parity].cpu;
  uint32_t length = 0;
  S st = nvf_vp_place_bitstream(codec_, picture.slices, picture.add_start_codes, buffer, &length);
  if (st == S::Ok) {
    if (h264) {
      st = nvf_vp_bsp_h264(layout_, *picture.h264, buffer);
      if (st == S::Ok) st = nvf_vp_vp_h264(layout_, frame.sizes, *picture.h264, buffer);
    } else if (mpeg) {
      st = nvf_vp_bsp_mpeg12(layout_, *picture.mpeg12, buffer);
      if (st == S::Ok) st = nvf_vp_vp_mpeg12(layout_, frame.sizes, *picture.mpeg12, buffer);
    } else {
      st = nvf_vp_bsp_vc1(layout_, *picture.vc1, buffer);
      if (st == S::Ok) st = nvf_vp_vp_vc1(layout_, frame.sizes, *picture.vc1, buffer);
    }
  }
  if (st != S::Ok) [[unlikely]] return fail(NvFermiVdFailure::BadArgument);

  // BSP, then VP once BSP's semaphore holds the sequence, then PPP once VP's does; each stage releases its own.
  NvFermiVpOutput out;
  out.width = layout_.width;
  out.height = layout_.height;
  out.luma_va = luma_.va;
  out.chroma_va = chroma_.va;
  out.luma_bytes = 2 * output_.luma_layer;
  out.chroma_bytes = 2 * output_.chroma_layer;
  const uint64_t fence = fence_.va;
  const ArrayView<NvFermiPushMethod> all(methods_);
  uint32_t total = 0, n = 0;
  st = nvf_vp_bsp_methods(frame, NvFermiVpSemaphore{true, fence + kNvfVdFenceBsp, sequence}, all.subview(total), &n);
  total += n;
  if (st == S::Ok) {
    total += put_acquire(&methods_[total], fence + kNvfVdFenceBsp, sequence);
    st = nvf_vp_vp_methods(frame, NvFermiVpSemaphore{true, fence + kNvfVdFenceVp, sequence}, all.subview(total), &n);
    total += n;
  }
  if (st == S::Ok) {
    total += put_acquire(&methods_[total], fence + kNvfVdFenceVp, sequence);
    st = nvf_vp_ppp_methods(frame, out, picture.vc1_pquant, NvFermiVpSemaphore{true, fence + kNvfVdFencePpp, sequence}, all.subview(total),
                            &n);
    total += n;
  }
  if (st != S::Ok) [[unlikely]] return fail(NvFermiVdFailure::BadArgument);
  if (!submit_and_wait(ArrayView<const NvFermiPushMethod>(methods_, total))) [[unlikely]] return false;
  sequence_ = sequence;
  // The channel's fence came after PPP: every stage must have released its semaphore.
  const ConstByteView f = fence_.cpu;
  if (load32(f, kNvfVdFenceBsp) != sequence || load32(f, kNvfVdFenceVp) != sequence || load32(f, kNvfVdFencePpp) != sequence) [[unlikely]] {
    return lose(NvFermiVdFailure::GpuFailed);
  }
  (void)nvf_vp_read_status(ConstByteView(buffer).subview(kNvfVpStatusOffset, kNvfVpStatusBytes), sequence, &status_);
  decoded_ = true;
  // Kepler 7: BSP parsed the frame (status 2 for its sequence), VP reached its last stage, and VP reported no error.
  if (!status_.bsp_done || !status_.vp_done || status_.vp_error) [[unlikely]] return fail(NvFermiVdFailure::DecodeError);
  failure_ = NvFermiVdFailure::None;
  return true;
}

bool NvFermiVdEngine::read_row(uint32_t plane, uint32_t row, uint32_t x, ByteView out) {
  kernel::ScopedMutex guard(shared_->lock());
  if (shared_->device() == nullptr || !open_ || !decoded_ || lost_ || plane > 1) [[unlikely]] return false;
  // Luma: width bytes and height rows; chroma: the R8G8 pairs of (width / 2) samples and (height / 2) rows (Kepler 8).
  const uint32_t row_bytes = plane == 0 ? layout_.width : (layout_.width / 2) * 2;
  const uint32_t rows = plane == 0 ? layout_.height : layout_.height / 2;
  if (row >= rows || x > row_bytes || out.size() > row_bytes - x) [[unlikely]] return false;
  // Each surface holds two layers, the top field's rows then the bottom field's (layer 1 at half the surface), each block linear with
  // 2-GOB blocks (tile mode 0x10), which the kinded BAR1 mapping shows in the plain GOB layout (9.4): frame row r is row r / 2 of layer r & 1.
  const NvFermiVdArea& area = *surface_of(plane);
  const uint64_t layer_bytes = plane == 0 ? output_.luma_layer : output_.chroma_layer;
  NvFermiBlLevel level;
  level.width = plane == 0 ? output_.luma_pitch : output_.chroma_pitch;
  level.height = plane == 0 ? output_.luma_rows : output_.chroma_rows;
  level.depth = 1;
  level.pitch = level.width;
  level.tile.log2_height = 1;
  level.size = layer_bytes;
  const ConstByteView layer = ConstByteView(area.cpu).subview((row & 1) * layer_bytes, layer_bytes);
  // A GOB row is 64 contiguous bytes: copy in runs that stay inside one.
  uint64_t done = 0;
  while (done < out.size()) {
    const uint32_t column = x + static_cast<uint32_t>(done);
    const uint64_t run_room = kNvfGobWidth - (column & (kNvfGobWidth - 1));
    const uint64_t run = out.size() - done < run_room ? out.size() - done : run_room;
    const uint64_t at = nvf_bl_offset(level, column, row >> 1, 0);
    ConstByteView from;
    if (!layer.try_subview(at, run, &from)) [[unlikely]] return false;
    (void)out.subview(done, run).copy_from(from);
    done += run;
  }
  return true;
}

void NvFermiVdEngine::close_locked() {
  open_ = false;
  NvFermiDevice* device = shared_->device();
  // The channel first, so the engines read none of the memory given back below (10.11: disabled, off the runlist, contexts back).
  if (device != nullptr && channel_live_) (void)device->destroy_channel(channel_);
  channel_live_ = false;
  NvFermiVdArea* const areas[] = {&bits_[0], &bits_[1], &inter_[0], &inter_[1], &ref_, &bitplane_, &ucode_, &luma_, &chroma_, &fence_};
  for (NvFermiVdArea* a : areas) release(*a);
  if (registered_) {
    for (NvFermiVdEngine*& e : shared_->open_) {
      if (e == this) e = nullptr;
    }
  }
  registered_ = false;
  decoded_ = false;
}

void NvFermiVdEngine::forget() {
  // The device is going away (detach, under the shared lock): give everything back while it still drives, then never touch it again.
  close_locked();
  lost_ = true;
  failure_ = NvFermiVdFailure::Detached;
}

bool NvFermiVdEngine::detached() const {
  kernel::ScopedMutex guard(shared_->lock());
  return shared_->device() == nullptr;
}

void NvFermiVdEngine::close() {
  kernel::ScopedMutex guard(shared_->lock());
  if (open_ || channel_live_ || registered_) close_locked();
}

// ---- The codec device ----

NvFermiVideoCodec::NvFermiVideoCodec(allocators::IAllocator& allocator, NvFermiDevice& device, INvFermiBar1Window& window)
    : allocator_(allocator), device_(device), shared_(SharedPointer<NvFermiVdShared>::make(allocator, device, window)),
      ucode_{ByteBuffer(allocator), ByteBuffer(allocator), ByteBuffer(allocator)} {}

bool NvFermiVideoCodec::initialize(const NvFermiVdConfig& config) {
  ready_ = false;
  info_ = VideoCodecInfo{};
  for (bool& ok : codec_ok_) ok = false;
  if (!shared_) [[unlikely]] {
    status_ = "out of memory";
    return false;
  }
  {
    kernel::ScopedMutex guard(shared_->lock());
    if (shared_->device() == nullptr) [[unlikely]] {
      status_ = "detached";
      return false;
    }
    if (!shared_->configure(config.bar1_start, config.bar1_bytes, config.wait_us, config.max_sessions)) [[unlikely]] {
      status_ = "configuration out of range";
      return false;
    }
  }
  if (device_.tier() != NvFermiTier::Driving) [[unlikely]] {
    status_ = "the device does not drive";
    return false;
  }
  if ((device_.engines_up().video & kNvfVdEnginesUp) != kNvfVdEnginesUp) [[unlikely]] {
    status_ = "MSVLD, MSPDEC and MSPPP are not all up (NVIDIA's video firmware)";
    return false;
  }
  generation_ = device_.chip().video;
  vram_bytes_ = device_.vram_bytes();
  // VP4: the codec's vuc file (Video.md 2); VP5 carries the microcode in its firmware.
  const NvFermiVpCodec families[3] = {NvFermiVpCodec::Mpeg2, NvFermiVpCodec::Vc1, NvFermiVpCodec::H264};
  const VideoCodec codecs[3] = {VideoCodec::Mpeg2, VideoCodec::Vc1, VideoCodec::H264};
  for (uint32_t i = 0; i < 3; ++i) {
    const uint32_t f = family(families[i]);
    codec_ok_[f] = false;
    if (generation_ == NvFermiVideo::Vp5) {
      codec_ok_[f] = true;
    } else {
      ucode_[f].clear();
      if (config.firmware != nullptr && config.firmware->read(StringView(nvf_vp_ucode_name(families[i])), ucode_[f])) {
        codec_ok_[f] = nvf_vp_ucode_check(families[i], ucode_[f].view(), &ucode_sizes_[f]) == S::Ok;
      }
    }
    if (codec_ok_[f]) info_.decode_codecs |= codec_mask(codecs[i]);
  }
  info_.hardware_engine = true;
  if (info_.decode_codecs == 0) {
    status_ = "no codec: the vuc microcode files are missing or refused (VP4)";
    return false;
  }
  info_.accelerated = true;
  info_.accelerated_decode_codecs = info_.decode_codecs;
  // The largest picture of the codecs offered (Video.md 5).
  for (uint32_t i = 0; i < 3; ++i) {
    if (!codec_ok_[family(families[i])]) continue;
    const NvFermiVpLimits limits = nvf_vp_limits(generation_, families[i]);
    info_.max_width = limits.max_width > info_.max_width ? limits.max_width : info_.max_width;
    info_.max_height = limits.max_height > info_.max_height ? limits.max_height : info_.max_height;
  }
  summary_ = generation_ == NvFermiVideo::Vp5 ? "Fermi VP5 (MSVLD, MSPDEC, MSPPP)" : "Fermi VP4 (MSVLD, MSPDEC, MSPPP)";
  status_ = "ready";
  ready_ = true;
  return true;
}

void NvFermiVideoCodec::detach() {
  if (!shared_) return;
  kernel::ScopedMutex guard(shared_->lock());
  for (NvFermiVdEngine*& e : shared_->open_) {
    if (e != nullptr) e->forget();   // (clears its own entry)
  }
  shared_->device_ = nullptr;
  ready_ = false;
  info_ = VideoCodecInfo{};
  status_ = "detached";
}

bool NvFermiVideoCodec::codec_ready(NvFermiVpCodec codec) const { return ready_ && codec_ok_[family(codec)]; }
ConstByteView NvFermiVideoCodec::ucode(NvFermiVpCodec codec) const {
  return generation_ == NvFermiVideo::Vp4 ? ucode_[family(codec)].view() : ConstByteView();
}
uint32_t NvFermiVideoCodec::ucode_sizes(NvFermiVpCodec codec) const {
  return generation_ == NvFermiVideo::Vp4 ? ucode_sizes_[family(codec)] : 0;
}

UniquePointer<IVideoDecoder> NvFermiVideoCodec::create_decoder(const DecoderConfig& config) {
  if (!ready_ || !can_decode(config.codec)) return UniquePointer<IVideoDecoder>();
  if (config.output != PixelFormat::Bgra8888 && config.output != PixelFormat::I420 && config.output != PixelFormat::Nv12) [[unlikely]] {
    return UniquePointer<IVideoDecoder>();
  }
  return nvf_vd_create_session(allocator_, *this, config);
}

UniquePointer<IVideoEncoder> NvFermiVideoCodec::create_encoder(const EncoderConfig& config) {
  (void)config;
  return UniquePointer<IVideoEncoder>();   // Fermi has no video encoder (MSENC is Kepler's, NVE0Kepler.Video.md 10)
}

}  // namespace hardware::nv_fermi

#endif  // defined(NVF_VIDEO_CODEC)
