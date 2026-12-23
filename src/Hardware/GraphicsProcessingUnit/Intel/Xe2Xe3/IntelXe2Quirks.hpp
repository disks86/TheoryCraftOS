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
// The workarounds of docs/Hardware/Intel/Xe2Xe3.md 16.1 and 16.2: those that change a sequence or a firmware parameter rather than
// a register value. Each is a pure function of the identified device; the sections that carry out the effect ask these predicates.
//
// A condition on the graphics version matches on the primary GT, a condition on the media version on the media GT (the workaround
// tables of 16 name one or the other; "graphics X or media Y" is evaluated per GT). The unit drives the physical function only, so
// the "not on a VF" conditions always hold.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Platform.hpp"

namespace hardware::intel_xe2 {

// 16.1: device-level.
struct Xe2DeviceWorkarounds {
  bool dummy_read_writes_15015404425 = false;     // four dummy writes before every read (6.1)
  bool display_ggtt_22019338487 = false;          // the display variant (Lunar Lake): the display unit's
  bool min_frequency_1200_14022085890 = false;    // Battlemage G21: minimum GT frequency 1200 MHz on every GT (15.1)
  bool l2_compute_side_14026539277 = false;       // Nova Lake P A0 up to B0: L2COMPUTESIDECTRL bits 2:1 = 0 (7.2 step 10)
  bool mert_buffer_in_lmem_14026633728 = false;   // Crescent Island (13.2.3)
  bool mert_mpec8_only_14026746987 = false;       // Crescent Island
  bool refuse_latency_measure_14026779378 = false;   // Crescent Island
};
Xe2DeviceWorkarounds device_workarounds(const Xe2Identity& identity);

// 16.2: per GT.
struct Xe2GtWorkarounds {
  bool gsc_load_all_wells_14018094691 = false;    // graphics 20.01, 20.02, 20.04 (primary GT; the GSC itself is on the media GT)
  bool ggtt_dummy_writes_22019338487 = false;     // graphics 20.01; media 20.00; media 30.00 A0 up to B0
  bool l2_ways_16023588340 = false;               // graphics 20.01
  bool render_image_state_14019789679 = false;    // graphics up to 20.04
  bool idle_delay_below_maxcnt_16023105232 = false;   // graphics 20.01 to 30.05; media 13.01 to 30.02
  bool idle_delay_min_14025941587 = false;        // graphics 20.01 to 35.11; media 13.01 to 35.03
  bool guc_quiesce_before_reset_14025883347 = false;  // media 13.01 to 35.00; graphics 20.04 to 30.05
  bool guc_flag_900e_14025515070 = false;         // see 16.2: also makes indirect ring state unusable with GuC submission below 1.26
  bool no_vcs_subwell_gating_14020316580 = false; // media 13.01
  bool no_cached_page_tables_16029380221 = false; // media 35.00
  bool eu_stall_handshake_14027054324 = false;    // graphics 35.11
  bool stolen_below_psmi_14019821291 = false;     // media 13.00 to 20.00
};
Xe2GtWorkarounds gt_workarounds(const Xe2Identity& identity, Gt gt);

// 9.4.2: whether page-table memory may be written through write-back CPU mappings: the platform walks coherently (Nova Lake P) and
// workaround 16029380221 does not apply to its media GT (it turns the feature off for the whole device).
bool page_tables_cached(const Xe2Identity& identity);

}  // namespace hardware::intel_xe2
