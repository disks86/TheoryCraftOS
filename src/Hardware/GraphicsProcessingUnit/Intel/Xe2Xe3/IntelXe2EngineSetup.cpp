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

#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2EngineSetup.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Cache.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Registers.hpp"

namespace hardware::intel_xe2 {

namespace {

constexpr uint32_t masked_set(uint32_t bits) { return (bits << 16) | bits; }

}  // namespace

Xe2EngineDefaults engine_defaults(const Xe2Identity& identity, EngineId id, bool msix) {
  Xe2EngineDefaults d;
  const Xe2Engine& e = engine(id);
  const Xe2MocsIndices mocs = mocs_indices(identity.platform);
  const bool compute_write_back =
      e.engine_class == EngineClass::Compute && identity.properties().discrete && identity.graphics_version() >= 2000;
  d.cmd_cctl = cmd_cctl_value(mocs.uncached, compute_write_back ? mocs.write_back : mocs.uncached);
  d.hwstam = 0xFFFFFFFFu;
  d.gfx_mode = masked_set(reg::kGfxDisableLegacyMode | (msix ? reg::kGfxMsixInterruptEnable : 0u));
  d.write_csfe = identity.graphics_version() >= 2001;
  d.csfe_chicken1 = masked_set(1u << 7);   // CS_PRIORITY_MEM_READ
  return d;
}

void program_engine_defaults(IntelXe2Mmio& mmio, const Xe2Identity& identity, EngineId id, bool msix, bool* rcu_mode_written) {
  const Xe2EngineDefaults d = engine_defaults(identity, id, msix);
  const uint32_t base = engine_mmio_base(id);
  mmio.write32(base + reg::engine::kRingCmdCctl, d.cmd_cctl);
  mmio.write32(base + reg::engine::kRingHwstam, d.hwstam);
  mmio.write32(base + reg::engine::kGfxMode, d.gfx_mode);
  if (d.write_csfe) mmio.write32(base + reg::engine::kCsfeChicken1, d.csfe_chicken1);
  const EngineClass c = engine(id).engine_class;
  if ((c == EngineClass::Render || c == EngineClass::Compute) && rcu_mode_written != nullptr && !*rcu_mode_written) {
    mmio.write32(reg::kRcuMode, kRcuModeComputeEnable);
    *rcu_mode_written = true;
  }
}

bool program_status_page(IntelXe2Mmio& mmio, EngineId id, uint64_t ggtt_address) {
  if ((ggtt_address & 0xFFFu) != 0 || ggtt_address > 0xFFFFF000u) [[unlikely]] return false;
  mmio.write32(engine_mmio_base(id) + reg::engine::kRingHwsPga, static_cast<uint32_t>(ggtt_address));
  return true;
}

Xe2EngineTimeouts engine_timeouts(EngineId id) {
  Xe2EngineTimeouts t;
  t.preempt_timeout_us = clamp_preempt_timeout(id, t.preempt_timeout_us);
  return t;
}

uint32_t clamp_preempt_timeout(EngineId id, uint32_t requested_us) {
  if (id == EngineId::Gsccs0 && requested_us < kGscMinPreemptTimeoutUs) return kGscMinPreemptTimeoutUs;
  return requested_us;
}

Xe2IdleDelay adjust_idle_delay(uint32_t idledly, uint32_t maxcnt, const Xe2Clock& clock, bool wa_min, bool wa_below) {
  Xe2IdleDelay out;
  out.idledly = idledly;
  if (!clock.valid || clock.timestamp_base_ps == 0 || (!wa_min && !wa_below)) return out;
  const uint64_t unit_ps = uint64_t{8} * clock.timestamp_base_ps;
  const uint64_t max_ps = uint64_t{maxcnt & kMaxCountMask} * kMaxCountUnitNs * 1000u;
  uint64_t units = idledly & kIdleDelayMask;
  uint32_t value = idledly;
  if (wa_min && units * unit_ps < kMinIdleDelayNs * 1000u) {
    units = (kMinIdleDelayNs * 1000u + unit_ps - 1) / unit_ps;
  }
  if (wa_below) {
    value &= ~kIdleInhibitSwitch;
    if (units * unit_ps >= max_ps) units = max_ps == 0 ? 0 : (max_ps - 1) / unit_ps;
  }
  if (units > kIdleDelayMask) units = kIdleDelayMask;
  value = (value & ~kIdleDelayMask) | static_cast<uint32_t>(units);
  out.changed = value != idledly;
  out.idledly = value;
  return out;
}

bool apply_idle_delay(IntelXe2Mmio& mmio, EngineId id, const Xe2Clock& clock, bool wa_min, bool wa_below) {
  if (!wa_min && !wa_below) return false;
  if (!clock.valid) return false;   // 7.3: no reference clock, no adjustment
  const uint32_t base = engine_mmio_base(id);
  const uint32_t idledly = mmio.read32(base + reg::engine::kRingIdledly);
  const uint32_t maxcnt = mmio.read32(base + reg::engine::kRingPwrctxMaxcnt);
  if (idledly == 0xFFFFFFFFu && maxcnt == 0xFFFFFFFFu) [[unlikely]] return false;   // the device stopped answering
  const Xe2IdleDelay adjusted = adjust_idle_delay(idledly, maxcnt, clock, wa_min, wa_below);
  if (!adjusted.changed) return false;
  mmio.write32(base + reg::engine::kRingIdledly, adjusted.idledly);
  return true;
}

}  // namespace hardware::intel_xe2
