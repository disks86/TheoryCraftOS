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

// The values of the PowerVR Rogue host-firmware protocol (docs/Hardware/Imagination/PowerVrRogue.md sections 8, 9, 10 and 15): command types of the
// kernel CCB, the firmware CCB and the client CCBs, return-slot bits, cleanup and power request types, the init values of section 8; and FwCommand, one
// 88-byte KCCB or FWCCB command as a value. The structure layouts are generated (PvrRogueFwif.hpp); these numbers are prose in the document and few.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Imagination/PowerVrRogue/PvrRogueFwif.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/ByteStream.hpp"

namespace hardware::pvr_rogue {

// Every command type carries 0x2ABC in bits 31:16; a reader rejects a command without it.
inline constexpr uint32_t kCmdMagic = 0x2ABC0000u, kCmdMagicMask = 0xFFFF0000u;
constexpr uint32_t fw_command(uint32_t n) { return kCmdMagic | n; }
constexpr bool has_cmd_magic(uint32_t type) { return (type & kCmdMagicMask) == kCmdMagic; }

// Kernel CCB command types (low 16 bits).
namespace kccb {
inline constexpr uint32_t kKick = fw_command(101), kMmuCache = fw_command(102), kBreakpoint = fw_command(103), kSlcFlushInval = fw_command(105),
                          kCleanup = fw_command(106), kPow = fw_command(107), kZsBufferBackingUpdate = fw_command(108),
                          kZsBufferUnbackingUpdate = fw_command(109), kFreelistGrowUpdate = fw_command(110), kFreelistsReconstructionUpdate = fw_command(112),
                          kNotifyWriteOffsetUpdate = fw_command(114), kHealthCheck = fw_command(115), kForceUpdate = fw_command(116),
                          kCombinedGeomFragKick = fw_command(117), kOsOnlineStateConfigure = fw_command(118);
inline constexpr uint32_t kRegConfig = fw_command(200), kHwperfUpdateConfig = fw_command(201), kHwperfCtrlBlks = fw_command(203),
                          kCoreClkSpeedChange = fw_command(204), kLogTypeUpdate = fw_command(206), kPdvfsLimitMaxFreq = fw_command(207),
                          kOsidPriorityChange = fw_command(208), kStateFlagsCtrl = fw_command(209), kPdvfsLimitMinFreq = fw_command(212),
                          kPhrCfg = fw_command(213), kWdgCfg = fw_command(215), kCounterDump = fw_command(216), kHwperfConfigEnableBlks = fw_command(217),
                          kHwperfSelectCustomCntrs = fw_command(218), kHwperfConfigBlks = fw_command(220);
inline constexpr uint32_t kSlots = 128;
// Return-slot bits.
inline constexpr uint32_t kRtnExecuted = 1u << 0, kRtnCleanupBusy = 1u << 1, kRtnPollFailure = 1u << 2;
}  // namespace kccb

// Firmware CCB command types.
namespace fwccb {
inline constexpr uint32_t kZsBufferBacking = fw_command(101), kZsBufferUnbacking = fw_command(102), kFreelistGrow = fw_command(103),
                          kFreelistsReconstruction = fw_command(104), kContextResetNotification = fw_command(105), kDebugDump = fw_command(106),
                          kUpdateStats = fw_command(107), kCoreClkRateChange = fw_command(108), kRequestGpuRestart = fw_command(109),
                          kContextFwPfNotification = fw_command(112);
inline constexpr uint32_t kSlots = 32;
}  // namespace fwccb

// Client CCB command types (section 10). The task commands 201..211 carry bit 15 as well.
namespace cccb {
constexpr uint32_t task(uint32_t n) { return kCmdMagic | 0x8000u | n; }
inline constexpr uint32_t kGeom = task(201), kTq3d = task(202), kFrag = task(203), kFragPr = task(204), kCdm = task(205), kTqTdm = task(206),
                          kFbscInvalidate = task(207), kTq2d = task(208), kPreTimestamp = task(209), kNull = task(210), kAbort = task(211);
inline constexpr uint32_t kFence = fw_command(212), kUpdate = fw_command(213), kRmwUpdate = fw_command(214), kFencePr = fw_command(215),
                          kPriority = fw_command(216), kPostTimestamp = fw_command(217), kUnfencedUpdate = fw_command(218),
                          kUnfencedRmwUpdate = fw_command(219), kPadding = fw_command(221);
}  // namespace cccb

// CLEANUP request types; POW request types and values; firmware power states (rogue_fwif_sysdata.pow_state).
enum class CleanupType : uint32_t { FwCommonContext = 0, HwrtData = 1, Freelist = 2, ZsBuffer = 3 };
enum class PowType : uint32_t { OffReq = 1, ForcedIdleReq = 2, NumUnitsChange = 3, ApmLatencyChange = 4 };
enum class ForceIdleType : uint32_t { ForceIdle = 1, CancelForcedIdle = 2, HostTimeout = 3 };
enum class PowState : uint32_t { Off = 0, On = 1, ForcedIdle = 2, Idle = 3 };

// MMUCACHE flags are in PvrRogueMmu.hpp (kMmuCache*).

// Section 8, "Initialisation structures".
inline constexpr uint32_t kFaultPagePattern = 0xDEADBEE0u;
inline constexpr uint64_t kPdsExecBase = 0xDA'0000'0000, kUscExecBase = 0xE0'0000'0000;
inline constexpr uint32_t kCompChecksLayoutVersion = 3;
inline constexpr uint32_t kSysdataDisableDmOverlap = 1u << 19;
inline constexpr uint32_t kTraceBufferDwords = 12000, kTraceThreads = 2;
inline constexpr uint32_t kTraceEnable = 1u << 0;
inline constexpr uint32_t kTraceGroupMain = 0x2, kTraceGroupMts = 0x4, kTraceGroupCleanup = 0x8, kTraceGroupCsw = 0x10, kTraceGroupBif = 0x20,
                          kTraceGroupPm = 0x40, kTraceGroupRtd = 0x80, kTraceGroupSpm = 0x100, kTraceGroupPow = 0x200, kTraceGroupHwr = 0x400,
                          kTraceGroupHwp = 0x800, kTraceGroupRpm = 0x1000, kTraceGroupDma = 0x2000, kTraceGroupMisc = 0x4000,
                          kTraceGroupDebug = 0x80000000u;
inline constexpr uint32_t kTraceGroupMask = 0x80007FFEu;
// rogue_fwif_tracebuf.log_type for a group mask: the groups and bit 0 if any group is on, else 0.
constexpr uint32_t trace_log_type(uint32_t groups) { return (groups & kTraceGroupMask) ? ((groups & kTraceGroupMask) | kTraceEnable) : 0; }
// The GPU-utilisation state the host leaves in last_word: idle (PVR_FWIF_GPU_UTIL_STATE_IDLE).
inline constexpr uint64_t kGpuUtilStateIdle = 0;
// system data hwr_state_flags bits a soft reset clears (section 15).
inline constexpr uint32_t kHwrStateFwFault = 1u << 6, kHwrStateRestartRequested = 1u << 7;

// Timeouts of section 6, 7, 9 and 15.
inline constexpr uint64_t kFirmwareBootTimeoutUs = 5'000'000;
inline constexpr uint64_t kCommandTimeoutUs = 1'000'000;      // a KCCB return slot, the MMU flush, a cleanup, a power-sync word
inline constexpr uint64_t kKccbBusyTimeoutUs = 1'000'000;      // a full KCCB: at least 1 s and at least 10 tries
inline constexpr uint32_t kKccbBusyMinTries = 10;
inline constexpr uint64_t kKccbBusyRetryUs = 50;               // "sleeping 1 to 50 us between tries"
inline constexpr uint64_t kCommandPollUs = 10;
inline constexpr uint64_t kBootPollUs = 1000;
inline constexpr uint64_t kPowerSyncPollUs = 100;

// One KCCB or FWCCB command (88 bytes): u32 cmd_type, u32 flags, the payload union at 8.
class FwCommand {
 public:
  static constexpr uint32_t kBytes = fwif::RogueFwifKccbCmd::kSize;
  static_assert(fwif::RogueFwifKccbCmd::kSize == fwif::RogueFwifFwccbCmd::kSize);
  static constexpr uint32_t kPayload = fwif::RogueFwifKccbCmd::cmd_data.offset;

  FwCommand() = default;
  explicit FwCommand(uint32_t type) { set32(0, type); }

  uint32_t type() const { return get32(0); }
  ByteView bytes() { return ByteView(bytes_); }
  ConstByteView bytes() const { return ConstByteView(bytes_); }
  // Fields by byte offset in the command (payload members at kPayload + their offset); outside the command stops as every view does.
  void set32(uint32_t offset, uint32_t value) { ByteWriter(bytes().subview(offset, 4)).le32(value); }
  void set64(uint32_t offset, uint64_t value) { ByteWriter(bytes().subview(offset, 8)).le64(value); }
  void set8(uint32_t offset, uint8_t value) { bytes()[offset] = value; }
  uint32_t get32(uint32_t offset) const { return ByteReader(bytes().subview(offset, 4)).le32(); }
  uint64_t get64(uint32_t offset) const { return ByteReader(bytes().subview(offset, 8)).le64(); }
  uint8_t get8(uint32_t offset) const { return bytes()[offset]; }
  // A payload member (offset relative to the payload).
  void set_payload32(fwif::Member member, uint32_t value) { set32(kPayload + member.offset, value); }
  uint32_t payload32(fwif::Member member) const { return get32(kPayload + member.offset); }

 private:
  uint8_t bytes_[kBytes] = {};
};

// Builders for the KCCB commands this driver sends.
FwCommand make_mmu_cache_command(uint32_t flags, uint32_t sync_fw_address, uint32_t sync_value);
FwCommand make_health_check_command();
FwCommand make_cleanup_command(CleanupType type, uint32_t object_fw_address);
FwCommand make_force_idle_command(ForceIdleType request);
FwCommand make_power_off_command(bool forced);
// LOGTYPE_UPDATE has no payload: the firmware reads the new log_type from the trace-buffer control object, written first.
FwCommand make_log_type_command();

// --- The services of PowerVrRogue.FirmwareServices.md.
// Section 2: ZSBUFFER_BACKING_UPDATE / ZSBUFFER_UNBACKING_UPDATE {zs_buffer_fw_addr, done}.
FwCommand make_zs_buffer_update(bool backing, uint32_t prbuffer_fw_address, bool done);
// Section 3: SLCFLUSHINVAL. With a data-master context the range is ignored (written as 0).
FwCommand make_slc_flush_context(uint32_t context_fw_address, bool invalidate);
FwCommand make_slc_flush_range(uint64_t address, uint64_t size, bool invalidate);
// Section 4: register-configuration list types and REGCONFIG command types.
enum class RegConfigType : uint32_t { PowerOn = 0, DustChange = 1, Geom = 2, Frag = 3, Cdm = 4, Tla = 5, Tdm = 6, All = 7 };
enum class RegConfigCommand : uint32_t { Add = 101, Clear = 102, Enable = 103, Disable = 104 };
inline constexpr uint32_t kRegConfigMaxRecords = fwif::RogueFwifRegCfg::reg_configs.bytes / fwif::RogueFwifRegCfgRec::kSize;
struct RegConfigRecord {
  uint64_t address = 0;   // the register's offset (rogue_fwif_reg_cfg_rec.sddr)
  uint64_t mask = 0;
  uint64_t value = 0;
};
FwCommand make_reg_config_command(RegConfigCommand command, RegConfigType type = RegConfigType::PowerOn, const RegConfigRecord& record = {});
// Section 5: CORECLKSPEEDCHANGE {new_clock_speed} (Hz).
FwCommand make_core_clock_change_command(uint32_t hertz);

}  // namespace hardware::pvr_rogue
