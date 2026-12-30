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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerVideoDecode.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerFifo.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerVideoSessions.hpp"
#include "Hardware/VideoCodec/ColorConvert.hpp"
#include "Utility/Move.hpp"

namespace hardware::nv_kepler {

namespace mf = nv_memfifo;
using S = NvKeplerStatus;

namespace {

constexpr uint64_t kPage = 0x1000;
constexpr uint8_t kKindPitch = 0x00;     // 9.6
constexpr uint8_t kKindGeneric = 0xfe;   // Video.md 4: every decode buffer (generic 16Bx2, uncompressed)
constexpr uint8_t kGrey = 128;
// The fence page: one word per channel, 16 bytes apart (room for the 16-byte form of a release).
constexpr uint32_t kFenceBsp = 0x00, kFenceVp = 0x10, kFencePpp = 0x20;
constexpr uint64_t kMinVram = uint64_t{16} << 20;

uint64_t round_up(uint64_t value, uint64_t align) { return (value + align - 1) & ~(align - 1); }

uint32_t load32(ConstByteView bytes, uint64_t at) {
  return uint32_t{bytes[at]} | uint32_t{bytes[at + 1]} << 8 | uint32_t{bytes[at + 2]} << 16 | uint32_t{bytes[at + 3]} << 24;
}

bool lane_engine(NvKeplerVpStage stage, NvKeplerEngineKind* kind, NvKeplerVideoEngine* engine) {
  switch (stage) {
    case NvKeplerVpStage::Bsp: *kind = NvKeplerEngineKind::Msvld; *engine = NvKeplerVideoEngine::Msvld; return true;
    case NvKeplerVpStage::Vp: *kind = NvKeplerEngineKind::Mspdec; *engine = NvKeplerVideoEngine::Mspdec; return true;
    case NvKeplerVpStage::Ppp: *kind = NvKeplerEngineKind::Msppp; *engine = NvKeplerVideoEngine::Msppp; return true;
  }
  return false;
}

}  // namespace

// ---- The core ----

NvKeplerVdCore::NvKeplerVdCore(allocators::IAllocator& allocator, driver::ITimeSource& time, kernel::Mutex* device_lock)
    : allocator_(allocator), time_(time), device_lock_(device_lock), bsp_(allocator), vp_(allocator), ppp_(allocator), sessions_(allocator) {}

bool NvKeplerVdCore::is_open() const { return __atomic_load_n(&open_, __ATOMIC_ACQUIRE); }

const NvKeplerChannel* NvKeplerVdCore::channel(NvKeplerVpStage stage) const { return lane(stage).channel.get(); }

bool NvKeplerVdCore::open_fail(const char* step) {
  close_locked();
  status_ = step;
  return false;
}

bool NvKeplerVdCore::lose(const char* message) {
  lost_ = true;
  status_ = message;
  return false;
}

uint32_t NvKeplerVdCore::fence_word(const Lane& l) const { return load32(fence_.cpu, l.fence_offset); }

bool NvKeplerVdCore::create_lane(NvKeplerVpStage stage, NvKeplerEngineKind kind, NvKeplerVideoEngine engine, uint32_t fence_offset) {
  Lane& l = lane(stage);
  NvKeplerFifoManager* fifo = device_->fifo();
  const Optional<uint32_t> runlist = fifo->engine_runlist(kind);
  if (!runlist.has_value()) [[unlikely]] return false;
  l.channel = UniquePointer<NvKeplerChannel>::make(allocator_, *fifo, *vm_);
  if (!l.channel) [[unlikely]] return false;
  NvKeplerChannelConfig cc;
  cc.runlist = runlist.value();
  cc.gpfifo_entries = 128;
  cc.push_bytes = static_cast<uint32_t>(round_up(uint64_t{config_.push_words} * 4 * 8, kPage));
  if (l.channel->create(cc) != S::Ok) [[unlikely]] {
    l.channel.reset();
    return false;
  }
  // 10.3: the engine's context, written before the channel runs anything.
  if (l.context.bind(engine, *device_->instmem(), *vm_, *l.channel) != S::Ok) [[unlikely]] return false;
  if (!l.words.resize(config_.push_words)) [[unlikely]] return false;
  l.words.view().fill(0);
  l.push.emplace(fifo->instmem().memfifo(), l.words.view());
  l.fence_offset = fence_offset;
  l.sequence = 0;
  l.codec = -1;
  return true;
}

bool NvKeplerVdCore::submit(Lane& l) {
  NvKeplerFifoManager* fifo = device_ != nullptr ? device_->fifo() : nullptr;
  if (fifo == nullptr || !fifo->ready() || fifo->suspended() || !l.channel || !l.channel->live()) [[unlikely]]
    return lose("the FIFO does not run");
  if (fifo->faulted(l.channel->id())) [[unlikely]] return lose("a video channel was recovered");
  if (l.channel->submit(l.push.value().words()) != S::Ok) [[unlikely]] return lose("a submission was refused");
  return true;
}

bool NvKeplerVdCore::open(NvKeplerDevice& device, const NvKeplerVdConfig& config) {
  kernel::ScopedMutex lock(lock_);
  if (open_) return true;
  lost_ = false;
  {
    DeviceGuard guard(device_lock_);
    if (!device.running() || device.suspended() || device.instmem() == nullptr || device.fifo() == nullptr || !device.fifo()->ready())
        [[unlikely]] {
      status_ = "the device does not run";
      return false;
    }
    static constexpr NvKeplerVideoEngine kEngines[] = {NvKeplerVideoEngine::Msvld, NvKeplerVideoEngine::Mspdec, NvKeplerVideoEngine::Msppp};
    for (const NvKeplerVideoEngine e : kEngines) {
      if (device.video(e) == nullptr) [[unlikely]] {
        status_ = "a video engine does not run (no firmware)";
        return false;
      }
    }
    const mf::NvMemFifoVram& vram = device.vram();
    const uint64_t big = uint64_t{1} << (device.instmem()->config().big_page_64k ? 16 : 17);
    const uint64_t reserved_low = device.tag_ram();
    const uint64_t reserved_high = device.instance_heap() + device.instance_heap_bytes();
    if (config.push_words < 256 || config.push_words > (1u << 16) || config.wait_us == 0 || config.vram_bytes < kMinVram ||
        (config.vram_start & (big - 1)) != 0 || config.vram_start > vram.size || config.vram_bytes > vram.size - config.vram_start ||
        (config.vram_start < reserved_high && reserved_low < config.vram_start + config.vram_bytes)) [[unlikely]] {
      status_ = "configuration out of range";
      return false;
    }
    device_ = &device;
    config_ = config;
    vram_start_ = config.vram_start;
    vram_end_ = config.vram_start + (config.vram_bytes & ~(big - 1));
    if (!vram_.reset(vram_start_, vram_end_ - vram_start_)) [[unlikely]] return open_fail("allocator set-up");
    vm_ = UniquePointer<NvKeplerVm>::make(allocator_, allocator_, *device.instmem(), &device.tags());
    if (!vm_ || vm_->initialize() != S::Ok) [[unlikely]] return open_fail("no channel VM");
    if (!allocate_locked(kPage, kKindPitch, true, fence_)) [[unlikely]] return open_fail("no fence page");
    fence_.cpu.fill(0);
    static constexpr NvKeplerVpStage kStages[] = {NvKeplerVpStage::Bsp, NvKeplerVpStage::Vp, NvKeplerVpStage::Ppp};
    static constexpr uint32_t kFences[] = {kFenceBsp, kFenceVp, kFencePpp};
    for (uint32_t i = 0; i < 3; ++i) {
      NvKeplerEngineKind kind;
      NvKeplerVideoEngine engine;
      if (!lane_engine(kStages[i], &kind, &engine) || !create_lane(kStages[i], kind, engine, kFences[i])) [[unlikely]]
        return open_fail("no video channel");
      // 3: the class on subchannel 2, then a release with no work behind it: the engine answers through its fence.
      Lane& l = lane(kStages[i]);
      mf::NvMemFifoPushWriter& push = l.push.value();
      push.reset();
      NvKeplerVpSemaphore probe;
      probe.address = fence_.va() + l.fence_offset;
      probe.payload = 1;
      if (nvk_vp_bind(push, nvk_video_facts(engine).object_class) != S::Ok || nvk_vp_release_only(push, probe) != S::Ok) [[unlikely]]
        return open_fail("the probe does not fit");
      if (!submit(l)) [[unlikely]] return open_fail("the probe was not submitted");
      l.sequence = 1;
    }
  }
  open_ = true;   // (wait() needs it)
  static constexpr NvKeplerVpStage kProbed[] = {NvKeplerVpStage::Bsp, NvKeplerVpStage::Vp, NvKeplerVpStage::Ppp};
  for (const NvKeplerVpStage stage : kProbed) {
    if (!wait(stage, 1)) [[unlikely]] {
      __atomic_store_n(&open_, false, __ATOMIC_RELEASE);
      DeviceGuard guard(device_lock_);
      return open_fail("a video engine does not answer");
    }
  }
  ++generation_;
  status_ = "ready";
  __atomic_store_n(&open_, true, __ATOMIC_RELEASE);
  return true;
}

void NvKeplerVdCore::close() {
  kernel::ScopedMutex lock(lock_);
  if (device_ == nullptr) return;
  // The sessions' buffers first (they wait for their work), then the channels and everything else.
  for (INvKeplerVdSession* session : sessions_.view()) session->engine_closed();
  __atomic_store_n(&open_, false, __ATOMIC_RELEASE);
  DeviceGuard guard(device_lock_);
  close_locked();
  status_ = "closed";
}

void NvKeplerVdCore::close_locked() {
  __atomic_store_n(&open_, false, __ATOMIC_RELEASE);
  // The channels first (10.1: disable, preempt, off the runlist, unbind), so no engine reads the memory given back below; each context
  // only after its channel (a channel on a suspended FIFO stays with the FIFO, as the 3D device's do).
  Lane* const lanes[] = {&bsp_, &vp_, &ppp_};
  for (Lane* l : lanes) {
    // A channel whose preempt hangs is recovered by the device (its engine reset) before it is destroyed again.
    if (l->channel) {
      const S retired = device_ != nullptr ? device_->retire_channel(*l->channel) : l->channel->destroy();
      if (retired != S::Ok) [[unlikely]] ++retire_failures_;
    }
    if (l->context.bound()) (void)l->context.unbind();
    l->channel.reset();
    l->push.reset();
    l->words.clear();
    l->words.shrink_to_fit();
    l->sequence = 0;
    l->codec = -1;
  }
  if (fence_.valid()) release_locked(fence_);
  if (vm_) {
    vm_->shutdown();
    vm_.reset();
  }
  device_ = nullptr;
  lost_ = false;
}

void NvKeplerVdCore::attach(INvKeplerVdSession* session) { (void)sessions_.push_back(session); }

void NvKeplerVdCore::detach(INvKeplerVdSession* session) {
  ArrayView<INvKeplerVdSession* const> all = sessions_.view();
  for (uint64_t i = 0; i < all.size(); ++i) {
    if (all[i] == session) {
      (void)sessions_.remove_at(i);
      return;
    }
  }
}

bool NvKeplerVdCore::allocate(uint64_t bytes, bool cpu, NvKeplerVdArea& out) {
  if (!open_ || lost_) [[unlikely]] return false;
  DeviceGuard guard(device_lock_);
  return allocate_locked(bytes, kKindGeneric, cpu, out);
}

bool NvKeplerVdCore::allocate_locked(uint64_t bytes, uint8_t kind, bool cpu, NvKeplerVdArea& out) {
  out = NvKeplerVdArea{};
  if (bytes == 0 || bytes > (uint64_t{1} << 34) || vm_ == nullptr || device_ == nullptr) [[unlikely]] return false;
  NvKeplerInstmem* instmem = device_->instmem();
  const uint64_t align = uint64_t{1} << (instmem->config().big_page_64k ? 16 : 17);
  const uint64_t rounded = round_up(bytes, align);
  const Optional<uint64_t> vram = vram_.allocate(rounded, align);
  if (!vram.has_value()) [[unlikely]] return false;
  out.vram = vram.value();
  out.bytes = rounded;
  NvKeplerMapRequest request;
  request.bytes = rounded;
  request.aperture = mf::NvMemFifoAperture::Vram;
  request.physical = out.vram;
  request.kind = kind;
  if (vm_->map(request, &out.map) != S::Ok) [[unlikely]] {
    release_locked(out);
    return false;
  }
  if (cpu) {
    // NVC0Fermi.md 9.8: a BAR1 mapping with the buffer's own kind, so the CPU sees what the engines see (block-linear surfaces as plain
    // 64-byte x 8-row GOBs).
    const Optional<uint64_t> bar1 = instmem->bar1_map(out.vram, rounded, kind);
    if (!bar1.has_value()) [[unlikely]] {
      release_locked(out);
      return false;
    }
    out.bar1 = bar1.value();
    out.bar1_mapped = true;
    const Optional<ByteView> view = instmem->bar1_view(out.bar1, rounded);
    if (!view.has_value()) [[unlikely]] {
      release_locked(out);
      return false;
    }
    out.cpu = view.value();
  }
  return true;
}

void NvKeplerVdCore::release(NvKeplerVdArea& area) {
  if (!area.valid()) return;
  DeviceGuard guard(device_lock_);
  release_locked(area);
}

void NvKeplerVdCore::release_locked(NvKeplerVdArea& area) {
  if (device_ != nullptr) {
    if (area.bar1_mapped && device_->instmem() != nullptr) (void)device_->instmem()->bar1_unmap(area.bar1);
    if (area.map.valid() && vm_ != nullptr) (void)vm_->unmap(&area.map);
  }
  if (area.bytes != 0) (void)vram_.release(area.vram);
  area = NvKeplerVdArea{};
}

bool NvKeplerVdCore::reached(NvKeplerVpStage stage, uint32_t value) const {
  if (!fence_.valid()) [[unlikely]] return false;
  return static_cast<int32_t>(fence_word(lane(stage)) - value) >= 0;
}

bool NvKeplerVdCore::wait(NvKeplerVpStage stage, uint32_t value) {
  if (!open_ || lost_) [[unlikely]] return false;
  const Lane& l = lane(stage);
  const uint64_t deadline = time_.now_us() + config_.wait_us;
  for (;;) {
    if (reached(stage, value)) break;
    bool faulted = false;
    {
      DeviceGuard guard(device_lock_);
      NvKeplerFifoManager* fifo = device_ != nullptr ? device_->fifo() : nullptr;
      faulted = fifo == nullptr || !l.channel || fifo->faulted(l.channel->id());
    }
    if (faulted) [[unlikely]] return lose("a video channel was recovered");
    if (time_.now_us() > deadline) [[unlikely]] return lose("a video fence did not arrive");
    time_.delay_us(10);
  }
  ++fences_;
  return true;
}

// ---- The H.264 session ----

NvKeplerH264Decoder::NvKeplerH264Decoder(allocators::IAllocator& allocator, const SharedPointer<NvKeplerVdCore>& core, const DecoderConfig& config)
    : core_(core), config_(config), parser_(allocator), slices_(allocator), nv12_(allocator), out_(allocator) {
  h264::PictureInfo* slots[kSlots];
  for (uint32_t i = 0; i < kSlots; ++i) slots[i] = &infos_[i];
  dpb_.attach(slots, static_cast<int>(kSlots));
}

NvKeplerH264Decoder::~NvKeplerH264Decoder() {
  if (!attached_) return;
  NvKeplerVdCore::Lease lease(*core_);
  release_buffers();
  core_->detach(this);
}

bool NvKeplerH264Decoder::prepare() {
  if (config_.codec != VideoCodec::H264) [[unlikely]] return false;
  if (config_.output != PixelFormat::Bgra8888 && config_.output != PixelFormat::I420 && config_.output != PixelFormat::Nv12) [[unlikely]]
    return false;
  if (!config_.codec_config.empty() && !parser_.configure(config_.codec_config)) [[unlikely]] return false;
  NvKeplerVdCore::Lease lease(*core_);
  if (!lease.usable()) [[unlikely]] return false;
  core_->attach(this);
  attached_ = true;
  return true;
}

// The core closes (with its lock held): the buffers go, the pictures that referred to them too; decoding starts again at an IDR picture.
void NvKeplerH264Decoder::engine_closed() {
  release_buffers();
  dpb_.reset();
  parser_.reset();
  waiting_for_idr_ = true;
}

void NvKeplerH264Decoder::release_buffers() {
  if (buffers_ && generation_ == core_->generation() && sequence_ != 0) {
    // Nothing goes while an engine may still use it: the last frame's VP stage (it ran after every earlier one).
    (void)core_->wait(NvKeplerVpStage::Vp, pair_vp_[(sequence_ - 1) & 1]);
  }
  NvKeplerVdArea* const areas[] = {&bitstream_[0], &bitstream_[1], &intermediate_[0], &intermediate_[1], &reference_, &luma_, &chroma_};
  for (NvKeplerVdArea* a : areas) {
    if (buffers_ && generation_ == core_->generation()) core_->release(*a);
    *a = NvKeplerVdArea{};
  }
  buffers_ = false;
  for (uint32_t i = 0; i < kSlots; ++i) {
    slot_ready_[i] = false;
    slot_stale_[i] = false;
    infos_[i].has_memory = false;
  }
  pair_used_[0] = pair_used_[1] = false;
}

bool NvKeplerH264Decoder::configure(const h264::Sps& sps) {
  if (sps.mb_w < 1 || sps.mb_h < 1 || (sps.chroma_format_idc != 0 && sps.chroma_format_idc != 1)) [[unlikely]] return false;
  Geometry g;
  g.mb_width = static_cast<uint32_t>(sps.mb_w);
  g.mb_height = static_cast<uint32_t>(sps.mb_h);
  const uint32_t coded_w = g.mb_width * 16, coded_h = g.mb_height * 16;
  if (sps.crop_l < 0 || sps.crop_r < 0 || sps.crop_t < 0 || sps.crop_b < 0) [[unlikely]] return false;
  const uint64_t crop_w = static_cast<uint64_t>(sps.crop_l) + static_cast<uint64_t>(sps.crop_r);
  const uint64_t crop_h = static_cast<uint64_t>(sps.crop_t) + static_cast<uint64_t>(sps.crop_b);
  if (crop_w >= coded_w || crop_h >= coded_h) [[unlikely]] return false;
  g.width = coded_w - static_cast<uint32_t>(crop_w);
  g.height = coded_h - static_cast<uint32_t>(crop_h);
  g.crop_left = static_cast<uint32_t>(sps.crop_l);
  g.crop_top = static_cast<uint32_t>(sps.crop_t);
  g.monochrome = sps.chroma_format_idc == 0;
  g.full_range = sps.full_range;
  // Video.md 4 for the coded size with the most references the engine takes, and the output surfaces of 8.
  NvKeplerVpLayout layout;
  NvKeplerVpOutput output;
  if (nvk_vp_layout(NvKeplerVpCodec::H264, coded_w, coded_h, kNvKeplerVpMaxH264References, &layout) != S::Ok ||
      nvk_vp_output(coded_w, coded_h, &output) != S::Ok) [[unlikely]]
    return false;
  release_buffers();
  geometry_ = g;
  layout_ = layout;
  output_ = output;
  configured_ = true;
  return true;
}

NvKeplerStatus NvKeplerH264Decoder::ensure_buffers(uint64_t stream_bytes) {
  if (buffers_ && generation_ != core_->generation()) [[unlikely]] {
    // The core was opened again since: the old buffers are gone with it.
    NvKeplerVdArea* const areas[] = {&bitstream_[0], &bitstream_[1], &intermediate_[0], &intermediate_[1], &reference_, &luma_, &chroma_};
    for (NvKeplerVdArea* a : areas) *a = NvKeplerVdArea{};
    buffers_ = false;
  }
  bool grown = false;
  NvKeplerVpLayout fitted = layout_;
  const S fit = nvk_vp_fit_stream(fitted, stream_bytes, &grown);
  if (fit != S::Ok) [[unlikely]] return fit;
  if (buffers_ && !grown) return S::Ok;
  if (buffers_) {
    // A bigger picture: new bitstream and intermediate buffers once the engines are done with the old ones (the slots stay).
    if (sequence_ != 0 && !core_->wait(NvKeplerVpStage::Vp, pair_vp_[(sequence_ - 1) & 1])) [[unlikely]] return S::DeviceLost;
    for (uint32_t i = 0; i < 2; ++i) {
      core_->release(bitstream_[i]);
      core_->release(intermediate_[i]);
    }
    pair_used_[0] = pair_used_[1] = false;
    layout_ = fitted;
    for (uint32_t i = 0; i < 2; ++i) {
      if (!core_->allocate(layout_.bitstream_bytes, true, bitstream_[i]) || !core_->allocate(layout_.intermediate_bytes, false, intermediate_[i]))
          [[unlikely]] {
        release_buffers();
        return S::OutOfMemory;
      }
    }
    return S::Ok;
  }
  layout_ = fitted;
  generation_ = core_->generation();
  buffers_ = true;   // (release_buffers() gives back what was made)
  bool ok = true;
  for (uint32_t i = 0; i < 2 && ok; ++i)
    ok = core_->allocate(layout_.bitstream_bytes, true, bitstream_[i]) && core_->allocate(layout_.intermediate_bytes, false, intermediate_[i]);
  ok = ok && core_->allocate(layout_.reference_bytes, false, reference_) && core_->allocate(output_.luma.bytes(), true, luma_) &&
       core_->allocate(output_.chroma.bytes(), true, chroma_);
  if (!ok) [[unlikely]] {
    release_buffers();
    return S::OutOfMemory;
  }
  for (uint32_t i = 0; i < kSlots; ++i) infos_[i].has_memory = true;
  sequence_ = 0;
  return S::Ok;
}

bool NvKeplerH264Decoder::reuse_pair(uint32_t pair) {
  if (!pair_used_[pair]) return true;
  if (!core_->wait(NvKeplerVpStage::Vp, pair_vp_[pair])) [[unlikely]] return false;
  // 7: the firmware's word on the frame that used the pair last (a damaged stream is concealed, and counted).
  NvKeplerVpFrameStatus status;
  if (nvk_vp_read_status(bitstream_[pair].cpu.subview(kNvKeplerVpStatus, kNvKeplerVpStatusBytes), pair_sequence_[pair], &status) != S::Ok ||
      !status.bsp_ok() || !status.vp_ok()) [[unlikely]]
    ++error_reports_;
  pair_used_[pair] = false;
  return true;
}

bool NvKeplerH264Decoder::prepare_non_existing(void* context, h264::PictureInfo* frame, const h264::PictureInfo* previous) {
  (void)previous;
  NvKeplerH264Decoder& self = *static_cast<NvKeplerH264Decoder*>(context);
  if (frame == nullptr || frame->slot < 0 || static_cast<uint32_t>(frame->slot) >= kSlots) [[unlikely]] return false;
  // 8.2.5.2 leaves the samples open: the slot keeps what it holds (not stale: a conforming stream does not predict from it). It is never
  // output.
  frame->has_memory = self.buffers_;
  self.slot_stale_[frame->slot] = false;
  return true;
}

SubmitResult NvKeplerH264Decoder::submit(const VideoPacket& packet) {
  NvKeplerVdCore::Lease lease(*core_);
  if (!attached_) [[unlikely]] {
    ++stats_.errors;
    return SubmitResult::Invalid;
  }
  if (dpb_.output_ready()) return SubmitResult::Full;
  if (!parser_.parse(packet.data, &slices_)) [[unlikely]] {
    ++stats_.errors;
    return SubmitResult::Invalid;
  }
  ArrayView<const H264Slice> all = slices_.view();
  if (!all.empty()) {
    const H264Slice& first = all[0];
    const h264::Sps* sps = parser_.sps_for(first.header);
    if (sps == nullptr) [[unlikely]] {
      ++stats_.errors;
      return SubmitResult::Invalid;
    }
    if (!configured_ || geometry_.mb_width != static_cast<uint32_t>(sps->mb_w) || geometry_.mb_height != static_cast<uint32_t>(sps->mb_h) ||
        geometry_.monochrome != (sps->chroma_format_idc == 0)) {
      // Nothing decodes before the first IDR picture (an I picture will do), and a new size needs new buffers: what is decoded at the old
      // size goes out first.
      if (!configured_ && !first.header.idr() && first.header.type != h264::kSliceI) [[unlikely]] {
        ++stats_.errors;
        return SubmitResult::Invalid;
      }
      dpb_.bump_output(true);
      if (dpb_.output_ready()) {
        parser_.reset();   // the packet comes again
        return SubmitResult::Full;
      }
      dpb_.set_sps(sps);
      dpb_.clear_pictures();
      if (!configure(*sps)) [[unlikely]] {
        configured_ = false;
        ++stats_.errors;
        return SubmitResult::Invalid;
      }
    }
  }
  uint64_t i = 0;
  const uint64_t n = all.size();
  while (i < n) {
    uint64_t j = i + 1;
    while (j < n && !all[j].starts_picture) ++j;
    decode_picture(packet.data, all.subview(i, j - i), packet.pts_us);
    i = j;
  }
  ++stats_.packets;
  stats_.bytes += packet.data.size();
  return SubmitResult::Accepted;
}

void NvKeplerH264Decoder::decode_picture(ConstByteView access_unit, ArrayView<const H264Slice> group, int64_t pts) {
  const H264Slice& first = group[0];
  const h264::Sps* sps = parser_.sps_for(first.header);
  const h264::Pps* pps = parser_.pps_for(first.header);
  if (sps == nullptr || pps == nullptr) [[unlikely]] {
    ++stats_.errors;
    return;
  }
  if (waiting_for_idr_ && !first.header.idr() && first.header.type != h264::kSliceI) return;
  if (!configured_ || geometry_.mb_width != static_cast<uint32_t>(sps->mb_w) || geometry_.mb_height != static_cast<uint32_t>(sps->mb_h))
      [[unlikely]] {
    ++stats_.errors;   // a size change inside one packet
    return;
  }
  dpb_.set_sps(sps);
  // The engine's stream: every slice behind a start code, then the end sequence.
  uint64_t stream = kNvKeplerVpEndBytes;
  for (const H264Slice& s : group) stream += 3 + s.nal_size;
  const bool usable = core_->is_open();
  S status = usable ? ensure_buffers(stream) : S::BadState;
  // The gap's frames that get no slot are left out, as in the CPU decoder.
  if (!dpb_.fill_frame_num_gap(first.header, &NvKeplerH264Decoder::prepare_non_existing, this)) [[unlikely]] ++stats_.errors;
  h264::PictureInfo* cur = dpb_.begin_picture(first.header, pts);
  if (cur == nullptr) [[unlikely]] {
    ++stats_.errors;
    return;
  }
  // A picture the engines do not decode still takes its place in the buffer (and comes out grey), as in the CPU decoder.
  waiting_for_idr_ = false;
  cur->has_memory = buffers_;
  if (status == S::Ok) status = decode_locked(access_unit, group, *sps, *pps, *cur);
  const uint32_t slot = static_cast<uint32_t>(cur->slot);
  if (status == S::Ok) {
    // A frame, or a field of a frame whose first field (when decoded first) came from the engines too.
    slot_ready_[slot] = !dpb_.second_field() || slot_ready_[slot];
    slot_stale_[slot] = dpb_.second_field() && slot_stale_[slot];
    ++decoded_;
  } else {
    ++failed_;
    slot_ready_[slot] = false;
    slot_stale_[slot] = true;
  }
  dpb_.finish_picture(group[group.size() - 1].header);
}

NvKeplerStatus NvKeplerH264Decoder::decode_locked(ConstByteView access_unit, ArrayView<const H264Slice> group, const h264::Sps& sps,
                                                  const h264::Pps& pps, h264::PictureInfo& cur) {
  if (pps.num_slice_groups != 1 || group.size() > 0x1fff || cur.slot < 0 || static_cast<uint32_t>(cur.slot) >= kSlots) [[unlikely]]
    return S::Unsupported;   // FMO (Baseline slice groups) is not in the protocol
  for (const H264Slice& s : group) {
    if (s.nal_size == 0 || s.nal_offset > access_unit.size() || s.nal_size > access_unit.size() - s.nal_offset) [[unlikely]] return S::BadArgument;
  }
  const uint32_t pair = sequence_ & 1;
  if (!reuse_pair(pair)) [[unlikely]] return S::DeviceLost;
  const h264::SliceHeader& h = group[0].header;
  NvKeplerVpH264Picture p;
  p.chroma_format_idc = static_cast<uint8_t>(sps.chroma_format_idc);
  p.log2_max_frame_num_minus4 = static_cast<uint8_t>(sps.log2_max_frame_num - 4);
  p.pic_order_cnt_type = static_cast<uint8_t>(sps.poc_type);
  p.log2_max_pic_order_cnt_lsb_minus4 = static_cast<uint8_t>(sps.log2_max_poc_lsb - 4);
  p.delta_pic_order_always_zero = sps.delta_pic_order_always_zero;
  p.frame_mbs_only = sps.frame_mbs_only;
  p.mb_adaptive_frame_field = sps.mbaff;
  p.direct_8x8_inference = sps.direct_8x8_inference;
  p.entropy_coding_mode = pps.cabac;
  p.bottom_field_pic_order_in_frame_present = pps.bottom_field_pic_order;
  p.num_ref_idx_l0_active_minus1 = static_cast<uint8_t>(pps.num_ref_idx_default[0] - 1);
  p.num_ref_idx_l1_active_minus1 = static_cast<uint8_t>(pps.num_ref_idx_default[1] - 1);
  p.weighted_pred = pps.weighted_pred;
  p.weighted_bipred_idc = static_cast<uint8_t>(pps.weighted_bipred_idc);
  p.pic_init_qp_minus26 = static_cast<int8_t>(pps.pic_init_qp - 26);
  p.chroma_qp_index_offset = static_cast<int8_t>(pps.chroma_qp_offset[0]);
  p.second_chroma_qp_index_offset = static_cast<int8_t>(pps.chroma_qp_offset[1]);
  p.deblocking_filter_control_present = pps.deblocking_control;
  p.redundant_pic_cnt_present = pps.redundant_pic_cnt_present;
  p.transform_8x8_mode = pps.transform_8x8;
  p.constrained_intra_pred = pps.constrained_intra_pred;
  p.field_pic = h.field_pic;
  p.bottom_field = h.bottom_field;
  p.second_field = dpb_.second_field();
  p.is_reference = h.nal_ref_idc != 0;
  p.frame_num = static_cast<uint32_t>(h.frame_num);
  p.target_slot = static_cast<uint8_t>(cur.slot);
  p.top_poc = dpb_.top_poc();
  p.bottom_poc = dpb_.bottom_poc();
  // Raster order, as the parameter sets give them (see the status file: the order the firmware wants is not documented).
  const h264::ParameterSets* sets = parser_.parameter_sets();
  if (sets == nullptr) [[unlikely]] return S::BadState;
  sets->effective_scaling(sps, pps, p.scaling4x4, p.scaling8x8);

  bool intra = true;
  for (const H264Slice& s : group) intra = intra && s.header.type == h264::kSliceI;
  // 6.2: every picture the buffer keeps for reference, but the frame being decoded (its other field is the target slot itself).
  NvKeplerVpH264Reference refs[kNvKeplerVpMaxH264References];
  uint8_t ref_slots[kNvKeplerVpMaxH264References];
  uint32_t count = 0;
  for (uint32_t i = 0; i < kSlots; ++i) {
    const h264::PictureInfo& r = infos_[i];
    if (!r.in_use || !r.is_ref || i == static_cast<uint32_t>(cur.slot)) continue;
    if (count == kNvKeplerVpMaxH264References) [[unlikely]] return S::Unsupported;
    // A reference the engines did not decode (the core was closed, or its picture failed): its slot holds another picture's samples, or
    // none. An inter picture is not sent with it (it comes out grey, as the reference did); an intra one does not read it.
    if (slot_stale_[i] && !intra) [[unlikely]] return S::BadArgument;
    NvKeplerVpH264Reference& e = refs[count];
    e = NvKeplerVpH264Reference{};
    e.slot = static_cast<uint8_t>(i);
    e.long_term = r.is_long;
    e.field_coded = r.field_coded;
    e.top_is_reference = !r.field_coded && r.field_ref[0] != 0;
    e.bottom_is_reference = !r.field_coded && r.field_ref[1] != 0;
    e.top_marking = r.field_coded && (r.decoded & 1) != 0 ? r.field_ref[0] : 0;
    e.bottom_marking = r.field_coded && (r.decoded & 2) != 0 ? r.field_ref[1] : 0;
    e.top_poc = r.top_poc;
    e.bottom_poc = r.bottom_poc;
    e.frame_idx = static_cast<uint32_t>(r.is_long ? r.long_term_idx : r.frame_num);
    ref_slots[count] = e.slot;
    ++count;
  }
  p.references = ArrayView<const NvKeplerVpH264Reference>(refs, count);

  NvKeplerVpInterSizes sizes;
  S s = nvk_vp_inter_sizes(layout_, static_cast<uint32_t>(group.size()), &sizes);
  if (s != S::Ok) [[unlikely]] return s;
  const ByteView bs = bitstream_[pair].cpu;
  const uint64_t stream_bytes = layout_.bitstream_bytes - kNvKeplerVpStream;
  uint64_t at = 0;
  for (const H264Slice& slice : group) {
    ByteView to;
    if (!bs.try_subview(kNvKeplerVpStream + at, 3 + slice.nal_size, &to)) [[unlikely]] return S::BadArgument;
    to[0] = 0;
    to[1] = 0;
    to[2] = 1;
    if (!to.subview(3).copy_from(access_unit.subview(slice.nal_offset, slice.nal_size))) [[unlikely]] return S::BadArgument;
    at += 3 + slice.nal_size;
  }
  if (at + 16 > stream_bytes) [[unlikely]] return S::BadArgument;
  s = nvk_vp_end_sequence(bs.subview(kNvKeplerVpStream + at, kNvKeplerVpEndBytes), NvKeplerVpCodec::H264);
  if (s == S::Ok) s = nvk_vp_bsp_h264(bs.first(0x100), layout_, p);
  if (s == S::Ok) s = nvk_vp_stream_parameters(bs.subview(kNvKeplerVpStreamParameters, 0x100), static_cast<uint32_t>(at + 16));
  if (s == S::Ok) s = nvk_vp_vp_h264(bs.subview(kNvKeplerVpVpPicture, kNvKeplerVpVpPictureBytes), layout_, sizes, p);
  if (s != S::Ok) [[unlikely]] return s;
  bs.subview(kNvKeplerVpStatus, kNvKeplerVpStatusBytes).fill(0);

  // 5.4 on MSVLD, then 6.3 on MSPDEC behind BSP's fence (Video.md 9: the strict order).
  const uint32_t sequence = sequence_;
  NvKeplerVpBspJob bsp;
  bsp.codec = NvKeplerVpCodec::H264;
  bsp.layout = &layout_;
  bsp.bitstream = bitstream_[pair].va();
  bsp.intermediate = intermediate_[pair].va();
  bsp.slices = static_cast<uint32_t>(group.size());
  bsp.sequence = sequence;
  uint32_t bsp_done = 0, vp_done = 0;
  s = core_->run(NvKeplerVpStage::Bsp, NvKeplerVpCodec::H264, NvKeplerVpStage::Bsp, 0,
                 [&](mf::NvMemFifoPushWriter& push, const NvKeplerVpSemaphore& sem) {
                   bsp.semaphore = sem;
                   return nvk_vp_bsp_submit(push, bsp);
                 },
                 &bsp_done);
  if (s != S::Ok) [[unlikely]] return s;
  NvKeplerVpVpJob vp;
  vp.codec = NvKeplerVpCodec::H264;
  vp.layout = &layout_;
  vp.bitstream = bitstream_[pair].va();
  vp.intermediate = intermediate_[pair].va();
  vp.references = reference_.va();
  vp.slices = static_cast<uint32_t>(group.size());
  vp.sequence = sequence;
  vp.target_slot = static_cast<uint32_t>(cur.slot);
  vp.reference_slots = ArrayView<const uint8_t>(ref_slots, count);
  s = core_->run(NvKeplerVpStage::Vp, NvKeplerVpCodec::H264, NvKeplerVpStage::Bsp, bsp_done,
                 [&](mf::NvMemFifoPushWriter& push, const NvKeplerVpSemaphore& sem) {
                   vp.semaphore = sem;
                   return nvk_vp_vp_submit(push, vp);
                 },
                 &vp_done);
  if (s != S::Ok) [[unlikely]] {
    // BSP ran: the pair is in use until it is done, which the next VP release after it says. Wait for BSP itself instead.
    (void)core_->wait(NvKeplerVpStage::Bsp, bsp_done);
    return s;
  }
  pair_vp_[pair] = vp_done;
  pair_sequence_[pair] = sequence;
  pair_used_[pair] = true;
  slot_vp_[cur.slot] = vp_done;
  ++sequence_;
  return S::Ok;
}

bool NvKeplerH264Decoder::read_picture(uint32_t slot, const h264::PictureInfo& picture) {
  (void)picture;
  if (!buffers_ || generation_ != core_->generation() || !core_->is_open() || slot >= kSlots || !slot_ready_[slot]) return false;
  // 8 on MSPPP behind the VP fence of the picture, into the one pair of output surfaces, then read back through their kinded mapping.
  NvKeplerVpPppJob job;
  job.codec = NvKeplerVpCodec::H264;
  job.layout = &layout_;
  job.output = &output_;
  job.references = reference_.va();
  job.slot = slot;
  job.luma = luma_.va();
  job.chroma = chroma_.va();
  job.sequence = sequence_;
  uint32_t done = 0;
  const S s = core_->run(NvKeplerVpStage::Ppp, NvKeplerVpCodec::H264, NvKeplerVpStage::Vp, slot_vp_[slot],
                         [&](mf::NvMemFifoPushWriter& push, const NvKeplerVpSemaphore& sem) {
                           job.semaphore = sem;
                           return nvk_vp_ppp_submit(push, job);
                         },
                         &done);
  if (s != S::Ok || !core_->wait(NvKeplerVpStage::Ppp, done)) [[unlikely]] return false;
  const Geometry& g = geometry_;
  const VideoFormat& f = nv12_.format();
  const uint32_t chroma_bytes = ((g.width + 1) / 2) * 2;
  if (nvk_vp_read_fields(luma_.cpu, output_.luma, g.crop_left, g.crop_top, g.width, g.height, nv12_.plane(0), f.plane_stride(0)) != S::Ok)
      [[unlikely]]
    return false;
  if (g.monochrome) {
    nv12_.plane(1).fill(kGrey);
    return true;
  }
  return nvk_vp_read_fields(chroma_.cpu, output_.chroma, g.crop_left & ~1u, g.crop_top / 2, chroma_bytes, (g.height + 1) / 2, nv12_.plane(1),
                            f.plane_stride(1)) == S::Ok;
}

bool NvKeplerH264Decoder::receive(VideoFrame* frame) {
  NvKeplerVdCore::Lease lease(*core_);
  h264::PictureInfo* p = dpb_.take_output();
  if (p == nullptr || !configured_) return false;
  const Geometry& g = geometry_;
  if (!nv12_.allocate({g.width, g.height, PixelFormat::Nv12})) [[unlikely]] {
    ++stats_.errors;
    return false;
  }
  const bool read = p->slot >= 0 && read_picture(static_cast<uint32_t>(p->slot), *p);
  if (!read) {
    // A picture without an engine picture behind it (counted when it failed): mid-grey.
    nv12_.plane(0).fill(kGrey);
    nv12_.plane(1).fill(kGrey);
  }
  const int64_t pts = p->pts;
  const bool keyframe = p->keyframe;
  dpb_.release_returned();
  VideoFrame in = nv12_.frame(pts, keyframe);
  in.limited_range = !g.full_range;
  if (!out_.allocate({g.width, g.height, config_.output}) || !convert_frame(in, out_)) [[unlikely]] {
    ++stats_.errors;
    return false;
  }
  *frame = out_.frame(pts, keyframe);
  frame->limited_range = in.limited_range && config_.output != PixelFormat::Bgra8888;
  ++stats_.frames;
  return true;
}

void NvKeplerH264Decoder::reset() {
  NvKeplerVdCore::Lease lease(*core_);
  dpb_.reset();
  waiting_for_idr_ = true;
  parser_.reset();
}

VideoFormat NvKeplerH264Decoder::output_format() const {
  VideoFormat f;
  if (configured_) {
    f.width = geometry_.width;
    f.height = geometry_.height;
    f.pixel_format = config_.output;
  }
  return f;
}

VideoCodecStatistics NvKeplerH264Decoder::statistics() const {
  VideoCodecStatistics s = stats_;
  s.errors += failed_ + error_reports_;
  return s;
}

// ---- The codec device ----

NvKeplerVideoCodec::NvKeplerVideoCodec(allocators::IAllocator& allocator, const SharedPointer<NvKeplerVdCore>& core, PciAddress location,
                                       uint64_t vram_bytes)
    : allocator_(allocator), core_(core), location_(location), vram_bytes_(vram_bytes) {
  const NvKeplerVpLimits h264 = nvk_vp_limits(NvKeplerVpCodec::H264);
  info_.hardware_engine = true;
  info_.accelerated = true;
  // MPEG-1 streams are VideoCodec::Mpeg2 (the CPU decoder below the session reads both).
  const uint32_t codecs = codec_mask(VideoCodec::H264) | codec_mask(VideoCodec::Mpeg2) | codec_mask(VideoCodec::Vc1);
  info_.accelerated_decode_codecs = codecs;
  info_.decode_codecs = codecs;
  info_.max_width = h264.max_width;
  info_.max_height = h264.max_height;
}

UniquePointer<IVideoDecoder> NvKeplerVideoCodec::create_decoder(const DecoderConfig& config) {
  if (!core_->is_open() || !can_decode(config.codec) || config.width > info_.max_width || config.height > info_.max_height) [[unlikely]]
    return UniquePointer<IVideoDecoder>();
  if (config.codec == VideoCodec::Mpeg2) {
    UniquePointer<NvKeplerMpeg12Decoder> session = UniquePointer<NvKeplerMpeg12Decoder>::make(allocator_, allocator_, core_, config);
    if (!session || !session->prepare()) [[unlikely]] return UniquePointer<IVideoDecoder>();
    return UniquePointer<IVideoDecoder>(util::move(session));
  }
  if (config.codec == VideoCodec::Vc1) {
    UniquePointer<NvKeplerVc1Decoder> session = UniquePointer<NvKeplerVc1Decoder>::make(allocator_, allocator_, core_, config);
    if (!session || !session->prepare()) [[unlikely]] return UniquePointer<IVideoDecoder>();
    return UniquePointer<IVideoDecoder>(util::move(session));
  }
  UniquePointer<NvKeplerH264Decoder> session = UniquePointer<NvKeplerH264Decoder>::make(allocator_, allocator_, core_, config);
  if (!session || !session->prepare()) [[unlikely]] return UniquePointer<IVideoDecoder>();
  return UniquePointer<IVideoDecoder>(util::move(session));
}

// MSENC (Video.md 10): no source describes its interface, so nothing is offered.
UniquePointer<IVideoEncoder> NvKeplerVideoCodec::create_encoder(const EncoderConfig& config) {
  (void)config;
  return UniquePointer<IVideoEncoder>();
}

bool NvKeplerVideoCodec::gpu_location(PciAddress* out) const {
  if (out == nullptr) [[unlikely]] return false;
  *out = location_;
  return true;
}

const char* NvKeplerVideoCodec::firmware_status() const { return core_->is_open() ? "NVIDIA video firmware running" : core_->status(); }

}  // namespace hardware::nv_kepler
