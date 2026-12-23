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
// The message layouts of KGSL's hardware-scheduling mode (docs/Hardware/Qualcomm/AdrenoGmu.Hfi.md sections 4, 6 and 9): the GMU's requests the
// host serves (MEM_ALLOC, GMU_CNTR_REGISTER) and their replies, the context messages (REGISTER_CONTEXT, CONTEXT_POINTERS, UNREGISTER_CONTEXT,
// TS_NOTIFY), the submission message ISSUE_CMD, WARMBOOT_CMD, GET_VALUE / SET_VALUE, and the GMU's reports (TS_RETIRE, CONTEXT_BAD) with the
// reply CONTEXT_BAD takes.
//
// Parsers take a whole message as read from a queue (header first) and treat every word as untrusted: a message shorter than its layout, or
// whose header disagrees with its length, is refused, never read past. Builders fill an HfiPayload (the words after the header). Linux has none
// of this; the GMU instance uses it only when it runs the firmware in HWSCHED mode.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuMessages.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::adreno_gmu {

// Message ids (Hfi.md section 4).
enum HwschedMessageId : uint32_t {
  kHfiMemAlloc = 20, kHfiGmuCntrRegister = 110, kHfiGmuCntrRelease = 111, kHfiRegisterContext = 128, kHfiUnregisterContext = 129,
  kHfiIssueCmd = 130, kHfiIssueCmdRaw = 131, kHfiTsNotify = 132, kHfiTsRetire = 133, kHfiContextPointers = 134, kHfiIssueLpacCmdRaw = 135,
  kHfiContextRule = 140, kHfiIssueRecurringCmd = 141, kHfiContextBad = 150, kHfiHwFenceInfo = 151, kHfiIssueSyncobj = 152,
  kHfiSyncobjQuery = 153, kHfiWarmbootCmd = 154, kHfiProcessTrace = 155, kHfiContextPriUpdate = 156, kHfiContextPriUpdateDone = 157,
  kHfiPlatformLa = 200, kHfiPlatformLaHost = 201,
};
// Header flags used by warm boot (Hfi.md section 4): NOP (recorded, not executed now) and RECORD (recorded for replay).
inline constexpr uint32_t kHfiHeaderNop = 1u << 18, kHfiHeaderRecord = 1u << 19;

// GET_VALUE / SET_VALUE types (Hfi.md section 6).
enum HfiValueType : uint32_t {
  kValueFtPolicy = 100, kValueRbMaxCmds = 101, kValueCtxMaxCmds = 102, kValueAddress = 103, kValueMaxGpuPerfIndex = 104,
  kValueMinGpuPerfIndex = 105, kValueMaxBwPerfIndex = 106, kValueMinBwPerfIndex = 107, kValueMaxGpuThermalIndex = 108, kValueGpuClk = 109,
  kValueClkTime = 110, kValueLogGroup = 111, kValueLogEventOn = 112, kValueLogEventOff = 113, kValueDcvsObj = 114, kValueLmCs0 = 115,
  kValueDbg = 116, kValueBinTime = 117, kValueLogStreamEnable = 119, kValuePreemptCount = 120, kValueContextQueue = 121,
  kValueGmuAbVote = 122, kValueRbGpuQos = 123, kValueRbIbRule = 124, kValueGmuWarmboot = 125, kValueDcvsEnable = 131,
  kValueDcvsTuningParam = 132, kValueRbGpulevelRule = 133, kValueGlobalToken = 0xffffffffu,
};
[[nodiscard]] bool build_get_value(uint32_t type, uint32_t subtype, HfiPayload* out);
[[nodiscard]] bool build_set_value(uint32_t type, uint32_t subtype, uint32_t data, HfiPayload* out);

// ------------------------------------------------------------------------------------------------------------------------------ MEM_ALLOC

// Descriptor flags (Hfi.md 9.2).
enum MemAllocFlag : uint32_t {
  kMemGpuAccess = 1u << 0, kMemGpuPrivileged = 1u << 1, kMemGpuWritable = 1u << 2, kMemGmuAccess = 1u << 3, kMemGmuPrivileged = 1u << 4,
  kMemGmuWritable = 1u << 5, kMemGmuUncachedWindow = 1u << 6, kMemGmuCachedWindow = 1u << 7, kMemHostAccess = 1u << 8,
  kMemHostZeroInit = 1u << 9, kMemGpuSecure = 1u << 12,
};
// Memory kinds (Hfi.md 9.2).
enum MemKind : uint32_t {
  kMemKindGeneric = 0, kMemKindRingBuffer = 1, kMemKindScratch = 2, kMemKindCswSmmuInfo = 3, kMemKindPreemptRecordNonSecure = 4,
  kMemKindPreemptRecordSecure = 5, kMemKindPreemptBufferPerContext = 6, kMemKindPreemptPerfCounters = 7, kMemKindPreemptCounter = 8,
  kMemKindSystemLog = 9, kMemKindCrashDumper = 10, kMemKindDisplayMmio = 11, kMemKindTcsrMmio = 12, kMemKindQdssStmMmio = 13,
  kMemKindKernelProfile = 14, kMemKindUserProfileIbs = 15, kMemKindCommandBuffer = 16, kMemKindGpuBusyData = 17, kMemKindGpuBusyCmdBuffer = 18,
  kMemKindIpcCoreMmio = 19, kMemKindIpccAossMmio = 20, kMemKindLpacPreemptRecord = 21, kMemKindMemstore = 22, kMemKindHwFenceQueues = 23,
  kMemKindPreemptScratch = 24, kMemKindAqeSandbox = 25, kMemKindHwFenceShadow = 26, kMemKindFreqManagerScratch = 27,
  kMemKindDummyContextPreemptRecord = 28, kMemKindDummyContextCounters = 29,
  kMemKindCount = 30,
};
// The kinds that map a register block into the GMU address space instead of memory.
constexpr bool is_mmio_kind(uint32_t kind) {
  return kind == kMemKindDisplayMmio || kind == kMemKindTcsrMmio || kind == kMemKindQdssStmMmio || kind == kMemKindIpcCoreMmio ||
         kind == kMemKindIpccAossMmio;
}

struct MemAllocRequest {
  uint32_t header = 0;       // the request's header, echoed in the reply
  bool legacy = false;       // the pre-HFI-2 form: a padding dword instead of the version, no align field
  uint32_t version = 0;
  uint64_t gpu_address = 0;
  uint32_t flags = 0, kind = 0, host_handle = 0, gmu_handle = 0, gmu_address = 0, bytes = 0, align = 0;
  uint32_t gmu_align_log2() const { return align & 0xff; }        // of the GMU address
  uint32_t mapping_align_log2() const { return (align >> 8) & 0xff; }   // of the mapping size
};
enum class HwschedParse : uint8_t {
  Ok,
  WrongId,      // the header names another message
  Truncated,    // fewer words than the layout, or than the header says
  BadField,     // a field no request may carry (0 bytes, an unknown kind, an alignment of 32 bits or more)
};
// MEM_ALLOC (F2H 20): header, version (legacy: padding), descriptor (9 dwords; legacy 8).
[[nodiscard]] HwschedParse parse_mem_alloc(ArrayView<const uint32_t> message, bool legacy, MemAllocRequest* out);
// The reply payload: the request header, then the descriptor with `gpu_address`, `gmu_address` and host_mem_handle = gmu_mem_handle (success).
// The channel sends it as an acknowledgement-type message with id 20 (AdrenoGmuHfiChannel::send_reply()).
[[nodiscard]] bool build_mem_alloc_reply(const MemAllocRequest& request, uint64_t gpu_address, uint32_t gmu_address, HfiPayload* out);

// ------------------------------------------------------------------------------------------------------------------------- GMU_CNTR_REGISTER

struct GmuCounterRequest {
  uint32_t header = 0, group = 0, countable = 0;
};
// GMU_CNTR_REGISTER (F2H 110) and GMU_CNTR_RELEASE (F2H 111): header, group id, countable.
[[nodiscard]] HwschedParse parse_gmu_counter(ArrayView<const uint32_t> message, uint32_t id, GmuCounterRequest* out);
// The reply: request header, group, countable, and the byte offsets of the counter's low and high registers (`low_register` and
// `high_register` are dword offsets; 0 and 0 report that no counter was free, which the firmware accepts).
[[nodiscard]] bool build_gmu_counter_reply(const GmuCounterRequest& request, uint32_t low_register, uint32_t high_register, HfiPayload* out);

// ------------------------------------------------------------------------------------------------------------------------------ contexts

// REGISTER_CONTEXT flags (Hfi.md 9.3).
enum ContextFlag : uint32_t {
  kContextPerProcess = 1u << 0, kContextInternalSwitch = 1u << 1, kContextSwitch = 1u << 3, kContextNotify = 1u << 5,
  kContextNoFaultTolerance = 1u << 9, kContextPowerRule = 1u << 11, kContextIfhNop = 1u << 16, kContextSecure = 1u << 17,
};
enum class ContextType : uint32_t { Any = 0, Gl = 1, Cl = 2, C2d = 3, RenderScript = 4, Vulkan = 5, Unknown = 0x1e };
enum class PreemptionStyle : uint32_t { Any = 0, RingBuffer = 1, FineGrain = 2 };
struct ContextRegistration {
  uint32_t id = 0;
  uint32_t flags = kContextNotify;      // ContextFlag bits; KGSL always sets notify
  uint32_t priority = 0;                // 0-15, bits 15:12
  ContextType type = ContextType::Any;  // bits 24:20
  PreemptionStyle preemption = PreemptionStyle::Any;   // bits 27:25
  uint64_t page_table = 0;              // TTBR0 with the ASID in bits 63:48
  uint32_t context_bank = 0;            // the SMMU context bank
};
// The flags word; false when a field does not fit its bits (priority > 15, type > 31, style > 7) or `flags` uses a field's bits.
[[nodiscard]] bool context_flags_word(const ContextRegistration& context, uint32_t* out);
// REGISTER_CONTEXT (128): context id, flags, page table (low, high), context id again, context bank.
[[nodiscard]] bool build_register_context(const ContextRegistration& context, HfiPayload* out);
// CONTEXT_POINTERS (134): context id, start-of-pipe and end-of-pipe timestamp addresses, user context record (64-bit each), version 1,
// GMU address of the context queue, GMU address of the DCVS profile buffer.
struct ContextPointers {
  uint32_t id = 0;
  uint64_t sop_address = 0, eop_address = 0, user_context_record = 0;
  uint32_t context_queue = 0, dcvs_profile = 0;
};
inline constexpr uint32_t kContextPointersVersion = 1;
[[nodiscard]] bool build_context_pointers(const ContextPointers& pointers, HfiPayload* out);
// UNREGISTER_CONTEXT (129) and TS_NOTIFY (132): context id, timestamp.
[[nodiscard]] bool build_context_timestamp(uint32_t context, uint32_t timestamp, HfiPayload* out);

// ---------------------------------------------------------------------------------------------------------------- other host messages

// FW_HALT (32): en_halt (1 asks the firmware to halt).
[[nodiscard]] bool build_fw_halt(bool halt, HfiPayload* out);
// CONTEXT_RULE (140): context id, type, sub-type.
[[nodiscard]] bool build_context_rule(uint32_t context, uint32_t type, uint32_t subtype, HfiPayload* out);
// CONTEXT_PRI_UPDATE (156): version, context id, new priority, 64-bit flags. The document gives no version value: the caller passes it.
[[nodiscard]] bool build_context_priority_update(uint32_t version, uint32_t context, uint32_t priority, uint64_t flags, HfiPayload* out);
// HW_FENCE_INFO (151): version, GMU context id, error, then the 64-bit context id, timestamp, flags and hash index.
inline constexpr uint64_t kHwFenceNoMemstoreCheck = 1u << 0;
struct HwFenceInfo {
  uint32_t version = 0, gmu_context = 0, error = 0;
  uint64_t context = 0, timestamp = 0, flags = 0, hash_index = 0;
};
[[nodiscard]] bool build_hw_fence_info(const HwFenceInfo& info, HfiPayload* out);
// ISSUE_SYNCOBJ (152): version, flags, timestamp, number of objects, then each object: a header (15:0 size in dwords = 8, 23:16 version), the
// hash index, the 64-bit fence context id, sequence number and flags. At most kMaxSyncObjects objects fit one message (Hfi.md 4: 1 KiB).
enum SyncObjectFlag : uint64_t {
  kSyncObjectKgslFence = 1u << 0, kSyncObjectSignalled = 1u << 1, kSyncObjectSoftwareQueried = 1u << 2, kSyncObjectSoftwareSignalled = 1u << 3,
  kSyncObjectSoftwarePending = 1u << 4,
};
struct SyncObject {
  uint32_t version = 0, hash_index = 0;
  uint64_t context = 0, sequence = 0, flags = 0;
};
inline constexpr uint32_t kSyncObjectDwords = 8;
inline constexpr uint32_t kMaxSyncObjects = (255 - 5) / kSyncObjectDwords;   // 31: a message holds 255 dwords (header size field), five fixed
// False for more than kMaxSyncObjects objects or an object version above 255.
[[nodiscard]] bool build_issue_syncobj(uint32_t version, uint32_t flags, uint32_t timestamp, ArrayView<const SyncObject> objects, HfiPayload* out);
// PLATFORM_LA (H2F 201) sub-type 0, profile register: version, GMU address of the DCVS profile, address of the shared profile attributes.
inline constexpr uint32_t kPlatformLaProfileRegister = 0;
[[nodiscard]] bool build_profile_register(uint32_t version, uint32_t profile_address, uint32_t attributes_address, HfiPayload* out);
// ISSUE_CMD_RAW (131) and ISSUE_LPAC_CMD_RAW (135): the raw PM4 dwords for the GMU to put on the ring. False when they do not fit one message.
[[nodiscard]] bool build_issue_cmd_raw(ArrayView<const uint32_t> pm4, HfiPayload* out);

// ------------------------------------------------------------------------------------------------------------------------------ warm boot

enum class WarmbootOp : uint32_t { SetScratch = 0, ExecuteScratch = 1, QueryScratch = 2 };
// WARMBOOT_CMD (154): version, flags, scratch GMU address, scratch size. The document gives no version value: the caller passes it (KGSL's 0,
// kWarmbootVersion).
[[nodiscard]] bool build_warmboot_cmd(uint32_t version, WarmbootOp op, uint32_t scratch_address, uint32_t scratch_bytes, HfiPayload* out);
// Messages that are never recorded for replay (Hfi.md 9.8).
constexpr bool warmboot_never_recorded(uint32_t id) {
  return id == kHfiStart || id == kHfiGetValue || id == kHfiGxBwPerfVote || id == kHfiWarmbootCmd;
}

// ------------------------------------------------------------------------------------------------------------------------------ retirement

enum class RetireType : uint32_t { Success = 0, Retired = 1, Error = 2, Skipped = 3 };
struct TsRetire {
  uint32_t context = 0, timestamp = 0, type = 0;
  uint64_t submitted_to_ring = 0, start_of_pipe = 0, end_of_pipe = 0, retired_on_gmu = 0, active = 0;   // always-on ticks
  uint32_t version = 0;
};
// TS_RETIRE (F2H 133): context, timestamp, type, five 64-bit times, version: 14 dwords after the header.
[[nodiscard]] HwschedParse parse_ts_retire(ArrayView<const uint32_t> message, TsRetire* out);

// ------------------------------------------------------------------------------------------------------------------------------ faults

// CONTEXT_BAD section types and the fault-register keys (Hfi.md 9.7).
enum ContextBadSection : uint16_t { kSectionFaultRegisters = 1, kSectionRingBuffer = 2, kSectionPreemptTimeout = 3, kSectionResetPolicy = 4 };
struct ContextFault {
  uint32_t context = 0, policy = 0, timestamp = 0;
};
struct ContextBadSectionView {
  uint16_t type = 0;
  ArrayView<const uint32_t> pairs;   // key, value, key, value ...
  uint32_t pair_count() const { return static_cast<uint32_t>(pairs.size() / 2); }
  uint32_t key(uint32_t i) const { return pairs[2 * i]; }
  uint32_t value(uint32_t i) const { return pairs[2 * i + 1]; }
};
struct ContextBad {
  static constexpr uint32_t kMaxSections = 16;
  uint32_t header = 0;
  bool legacy = false;
  uint32_t version = 0;
  ContextFault graphics, lpac;   // legacy: only `graphics`
  uint32_t error = 0;
  ArrayView<const uint32_t> payload;        // the words after the error code (views into the message)
  ContextBadSectionView section[kMaxSections];
  uint32_t section_count = 0;
};
// CONTEXT_BAD (F2H 150). Current form: version, graphics (context, policy, timestamp), LPAC (the same), error, then sections of a 16-bit type,
// a 16-bit dword count (bits 15:0 and 31:16 of the section's first dword; the count is of data dwords) and key/value pairs. Legacy form:
// context, policy, timestamp, error, then the same sections. A section whose count runs past the message is Truncated, an odd count or more
// than kMaxSections sections BadField.
[[nodiscard]] HwschedParse parse_context_bad(ArrayView<const uint32_t> message, bool legacy, ContextBad* out);
// The value of `key` in the first section of `type`; false when absent.
[[nodiscard]] bool context_bad_value(const ContextBad& bad, uint16_t type, uint32_t key, uint32_t* value);
// The reply to CONTEXT_BAD: the CONTEXT_BAD header, an error word (sent as an acknowledgement-type message with id 150).
[[nodiscard]] bool build_context_bad_reply(uint32_t request_header, uint32_t error, HfiPayload* out);

// ------------------------------------------------------------------------------------------------------------------------------ other reports

// ERR (F2H 100, Hfi.md section 4): the error code (two 16-bit codes in bits 31:16 and 15:0), then up to 16 dwords KGSL prints as a text of at
// most 16 characters (the bytes of the dwords in memory order, up to the first NUL).
struct GmuErrorReport {
  static constexpr uint32_t kMaxText = 16;
  uint32_t header = 0, code = 0;
  char text[kMaxText + 1] = {};
  uint32_t text_length = 0;
  uint16_t high_code() const { return static_cast<uint16_t>(code >> 16); }
  uint16_t low_code() const { return static_cast<uint16_t>(code); }
};
[[nodiscard]] HwschedParse parse_error_message(ArrayView<const uint32_t> message, GmuErrorReport* out);

// PLATFORM_LA (F2H 200): sub-type, then data. Sub-type 0 asks the host to scale the GMU clock to a GMU power level (the data's first dword);
// the document names no other sub-type, so any other is BadField.
enum PlatformLaSubtype : uint32_t { kPlatformLaScaleGmu = 0 };
struct PlatformLaRequest {
  uint32_t header = 0, subtype = 0, gmu_level = 0;
};
[[nodiscard]] HwschedParse parse_platform_la(ArrayView<const uint32_t> message, PlatformLaRequest* out);

// A message that carries only its header (PROCESS_TRACE, F2H 155: the GMU trace buffer needs draining).
[[nodiscard]] HwschedParse parse_header_only(ArrayView<const uint32_t> message, uint32_t id);

// ------------------------------------------------------------------------------------------------------------------------------ GMU DCVS

// The tables a GMU that runs DCVS itself gets (Hfi.md section 6, TABLE types 7 and 9). TABLE layout: version (0), type, then entries of
// count, stride and count x stride dwords, back to back (main document section 10.3).
struct DcvsBusLevel {
  uint32_t default_index = 0, minimum_index = 0, maximum_index = 0;
};
struct GmuDcvsData {
  static constexpr uint32_t kMaxDdrLevels = 16;
  static constexpr uint32_t kMaxGmuThresholds = 8;
  uint32_t gpu_levels = 0;           // GPU levels including the 0 Hz level (FrequencyTable::count)
  uint32_t default_level = 0;        // the GMU index of the default GPU level (below gpu_levels)
  uint32_t bus_width = 0, ddr_channels = 0;
  ArrayView<const DcvsBusLevel> bus;            // per non-zero GPU level, lowest first: gpu_levels - 1 entries
  ArrayView<const uint32_t> ddr_frequencies;    // the DDR frequency table (1 to kMaxDdrLevels entries)
  ArrayView<const uint32_t> gmu_thresholds;     // per GMU level, the DDR threshold that scales the GMU clock up (0: never); empty: no table 9
};
inline constexpr uint32_t kDcvsAlgorithmHostParity = 3;   // FEATURE_CTRL(DCVS, 1, 3): parity with the host governor
// DCVS_DATA (TABLE type 7): the config entry (count 1, stride 4), the DDR-level entry (count gpu_levels, stride 3: all 0 for the 0 Hz level,
// then `bus`), and the DDR frequency table (count 1, stride = DDR levels). False when the counts disagree, a bus index is not a DDR level, the
// default level is out of range, or the tables are too large.
[[nodiscard]] bool build_dcvs_data_table(const GmuDcvsData& data, HfiPayload* out);
// GMU_SCALING_DATA (TABLE type 9): the initial GMU power level (count 1, stride 1, value 1), then the thresholds (count 1, stride = their
// number). False without thresholds (the table is not sent) or with more than kMaxGmuThresholds.
[[nodiscard]] bool build_gmu_scaling_table(const GmuDcvsData& data, HfiPayload* out);

}  // namespace hardware::adreno_gmu
