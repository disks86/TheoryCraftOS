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
// The register workarounds, tunings and whitelists of docs/Hardware/Intel/Xe2Xe3.md section 16, tabulated in Xe2Xe3.Workarounds.md
// and generated into IntelXe2WorkaroundTables.hpp by generate_workarounds.py. This file evaluates them for one GT and fills the saved
// register lists of 6.4 (IntelXe2RegisterList):
//
//   - the GT list (GT workarounds, then GT tunings), applied by MMIO at 7.2 step 11 and again after every reset and lossy resume;
//   - the engine list of each engine (engine workarounds, then engine tunings), applied at 7.2 step 14;
//   - the context list of an engine class (context workarounds, then context tunings), written into the default image (10.4);
//   - the whitelist of each engine (the register whitelist, then the performance-counter trigger entries, which start denied and are
//     opened by an OA stream, 13.2).
//
// Matching follows the tables' reading rules: a graphics IP condition matches on the primary GT, a media IP condition on the media
// GT ("device whose media IP is" on either), steppings are "from up to, not including, until", and the conditions of one alternative
// must all hold. A GT rule restricted to an engine class is applied once for every engine of that class the GT has, at that engine's
// base. "Programmed once, through the first render or compute engine" matches only the lowest render or compute engine the GT has.
//
// Everything here is a pure function of the identified device, the GT's engines and two facts found during bring-up (flat CCS after
// 7.1 step 15, the steering groups after 7.4), so it runs without a device and the lists are built once at start-up.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Platform.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2RegisterList.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Topology.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::intel_xe2 {

namespace wa {

// The tables' types (IntelXe2WorkaroundTables.hpp holds the values).
enum class Cond : uint8_t {
  GraphicsVersion,       // [first, last] on the primary GT (last 0xFFFF: "and later")
  MediaVersion,          // [first, last] on the media GT
  DeviceMediaVersion,    // [first, last] of the device's media IP, on either GT
  GraphicsStep,          // graphics stepping in [first, last)
  MediaStep,             // media stepping in [first, last)
  EngineClass,           // first: the class
  FirstRenderOrCompute,  // the lowest render or compute engine of the GT
  DiscontiguousDss,      // the enabled Xe-core steering groups are not 0, 1, ... without a gap
  FlatCcs,               // the device has flat CCS (after the firmware check of 7.1 step 15)
  Integrated,            // not a discrete part
  MultiQueueClass,       // the engine's class supports multi-queue (copy and compute on graphics IP with multi-queue)
  Mert,                  // the device has a MERT (Crescent Island)
};
struct Condition {
  Cond kind;
  uint16_t first;
  uint16_t last;
};
struct Alternative {
  uint16_t first;        // index into kConditions
  uint8_t count;
};
enum class Act : uint8_t { Modify, Whitelist, OaGroup };
enum class OaTrigger : uint8_t { None, Oag, Oam, Mert };   // 13.2.1: the trigger, status and head registers of a unit type
struct Action {
  Act kind;
  uint8_t flags;           // kSaveMasked, kSaveMcr
  bool engine_relative;    // offset is from the engine's MMIO base
  uint32_t offset;
  uint32_t clear;
  uint32_t set;
  WhitelistAccess access;
  OaTrigger oa;
};
enum class Table : uint8_t { GtWorkaround, EngineWorkaround, ContextWorkaround, GtTuning, EngineTuning, ContextTuning, Whitelist, OaWhitelist };
struct Rule {
  const char* name;        // the identifier (or the tuning's name) as the companion writes it
  Table table;
  uint16_t first_alternative;
  uint8_t alternatives;
  uint16_t first_action;
  uint8_t actions;
};

ArrayView<const Rule> rules();
ArrayView<const Condition> conditions(const Alternative& alternative);
ArrayView<const Alternative> alternatives(const Rule& rule);
ArrayView<const Action> actions(const Rule& rule);
// The rule named `name` in `table` (the first one: a few identifiers appear twice with different conditions); null if none.
const Rule* find(Table table, const char* name);

}  // namespace wa

// What the rules are matched against: one GT of an identified device.
struct Xe2WaTarget {
  const Xe2Identity* identity = nullptr;
  Gt gt = Gt::Primary;
  EngineMask engines = 0;          // the GT's engines after the fuses (7.4)
  bool flat_ccs = false;           // 7.1 step 15
  bool discontiguous_dss = false;  // discontiguous_dss_groups() of the GT's topology
};

// What a rule is matched for: nothing (a GT rule without an engine condition), an engine, or an engine class (a context list).
struct Xe2WaSubject {
  bool has_class = false;
  EngineClass engine_class = EngineClass::Render;
  bool has_engine = false;
  EngineId engine = EngineId::Count;
};

// Whether the GT's enabled Xe-cores (either mask) fall into steering groups that are not 0, 1, 2, ... without a gap (group = Xe-core /
// dss_per_group). A GT with no Xe-core has none. See the status file: the rule is taken from the Linux tree.
bool discontiguous_dss_groups(const Xe2Topology& topology, uint32_t dss_per_group);

// The lowest render or compute engine of `engines`, or EngineId::Count.
EngineId first_render_or_compute(EngineMask engines);

// Whether one rule matches `subject` on `target`.
bool rule_matches(const wa::Rule& rule, const Xe2WaTarget& target, const Xe2WaSubject& subject);

struct Xe2WaBuild {
  ListStatus status = ListStatus::Ok;
  const char* rule = nullptr;      // on failure: the rule whose entry did not fit
  uint32_t matched = 0;            // rules that matched (an engine-class GT rule counts once per engine)
};

// The GT list: GT workarounds, then GT tunings. `out` is cleared first and cleared again on failure (nothing half-built is applied).
[[nodiscard]] Xe2WaBuild build_gt_list(const Xe2WaTarget& target, Xe2RegisterList& out);
// The engine list of `engine`, which must be one of the target's engines on its GT (BadEntry otherwise).
[[nodiscard]] Xe2WaBuild build_engine_list(const Xe2WaTarget& target, EngineId engine, Xe2RegisterList& out);
// The context list of an engine class (offsets are not engine-relative in these tables; an engine-relative entry would be BadEntry).
[[nodiscard]] Xe2WaBuild build_context_list(const Xe2WaTarget& target, EngineClass engine_class, Xe2RegisterList& out);
// The whitelist of `engine`: the register whitelist, then the OA trigger entries (denied until an OA stream opens them, 13.2).
[[nodiscard]] Xe2WaBuild build_whitelist(const Xe2WaTarget& target, EngineId engine, Xe2Whitelist& out);

// The OA trigger registers of a unit type (13.2.1): the MMIO trigger (read-write), the status (read-only) and the head pointer (the
// tail pointer for MERT OA; read-only, four registers), all denied. OAM has three units (SAG, SCMI 0, SCMI 1): nine entries.
struct Xe2OaTriggerSet {
  static constexpr uint32_t kMax = 9;
  Xe2WhitelistEntry entries[kMax] = {};
  uint32_t count = 0;
  ArrayView<const Xe2WhitelistEntry> view() const { return ArrayView<const Xe2WhitelistEntry>(entries, count); }
};
Xe2OaTriggerSet oa_trigger_entries(wa::OaTrigger group);

}  // namespace hardware::intel_xe2
