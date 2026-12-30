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

#include "Hardware/GraphicsProcessingUnit/Imagination/PowerVrRogue/PvrRogueVolcanicFwProtocol.hpp"

namespace hardware::pvr_rogue {

using namespace vfwif;
using M = Member;

namespace {

constexpr M at(M base, M member) { return VolcanicCommand::at(base, member); }

// The kick data of one queue at `base` in the payload.
void write_kick(VolcanicCommand& command, M base, const VolcanicKick& kick) {
  command.set32(at(base, KccbCmdKickData::psContext), kick.context_fw_address);
  command.set32(at(base, KccbCmdKickData::ui32CWoffUpdate), kick.write_offset);
  command.set32(at(base, KccbCmdKickData::ui32CWrapMaskUpdate), kick.wrap_mask);
  command.set32(at(base, KccbCmdKickData::ui32NumCleanupCtl), kick.cleanup_count);
  const M array = at(base, KccbCmdKickData::apsCleanupCtl);
  for (uint32_t i = 0; i < kick.cleanup_count; ++i) command.set32(M{array.offset + i * 4, 4}, kick.cleanup_fw_addresses[i]);
}

constexpr uint32_t kMaxCleanups = static_cast<uint32_t>(RGXFWIF_KCCB_CMD_KICK_DATA_MAX_NUM_CLEANUP_CTLS);
static_assert(kMaxCleanups == 3 && KccbCmdKickData::apsCleanupCtl.bytes == 12);

}  // namespace

VolcanicCommand volcanic_mmu_cache_command(uint32_t flags, uint32_t sync_fw_address, uint32_t sync_value) {
  VolcanicCommand command(RGXFWIF_KCCB_CMD_MMUCACHE);
  command.set32(Mmucachedata::ui32CacheFlags, flags & kVolcanicMmuCacheFlags);
  command.set32(Mmucachedata::sMMUCacheSync, sync_fw_address);
  command.set32(Mmucachedata::ui32MMUCacheSyncUpdateValue, sync_value);
  return command;
}

VolcanicCommand volcanic_health_check_command() { return VolcanicCommand(RGXFWIF_KCCB_CMD_HEALTH_CHECK); }

VolcanicCommand volcanic_cleanup_command(VolcanicCleanupType type, uint32_t object_fw_address) {
  VolcanicCommand command(RGXFWIF_KCCB_CMD_CLEANUP);
  command.set32(CleanupRequest::eCleanupType, static_cast<uint32_t>(type));
  command.set32(CleanupRequest::uCleanupData, object_fw_address);
  return command;
}

Optional<VolcanicCommand> volcanic_kick_command(const VolcanicKick& kick) {
  if (kick.cleanup_count > kMaxCleanups) [[unlikely]] return {};
  VolcanicCommand command(RGXFWIF_KCCB_CMD_KICK);
  write_kick(command, M{0, KccbCmdKickData::kSize}, kick);
  return command;
}

Optional<VolcanicCommand> volcanic_combined_kick_command(const VolcanicKick& geometry, const VolcanicKick& fragment) {
  if (geometry.cleanup_count > kMaxCleanups || fragment.cleanup_count > kMaxCleanups) [[unlikely]] return {};
  VolcanicCommand command(RGXFWIF_KCCB_CMD_COMBINED_TA_3D_KICK);
  write_kick(command, KccbCmdCombinedTa3dKickData::sTACmdKickData, geometry);
  write_kick(command, KccbCmdCombinedTa3dKickData::s3DCmdKickData, fragment);
  return command;
}

VolcanicCommand volcanic_force_update_command(uint32_t context_fw_address, uint32_t ccb_fence_offset) {
  VolcanicCommand command(RGXFWIF_KCCB_CMD_FORCE_UPDATE);
  command.set32(KccbCmdForceUpdateData::psContext, context_fw_address);
  command.set32(KccbCmdForceUpdateData::ui32CCBFenceOffset, ccb_fence_offset);
  return command;
}

VolcanicCommand volcanic_notify_write_offset_command(uint32_t context_fw_address) {
  VolcanicCommand command(RGXFWIF_KCCB_CMD_NOTIFY_WRITE_OFFSET_UPDATE);
  command.set32(WriteOffsetUpdateData::psContext, context_fw_address);
  return command;
}

VolcanicCommand volcanic_cancel_work_command(uint32_t context_fw_address, uint32_t first_job_ref, uint32_t last_job_ref) {
  VolcanicCommand command(RGXFWIF_KCCB_CMD_CANCEL_WORK);
  command.set32(CancelWorkData::psContext, context_fw_address);
  command.set32(CancelWorkData::ui32FirstIntJobRefToCancel, first_job_ref);
  command.set32(CancelWorkData::ui32LastIntJobRefToCancel, last_job_ref);
  return command;
}

VolcanicCommand volcanic_disable_zs_store_command(uint32_t context_fw_address, uint32_t ext_job_ref, bool disable_depth, bool disable_stencil) {
  VolcanicCommand command(RGXFWIF_KCCB_CMD_DISABLE_ZSSTORE);
  command.set32(KccbCmdDisableZsstoreData::psContext, context_fw_address);
  const M store = KccbCmdDisableZsstoreData::sDisableZSStore;
  command.set32(at(store, DisableZsstore::ui32ExtJobRefToDisableZSStore), ext_job_ref);
  command.set8(at(store, DisableZsstore::bDisableZStore), disable_depth ? 1 : 0);
  command.set8(at(store, DisableZsstore::bDisableSStore), disable_stencil ? 1 : 0);
  return command;
}

VolcanicCommand volcanic_power_off_command(bool forced) {
  VolcanicCommand command(RGXFWIF_KCCB_CMD_POW);
  command.set32(PowerRequest::ePowType, RGXFWIF_POW_OFF_REQ);
  command.set8(PowerRequest::uPowerReqData_bForced, forced ? 1 : 0);
  return command;
}

VolcanicCommand volcanic_force_idle_command(VolcanicForceIdle request) {
  VolcanicCommand command(RGXFWIF_KCCB_CMD_POW);
  command.set32(PowerRequest::ePowType, RGXFWIF_POW_FORCED_IDLE_REQ);
  command.set32(PowerRequest::uPowerReqData_ePowRequestType, static_cast<uint32_t>(request));
  return command;
}

VolcanicCommand volcanic_pow_units_command(uint32_t spu_mask, uint32_t rac_mask) {
  VolcanicCommand command(RGXFWIF_KCCB_CMD_POW);
  command.set32(PowerRequest::ePowType, RGXFWIF_POW_NUM_UNITS_CHANGE);
  command.set32(PowerRequest::uPowerReqData_ui32PowUnits, spu_mask);
  command.set32(PowerRequest::uPowerReqData_ui32RACUnits, rac_mask);
  return command;
}

VolcanicCommand volcanic_apm_latency_command() {
  VolcanicCommand command(RGXFWIF_KCCB_CMD_POW);
  command.set32(PowerRequest::ePowType, RGXFWIF_POW_APM_LATENCY_CHANGE);
  return command;
}

VolcanicCommand volcanic_zs_buffer_update(bool backing, uint32_t prbuffer_fw_address, bool done) {
  VolcanicCommand command(backing ? RGXFWIF_KCCB_CMD_ZSBUFFER_BACKING_UPDATE : RGXFWIF_KCCB_CMD_ZSBUFFER_UNBACKING_UPDATE);
  command.set32(ZsbufferBackingData::sZSBufferFWDevVAddr, prbuffer_fw_address);
  command.set8(ZsbufferBackingData::bDone, done ? 1 : 0);
  return command;
}

VolcanicCommand volcanic_freelist_grow_update(uint32_t freelist_fw_address, uint32_t delta_pages, uint32_t new_pages, uint32_t ready_pages) {
  VolcanicCommand command(RGXFWIF_KCCB_CMD_FREELIST_GROW_UPDATE);
  command.set32(FreelistGsData::sFreeListFWDevVAddr, freelist_fw_address);
  command.set32(FreelistGsData::ui32DeltaPages, delta_pages);
  command.set32(FreelistGsData::ui32NewPages, new_pages);
  command.set32(FreelistGsData::ui32ReadyPages, ready_pages);
  return command;
}

Optional<VolcanicCommand> volcanic_freelists_reconstruction_update(ArrayView<const uint64_t> freelist_ids) {
  if (freelist_ids.size() > kVolcanicMaxReconstructedFreelists) [[unlikely]] return {};
  VolcanicCommand command(RGXFWIF_KCCB_CMD_FREELISTS_RECONSTRUCTION_UPDATE);
  command.set32(FreelistsReconstructionData::ui32FreelistsCount, static_cast<uint32_t>(freelist_ids.size()));
  uint32_t offset = FreelistsReconstructionData::aui64FreelistIDs.offset;
  for (const uint64_t id : freelist_ids) {
    command.set64(M{offset, 8}, id);
    offset += 8;
  }
  return command;
}

VolcanicCommand volcanic_slc_flush_context(uint32_t context_fw_address, bool invalidate) {
  VolcanicCommand command(RGXFWIF_KCCB_CMD_SLCFLUSHINVAL);
  command.set32(Slcflushinvaldata::psContext, context_fw_address);
  command.set8(Slcflushinvaldata::bInval, invalidate ? 1 : 0);
  command.set8(Slcflushinvaldata::bDMContext, 1);
  return command;
}

VolcanicCommand volcanic_slc_flush_range(uint64_t address, uint64_t size, bool invalidate) {
  VolcanicCommand command(RGXFWIF_KCCB_CMD_SLCFLUSHINVAL);
  command.set8(Slcflushinvaldata::bInval, invalidate ? 1 : 0);
  command.set8(Slcflushinvaldata::bDMContext, 0);
  command.set64(Slcflushinvaldata::ui64Address, address);
  command.set64(Slcflushinvaldata::ui64Size, size);
  return command;
}

VolcanicCommand volcanic_reg_config_command(VolcanicRegConfigCommand type, uint32_t list_type, uint64_t address, uint64_t mask, uint64_t value) {
  VolcanicCommand command(RGXFWIF_KCCB_CMD_REGCONFIG);
  command.set32(RegconfigData::eCmdType, static_cast<uint32_t>(type));
  command.set32(RegconfigData::eRegConfigType, list_type);
  const M record = RegconfigData::sRegConfig;
  command.set64(at(record, RegCfgRec::ui64Addr), address);
  command.set64(at(record, RegCfgRec::ui64Mask), mask);
  command.set64(at(record, RegCfgRec::ui64Value), value);
  return command;
}

VolcanicCommand volcanic_core_clock_change_command(uint32_t hertz) {
  VolcanicCommand command(RGXFWIF_KCCB_CMD_CORECLKSPEEDCHANGE);
  command.set32(CoreclkspeedchangeData::ui32NewClockSpeed, hertz);
  return command;
}

VolcanicCommand volcanic_log_type_command() { return VolcanicCommand(RGXFWIF_KCCB_CMD_LOGTYPE_UPDATE); }

VolcanicCommand volcanic_os_state_command(uint32_t driver_id, bool online) {
  VolcanicCommand command(RGXFWIF_KCCB_CMD_OS_ONLINE_STATE_CONFIGURE);
  command.set32(OsStateChangeData::ui32DriverID, driver_id);
  command.set32(OsStateChangeData::eNewOSState, online ? RGXFWIF_OS_ONLINE : RGXFWIF_OS_OFFLINE);
  return command;
}

VolcanicFwccbEvent decode_volcanic_fwccb(const VolcanicCommand& command) {
  VolcanicFwccbEvent event;
  event.type = command.type();
  event.flags = command.flags();
  switch (event.type) {
    case RGXFWIF_FWCCB_CMD_ZSBUFFER_BACKING:
    case RGXFWIF_FWCCB_CMD_ZSBUFFER_UNBACKING:
      event.kind = event.type == RGXFWIF_FWCCB_CMD_ZSBUFFER_BACKING ? VolcanicFwccbKind::ZsBufferBacking : VolcanicFwccbKind::ZsBufferUnbacking;
      event.zs_buffer_id = command.get32(FwccbCmdZsbufferBackingData::ui32ZSBufferID);
      break;
    case RGXFWIF_FWCCB_CMD_FREELIST_GROW:
      event.kind = VolcanicFwccbKind::FreelistGrow;
      event.freelist_id = command.get64(FwccbCmdFreelistGsData::ui64FreelistID);
      break;
    case RGXFWIF_FWCCB_CMD_FREELISTS_RECONSTRUCTION: {
      event.kind = VolcanicFwccbKind::FreelistsReconstruction;
      const uint32_t count = command.get32(FwccbCmdFreelistsReconstructionData::ui32FreelistsCount);
      event.freelist_count = count < kVolcanicMaxReconstructedFreelists ? count : kVolcanicMaxReconstructedFreelists;
      event.hwr_counter = command.get32(FwccbCmdFreelistsReconstructionData::ui32HwrCounter);
      for (uint32_t i = 0; i < event.freelist_count; ++i) {
        event.freelist_ids[i] = command.get64(M{FwccbCmdFreelistsReconstructionData::aui64FreelistIDs.offset + i * 8, 8});
      }
      break;
    }
    case RGXFWIF_FWCCB_CMD_CONTEXT_RESET_NOTIFICATION:
      event.kind = VolcanicFwccbKind::ContextResetNotification;
      event.context_id = command.get32(FwccbCmdContextResetData::ui32ServerCommonContextID);
      event.reset_reason = command.get32(FwccbCmdContextResetData::eResetReason);
      event.data_master = command.get32(FwccbCmdContextResetData::eDM);
      event.reset_job_ref = command.get32(FwccbCmdContextResetData::ui32ResetJobRef);
      event.reset_flags = command.get32(FwccbCmdContextResetData::ui32Flags);
      event.pc_address = command.get64(FwccbCmdContextResetData::ui64PCAddress);
      event.mmu_status[0] = command.get64(M{FwccbCmdContextResetData::aui64MMUStatus.offset, 8});
      event.mmu_status[1] = command.get64(M{FwccbCmdContextResetData::aui64MMUStatus.offset + 8, 8});
      break;
    case RGXFWIF_FWCCB_CMD_DEBUG_DUMP: event.kind = VolcanicFwccbKind::DebugDump; break;
    case RGXFWIF_FWCCB_CMD_UPDATE_STATS:
      event.kind = VolcanicFwccbKind::UpdateStats;
      event.stats_element = command.get32(FwccbCmdUpdateStatsData::eElementToUpdate);
      event.stats_pid = command.get32(FwccbCmdUpdateStatsData::pidOwner);
      event.stats_adjustment = static_cast<int32_t>(command.get32(FwccbCmdUpdateStatsData::i32AdjustmentValue));
      break;
    case RGXFWIF_FWCCB_CMD_CORE_CLK_RATE_CHANGE:
      event.kind = VolcanicFwccbKind::CoreClkRateChange;
      event.core_clock_hz = command.get32(FwccbCmdCoreClkRateChangeData::ui32CoreClkRate);
      break;
    case RGXFWIF_FWCCB_CMD_REQUEST_GPU_RESTART: event.kind = VolcanicFwccbKind::RequestGpuRestart; break;
    case RGXFWIF_FWCCB_CMD_CONTEXT_FW_PF_NOTIFICATION:
      event.kind = VolcanicFwccbKind::ContextFwPfNotification;
      event.fault_address = command.get64(FwccbCmdFwPagefaultData::sFWFaultAddr);
      break;
    default: break;
  }
  return event;
}

}  // namespace hardware::pvr_rogue
