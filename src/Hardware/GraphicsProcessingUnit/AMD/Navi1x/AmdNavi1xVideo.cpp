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

#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xVideo.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xIh.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xWords.hpp"
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoMemory.hpp"
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoPackets.hpp"

namespace hardware::amd_navi1x {

namespace {

using amd_video::EngineStatus;

constexpr uint32_t kAllOnes = 0xFFFFFFFFu;
constexpr uint32_t kRingTestReads = 100'000;   // 18.6: every 1 us for up to 100 ms

}  // namespace

const char* video_step_name(VideoStep step) {
  switch (step) {
    case VideoStep::kNone: return "none";
    case VideoStep::kAbsent: return "no VCN";
    case VideoStep::kVirtualFunction: return "virtual function (MMSCH start not built)";
    case VideoStep::kNoFirmware: return "VCN image not loaded by the PSP";
    case VideoStep::kPower: return "SMU power-up refused";
    case VideoStep::kOutOfMemory: return "out of memory";
    case VideoStep::kConfig: return "configuration refused";
    case VideoStep::kVcnStart: return "VCN start";
    case VideoStep::kJpegStart: return "JPEG start";
    case VideoStep::kDecodeRingTest: return "decode ring test";
    case VideoStep::kEncodeRingTest: return "encode ring test";
    case VideoStep::kJpegRingTest: return "JPEG ring test";
    case VideoStep::kNotReady: return "already started";
  }
  return "?";
}

Optional<uint32_t> video_doorbell(VideoRing ring, bool virtual_function) {
  switch (ring) {
    case VideoRing::kDecode: return amd_video::doorbell_index(kVcnVersion, amd_video::RingKind::Decode, 0, 0, virtual_function, kVcnDoorbell);
    case VideoRing::kEncode0: return amd_video::doorbell_index(kVcnVersion, amd_video::RingKind::Encode, 0, 0, virtual_function, kVcnDoorbell);
    case VideoRing::kEncode1:
      // 13: one encode ring under SR-IOV.
      if (virtual_function) return {};
      return amd_video::doorbell_index(kVcnVersion, amd_video::RingKind::Encode, 0, 1, false, kVcnDoorbell);
    case VideoRing::kJpeg: return amd_video::doorbell_index(kVcnVersion, amd_video::RingKind::Jpeg, 0, 0, virtual_function, kVcnDoorbell);
  }
  return {};
}

uint32_t vcn_doorbell_range_value(bool enable) {
  using namespace reg::nbio;
  return enable ? (kBifMmsch0DoorbellRange_Offset.place(kVcnDoorbell) | kBifMmsch0DoorbellRange_Size.place(kVcnDoorbellRangeSize)) : 0;
}

Optional<VideoRing> route_video_interrupt(const amd_core::IvEntry& iv) {
  if (iv.client != ih_client::kVcn) return {};
  amd_video::IhEntry entry;
  entry.client = amd_video::IhClient::Vcn;
  entry.source = iv.source;
  const Optional<amd_video::InterruptRoute> route = amd_video::route_interrupt(amd_video::EngineKind::Vcn, kVcnVersion, entry);
  if (!route.has_value() || route->action != amd_video::InterruptAction::Fence) return {};
  switch (route->ring_kind) {
    case amd_video::RingKind::Decode: return VideoRing::kDecode;
    case amd_video::RingKind::Encode:
      if (route->ring == 0) return VideoRing::kEncode0;
      if (route->ring == 1) return VideoRing::kEncode1;
      return {};
    case amd_video::RingKind::Jpeg: return VideoRing::kJpeg;
    case amd_video::RingKind::Unified: return {};
  }
  return {};
}

AmdNavi1xVideo::AmdNavi1xVideo(driver::IRegisterSpace& registers, driver::IRegisterSpace& doorbells, driver::ITimeSource& time,
                               IAmdNavi1xGpuMemory& memory, IAmdNavi1xVideoPower& power)
    : registers_(registers), doorbells_(doorbells), time_(time), memory_(memory), power_(power),
      regs_(registers, ArrayView<const uint32_t>(bases_, kVcnSegments)), vcn_(regs_, time), jpeg_(regs_, time) {}

VideoStep AmdNavi1xVideo::fail(VideoStep step, VideoReport& report) {
  report.step = step;
  stop();
  return step;
}

bool AmdNavi1xVideo::allocate(uint64_t bytes, amd_fw::GpuBuffer* out) {
  return memory_.allocate(bytes, amd_video::kGpuPage, amd_fw::Placement::Gtt, out);
}

void AmdNavi1xVideo::release(amd_fw::GpuBuffer& buffer) {
  if (buffer.valid()) memory_.release(buffer);
  buffer = amd_fw::GpuBuffer{};
}

void AmdNavi1xVideo::doorbell_range(bool enable) {
  registers_.write32(reg::nbio::kBifMmsch0DoorbellRange, vcn_doorbell_range_value(enable));
  range_open_ = enable;
}

VideoStep AmdNavi1xVideo::start(const VideoInputs& inputs, VideoReport* report) {
  VideoReport local;
  VideoReport& r = report ? *report : local;
  r = VideoReport{};
  if (vcn_running_ || vcn_powered_) [[unlikely]] {
    r.step = VideoStep::kNotReady;
    return r.step;
  }
  if (inputs.chip == nullptr || !inputs.vcn_present || (inputs.chip->pg_flags & pg::kVcn) == 0 || inputs.chip->apu) {
    // Cyan Skillfish (no VCN_PG flag): its VCN 2.0.3 is not enabled (13).
    r.step = VideoStep::kAbsent;
    return r.step;
  }
  if (inputs.virtual_function) [[unlikely]] {
    r.step = VideoStep::kVirtualFunction;
    return r.step;
  }
  if (inputs.psp_vcn_address == 0) [[unlikely]] {
    r.step = VideoStep::kNoFirmware;
    return r.step;
  }
  for (uint32_t i = 0; i < kVcnSegments; ++i) bases_[i] = inputs.vcn_bases[i];

  const VideoStep vcn = start_vcn(inputs, r);
  if (vcn != VideoStep::kNone) [[unlikely]] return fail(vcn, r);
  const VideoStep jpeg = start_jpeg(inputs, r);
  if (jpeg != VideoStep::kNone) [[unlikely]] return fail(jpeg, r);
  r.step = VideoStep::kNone;
  return r.step;
}

VideoStep AmdNavi1xVideo::start_vcn(const VideoInputs& inputs, VideoReport& r) {
  const ChipInfo& chip = *inputs.chip;
  dpg_ = (chip.pg_flags & pg::kVcnDpg) != 0;
  r.dpg = dpg_;
  // 1. Power.
  r.smu = power_.video_power(VideoBlock::kVcn, true);
  if (r.smu != amd_fw::SmuStatus::Ok) [[unlikely]] return VideoStep::kPower;
  vcn_powered_ = true;
  // 2. The doorbell range.
  doorbell_range(true);
  // 3. The VCPU buffer and fw_shared.
  amd_video::VcnLayout layout;
  if (!amd_video::vcn_layout(amd_video::VcnModel::Vcn20, inputs.vcn_ucode_bytes, true, 0, &layout)) [[unlikely]] {
    r.engine = EngineStatus::BadConfig;
    return VideoStep::kConfig;
  }
  if (!allocate(layout.buffer_bytes, &vcpu_)) [[unlikely]] return VideoStep::kOutOfMemory;
  if (layout.shared.offset > vcpu_.cpu.size() || layout.shared.bytes > vcpu_.cpu.size() - layout.shared.offset) [[unlikely]] {
    r.engine = EngineStatus::BadConfig;
    return VideoStep::kConfig;
  }
  const ByteView shared = vcpu_.cpu.subview(layout.shared.offset, layout.shared.bytes);
  amd_video::FwSharedInit init;
  init.vcn = kVcnVersion;
  if (!amd_video::FwShared::bind(shared, amd_video::fw_shared_kind(kVcnVersion), &shared_) || !shared_.initialize(init)) [[unlikely]] {
    r.engine = EngineStatus::BadConfig;
    return VideoStep::kConfig;
  }
  // 4. Rings.
  if (!allocate(kVideoRingBytes, &decode_ring_) || !allocate(kVideoRingBytes, &encode_ring_[0]) || !allocate(kVideoRingBytes, &encode_ring_[1]))
      [[unlikely]] {
    return VideoStep::kOutOfMemory;
  }
  decode_wptr_ = encode_wptr_[0] = encode_wptr_[1] = 0;
  // 5. The start.
  config_ = amd_video::AmdVideoVcnConfig{};
  config_.model = amd_video::VcnModel::Vcn20;
  config_.power_gating = true;   // VCN_PG (checked above)
  config_.mgcg = (chip.cg_flags & cg::kVcnMgcg) != 0;
  config_.vcpu_buffer = vcpu_.gpu_address;
  config_.layout = layout;
  config_.psp_load = true;
  config_.psp_tmr = inputs.psp_vcn_address;
  config_.shared = &shared_;
  config_.gb_addr_config = inputs.gb_addr_config;
  config_.ring = decode_ring_.gpu_address;
  config_.ring_bytes = kVideoRingBytes;
  for (uint32_t i = 0; i < 2; ++i) config_.encode[i] = {encode_ring_[i].gpu_address, kVideoRingBytes, 0};
  r.engine = dpg_ ? vcn_.check_dpg(config_, nullptr) : vcn_.check(config_);
  if (r.engine != EngineStatus::Ok) [[unlikely]] return VideoStep::kConfig;
  r.engine = dpg_ ? vcn_.start_dpg(config_, nullptr) : vcn_.start(config_);
  if (r.engine != EngineStatus::Ok) [[unlikely]] return VideoStep::kVcnStart;
  vcn_running_ = true;
  // 7. Ring tests.
  if (!decode_ring_test()) [[unlikely]] return VideoStep::kDecodeRingTest;
  for (uint32_t i = 0; i < 2; ++i) {
    if (!encode_ring_test(i)) [[unlikely]] {
      r.ring = i == 0 ? VideoRing::kEncode0 : VideoRing::kEncode1;
      return VideoStep::kEncodeRingTest;
    }
  }
  return VideoStep::kNone;
}

VideoStep AmdNavi1xVideo::start_jpeg(const VideoInputs& inputs, VideoReport& r) {
  const ChipInfo& chip = *inputs.chip;
  const bool jpeg_pg = (chip.pg_flags & pg::kJpeg) != 0;
  r.smu = power_.video_power(VideoBlock::kJpeg, true);
  if (r.smu != amd_fw::SmuStatus::Ok) [[unlikely]] return VideoStep::kPower;
  jpeg_powered_ = true;
  if (!allocate(kVideoRingBytes, &jpeg_ring_)) [[unlikely]] return VideoStep::kOutOfMemory;
  jpeg_wptr_ = 0;
  jpeg_config_ = amd_video::AmdVideoJpegConfig{};
  jpeg_config_.model = amd_video::JpegModel::Jpeg20;
  jpeg_config_.power_gating = jpeg_pg;
  jpeg_config_.mgcg = (chip.cg_flags & cg::kJpegMgcg) != 0;
  jpeg_config_.gb_addr_config = inputs.gb_addr_config;
  jpeg_config_.ring = jpeg_ring_.gpu_address;
  jpeg_config_.ring_bytes = kVideoRingBytes;
  r.engine = jpeg_.check(jpeg_config_);
  if (r.engine != EngineStatus::Ok) [[unlikely]] return VideoStep::kConfig;
  r.engine = jpeg_.start(jpeg_config_);
  if (r.engine != EngineStatus::Ok) [[unlikely]] return VideoStep::kJpegStart;
  jpeg_running_ = true;
  if (!jpeg_ring_test()) [[unlikely]] return VideoStep::kJpegRingTest;
  return VideoStep::kNone;
}

void AmdNavi1xVideo::write_ring(amd_fw::GpuBuffer& ring, uint32_t* wptr, ArrayView<const uint32_t> words) {
  const ArrayView<uint32_t> dwords = words_of(ring.cpu);
  const uint32_t count = static_cast<uint32_t>(dwords.size());
  for (const uint32_t word : words) {
    dwords[*wptr] = word;
    *wptr = (*wptr + 1) % count;
  }
}

bool AmdNavi1xVideo::decode_ring_test() {
  uint32_t scratch9 = 0;
  if (!amd_video::decode_scratch9(amd_video::VcnModel::Vcn20, bases_[1], &scratch9)) [[unlikely]] return false;
  amd_video::DecodeRingRegs ring_regs;
  if (!amd_video::decode_ring_regs(amd_video::VcnModel::Vcn20, bases_[1], &ring_regs)) [[unlikely]] return false;
  regs_.clear_fault();
  regs_.write(amd_video::reg::vcn20::kUvdScratch9, amd_video::kRingTestSeed);
  if (regs_.fault()) [[unlikely]] return false;
  uint32_t staging[32] = {};
  amd_video::DwordWriter w(ArrayView<uint32_t>(staging, 32));
  amd_video::decode_ring_test(w, scratch9);
  if (!amd_video::pad_ring(w, amd_video::RingFormat::Decode, amd_video::ring_align_mask(amd_video::RingFormat::Decode), decode_wptr_ + w.position(),
                           ring_regs.no_op) ||
      !w.ok()) [[unlikely]] {
    return false;
  }
  write_ring(decode_ring_, &decode_wptr_, w.written());
  if (vcn_.set_decode_wptr(amd_video::VcnModel::Vcn20, decode_wptr_) != EngineStatus::Ok) [[unlikely]] return false;
  for (uint32_t i = 0; i < kRingTestReads; ++i) {
    regs_.clear_fault();
    const uint32_t value = regs_.read(amd_video::reg::vcn20::kUvdScratch9);
    if (!regs_.fault() && value == amd_video::kDecodeRingTestValue) return true;
    time_.delay_us(1);
  }
  return false;
}

bool AmdNavi1xVideo::encode_ring_test(uint32_t ring) {
  const Optional<uint32_t> doorbell = video_doorbell(ring == 0 ? VideoRing::kEncode0 : VideoRing::kEncode1, false);
  if (!doorbell.has_value()) [[unlikely]] return false;
  // In DPG the encode rings exist only while the engine is paused (15.3), which also programs them at read = write = 0.
  if (dpg_) {
    if (vcn_.pause_dpg(config_, true) != EngineStatus::Ok) [[unlikely]] return false;
    encode_wptr_[0] = encode_wptr_[1] = 0;
  }
  const amd_video::reg::Reg rptr = ring == 0 ? amd_video::reg::vcn20::kUvdRbRptr : amd_video::reg::vcn20::kUvdRbRptr2;
  regs_.clear_fault();
  const uint32_t before = regs_.read(rptr);
  bool ok = !regs_.fault() && before != kAllOnes;
  if (ok) {
    uint32_t staging[80] = {};
    amd_video::DwordWriter w(ArrayView<uint32_t>(staging, 80));
    amd_video::encode_ring_test(w);
    ok = amd_video::pad_ring(w, amd_video::RingFormat::EncodeVcn, amd_video::ring_align_mask(amd_video::RingFormat::EncodeVcn),
                             encode_wptr_[ring] + w.position(), 0) &&
         w.ok();
    if (ok) {
      write_ring(encode_ring_[ring], &encode_wptr_[ring], w.written());
      doorbells_.write32(uint64_t{doorbell.value()} * 4, encode_wptr_[ring]);
      ok = false;
      for (uint32_t i = 0; i < kRingTestReads && !ok; ++i) {
        regs_.clear_fault();
        const uint32_t now = regs_.read(rptr);
        ok = !regs_.fault() && now != kAllOnes && now != before;
        if (!ok) time_.delay_us(1);
      }
    }
  }
  if (dpg_ && vcn_.pause_dpg(config_, false) != EngineStatus::Ok) [[unlikely]] return false;
  return ok;
}

bool AmdNavi1xVideo::jpeg_ring_test() {
  const Optional<uint32_t> doorbell = video_doorbell(VideoRing::kJpeg, false);
  amd_video::JpegRingRegs ring_regs;
  if (!doorbell.has_value() || !amd_video::jpeg_ring_regs(amd_video::JpegModel::Jpeg20, &ring_regs)) [[unlikely]] return false;
  regs_.clear_fault();
  regs_.write(amd_video::reg::vcn20::kUvdJpegPitch, amd_video::kRingTestSeed);
  if (regs_.fault()) [[unlikely]] return false;
  uint32_t staging[32] = {};
  amd_video::DwordWriter w(ArrayView<uint32_t>(staging, 32));
  amd_video::jpeg_ring_test(w, ring_regs);
  if (!amd_video::pad_ring(w, amd_video::RingFormat::Jpeg, amd_video::ring_align_mask(amd_video::RingFormat::Jpeg), jpeg_wptr_ + w.position(), 0) ||
      !w.ok()) [[unlikely]] {
    return false;
  }
  write_ring(jpeg_ring_, &jpeg_wptr_, w.written());
  doorbells_.write32(uint64_t{doorbell.value()} * 4, jpeg_wptr_);
  for (uint32_t i = 0; i < kRingTestReads; ++i) {
    regs_.clear_fault();
    const uint32_t value = regs_.read(amd_video::reg::vcn20::kUvdJpegPitch);
    if (!regs_.fault() && value == amd_video::kJpegRingTestValue) return true;
    time_.delay_us(1);
  }
  return false;
}

void AmdNavi1xVideo::stop_jpeg() {
  if (jpeg_running_) (void)jpeg_.stop(jpeg_config_);
  jpeg_running_ = false;
  if (jpeg_powered_) (void)power_.video_power(VideoBlock::kJpeg, false);
  jpeg_powered_ = false;
  release(jpeg_ring_);
}

void AmdNavi1xVideo::stop_vcn() {
  // A stop the engine refuses (Busy: a wait ran out) still powers the block down through the SMU.
  if (vcn_running_) (void)vcn_.stop(config_);
  vcn_running_ = false;
  if (vcn_powered_) (void)power_.video_power(VideoBlock::kVcn, false);
  vcn_powered_ = false;
  if (range_open_) doorbell_range(false);
  release(decode_ring_);
  release(encode_ring_[0]);
  release(encode_ring_[1]);
  shared_ = amd_video::FwShared{};
  release(vcpu_);
}

void AmdNavi1xVideo::stop() {
  stop_jpeg();
  stop_vcn();
}

}  // namespace hardware::amd_navi1x
