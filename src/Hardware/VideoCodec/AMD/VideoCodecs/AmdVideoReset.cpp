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

#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoReset.hpp"

namespace hardware::amd_video {

namespace {

constexpr bool is(IpVersion v, uint8_t major, uint8_t minor, uint8_t revision) {
  return v.major == major && v.minor == minor && v.revision == revision;
}

}  // namespace

bool smu_vcn_reset_capable(IpVersion smu, uint32_t smu_firmware) {
  const uint32_t program = smu_firmware >> 24;
  if (is(smu, 13, 0, 6)) {
    switch (program) {
      case 0: return smu_firmware >= 0x00558200u;
      case 4: return smu_firmware >= 0x04557100u;
      case 7: return smu_firmware >= 0x07551400u;
      default: return false;
    }
  }
  if (is(smu, 13, 0, 12)) return smu_firmware > 0x04560900u;
  if (is(smu, 13, 0, 14)) return smu_firmware >= 0x05551800u;
  return false;   // 15.0.8 sets no capability; any other SMU has none
}

Optional<uint32_t> smu_reset_vcn_message(IpVersion smu) {
  if (is(smu, 13, 0, 6) || is(smu, 13, 0, 14)) return Optional<uint32_t>(0x5Bu);
  if (is(smu, 13, 0, 12)) return Optional<uint32_t>(0x5Eu);
  if (is(smu, 15, 0, 8)) return Optional<uint32_t>(0x2Eu);
  return Optional<uint32_t>();
}

bool smu_ring_reset_offered(VcnModel vcn, const SmuResetInfo& info) {
  if (info.virtual_function || !smu_vcn_reset_capable(info.smu, info.smu_firmware) || !smu_reset_vcn_message(info.smu).has_value())
    return false;
  if (vcn == VcnModel::Vcn403) {
    const uint32_t sos_program = (info.psp_sos_version >> 8) & 0xFF;
    return sos_program != 1 || info.psp_sos_version >= 0x0036015Fu;
  }
  if (vcn == VcnModel::Vcn501) return is(info.mp0, 13, 0, 12) && info.psp_sos_version >= 0x00450025u;
  return false;
}

RingReset ring_reset_method(VcnModel vcn, JpegModel jpeg, RingKind kind, const SmuResetInfo* smu) {
  if (kind == RingKind::Jpeg) {
    switch (jpeg) {
      case JpegModel::Jpeg20:
      case JpegModel::Jpeg25:
      case JpegModel::Jpeg30:
      case JpegModel::Jpeg40:
      case JpegModel::Jpeg405:
      case JpegModel::Jpeg50:
      case JpegModel::Jpeg53: return RingReset::JpegBlockRestart;
      case JpegModel::Jpeg403:
      case JpegModel::Jpeg501: return RingReset::JpegCoreReset;
      case JpegModel::None:
      case JpegModel::Jpeg10: return RingReset::FullGpuReset;
    }
    return RingReset::FullGpuReset;
  }
  switch (vcn) {
    case VcnModel::Vcn20:
    case VcnModel::Vcn25:
    case VcnModel::Vcn30:
    case VcnModel::Vcn40:
    case VcnModel::Vcn405:
    case VcnModel::Vcn50: return RingReset::InstanceRestart;
    case VcnModel::Vcn403:
    case VcnModel::Vcn501:
      return smu != nullptr && smu_ring_reset_offered(vcn, *smu) ? RingReset::SmuInstanceReset : RingReset::FullGpuReset;
    case VcnModel::None:
    case VcnModel::Vcn10:
    case VcnModel::Vcn502: return RingReset::FullGpuReset;
  }
  return RingReset::FullGpuReset;
}

bool AmdVideoRingReset::contains(ArrayView<AmdVideoRing* const> rings, const AmdVideoRing& ring, uint32_t* index) const {
  for (uint32_t i = 0; i < rings.size(); ++i) {
    if (rings[i] == &ring) {
      *index = i;
      return true;
    }
  }
  return false;
}

void AmdVideoRingReset::detach(ArrayView<AmdVideoRing* const> rings) {
  for (AmdVideoRing* ring : rings) ring->detach();
}

uint32_t AmdVideoRingReset::fail(ArrayView<AmdVideoRing* const> rings) {
  uint32_t failed = 0;
  for (AmdVideoRing* ring : rings) failed += ring->abandon_all();
  return failed;
}

ResetStatus AmdVideoRingReset::restart(ArrayView<AmdVideoRing* const> rings, const AmdVideoRing* hung, uint32_t* failed) {
  ResetStatus result = ResetStatus::Ok;
  for (AmdVideoRing* ring : rings) {
    if (!ring->attached() || ring->ring_test(regs_, time_) != RingStatus::Ok) [[unlikely]] {
      ring->detach();
      *failed += ring->abandon_all();
      result = ResetStatus::TestFailed;
      continue;
    }
    uint32_t n = 0;
    const RingStatus status = ring == hung ? ring->recover(true, time_.now_us(), &n) : ring->resubmit_pending(time_.now_us(), &n);
    *failed += n;
    if (status != RingStatus::Ok) [[unlikely]] {
      ring->detach();
      *failed += ring->abandon_all();
      result = ResetStatus::TestFailed;
    }
  }
  return result;
}

ResetStatus AmdVideoRingReset::smu_reset(AmdVideoRing& hung, uint32_t* failed) {
  const Optional<uint32_t> message = smu_reset_vcn_message(instance_.smu->smu);
  if (!message.has_value() || instance_.physical_instance >= 32) [[unlikely]] return ResetStatus::BadConfig;
  // 2-3: JPEG ungated, its rings stopped and drained within the job timeout.
  bool was_gated = false;
  if (!hooks_.jpeg_ungate(&was_gated)) [[unlikely]] return ResetStatus::HookFailed;
  detach(instance_.jpeg_rings);
  for (AmdVideoRing* ring : instance_.jpeg_rings) {
    if (ring->outstanding() != 0) (void)ring->poll_wait(ring->timeline().last_created(), time_, AmdVideoRing::kJobTimeoutUs);
  }
  // 4-7: the instance's rings stopped, ResetVCN, hardware init and DPG start.
  detach(instance_.vcn_rings);
  if (!hooks_.send_smu_message(*message, 1u << instance_.physical_instance) || !hooks_.reinit_instance_dpg()) [[unlikely]] {
    hooks_.jpeg_restore_gate(was_gated);
    *failed += fail(instance_.vcn_rings) + fail(instance_.jpeg_rings);
    return ResetStatus::HookFailed;
  }
  // 8: the hung ring and the other rings of the instance started again; the JPEG gate restored.
  ResetStatus result = restart(instance_.vcn_rings, &hung, failed);
  hooks_.jpeg_restore_gate(was_gated);
  // 9: the JPEG rings' fences completed (the reset lost their work), their doorbells written again, each tested and started.
  *failed += fail(instance_.jpeg_rings);
  if (!hooks_.jpeg_doorbells()) [[unlikely]] {
    detach(instance_.jpeg_rings);
    return ResetStatus::HookFailed;
  }
  const ResetStatus jpeg = restart(instance_.jpeg_rings, nullptr, failed);
  return result != ResetStatus::Ok ? result : jpeg;
}

ResetStatus AmdVideoRingReset::reset(AmdVideoRing& hung, uint32_t* failed) {
  *failed = 0;
  if (instance_.vcn_rings.size() + instance_.jpeg_rings.size() > kMaxRings) [[unlikely]] return ResetStatus::BadConfig;
  kernel::ScopedMutex guard(reset_mutex_);
  uint32_t index = 0;
  const bool vcn_ring = contains(instance_.vcn_rings, hung, &index);
  const bool jpeg_ring = !vcn_ring && contains(instance_.jpeg_rings, hung, &index);
  if (!vcn_ring && !jpeg_ring) [[unlikely]] return ResetStatus::BadConfig;
  const RingKind kind = jpeg_ring ? RingKind::Jpeg : hung.kind();
  switch (ring_reset_method(instance_.vcn, instance_.jpeg, kind, instance_.smu)) {
    case RingReset::FullGpuReset: return ResetStatus::FullGpuReset;
    case RingReset::InstanceRestart:
      detach(instance_.vcn_rings);
      if (!hooks_.stop_instance() || !hooks_.start_instance()) [[unlikely]] {
        *failed += fail(instance_.vcn_rings);
        return ResetStatus::HookFailed;
      }
      return restart(instance_.vcn_rings, &hung, failed);
    case RingReset::JpegBlockRestart:
      detach(instance_.jpeg_rings);
      if (!hooks_.stop_jpeg() || !hooks_.start_jpeg()) [[unlikely]] {
        *failed += fail(instance_.jpeg_rings);
        return ResetStatus::HookFailed;
      }
      return restart(instance_.jpeg_rings, &hung, failed);
    case RingReset::JpegCoreReset: {
      AmdVideoRing* const only[1] = {&hung};
      hung.detach();
      if (!hooks_.jpeg_core_reset(index)) [[unlikely]] {
        *failed += hung.abandon_all();
        return ResetStatus::HookFailed;
      }
      return restart(ArrayView<AmdVideoRing* const>(only, 1), &hung, failed);
    }
    case RingReset::SmuInstanceReset: return smu_reset(hung, failed);
  }
  return ResetStatus::FullGpuReset;
}

}  // namespace hardware::amd_video
