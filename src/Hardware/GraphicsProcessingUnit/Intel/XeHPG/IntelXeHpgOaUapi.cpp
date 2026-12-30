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

#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgOaUapi.hpp"

namespace hardware::intel_xehpg {

namespace {

using intel_mem::IIntelMemUserMemory;
using intel_mem::IntelMemCaller;
using intel_mem::XeDeviceFacts;
using intel_mem::XeEngineClass;
using intel_mem::XeEngineFacts;
namespace err = intel_mem::err;
namespace uapi = intel_mem::uapi_xe;

// --- Formats: the interface's (type, counter select, counter size, B/C report) of each format of 13.3.
struct XeFormatRow {
  OaFormat format;
  uint8_t type;
  uint8_t counter_select;
};
constexpr XeFormatRow kXeFormats[kOaFormatCount] = {
    {OaFormat::A24u40_A14u32_B8_C8, xe_oa::kFormatTypeOag, 5},  {OaFormat::A32u40_A4u32_B8_C8, xe_oa::kFormatTypeOar, 5},
    {OaFormat::A24u64_B8_C8, xe_oa::kFormatTypeOac, 1},          {OaFormat::A22u32_R2u32_B8_C8, xe_oa::kFormatTypeOac, 2},
    {OaFormat::Mpec8u64_B8_C8, xe_oa::kFormatTypeOamMpec, 1},    {OaFormat::Mpec8u32_B8_C8, xe_oa::kFormatTypeOamMpec, 2},
};

// --- Registers a metric set may write (status file: the ranges come from the xe driver; 13.3 names none).
struct Range {
  uint32_t first, last;
};
constexpr uint32_t kFlexRegisters[7] = {0xe458, 0xe558, 0xe658, 0xe758, 0xe45c, 0xe55c, 0xe65c};   // EU_PERF_CNTL0-6
constexpr Range kBCounters[] = {
    {0xdc48, 0xdc48}, {0xdd00, 0xdd48},                                        // OAA_ENABLE, OAG_LCE0_0 .. OAA_LENABLE
    {0x2b2c, 0x2b2c}, {0xd900, 0xd91c}, {0xd920, 0xd93c}, {0xd940, 0xd97c},    // OA_PESS, start / report triggers, CEC
    {0xdc00, 0xdc3c}, {0xdc40, 0xdc40}, {0xdc44, 0xdc44},                      // SCEC, SPCTR_CNF, OAA_DBG
    {0x393000, 0x39301c}, {0x393020, 0x39303c}, {0x393040, 0x39307c}, {0x393200, 0x39323c},   // OAM triggers, CEC, MPES
};
constexpr Range kMuxMeteorLake[] = {{0x0d00, 0x0d04}, {0x0d0c, 0x0d2c}, {0x9840, 0x9840}, {0x9884, 0x9888}, {0x38d100, 0x38d114}};
constexpr Range kMuxDg2[] = {{0x0d00, 0x0d04}, {0x0d0c, 0x0d2c}, {0x9840, 0x9840}, {0x9884, 0x9888}, {0x20cc, 0x20cc}};

template <uint64_t N>
bool in_ranges(uint32_t address, const Range (&table)[N]) {
  bool hit = false;
  for (const Range& r : table) hit |= uint32_t(address - r.first) <= r.last - r.first;
  return hit;
}

bool hex_digit(uint8_t c) { return uint32_t(c - '0') < 10 || uint32_t((c | 0x20) - 'a') < 6; }

// The extension chain of the observation calls: every link read, its name checked, the property read and handed on. `handle(property,
// value)` returns 0 or a negated errno.
template <class Handler>
int32_t walk_properties(IIntelMemUserMemory& user, uint64_t first, Handler&& handle) {
  uint64_t address = first;
  for (uint32_t links = 0;; ++links) {
    if (links >= xe_oa::kMaxUserExtensions) [[unlikely]] return -err::kTooBig;
    if (address > ~uint64_t{0} - sizeof(uapi::XeExtSetProperty)) [[unlikely]] return -err::kFault;
    uapi::XeUserExtension ext{};
    if (!intel_mem::user_read(user, address, &ext)) [[unlikely]] return -err::kFault;
    if (ext.pad != 0 || ext.name != xe_oa::kExtensionSetProperty) [[unlikely]] return -err::kInval;
    uapi::XeExtSetProperty property{};
    if (!intel_mem::user_read(user, address, &property)) [[unlikely]] return -err::kFault;
    if (property.property == 0 || property.property >= xe_oa::kPropertyCount || property.pad != 0) [[unlikely]] return -err::kInval;
    const int32_t result = handle(property.property, property.value);
    if (result != 0) [[unlikely]] return result;
    if (ext.next_extension == 0) return 0;
    address = ext.next_extension;
  }
}

bool unit_has_class(uint32_t unit_type, XeEngineClass c) {
  return unit_type == xe_oa::kUnitTypeOag ? (c == XeEngineClass::Render || c == XeEngineClass::Compute)
                                          : (c == XeEngineClass::VideoDecode || c == XeEngineClass::VideoEnhance);
}

}  // namespace

// --- Units

const XeHpgOaUnitEntry* XeHpgOaUnits::find(uint32_t id) const {
  for (uint32_t i = 0; i < count; ++i)
    if (units[i].facts.oa_unit_id == id) return &units[i];
  return nullptr;
}

XeHpgStatus xe_oa_units(const XeHpgIdentity& identity, const XeDeviceFacts& facts, uint64_t primary_oa_hz, uint64_t media_oa_hz,
                        XeHpgOaUnits* out) {
  *out = XeHpgOaUnits();
  if (!identity.valid() || facts.find_gt(0) == nullptr) [[unlikely]] return XeHpgStatus::BadArgument;
  const bool media = identity.mtl_class();
  if (media && facts.find_gt(1) == nullptr) [[unlikely]] return XeHpgStatus::BadArgument;
  const uint64_t caps = xe_oa::kCapsBase | xe_oa::kCapsSyncs | xe_oa::kCapsBufferSize | xe_oa::kCapsWaitNumReports | xe_oa::kCapsOam |
                        xe_oa::kCapsUnitGtId;
  const uint32_t count = media ? 2 : 1;
  for (uint32_t i = 0; i < count; ++i) {
    XeHpgOaUnitEntry& entry = out->units[i];
    entry.unit = i == 0 ? OaUnit::Oag : OaUnit::OamSag;
    entry.gt = i == 0 ? GtKind::Primary : GtKind::Media;
    intel_mem::XeOaUnitFacts& u = entry.facts;
    u.oa_unit_id = i;
    u.oa_unit_type = i == 0 ? xe_oa::kUnitTypeOag : xe_oa::kUnitTypeOam;
    u.capabilities = caps;
    u.oa_timestamp_freq = i == 0 ? primary_oa_hz : media_oa_hz;
    u.gt_id = static_cast<uint16_t>(i);
    for (uint32_t e = 0; e < facts.engine_count; ++e) {
      const XeEngineFacts& engine = facts.engines[e];
      if (engine.gt_id != i || !unit_has_class(u.oa_unit_type, engine.engine_class)) continue;
      if (u.engine_count == intel_mem::XeOaUnitFacts::kMaxEngines) [[unlikely]] return XeHpgStatus::NoSpace;
      uapi::XeEngineClassInstance& eci = u.engines[u.engine_count++];
      eci.engine_class = static_cast<uint16_t>(engine.engine_class);
      eci.engine_instance = engine.logical_instance;
      eci.gt_id = engine.gt_id;
      eci.pad = 0;
    }
  }
  out->count = count;
  return XeHpgStatus::Ok;
}

// --- Formats

uint64_t xe_oa_format_value(OaFormat format) {
  for (const XeFormatRow& row : kXeFormats)
    if (row.format == format) return uint64_t{row.type} | uint64_t{row.counter_select} << 8;   // counter size and B/C report are 0
  return ~uint64_t{0};
}

bool decode_xe_oa_format(const XeHpgIdentity& identity, uint64_t value, OaFormat* out) {
  if (!identity.valid()) [[unlikely]] return false;
  const uint32_t type = value & 0xFF, select = (value >> 8) & 0xFF, counter_size = (value >> 16) & 0xFF, bc = (value >> 24) & 0xFF;
  if (counter_size != 0 || bc != 0) return false;   // every format of the family has both 0 (IntelXeHpgOa)
  for (const XeFormatRow& row : kXeFormats) {
    if (row.type != type || row.counter_select != select) continue;
    if (row.type == xe_oa::kFormatTypeOamMpec && !identity.mtl_class()) return false;   // the MPEC formats are Meteor Lake's
    *out = row.format;
    return true;
  }
  return false;
}

bool xe_oa_unit_takes_format(uint32_t unit_type, OaFormat format) {
  const OaFormatInfo* info = oa_format_info(format);
  if (info == nullptr) [[unlikely]] return false;
  if (unit_type == xe_oa::kUnitTypeOag) return info->type != OaFormatType::OamMpec;
  return unit_type == xe_oa::kUnitTypeOam && info->type == OaFormatType::OamMpec;
}

// --- Metric sets

bool oa_config_register_valid(const XeHpgIdentity& identity, uint32_t address, uint32_t) {
  bool flex = false;
  for (uint32_t r : kFlexRegisters) flex |= r == address;
  const bool mux = identity.graphics_version >= 1270 ? in_ranges(address, kMuxMeteorLake) : in_ranges(address, kMuxDg2);
  return flex | in_ranges(address, kBCounters) | mux;
}

bool oa_uuid_valid(ConstByteView chars) {
  if (chars.size() != xe_oa::kUuidChars) [[unlikely]] return false;
  bool ok = true;
  for (uint32_t i = 0; i < xe_oa::kUuidChars; ++i) {
    const bool dash_place = i == 8 || i == 13 || i == 18 || i == 23;
    ok &= dash_place ? chars[i] == '-' : hex_digit(chars[i]);
  }
  return ok;
}

int32_t XeHpgOaConfigs::check_access(const IntelMemCaller& caller) const { return paranoid() && !caller.perfmon ? -err::kAccess : 0; }

int32_t XeHpgOaConfigs::add(IIntelMemUserMemory& user, const IntelMemCaller& caller, uint64_t param) {
  const int32_t access = check_access(caller);
  if (access != 0) [[unlikely]] return access;
  uapi::XeOaConfig arg{};
  if (!intel_mem::user_read(user, param, &arg)) [[unlikely]] return -err::kFault;
  if (arg.extensions != 0 || arg.regs_ptr == 0 || arg.n_regs == 0) [[unlikely]] return -err::kInval;
  SharedPointer<XeHpgOaMetricSet> set = SharedPointer<XeHpgOaMetricSet>::make(allocator_, allocator_);
  if (!set) [[unlikely]] return -err::kNoMem;
  const ConstByteView uuid = bytes_of(arg.uuid);   // char[36]
  if (!oa_uuid_valid(uuid)) [[unlikely]] return -err::kInval;
  bytes_of(set->uuid).first(xe_oa::kUuidChars).copy_from(uuid);
  if (!set->registers.resize(arg.n_regs)) [[unlikely]] return -err::kNoMem;
  // The pairs, a page's worth at a time.
  constexpr uint32_t kChunk = 64;
  uint32_t pairs[kChunk * 2];
  for (uint32_t done = 0; done < arg.n_regs;) {
    const uint32_t n = arg.n_regs - done < kChunk ? arg.n_regs - done : kChunk;
    const uint64_t offset = uint64_t{done} * 8;
    if (arg.regs_ptr > ~uint64_t{0} - offset - uint64_t{n} * 8) [[unlikely]] return -err::kFault;
    if (!user.read(arg.regs_ptr + offset, words_as_writable_bytes(ArrayView<uint32_t>(pairs).first(uint64_t{n} * 2)))) [[unlikely]] return -err::kFault;
    for (uint32_t i = 0; i < n; ++i) {
      const uint32_t address = pairs[2 * i], value = pairs[2 * i + 1];
      if (!oa_config_register_valid(identity_, address, value)) [[unlikely]] return -err::kInval;
      set->registers[done + i] = intel_mem::RegisterWrite{address, value};
    }
    done += n;
  }
  kernel::ScopedMutex hold(mutex_);
  for (const SharedPointer<XeHpgOaMetricSet>& other : sets_) {
    bool same = true;
    for (uint32_t i = 0; i < xe_oa::kUuidChars; ++i) same &= other->uuid[i] == set->uuid[i];
    if (same) [[unlikely]] return -xe_oa::kAddressInUse;
  }
  // The lowest free id from 1: the list is sorted by id.
  uint32_t id = 1;
  uint64_t at = 0;
  for (; at < sets_.count() && sets_[at]->id == id; ++at) ++id;
  if (id > kMaxId) [[unlikely]] return -err::kNoSpc;
  set->id = id;
  if (!sets_.insert(at, set)) [[unlikely]] return -err::kNoMem;
  return static_cast<int32_t>(id);
}

int32_t XeHpgOaConfigs::remove(IIntelMemUserMemory& user, const IntelMemCaller& caller, uint64_t param) {
  const int32_t access = check_access(caller);
  if (access != 0) [[unlikely]] return access;
  uint64_t id = 0;
  if (!intel_mem::user_read(user, param, &id)) [[unlikely]] return -err::kFault;
  kernel::ScopedMutex hold(mutex_);
  for (uint64_t i = 0; i < sets_.count(); ++i) {
    if (sets_[i]->id != id) continue;
    (void)sets_.remove_at(i);
    return 0;
  }
  return -err::kNoEnt;
}

SharedPointer<XeHpgOaMetricSet> XeHpgOaConfigs::find(uint64_t id) {
  kernel::ScopedMutex hold(mutex_);
  for (const SharedPointer<XeHpgOaMetricSet>& set : sets_)
    if (set->id == id) return set;
  return SharedPointer<XeHpgOaMetricSet>();
}

uint32_t XeHpgOaConfigs::count() {
  kernel::ScopedMutex hold(mutex_);
  return static_cast<uint32_t>(sets_.count());
}

// --- STREAM_OPEN

int32_t parse_xe_oa_open(IIntelMemUserMemory& user, const IntelMemCaller& caller, uint64_t param, const XeHpgOaUnits& units,
                         const XeDeviceFacts& facts, XeHpgOaConfigs& configs, IXeHpgOaQueueLookup* queues, XeHpgOaOpenRequest* out) {
  *out = XeHpgOaOpenRequest();
  XeHpgOaOpenRequest& r = *out;
  const XeHpgIdentity& identity = configs.identity();
  bool have_format = false, have_exponent = false;
  uint32_t metric_set = 0;
  // The interface keeps these as ints: the property's low 32 bits count (a negative queue id is "no queue").
  int32_t queue_id = 0, engine_instance = 0, wait_reports = 0;
  const int32_t walked = walk_properties(user, param, [&](uint32_t property, uint64_t value) -> int32_t {
    switch (property) {
      case xe_oa::kPropUnitId:
        r.unit = value <= 0xFFFFFFFFu ? units.find(static_cast<uint32_t>(value)) : nullptr;
        return r.unit ? 0 : -err::kInval;
      case xe_oa::kPropSampleOa: r.sample = value != 0; return 0;
      case xe_oa::kPropMetricSet: metric_set = static_cast<uint32_t>(value); return 0;
      case xe_oa::kPropFormat:
        if (!decode_xe_oa_format(identity, value, &r.format)) [[unlikely]] return -err::kInval;
        have_format = true;
        return 0;
      case xe_oa::kPropPeriodExponent:
        if (value > xe_oa::kMaxPeriodExponent) [[unlikely]] return -err::kInval;
        r.period_exponent = static_cast<uint8_t>(value);
        have_exponent = true;
        return 0;
      case xe_oa::kPropDisabled: r.disabled = value != 0; return 0;
      case xe_oa::kPropExecQueueId: queue_id = static_cast<int32_t>(static_cast<uint32_t>(value)); return 0;
      case xe_oa::kPropEngineInstance: engine_instance = static_cast<int32_t>(static_cast<uint32_t>(value)); return 0;
      case xe_oa::kPropNoPreempt: r.no_preempt = value != 0; return 0;
      case xe_oa::kPropNumSyncs:
        if (value > xe_oa::kMaxSyncs) [[unlikely]] return -err::kInval;
        r.num_syncs = static_cast<uint32_t>(value);
        return 0;
      case xe_oa::kPropSyncs: r.syncs = value; return 0;
      case xe_oa::kPropBufferSize: {
        uint32_t code = 0;
        bool large = false;
        if (!oa_buffer_size_code(value, &code, &large)) [[unlikely]] return -err::kInval;
        r.buffer_bytes = value;
        return 0;
      }
      case xe_oa::kPropWaitNumReports:
        if (value == 0) [[unlikely]] return -err::kInval;
        wait_reports = static_cast<int32_t>(static_cast<uint32_t>(value));
        return 0;
      default: return -err::kInval;   // (walk_properties lets only 1 to 13 through)
    }
  });
  if (walked != 0) [[unlikely]] return walked;

  // Unit 0 (OAG) when none was named.
  if (r.unit == nullptr) r.unit = units.find(0);
  if (r.unit == nullptr) [[unlikely]] return -err::kNoDev;
  const uint32_t unit_type = r.unit->facts.oa_unit_type;
  if (queue_id > 0) {
    // A queue is only for the per-context counters of OAG (OAR / OAC).
    if (unit_type != xe_oa::kUnitTypeOag) [[unlikely]] return -err::kInval;
    if (queues == nullptr || !queues->find_queue(static_cast<uint64_t>(queue_id), &r.queue)) [[unlikely]] return -err::kNoEnt;
    if (r.queue.width > 1) [[unlikely]] return -err::kOpNotSupp;
    r.exec_queue_id = static_cast<uint64_t>(queue_id);
  }
  const bool queue = r.exec_queue_id != 0;
  // Counters of one context read by query, without the global buffer, are not privileged; no-preempt always is.
  bool privileged = !(queue && !r.sample);
  if (r.no_preempt) {
    if (!queue) [[unlikely]] return -err::kInval;
    privileged = true;
  }
  if (privileged) {
    const int32_t access = configs.check_access(caller);
    if (access != 0) [[unlikely]] return access;
  }
  if (!queue && !r.sample) [[unlikely]] return -err::kInval;

  // The engine: the queue's (its GT and class, the named logical instance) when there is one, which must sit on the unit; else the
  // unit's first engine.
  const uint16_t unit_gt = r.unit->facts.gt_id;
  bool found = false;
  for (uint32_t e = 0; e < facts.engine_count && !found; ++e) {
    const XeEngineFacts& engine = facts.engines[e];
    if (queue) {
      const uint16_t queue_gt = r.queue.gt == GtKind::Primary ? 0 : 1;
      found = engine.gt_id == queue_gt && static_cast<uint16_t>(engine.engine_class) == r.queue.xe_class && engine_instance >= 0 &&
              engine.logical_instance == static_cast<uint32_t>(engine_instance);
      if (found && (engine.gt_id != unit_gt || !unit_has_class(unit_type, engine.engine_class))) [[unlikely]] return -err::kInval;
    } else {
      found = engine.gt_id == unit_gt && unit_has_class(unit_type, engine.engine_class);
    }
    if (found) r.engine = engine;
  }
  if (!found) [[unlikely]] return -err::kInval;

  if (!have_format || !xe_oa_unit_takes_format(unit_type, r.format)) [[unlikely]] return -err::kInval;
  if (have_exponent) {
    if (!r.sample) [[unlikely]] return -err::kInval;   // periodic reports go to the global buffer
    r.periodic = true;
  }
  const OaFormatInfo* format = oa_format_info(r.format);
  r.wait_num_reports = wait_reports == 0 ? 1u : static_cast<uint32_t>(wait_reports);
  // (a count of 2^31 or more is a negative int: it exceeds any buffer)
  if (wait_reports < 0 || r.wait_num_reports > r.buffer_bytes / format->size) [[unlikely]] return -err::kInval;
  if (r.num_syncs != 0 && r.syncs == 0) [[unlikely]] return -err::kInval;
  r.metric_set = configs.find(metric_set);
  if (!r.metric_set) [[unlikely]] return -err::kInval;
  return 0;
}

int32_t parse_xe_oa_config_change(IIntelMemUserMemory& user, uint64_t param, XeHpgOaConfigs& configs, XeHpgOaConfigChange* out) {
  *out = XeHpgOaConfigChange();
  uint32_t metric_set = 0;
  const int32_t walked = walk_properties(user, param, [&](uint32_t property, uint64_t value) -> int32_t {
    switch (property) {
      case xe_oa::kPropMetricSet: metric_set = static_cast<uint32_t>(value); return 0;
      case xe_oa::kPropNumSyncs:
        if (value > xe_oa::kMaxSyncs) [[unlikely]] return -err::kInval;
        out->num_syncs = static_cast<uint32_t>(value);
        return 0;
      case xe_oa::kPropSyncs: out->syncs = value; return 0;
      default: return -err::kInval;
    }
  });
  if (walked != 0) [[unlikely]] return walked;
  out->set = configs.find(metric_set);
  if (!out->set) [[unlikely]] return -err::kNoDev;
  if (out->num_syncs != 0 && out->syncs == 0) [[unlikely]] return -err::kInval;
  return 0;
}

}  // namespace hardware::intel_xehpg
