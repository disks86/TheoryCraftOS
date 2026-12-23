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

#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoInterrupt.hpp"

namespace hardware::amd_video {

namespace {

constexpr uint32_t kSourceDecode = 124, kSourceEncode0 = 119, kSourceJpeg10 = 126, kSourceJpeg = 153, kSourceVce = 167;
// JPEG rings 0 to 9 of the unified-queue generations (4.3), the inverse taken by search: ten entries.
constexpr uint32_t kJpegSources[] = {153, 149, 151, 171, 172, 173, 174, 175, 177, 178};
constexpr uint32_t kNoRing = 0xFFFFFFFFu;

uint32_t jpeg_ring_of(uint32_t source) {
  for (uint32_t i = 0; i < sizeof(kJpegSources) / sizeof(kJpegSources[0]); ++i) {
    if (kJpegSources[i] == source) return i;
  }
  return kNoRing;
}

InterruptRoute fence(RingKind kind, uint32_t instance, uint32_t ring) {
  InterruptRoute r;
  r.action = InterruptAction::Fence;
  r.ring_kind = kind;
  r.instance = instance;
  r.ring = ring;
  return r;
}

// The candidate is accepted only when the catalog says that ring raises exactly this entry.
Optional<InterruptRoute> confirmed(EngineKind engine, IpVersion version, const IhEntry& e, const InterruptRoute& candidate) {
  const Optional<IhSource> s = ring_interrupt(engine, version, candidate.ring_kind, candidate.instance, candidate.ring);
  if (!s.has_value() || s->client != e.client || s->source != e.source) [[unlikely]] return {};
  if (engine == EngineKind::Vce && s->src_data != e.src_data0) [[unlikely]] return {};
  return candidate;
}

// The instance an entry names for a two-instance client (UVD 7, VCN 2.5 to 5.0.0), or the node-decoded instance.
bool instance_of(const IhEntry& e, bool from_node, uint32_t* out) {
  if (from_node) {
    if (e.client != IhClient::Vcn) [[unlikely]] return false;
    *out = e.node_instance;
    return true;
  }
  switch (e.client) {
    case IhClient::Legacy:
    case IhClient::Uvd:
    case IhClient::Vce0:
    case IhClient::Vcn: *out = 0; return true;
    case IhClient::Uvd1:
    case IhClient::Vcn1: *out = 1; return true;
  }
  return false;
}

Optional<InterruptRoute> route_vcn(IpVersion version, const IhEntry& e) {
  const VcnTraits t = vcn_traits(version);
  if (t.model == VcnModel::None) [[unlikely]] return {};
  const bool from_node = t.model == VcnModel::Vcn403 || t.model == VcnModel::Vcn501 || t.model == VcnModel::Vcn502;
  uint32_t instance = 0;
  if (!instance_of(e, from_node, &instance) || instance >= t.max_instances || e.client == IhClient::Uvd ||
      e.client == IhClient::Uvd1 || e.client == IhClient::Legacy || e.client == IhClient::Vce0) [[unlikely]]
    return {};
  // Poison (RAS) and the unused UVD trap first: no ring raises them.
  if (e.source >= kSourcePoisonVcn && e.source <= kSourcePoisonJpegEncode && has_poison_interrupts(version)) {
    InterruptRoute r;
    r.action = InterruptAction::Poison;
    r.instance = instance;
    r.poison = e.source == kSourcePoisonVcn ? PoisonBlock::Vcn : e.source == kSourcePoisonJpegDecode ? PoisonBlock::JpegDecode
                                                                                                      : PoisonBlock::JpegEncode;
    return r;
  }
  if (e.source == kSourceVcnUvdTrap && t.unified_queue) {
    InterruptRoute r;
    r.action = InterruptAction::Ignore;
    r.instance = instance;
    return r;
  }
  InterruptRoute candidate;
  if (e.source == kSourceDecode && t.decode_ring) {
    candidate = fence(RingKind::Decode, instance, 0);
  } else if (e.source == kSourceEncode0 && t.unified_queue) {
    candidate = fence(RingKind::Unified, instance, 0);
  } else if (e.source >= kSourceEncode0 && e.source < kSourceEncode0 + t.encode_rings && !t.unified_queue) {
    candidate = fence(RingKind::Encode, instance, e.source - kSourceEncode0);
  } else if (t.model == VcnModel::Vcn10 && e.source == kSourceJpeg10) {
    candidate = fence(RingKind::Jpeg, instance, 0);
  } else if (!t.unified_queue && e.source == kSourceJpeg) {
    candidate = fence(RingKind::Jpeg, instance, 0);
  } else if (t.unified_queue) {
    const uint32_t ring = jpeg_ring_of(e.source);
    if (ring == kNoRing) [[unlikely]] return {};
    candidate = fence(RingKind::Jpeg, instance, ring);
  } else {
    return {};
  }
  return confirmed(EngineKind::Vcn, version, e, candidate);
}

}  // namespace

Optional<InterruptRoute> route_interrupt(EngineKind engine, IpVersion version, const IhEntry& e) {
  if (engine == EngineKind::Vcn) return route_vcn(version, e);
  uint32_t instance = 0;
  if (!instance_of(e, false, &instance)) [[unlikely]] return {};
  if (engine == EngineKind::Uvd) {
    if (e.source == kSourceDecode) return confirmed(engine, version, e, fence(RingKind::Decode, instance, 0));
    if (e.source - kSourceEncode0 < 2) return confirmed(engine, version, e, fence(RingKind::Encode, instance, e.source - kSourceEncode0));
    return {};
  }
  if (e.source != kSourceVce || e.src_data0 > 2) [[unlikely]] return {};
  return confirmed(engine, version, e, fence(RingKind::Encode, instance, e.src_data0));
}

EngineStatus vce3_acknowledge_trap(AmdVideoRegisters& regs, IpVersion vce) {
  if (vce_model(vce) != VceModel::Vce30) [[unlikely]] return EngineStatus::Unsupported;
  regs.clear_fault();
  regs.write(reg::vce30::kVceSysIntStatus, reg::vce30::kVceSysIntStatus_VceSysIntTrapInterruptInt.mask());
  return regs.fault() ? EngineStatus::RegisterFault : EngineStatus::Ok;
}

}  // namespace hardware::amd_video
