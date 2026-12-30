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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen4Gen5/IntelGen4Mpeg2Decoder.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen4Gen5/IntelGen4Formats.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen4Gen5/IntelGen4Mi.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen4Gen5/IntelGen4Pipeline.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen4Gen5/IntelGen4Quirks.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen4Gen5/IntelGen4SurfaceState.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen4Gen5/IntelGen4UnitState.hpp"
#include "Hardware/VideoCodec/ColorConvert.hpp"

namespace hardware::intel_gen4 {

namespace {

constexpr uint32_t kPage = 4096;
constexpr uint32_t kKernelAlignment = 64;
constexpr uint32_t kPitchAlignment = 64;
constexpr uint32_t kKernels = kMpeg2FrameSelectors + kMpeg2FieldSelectors;

// The state block (one page; the surface state base): offsets of each part. The unit states of the transition before Ironlake are
// all-zero blocks except the SF_STATE of build_empty_sf_state (Media 2.2 step 1): nothing is drawn between their pointers and the switch,
// they only take the 3D units' URB entries away, so zero (VS function off, no threads, no URB entries, no dispatch) is what they hold.
constexpr uint32_t kVfeAt = 0x000, kVldAt = 0x020, kDescriptorsAt = 0x040, kBindingAt = 0x140, kSurfacesAt = 0x180;
constexpr uint32_t kSurfaceStride = 0x20;
constexpr uint32_t kVsAt = 0x300, kSfAt = 0x380, kWmAt = 0x400, kCcAt = 0x480, kUnitStateBytes = 0x80;
constexpr uint32_t kLoaderAt = 0x500;
constexpr uint32_t kCurbeAt = 0x800;
constexpr uint32_t kStateBytes = kPage;
static_assert(kDescriptorsAt + kMpeg2InterfaceDescriptors * kInterfaceDescriptorDwords * 4 <= kBindingAt);
static_assert(kBindingAt + kMpeg2BindingEntries * 4 <= kSurfacesAt);
static_assert(kSurfacesAt + kMpeg2BindingEntries * kSurfaceStride <= kVsAt);
static_assert(kLoaderAt + kMpeg2LoaderBytes <= kCurbeAt);
static_assert(kCurbeAt % 64 == 0 && kCcAt % 64 == 0 && kVfeAt % kVfeStateAlignment == 0 && kVldAt % 32 == 0);

constexpr uint32_t align_up(uint32_t v, uint32_t a) { return (v + a - 1u) & ~(a - 1u); }

void write_dwords(ByteView bytes, uint32_t at, ArrayView<const uint32_t> dwords) {
  for (uint32_t d : dwords) {
    bytes[at] = static_cast<uint8_t>(d);
    bytes[at + 1] = static_cast<uint8_t>(d >> 8);
    bytes[at + 2] = static_cast<uint8_t>(d >> 16);
    bytes[at + 3] = static_cast<uint8_t>(d >> 24);
    at += 4;
  }
}

Mpeg2Failure from_status(MemStatus s) {
  return s == MemStatus::OutOfMemory || s == MemStatus::NoSpace ? Mpeg2Failure::OutOfMemory : Mpeg2Failure::StateRefused;
}

// The VFE URB split of 2.3 (28 entries of 13 rows, one constant entry of 16), with fewer VFE entries where the chip's URB is smaller
// (the 965GM's 256 rows): one entry per thread in flight, so fewer entries only means fewer macroblocks decoded at once.
MemStatus plan_urb(Group group, MediaUrbLayout* out) {
  MediaUrb u = kMediaUrbMpeg2Vld;
  const uint32_t rows = features(group, false).urb_rows;
  const uint32_t cs = u.cs_entries * u.cs_rows;
  if (rows <= cs + u.vfe_rows) [[unlikely]] return MemStatus::NoSpace;
  const uint32_t fit = (rows - cs) / u.vfe_rows;
  u.vfe_entries = fit < u.vfe_entries ? fit : u.vfe_entries;
  return plan_media_urb(group, u, out);
}

}  // namespace

const char* mpeg2_failure_name(Mpeg2Failure failure) {
  static constexpr const char* kNames[] = {"none", "no engine", "bad picture", "out of memory", "state refused", "submit refused", "batch failed"};
  const uint32_t i = static_cast<uint32_t>(failure);
  return i < sizeof(kNames) / sizeof(kNames[0]) ? kNames[i] : "unknown";
}

// What one picture binds and how its VLD_STATE reads.
struct IntelGen4Mpeg2Decoder::Picture {
  const Frame* destination = nullptr;
  const Frame* forward = nullptr;
  const Frame* backward = nullptr;
  bool field = false;
  VldPicture vld;
};

IntelGen4Mpeg2Decoder::IntelGen4Mpeg2Decoder(allocators::IAllocator& allocator, SharedPointer<IntelGen4VideoLink> link, const DecoderConfig& config)
    : allocator_(allocator), link_(static_cast<SharedPointer<IntelGen4VideoLink>&&>(link)), config_(config), cpu_(allocator), words_(allocator),
      bits_(allocator), out_(allocator) {}

IntelGen4Mpeg2Decoder::~IntelGen4Mpeg2Decoder() {
  if (!link_) return;
  kernel::ScopedMutex lock(link_->mutex);
  // No batch of this session runs (every picture waits for its batch); without the core the GGTT entries went with it.
  core_ = link_->core;
  release_all();
  core_ = nullptr;
}

MemStatus IntelGen4Mpeg2Decoder::allocate(uint64_t bytes, Mpeg2GpuMemory& out) {
  if (core_ == nullptr) [[unlikely]] return MemStatus::NotReady;
  if (bytes == 0 || bytes > (uint64_t{1} << 31)) [[unlikely]] return MemStatus::BadArgument;
  Mpeg2GpuMemory m;
  // 9.1: below 4 GiB satisfies every generation's physical address width.
  if (!m.dma.allocate(allocator_, bytes, kPage, driver::DmaZone::Below4G)) [[unlikely]] return MemStatus::OutOfMemory;
  const uint64_t pages = m.dma.size() / kPage;
  List<uint64_t> list(allocator_);
  if (!list.resize(pages)) [[unlikely]] return MemStatus::OutOfMemory;
  for (uint64_t i = 0; i < pages; ++i) list[i] = m.dma.bus() + i * kPage;
  // Uncached GTT entries: the CPU cleans what it wrote before a batch runs and invalidates what it reads back.
  uint64_t gpu = 0;
  const MemStatus status = core_->map(ArrayView<const uint64_t>(list.view()), false, false, &gpu);
  if (status != MemStatus::Ok) [[unlikely]] return status;
  if (gpu == 0 || gpu + m.dma.size() > 0x100000000ull) [[unlikely]] {
    (void)core_->unmap_release(gpu, static_cast<driver::DmaBuffer&&>(m.dma));
    return MemStatus::NoSpace;
  }
  m.gpu = static_cast<uint32_t>(gpu);
  out = static_cast<Mpeg2GpuMemory&&>(m);
  return MemStatus::Ok;
}

void IntelGen4Mpeg2Decoder::release(Mpeg2GpuMemory& memory) {
  // The session's own batches have all completed. Where quirk 23's idle wait cannot remove the entries, the core keeps the pages with
  // them until it can (unmap_release), so no GGTT entry is left pointing at freed memory. Without the core the GGTT went with it.
  if (memory.gpu != 0 && core_ != nullptr) (void)core_->unmap_release(memory.gpu, static_cast<driver::DmaBuffer&&>(memory.dma));
  memory.gpu = 0;
  memory.dma.release();
}

void IntelGen4Mpeg2Decoder::release_all() {
  for (Frame& f : frames_) {
    release(f.memory);
    f.plane[0] = f.plane[1] = f.plane[2] = 0;
  }
  release(bitstream_);
  release(batch_);
  release(state_);
  release(kernels_);
  mb_width_ = mb_height_ = 0;
  prepared_ = false;
}

MemStatus IntelGen4Mpeg2Decoder::prepare() {
  if (prepared_) return MemStatus::Ok;
  if (!config_.codec_config.empty() || config_.codec != VideoCodec::Mpeg2) [[unlikely]] return MemStatus::Unsupported;
  if (!link_) [[unlikely]] return MemStatus::NotReady;
  kernel::ScopedMutex lock(link_->mutex);
  IntelGen4Core* core = link_->core;
  if (core == nullptr || !core->running()) [[unlikely]] return MemStatus::NotReady;
  group_ = core->group();
  gen_ = gen_index(group_);
  if (!media_mode_supported(group_, MediaMode::Vld)) [[unlikely]] return MemStatus::Unsupported;
  MemStatus status = plan_urb(group_, &urb_);
  if (status != MemStatus::Ok) [[unlikely]] return status;

  // The 24 kernels, assembled once, in one block.
  ByteBuffer image(allocator_);
  for (uint32_t k = 0; k < kKernels; ++k) {
    const bool field = k >= kMpeg2FrameSelectors;
    Mpeg2KernelKey key;
    if (!mpeg2_selector_key(field ? Mpeg2Picture::Field : Mpeg2Picture::Frame, field ? k - kMpeg2FrameSelectors : k, &key)) [[unlikely]]
      return MemStatus::BadArgument;
    IntelGen4FfKernel kernel(allocator_);
    const KernelStatus built = build_mpeg2_kernel(allocator_, group_, key, kernel);
    if (built != KernelStatus::Ok) [[unlikely]] return built == KernelStatus::OutOfMemory ? MemStatus::OutOfMemory : MemStatus::BadArgument;
    if (!kernel.code.relocations.empty() || kernel.grf_registers > kMpeg2KernelRegisters) [[unlikely]] return MemStatus::BadArgument;
    const uint64_t start = (image.size() + kKernelAlignment - 1) & ~uint64_t{kKernelAlignment - 1};
    if (start > UINT32_MAX || !image.put_zeros(start - image.size())) [[unlikely]] return MemStatus::OutOfMemory;
    kernel_offset_[k] = static_cast<uint32_t>(start);
    for (uint64_t q : kernel.code.qwords)
      if (!image.put32(static_cast<uint32_t>(q)) || !image.put32(static_cast<uint32_t>(q >> 32))) [[unlikely]] return MemStatus::OutOfMemory;
    // The kernels end with EOT; one instruction of padding covers the prefetch past it.
    if (!image.put_zeros(kKernelAlignment)) [[unlikely]] return MemStatus::OutOfMemory;
  }

  core_ = core;
  status = allocate(image.size(), kernels_);
  if (status == MemStatus::Ok) status = allocate(kStateBytes, state_);
  if (status == MemStatus::Ok) status = allocate(kPage * 4, batch_);
  if (status == MemStatus::Ok && !words_.resize(batch_.dma.size() / 4)) [[unlikely]] status = MemStatus::OutOfMemory;
  if (status != MemStatus::Ok) [[unlikely]] {
    release_all();
    core_ = nullptr;
    return status;
  }
  const ByteView code = kernels_.dma.view();
  if (!code.first(image.size()).copy_from(image.view())) [[unlikely]] {
    release_all();
    core_ = nullptr;
    return MemStatus::BadArgument;
  }
  driver::dma_clean(ConstByteView(code));
  core_ = nullptr;
  cpu_.set_offload(this);
  prepared_ = true;
  return MemStatus::Ok;
}

uint32_t IntelGen4Mpeg2Decoder::surface_address(uint32_t slot) const { return slot < mpeg2::kPoolSize ? frames_[slot].plane[0] : 0; }

bool IntelGen4Mpeg2Decoder::fail(Mpeg2Failure failure) {
  last_failure_ = failure;
  ++failed_;
  return false;
}

bool IntelGen4Mpeg2Decoder::accepts(const mpeg2::SequenceHeader& seq) {
  bool ok = prepared_ && !seq.mpeg1 && seq.chroma_format == 1 && seq.mb_width > 0 && seq.mb_height > 0 &&
            static_cast<uint32_t>(seq.mb_width) <= kMpeg2MaxMbs && static_cast<uint32_t>(seq.mb_height) <= kMpeg2MaxMbs;
  // The 965GM erratum on VLD_STATE dword 3: no selectors 8..15, so no field DCT, which only progressive sequences rule out (6.3.10:
  // progressive_frame, and with it frame_pred_frame_dct, is 1 in every picture of one).
  if (group_ == Group::I965GM && !seq.progressive_sequence) ok = false;
  if (!ok) ++refused_;
  return ok;
}

Mpeg2Failure IntelGen4Mpeg2Decoder::open_frames(IntelGen4Core&, uint32_t mb_width, uint32_t mb_height) {
  if (mb_width == mb_width_ && mb_height == mb_height_) return Mpeg2Failure::None;
  for (Frame& f : frames_) {
    release(f.memory);
    f.plane[0] = f.plane[1] = f.plane[2] = 0;
  }
  mb_width_ = mb_height_ = 0;
  const uint32_t width = mb_width * 16, height = mb_height * 16;
  pitch_[0] = align_up(width, kPitchAlignment);
  pitch_[1] = pitch_[2] = align_up(width / 2, kPitchAlignment);
  rows_[0] = height;
  rows_[1] = rows_[2] = height / 2;
  const uint32_t at[3] = {0, pitch_[0] * rows_[0], pitch_[0] * rows_[0] + pitch_[1] * rows_[1]};
  const uint32_t bytes = at[2] + pitch_[2] * rows_[2];
  for (Frame& f : frames_) {
    const MemStatus s = allocate(bytes, f.memory);
    if (s != MemStatus::Ok) [[unlikely]] {
      for (Frame& g : frames_) release(g.memory);
      return from_status(s);
    }
    for (uint32_t p = 0; p < 3; ++p) f.plane[p] = f.memory.gpu + at[p];
    // Mid-grey, as the CPU decoder leaves pictures it could not decode: a reference that was never decoded predicts grey.
    f.memory.dma.view().fill(128);
    driver::dma_clean(ConstByteView(f.memory.dma.view()));
  }
  mb_width_ = mb_width;
  mb_height_ = mb_height;
  return Mpeg2Failure::None;
}

Mpeg2Failure IntelGen4Mpeg2Decoder::upload_bitstream(const mpeg2::OffloadPicture& picture) {
  bits_.clear();
  for (const ConstByteView& slice : picture.slices)
    if (!bits_.append(slice)) [[unlikely]] return Mpeg2Failure::OutOfMemory;
  if (!bits_.put_zeros(kMpeg2BitstreamPadding)) [[unlikely]] return Mpeg2Failure::OutOfMemory;
  if (bits_.size() > kMediaIndirectStartLimit) [[unlikely]] return Mpeg2Failure::BadPicture;
  if (bitstream_.gpu == 0 || bitstream_.dma.size() < bits_.size()) {
    release(bitstream_);
    const MemStatus s = allocate(align_up(static_cast<uint32_t>(bits_.size()), kPage * 16), bitstream_);
    if (s != MemStatus::Ok) [[unlikely]] return from_status(s);
  }
  const ByteView dst = bitstream_.dma.view().first(bits_.size());
  if (!dst.copy_from(bits_.view())) [[unlikely]] return Mpeg2Failure::StateRefused;
  driver::dma_clean(ConstByteView(dst));
  return Mpeg2Failure::None;
}

Mpeg2Failure IntelGen4Mpeg2Decoder::write_state(const mpeg2::OffloadPicture& picture, const Picture& p) {
  const ByteView s = state_.dma.view();
  const uint32_t base = state_.gpu;
  s.fill(0);
  MemStatus st = MemStatus::Ok;

  // VFE_STATE: VLD mode, no scratch, no children, the descriptor array.
  {
    VfeStateDesc d;
    d.mode = MediaMode::Vld;
    d.interface_descriptors = base + kDescriptorsAt;
    uint32_t dw[kVfeStateDwords] = {};
    st = build_vfe_state(group_, d, urb_, ArrayView<uint32_t>(dw));
    if (st != MemStatus::Ok) [[unlikely]] return from_status(st);
    write_dwords(s, kVfeAt, ArrayView<const uint32_t>(dw));
  }
  // VLD_STATE.
  {
    uint32_t dw[kVldStateDwords] = {};
    st = build_vld_state(group_, p.vld, ArrayView<uint32_t>(dw));
    if (st != MemStatus::Ok) [[unlikely]] return from_status(st);
    write_dwords(s, kVldAt, ArrayView<const uint32_t>(dw));
  }
  // The surfaces: nine R8 planes of whole frames (the kernels pick field rows themselves).
  const Frame* bound[3] = {p.destination, p.forward ? p.forward : p.destination, p.backward ? p.backward : p.destination};
  uint32_t states[kMpeg2BindingEntries] = {};
  const uint32_t ss_dwords = surface_state_dwords(gen_);
  if (ss_dwords * 4 > kSurfaceStride) [[unlikely]] return Mpeg2Failure::StateRefused;
  for (uint32_t frame = 0; frame < 3; ++frame)
    for (uint32_t plane = 0; plane < 3; ++plane) {
      const uint32_t index = frame * 3 + plane;
      RenderSurfaceDesc d;
      d.role = SurfaceRole::Texture;
      d.type = SurfaceType::Type2D;
      d.format = format::kR8Sint;
      d.width = plane == 0 ? mb_width_ * 16 : mb_width_ * 8;
      d.height = rows_[plane];
      d.pitch = pitch_[plane];
      d.address = bound[frame]->plane[plane];
      uint32_t dw[16] = {};
      st = build_surface_state(gen_, d, ArrayView<uint32_t>(dw, ss_dwords));
      if (st != MemStatus::Ok) [[unlikely]] return from_status(st);
      write_dwords(s, kSurfacesAt + index * kSurfaceStride, ArrayView<const uint32_t>(dw, ss_dwords));
      states[index] = base + kSurfacesAt + index * kSurfaceStride;
    }
  BaseAddressSetting bases_setting;
  bases_setting.surface = base;
  const StateBases bases = bases_of(bases_setting);
  {
    uint32_t table[kMpeg2BindingEntries] = {};
    st = build_binding_table(bases, ArrayView<const uint32_t>(states), ArrayView<uint32_t>(table));
    if (st != MemStatus::Ok) [[unlikely]] return from_status(st);
    write_dwords(s, kBindingAt, ArrayView<const uint32_t>(table));
  }
  // The interface descriptors: selector i of the picture structure -> descriptor i (the remap table is the identity).
  const uint32_t selectors = p.field ? kMpeg2FieldSelectors : kMpeg2FrameSelectors;
  for (uint32_t i = 0; i < selectors; ++i) {
    InterfaceDescriptorDesc d;
    uint32_t kernel = 0;
    if (!kernel_pointer(gen_, bases, kernels_.gpu + kernel_offset_[(p.field ? kMpeg2FrameSelectors : 0) + i], &kernel)) [[unlikely]]
      return Mpeg2Failure::StateRefused;
    d.kernel = kernel;
    d.grf_registers = kMpeg2KernelRegisters;
    d.constant_read_length = kMpeg2ConstantRegisters;
    d.constant_read_offset = 0;
    d.binding_table = kBindingAt;   // from the surface base
    d.binding_entries = kMpeg2BindingEntries;
    uint32_t dw[kInterfaceDescriptorDwords] = {};
    st = build_interface_descriptor(group_, d, ArrayView<uint32_t>(dw));
    if (st != MemStatus::Ok) [[unlikely]] return from_status(st);
    write_dwords(s, kDescriptorsAt + i * kInterfaceDescriptorDwords * 4, ArrayView<const uint32_t>(dw));
  }
  // The CURBE: the matrices in raster order and the quantiser scale table (IntelGen4Mpeg2Kernels), the rest of the entry zero.
  {
    st = build_mpeg2_constants(picture.intra_matrix, picture.non_intra_matrix, picture.pic->q_scale_type,
                               ArrayView<uint8_t>(s.subview(kCurbeAt, kMpeg2ConstantBytes).data(), kMpeg2ConstantBytes));
    if (st != MemStatus::Ok) [[unlikely]] return Mpeg2Failure::BadPicture;   // a zero matrix entry (7.3.1 forbids it)
    if (urb_.urb.cs_rows * 64u > kStateBytes - kCurbeAt) [[unlikely]] return Mpeg2Failure::StateRefused;
  }
  // Before Ironlake: the empty 3D state of the switch.
  if (gen_ != GenIndex::Ironlake) {
    const uint32_t sf = sf_state_dwords(gen_);
    if (vs_state_dwords(gen_) * 4 > kUnitStateBytes || sf * 4 > kUnitStateBytes || wm_state_dwords(gen_) * 4 > kUnitStateBytes ||
        cc_state_dwords(gen_) * 4 > kUnitStateBytes || sf > 16) [[unlikely]]
      return Mpeg2Failure::StateRefused;
    uint32_t dw[16] = {};
    st = build_empty_sf_state(group_, ArrayView<uint32_t>(dw, sf));
    if (st != MemStatus::Ok) [[unlikely]] return from_status(st);
    write_dwords(s, kSfAt, ArrayView<const uint32_t>(dw, sf));
  }
  driver::dma_clean(ConstByteView(s));
  return Mpeg2Failure::None;
}

Mpeg2Failure IntelGen4Mpeg2Decoder::build_batch(const mpeg2::OffloadPicture& picture, const Picture& p, uint32_t* dwords) {
  const uint64_t slices = picture.slices.size();
  const uint64_t need = kMpeg2SetupDwords + slices * kVldSliceDwords;
  if (need > (uint64_t{1} << 24)) [[unlikely]] return Mpeg2Failure::BadPicture;
  if (need * 4 > batch_.dma.size()) {
    release(batch_);
    const MemStatus s = allocate(align_up(static_cast<uint32_t>(need * 4), kPage), batch_);
    if (s != MemStatus::Ok) [[unlikely]] return from_status(s);
    if (!words_.resize(batch_.dma.size() / 4)) [[unlikely]] return Mpeg2Failure::OutOfMemory;
  }
  const uint32_t base = state_.gpu;
  MediaPipelineSetup setup;
  setup.from_3d = true;   // every batch on the render ring starts in the 3D pipeline: this one returns to it
  setup.transition.vs = base + kVsAt;
  setup.transition.clip_enable = false;
  setup.transition.sf = base + kSfAt;
  setup.transition.wm = base + kWmAt;
  setup.transition.cc = base + kCcAt;
  setup.urb = urb_;
  setup.bases.surface = base;
  setup.bases.indirect_object = bitstream_.gpu;
  setup.vfe_state = base + kVfeAt;
  setup.extended_state = base + kVldAt;
  setup.curbe.valid = true;
  setup.curbe.address = base + kCurbeAt;
  setup.curbe.units = urb_.urb.cs_rows;
  if (quirk_applies(kQuirkMediaSwitchVertexCache, group_, false, false)) {
    setup.loader_buffer = base + kLoaderAt;
    setup.loader_bytes = kMpeg2LoaderBytes;
  }
  IntelMemCommandWriter w{ArrayView<uint32_t>(words_.view())};
  MemStatus st = emit_media_pipeline(group_, setup, 0, w);
  if (st != MemStatus::Ok) [[unlikely]] return from_status(st);

  const uint32_t mb_rows = p.field ? mb_height_ / 2 : mb_height_;
  uint64_t at = 0;
  for (uint64_t k = 0; k < slices; ++k) {
    const ConstByteView slice = picture.slices[k];
    const mpeg2::SliceInfo& info = picture.slice_info[k];
    if (info.mb_row < 0 || static_cast<uint32_t>(info.mb_row) >= mb_rows || info.mb_col < 0 || static_cast<uint32_t>(info.mb_col) >= mb_width_ ||
        info.quantiser_scale_code < 1 || info.quantiser_scale_code > 31 || slice.size() > UINT32_MAX || at > UINT32_MAX) [[unlikely]]
      return Mpeg2Failure::BadPicture;
    VldSlice v;
    v.slice_offset = static_cast<uint32_t>(at);
    v.slice_bytes = static_cast<uint32_t>(slice.size());
    v.macroblock_offset_bits = info.mb_bit_offset;
    v.horizontal = static_cast<uint32_t>(info.mb_col);
    v.vertical = static_cast<uint32_t>(info.mb_row);   // a field picture: the row in the field
    v.macroblocks = 127;                                // to the end of the slice
    v.quantiser_scale_code = static_cast<uint32_t>(info.quantiser_scale_code);
    st = emit_vld_slice(group_, v, w);
    if (st == MemStatus::BadArgument) [[unlikely]] return Mpeg2Failure::BadPicture;   // a slice longer than the VFE takes
    if (st != MemStatus::Ok) [[unlikely]] return from_status(st);
    at += slice.size();
  }
  // The render cache written back and the 3D pipeline selected again for the ring's other users; then the end, padded to a qword.
  st = emit_return_to_3d(gen_, w);
  if (st != MemStatus::Ok) [[unlikely]] return from_status(st);
  if (!w.emit(intel_mem::cmd::kMiBatchBufferEnd) || !w.pad_to(2) || !w.ok()) [[unlikely]] return Mpeg2Failure::StateRefused;
  *dwords = static_cast<uint32_t>(w.count());
  return Mpeg2Failure::None;
}

Mpeg2Failure IntelGen4Mpeg2Decoder::run_batch(IntelGen4Core& core, uint32_t dwords) {
  const ByteView bytes = batch_.dma.view().first(uint64_t{dwords} * 4);
  write_dwords(bytes, 0, ArrayView<const uint32_t>(words_.view().first(dwords)));
  driver::dma_clean(ConstByteView(bytes));
  core.chipset_flush();
  uint32_t sequence = 0;
  const MemStatus submitted = core.submit_batch(Engine::Render, batch_.gpu, intel_mem::BatchMode::Privileged, &sequence);
  if (submitted != MemStatus::Ok) [[unlikely]] return Mpeg2Failure::SubmitRefused;
  bool failed = false;
  const MemStatus waited = core.wait(Engine::Render, sequence, kMpeg2WaitUs, &failed);
  if (waited == MemStatus::Timeout) [[unlikely]] {
    // No progress for the whole wait: the hang check decides (10.6) and recovers the ring, abandoning this request, so later pictures run.
    bool recovered = false;
    (void)core.check_hang(&recovered);
    if (!recovered && !core.passed(Engine::Render, sequence)) (void)core.recover();
    return Mpeg2Failure::BatchFailed;
  }
  if (waited != MemStatus::Ok || failed || core.abandoned(Engine::Render, sequence)) [[unlikely]] return Mpeg2Failure::BatchFailed;
  return Mpeg2Failure::None;
}

void IntelGen4Mpeg2Decoder::read_back(const mpeg2::OffloadPicture& picture, const Frame& frame) {
  const ByteView all = frame.memory.dma.view();
  driver::dma_invalidate(ConstByteView(all));
  const bool field = picture.pic->structure != mpeg2::kFramePicture;
  const uint32_t first = field && picture.pic->structure == mpeg2::kBottomField ? 1u : 0u, step = field ? 2u : 1u;
  uint64_t plane_at = 0;
  for (uint32_t p = 0; p < 3; ++p) {
    const uint32_t width = p == 0 ? mb_width_ * 16 : mb_width_ * 8;
    const ByteView dst = picture.plane[p];
    const uint64_t stride = picture.stride[p] > 0 ? static_cast<uint64_t>(picture.stride[p]) : 0;
    for (uint32_t y = first; y < rows_[p]; y += step) {
      ByteView to;
      ConstByteView from;
      if (!dst.try_subview(uint64_t{y} * stride, width, &to) ||
          !ConstByteView(all).try_subview(plane_at + uint64_t{y} * pitch_[p], width, &from)) [[unlikely]]
        break;   // the CPU decoder's picture is smaller than the sequence says: copy what fits
      (void)to.copy_from(from);
    }
    plane_at += uint64_t{pitch_[p]} * rows_[p];
  }
}

bool IntelGen4Mpeg2Decoder::decode_picture(const mpeg2::OffloadPicture& picture) {
  if (!picture.seq || !picture.pic || !prepared_ || !link_) [[unlikely]] return fail(Mpeg2Failure::NoEngine);
  const mpeg2::SequenceHeader& seq = *picture.seq;
  const mpeg2::PictureHeader& pic = *picture.pic;
  if (picture.slot < 0 || picture.slot >= mpeg2::kPoolSize || picture.forward_slot >= mpeg2::kPoolSize ||
      picture.backward_slot >= mpeg2::kPoolSize || picture.slices.empty() || picture.slices.size() != picture.slice_info.size() ||
      seq.mb_width <= 0 || seq.mb_height <= 0 || static_cast<uint32_t>(seq.mb_width) > kMpeg2MaxMbs ||
      static_cast<uint32_t>(seq.mb_height) > kMpeg2MaxMbs) [[unlikely]]
    return fail(Mpeg2Failure::BadPicture);
  const bool field = pic.structure != mpeg2::kFramePicture;
  // 965GM: no field DCT (accepts() took progressive sequences only); a picture that could have it is refused rather than misdecoded.
  if (group_ == Group::I965GM && !field && !pic.frame_pred_frame_dct) [[unlikely]] return fail(Mpeg2Failure::BadPicture);

  kernel::ScopedMutex lock(link_->mutex);
  IntelGen4Core* core = link_->core;
  if (core == nullptr || !core->running()) [[unlikely]] return fail(Mpeg2Failure::NoEngine);
  core_ = core;
  Mpeg2Failure failure = open_frames(*core, static_cast<uint32_t>(seq.mb_width), static_cast<uint32_t>(seq.mb_height));

  Picture p;
  p.field = field;
  p.destination = &frames_[picture.slot];
  if (picture.forward_slot >= 0) p.forward = &frames_[picture.forward_slot];
  if (picture.backward_slot >= 0) p.backward = &frames_[picture.backward_slot];
  // P pictures: the forward reference at the backward entries as well (dual prime becomes bidirectional field prediction whose second
  // pair of vectors refers to the forward frame, IntelGen4Mpeg2Kernels).
  if (pic.type == mpeg2::kPictureP) p.backward = p.forward;
  VldPicture& v = p.vld;
  for (uint32_t d = 0; d < 2; ++d)
    for (uint32_t c = 0; c < 2; ++c) v.f_code[d][c] = static_cast<uint8_t>(pic.f_code[d][c] & 15);
  v.intra_dc_precision = static_cast<uint8_t>(pic.intra_dc_precision & 3);
  v.picture_structure = static_cast<uint8_t>(pic.structure);
  // Field pictures have top_field_first 0 (6.3.10); for the second field of a P field picture the bit says that the reference field
  // of the opposite parity is the first field of this frame (Media 3.1).
  v.top_field_first = field ? (pic.type == mpeg2::kPictureP && picture.second_field) : pic.top_field_first;
  v.frame_pred_frame_dct = pic.frame_pred_frame_dct;
  v.concealment_motion_vectors = pic.concealment_motion_vectors;
  v.q_scale_type = pic.q_scale_type;
  v.intra_vlc_format = pic.intra_vlc_format;
  v.alternate_scan = pic.alternate_scan;
  v.picture_coding_type = static_cast<uint8_t>(pic.type);
  const uint32_t selectors = field ? kMpeg2FieldSelectors : (group_ == Group::I965GM ? 8u : kMpeg2FrameSelectors);
  for (uint32_t i = 0; i < selectors; ++i) v.remap[i] = static_cast<uint8_t>(i);

  uint32_t dwords = 0;
  if (failure == Mpeg2Failure::None) failure = upload_bitstream(picture);
  if (failure == Mpeg2Failure::None) failure = write_state(picture, p);
  if (failure == Mpeg2Failure::None) failure = build_batch(picture, p, &dwords);
  if (failure == Mpeg2Failure::None) failure = run_batch(*core, dwords);
  if (failure == Mpeg2Failure::None) read_back(picture, *p.destination);
  core_ = nullptr;
  if (failure != Mpeg2Failure::None) [[unlikely]] return fail(failure);
  last_failure_ = Mpeg2Failure::None;
  ++decoded_;
  return true;
}

SubmitResult IntelGen4Mpeg2Decoder::submit(const VideoPacket& packet) {
  if (!prepared_) [[unlikely]] {
    ++stats_.errors;
    return SubmitResult::Invalid;
  }
  if (cpu_.ready()) return SubmitResult::Full;
  if (!cpu_.decode(packet.data, packet.pts_us)) [[unlikely]] {
    ++stats_.errors;
    return SubmitResult::Invalid;
  }
  ++stats_.packets;
  stats_.bytes += packet.data.size();
  return SubmitResult::Accepted;
}

bool IntelGen4Mpeg2Decoder::receive(VideoFrame* frame) {
  VideoFrame in;
  if (!cpu_.receive(&in)) return false;
  if (!out_.allocate({in.format.width, in.format.height, config_.output}) || !convert_frame(in, out_)) [[unlikely]] {
    ++stats_.errors;
    return false;
  }
  *frame = out_.frame(in.pts_us, in.keyframe);
  frame->limited_range = in.limited_range && config_.output != PixelFormat::Bgra8888;
  ++stats_.frames;
  return true;
}

VideoFormat IntelGen4Mpeg2Decoder::output_format() const {
  VideoFormat f = cpu_.output_format();
  f.pixel_format = config_.output;
  return f;
}

VideoCodecStatistics IntelGen4Mpeg2Decoder::statistics() const {
  VideoCodecStatistics s = stats_;
  s.errors += failed_;
  return s;
}

// --- The device --------------------------------------------------------------------------------------------------------------------------

IntelGen4VideoCodecDevice::IntelGen4VideoCodecDevice(allocators::IAllocator& allocator, IntelGen4Core& core) : allocator_(allocator), core_(core) {}

bool IntelGen4VideoCodecDevice::initialize() {
  if (!link_) {
    link_ = SharedPointer<IntelGen4VideoLink>::make(allocator_);
    if (!link_) [[unlikely]] return false;
  }
  {
    kernel::ScopedMutex lock(link_->mutex);
    link_->core = &core_;
  }
  info_ = VideoCodecInfo{};
  info_.hardware_engine = true;
  if (!core_.running()) [[unlikely]] {
    summary_ = "Gen4 media pipeline: the core does not run";
    return false;
  }
  if (!media_mode_supported(core_.group(), MediaMode::Vld)) {
    // 965G: VLD mode does not work (Media 1, quirk 49) and the IS-mode kernels are not written (R9).
    summary_ = "Gen4 media pipeline: no VLD mode on the 965G, no decoder offered";
    return false;
  }
  info_.accelerated = true;
  info_.decode_codecs = codec_mask(VideoCodec::Mpeg2);
  info_.accelerated_decode_codecs = codec_mask(VideoCodec::Mpeg2);
  info_.max_width = kMpeg2MaxMbs * 16;
  info_.max_height = kMpeg2MaxMbs * 16;
  summary_ = core_.group() == Group::I965GM ? "Gen4 media pipeline: MPEG-2 VLD (progressive sequences, 965GM erratum)"
                                            : "Gen4 media pipeline: MPEG-2 VLD";
  return true;
}

void IntelGen4VideoCodecDevice::shutdown() {
  if (link_) {
    kernel::ScopedMutex lock(link_->mutex);
    link_->core = nullptr;
  }
  info_ = VideoCodecInfo{};
}

UniquePointer<IVideoDecoder> IntelGen4VideoCodecDevice::create_decoder(const DecoderConfig& config) {
  if (!can_decode(config.codec) || !link_) [[unlikely]] return UniquePointer<IVideoDecoder>();
  if ((config.width != 0 && config.width > info_.max_width) || (config.height != 0 && config.height > info_.max_height)) [[unlikely]]
    return UniquePointer<IVideoDecoder>();
  auto session = UniquePointer<IntelGen4Mpeg2Decoder>::make(allocator_, allocator_, link_, config);
  if (!session || session->prepare() != MemStatus::Ok) [[unlikely]] return UniquePointer<IVideoDecoder>();
  return UniquePointer<IVideoDecoder>(static_cast<UniquePointer<IntelGen4Mpeg2Decoder>&&>(session));
}

UniquePointer<IVideoEncoder> IntelGen4VideoCodecDevice::create_encoder(const EncoderConfig& config) {
  (void)config;   // the media pipeline of these chips has no encoder (Media 1)
  return UniquePointer<IVideoEncoder>();
}

}  // namespace hardware::intel_gen4
