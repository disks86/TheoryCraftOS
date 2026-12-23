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

#include "Hardware/GraphicsProcessingUnit/Broadcom/VideoCoreVIandVII/Vc6V3dChip.hpp"
#include "Hardware/GraphicsProcessingUnit/Broadcom/VideoCoreVIandVII/Vc6V3dCounters.hpp"
#include "Hardware/GraphicsProcessingUnit/Broadcom/VideoCoreVIandVII/Vc6V3dRegisters.hpp"

namespace hardware::vc6_v3d {

const Vc6V3dChipInfo* chip_for(const driver::PlatformDevice& device) {
  for (uint32_t i = 0; i < device.compatible_count; ++i) {
    for (const Vc6V3dChipInfo& chip : kChips) {
      if (device.compatible[i].equals(chip.compatible)) return &chip;
    }
  }
  return nullptr;
}

const char* node_error_name(NodeError error) {
  switch (error) {
    case NodeError::None: return "ok";
    case NodeError::NoHub: return "no hub window";
    case NodeError::NoCore: return "no core0 window";
    case NodeError::NoSms: return "no sms window";
    case NodeError::NoGca: return "no gca window";
    case NodeError::NoBridge: return "no bridge window and no reset controller";
    case NodeError::WindowTooSmall: return "a register window is too small";
    case NodeError::NoInterrupt: return "no interrupt";
  }
  return "?";
}

NodeError parse_node(const driver::PlatformDevice& device, const Vc6V3dChipInfo& chip, Vc6V3dNodeResources* out) {
  Vc6V3dNodeResources r;
  r.hub = device.range("hub");
  r.core = device.range("core0");
  if (!r.hub) [[unlikely]] return NodeError::NoHub;
  if (!r.core) [[unlikely]] return NodeError::NoCore;
  if (r.hub->bytes < chip.hub_bytes || r.core->bytes < chip.core_bytes) [[unlikely]] return NodeError::WindowTooSmall;
  r.has_reset = device.reference(driver::PlatformReferenceKind::Reset, StringView()) != nullptr;
  r.has_clock = device.reference(driver::PlatformReferenceKind::Clock, StringView()) != nullptr;
  r.has_power_domain = device.reference(driver::PlatformReferenceKind::PowerDomain, StringView()) != nullptr;
  if (chip.needs_sms) {
    r.sms = device.range("sms");
    if (!r.sms) [[unlikely]] return NodeError::NoSms;
    if (r.sms->bytes < kSmsMinBytes) [[unlikely]] return NodeError::WindowTooSmall;
  }
  if (chip.needs_gca) {
    r.gca = device.range("gca");
    if (!r.gca) [[unlikely]] return NodeError::NoGca;
    if (r.gca->bytes < kGcaMinBytes) [[unlikely]] return NodeError::WindowTooSmall;
  }
  // Section 7.1 step 2: the bridge is mapped only when there is no reset line.
  if (chip.bridge_without_reset && !r.has_reset) {
    r.bridge = device.range("bridge");
    if (!r.bridge) [[unlikely]] return NodeError::NoBridge;
    if (r.bridge->bytes < kBridgeMinBytes) [[unlikely]] return NodeError::WindowTooSmall;
  }
  if (device.interrupt_count == 0) [[unlikely]] return NodeError::NoInterrupt;
  r.hub_interrupt = &device.interrupts[0];
  r.core_interrupt = device.interrupt_count >= 2 ? &device.interrupts[1] : nullptr;
  *out = r;
  return NodeError::None;
}

Vc6V3dIdentity decode_identity(uint32_t hub1, uint32_t hub2, uint32_t hub3, uint32_t core0, uint32_t core1, uint32_t core2) {
  using driver::RegisterField;
  // The field positions of section 1 ("Identification registers").
  constexpr RegisterField kTver{0, 4}, kRev{4, 4}, kNcores{8, 4}, kNhosts{12, 4};
  constexpr uint32_t kWithL3c = 1u << 16, kWithTfu = 1u << 17, kWithTsy = 1u << 18, kWithMso = 1u << 19;
  constexpr RegisterField kL3cNkb{0, 8};
  constexpr uint32_t kWithMmu = 1u << 8;
  constexpr RegisterField kIpIdx{0, 8}, kIpRev{8, 8}, kCompatRev{16, 8};
  constexpr RegisterField kCoreVer{24, 8};
  constexpr RegisterField kCoreRev{0, 4}, kNslc{4, 4}, kQups{8, 4}, kNtmu{12, 4}, kNsem{16, 8}, kVpmSize{28, 4};
  constexpr uint32_t kBcgInt = 1u << 28;

  Vc6V3dIdentity id;
  id.hub_ident1 = hub1;
  id.hub_ident2 = hub2;
  id.hub_ident3 = hub3;
  id.core_ident0 = core0;
  id.core_ident1 = core1;
  id.core_ident2 = core2;
  id.tver = kTver.take(hub1);
  id.rev = kRev.take(hub1);
  id.cores = kNcores.take(hub1);
  id.hosts = kNhosts.take(hub1);
  id.with_l3c = (hub1 & kWithL3c) != 0;
  id.with_tfu = (hub1 & kWithTfu) != 0;
  id.with_tsy = (hub1 & kWithTsy) != 0;
  id.with_mso = (hub1 & kWithMso) != 0;
  id.l3c_kib = kL3cNkb.take(hub2);
  id.with_mmu = (hub2 & kWithMmu) != 0;
  id.ip_index = kIpIdx.take(hub3);
  id.ip_revision = kIpRev.take(hub3);
  id.compat_revision = kCompatRev.take(hub3);
  id.core_version_major = kCoreVer.take(core0);
  id.core_version_minor = kCoreRev.take(core1);
  id.slices = kNslc.take(core1);
  id.qpus_per_slice = kQups.take(core1);
  id.tmus_per_slice = kNtmu.take(core1);
  id.semaphores = kNsem.take(core1);
  id.vpm_size_field = kVpmSize.take(core1);
  id.bcg_int = (core2 & kBcgInt) != 0;
  return id;
}

Vc6V3dIdentity read_identity(driver::IRegisterSpace& hub, driver::IRegisterSpace& core) {
  const uint32_t hub1 = hub.read32(reg::kHubIdent1);
  const uint32_t hub2 = hub.read32(reg::kHubIdent2);
  const uint32_t hub3 = hub.read32(reg::kHubIdent3);
  const uint32_t core0 = core.read32(reg::kCoreIdent0);
  const uint32_t core1 = core.read32(reg::kCoreIdent1);
  const uint32_t core2 = core.read32(reg::kCoreIdent2);
  return decode_identity(hub1, hub2, hub3, core0, core1, core2);
}

const char* identity_error_name(IdentityError error) {
  switch (error) {
    case IdentityError::None: return "ok";
    case IdentityError::NoAnswer: return "the identification registers do not answer";
    case IdentityError::VersionMismatch: return "the hub reports another V3D version than the compatible";
    case IdentityError::CoreMismatch: return "the core reports another version than the hub";
    case IdentityError::NoMmu: return "no MMU";
    case IdentityError::NoCores: return "no core";
  }
  return "?";
}

IdentityError check_identity(const Vc6V3dIdentity& identity, const Vc6V3dChipInfo& chip) {
  const bool all_ones = identity.hub_ident1 == 0xFFFFFFFFu && identity.core_ident0 == 0xFFFFFFFFu;
  const bool all_zero = identity.hub_ident1 == 0 && identity.core_ident0 == 0;
  if (all_ones | all_zero) [[unlikely]] return IdentityError::NoAnswer;
  if (identity.version() != chip.version) [[unlikely]] return IdentityError::VersionMismatch;
  if (identity.core_version() != chip.version) [[unlikely]] return IdentityError::CoreMismatch;
  if (!identity.with_mmu) [[unlikely]] return IdentityError::NoMmu;
  if (identity.cores == 0) [[unlikely]] return IdentityError::NoCores;
  return IdentityError::None;
}

Vc6V3dFeatures features_of(const Vc6V3dIdentity& identity) {
  Vc6V3dFeatures f;
  const uint32_t v = identity.version();
  const uint32_t rev = identity.ip_revision;
  f.version = v;
  f.revision = rev;
  const bool v71 = v >= 71;
  f.csd_cfg4_is_batch_count = v71 && rev >= 6;
  f.float_unpack_max0 = v71 && (rev >= 7 || (rev == 6 && identity.compat_revision >= 4));
  f.unpack_saturate = version_at_least(identity.tver, identity.rev, rev, 4, 5, 7);
  f.draw_index_record = v71 && rev >= 10;
  f.gfxh1461_fixed = version_at_least(identity.tver, identity.rev, rev, 4, 3, 18);
  f.needs_default_attributes = v <= 42;
  f.has_csd = v >= 41;
  f.has_tfu = identity.with_tfu;
  f.has_perfmon = v >= 41;
  f.has_gca = v < 41;
  f.has_sms = v71;
  f.misccfg_ovrtmuout = v < 41;
  f.l2t_flush_wait_before_clean = !v71;
  f.counter_sources = v == 42 ? counters::kSources42Count : v71 ? counters::kSources71Count : 0;
  f.render_targets = v71 ? 8 : 4;
  f.max_framebuffer = v71 ? 7680 : 4096;
  f.clipper_xy_granularity = v71 ? 64 : 256;
  f.cle_readahead = v71 ? 1024 : 256;
  f.mmu_cache_clear_bit = reg::kMmucControlClearBit.at(v);
  return f;
}

}  // namespace hardware::vc6_v3d
