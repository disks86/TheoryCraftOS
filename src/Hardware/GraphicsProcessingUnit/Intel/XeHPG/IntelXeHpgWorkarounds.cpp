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

#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgWorkarounds.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemMcr.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemUncore.hpp"

namespace hardware::intel_xehpg {

namespace {

using intel_mem::EngineClass;

constexpr uint8_t kRegKeep = kWaRegMcr | kWaRegMasked;
// RING_FORCE_TO_NONPRIV bits that hold state: deny 30, access 29:28, address 25:2, range 1:0 (XeHPG.md 5.2).
constexpr uint32_t kNonprivDefined = (1u << 30) | (3u << 28) | 0x03FFFFFCu | 3u;

bool in_range(uint16_t value, uint16_t low, uint16_t high) { return static_cast<uint16_t>(value - low) <= static_cast<uint16_t>(high - low); }

bool same_engine(const XeHpgEngine* a, const XeHpgEngine& b) {
  return a != nullptr && a->engine_class == b.engine_class && a->instance == b.instance && a->gt == b.gt;
}

WaEntry entry_of(const WaRule& rule, const XeHpgEngine* engine) {
  WaEntry e;
  e.offset = (rule.reg_flags & kWaRegEngineBase) && engine ? engine->base + rule.offset : rule.offset;
  e.clear = rule.clear;
  e.set = rule.set;
  e.read_mask = rule.read_mask;
  e.reg_flags = static_cast<uint8_t>(rule.reg_flags & kRegKeep);
  return e;
}

// Replicated on this GT (6.3): reached through the steering of IntelMemMcr. Plain registers go straight through the uncore.
bool replicated(const XeHpgIdentity& identity, GtKind gt, uint32_t offset) { return mcr_type(identity, gt, offset) != McrType::None; }

XeHpgStatus read_register(const XeHpgIdentity& identity, GtKind gt, uint32_t offset, intel_mem::IntelMemUncore& uncore,
                          intel_mem::IntelMemMcr& mcr, uint32_t* value) {
  if (replicated(identity, gt, offset)) return from_mem_status(mcr.read(offset, value));
  return uncore.read32(offset, value) ? XeHpgStatus::Ok : XeHpgStatus::NoWake;
}

XeHpgStatus write_register(const XeHpgIdentity& identity, GtKind gt, uint32_t offset, uint32_t value, intel_mem::IntelMemUncore& uncore,
                           intel_mem::IntelMemMcr& mcr) {
  if (replicated(identity, gt, offset)) return from_mem_status(mcr.write_multicast(offset, value));
  return uncore.write32(offset, value) ? XeHpgStatus::Ok : XeHpgStatus::NoWake;
}

}  // namespace

// --- WaRegisterList

XeHpgStatus WaRegisterList::add(const WaEntry& entry) {
  if ((entry.set & ~entry.clear) != 0 || (entry.reg_flags & kWaRegEngineBase) != 0) [[unlikely]] return XeHpgStatus::BadArgument;
  if ((entry.reg_flags & kWaRegMasked) && entry.clear > 0xFFFFu) [[unlikely]] return XeHpgStatus::BadArgument;
  uint32_t at = 0;
  while (at < count_ && entries_[at].offset < entry.offset) ++at;
  if (at < count_ && entries_[at].offset == entry.offset) {
    WaEntry& old = entries_[at];
    if (((old.reg_flags ^ entry.reg_flags) & kWaRegMasked) != 0) [[unlikely]] return XeHpgStatus::Invalid;
    const uint32_t overlap = old.clear & entry.clear;
    if (((old.set ^ entry.set) & overlap) != 0) [[unlikely]] return XeHpgStatus::Invalid;
    old.set = (old.set & ~entry.clear) | entry.set;
    old.clear |= entry.clear;
    old.read_mask |= entry.read_mask;
    old.reg_flags = static_cast<uint8_t>(old.reg_flags | entry.reg_flags);
    return XeHpgStatus::Ok;
  }
  if (count_ >= kCapacity) [[unlikely]] return XeHpgStatus::NoSpace;
  for (uint32_t i = count_; i > at; --i) entries_[i] = entries_[i - 1];
  entries_[at] = entry;
  ++count_;
  return XeHpgStatus::Ok;
}

const WaEntry* WaRegisterList::find(uint32_t offset) const {
  for (const WaEntry& e : entries()) {
    if (e.offset == offset) return &e;
  }
  return nullptr;
}

// --- Rules

bool wa_rule_matches(const WaRule& rule, const XeHpgIdentity& identity, GtKind gt, const XeHpgEngine* engine, bool first_render_compute) {
  if (!identity.valid()) return false;
  const WaCondition& c = rule.when;
  const bool carries_graphics = gt == GtKind::Primary;
  const bool carries_media = identity.dg2_class() ? gt == GtKind::Primary : gt == GtKind::Media;
  if (c.graphics_max != 0 && !(carries_graphics && in_range(identity.graphics_version, c.graphics_min, c.graphics_max))) return false;
  if (c.media_max != 0 && !(carries_media && in_range(identity.media_version, c.media_min, c.media_max))) return false;
  if (c.platform == kWaPlatformDg2 && !(identity.dg2_class() && gt == GtKind::Primary)) return false;
  if (c.platform == kWaPlatformAtsM && !(identity.family() == Family::AtsM && gt == GtKind::Primary)) return false;
  if (c.die != 0 && static_cast<uint8_t>(identity.die()) != c.die) return false;
  const uint8_t stepping = identity.graphics_stepping.code;
  if (stepping < c.stepping_from) return false;
  if (c.stepping_before != 0xFF && !(stepping < c.stepping_before)) return false;   // a future stepping is above every bound
  constexpr uint8_t kEngineTerms = kWaFirstRenderCompute | kWaEvenInstance | kWaNotRenderClass;
  if (engine == nullptr) return c.engine_classes == 0 && (c.flags & kEngineTerms) == 0;
  if (engine->gt != gt) return false;
  const uint32_t class_bit = 1u << static_cast<uint32_t>(engine->engine_class);
  if (c.engine_classes != 0 && (c.engine_classes & class_bit) == 0) return false;
  if ((c.flags & kWaEvenInstance) && (engine->instance & 1u) != 0) return false;
  if ((c.flags & kWaNotRenderClass) && engine->engine_class == EngineClass::Render) return false;
  if ((c.flags & kWaFirstRenderCompute) && !first_render_compute) return false;
  return true;
}

XeHpgStatus build_gt_workarounds(const XeHpgIdentity& identity, GtKind gt, const XeHpgEngineList& engines, WaRegisterList* out) {
  out->clear();
  if (!identity.valid()) [[unlikely]] return XeHpgStatus::BadArgument;
  if (gt == GtKind::Media && !identity.mtl_class()) [[unlikely]] return XeHpgStatus::BadArgument;
  for (const WaRule& rule : kWaRules) {
    if (rule.list != WaList::Gt) continue;
    if (rule.when.flags & kWaPerEngine) {
      for (const XeHpgEngine& e : engines.view()) {
        if (!wa_rule_matches(rule, identity, gt, &e, false)) continue;
        const XeHpgStatus st = out->add(entry_of(rule, &e));
        if (st != XeHpgStatus::Ok) [[unlikely]] return st;
      }
      continue;
    }
    if (!wa_rule_matches(rule, identity, gt, nullptr, false)) continue;
    const XeHpgStatus st = out->add(entry_of(rule, nullptr));
    if (st != XeHpgStatus::Ok) [[unlikely]] return st;
  }
  return XeHpgStatus::Ok;
}

XeHpgStatus build_whitelist(const XeHpgIdentity& identity, const XeHpgEngine& engine, WaWhitelist* out) {
  *out = WaWhitelist{};
  if (!identity.valid()) [[unlikely]] return XeHpgStatus::BadArgument;
  WaWhitelist list;
  for (const WaRule& rule : kWaRules) {
    if (rule.list != WaList::Whitelist || !wa_rule_matches(rule, identity, engine.gt, &engine, false)) continue;
    const uint32_t offset = (rule.reg_flags & kWaRegEngineBase) ? engine.base + rule.offset : rule.offset;
    const uint32_t slot = nonpriv_slot(offset, rule.set);
    bool duplicate = false;
    for (uint32_t i = 0; i < list.used; ++i) duplicate |= list.slots[i] == slot;
    if (duplicate) continue;
    if (list.used >= kNonprivSlots) [[unlikely]] return XeHpgStatus::NoSpace;
    list.slots[list.used++] = slot;
  }
  for (uint32_t i = list.used; i < kNonprivSlots; ++i) list.slots[i] = nonpriv_slot(engine.base + kNonprivUnusedOffset, kNonprivReadOnly);
  *out = list;
  return XeHpgStatus::Ok;
}

XeHpgStatus build_engine_workarounds(const XeHpgIdentity& identity, const XeHpgEngineList& engines, const XeHpgEngine& engine,
                                     WaRegisterList* out) {
  out->clear();
  if (!identity.valid()) [[unlikely]] return XeHpgStatus::BadArgument;
  const bool first = same_engine(engines.first_render_compute(), engine);
  for (const WaRule& rule : kWaRules) {
    if (rule.list != WaList::Engine || !wa_rule_matches(rule, identity, engine.gt, &engine, first)) continue;
    const XeHpgStatus st = out->add(entry_of(rule, &engine));
    if (st != XeHpgStatus::Ok) [[unlikely]] return st;
  }
  WaWhitelist whitelist;
  XeHpgStatus st = build_whitelist(identity, engine, &whitelist);
  if (st != XeHpgStatus::Ok) [[unlikely]] return st;
  for (uint32_t i = 0; i < kNonprivSlots; ++i) {
    WaEntry e;
    e.offset = engine.base + kNonprivSlotBase + 4 * i;
    e.clear = 0xFFFFFFFFu;
    e.set = whitelist.slots[i];
    e.read_mask = kNonprivDefined;
    st = out->add(e);
    if (st != XeHpgStatus::Ok) [[unlikely]] return st;
  }
  return XeHpgStatus::Ok;
}

XeHpgStatus build_context_workarounds(const XeHpgIdentity& identity, const XeHpgEngine& engine, WaRegisterList* out) {
  out->clear();
  if (!identity.valid()) [[unlikely]] return XeHpgStatus::BadArgument;
  for (const WaRule& rule : kWaRules) {
    if (rule.list != WaList::Context || !wa_rule_matches(rule, identity, engine.gt, &engine, false)) continue;
    const XeHpgStatus st = out->add(entry_of(rule, &engine));
    if (st != XeHpgStatus::Ok) [[unlikely]] return st;
  }
  return add_engine_context_defaults(identity, engine, out);   // 7.6 step 5: BLIT_CCTL is part of the copy engine's context
}

// --- Applying

XeHpgStatus apply_workarounds(const XeHpgIdentity& identity, GtKind gt, const WaRegisterList& list, intel_mem::IntelMemUncore& uncore,
                              intel_mem::IntelMemMcr& mcr, WaApplyResult* result) {
  *result = WaApplyResult{};
  if (!identity.valid() || (gt == GtKind::Media) != uncore.media_gt()) [[unlikely]] return XeHpgStatus::BadArgument;
  for (const WaEntry& e : list.entries()) {
    uint32_t value = 0;
    if (e.reg_flags & kWaRegMasked) {
      value = e.masked_value();
    } else if (e.full_value()) {
      value = e.set;
    } else {
      uint32_t old = 0;
      const XeHpgStatus st = read_register(identity, gt, e.offset, uncore, mcr, &old);
      if (st != XeHpgStatus::Ok) [[unlikely]] {
        result->failed_offset = e.offset;
        return st;
      }
      if (old == 0xFFFFFFFFu) [[unlikely]] {
        result->failed_offset = e.offset;
        return XeHpgStatus::Dead;
      }
      value = (old & ~e.clear) | e.set;
    }
    const XeHpgStatus st = write_register(identity, gt, e.offset, value, uncore, mcr);
    if (st != XeHpgStatus::Ok) [[unlikely]] {
      result->failed_offset = e.offset;
      return st;
    }
    ++result->written;
  }
  for (const WaEntry& e : list.entries()) {
    if (e.read_mask == 0) continue;
    uint32_t back = 0;
    const XeHpgStatus st = read_register(identity, gt, e.offset, uncore, mcr, &back);
    if (st != XeHpgStatus::Ok) [[unlikely]] {
      result->failed_offset = e.offset;
      return st;
    }
    if (((back ^ e.set) & e.read_mask) != 0) [[unlikely]] {
      result->failed_offset = e.offset;
      return back == 0xFFFFFFFFu ? XeHpgStatus::Dead : XeHpgStatus::Invalid;
    }
    ++result->verified;
  }
  return XeHpgStatus::Ok;
}

uint32_t guc_save_restore_list(const XeHpgIdentity& identity, const XeHpgTopology& topology, const WaRegisterList& engine_list,
                               ArrayView<WaGucRegister> out) {
  const uint32_t count = engine_list.size();
  if (out.size() < count) return count;
  uint32_t i = 0;
  for (const WaEntry& e : engine_list.entries()) {
    WaGucRegister r;
    r.offset = e.offset;
    r.masked = (e.reg_flags & kWaRegMasked) != 0;
    SteerTarget target;
    const McrType type = mcr_type(identity, topology.gt, e.offset);
    if (type != McrType::None && type != McrType::Implicit && steer_target(identity, topology, type, &target)) {
      r.steered = true;
      r.group = static_cast<uint8_t>(target.group);
      r.instance = static_cast<uint8_t>(target.instance);
    }
    out[i++] = r;
  }
  return count;
}

// --- User space (16.2)

uint16_t mesa_platform(const XeHpgIdentity& identity) {
  if (!identity.valid()) return 0;
  switch (identity.family()) {
    case Family::Dg2:
      return identity.die() == Die::G10 ? kMesaDg2G10 : identity.die() == Die::G11 ? kMesaDg2G11 : identity.die() == Die::G12 ? kMesaDg2G12 : 0;
    case Family::AtsM: return identity.die() == Die::G10 ? kMesaAtsmG10 : identity.die() == Die::G11 ? kMesaAtsmG11 : 0;
    case Family::MeteorLake: return identity.group() == Group::MtlU ? kMesaMtlU : identity.group() == Group::MtlH ? kMesaMtlH : 0;
    case Family::ArrowLake: return identity.group() == Group::ArlU ? kMesaArlU : identity.group() == Group::ArlH ? kMesaArlH : 0;
  }
  return 0;
}

bool user_workaround_applies(const UserWorkaround& wa, const XeHpgIdentity& identity) { return (wa.platforms & mesa_platform(identity)) != 0; }

const UserWorkaround* find_user_workaround(uint64_t id) {
  for (const UserWorkaround& wa : kUserWorkarounds) {
    if (wa.id == id) return &wa;
  }
  return nullptr;
}

}  // namespace hardware::intel_xehpg
