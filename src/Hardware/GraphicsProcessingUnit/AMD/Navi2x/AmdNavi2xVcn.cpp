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

#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xVcn.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xRegisters.hpp"
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoFirmware.hpp"
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoMemory.hpp"
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoRegisters.hpp"
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoTestIbs.hpp"
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoVcn.hpp"

namespace hardware::amd_navi2x {

namespace av = amd_video;
namespace v30 = amd_video::reg::vcn30;
namespace gc = reg::gc;

namespace {

constexpr uint32_t kRingDecode = 0, kRingJpeg = 3;

// The 32-bit view of a buffer the device allocated (4 KiB aligned, a multiple of 4 bytes): try_cast checks both and fails otherwise.
bool words_of(ByteView bytes, ArrayView<uint32_t>* out) { return bytes.try_cast<uint32_t>(out); }

// A ring lies wholly below the end of the bus window (and its fence slot too).
bool in_window(const av::AmdVideoRing& ring, uint64_t end) {
  return end != 0 && ring.bus() < end && ring.bytes() <= end - ring.bus() && ring.fence_bus() < end && 4 <= end - ring.fence_bus();
}

av::IpVersion video_version(IpVersion v) { return av::IpVersion{v.major, v.minor, v.revision}; }

}  // namespace

bool vcn_indirect_sram(Chip chip, IpVersion vcn, StringView system_firmware_version) {
  if (chip != Chip::kVanGogh || vcn.major != 3 || vcn.minor != 0 || vcn.revision != 2) return true;
  return !(system_firmware_version == StringView("F7A0113") || system_firmware_version == StringView("F7A0114"));
}

const char* vcn_block_step_name(VcnBlockStep step) {
  switch (step) {
    case VcnBlockStep::kNone: return "none";
    case VcnBlockStep::kConfig: return "configuration";
    case VcnBlockStep::kMemory: return "memory";
    case VcnBlockStep::kBusWindow: return "ring outside the bus window";
    case VcnBlockStep::kPower: return "SMU power";
    case VcnBlockStep::kFirmware: return "VCN image not placed";
    case VcnBlockStep::kStart: return "VCN start";
    case VcnBlockStep::kJpegStart: return "JPEG start";
    case VcnBlockStep::kRingTest: return "ring test";
    case VcnBlockStep::kIbTest: return "IB test";
    case VcnBlockStep::kSuspend: return "suspend";
    case VcnBlockStep::kResume: return "resume";
    case VcnBlockStep::kNotReady: return "not ready";
  }
  return "unknown";
}

// ---------------------------------------------------------------------------------------------------------------------------------
// AmdNavi2xVcnInstance

AmdNavi2xVcnInstance::AmdNavi2xVcnInstance(AmdNavi2xVcnBlock& block, uint32_t index, bool with_jpeg)
    : block_(block),
      index_(index),
      with_jpeg_(with_jpeg),
      regs_(block.space_, ArrayView<const uint32_t>(bases_, 2)),
      vcn_(regs_, block.time_),
      decode_port_(regs_, v30::kUvdRbcRbRptr, vcn_, cfg_),
      encode_ports_{av::AmdVideoRegisterPort(regs_, v30::kUvdRbRptr, v30::kUvdRbWptr),
                    av::AmdVideoRegisterPort(regs_, v30::kUvdRbRptr2, v30::kUvdRbWptr2)},
      jpeg_(regs_, block.time_),
      jpeg_port_(regs_, v30::kUvdJrbcRbRptr, v30::kUvdJrbcRbWptr),
      save_(block.allocator_) {
  bases_[0] = block.id_.vcn_bases[index][0];
  bases_[1] = block.id_.vcn_bases[index][1];
  encode_rings_ = av::vcn_traits(block.version_).encode_rings;
  encode_rings_ = encode_rings_ < 2 ? encode_rings_ : 2;
}

AmdNavi2xVcnInstance::~AmdNavi2xVcnInstance() { release(); }

bool AmdNavi2xVcnInstance::fail(VcnBlockStep step, uint32_t ring) { return block_.fail(step, index_, ring); }

void AmdNavi2xVcnInstance::release() {
  power_.reset();
  if (vcpu_.valid()) block_.memory_.release(vcpu_);
  if (sram_.valid()) block_.memory_.release(sram_);
  if (test_.valid()) block_.memory_.release(test_);
  vcpu_ = sram_ = test_ = amd_fw::GpuBuffer{};
  allocated_ = false;
}

bool AmdNavi2xVcnInstance::fill_shared() {
  av::FwSharedInit init;
  init.vcn = block_.version_;
  init.apu = block_.id_.info != nullptr && block_.id_.info->apu;
  return shared_.initialize(init);
}

bool AmdNavi2xVcnInstance::allocate() {
  AmdNavi2xVcnBlock& b = block_;
  const VcnBlockConfig& c = b.config_;
  cfg_ = av::AmdVideoVcn25Config{};
  cfg_.version = b.version_;
  cfg_.instance = index_;
  cfg_.power_gating = (c.pg_flags & kPgVcn) != 0;
  cfg_.mgcg = (c.cg_flags & kCgVcnMgcg) != 0;
  cfg_.psp_load = true;
  cfg_.gb_addr_config = c.gb_addr_config;
  dpg_ = (c.pg_flags & kPgVcnDpg) != 0;
  // 9.2: with PSP loading the buffer holds the stack, the context and fw_shared; window 0 is the image the PSP placed.
  if (!av::vcn_layout(av::VcnModel::Vcn30, b.ucode_bytes_, true, 0, &cfg_.layout)) [[unlikely]] return fail(VcnBlockStep::kConfig);
  if (!b.memory_.allocate(cfg_.layout.buffer_bytes, av::kGpuPage, amd_fw::Placement::Vram, &vcpu_)) [[unlikely]]
    return fail(VcnBlockStep::kMemory);
  vcpu_.cpu.fill(0);
  cfg_.vcpu_buffer = vcpu_.gpu_address;
  const av::CacheWindow& sw = cfg_.layout.shared;
  ByteView shared_bytes;
  if (!vcpu_.cpu.try_subview(Slice(sw.offset, sw.bytes), &shared_bytes) ||
      !av::FwShared::bind(shared_bytes, av::FwSharedKind::Vcn1To3, &shared_) || !fill_shared()) [[unlikely]]
    return fail(VcnBlockStep::kMemory);
  cfg_.shared = &shared_;
  // The DPG records for the PSP (13: not on the Steam Deck firmware, which takes them through the LMA window).
  if (dpg_ && c.indirect_sram) {
    ArrayView<uint32_t> words;
    if (!b.memory_.allocate(kVcnSramBytes, av::kGpuPage, amd_fw::Placement::Vram, &sram_) || !words_of(sram_.cpu, &words)) [[unlikely]]
      return fail(VcnBlockStep::kMemory);
    cfg_.dpg_sram = words;
    cfg_.dpg_sram_address = sram_.gpu_address;
  }
  if (!b.memory_.allocate(kVcnTestPageBytes, av::kGpuPage, amd_fw::Placement::Vram, &test_)) [[unlikely]] return fail(VcnBlockStep::kMemory);
  test_.cpu.fill(0);
  // The rings (DMA memory, reached through the bus window).
  uint32_t scratch9 = 0;
  if (!av::decode_ring_regs(av::VcnModel::Vcn30, bases_[1], &decode_regs_) ||
      !av::decode_scratch9(av::VcnModel::Vcn30, bases_[1], &scratch9)) [[unlikely]]
    return fail(VcnBlockStep::kConfig);
  av::AmdVideoRingSetup ds;
  ds.flavor = av::RingFlavor::Decode;
  ds.kind = av::RingKind::Decode;
  ds.ring_bytes = kVcnRingBytes;
  ds.decode = decode_regs_;
  ds.has_test_register = true;
  ds.test_register = v30::kUvdScratch9;
  ds.test_packet_reg = scratch9;
  block_.ring_status_ = decode_.init(b.allocator_, ds);
  if (block_.ring_status_ != av::RingStatus::Ok) [[unlikely]] return fail(VcnBlockStep::kMemory, kRingDecode);
  if (!in_window(decode_, b.bus_end_)) [[unlikely]] return fail(VcnBlockStep::kBusWindow, kRingDecode);
  cfg_.ring = decode_.bus();
  cfg_.ring_bytes = decode_.bytes();
  for (uint32_t i = 0; i < encode_rings_; ++i) {
    av::AmdVideoRingSetup es;
    es.flavor = av::RingFlavor::VcnEncode;
    es.kind = av::RingKind::Encode;
    es.ring_bytes = kVcnRingBytes;
    block_.ring_status_ = encode_[i].init(b.allocator_, es);
    if (block_.ring_status_ != av::RingStatus::Ok) [[unlikely]] return fail(VcnBlockStep::kMemory, 1 + i);
    if (!in_window(encode_[i], b.bus_end_)) [[unlikely]] return fail(VcnBlockStep::kBusWindow, 1 + i);
    cfg_.encode[i] = {encode_[i].bus(), encode_[i].bytes(), 0};
  }
  if (with_jpeg_) {
    if (!av::jpeg_ring_regs(av::JpegModel::Jpeg30, &jpeg_regs_)) [[unlikely]] return fail(VcnBlockStep::kConfig, kRingJpeg);
    av::AmdVideoRingSetup js;
    js.flavor = av::RingFlavor::Jpeg;
    js.kind = av::RingKind::Jpeg;
    js.ring_bytes = kVcnRingBytes;
    js.jpeg = jpeg_regs_;
    js.has_test_register = true;
    js.test_register = v30::kUvdJpegPitch;
    block_.ring_status_ = jpeg_ring_.init(b.allocator_, js);
    if (block_.ring_status_ != av::RingStatus::Ok) [[unlikely]] return fail(VcnBlockStep::kMemory, kRingJpeg);
    if (!in_window(jpeg_ring_, b.bus_end_)) [[unlikely]] return fail(VcnBlockStep::kBusWindow, kRingJpeg);
    jpeg_cfg_ = av::AmdVideoJpegConfig{};
    jpeg_cfg_.model = av::JpegModel::Jpeg30;
    jpeg_cfg_.power_gating = (c.pg_flags & kPgJpeg) != 0;
    jpeg_cfg_.mgcg = (c.cg_flags & kCgJpegMgcg) != 0;
    jpeg_cfg_.gb_addr_config = c.gb_addr_config;
    jpeg_cfg_.ring = jpeg_ring_.bus();
    jpeg_cfg_.ring_bytes = jpeg_ring_.bytes();
  }
  allocated_ = true;
  return true;
}

void AmdNavi2xVcnInstance::attach_rings() {
  av::AmdVideoRingUse* use = power_.get();
  decode_.attach(&decode_port_, use);
  for (uint32_t i = 0; i < encode_rings_; ++i) encode_[i].attach(&encode_ports_[i], use);
  if (with_jpeg_) jpeg_ring_.attach(&jpeg_port_, use);
}

void AmdNavi2xVcnInstance::detach_rings() {
  decode_.detach();
  for (uint32_t i = 0; i < encode_rings_; ++i) encode_[i].detach();
  if (with_jpeg_) jpeg_ring_.detach();
}

bool AmdNavi2xVcnInstance::start_engines() {
  AmdNavi2xVcnBlock& b = block_;
  if (!vcn_powered_) {
    if (!b.platform_.set_vcn_power(index_, true)) [[unlikely]] return fail(VcnBlockStep::kPower);
    vcn_powered_ = true;
  }
  // A resume with nothing saved leaves the buffer cleared: fw_shared is filled again before the VCPU reads it.
  if (shared_.present_flags() == 0 && !fill_shared()) [[unlikely]] return fail(VcnBlockStep::kMemory);
  cfg_.psp_tmr = b.platform_.vcn_tmr_address(index_);
  if (cfg_.psp_tmr == 0) [[unlikely]] return fail(VcnBlockStep::kFirmware);
  if (b.config_.gb_addr_config_from_register) {
    // GB_ADDR_CONFIG (7.5) at the discovered GC segment 0 base; all ones is a device that fell off the bus.
    const uint64_t at = (uint64_t{b.id_.gc_bases.segment[0]} + gc::kGbAddrConfig.index) * 4;
    const uint32_t value = static_cast<uint32_t>(b.space_.read(at, 4));
    if (value == 0xFFFFFFFFu) [[unlikely]] {
      b.engine_status_ = av::EngineStatus::RegisterFault;
      return fail(VcnBlockStep::kStart);
    }
    cfg_.gb_addr_config = value;
    jpeg_cfg_.gb_addr_config = value;
  }
  // The encode rings start where their write pointers stand (a DPG start puts them at 0, read back below).
  for (uint32_t i = 0; i < encode_rings_; ++i) cfg_.encode[i].wptr = encode_[i].wptr();
  if (halted_) {
    // halt_engines() set the VCPU soft reset, which the start sequence does not clear (it clears the LMI resets only).
    regs_.clear_bits(v30::kUvdSoftReset, v30::kUvdSoftReset_VcpuSoftReset.mask());
    halted_ = false;
  }
  b.memory_.hdp_flush();   // fw_shared written by the CPU through the BAR
  b.engine_status_ = dpg_ ? vcn_.start_dpg(cfg_, this) : vcn_.start(cfg_);
  if (b.engine_status_ != av::EngineStatus::Ok) [[unlikely]] return fail(VcnBlockStep::kStart);
  vcn_started_ = true;
  decode_.set_wptr(regs_.read(v30::kUvdRbcRbWptr));
  // 15.3: a DPG start leaves the encode rings to the first pause, which programs them at 0; a static start put them at their pointers.
  for (uint32_t i = 0; i < encode_rings_; ++i) encode_[i].set_wptr(dpg_ ? 0 : cfg_.encode[i].wptr);
  if (with_jpeg_) {
    if (!jpeg_powered_) {
      if (!b.platform_.set_jpeg_power(true)) [[unlikely]] return fail(VcnBlockStep::kPower, kRingJpeg);
      jpeg_powered_ = true;
    }
    b.engine_status_ = jpeg_.start(jpeg_cfg_);
    if (b.engine_status_ != av::EngineStatus::Ok) [[unlikely]] return fail(VcnBlockStep::kJpegStart, kRingJpeg);
    jpeg_started_ = true;
    jpeg_ring_.set_wptr(regs_.read(v30::kUvdJrbcRbWptr));
  }
  attach_rings();
  return true;
}

bool AmdNavi2xVcnInstance::stop_engines() {
  AmdNavi2xVcnBlock& b = block_;
  detach_rings();
  if (jpeg_started_) {
    const av::EngineStatus s = jpeg_.stop(jpeg_cfg_);
    if (s != av::EngineStatus::Ok) [[unlikely]] {
      b.engine_status_ = s;
      attach_rings();
      return fail(VcnBlockStep::kSuspend, kRingJpeg);
    }
    jpeg_started_ = false;
  }
  if (jpeg_powered_) {
    if (!b.platform_.set_jpeg_power(false)) [[unlikely]] (void)fail(VcnBlockStep::kPower, kRingJpeg);   // stopped: gating is lost only
    jpeg_powered_ = false;
  }
  if (vcn_started_) {
    const av::EngineStatus s = vcn_.stop(cfg_);
    if (s != av::EngineStatus::Ok) [[unlikely]] {
      b.engine_status_ = s;
      // The VCN still runs: JPEG comes back so that the instance stays whole.
      if (with_jpeg_ && b.platform_.set_jpeg_power(true)) {
        jpeg_powered_ = true;
        if (jpeg_.start(jpeg_cfg_) == av::EngineStatus::Ok) jpeg_started_ = true;
      }
      attach_rings();
      return fail(VcnBlockStep::kSuspend);
    }
    vcn_started_ = false;
  }
  if (vcn_powered_) {
    if (!b.platform_.set_vcn_power(index_, false)) [[unlikely]] (void)fail(VcnBlockStep::kPower);
    vcn_powered_ = false;
  }
  return true;
}

bool AmdNavi2xVcnInstance::stop_or_halt() {
  if (stop_engines()) return true;
  halt_engines();
  ++block_.forced_halts_;
  return false;
}

void AmdNavi2xVcnInstance::halt_engines() {
  AmdNavi2xVcnBlock& b = block_;
  detach_rings();   // stop_engines() attached them again when it refused
  regs_.clear_fault();
  if (jpeg_started_) {
    // The JPEG stop writes the JMI soft reset first, then gates the tile; a refused stop failed on the gating. The reset holds the
    // decoder off its ring whatever the tile does.
    regs_.set_bits(v30::kUvdJmiCntl, v30::kUvdJmiCntl_SoftReset.mask());
    jpeg_started_ = false;
  }
  if (jpeg_powered_) {
    if (!b.platform_.set_jpeg_power(false)) [[unlikely]] (void)fail(VcnBlockStep::kPower, kRingJpeg);
    jpeg_powered_ = false;
  }
  if (vcn_started_) {
    if (vcn_.dpg_active()) {
      // 15.3 / 15.4 with DPG: the pause request withdrawn and the dynamic mode off, so that the register halt below is not undone by
      // the firmware's own power-up.
      regs_.clear_bits(v30::kUvdDpgPause, v30::kUvdDpgPause_NjPauseDpgReq.mask());
      regs_.clear_bits(v30::kUvdPowerStatus, v30::kUvdPowerStatus_UvdPgMode.mask() | v30::kUvdPowerStatus_StallDpgPowerUp.mask());
    }
    // 15.4 steps 3 to 6 without the waits: no new UMC requests, the VCPU off the ring arbiter, held in reset with its clock off, the
    // memory interfaces and the VCPU soft reset, the status cleared.
    regs_.set_bits(v30::kUvdLmiCtrl2, v30::kUvdLmiCtrl2_StallArbUmc.mask());
    regs_.set_bits(v30::kUvdRbArbCtrl, v30::kUvdRbArbCtrl_VcpuDis.mask());
    regs_.set_bits(v30::kUvdVcpuCntl, v30::kUvdVcpuCntl_BlkRst.mask());
    regs_.clear_bits(v30::kUvdVcpuCntl, v30::kUvdVcpuCntl_ClkEn.mask());
    regs_.set_bits(v30::kUvdSoftReset, v30::kUvdSoftReset_LmiUmcSoftReset.mask());
    regs_.set_bits(v30::kUvdSoftReset, v30::kUvdSoftReset_LmiSoftReset.mask());
    regs_.set_bits(v30::kUvdSoftReset, v30::kUvdSoftReset_VcpuSoftReset.mask());
    regs_.write(v30::kUvdStatus, 0);
    halted_ = true;
    // Step 7: the tiles gated as far as they go; a tile that does not gate only costs power now that the VCPU is held.
    (void)av::vcn_gate_tiles(regs_, b.time_, av::VcnModel::Vcn30, cfg_.power_gating);
    vcn_started_ = false;
  }
  if (vcn_powered_) {
    if (!b.platform_.set_vcn_power(index_, false)) [[unlikely]] (void)fail(VcnBlockStep::kPower);
    vcn_powered_ = false;
  }
}

bool AmdNavi2xVcnInstance::set_dpg_pause(bool pause) {
  block_.engine_status_ = vcn_.pause_dpg(cfg_, pause);
  if (block_.engine_status_ != av::EngineStatus::Ok) [[unlikely]] return false;
  // 15.3 step 4: the pause programs the encode rings with RPTR = WPTR = 0. The manager pauses only with no encode work in flight, so
  // the rings' own pointers follow.
  if (pause)
    for (uint32_t i = 0; i < encode_rings_; ++i) encode_[i].set_wptr(0);
  return true;
}

bool AmdNavi2xVcnInstance::load_dpg_sram(uint32_t instance, uint64_t address, uint32_t bytes) {
  return block_.platform_.load_vcn_sram(instance, address, bytes);
}

// JPEG 3.0 has no DPG image and VCN 3.x no MMHUB security request (those are JPEG 4.0.5+ and VCN / JPEG 5.3): never asked here.
bool AmdNavi2xVcnInstance::load_jpeg_dpg_sram(uint32_t, uint64_t, uint32_t) { return false; }
bool AmdNavi2xVcnInstance::set_mmhub_eco_security_level() { return false; }

bool AmdNavi2xVcnInstance::make_power_manager() {
  av::AmdVideoPowerSetup setup;
  setup.dpg_encode_pause = dpg_;
  setup.powered = true;
  power_ = UniquePointer<av::AmdVideoPowerManager>::make(block_.allocator_, block_.time_,
                                                              static_cast<av::AmdVideoPowerControl&>(*this), setup);
  if (!power_) [[unlikely]] return fail(VcnBlockStep::kMemory);
  bool added = power_->add_ring(decode_);
  for (uint32_t i = 0; i < encode_rings_; ++i) added = added && power_->add_ring(encode_[i]);
  if (with_jpeg_) added = added && power_->add_ring(jpeg_ring_);
  if (!added) [[unlikely]] {
    power_.reset();
    return fail(VcnBlockStep::kConfig);
  }
  return true;
}

// One ring test inside the power manager's use, as every submission is (VideoCodecs.md 15.3): with DPG the encode rings are programmed
// only by the pause that an encode use takes (a DPG start leaves them alone), and a decode use after encode work lets the pause go.
av::RingStatus AmdNavi2xVcnInstance::ring_test_in_use(av::AmdVideoRing& ring) {
  AmdNavi2xVcnBlock& b = block_;
  if (!power_) [[unlikely]] return av::RingStatus::NotReady;
  if (!power_->begin_use(ring.kind())) [[unlikely]] {
    power_->end_use(ring.kind());
    return av::RingStatus::PowerFailed;
  }
  const av::RingStatus status = ring.ring_test(regs_, b.time_);
  power_->end_use(ring.kind());
  return status;
}

bool AmdNavi2xVcnInstance::ring_tests() {
  AmdNavi2xVcnBlock& b = block_;
  b.ring_status_ = ring_test_in_use(decode_);
  if (b.ring_status_ != av::RingStatus::Ok) [[unlikely]] return fail(VcnBlockStep::kRingTest, kRingDecode);
  for (uint32_t i = 0; i < encode_rings_; ++i) {
    b.ring_status_ = ring_test_in_use(encode_[i]);
    if (b.ring_status_ != av::RingStatus::Ok) [[unlikely]] return fail(VcnBlockStep::kRingTest, 1 + i);
  }
  if (with_jpeg_) {
    b.ring_status_ = ring_test_in_use(jpeg_ring_);
    if (b.ring_status_ != av::RingStatus::Ok) [[unlikely]] return fail(VcnBlockStep::kRingTest, kRingJpeg);
  }
  return true;
}

bool AmdNavi2xVcnInstance::decode_ib_test(av::TestMessage kind, uint64_t message_offset, uint32_t slot) {
  ArrayView<uint32_t> page;
  if (!words_of(test_.cpu, &page)) [[unlikely]] return fail(VcnBlockStep::kMemory);
  ArrayView<uint32_t> message = page.subview(message_offset / 4, av::kTestMessageDwords);
  av::DwordWriter w(page.subview((kVcnTestIbs + slot * kVcnTestIbStride) / 4, kVcnTestIbStride / 4));
  if (!av::vcn_test_message(message, kind, kVcnTestHandle) || !av::decode_message_ib(w, decode_regs_, test_.gpu_address + message_offset))
    [[unlikely]]
    return fail(VcnBlockStep::kIbTest, kRingDecode);
  block_.memory_.hdp_flush();
  av::AmdVideoRingJob job;
  job.ib_address = test_.gpu_address + kVcnTestIbs + slot * kVcnTestIbStride;
  job.ib_dwords = static_cast<uint32_t>(w.position());
  block_.ring_status_ = decode_.ib_test(job, block_.time_, false);
  if (block_.ring_status_ != av::RingStatus::Ok) [[unlikely]] return fail(VcnBlockStep::kIbTest, kRingDecode);
  return true;
}

bool AmdNavi2xVcnInstance::encode_ib_test(uint32_t ring, av::TestMessage kind, uint32_t interface_version, uint32_t slot) {
  ArrayView<uint32_t> page;
  if (!words_of(test_.cpu, &page)) [[unlikely]] return fail(VcnBlockStep::kMemory);
  av::DwordWriter w(page.subview((kVcnTestIbs + slot * kVcnTestIbStride) / 4, kVcnTestIbStride / 4));
  av::EncodeTestIb ib;
  ib.interface_version = interface_version;
  ib.session_buffer = test_.gpu_address + kVcnTestSession;
  if (!av::vcn_encode_test_ib(w, av::VcnModel::Vcn30, kind, ib, false)) [[unlikely]] return fail(VcnBlockStep::kIbTest, 1 + ring);
  block_.memory_.hdp_flush();
  av::AmdVideoRingJob job;
  job.ib_address = test_.gpu_address + kVcnTestIbs + slot * kVcnTestIbStride;
  job.ib_dwords = static_cast<uint32_t>(w.position());
  block_.ring_status_ = encode_[ring].ib_test(job, block_.time_, false);
  if (block_.ring_status_ != av::RingStatus::Ok) [[unlikely]] return fail(VcnBlockStep::kIbTest, 1 + ring);
  return true;
}

bool AmdNavi2xVcnInstance::jpeg_ib_test(uint32_t slot) {
  ArrayView<uint32_t> page;
  if (!words_of(test_.cpu, &page)) [[unlikely]] return fail(VcnBlockStep::kMemory);
  av::DwordWriter w(page.subview((kVcnTestIbs + slot * kVcnTestIbStride) / 4, kVcnTestIbStride / 4));
  if (!av::jpeg_test_ib(w, jpeg_regs_)) [[unlikely]] return fail(VcnBlockStep::kIbTest, kRingJpeg);
  block_.memory_.hdp_flush();
  av::AmdVideoRingJob job;
  job.ib_address = test_.gpu_address + kVcnTestIbs + slot * kVcnTestIbStride;
  job.ib_dwords = static_cast<uint32_t>(w.position());
  block_.ring_status_ = jpeg_ring_.ib_test(job, block_.time_, false);
  if (block_.ring_status_ != av::RingStatus::Ok) [[unlikely]] return fail(VcnBlockStep::kIbTest, kRingJpeg);
  // 18 item 8: the IB wrote JPEG_PITCH.
  if (regs_.read(v30::kUvdJpegPitch) != av::kJpegIbTestValue) [[unlikely]] {
    block_.ring_status_ = av::RingStatus::TestFailed;
    return fail(VcnBlockStep::kIbTest, kRingJpeg);
  }
  return true;
}

bool AmdNavi2xVcnInstance::ib_tests() {
  if (!decode_ib_test(av::TestMessage::Create, kVcnTestCreateMessage, 0) ||
      !decode_ib_test(av::TestMessage::Destroy, kVcnTestDestroyMessage, 1)) [[unlikely]]
    return false;
  // VideoCodecs.md 8.3: the encode session is only sent with the firmware's encoder interface (none in the old version format).
  encode_tested_ = false;
  const Optional<uint32_t> iv = av::encoder_interface_version(block_.version_, av::decode_vcn_version(block_.ucode_version_));
  if (encode_rings_ > 0 && iv.has_value()) {
    for (uint32_t i = 0; i < encode_rings_; ++i) {
      if (!encode_ib_test(i, av::TestMessage::Create, iv.value(), 2 + 2 * i) ||
          !encode_ib_test(i, av::TestMessage::Destroy, iv.value(), 3 + 2 * i)) [[unlikely]]
        return false;
    }
    encode_tested_ = true;
  }
  if (with_jpeg_ && !jpeg_ib_test(6)) [[unlikely]] return false;
  return true;
}

// ---------------------------------------------------------------------------------------------------------------------------------
// AmdNavi2xVcnBlock

AmdNavi2xVcnBlock::AmdNavi2xVcnBlock(const Navi2xIdentity& id, driver::IRegisterSpace& space, driver::ITimeSource& time,
                                     IFwMemory& memory, allocators::IAllocator& allocator, IVcnPlatform& platform,
                                     const VcnBlockConfig& config)
    : id_(id), space_(space), time_(time), memory_(memory), allocator_(allocator), platform_(platform), config_(config),
      version_(video_version(id.vcn)) {}

AmdNavi2xVcnBlock::~AmdNavi2xVcnBlock() {
  hw_fini();
  sw_fini();
}

uint32_t AmdNavi2xVcnBlock::instances() const {
  uint32_t n = 0;
  for (const UniquePointer<AmdNavi2xVcnInstance>& i : instances_) n += i ? 1u : 0u;
  return n;
}

AmdNavi2xVcnInstance* AmdNavi2xVcnBlock::instance(uint32_t index) {
  return index < kVcnMaxInstances ? instances_[index].get() : nullptr;
}

bool AmdNavi2xVcnBlock::sw_init() {
  step_ = VcnBlockStep::kNone;
  engine_status_ = amd_video::EngineStatus::Ok;
  ring_status_ = amd_video::RingStatus::Ok;
  if (allocated_) [[unlikely]] return fail(VcnBlockStep::kNotReady, 0);
  const amd_video::VcnTraits traits = amd_video::vcn_traits(version_);
  // 7.10: a virtual function's VCN is started through the MMSCH, which this block does not drive.
  if (config_.virtual_function || traits.model != amd_video::VcnModel::Vcn30 || id_.vcn_present_mask == 0) [[unlikely]]
    return fail(VcnBlockStep::kConfig, 0);
  if (!platform_.vcn_image(&ucode_bytes_, &ucode_version_) || ucode_bytes_ == 0) [[unlikely]] return fail(VcnBlockStep::kFirmware, 0);
  bus_end_ = platform_.bus_window_end();
  if (bus_end_ == 0) [[unlikely]] return fail(VcnBlockStep::kConfig, 0);
  // JPEG 3.0 is one block in instance 0's space (absent on VCN 3.0.33 and when instance 0 is harvested).
  const bool jpeg = amd_video::jpeg_model(version_) == amd_video::JpegModel::Jpeg30 && traits.jpeg_rings != 0;
  for (uint32_t i = 0; i < kVcnMaxInstances && i < traits.max_instances; ++i) {
    if ((id_.vcn_present_mask & (1u << i)) == 0) continue;
    instances_[i] = UniquePointer<AmdNavi2xVcnInstance>::make(allocator_, *this, i, jpeg && i == 0);
    if (!instances_[i]) [[unlikely]] {
      sw_fini();
      return fail(VcnBlockStep::kMemory, i);
    }
    if (!instances_[i]->allocate()) [[unlikely]] {
      sw_fini();
      return false;
    }
  }
  allocated_ = true;
  return true;
}

void AmdNavi2xVcnBlock::stop_all() {
  for (UniquePointer<AmdNavi2xVcnInstance>& p : instances_) {
    if (!p) continue;
    AmdNavi2xVcnInstance& in = *p;
    // Under the power manager the engine may already be down: its state says.
    // An engine that refuses its stop is halted by force: the software teardown that follows gives its memory back.
    if (in.vcn_started_ || in.jpeg_started_ || in.vcn_powered_ || in.jpeg_powered_) (void)in.stop_or_halt();
    in.power_.reset();
  }
}

bool AmdNavi2xVcnBlock::hw_init() {
  step_ = VcnBlockStep::kNone;
  if (!allocated_ || running_) [[unlikely]] return fail(VcnBlockStep::kNotReady, 0);
  for (UniquePointer<AmdNavi2xVcnInstance>& p : instances_) {
    if (!p) continue;
    AmdNavi2xVcnInstance& in = *p;
    if (!in.start_engines() || !in.make_power_manager()) [[unlikely]] {
      stop_all();
      return false;
    }
    // The rings were attached before the power manager existed: attached again with it, the tests' submissions (and every later one)
    // go through it, so the encode tests run with DPG paused (15.3) and an idle engine is powered up first.
    in.detach_rings();
    in.attach_rings();
    if (!in.ring_tests() || !in.ib_tests()) [[unlikely]] {
      stop_all();
      return false;
    }
  }
  running_ = true;
  return true;
}

void AmdNavi2xVcnBlock::set_power_gating(bool enable) { power_gating_ = enable && running_; }

uint32_t AmdNavi2xVcnBlock::poll() {
  if (!running_ || !power_gating_) return 0;
  uint32_t down = 0;
  for (UniquePointer<AmdNavi2xVcnInstance>& p : instances_) {
    if (!p || !p->power_) continue;
    down += p->power_->poll() == amd_video::PowerEvent::PoweredDown;
  }
  return down;
}

bool AmdNavi2xVcnBlock::handle_interrupt(const amd_video::IhEntry& entry) {
  const Optional<amd_video::InterruptRoute> route = amd_video::route_interrupt(amd_video::EngineKind::Vcn, version_, entry);
  if (!route.has_value() || route.value().action != amd_video::InterruptAction::Fence) return false;
  AmdNavi2xVcnInstance* in = instance(route.value().instance);
  if (in == nullptr) [[unlikely]] return false;
  switch (route.value().ring_kind) {
    case amd_video::RingKind::Decode: (void)in->decode().process_fences(); return true;
    case amd_video::RingKind::Encode:
      if (route.value().ring >= in->encode_rings()) [[unlikely]] return false;
      (void)in->encode(route.value().ring).process_fences();
      return true;
    case amd_video::RingKind::Jpeg:
      if (!in->has_jpeg()) [[unlikely]] return false;
      (void)in->jpeg().process_fences();
      return true;
    case amd_video::RingKind::Unified: return false;
  }
  return false;
}

bool AmdNavi2xVcnBlock::suspend() {
  step_ = VcnBlockStep::kNone;
  if (!running_) return true;
  power_gating_ = false;
  amd_video::AmdVideoSuspendInfo info;
  info.engine = amd_video::VcpuEngine::Vcn;
  info.version = version_;
  for (uint32_t i = 0; i < kVcnMaxInstances; ++i) {
    AmdNavi2xVcnInstance* in = instances_[i].get();
    if (in == nullptr) continue;
    amd_video::SuspendSave what = amd_video::SuspendSave::Skipped;
    const amd_video::PowerStatus s = in->power_->suspend(in->save_, in->vcpu_.cpu, info, kVcnDrainTimeoutUs, &what);
    if (s != amd_video::PowerStatus::Ok) [[unlikely]] {
      // The instances suspended before this one come back, so the block is left as it was.
      for (uint32_t j = 0; j < i; ++j) {
        AmdNavi2xVcnInstance* back = instances_[j].get();
        if (back == nullptr) continue;
        amd_video::ResumeResult r;
        (void)back->power_->resume(back->save_, back->vcpu_.cpu, ConstByteView(), amd_video::VcpuEngine::Vcn, &r);
      }
      return fail(VcnBlockStep::kSuspend, i);
    }
  }
  running_ = false;
  return true;
}

bool AmdNavi2xVcnBlock::resume() {
  step_ = VcnBlockStep::kNone;
  if (running_ || !allocated_) return true;
  for (UniquePointer<AmdNavi2xVcnInstance>& p : instances_) {
    if (!p) continue;
    AmdNavi2xVcnInstance& in = *p;
    if (!in.power_) [[unlikely]] return fail(VcnBlockStep::kNotReady, in.index());   // never started: hardware init's job
    amd_video::ResumeResult r;
    const amd_video::PowerStatus s = in.power_->resume(in.save_, in.vcpu_.cpu, ConstByteView(), amd_video::VcpuEngine::Vcn, &r);
    if (s != amd_video::PowerStatus::Ok) [[unlikely]] {
      stop_all();
      return fail(VcnBlockStep::kResume, in.index());
    }
    // The power-up attached the rings without asking; every ring is tested again (18.6).
    if (!in.ring_tests()) [[unlikely]] {
      stop_all();
      return false;
    }
  }
  running_ = true;
  return true;
}

void AmdNavi2xVcnBlock::hw_fini() {
  if (!running_) {
    // A suspended block has its engines down already; only the power managers go.
    for (UniquePointer<AmdNavi2xVcnInstance>& p : instances_)
      if (p) p->power_.reset();
    return;
  }
  stop_all();
  running_ = false;
  power_gating_ = false;
}

void AmdNavi2xVcnBlock::sw_fini() {
  for (UniquePointer<AmdNavi2xVcnInstance>& p : instances_) p.reset();
  allocated_ = false;
}

}  // namespace hardware::amd_navi2x
