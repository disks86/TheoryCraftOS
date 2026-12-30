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

// The host-firmware protocol of a PowerVR Volcanic core (docs/Hardware/Imagination/PowerVrRogue.Volcanic.md sections 8, 9, 10 and 15, with the DDK
// layouts of PowerVrRogue.VolcanicFirmwareInterface.md, generated as PvrRogueVolcanicFwif.hpp): VolcanicCommand, one 112-byte RGXFWIF_KCCB_CMD or
// RGXFWIF_FWCCB_CMD as a value, the builders of every kernel CCB command whose payload the interface defines, and the decoding of firmware CCB commands.
//
// The meaning of each command is that of the same-named Rogue command (the main document and PowerVrRogue.FirmwareServices.md); only the numbers and
// layouts differ. Commands the kernel CCB knows but whose payload is not in RGXFWIF_KCCB_CMD (STATEFLAGS_CTRL, PHR_CFG, WDG_CFG, the VZ_* and HWPERF_*
// commands, EXPORT_DETAILED_UTIL_STATS, PDVFS_SET_CONFIG) are not built: their payload types are absent from the interface companion.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Imagination/PowerVrRogue/PvrRogueVolcanicFwif.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/ByteStream.hpp"
#include "Utility/Optional.hpp"

namespace hardware::pvr_rogue {

// One kernel or firmware CCB command of the DDK default build: u32 type, u32 flags, the payload union at 8.
class VolcanicCommand {
 public:
  static constexpr uint32_t kBytes = vfwif::KccbCmd::kSize;
  static_assert(vfwif::KccbCmd::kSize == 112 && vfwif::FwccbCmd::kSize == 112, "Volcanic section 8: 112-byte commands");
  static constexpr uint32_t kPayload = vfwif::KccbCmd::uCmdData.offset;
  static_assert(vfwif::FwccbCmd::uCmdData.offset == kPayload);

  VolcanicCommand() = default;
  explicit VolcanicCommand(uint32_t type) { set32(0, type); }

  uint32_t type() const { return get32(0); }
  uint32_t flags() const { return get32(vfwif::KccbCmd::ui32KCCBFlags.offset); }
  ByteView bytes() { return ByteView(bytes_); }
  ConstByteView bytes() const { return ConstByteView(bytes_); }
  // A payload member (offset relative to the payload); outside the command stops as every view does.
  void set8(vfwif::Member member, uint8_t value) { bytes()[kPayload + member.offset] = value; }
  void set32(vfwif::Member member, uint32_t value) { set32(kPayload + member.offset, value); }
  void set64(vfwif::Member member, uint64_t value) { ByteWriter(bytes().subview(kPayload + member.offset, 8)).le64(value); }
  uint8_t get8(vfwif::Member member) const { return bytes()[kPayload + member.offset]; }
  uint32_t get32(vfwif::Member member) const { return get32(kPayload + member.offset); }
  uint64_t get64(vfwif::Member member) const { return ByteReader(bytes().subview(kPayload + member.offset, 8)).le64(); }
  // A member of a structure at `base` inside the payload (a member of a nested structure).
  static constexpr vfwif::Member at(vfwif::Member base, vfwif::Member member) { return {base.offset + member.offset, member.bytes}; }

 private:
  void set32(uint32_t offset, uint32_t value) { ByteWriter(bytes().subview(offset, 4)).le32(value); }
  uint32_t get32(uint32_t offset) const { return ByteReader(bytes().subview(offset, 4)).le32(); }
  uint8_t bytes_[kBytes] = {};
};

inline constexpr bool volcanic_has_magic(uint32_t type) {
  return (type & static_cast<uint32_t>(vfwif::RGX_CMD_MAGIC_DWORD_MASK)) == static_cast<uint32_t>(vfwif::RGX_CMD_MAGIC_DWORD_SHIFTED);
}

// Section 8, "Protocol after boot": ring sizes and the return-slot bits.
namespace vkccb {
inline constexpr uint32_t kSlotsLog2 = 10, kSlots = 1u << kSlotsLog2;   // PVRSRV_APPHINT_KCCB_SIZE_LOG2 default
inline constexpr uint32_t kRtnExecuted = static_cast<uint32_t>(vfwif::RGXFWIF_KCCB_RTN_SLOT_CMD_EXECUTED);
inline constexpr uint32_t kRtnCleanupBusy = static_cast<uint32_t>(vfwif::RGXFWIF_KCCB_RTN_SLOT_CLEANUP_BUSY);
inline constexpr uint32_t kRtnPollFailure = static_cast<uint32_t>(vfwif::RGXFWIF_KCCB_RTN_SLOT_POLL_FAILURE);
}  // namespace vkccb
namespace vfwccb {
inline constexpr uint32_t kSlotsLog2 = 5, kSlots = 1u << kSlotsLog2;     // RGXFWIF_FWCCB_NUMCMDS_LOG2 (no workload estimation, no PDVFS)
}  // namespace vfwccb

// Section 9, "MMU cache maintenance": the flags a Volcanic MMUCACHE carries (no separate TLB flag: PT, PD and PC include the TLB).
inline constexpr uint32_t kVolcanicMmuCacheFlags =
    static_cast<uint32_t>(vfwif::RGXFWIF_MMUCACHEDATA_FLAGS_PT | vfwif::RGXFWIF_MMUCACHEDATA_FLAGS_PD | vfwif::RGXFWIF_MMUCACHEDATA_FLAGS_PC |
                          vfwif::RGXFWIF_MMUCACHEDATA_FLAGS_CTX_ALL | vfwif::RGXFWIF_MMUCACHEDATA_FLAGS_INTERRUPT);

enum class VolcanicCleanupType : uint32_t {
  FwCommonContext = vfwif::RGXFWIF_CLEANUP_FWCOMMONCONTEXT,
  HwrtData = vfwif::RGXFWIF_CLEANUP_HWRTDATA,
  HwrtDataAndFreelist = vfwif::RGXFWIF_CLEANUP_HWRTDATA_AND_FL,
  Freelist = vfwif::RGXFWIF_CLEANUP_FREELIST,
  ZsBuffer = vfwif::RGXFWIF_CLEANUP_ZSBUFFER,
};
enum class VolcanicForceIdle : uint32_t {
  ForceIdle = vfwif::RGXFWIF_POWER_FORCE_IDLE,
  CancelForcedIdle = vfwif::RGXFWIF_POWER_CANCEL_FORCED_IDLE,
  HostTimeout = vfwif::RGXFWIF_POWER_HOST_TIMEOUT,
};
enum class VolcanicPowState : uint32_t {
  Off = vfwif::RGXFWIF_POW_OFF,
  On = vfwif::RGXFWIF_POW_ON,
  ForcedIdle = vfwif::RGXFWIF_POW_FORCED_IDLE,
  Idle = vfwif::RGXFWIF_POW_IDLE,
};

// --- Kernel CCB commands.
VolcanicCommand volcanic_mmu_cache_command(uint32_t flags, uint32_t sync_fw_address, uint32_t sync_value);
VolcanicCommand volcanic_health_check_command();
VolcanicCommand volcanic_cleanup_command(VolcanicCleanupType type, uint32_t object_fw_address);

// KICK (section 10): the common context, the client CCB's new write offset and wrap mask, and up to three cleanup-control objects the firmware updates.
struct VolcanicKick {
  uint32_t context_fw_address = 0;
  uint32_t write_offset = 0;
  uint32_t wrap_mask = 0;
  uint32_t cleanup_count = 0;   // at most RGXFWIF_KCCB_CMD_KICK_DATA_MAX_NUM_CLEANUP_CTLS (3)
  uint32_t cleanup_fw_addresses[3] = {};
};
// Empty when cleanup_count is above 3.
[[nodiscard]] Optional<VolcanicCommand> volcanic_kick_command(const VolcanicKick& kick);
// COMBINED_TA_3D_KICK: the geometry and the fragment kick in one command.
[[nodiscard]] Optional<VolcanicCommand> volcanic_combined_kick_command(const VolcanicKick& geometry, const VolcanicKick& fragment);
VolcanicCommand volcanic_force_update_command(uint32_t context_fw_address, uint32_t ccb_fence_offset);
VolcanicCommand volcanic_notify_write_offset_command(uint32_t context_fw_address);
VolcanicCommand volcanic_cancel_work_command(uint32_t context_fw_address, uint32_t first_job_ref, uint32_t last_job_ref);
VolcanicCommand volcanic_disable_zs_store_command(uint32_t context_fw_address, uint32_t ext_job_ref, bool disable_depth, bool disable_stencil);

// POW (section 15).
VolcanicCommand volcanic_power_off_command(bool forced);
VolcanicCommand volcanic_force_idle_command(VolcanicForceIdle request);
VolcanicCommand volcanic_pow_units_command(uint32_t spu_mask, uint32_t rac_mask);
// APM_LATENCY_CHANGE carries no payload: the firmware reads the runtime configuration, written first.
VolcanicCommand volcanic_apm_latency_command();

// The services of PowerVrRogue.FirmwareServices.md, in the Volcanic layouts.
VolcanicCommand volcanic_zs_buffer_update(bool backing, uint32_t prbuffer_fw_address, bool done);
VolcanicCommand volcanic_freelist_grow_update(uint32_t freelist_fw_address, uint32_t delta_pages, uint32_t new_pages, uint32_t ready_pages);
inline constexpr uint32_t kVolcanicMaxReconstructedFreelists = vfwif::FreelistsReconstructionData::aui64FreelistIDs.bytes / 8;
// Empty when more than kVolcanicMaxReconstructedFreelists IDs are given.
[[nodiscard]] Optional<VolcanicCommand> volcanic_freelists_reconstruction_update(ArrayView<const uint64_t> freelist_ids);
VolcanicCommand volcanic_slc_flush_context(uint32_t context_fw_address, bool invalidate);
VolcanicCommand volcanic_slc_flush_range(uint64_t address, uint64_t size, bool invalidate);
enum class VolcanicRegConfigCommand : uint32_t {
  Add = vfwif::RGXFWIF_REGCFG_CMD_ADD,
  Clear = vfwif::RGXFWIF_REGCFG_CMD_CLEAR,
  Enable = vfwif::RGXFWIF_REGCFG_CMD_ENABLE,
  Disable = vfwif::RGXFWIF_REGCFG_CMD_DISABLE,
};
inline constexpr uint32_t kVolcanicRegConfigMaxRecords = vfwif::RegCfg::asRegConfigs.bytes / vfwif::RegCfgRec::kSize;
VolcanicCommand volcanic_reg_config_command(VolcanicRegConfigCommand command, uint32_t list_type, uint64_t address, uint64_t mask, uint64_t value);
VolcanicCommand volcanic_core_clock_change_command(uint32_t hertz);
// LOGTYPE_UPDATE has no payload: the firmware reads the new log type from the trace-buffer control object, written first.
VolcanicCommand volcanic_log_type_command();
VolcanicCommand volcanic_os_state_command(uint32_t driver_id, bool online);

// --- Firmware CCB commands (section 8).
enum class VolcanicFwccbKind : uint8_t {
  Unknown,
  ZsBufferBacking,
  ZsBufferUnbacking,
  FreelistGrow,
  FreelistsReconstruction,
  ContextResetNotification,
  DebugDump,
  UpdateStats,
  CoreClkRateChange,
  RequestGpuRestart,
  ContextFwPfNotification,
};
struct VolcanicFwccbEvent {
  VolcanicFwccbKind kind = VolcanicFwccbKind::Unknown;
  uint32_t type = 0;
  uint32_t flags = 0;
  uint32_t zs_buffer_id = 0;                    // ZSBUFFER_BACKING / UNBACKING
  uint64_t freelist_id = 0;                     // FREELIST_GROW
  uint32_t freelist_count = 0;                  // FREELISTS_RECONSTRUCTION (at most kVolcanicMaxReconstructedFreelists)
  uint32_t hwr_counter = 0;
  uint64_t freelist_ids[kVolcanicMaxReconstructedFreelists] = {};
  uint32_t context_id = 0;                      // CONTEXT_RESET_NOTIFICATION
  uint32_t reset_reason = 0;
  uint32_t data_master = 0;
  uint32_t reset_job_ref = 0;
  uint32_t reset_flags = 0;
  uint64_t pc_address = 0;
  uint64_t mmu_status[2] = {};
  uint32_t stats_element = 0;                   // UPDATE_STATS
  uint32_t stats_pid = 0;
  int32_t stats_adjustment = 0;
  uint32_t core_clock_hz = 0;                   // CORE_CLK_RATE_CHANGE
  uint64_t fault_address = 0;                   // CONTEXT_FW_PF_NOTIFICATION
};
// Every payload field the command type defines; a FREELISTS_RECONSTRUCTION count above the array is cut to it (the rest of the IDs are not there).
VolcanicFwccbEvent decode_volcanic_fwccb(const VolcanicCommand& command);

}  // namespace hardware::pvr_rogue
