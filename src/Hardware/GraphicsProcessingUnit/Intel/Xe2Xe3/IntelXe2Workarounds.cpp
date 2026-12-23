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
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Workarounds.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Registers.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2WorkaroundTables.hpp"

namespace hardware::intel_xe2 {

namespace wa {

ArrayView<const Rule> rules() { return ArrayView<const Rule>(kRules); }

ArrayView<const Condition> conditions(const Alternative& alternative) {
  return ArrayView<const Condition>(kConditions).subview(alternative.first, alternative.count);
}

ArrayView<const Alternative> alternatives(const Rule& rule) {
  return ArrayView<const Alternative>(kAlternatives).subview(rule.first_alternative, rule.alternatives);
}

ArrayView<const Action> actions(const Rule& rule) {
  return ArrayView<const Action>(kActions).subview(rule.first_action, rule.actions);
}

namespace {
bool same_name(const char* a, const char* b) {
  while (*a != '\0' && *a == *b) {
    ++a;
    ++b;
  }
  return *a == *b;
}
}  // namespace

const Rule* find(Table table, const char* name) {
  for (const Rule& rule : rules()) {
    if (rule.table == table && same_name(rule.name, name)) return &rule;
  }
  return nullptr;
}

}  // namespace wa

namespace {

constexpr EngineMask kRenderComputeMask = engine_bit(EngineId::Rcs0) | engine_bit(EngineId::Ccs0) | engine_bit(EngineId::Ccs1) |
                                          engine_bit(EngineId::Ccs2) | engine_bit(EngineId::Ccs3);

bool condition_holds(const wa::Condition& c, const Xe2WaTarget& target, const Xe2WaSubject& subject) {
  const Xe2Identity& id = *target.identity;
  switch (c.kind) {
    case wa::Cond::GraphicsVersion:
      return target.gt == Gt::Primary && version_in(id.graphics_version(), c.first, c.last);
    case wa::Cond::MediaVersion:
      return target.gt == Gt::Media && version_in(id.media_version(), c.first, c.last);
    case wa::Cond::DeviceMediaVersion:
      return version_in(id.media_version(), c.first, c.last);
    case wa::Cond::GraphicsStep:
      return stepping_in(id.graphics_step.revision, static_cast<uint8_t>(c.first), static_cast<uint8_t>(c.last));
    case wa::Cond::MediaStep:
      return stepping_in(id.media_step.revision, static_cast<uint8_t>(c.first), static_cast<uint8_t>(c.last));
    case wa::Cond::EngineClass:
      return subject.has_class && static_cast<uint16_t>(subject.engine_class) == c.first;
    case wa::Cond::FirstRenderOrCompute:
      return subject.has_engine && subject.engine == first_render_or_compute(target.engines);
    case wa::Cond::DiscontiguousDss:
      return target.discontiguous_dss;
    case wa::Cond::FlatCcs:
      return target.flat_ccs;
    case wa::Cond::Integrated:
      return !id.properties().discrete;
    case wa::Cond::MultiQueueClass:
      return subject.has_class && id.graphics != nullptr && id.graphics->multi_queue &&
             (subject.engine_class == EngineClass::Copy || subject.engine_class == EngineClass::Compute);
    case wa::Cond::Mert:
      return id.properties().sysctrl_ras_mert;
  }
  return false;
}

bool rule_has_class_condition(const wa::Rule& rule) {
  for (const wa::Alternative& alt : wa::alternatives(rule)) {
    for (const wa::Condition& c : wa::conditions(alt)) {
      if (c.kind == wa::Cond::EngineClass || c.kind == wa::Cond::MultiQueueClass) return true;
    }
  }
  return false;
}

Xe2WaSubject engine_subject(EngineId id) {
  Xe2WaSubject s;
  s.has_class = true;
  s.engine_class = engine(id).engine_class;
  s.has_engine = true;
  s.engine = id;
  return s;
}

// Adds the Modify actions of a matched rule to `out`, engine-relative offsets at `base`. False (with the status) on a list error.
ListStatus add_modify_actions(const wa::Rule& rule, bool has_base, uint32_t base, Xe2RegisterList& out) {
  for (const wa::Action& action : wa::actions(rule)) {
    if (action.kind != wa::Act::Modify) [[unlikely]] return ListStatus::BadEntry;
    if (action.engine_relative && !has_base) [[unlikely]] return ListStatus::BadEntry;
    Xe2SavedRegister entry;
    entry.offset = action.engine_relative ? base + action.offset : action.offset;
    entry.clear = action.clear;
    entry.set = action.set;
    entry.read_mask = action.clear | action.set;
    entry.flags = action.flags;
    const ListStatus status = out.add(entry);
    if (status != ListStatus::Ok) [[unlikely]] return status;
  }
  return ListStatus::Ok;
}

bool engine_on_target(const Xe2WaTarget& target, EngineId id) {
  return static_cast<uint32_t>(id) < kEngineCount && (target.engines & engine_bit(id)) != 0 && engine(id).gt == target.gt;
}

Xe2WaBuild fail(Xe2WaBuild build, ListStatus status, const wa::Rule* rule, Xe2RegisterList& out) {
  out.clear();
  build.status = status;
  build.rule = rule ? rule->name : nullptr;
  return build;
}

// Workarounds before tunings, as the lists are applied in order (16).
constexpr wa::Table kGtTables[] = {wa::Table::GtWorkaround, wa::Table::GtTuning};
constexpr wa::Table kEngineTables[] = {wa::Table::EngineWorkaround, wa::Table::EngineTuning};
constexpr wa::Table kContextTables[] = {wa::Table::ContextWorkaround, wa::Table::ContextTuning};
constexpr wa::Table kWhitelistTables[] = {wa::Table::Whitelist, wa::Table::OaWhitelist};
constexpr uint64_t kOamUnitBases[] = {reg::kXeOamSagBaseAdj, reg::kXeOamScmi0BaseAdj, reg::kXeOamScmi1BaseAdj};

}  // namespace

bool discontiguous_dss_groups(const Xe2Topology& topology, uint32_t dss_per_group) {
  if (dss_per_group == 0) [[unlikely]] return false;
  int32_t last_group = -1;
  const uint32_t limit = 32u * kMaxDssWords;
  for (uint32_t n = 0; n < limit; ++n) {
    if (!topology.has_dss(n)) continue;
    const int32_t group = static_cast<int32_t>(n / dss_per_group);
    if (group != last_group) {
      if (group - last_group > 1) return true;
      last_group = group;
    }
  }
  return false;
}

EngineId first_render_or_compute(EngineMask engines) {
  const EngineMask mask = engines & kRenderComputeMask;
  if (mask == 0) return EngineId::Count;
  return static_cast<EngineId>(__builtin_ctz(mask));
}

bool rule_matches(const wa::Rule& rule, const Xe2WaTarget& target, const Xe2WaSubject& subject) {
  if (target.identity == nullptr || !target.identity->valid()) [[unlikely]] return false;
  for (const wa::Alternative& alt : wa::alternatives(rule)) {
    bool all = true;
    for (const wa::Condition& c : wa::conditions(alt)) all = all && condition_holds(c, target, subject);
    if (all) return true;
  }
  return false;
}

Xe2WaBuild build_gt_list(const Xe2WaTarget& target, Xe2RegisterList& out) {
  Xe2WaBuild build;
  out.clear();
  for (const wa::Table table : kGtTables) {
    for (const wa::Rule& rule : wa::rules()) {
      if (rule.table != table) continue;
      if (!rule_has_class_condition(rule)) {
        if (!rule_matches(rule, target, Xe2WaSubject{})) continue;
        ++build.matched;
        const ListStatus status = add_modify_actions(rule, false, 0, out);
        if (status != ListStatus::Ok) [[unlikely]] return fail(build, status, &rule, out);
        continue;
      }
      // A GT rule restricted to an engine class: once for every engine of that class the GT has, at the engine's base.
      for (const Xe2Engine& e : engines()) {
        if (!engine_on_target(target, e.id) || !rule_matches(rule, target, engine_subject(e.id))) continue;
        ++build.matched;
        const ListStatus status = add_modify_actions(rule, true, e.base, out);
        if (status != ListStatus::Ok) [[unlikely]] return fail(build, status, &rule, out);
      }
    }
  }
  return build;
}

Xe2WaBuild build_engine_list(const Xe2WaTarget& target, EngineId id, Xe2RegisterList& out) {
  Xe2WaBuild build;
  out.clear();
  if (!engine_on_target(target, id)) [[unlikely]] return fail(build, ListStatus::BadEntry, nullptr, out);
  const Xe2WaSubject subject = engine_subject(id);
  for (const wa::Table table : kEngineTables) {
    for (const wa::Rule& rule : wa::rules()) {
      if (rule.table != table || !rule_matches(rule, target, subject)) continue;
      ++build.matched;
      const ListStatus status = add_modify_actions(rule, true, engine(id).base, out);
      if (status != ListStatus::Ok) [[unlikely]] return fail(build, status, &rule, out);
    }
  }
  return build;
}

Xe2WaBuild build_context_list(const Xe2WaTarget& target, EngineClass engine_class, Xe2RegisterList& out) {
  Xe2WaBuild build;
  out.clear();
  Xe2WaSubject subject;
  subject.has_class = true;
  subject.engine_class = engine_class;
  for (const wa::Table table : kContextTables) {
    for (const wa::Rule& rule : wa::rules()) {
      if (rule.table != table || !rule_matches(rule, target, subject)) continue;
      ++build.matched;
      const ListStatus status = add_modify_actions(rule, false, 0, out);
      if (status != ListStatus::Ok) [[unlikely]] return fail(build, status, &rule, out);
    }
  }
  return build;
}

Xe2OaTriggerSet oa_trigger_entries(wa::OaTrigger group) {
  Xe2OaTriggerSet set;
  auto add_unit = [&set](uint32_t trigger, uint32_t status, uint32_t head) {
    set.entries[set.count++] = Xe2WhitelistEntry{trigger, WhitelistAccess::ReadWrite, WhitelistRange::One, true};
    set.entries[set.count++] = Xe2WhitelistEntry{status, WhitelistAccess::ReadOnly, WhitelistRange::One, true};
    set.entries[set.count++] = Xe2WhitelistEntry{head, WhitelistAccess::ReadOnly, WhitelistRange::Four, true};
  };
  switch (group) {
    case wa::OaTrigger::Oag:
      add_unit(reg::kOagMmiotrigger, reg::kOagOastatus, reg::kOagOaheadptr);
      break;
    case wa::OaTrigger::Oam:
      for (const uint64_t base : kOamUnitBases) {
        add_unit(static_cast<uint32_t>(base + reg::kOamMmioTrgOffset), static_cast<uint32_t>(base + reg::kOamStatusOffset),
                 static_cast<uint32_t>(base + reg::kOamHeadPointerOffset));
      }
      break;
    case wa::OaTrigger::Mert:
      add_unit(reg::kOamertMmioTrg, reg::kOamertStatus, reg::kOamertTailPointer);
      break;
    case wa::OaTrigger::None:
      break;
  }
  return set;
}

Xe2WaBuild build_whitelist(const Xe2WaTarget& target, EngineId id, Xe2Whitelist& out) {
  Xe2WaBuild build;
  out.clear();
  auto failed = [&](ListStatus status, const wa::Rule* rule) {
    out.clear();
    build.status = status;
    build.rule = rule ? rule->name : nullptr;
    return build;
  };
  if (!engine_on_target(target, id)) [[unlikely]] return failed(ListStatus::BadEntry, nullptr);
  const Xe2WaSubject subject = engine_subject(id);
  for (const wa::Table table : kWhitelistTables) {
    for (const wa::Rule& rule : wa::rules()) {
      if (rule.table != table || !rule_matches(rule, target, subject)) continue;
      ++build.matched;
      for (const wa::Action& action : wa::actions(rule)) {
        if (action.kind == wa::Act::OaGroup) {
          const Xe2OaTriggerSet set = oa_trigger_entries(action.oa);
          if (set.count == 0) [[unlikely]] return failed(ListStatus::BadEntry, &rule);
          for (const Xe2WhitelistEntry& entry : set.view()) {
            const ListStatus status = out.add(entry);
            if (status != ListStatus::Ok) [[unlikely]] return failed(status, &rule);
          }
          continue;
        }
        if (action.kind != wa::Act::Whitelist) [[unlikely]] return failed(ListStatus::BadEntry, &rule);
        Xe2WhitelistEntry entry;
        // An engine-relative register is listed at the engine's base as 3.1 gives it (the command streamer's own view).
        entry.offset = action.engine_relative ? engine(id).base + action.offset : action.offset;
        entry.access = action.access;
        const ListStatus status = out.add(entry);
        if (status != ListStatus::Ok) [[unlikely]] return failed(status, &rule);
      }
    }
  }
  return build;
}

}  // namespace hardware::intel_xe2
