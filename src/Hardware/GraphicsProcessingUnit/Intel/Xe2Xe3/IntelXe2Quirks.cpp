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

#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Quirks.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Mmio.hpp"

namespace hardware::intel_xe2 {

Xe2DeviceWorkarounds device_workarounds(const Xe2Identity& identity) {
  Xe2DeviceWorkarounds w;
  if (!identity.valid()) [[unlikely]] return w;
  const Xe2Platform p = identity.platform;
  w.dummy_read_writes_15015404425 = needs_dummy_read_writes(p, identity.media_step.revision);
  w.display_ggtt_22019338487 = p == Xe2Platform::LunarLake;
  w.min_frequency_1200_14022085890 = p == Xe2Platform::Battlemage && identity.subplatform == Xe2Subplatform::BattlemageG21;
  w.l2_compute_side_14026539277 =
      p == Xe2Platform::NovaLakeP && stepping_in(platform_stepping(p, identity.pci_revision), kStepA0, kStepB0);
  const bool cri = p == Xe2Platform::CrescentIsland;
  w.mert_buffer_in_lmem_14026633728 = cri;
  w.mert_mpec8_only_14026746987 = cri;
  w.refuse_latency_measure_14026779378 = cri;
  return w;
}

Xe2GtWorkarounds gt_workarounds(const Xe2Identity& identity, Gt gt) {
  Xe2GtWorkarounds w;
  if (!identity.valid()) [[unlikely]] return w;
  if (gt == Gt::Primary) {
    const uint16_t g = identity.graphics_version();
    const uint8_t step = identity.graphics_step.revision;
    w.gsc_load_all_wells_14018094691 = g == 2001 || g == 2002 || g == 2004;
    w.ggtt_dummy_writes_22019338487 = g == 2001;
    w.l2_ways_16023588340 = g == 2001;
    w.render_image_state_14019789679 = g <= 2004;
    w.idle_delay_below_maxcnt_16023105232 = version_in(g, 2001, 3005);
    w.idle_delay_min_14025941587 = version_in(g, 2001, 3511);
    w.guc_quiesce_before_reset_14025883347 = version_in(g, 2004, 3005);
    w.guc_flag_900e_14025515070 = g == 2004 || g == 3000 || g == 3001 || version_in(g, 3003, 3005) ||
                                  (g == 3510 && stepping_in(step, kStepA0, kStepB0));
    w.eu_stall_handshake_14027054324 = g == 3511;
    return w;
  }
  const uint16_t m = identity.media_version();
  const uint8_t step = identity.media_step.revision;
  w.ggtt_dummy_writes_22019338487 = m == 2000 || (m == 3000 && stepping_in(step, kStepA0, kStepB0));
  w.idle_delay_below_maxcnt_16023105232 = version_in(m, 1301, 3002);
  w.idle_delay_min_14025941587 = version_in(m, 1301, 3503);
  w.guc_quiesce_before_reset_14025883347 = version_in(m, 1301, 3500);
  w.guc_flag_900e_14025515070 = version_in(m, 1301, 3000) || m == 3002 || m == 3500;
  w.no_vcs_subwell_gating_14020316580 = m == 1301;
  w.no_cached_page_tables_16029380221 = m == 3500;
  w.stolen_below_psmi_14019821291 = version_in(m, 1300, 2000);
  return w;
}

bool page_tables_cached(const Xe2Identity& identity) {
  if (!identity.valid()) [[unlikely]] return false;
  if (!identity.properties().cached_page_tables) return false;
  return !gt_workarounds(identity, Gt::Media).no_cached_page_tables_16029380221;
}

}  // namespace hardware::intel_xe2
