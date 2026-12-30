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

#include "Hardware/GraphicsProcessingUnit/AMD/Vega/AmdGfx9Video.hpp"
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoInterrupt.hpp"
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoMemory.hpp"
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoPackets.hpp"

namespace hardware::amd_gfx9 {

namespace {

using amd_video::EngineStatus;
namespace v1 = amd_video::reg::vcn10;

constexpr uint32_t kAllOnes = 0xFFFFFFFFu;
constexpr uint32_t kRingTestReads = 100'000;   // VideoCodecs.md 18.6: every 1 us for up to 100 ms
constexpr uint32_t kRingDwords = kVideoRingBytes / 4;

}  // namespace

bool vcn1_chip(Chip chip) {
  const Video video = chip_info(chip).video;
  return video == Video::kVcn1_0 || video == Video::kVcn1_0_1;
}

const char* video_ring_name(VideoRing ring) {
  switch (ring) {
    case VideoRing::kDecode: return "decode";
    case VideoRing::kEncode0: return "encode 0";
    case VideoRing::kEncode1: return "encode 1";
    case VideoRing::kJpeg: return "JPEG";
  }
  return "?";
}

const char* video_step_name(VideoStep step) {
  switch (step) {
    case VideoStep::kNone: return "none";
    case VideoStep::kAbsent: return "no video engine of this unit";
    case VideoStep::kNoFirmware: return "video image not loaded";
    case VideoStep::kBadFirmware: return "video image does not parse";
    case VideoStep::kOutOfMemory: return "out of memory";
    case VideoStep::kConfig: return "configuration refused";
    case VideoStep::kPower: return "SMU PowerUpVcn refused";
    case VideoStep::kVcnStart: return "VCN start";
    case VideoStep::kJpegStart: return "JPEG start";
    case VideoStep::kDecodeRingTest: return "decode ring test";
    case VideoStep::kEncodeRingTest: return "encode ring test";
    case VideoStep::kJpegRingTest: return "JPEG ring test";
    case VideoStep::kNotReady: return "already started";
    case VideoStep::kOldFirmware: return "UVD firmware older than 1.80";
    case VideoStep::kHarvested: return "every UVD instance harvested";
    case VideoStep::kDeviceLost: return "device lost";
    case VideoStep::kUvdStart: return "UVD start";
  }
  return "?";
}

Optional<VideoRing> route_video_interrupt(const amd_core::IvEntry& iv) {
  if (iv.client != kIhClientVcn) return {};
  amd_video::IhEntry entry;
  entry.client = amd_video::IhClient::Vcn;
  entry.source = iv.source;
  const Optional<amd_video::InterruptRoute> route = amd_video::route_interrupt(amd_video::EngineKind::Vcn, kVcn1Version, entry);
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

AmdGfx9Video::AmdGfx9Video(driver::IRegisterSpace& registers, driver::ITimeSource& time, IAmdGfx9VideoPlatform& platform)
    : time_(time), platform_(platform),
      regs_(registers, ArrayView<const uint32_t>(kVcnBases, kVcnSegments)), vcn_(regs_, time), jpeg_(regs_, time),
      uvd_(registers, time, platform) {}

VideoStep AmdGfx9Video::fail(VideoStep step, VideoReport& report) {
  report.step = step;
  stop(false);
  return step;
}

bool AmdGfx9Video::get(GttBuffer& buffer, uint64_t bytes) {
  if (buffer.valid()) return true;   // kept over a suspend
  return platform_.allocate_video(bytes, &buffer);
}

void AmdGfx9Video::release(GttBuffer& buffer) {
  if (buffer.valid()) platform_.release_video(buffer);
  buffer = GttBuffer();
}

void AmdGfx9Video::release_all() {
  release(jpeg_ring_);
  release(encode_ring_[1]);
  release(encode_ring_[0]);
  release(decode_ring_);
  release(vcpu_);
  vcpu_bytes_ = 0;
}

VideoStep AmdGfx9Video::start(const VideoInputs& inputs, VideoReport* report) {
  VideoReport local;
  VideoReport& r = report ? *report : local;
  r = VideoReport{};
  if (running_ || powered_ || uvd_.running()) [[unlikely]] {
    r.step = VideoStep::kNotReady;
    return r.step;
  }
  if (uvd7_chip(inputs.chip)) return uvd_.start(inputs, r);
  if (!vcn1_chip(inputs.chip)) [[unlikely]] {
    r.step = VideoStep::kAbsent;
    return r.step;
  }
  if (inputs.vcn_bad) [[unlikely]] {
    r.step = VideoStep::kBadFirmware;
    return r.step;
  }
  if (inputs.psp_vcn_address == 0 || inputs.vcn_ucode_bytes == 0) [[unlikely]] {
    r.step = VideoStep::kNoFirmware;
    return r.step;
  }
  const VideoStep step = start_engine(inputs, r);
  if (step != VideoStep::kNone) [[unlikely]] return fail(step, r);
  r.step = VideoStep::kNone;
  return r.step;
}

VideoStep AmdGfx9Video::start_engine(const VideoInputs& inputs, VideoReport& r) {
  // 2. The VCPU buffer (9.2: the PSP holds the firmware) and the rings.
  amd_video::VcnLayout layout;
  if (!amd_video::vcn_layout(amd_video::VcnModel::Vcn10, inputs.vcn_ucode_bytes, true, 0, &layout)) [[unlikely]] {
    r.engine = EngineStatus::BadConfig;
    return VideoStep::kConfig;
  }
  if (vcpu_.valid() && vcpu_bytes_ != layout.buffer_bytes) release_all();   // a different layout after a resume: start afresh
  if (!get(vcpu_, layout.buffer_bytes)) [[unlikely]] return VideoStep::kOutOfMemory;
  vcpu_bytes_ = layout.buffer_bytes;
  if (!get(decode_ring_, kVideoRingBytes) || !get(encode_ring_[0], kVideoRingBytes) || !get(encode_ring_[1], kVideoRingBytes) ||
      !get(jpeg_ring_, kVideoRingBytes + kJpeg10PatchBytes)) [[unlikely]] {
    return VideoStep::kOutOfMemory;
  }
  decode_wptr_ = encode_wptr_[0] = encode_wptr_[1] = jpeg_wptr_ = 0;
  const uint32_t cg = clock_gating_flags(inputs.chip);
  const uint32_t pg = power_gating_flags(inputs.chip, false);
  config_ = amd_video::AmdVideoVcnConfig{};
  config_.model = amd_video::VcnModel::Vcn10;
  config_.power_gating = (pg & kPgVcn) != 0;
  config_.mgcg = (cg & kCgVcnMgcg) != 0;
  config_.vcpu_buffer = vcpu_.gpu_address;
  config_.layout = layout;
  config_.psp_load = true;
  config_.psp_tmr = inputs.psp_vcn_address;
  config_.gb_addr_config = inputs.gb_addr_config;
  config_.ring = decode_ring_.gpu_address;
  config_.ring_bytes = kVideoRingBytes;
  for (uint32_t i = 0; i < 2; ++i) config_.encode[i] = {encode_ring_[i].gpu_address, kVideoRingBytes, 0};
  r.engine = vcn_.check(config_);
  if (r.engine != EngineStatus::Ok) [[unlikely]] return VideoStep::kConfig;
  jpeg_config_ = amd_video::AmdVideoJpegConfig{};
  jpeg_config_.model = amd_video::JpegModel::Jpeg10;
  jpeg_config_.power_gating = config_.power_gating;
  jpeg_config_.gb_addr_config = inputs.gb_addr_config;
  jpeg_config_.ring = jpeg_ring_.gpu_address;
  jpeg_config_.ring_bytes = kVideoRingBytes;
  r.engine = jpeg_.check(jpeg_config_);
  if (r.engine != EngineStatus::Ok) [[unlikely]] return VideoStep::kConfig;
  // 3. Power.
  if (!platform_.vcn_power(true)) [[unlikely]] return VideoStep::kPower;
  powered_ = true;
  // 4. The start of 7.6, then the JPEG 1.0 ring and its patch (step 21).
  r.engine = vcn_.start(config_);
  if (r.engine != EngineStatus::Ok) [[unlikely]] return VideoStep::kVcnStart;
  running_ = true;
  r.engine = jpeg_.start(jpeg_config_);
  if (r.engine != EngineStatus::Ok) [[unlikely]] return VideoStep::kJpegStart;
  if (!write_patch()) [[unlikely]] {
    r.engine = EngineStatus::RegisterFault;
    return VideoStep::kJpegStart;
  }
  // 5. Ring tests.
  if (!decode_ring_test()) [[unlikely]] {
    r.ring = VideoRing::kDecode;
    return VideoStep::kDecodeRingTest;
  }
  for (uint32_t i = 0; i < 2; ++i) {
    if (!encode_ring_test(i)) [[unlikely]] {
      r.ring = i == 0 ? VideoRing::kEncode0 : VideoRing::kEncode1;
      return VideoStep::kEncodeRingTest;
    }
  }
  if (!jpeg_ring_test()) [[unlikely]] {
    r.ring = VideoRing::kJpeg;
    return VideoStep::kJpegRingTest;
  }
  return VideoStep::kNone;
}

bool AmdGfx9Video::write_patch() {
  // VideoCodecs.Sequences.md 7: the patch at wptr + max_dw x hw_submission. The ring's dword count stands for that product here: the ring is
  // sized for exactly that many dwords (as amdgpu sizes it), so the patch lies just after the ring proper, in the 256 extra bytes.
  regs_.clear_fault();
  const uint32_t wptr = jpeg_.read_wptr(amd_video::JpegModel::Jpeg10);
  if (regs_.fault() || wptr == kAllOnes) [[unlikely]] return false;
  jpeg_wptr_ = wptr % kRingDwords;
  amd_video::Jpeg10RingRegs ring_regs;
  if (!amd_video::jpeg10_ring_regs(regs_, &ring_regs)) [[unlikely]] return false;
  patch_dword_ = amd_video::jpeg10_patch_position(jpeg_wptr_, kRingDwords, 1);
  ArrayView<uint32_t> patch;
  if (!video_words(jpeg_ring_.cpu).try_subview(patch_dword_, amd_video::kJpeg10PatchDwords, &patch)) [[unlikely]] return false;
  amd_video::DwordWriter w(patch);
  amd_video::jpeg10_patch(w, ring_regs, jpeg_ring_.gpu_address);
  return w.ok() && w.position() == amd_video::kJpeg10PatchDwords;
}

bool AmdGfx9Video::write_ring(GttBuffer& ring, uint32_t ring_dwords, uint32_t* wptr, ArrayView<const uint32_t> words) {
  const ArrayView<uint32_t> dwords = video_words(ring.cpu);
  if (ring_dwords == 0 || ring_dwords > dwords.size()) [[unlikely]] return false;
  for (const uint32_t word : words) {
    dwords[*wptr] = word;
    *wptr = (*wptr + 1) % ring_dwords;
  }
  return true;
}

bool AmdGfx9Video::decode_ring_test() {
  uint32_t scratch9 = 0;
  amd_video::DecodeRingRegs ring_regs;
  if (!amd_video::decode_scratch9(amd_video::VcnModel::Vcn10, kVcnBases[1], &scratch9) ||
      !amd_video::decode_ring_regs(amd_video::VcnModel::Vcn10, kVcnBases[1], &ring_regs)) [[unlikely]] {
    return false;
  }
  regs_.clear_fault();
  regs_.write(v1::kUvdScratch9, amd_video::kRingTestSeed);
  if (regs_.fault()) [[unlikely]] return false;
  uint32_t staging[32] = {};
  amd_video::DwordWriter w(ArrayView<uint32_t>(staging, 32));
  amd_video::decode_ring_test(w, scratch9);
  if (!amd_video::pad_ring(w, amd_video::RingFormat::Decode, amd_video::ring_align_mask(amd_video::RingFormat::Decode),
                           decode_wptr_ + w.position(), ring_regs.no_op) ||
      !w.ok() || !write_ring(decode_ring_, kRingDwords, &decode_wptr_, w.written())) [[unlikely]] {
    return false;
  }
  if (vcn_.set_decode_wptr(amd_video::VcnModel::Vcn10, decode_wptr_) != EngineStatus::Ok) [[unlikely]] return false;
  for (uint32_t i = 0; i < kRingTestReads; ++i) {
    regs_.clear_fault();
    const uint32_t value = regs_.read(v1::kUvdScratch9);
    if (!regs_.fault() && value == amd_video::kDecodeRingTestValue) return true;
    time_.delay_us(1);
  }
  return false;
}

bool AmdGfx9Video::encode_ring_test(uint32_t ring) {
  const amd_video::reg::Reg rptr = ring == 0 ? v1::kUvdRbRptr : v1::kUvdRbRptr2;
  const amd_video::reg::Reg wptr = ring == 0 ? v1::kUvdRbWptr : v1::kUvdRbWptr2;
  regs_.clear_fault();
  const uint32_t before = regs_.read(rptr);
  if (regs_.fault() || before == kAllOnes) [[unlikely]] return false;
  uint32_t staging[80] = {};
  amd_video::DwordWriter w(ArrayView<uint32_t>(staging, 80));
  amd_video::encode_ring_test(w);
  if (!amd_video::pad_ring(w, amd_video::RingFormat::EncodeVcn, amd_video::ring_align_mask(amd_video::RingFormat::EncodeVcn),
                           encode_wptr_[ring] + w.position(), 0) ||
      !w.ok() || !write_ring(encode_ring_[ring], kRingDwords, &encode_wptr_[ring], w.written())) [[unlikely]] {
    return false;
  }
  regs_.write(wptr, encode_wptr_[ring]);   // 4.2: VCN 1.0 rings have no doorbell
  if (regs_.fault()) [[unlikely]] return false;
  for (uint32_t i = 0; i < kRingTestReads; ++i) {
    regs_.clear_fault();
    const uint32_t now = regs_.read(rptr);
    if (!regs_.fault() && now != kAllOnes && now != before) return true;
    time_.delay_us(1);
  }
  return false;
}

bool AmdGfx9Video::jpeg_ring_test() {
  amd_video::Jpeg10RingRegs ring_regs;
  if (!amd_video::jpeg10_ring_regs(regs_, &ring_regs)) [[unlikely]] return false;
  regs_.clear_fault();
  regs_.write(v1::kUvdJpegPitch, amd_video::kRingTestSeed);
  if (regs_.fault()) [[unlikely]] return false;
  uint32_t staging[32] = {};
  amd_video::DwordWriter w(ArrayView<uint32_t>(staging, 32));
  amd_video::jpeg10_ring_test(w, ring_regs);
  if (!amd_video::pad_ring(w, amd_video::RingFormat::Jpeg, amd_video::ring_align_mask(amd_video::RingFormat::Jpeg), jpeg_wptr_ + w.position(),
                           0) ||
      !w.ok() || !write_ring(jpeg_ring_, kRingDwords, &jpeg_wptr_, w.written())) [[unlikely]] {
    return false;
  }
  regs_.write(v1::kUvdJrbcRbWptr, jpeg_wptr_);
  if (regs_.fault()) [[unlikely]] return false;
  for (uint32_t i = 0; i < kRingTestReads; ++i) {
    regs_.clear_fault();
    const uint32_t value = regs_.read(v1::kUvdJpegPitch);
    if (!regs_.fault() && value == amd_video::kJpegRingTestValue) return true;
    time_.delay_us(1);
  }
  return false;
}

void AmdGfx9Video::stop_engine() {
  // JPEG 1.0 has nothing of its own to stop (the VCN 1.0 stop gates it). A VCN 1.0 stop goes on when the engine never idles (15.4).
  if (running_) {
    (void)jpeg_.stop(jpeg_config_);
    (void)vcn_.stop(config_);
  }
  running_ = false;
  if (powered_) (void)platform_.vcn_power(false);
  powered_ = false;
}

void AmdGfx9Video::stop(bool keep_buffers) {
  uvd_.stop(keep_buffers);
  stop_engine();
  if (!keep_buffers) release_all();
}

}  // namespace hardware::amd_gfx9
