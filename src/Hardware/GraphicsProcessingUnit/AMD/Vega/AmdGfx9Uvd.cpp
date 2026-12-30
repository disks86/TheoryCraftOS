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

#include "Hardware/GraphicsProcessingUnit/AMD/Vega/AmdGfx9Uvd.hpp"
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoFirmware.hpp"
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoInterrupt.hpp"
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoPackets.hpp"

namespace hardware::amd_gfx9 {

namespace {

using amd_video::EngineStatus;
namespace u7 = amd_video::reg::uvd70;

constexpr uint32_t kAllOnes = 0xFFFFFFFFu;
constexpr uint32_t kRingTestReads = 100'000;   // VideoCodecs.md 18.6: every 1 us for up to 100 ms
constexpr uint32_t kRingDwords = kVideoRingBytes / 4;
constexpr amd_video::reg::Reg kHarvest{kUvdHarvestDword, 1, false};
constexpr amd_video::reg::Reg kEncodeRptr[2] = {u7::kUvdRbRptr, u7::kUvdRbRptr2};
constexpr amd_video::reg::Reg kEncodeWptr[2] = {u7::kUvdRbWptr, u7::kUvdRbWptr2};
constexpr VideoRing kEncodeRing[2] = {VideoRing::kEncode0, VideoRing::kEncode1};

}  // namespace

bool uvd7_chip(Chip chip) {
  const Video video = chip_info(chip).video;
  return video == Video::kUvd7Vce4 || video == Video::kUvd7x2Vce4_1;
}

amd_video::IpVersion uvd7_version(Chip chip) {
  if (!uvd7_chip(chip)) return {};
  return chip_info(chip).video == Video::kUvd7x2Vce4_1 ? amd_video::IpVersion{7, 2, 0} : amd_video::IpVersion{7, 0, 0};
}

uint32_t uvd7_instance_count(Chip chip) {
  if (!uvd7_chip(chip)) return 0;
  return chip_info(chip).video == Video::kUvd7x2Vce4_1 ? 2u : 1u;
}

Optional<UvdRoute> route_uvd_interrupt(Chip chip, const amd_core::IvEntry& iv) {
  if (!uvd7_chip(chip)) return {};
  amd_video::IhEntry entry;
  if (iv.client == kIhClientUvd) {
    entry.client = amd_video::IhClient::Uvd;
  } else if (iv.client == kIhClientUvd1) {
    entry.client = amd_video::IhClient::Uvd1;
  } else {
    return {};
  }
  entry.source = iv.source;
  const Optional<amd_video::InterruptRoute> route = amd_video::route_interrupt(amd_video::EngineKind::Uvd, uvd7_version(chip), entry);
  if (!route.has_value() || route->action != amd_video::InterruptAction::Fence || route->instance >= uvd7_instance_count(chip)) return {};
  UvdRoute out;
  out.instance = static_cast<uint8_t>(route->instance);
  switch (route->ring_kind) {
    case amd_video::RingKind::Decode:
      if (route->ring != 0) return {};
      out.ring = VideoRing::kDecode;
      return out;
    case amd_video::RingKind::Encode:
      if (route->ring >= 2) return {};
      out.ring = kEncodeRing[route->ring];
      return out;
    case amd_video::RingKind::Jpeg:
    case amd_video::RingKind::Unified: return {};
  }
  return {};
}

AmdGfx9Uvd::AmdGfx9Uvd(driver::IRegisterSpace& registers, driver::ITimeSource& time, IAmdGfx9VideoPlatform& platform)
    : time_(time), platform_(platform), units_{{registers, time, 0}, {registers, time, 1}} {}

bool AmdGfx9Uvd::buffers_held() const {
  for (const Unit& unit : units_) {
    if (unit.vcpu.valid()) return true;
  }
  return false;
}

VideoStep AmdGfx9Uvd::fail(VideoStep step, VideoReport& report) {
  report.step = step;
  stop(false);
  return step;
}

bool AmdGfx9Uvd::get(GttBuffer& buffer, uint64_t bytes) {
  if (buffer.valid()) return true;   // kept over a suspend
  return platform_.allocate_video(bytes, &buffer);
}

void AmdGfx9Uvd::release(GttBuffer& buffer) {
  if (buffer.valid()) platform_.release_video(buffer);
  buffer = GttBuffer();
}

void AmdGfx9Uvd::release_unit(Unit& unit) {
  release(unit.encode[1]);
  release(unit.encode[0]);
  release(unit.decode);
  release(unit.vcpu);
  unit.vcpu_bytes = 0;
}

VideoStep AmdGfx9Uvd::start(const VideoInputs& inputs, VideoReport& r) {
  r = VideoReport{};
  if (running_) [[unlikely]] {
    r.step = VideoStep::kNotReady;
    return r.step;
  }
  const uint32_t instances = uvd7_instance_count(inputs.chip);
  if (instances == 0) [[unlikely]] {
    r.step = VideoStep::kAbsent;
    return r.step;
  }
  // 1. The PSP's image (D61: a bad file is reported, a missing one leaves the engine off).
  if (inputs.uvd_bad) [[unlikely]] {
    r.step = VideoStep::kBadFirmware;
    return r.step;
  }
  if (inputs.psp_uvd_address[0] == 0 || inputs.uvd_ucode_bytes == 0) [[unlikely]] {
    r.step = VideoStep::kNoFirmware;
    return r.step;
  }
  // 8.3: the split version word of Vega 20 always allows 40 sessions; the older one from 1.80 on.
  const amd_video::UvdFirmwareVersion version = amd_video::decode_uvd_version(inputs.uvd_version, inputs.chip == Chip::kVega20);
  if (version.max_sessions < kUvd7MinSessions) [[unlikely]] {
    r.step = VideoStep::kOldFirmware;
    return r.step;
  }
  // 2. The harvest fuses.
  const VideoStep harvest = read_harvest(instances, r);
  if (harvest != VideoStep::kNone) [[unlikely]] {
    r.step = harvest;
    return r.step;
  }
  for (uint32_t i = 0; i < instances; ++i) {
    if (units_[i].used && inputs.psp_uvd_address[i] == 0) [[unlikely]] {
      r.instance = static_cast<uint8_t>(i);
      r.step = VideoStep::kNoFirmware;   // a second instance the PSP did not load (UVD1)
      return r.step;
    }
  }
  // 3. The windows of 9.2 for 40 sessions (relative offsets: the buffer address does not enter the layout).
  amd_video::UvdLayout layout;
  if (!amd_video::uvd_layout(amd_video::UvdModel::Uvd70, inputs.uvd_ucode_bytes, kUvd7MinSessions, 0, &layout)) [[unlikely]] {
    r.engine = EngineStatus::BadConfig;
    return fail(VideoStep::kConfig, r);
  }
  const VideoStep step = start_units(inputs, layout, r);
  if (step != VideoStep::kNone) [[unlikely]] return fail(step, r);
  running_ = true;
  r.step = VideoStep::kNone;
  return r.step;
}

VideoStep AmdGfx9Uvd::read_harvest(uint32_t instances, VideoReport& r) {
  harvest_mask_ = 0;
  uint32_t used = 0;
  for (uint32_t i = 0; i < kUvdMaxInstances; ++i) {
    Unit& unit = units_[i];
    unit.used = false;
    if (i >= instances) continue;
    unit.regs.clear_fault();
    const uint32_t fuse = unit.regs.read(kHarvest);
    if (unit.regs.fault() || fuse == kAllOnes) [[unlikely]] {
      r.instance = static_cast<uint8_t>(i);
      return VideoStep::kDeviceLost;
    }
    if ((fuse & kUvdHarvestDisable) != 0) {
      harvest_mask_ |= 1u << i;
      continue;
    }
    unit.used = true;
    ++used;
  }
  return used == 0 ? VideoStep::kHarvested : VideoStep::kNone;
}

VideoStep AmdGfx9Uvd::start_units(const VideoInputs& inputs, const amd_video::UvdLayout& layout, VideoReport& r) {
  for (uint32_t i = 0; i < kUvdMaxInstances; ++i) {
    Unit& unit = units_[i];
    if (!unit.used) {
      release_unit(unit);   // harvested since the buffers were kept, or not on this chip
      continue;
    }
    if (unit.vcpu.valid() && unit.vcpu_bytes != layout.buffer_bytes) release_unit(unit);   // another image after a resume
    if (!get(unit.vcpu, layout.buffer_bytes) || !get(unit.decode, kVideoRingBytes) || !get(unit.encode[0], kVideoRingBytes) ||
        !get(unit.encode[1], kVideoRingBytes)) [[unlikely]] {
      r.instance = static_cast<uint8_t>(i);
      return VideoStep::kOutOfMemory;
    }
    unit.vcpu_bytes = layout.buffer_bytes;
    unit.decode_wptr = unit.encode_wptr[0] = unit.encode_wptr[1] = 0;
    amd_video::AmdVideoUvd7Config& c = unit.config;
    c = amd_video::AmdVideoUvd7Config{};
    c.layout = layout;
    c.vcpu_buffer = unit.vcpu.gpu_address;
    c.psp_load = true;
    c.psp_tmr = inputs.psp_uvd_address[i];
    c.gb_addr_config = inputs.gb_addr_config;
    c.ring = unit.decode.gpu_address;
    c.ring_bytes = kVideoRingBytes;
    for (uint32_t e = 0; e < 2; ++e) c.encode[e] = {unit.encode[e].gpu_address, kVideoRingBytes, 0};
    r.engine = unit.engine.check(c);
    if (r.engine != EngineStatus::Ok) [[unlikely]] {
      r.instance = static_cast<uint8_t>(i);
      return VideoStep::kConfig;
    }
  }
  // 5. Sequences 3: DPG off and the windows on every instance, then each boot.
  for (uint32_t i = 0; i < kUvdMaxInstances; ++i) {
    Unit& unit = units_[i];
    if (!unit.used) continue;
    unit.touched = true;
    r.engine = unit.engine.prepare(unit.config);
    if (r.engine != EngineStatus::Ok) [[unlikely]] {
      r.instance = static_cast<uint8_t>(i);
      return VideoStep::kUvdStart;
    }
  }
  for (uint32_t i = 0; i < kUvdMaxInstances; ++i) {
    Unit& unit = units_[i];
    if (!unit.used) continue;
    r.engine = unit.engine.boot(unit.config);
    if (r.engine != EngineStatus::Ok) [[unlikely]] {
      r.instance = static_cast<uint8_t>(i);
      return VideoStep::kUvdStart;
    }
  }
  // 6. Ring tests.
  for (uint32_t i = 0; i < kUvdMaxInstances; ++i) {
    if (!units_[i].used) continue;
    r.instance = static_cast<uint8_t>(i);
    if (!decode_ring_test(i)) [[unlikely]] {
      r.ring = VideoRing::kDecode;
      return VideoStep::kDecodeRingTest;
    }
    for (uint32_t e = 0; e < 2; ++e) {
      if (!encode_ring_test(i, e)) [[unlikely]] {
        r.ring = kEncodeRing[e];
        return VideoStep::kEncodeRingTest;
      }
    }
  }
  r.instance = 0;
  return VideoStep::kNone;
}

bool AmdGfx9Uvd::write_ring(GttBuffer& ring, uint32_t* wptr, ArrayView<const uint32_t> words) {
  const ArrayView<uint32_t> dwords = video_words(ring.cpu);
  if (dwords.size() < kRingDwords) [[unlikely]] return false;
  for (const uint32_t word : words) {
    dwords[*wptr] = word;
    *wptr = (*wptr + 1) % kRingDwords;
  }
  return true;
}

bool AmdGfx9Uvd::decode_ring_test(uint32_t instance) {
  Unit& unit = units_[instance];
  amd_video::DecodeRingRegs ring_regs;
  if (!amd_video::decode_ring_regs(amd_video::UvdModel::Uvd70, kUvdBases[instance][1], &ring_regs)) [[unlikely]] return false;
  unit.regs.clear_fault();
  unit.regs.write(u7::kUvdContextId, amd_video::kRingTestSeed);
  if (unit.regs.fault()) [[unlikely]] return false;
  uint32_t staging[32] = {};
  amd_video::DwordWriter w(ArrayView<uint32_t>(staging, 32));
  amd_video::decode_ring_test(w, ring_regs.context_id);
  if (!amd_video::pad_ring(w, amd_video::RingFormat::Decode, amd_video::ring_align_mask(amd_video::RingFormat::Decode),
                           unit.decode_wptr + w.position(), ring_regs.no_op) ||
      !w.ok() || !write_ring(unit.decode, &unit.decode_wptr, w.written())) [[unlikely]] {
    return false;
  }
  unit.regs.write(u7::kUvdRbcRbWptr, unit.decode_wptr);   // 4.2: UVD 7 rings have no doorbell
  if (unit.regs.fault()) [[unlikely]] return false;
  for (uint32_t i = 0; i < kRingTestReads; ++i) {
    unit.regs.clear_fault();
    const uint32_t value = unit.regs.read(u7::kUvdContextId);
    if (!unit.regs.fault() && value == amd_video::kDecodeRingTestValue) return true;
    time_.delay_us(1);
  }
  return false;
}

bool AmdGfx9Uvd::encode_ring_test(uint32_t instance, uint32_t ring) {
  Unit& unit = units_[instance];
  unit.regs.clear_fault();
  const uint32_t before = unit.regs.read(kEncodeRptr[ring]);
  if (unit.regs.fault() || before == kAllOnes) [[unlikely]] return false;
  uint32_t staging[80] = {};
  amd_video::DwordWriter w(ArrayView<uint32_t>(staging, 80));
  amd_video::encode_ring_test(w);
  if (!amd_video::pad_ring(w, amd_video::RingFormat::EncodeVcn, amd_video::ring_align_mask(amd_video::RingFormat::EncodeVcn),
                           unit.encode_wptr[ring] + w.position(), 0) ||
      !w.ok() || !write_ring(unit.encode[ring], &unit.encode_wptr[ring], w.written())) [[unlikely]] {
    return false;
  }
  unit.regs.write(kEncodeWptr[ring], unit.encode_wptr[ring]);
  if (unit.regs.fault()) [[unlikely]] return false;
  for (uint32_t i = 0; i < kRingTestReads; ++i) {
    unit.regs.clear_fault();
    const uint32_t now = unit.regs.read(kEncodeRptr[ring]);
    if (!unit.regs.fault() && now != kAllOnes && now != before) return true;
    time_.delay_us(1);
  }
  return false;
}

void AmdGfx9Uvd::stop_units() {
  // Sequences 3 stop on every instance the start touched; it has no status waits, so it runs on a hung or lost engine as well.
  for (Unit& unit : units_) {
    if (unit.touched) (void)unit.engine.stop();
    unit.touched = false;
  }
  running_ = false;
}

void AmdGfx9Uvd::stop(bool keep_buffers) {
  stop_units();
  if (keep_buffers) return;
  for (Unit& unit : units_) {
    release_unit(unit);
    unit.used = false;
  }
}

}  // namespace hardware::amd_gfx9
