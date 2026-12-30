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
#include "Hardware/GraphicsProcessingUnit/AMD/Navi4x/AmdNavi4xVideo.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi4x/AmdNavi4xInterrupts.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi4x/AmdNavi4xNbif.hpp"
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoCatalog.hpp"
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoInterrupt.hpp"
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoMemory.hpp"
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoPackets.hpp"
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoRegisters.hpp"
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoTestIbs.hpp"

namespace hardware::amd_navi4x {

namespace av = amd_video;

namespace {

constexpr av::IpVersion kVcn500{5, 0, 0};
constexpr uint32_t kDoorbellBase32 = kVcnDoorbellBase << 1;   // D: the first 32-bit doorbell of VCN instance 0 (4.2)
constexpr uint32_t kTestSession = 1;                           // the dummy session handle of the IB test (0 means no session)
// The IB tests' memory: the message in the first 4 KiB, the IB in the second.
constexpr uint64_t kTestMemoryBytes = 8192, kTestIbOffset = 4096;
constexpr uint32_t kTestIbWords = 256;

// The CPU view of a page-aligned buffer as dwords: DmaBuffer memory and the host's GPU buffers are 4 KiB aligned, so the cast is aligned;
// the callers keep the buffer alive for as long as the view is used and pass a range inside it.
ArrayView<uint32_t> words_of(ByteView bytes, uint64_t offset, uint64_t count) {
  return ArrayView<uint32_t>(reinterpret_cast<uint32_t*>(bytes.data() + offset), count);
}
ArrayView<uint32_t> words_of(const driver::DmaBuffer& buffer, uint64_t offset, uint64_t count) {
  return words_of(buffer.view(), offset, count);
}

// An SRAM image buffer for a DPG start (kDpgSramBytes in GTT, cleared). False: no memory.
[[nodiscard]] bool allocate_sram(IAmdNavi4xVideoHost& host, amd_fw::GpuBuffer* out) {
  if (!host.allocate_vcpu(kDpgSramBytes, out)) [[unlikely]] return false;
  if (out->cpu.size() < kDpgSramBytes) [[unlikely]] return false;   // the caller gives it back (valid())
  out->cpu.fill(0);
  return true;
}

amd_fw::SmuStatus power(IAmdNavi4xVideoHost& host, VideoPower which, uint32_t instance) { return host.video_power(which, instance); }

}  // namespace

const char* video_step_name(VideoStep step) {
  switch (step) {
    case VideoStep::kNone: return "running";
    case VideoStep::kAbsent: return "absent";
    case VideoStep::kBadFirmware: return "bad firmware";
    case VideoStep::kConfig: return "bad configuration";
    case VideoStep::kAperture: return "outside the system aperture";
    case VideoStep::kNoSmu: return "no SMU";
    case VideoStep::kPower: return "power-up refused";
    case VideoStep::kOutOfMemory: return "out of memory";
    case VideoStep::kDoorbell: return "doorbell routing";
    case VideoStep::kVcnStart: return "VCN start";
    case VideoStep::kRingTest: return "VCN ring test";
    case VideoStep::kIbTest: return "VCN IB test";
    case VideoStep::kJpegStart: return "JPEG start";
    case VideoStep::kJpegRingTest: return "JPEG ring test";
    case VideoStep::kJpegIbTest: return "JPEG IB test";
    case VideoStep::kNotReady: return "not ready";
  }
  return "failed";
}

// --- the engines ----------------------------------------------------------------------------------------------------------------------------------

struct AmdNavi4xVideo::Instance {
  Instance(driver::IRegisterSpace& space, driver::ITimeSource& time, const VideoInstanceInput& input, av::AmdVideoDoorbells& doorbells,
           uint32_t doorbell)
      : base_count(input.base_count < kVcnSegments ? input.base_count : kVcnSegments),
        regs(space, ArrayView<const uint32_t>(bases, base_count)),
        vcn(regs, time),
        port(regs, av::reg::vcn50::kUvdRbRptr, doorbells, doorbell) {
    for (uint32_t i = 0; i < base_count; ++i) bases[i] = input.bases[i];
  }

  uint32_t bases[kVcnSegments] = {};
  uint32_t base_count;
  av::AmdVideoRegisters regs;
  av::AmdVideoVcn4 vcn;
  av::AmdVideoDoorbellPort port;
  av::AmdVideoRing ring;
  av::FwShared shared;
  amd_fw::GpuBuffer vcpu;
  amd_fw::GpuBuffer sram;   // the DPG SRAM image (PSP present), else empty
  av::AmdVideoVcn4Config config;
  bool powered = false, started = false, routed = false;
};

struct AmdNavi4xVideo::Jpeg {
  Jpeg(av::AmdVideoRegisters& registers, driver::ITimeSource& time, av::AmdVideoDoorbells& doorbells)
      : regs(registers), jpeg(registers, time), port(registers, av::reg::vcn50::kUvdJrbcRbRptr, doorbells, jpeg_doorbell()) {}

  av::AmdVideoRegisters& regs;   // instance 0's: JPEG 5.0.0 is one block on the VCN register bases
  av::AmdVideoJpeg jpeg;
  av::AmdVideoDoorbellPort port;
  av::AmdVideoRing ring;
  av::AmdVideoJpegConfig config;
  av::JpegRingRegs ring_regs;
  amd_fw::GpuBuffer sram;          // the DPG SRAM image (DPG with a PSP), else empty
  av::DpgSramRecorder recorder;    // over `sram`
  bool powered = false, started = false;
};

AmdNavi4xVideo::AmdNavi4xVideo(AmdNavi4xMmio& mmio, driver::IRegisterSpace& doorbells, allocators::IAllocator& allocator,
                               IAmdNavi4xVideoHost& host)
    : mmio_(mmio), space_(mmio), doorbells_(doorbells), allocator_(allocator), host_(host) {}

uint32_t AmdNavi4xVideo::unified_doorbell(uint32_t instance) {
  const Optional<uint32_t> index = av::doorbell_index(kVcn500, av::RingKind::Unified, instance, 0, false, kDoorbellBase32);
  return index ? *index : 0;
}

uint32_t AmdNavi4xVideo::jpeg_doorbell() {
  const Optional<uint32_t> index = av::doorbell_index(kVcn500, av::RingKind::Jpeg, 0, 0, false, kDoorbellBase32);
  return index ? *index : 0;
}

void AmdNavi4xVideo::write32(uint32_t index, uint32_t value) {
  const uint64_t offset = uint64_t{index} * 4;
  if (offset + 4 > doorbells_.length()) [[unlikely]] return;   // outside the doorbell BAR: dropped (the ring test then fails)
  doorbells_.write32(offset, value);
}

VideoStep AmdNavi4xVideo::set_firmware(ConstByteView file, VideoReport* report) {
  VideoReport local;
  VideoReport& r = report ? *report : local;
  r = VideoReport();
  file_ = ConstByteView();
  image_ = ConstByteView();
  header_ = av::FirmwareHeader();
  r.firmware = av::parse_firmware_header(file, &header_);
  ConstByteView image;
  if (r.firmware == av::FirmwareError::None && !av::firmware_image(file, header_, av::EngineKind::Vcn, &image)) [[unlikely]]
    r.firmware = av::FirmwareError::UcodeOutside;
  if (r.firmware == av::FirmwareError::None && image.empty()) [[unlikely]] r.firmware = av::FirmwareError::Truncated;
  if (r.firmware != av::FirmwareError::None) [[unlikely]] {
    header_ = av::FirmwareHeader();
    r.step = VideoStep::kBadFirmware;
    return r.step;
  }
  file_ = file;
  image_ = image;
  return VideoStep::kNone;
}

uint32_t AmdNavi4xVideo::instances_running() const {
  uint32_t n = 0;
  for (const UniquePointer<Instance>& in : instance_) n += in && in->started;
  return n;
}

av::AmdVideoRing* AmdNavi4xVideo::unified_ring(uint32_t instance) const {
  if (instance >= kMaxVcnInstances || !instance_[instance] || !instance_[instance]->started) return nullptr;
  return &instance_[instance]->ring;
}

av::AmdVideoRing* AmdNavi4xVideo::jpeg_ring() const { return jpeg_ && jpeg_->started ? &jpeg_->ring : nullptr; }

bool AmdNavi4xVideo::vcn_dpg(uint32_t instance) const {
  return instance < kMaxVcnInstances && instance_[instance] && instance_[instance]->started && instance_[instance]->vcn.dpg_active();
}

uint32_t AmdNavi4xVideo::vcn_dpg_sram_bytes(uint32_t instance) const {
  return vcn_dpg(instance) ? instance_[instance]->vcn.dpg_sram_bytes() : 0;
}

bool AmdNavi4xVideo::jpeg_dpg() const { return jpeg_ && jpeg_->started && jpeg_->config.dpg; }

uint32_t AmdNavi4xVideo::jpeg_dpg_sram_bytes() const { return jpeg_dpg() && jpeg_->sram.valid() ? jpeg_->recorder.bytes() : 0; }

bool AmdNavi4xVideo::in_window(uint64_t bus, uint64_t bytes) const {
  // The engine reaches bus address b at MC address b through the identity window [0, agp_end] (AmdNavi4xMemory.hpp).
  return bytes != 0 && bus <= inputs_.agp_end && bytes - 1 <= inputs_.agp_end - bus;
}

VideoStep AmdNavi4xVideo::fail(VideoStep step, VideoReport& r) {
  stop();
  release();
  r.step = step;
  return step;
}

VideoStep AmdNavi4xVideo::start(const VideoInputs& inputs, VideoReport* report) {
  VideoReport local;
  VideoReport& r = report ? *report : local;
  r = VideoReport();
  if (running() || suspended_) [[unlikely]] {
    r.step = VideoStep::kNotReady;
    return r.step;
  }
  release();
  inputs_ = inputs;
  const VideoStep step = bring_up(r);
  if (step == VideoStep::kNone) client_up();
  return step;
}

uint32_t AmdNavi4xVideo::codec_instance() const {
  for (uint32_t i = 0; i < kMaxVcnInstances; ++i) {
    if (instance_[i] && instance_[i]->started) return i;
  }
  return kMaxVcnInstances;
}

void AmdNavi4xVideo::client_up() {
  if (client_ != nullptr && work_ != nullptr && running()) client_->video_up(*this, *work_);
}

void AmdNavi4xVideo::client_down() {
  if (client_ != nullptr) client_->video_down();
}

VideoStep AmdNavi4xVideo::bring_up(VideoReport& r) {
  bool any = false;
  for (const VideoInstanceInput& in : inputs_.instance) any |= in.present;
  // Absent: nothing to do and nothing failed (a part without VCN 5.0.0, a fully harvested one, or no firmware file).
  if (!(inputs_.vcn == kVcn500) || !any || image_.empty()) {
    r.step = VideoStep::kAbsent;
    return r.step;
  }
  if (inputs_.psp_load && inputs_.psp_tmr == 0) [[unlikely]] return fail(VideoStep::kConfig, r);
  if (!inputs_.agp_identity) [[unlikely]] return fail(VideoStep::kAperture, r);
  if (!test_memory_.allocate(allocator_, kTestMemoryBytes, 4096, driver::DmaZone::Below4G)) [[unlikely]]
    return fail(VideoStep::kOutOfMemory, r);
  if (!in_window(test_memory_.bus(), kTestMemoryBytes)) [[unlikely]] return fail(VideoStep::kAperture, r);
  for (uint32_t i = 0; i < kMaxVcnInstances; ++i) {
    if (!inputs_.instance[i].present) continue;
    r.instance = i;
    const VideoStep step = start_instance(i, r);
    if (step != VideoStep::kNone) [[unlikely]] return step;
  }
  r.instance = 0;
  // JPEG 5.0.0 sits on instance 0's bases: without instance 0 (harvested) there is no JPEG block to start.
  if (instance_[0]) {
    const VideoStep step = start_jpeg(r);
    if (step != VideoStep::kNone) [[unlikely]] return step;
  }
  __atomic_store_n(&running_, true, __ATOMIC_RELEASE);
  return VideoStep::kNone;
}

VideoStep AmdNavi4xVideo::start_instance(uint32_t index, VideoReport& r) {
  const VideoInstanceInput& input = inputs_.instance[index];
  if (input.base_count < 2) [[unlikely]] return fail(VideoStep::kConfig, r);   // the VCN 5.0 registers are in segment 1
  const uint32_t doorbell = unified_doorbell(index);
  if (doorbell == 0) [[unlikely]] return fail(VideoStep::kConfig, r);
  instance_[index] = UniquePointer<Instance>::make(allocator_, space_, mmio_.time(), input, doorbell_sink(), doorbell);
  if (!instance_[index]) [[unlikely]] return fail(VideoStep::kOutOfMemory, r);
  Instance& in = *instance_[index];

  // 1: the tile (VideoCodecs 4.4).
  r.smu = power(host_, VideoPower::kVcnUp, index);
  if (r.smu != amd_fw::SmuStatus::Ok) [[unlikely]]
    return fail(r.smu == amd_fw::SmuStatus::NotSupported ? VideoStep::kNoSmu : VideoStep::kPower, r);
  in.powered = true;

  // 2: the VCPU buffer (9.2) and fw_shared.
  av::VcnLayout layout;
  if (!av::vcn_layout(av::VcnModel::Vcn50, static_cast<uint32_t>(image_.size()), inputs_.psp_load, 0, &layout)) [[unlikely]]
    return fail(VideoStep::kConfig, r);
  if (!host_.allocate_vcpu(layout.buffer_bytes, &in.vcpu)) [[unlikely]] return fail(VideoStep::kOutOfMemory, r);
  if (in.vcpu.cpu.size() < layout.buffer_bytes) [[unlikely]] return fail(VideoStep::kOutOfMemory, r);
  in.vcpu.cpu.fill(0);
  if (!inputs_.psp_load) {
    if (layout.firmware_part < image_.size()) [[unlikely]] return fail(VideoStep::kConfig, r);
    if (!in.vcpu.cpu.first(image_.size()).copy_from(image_)) [[unlikely]] return fail(VideoStep::kConfig, r);
  }
  ByteView shared_view;
  if (!in.vcpu.cpu.try_subview(layout.shared.offset, layout.shared.bytes, &shared_view)) [[unlikely]]
    return fail(VideoStep::kConfig, r);
  if (!av::FwShared::bind(shared_view, av::FwSharedKind::Vcn5, &in.shared) || !init_shared(in)) [[unlikely]]
    return fail(VideoStep::kConfig, r);

  // 3: the unified ring, inside the identity window, and its doorbell range.
  av::AmdVideoRingSetup setup;
  setup.flavor = av::RingFlavor::VcnEncode;
  setup.kind = av::RingKind::Unified;
  setup.ring_bytes = kVideoRingBytes;
  r.ring = in.ring.init(allocator_, setup);
  if (r.ring != av::RingStatus::Ok) [[unlikely]]
    return fail(r.ring == av::RingStatus::NoMemory ? VideoStep::kOutOfMemory : VideoStep::kConfig, r);
  if (!in_window(in.ring.bus(), in.ring.bytes())) [[unlikely]] return fail(VideoStep::kAperture, r);
  // Section 4: entry 4 routes instance 0's pair, entry 5 instance 1's (64-bit index 0x188 + 4 x instance, 8 dwords).
  const uint32_t pair = kVcnDoorbellBase + 4 * index;
  const S2aStatus routed = index == 0 ? s2a_program_vcn0(mmio_, pair) : s2a_program_entry5(mmio_, S2aSecondEngine::kVcn1, pair);
  if (routed != S2aStatus::kOk) [[unlikely]] return fail(VideoStep::kDoorbell, r);
  in.routed = true;

  // 4: the DPG start (7.7, Sequences 4.2), or the start without DPG (7.8).
  av::AmdVideoVcn4Config& c = in.config;
  c.version = kVcn500;
  c.instance = index;
  c.power_gating = true;
  c.vcpu_buffer = in.vcpu.gpu_address;
  c.layout = layout;
  c.psp_load = inputs_.psp_load;
  c.psp_tmr = inputs_.psp_tmr;
  c.shared = &in.shared;
  c.gb_addr_config = inputs_.gb_addr_config;
  c.ring = in.ring.bus();
  c.ring_bytes = in.ring.bytes();
  c.doorbell = doorbell;
  av::AmdVideoPsp* psp = inputs_.vcn_dpg ? host_.video_psp() : nullptr;
  if (psp != nullptr) {   // indirect: the PSP replays the records; otherwise they go through the LMA window
    if (!allocate_sram(host_, &in.sram)) [[unlikely]] return fail(VideoStep::kOutOfMemory, r);
    c.dpg_sram = words_of(in.sram.cpu, 0, kDpgSramBytes / 4);
    c.dpg_sram_address = in.sram.gpu_address;
  }
  r.engine = inputs_.vcn_dpg ? in.vcn.start_dpg(c, psp) : in.vcn.start(c, nullptr);
  if (r.engine != av::EngineStatus::Ok) [[unlikely]] return fail(VideoStep::kVcnStart, r);
  in.started = true;
  in.ring.set_wptr(in.vcn.ring_wptr());
  in.ring.attach(&in.port, nullptr);

  // 5: the ring and IB tests (18 items 6 and 8).
  r.ring = in.ring.ring_test(in.regs, mmio_.time());
  if (r.ring != av::RingStatus::Ok) [[unlikely]] return fail(VideoStep::kRingTest, r);
  return unified_ib_test(in, r);
}

bool AmdNavi4xVideo::init_shared(Instance& in) {
  av::FwSharedInit init;
  init.vcn = kVcn500;
  init.apu = false;   // every Navi 4x is a discrete GPU
  return in.shared.initialize(init);
}

VideoStep AmdNavi4xVideo::unified_ib_test(Instance& in, VideoReport& r) {
  // The create and the destroy message of a dummy H.264 session, each in a unified decode IB with its signature.
  const av::TestMessage kinds[] = {av::TestMessage::Create, av::TestMessage::Destroy};
  for (const av::TestMessage kind : kinds) {
    test_memory_.view().fill(0);
    if (!av::vcn_test_message(words_of(test_memory_, 0, av::kTestMessageDwords), kind, kTestSession)) [[unlikely]]
      return fail(VideoStep::kConfig, r);
    av::DwordWriter w(words_of(test_memory_, kTestIbOffset, kTestIbWords));
    if (!av::unified_message_ib(w, test_memory_.bus(), true) || !w.ok()) [[unlikely]] return fail(VideoStep::kConfig, r);
    test_memory_.clean();
    av::AmdVideoRingJob job;
    job.ib_address = test_memory_.bus() + kTestIbOffset;
    job.ib_dwords = static_cast<uint32_t>(w.position());
    r.ring = in.ring.ib_test(job, mmio_.time(), false);
    if (r.ring != av::RingStatus::Ok) [[unlikely]] return fail(VideoStep::kIbTest, r);
  }
  return VideoStep::kNone;
}

VideoStep AmdNavi4xVideo::start_jpeg(VideoReport& r) {
  Instance& owner = *instance_[0];
  jpeg_ = UniquePointer<Jpeg>::make(allocator_, owner.regs, mmio_.time(), doorbell_sink());
  if (!jpeg_) [[unlikely]] return fail(VideoStep::kOutOfMemory, r);
  Jpeg& j = *jpeg_;
  r.smu = power(host_, VideoPower::kJpegUp, 0);
  if (r.smu != amd_fw::SmuStatus::Ok) [[unlikely]]
    return fail(r.smu == amd_fw::SmuStatus::NotSupported ? VideoStep::kNoSmu : VideoStep::kPower, r);
  j.powered = true;

  av::AmdVideoRingSetup setup;
  setup.flavor = av::RingFlavor::Jpeg;
  setup.kind = av::RingKind::Jpeg;
  setup.ring_bytes = kVideoRingBytes;
  if (!av::jpeg_ring_regs(av::JpegModel::Jpeg50, &setup.jpeg)) [[unlikely]] return fail(VideoStep::kConfig, r);
  j.ring_regs = setup.jpeg;
  setup.has_test_register = true;
  setup.test_register = av::reg::vcn50::kUvdJpegPitch;
  r.ring = j.ring.init(allocator_, setup);
  if (r.ring != av::RingStatus::Ok) [[unlikely]]
    return fail(r.ring == av::RingStatus::NoMemory ? VideoStep::kOutOfMemory : VideoStep::kConfig, r);
  if (!in_window(j.ring.bus(), j.ring.bytes())) [[unlikely]] return fail(VideoStep::kAperture, r);

  av::AmdVideoJpegConfig& c = j.config;
  c.model = av::JpegModel::Jpeg50;
  c.power_gating = true;
  c.gb_addr_config = inputs_.gb_addr_config;
  c.ring = j.ring.bus();
  c.ring_bytes = j.ring.bytes();
  c.doorbell = true;
  c.doorbell_index = jpeg_doorbell();
  c.dpg = inputs_.jpeg_dpg;
  c.instance = 0;
  av::AmdVideoPsp* psp = c.dpg ? host_.video_psp() : nullptr;
  if (psp != nullptr) {   // the five records into the image the PSP replays as JPEG_RAM; without a PSP through the LMA window
    if (!allocate_sram(host_, &j.sram)) [[unlikely]] return fail(VideoStep::kOutOfMemory, r);
    j.recorder = av::DpgSramRecorder(words_of(j.sram.cpu, 0, kDpgSramBytes / 4));
    c.sram = &j.recorder;
    c.psp = psp;
    c.sram_address = j.sram.gpu_address;
  }
  r.engine = j.jpeg.start(c);
  if (r.engine != av::EngineStatus::Ok) [[unlikely]] return fail(VideoStep::kJpegStart, r);
  j.started = true;
  j.ring.set_wptr(j.jpeg.read_wptr(av::JpegModel::Jpeg50));
  j.ring.attach(&j.port, nullptr);

  r.ring = j.ring.ring_test(j.regs, mmio_.time());
  if (r.ring != av::RingStatus::Ok) [[unlikely]] return fail(VideoStep::kJpegRingTest, r);
  return jpeg_ib_test(r);
}

VideoStep AmdNavi4xVideo::jpeg_ib_test(VideoReport& r) {
  Jpeg& j = *jpeg_;
  test_memory_.view().fill(0);
  av::DwordWriter w(words_of(test_memory_, kTestIbOffset, kTestIbWords));
  if (!av::jpeg_test_ib(w, j.ring_regs) || !w.ok()) [[unlikely]] return fail(VideoStep::kConfig, r);
  test_memory_.clean();
  av::AmdVideoRingJob job;
  job.ib_address = test_memory_.bus() + kTestIbOffset;
  job.ib_dwords = static_cast<uint32_t>(w.position());
  r.ring = j.ring.ib_test(job, mmio_.time(), false);
  if (r.ring != av::RingStatus::Ok) [[unlikely]] return fail(VideoStep::kJpegIbTest, r);
  // The IB wrote JPEG_PITCH; the ring test left the seed there.
  j.regs.clear_fault();
  const uint32_t pitch = j.regs.read(av::reg::vcn50::kUvdJpegPitch);
  if (j.regs.fault() || pitch != av::kJpegIbTestValue) [[unlikely]] {
    r.ring = av::RingStatus::TestFailed;
    return fail(VideoStep::kJpegIbTest, r);
  }
  return VideoStep::kNone;
}

void AmdNavi4xVideo::stop_jpeg() {
  if (!jpeg_) return;
  Jpeg& j = *jpeg_;
  j.ring.detach();
  if (j.started) (void)j.jpeg.stop(j.config);   // Busy (a wait ran out): the island is powered down below all the same
  j.started = false;
  (void)j.ring.abandon_all();
  if (j.powered) (void)power(host_, VideoPower::kJpegDown, 0);
  j.powered = false;
}

void AmdNavi4xVideo::stop_instance(Instance& in) {
  in.ring.detach();
  if (in.started) (void)in.vcn.stop(in.config);
  in.started = false;
  (void)in.ring.abandon_all();
  if (in.routed) s2a_disable(mmio_, &in == instance_[0].get() ? S2aEntry::kVcn0 : S2aEntry::kVcn1OrVpe);
  in.routed = false;
  if (in.powered) (void)power(host_, VideoPower::kVcnDown, in.config.instance);
  in.powered = false;
}

// --- 15.5 hang recovery --------------------------------------------------------------------------------------------------------------------------

VideoStep AmdNavi4xVideo::stop_failed(VideoStep step, VideoReport& r) {
  stop();   // the buffers stay: a submitter may still hold a ring (release() is the owner's)
  r.step = step;
  return step;
}

VideoStep AmdNavi4xVideo::reset_vcn(uint32_t index, uint64_t now_us, VideoReport* report, uint32_t* failed) {
  VideoReport local;
  VideoReport& r = report ? *report : local;
  r = VideoReport();
  r.instance = index;
  uint32_t local_failed = 0;
  uint32_t& lost = failed ? *failed : local_failed;
  lost = 0;
  if (!running() || index >= kMaxVcnInstances || !instance_[index] || !instance_[index]->started) [[unlikely]] {
    r.step = VideoStep::kNotReady;
    return r.step;
  }
  // The upper interface's sessions on this instance end before its ring is taken away; it comes back after a recovery that worked.
  const bool codec = index == codec_instance();
  if (codec) client_down();
  Instance& in = *instance_[index];
  in.ring.detach();
  // The stop of 15.4 (a hung engine may refuse it: its waits run out, Busy), then the tile powered down and up again, which resets it.
  (void)in.vcn.stop(in.config);
  in.started = false;
  (void)power(host_, VideoPower::kVcnDown, index);
  in.powered = false;
  r.smu = power(host_, VideoPower::kVcnUp, index);
  if (r.smu != amd_fw::SmuStatus::Ok) [[unlikely]]
    return stop_failed(r.smu == amd_fw::SmuStatus::NotSupported ? VideoStep::kNoSmu : VideoStep::kPower, r);
  in.powered = true;
  // fw_shared as before the first boot (the firmware's own state is gone with the reset; on the direct path the code is still in the
  // buffer: the VCPU does not write its code window).
  if (!init_shared(in)) [[unlikely]] return stop_failed(VideoStep::kConfig, r);
  av::AmdVideoPsp* psp = nullptr;
  if (!in.config.dpg_sram.empty()) {
    psp = host_.video_psp();
    if (psp == nullptr) [[unlikely]] return stop_failed(VideoStep::kVcnStart, r);   // the security OS that replays the image is gone
  }
  r.engine = inputs_.vcn_dpg ? in.vcn.start_dpg(in.config, psp) : in.vcn.start(in.config, nullptr);
  if (r.engine != av::EngineStatus::Ok) [[unlikely]] return stop_failed(VideoStep::kVcnStart, r);
  in.started = true;
  in.ring.set_wptr(in.vcn.ring_wptr());
  in.ring.attach(&in.port, nullptr);
  r.ring = in.ring.ring_test(in.regs, mmio_.time());
  if (r.ring != av::RingStatus::Ok) [[unlikely]] return stop_failed(VideoStep::kRingTest, r);
  // The job the engine hung on fails; the later ones run again.
  r.ring = in.ring.recover(true, now_us, &lost);
  if (r.ring != av::RingStatus::Ok) [[unlikely]] return stop_failed(VideoStep::kRingTest, r);
  __atomic_fetch_add(&resets_, 1, __ATOMIC_RELAXED);
  if (codec) client_up();
  return VideoStep::kNone;
}

VideoStep AmdNavi4xVideo::reset_jpeg(uint64_t now_us, VideoReport* report, uint32_t* failed) {
  VideoReport local;
  VideoReport& r = report ? *report : local;
  r = VideoReport();
  uint32_t local_failed = 0;
  uint32_t& lost = failed ? *failed : local_failed;
  lost = 0;
  if (!running() || !jpeg_ || !jpeg_->started) [[unlikely]] {
    r.step = VideoStep::kNotReady;
    return r.step;
  }
  Jpeg& j = *jpeg_;
  j.ring.detach();
  // JPEG 5.0.0: stop and start of the whole block (VideoCodecs 7.9, 15.5), with its power message around it.
  (void)j.jpeg.stop(j.config);
  j.started = false;
  (void)power(host_, VideoPower::kJpegDown, 0);
  j.powered = false;
  r.smu = power(host_, VideoPower::kJpegUp, 0);
  if (r.smu != amd_fw::SmuStatus::Ok) [[unlikely]]
    return stop_failed(r.smu == amd_fw::SmuStatus::NotSupported ? VideoStep::kNoSmu : VideoStep::kPower, r);
  j.powered = true;
  if (j.config.sram != nullptr) {
    j.config.psp = host_.video_psp();
    if (j.config.psp == nullptr) [[unlikely]] return stop_failed(VideoStep::kJpegStart, r);
  }
  r.engine = j.jpeg.start(j.config);
  if (r.engine != av::EngineStatus::Ok) [[unlikely]] return stop_failed(VideoStep::kJpegStart, r);
  j.started = true;
  j.ring.set_wptr(j.jpeg.read_wptr(av::JpegModel::Jpeg50));
  j.ring.attach(&j.port, nullptr);
  r.ring = j.ring.ring_test(j.regs, mmio_.time());
  if (r.ring != av::RingStatus::Ok) [[unlikely]] return stop_failed(VideoStep::kJpegRingTest, r);
  r.ring = j.ring.recover(true, now_us, &lost);
  if (r.ring != av::RingStatus::Ok) [[unlikely]] return stop_failed(VideoStep::kJpegRingTest, r);
  __atomic_fetch_add(&resets_, 1, __ATOMIC_RELAXED);
  return VideoStep::kNone;
}

uint32_t AmdNavi4xVideo::check_hangs(uint64_t now_us, VideoReport* report) {
  uint32_t restarted = 0;
  for (uint32_t i = 0; i < kMaxVcnInstances && running(); ++i) {
    if (!instance_[i] || !instance_[i]->started || !instance_[i]->ring.timed_out(now_us)) continue;
    if (reset_vcn(i, now_us, report) != VideoStep::kNone) [[unlikely]] return restarted;
    ++restarted;
  }
  if (running() && jpeg_ && jpeg_->started && jpeg_->ring.timed_out(now_us)) {
    if (reset_jpeg(now_us, report) != VideoStep::kNone) [[unlikely]] return restarted;
    ++restarted;
  }
  return restarted;
}

void AmdNavi4xVideo::stop() {
  client_down();   // before any ring goes (suspend() comes here too)
  __atomic_store_n(&running_, false, __ATOMIC_RELEASE);
  // 15.4: JPEG before the VCN instance whose registers it shares.
  stop_jpeg();
  for (uint32_t i = kMaxVcnInstances; i-- > 0;) {
    if (instance_[i]) stop_instance(*instance_[i]);
  }
}

void AmdNavi4xVideo::release() {
  if (jpeg_ && jpeg_->sram.valid()) host_.release_vcpu(jpeg_->sram);
  jpeg_.reset();
  for (UniquePointer<Instance>& in : instance_) {
    if (in && in->vcpu.valid()) host_.release_vcpu(in->vcpu);
    if (in && in->sram.valid()) host_.release_vcpu(in->sram);
    in.reset();
  }
  test_memory_.release();
}

void AmdNavi4xVideo::suspend() {
  if (!running()) return;
  stop();
  suspended_ = true;
}

VideoStep AmdNavi4xVideo::resume(VideoReport* report, const VideoInputs* inputs) {
  VideoReport local;
  VideoReport& r = report ? *report : local;
  r = VideoReport();
  if (!suspended_) [[unlikely]] {
    r.step = VideoStep::kNotReady;
    return r.step;
  }
  suspended_ = false;
  release();
  if (inputs != nullptr) inputs_ = *inputs;
  const VideoStep step = bring_up(r);
  if (step == VideoStep::kNone) client_up();
  return step;
}

bool AmdNavi4xVideo::handle_interrupt(const amd_core::IvEntry& iv) {
  if (!running()) return false;
  av::IhEntry e;
  if (iv.client == ih_client::kVcn) {
    e.client = av::IhClient::Vcn;
  } else if (iv.client == ih_client::kVcn1) {
    e.client = av::IhClient::Vcn1;
  } else {
    return false;
  }
  e.source = iv.source;
  const Optional<av::InterruptRoute> route = av::route_interrupt(av::EngineKind::Vcn, inputs_.vcn, e);
  if (!route) return false;
  switch (route->action) {
    case av::InterruptAction::Ignore: return true;
    case av::InterruptAction::Poison:
      // The RAS core that would report the block and reset the engine does not exist yet (status file): counted.
      __atomic_fetch_add(&poison_interrupts_, 1, __ATOMIC_RELAXED);
      return true;
    case av::InterruptAction::Fence: break;
  }
  av::AmdVideoRing* ring = route->ring_kind == av::RingKind::Jpeg ? jpeg_ring() : unified_ring(route->instance);
  if (ring == nullptr) return false;
  __atomic_fetch_add(&fence_interrupts_, 1, __ATOMIC_RELAXED);
  (void)ring->process_fences();
  return true;
}

}  // namespace hardware::amd_navi4x
