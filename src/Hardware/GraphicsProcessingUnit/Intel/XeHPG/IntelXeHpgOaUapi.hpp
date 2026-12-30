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

// The xe observation interface of the OA units (docs/Hardware/Intel/XeHPG.md 13.3 and 17.2 "OBSERVATION"; the structures and values in
// MemoryAndSubmission.UapiXe.md): what user space sees before a stream runs.
//
//  - The OA units of DEVICE_QUERY_OA_UNITS (xe_oa_units): OAG (id 0) on GT 0 with the render and compute engines; on Meteor Lake /
//    Arrow Lake one OAM unit (id 1) on the media GT with its video and video enhancement engines. The query lists the engines by their
//    logical instance; the GSC engine is the kernel's and is not listed.
//  - The report formats as the interface encodes them (type | counter select << 8 | counter size << 16 | B/C report << 24), and the
//    formats each platform accepts.
//  - Metric sets (ADD_CONFIG / REMOVE_CONFIG, XeHpgOaConfigs): a UUID and (address, value) pairs, every address checked against the
//    registers a metric set may write (the flexible EU counters, the B counters, the NOA multiplexer), ids from 1 up, the lowest free
//    one first, a UUID only once.
//  - The STREAM_OPEN properties (parse_xe_oa_open): the extension chain decoded and every rule of the open checked (unit, format, period,
//    exec queue, privileges, buffer size, report count), giving an XeHpgOaOpenRequest the stream side runs.
//
// Facts the hardware document leaves open (the register ranges of a metric set, the OAM unit the interface exposes on Meteor Lake, the
// limits of the properties) are recorded as gaps in the status file with their source.
//
// Thread safety: XeHpgOaConfigs takes its own lock; the parsers keep no state.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemCommands.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemUapi.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemXeQuery.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgOa.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgTopology.hpp"
#include "Kernel/Sync.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/SharedPointer.hpp"

namespace hardware::intel_xehpg {

namespace xe_oa {
// enum drm_xe_oa_unit_type, drm_xe_oa_format_type.
inline constexpr uint32_t kUnitTypeOag = 0, kUnitTypeOam = 1;
inline constexpr uint32_t kFormatTypeOag = 0, kFormatTypeOar = 1, kFormatTypeOam = 2, kFormatTypeOac = 3, kFormatTypeOamMpec = 4;
// enum drm_xe_oa_property_id.
inline constexpr uint32_t kPropUnitId = 1, kPropSampleOa = 2, kPropMetricSet = 3, kPropFormat = 4, kPropPeriodExponent = 5,
                          kPropDisabled = 6, kPropExecQueueId = 7, kPropEngineInstance = 8, kPropNoPreempt = 9, kPropNumSyncs = 10,
                          kPropSyncs = 11, kPropBufferSize = 12, kPropWaitNumReports = 13;
inline constexpr uint32_t kPropertyCount = 14;   // valid properties are 1 to 13
inline constexpr uint32_t kExtensionSetProperty = 0;   // DRM_XE_OA_EXTENSION_SET_PROPERTY, the only extension
// DRM_XE_OA_CAPS_*.
inline constexpr uint64_t kCapsBase = 1u << 0, kCapsSyncs = 1u << 1, kCapsBufferSize = 1u << 2, kCapsWaitNumReports = 1u << 3,
                          kCapsOam = 1u << 4, kCapsUnitGtId = 1u << 5;
// The limits xe applies (status file: open gaps).
inline constexpr uint32_t kMaxUserExtensions = 16;
inline constexpr uint32_t kMaxPeriodExponent = 31;
inline constexpr uint64_t kDefaultBufferBytes = 16u << 20;
inline constexpr uint32_t kMaxSyncs = 1024;     // DRM_XE_MAX_SYNCS
inline constexpr uint32_t kUuidChars = 36;
// The extra errno values the observation interface returns besides intel_mem::err.
inline constexpr int32_t kAddressInUse = 98;   // EADDRINUSE: a metric set with that UUID exists
}  // namespace xe_oa

// --- Units

struct XeHpgOaUnitEntry {
  OaUnit unit = OaUnit::Oag;   // the hardware unit of IntelXeHpgOa
  GtKind gt = GtKind::Primary;
  intel_mem::XeOaUnitFacts facts;
};
struct XeHpgOaUnits {
  static constexpr uint32_t kMax = 2;
  XeHpgOaUnitEntry units[kMax];
  uint32_t count = 0;
  const XeHpgOaUnitEntry* find(uint32_t id) const;
};

// The units as the xe query reports them, from the device's xe facts (their engine list and GT list): OAG with the render and compute
// engines of GT 0 and the GT's OA timestamp frequency `primary_oa_hz`; on Meteor Lake / Arrow Lake the OAM unit (the SAG unit of 13.3)
// with the video and video enhancement engines of GT 1 and `media_oa_hz`. Capabilities: base, syncs, buffer size, report count, OAM,
// unit GT id. BadArgument for an invalid identity, or facts that have no GT 0 (or no GT 1 on Meteor Lake / Arrow Lake); NoSpace when a
// unit has more engines than XeOaUnitFacts holds.
[[nodiscard]] XeHpgStatus xe_oa_units(const XeHpgIdentity& identity, const intel_mem::XeDeviceFacts& facts, uint64_t primary_oa_hz,
                                      uint64_t media_oa_hz, XeHpgOaUnits* out);

// --- Formats

// The interface's value of a format.
uint64_t xe_oa_format_value(OaFormat format);
// The format a value names, if the platform supports it (DG2 / ATS-M: the OAG, OAR and OAC formats of 13.3; Meteor Lake / Arrow Lake
// also the two MPEC formats). False otherwise.
[[nodiscard]] bool decode_xe_oa_format(const XeHpgIdentity& identity, uint64_t value, OaFormat* out);
// Whether a unit of the interface's type takes the format: OAG the OAG, OAR and OAC formats; OAM the MPEC formats.
bool xe_oa_unit_takes_format(uint32_t unit_type, OaFormat format);

// --- Metric sets

// Whether a metric set may write `value` to `address`: the seven EU_PERF_CNTL registers, the OA B-counter ranges (OAG and, on every
// part, the OAM ones of Meteor Lake), or the platform's NOA multiplexer ranges (12.70 and later: the Meteor Lake ones).
bool oa_config_register_valid(const XeHpgIdentity& identity, uint32_t address, uint32_t value);
// A UUID in the 8-4-4-4-12 hexadecimal form (either case).
bool oa_uuid_valid(ConstByteView chars);

struct XeHpgOaMetricSet {
  explicit XeHpgOaMetricSet(allocators::IAllocator& allocator) : registers(allocator) {}
  uint32_t id = 0;
  char uuid[xe_oa::kUuidChars + 1] = {};
  List<intel_mem::RegisterWrite> registers;
};

class XeHpgOaConfigs {
 public:
  static constexpr uint32_t kMaxId = 0x7FFFFFFF;   // ids are positive ints

  XeHpgOaConfigs(allocators::IAllocator& allocator, const XeHpgIdentity& identity) : allocator_(allocator), identity_(identity), sets_(allocator) {}
  XeHpgOaConfigs(const XeHpgOaConfigs&) = delete;
  XeHpgOaConfigs& operator=(const XeHpgOaConfigs&) = delete;

  // Whether the observation_paranoid setting is on (the default): then only a caller with perfmon may observe.
  void set_paranoid(bool on) { __atomic_store_n(&paranoid_, on, __ATOMIC_RELAXED); }
  bool paranoid() const { return __atomic_load_n(&paranoid_, __ATOMIC_RELAXED); }
  // The privilege check of the interface: 0, or -EACCES.
  int32_t check_access(const intel_mem::IntelMemCaller& caller) const;

  // ADD_CONFIG with `param` the address of a drm_xe_oa_config: the new id, or -EACCES (privileges), -EFAULT (unreadable), -EINVAL
  // (extensions, no registers, a bad UUID or a register a metric set may not write), -EADDRINUSE (the UUID exists), -ENOMEM.
  [[nodiscard]] int32_t add(intel_mem::IIntelMemUserMemory& user, const intel_mem::IntelMemCaller& caller, uint64_t param);
  // REMOVE_CONFIG with `param` the address of the u64 id: 0, -EACCES, -EFAULT, -ENOENT. Streams that use the set keep it.
  [[nodiscard]] int32_t remove(intel_mem::IIntelMemUserMemory& user, const intel_mem::IntelMemCaller& caller, uint64_t param);
  // The set of an id (null: none).
  SharedPointer<XeHpgOaMetricSet> find(uint64_t id);
  uint32_t count();
  const XeHpgIdentity& identity() const { return identity_; }

 private:
  allocators::IAllocator& allocator_;
  const XeHpgIdentity identity_;
  bool paranoid_ = true;
  kernel::Mutex mutex_;
  List<SharedPointer<XeHpgOaMetricSet>> sets_;   // by id
};

// --- STREAM_OPEN

// What the file knows of an exec queue (the backend's lookup).
struct XeHpgOaQueue {
  GtKind gt = GtKind::Primary;
  uint16_t xe_class = 0;     // DRM_XE_ENGINE_CLASS_*
  uint16_t width = 1;
  uint64_t context = 0;      // the queue's context for the per-context registers (OaStreamConfig::target_context)
};
class IXeHpgOaQueueLookup {
 public:
  [[nodiscard]] virtual bool find_queue(uint64_t id, XeHpgOaQueue* out) = 0;

 protected:
  ~IXeHpgOaQueueLookup() = default;
};

struct XeHpgOaOpenRequest {
  const XeHpgOaUnitEntry* unit = nullptr;
  OaFormat format = OaFormat::A24u40_A14u32_B8_C8;
  bool sample = false;
  bool periodic = false;
  uint8_t period_exponent = 0;
  bool disabled = false;
  bool no_preempt = false;
  uint64_t exec_queue_id = 0;          // 0: none
  XeHpgOaQueue queue;                  // when exec_queue_id is not 0
  // The engine the stream's batches run on: the queue's engine of logical instance `engine_instance`, or the unit's first engine.
  intel_mem::XeEngineFacts engine;
  SharedPointer<XeHpgOaMetricSet> metric_set;   // the set the stream loads (step 7 of 13.3); every stream has one
  uint32_t num_syncs = 0;
  uint64_t syncs = 0;                  // user address of the drm_xe_sync array
  uint64_t buffer_bytes = xe_oa::kDefaultBufferBytes;
  uint32_t wait_num_reports = 1;
};

// The STREAM_OPEN of an observation call (`param` is the address of the first extension): 0 and `*out`, or a negated errno: -E2BIG
// (more than 16 extensions), -EFAULT (unreadable), -EINVAL (a bad extension or property, a unit or format the device does not have, an
// exec queue on an OAM unit, no-preempt without a queue, neither a queue nor sampling, a period without sampling, an engine that is not
// on the unit, too many reports to wait for, syncs without their array), -ENOENT (no such queue), -EOPNOTSUPP (a parallel queue),
// -EACCES (privileges); after those, -EINVAL when the metric set id names no set (ids are ints: the property's low 32 bits count).
[[nodiscard]] int32_t parse_xe_oa_open(intel_mem::IIntelMemUserMemory& user, const intel_mem::IntelMemCaller& caller, uint64_t param,
                                       const XeHpgOaUnits& units, const intel_mem::XeDeviceFacts& facts, XeHpgOaConfigs& configs,
                                       IXeHpgOaQueueLookup* queues, XeHpgOaOpenRequest* out);

// The CONFIG call of a running stream (`param` the first extension): only the metric set, the sync count and the sync array may be
// given (any other property -EINVAL); then the set named (-ENODEV when there is none, also when the chain named no set), and syncs
// without their array -EINVAL. 0 and the set in `*set`.
struct XeHpgOaConfigChange {
  SharedPointer<XeHpgOaMetricSet> set;
  uint32_t num_syncs = 0;
  uint64_t syncs = 0;
};
[[nodiscard]] int32_t parse_xe_oa_config_change(intel_mem::IIntelMemUserMemory& user, uint64_t param, XeHpgOaConfigs& configs,
                                                XeHpgOaConfigChange* out);

}  // namespace hardware::intel_xehpg
