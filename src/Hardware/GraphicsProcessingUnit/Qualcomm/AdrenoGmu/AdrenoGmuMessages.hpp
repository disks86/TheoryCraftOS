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

// The payloads of the host-to-GMU HFI messages (docs/Hardware/Qualcomm/AdrenoGmu.md sections 10.3-10.10, AdrenoGmu.Hfi.md section 4) and of the
// CP bring-up packets this unit owns (CP_ME_INIT and CP_THREAD_CONTROL, section 10.13).
//
// A builder fills an HfiPayload with the dwords that follow the header; AdrenoGmuHfiChannel adds the header with its sequence number. Every
// builder checks that its input fits the message layout (a table with more levels than the message holds is refused, never cut). The CP
// payloads are the packet bodies only: the family unit wraps them in type-7 packets with the AdrenoCommandStream encoder.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuCatalog.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuVotes.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/StringView.hpp"

namespace hardware::adreno_gmu {

// Message ids (section 10.3, Hfi.md 4).
enum HfiMessageId : uint32_t {
  kHfiInit = 0, kHfiFwVersion = 1, kHfiBwTable = 3, kHfiPerfTable = 4, kHfiTest = 5, kHfiAcd = 7, kHfiClxTable = 8, kHfiThermTable = 9, kHfiStart = 10,
  kHfiFeatureCtrl = 11, kHfiGetValue = 12, kHfiSetValue = 13, kHfiCoreFwStart = 14, kHfiTable = 15, kHfiGxBwPerfVote = 30, kHfiFwHalt = 32,
  kHfiPrepareSlumber = 33,
  // GMU to host.
  kHfiError = 100, kHfiDebug = 101, kHfiLogBlock = 102, kHfiAck = 126,
};
// TABLE types (section 10.3).
enum HfiTableType : uint32_t {
  kTableBwVote = 0, kTableGpuPerf = 1, kTableDidt = 2, kTableAcd = 3, kTableClxV1 = 4, kTableClxV2 = 5, kTableTherm = 6, kTableDcvs = 7,
  kTableSysTime = 8, kTableGmuDcvs = 9, kTableLimitsMit = 10,
};
// FEATURE_CTRL ids (section 10.7).
enum HfiFeature : uint32_t {
  kFeatureDcvs = 0, kFeatureHwsched = 1, kFeaturePreemption = 2, kFeatureClocksOn = 3, kFeatureBusOn = 4, kFeatureRailOn = 5, kFeatureHwcg = 6,
  kFeatureLm = 7, kFeatureThrottle = 8, kFeatureIfpc = 9, kFeatureNap = 10, kFeatureBcl = 11, kFeatureAcd = 12, kFeatureDidt = 13, kFeatureCb = 15,
  kFeatureKprof = 16, kFeatureBailOutTimer = 17, kFeatureGmuStats = 18, kFeatureDbq = 19, kFeatureMinBw = 20, kFeatureClx = 21, kFeatureLsr = 23,
  kFeatureLpac = 24, kFeatureHwFence = 25, kFeaturePerfNoRetain = 26, kFeatureDms = 27, kFeatureThermal = 28, kFeatureAqe = 29, kFeatureTdcvs = 30,
  kFeatureDce = 31, kFeatureIffPclx = 32, kFeatureThinMemCfg = 38, kFeatureSoftReset = 0x10000001, kFeatureDcvsProfile = 0x10000002,
  kFeatureFastCtxDestroy = 0x10000003,
};
// Values the startup sequence uses (section 10.7, 10.10, 8.5).
inline constexpr uint32_t kIfpcHysteresis = 0x1680;             // 300 us in 19.2 MHz XO cycles
inline constexpr uint32_t kLegacyHfiVersion = 0x100a0000;       // HFI 1.10
inline constexpr uint32_t kClxTableVersion = 0x00020001;
inline constexpr uint32_t kAckTypeBlocking = 1;
enum class BootState : uint32_t { Warm = 0, Cold = 1 };

// The dwords after the header: at most 254 (the header's size field counts 255 dwords with the header).
struct HfiPayload {
  static constexpr uint32_t kMaxDwords = 254;
  uint32_t word[kMaxDwords] = {};
  uint32_t count = 0;
  [[nodiscard]] bool push(uint32_t value) {
    if (count == kMaxDwords) [[unlikely]] return false;
    word[count++] = value;
    return true;
  }
  ArrayView<const uint32_t> view() const { return ArrayView<const uint32_t>(word, count); }
  void clear() { count = 0; }
};

// INIT (legacy): seg_id 0, debug buffer, boot state.
[[nodiscard]] bool build_init(uint32_t debug_address, uint32_t debug_bytes, BootState state, HfiPayload* out);
// FW_VERSION (legacy): the supported version 0x100a0000.
[[nodiscard]] bool build_fw_version(HfiPayload* out);
// Messages without a payload (TEST, START) and CORE_FW_START with handle 0 (section 10.4).
void build_empty(HfiPayload* out);
[[nodiscard]] bool build_core_fw_start(HfiPayload* out);

// The performance table (section 10.5). `gx_votes` per GPU level, `cx_votes` per GMU level; `dependency_votes` (A8xx) per GPU level.
struct PerfTableInput {
  const FrequencyTable* gpu = nullptr;
  const FrequencyTable* gmu = nullptr;
  ArrayView<const uint32_t> gx_votes, cx_votes, dependency_votes;
};
enum class PerfTableForm : uint8_t {
  V1,     // message 4: 16 GX entries of (vote, kHz) and 4 CX entries
  V2,     // message 4: 16 GX entries of (vote, 0xffffffff, kHz) and 4 CX entries
  A8xx,   // message 15 TABLE type 1: GX entry stride 3 (vote, dependency vote, kHz), CX entry stride 2
};
PerfTableForm perf_table_form(const ChipInfo& chip);
// False when the tables do not fit the form (V1/V2: at most 16 GPU and 4 GMU levels) or a vote list is shorter than its table.
[[nodiscard]] bool build_perf_table(PerfTableForm form, const PerfTableInput& input, HfiPayload* out);
// The message id the form is sent as.
constexpr uint32_t perf_table_message(PerfTableForm form) { return form == PerfTableForm::A8xx ? kHfiTable : kHfiPerfTable; }

// BW_TABLE (section 10.6): 159 dwords.
[[nodiscard]] bool build_bw_table(const BandwidthTable& table, HfiPayload* out);

// ACD (section 10.8) from the GPU table's acd levels (level 0 skipped). False when no level has one (nothing to send) or the table is larger than
// the 32 data dwords of the message.
[[nodiscard]] bool build_acd_table(const FrequencyTable& gpu, HfiPayload* out);
// True when a level above 0 has an ACD setting (the same levels build_acd_table() puts in the message).
bool has_acd(const FrequencyTable& gpu);

// The AOSS QMP mailbox of the GMU node's `qcom,qmp` phandle (sections 4.1, 7.1 step 4, 10.8). Implemented by a Qualcomm SoC support unit (the
// QMP transport pads the text to its message size); tests use a recording fake.
class IAdrenoGmuAoss {
 public:
  // Sends one text message. False when the AOSS did not take it.
  [[nodiscard]] virtual bool send(StringView message) = 0;

 protected:
  IAdrenoGmuAoss() = default;
  ~IAdrenoGmuAoss() = default;
};
enum class AossAcdStatus : uint8_t {
  Ok,          // the AOSS was told (or there is no ACD and nothing had to reach it)
  NoMailbox,   // a level has ACD but the GMU node has no AOSS mailbox
  Failed,      // a level has ACD and the AOSS did not take the message
};
// The probe-time ACD notification (section 10.8): `{class: gpu, res: acd, val: 1}` when a level has ACD, `val: 0` otherwise. Failing to reach
// the AOSS is an error only when a level has ACD; `aoss` may be null on chips without the mailbox.
inline constexpr StringView kAossAcdOn = "{class: gpu, res: acd, val: 1}";
inline constexpr StringView kAossAcdOff = "{class: gpu, res: acd, val: 0}";
[[nodiscard]] AossAcdStatus notify_aoss_acd(IAdrenoGmuAoss* aoss, const FrequencyTable& gpu);

// CLX_TBL (section 10.9): version, then GX and MX domains of six dwords.
[[nodiscard]] bool build_clx_table(const ClxTable& clx, HfiPayload* out);
// The limits TABLE (type 10): one entry of `limit_count` elements of stride 8. False when the table has no limits.
[[nodiscard]] bool build_limits_table(const ClxTable& clx, HfiPayload* out);

[[nodiscard]] bool build_feature_ctrl(uint32_t feature, uint32_t enable, uint32_t data, HfiPayload* out);
// GX_BW_PERF_VOTE: blocking ack, GPU performance index, bandwidth word (bandwidth_vote_word()).
[[nodiscard]] bool build_gx_bw_perf_vote(uint32_t perf_index, uint32_t bandwidth_word, HfiPayload* out);
// PREPARE_SLUMBER: bandwidth 0, frequency 0.
[[nodiscard]] bool build_prepare_slumber(HfiPayload* out);
// THINMEM_CFG data: config << 4 (bits 7:4).
constexpr uint32_t thin_memory_data(uint32_t config) { return (config & 0xf) << 4; }

// ------------------------------------------------------------------------------------------------------------------------------- CP

// CP_ME_INIT field mask bits (section 10.13).
enum CpMeInitField : uint32_t {
  kMeInitMultipleContexts = 1u << 0, kMeInitErrorDetection = 1u << 1, kMeInitHeaderDump = 1u << 2, kMeInitDefaultReset = 1u << 3,
  kMeInitDrawFilter = 1u << 4, kMeInitUcodeWorkaround = 1u << 5, kMeInitOperationMode = 1u << 6, kMeInitRegisterList = 1u << 7,
  kMeInitRegisterListLocked = 1u << 8,
};
struct CpPayload {
  static constexpr uint32_t kMaxDwords = 16;
  uint32_t word[kMaxDwords] = {};
  uint32_t count = 0;
  ArrayView<const uint32_t> view() const { return ArrayView<const uint32_t>(word, count); }
};
// The CP_ME_INIT payload for the chip. A6xx: Linux's 8-dword form when `power_up_list` is 0, KGSL's 10-dword form with the power-up list (field
// 8, flags 0) otherwise. A7xx and A8xx: the 7-dword form with the power-up list and the dynamic-list flag 0x80000000 (`power_up_list` must not be
// 0: the CP needs it to restore registers after IFPC; false otherwise).
[[nodiscard]] bool build_cp_me_init(const ChipInfo& chip, uint64_t power_up_list, CpPayload* out);
// A7xx and A8xx send CP_THREAD_CONTROL with bit 27 set first (concurrent binning off for the init). False for A6xx (no such packet).
[[nodiscard]] bool build_cp_thread_control_for_init(const ChipInfo& chip, CpPayload* out);

}  // namespace hardware::adreno_gmu
