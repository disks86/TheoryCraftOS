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

#include "Hardware/GraphicsProcessingUnit/Imagination/PowerVrRogue/PvrRogueFwProtocol.hpp"

namespace hardware::pvr_rogue {

using fwif::RogueFwifKccbCmd;

FwCommand make_mmu_cache_command(uint32_t flags, uint32_t sync_fw_address, uint32_t sync_value) {
  FwCommand command(kccb::kMmuCache);
  const uint32_t base = RogueFwifKccbCmd::cmd_data_mmu_cache_data.offset;
  command.set32(base + fwif::RogueFwifMmucachedata::cache_flags.offset, flags);
  command.set32(base + fwif::RogueFwifMmucachedata::mmu_cache_sync_fw_addr.offset, sync_fw_address);
  command.set32(base + fwif::RogueFwifMmucachedata::mmu_cache_sync_update_value.offset, sync_value);
  return command;
}

FwCommand make_health_check_command() { return FwCommand(kccb::kHealthCheck); }

FwCommand make_cleanup_command(CleanupType type, uint32_t object_fw_address) {
  FwCommand command(kccb::kCleanup);
  const uint32_t base = RogueFwifKccbCmd::cmd_data_cleanup_data.offset;
  command.set32(base + fwif::RogueFwifCleanupRequest::cleanup_type.offset, static_cast<uint32_t>(type));
  command.set32(base + fwif::RogueFwifCleanupRequest::cleanup_data.offset, object_fw_address);
  return command;
}

FwCommand make_force_idle_command(ForceIdleType request) {
  FwCommand command(kccb::kPow);
  const uint32_t base = RogueFwifKccbCmd::cmd_data_pow_data.offset;
  command.set32(base + fwif::RogueFwifPowerRequest::pow_type.offset, static_cast<uint32_t>(PowType::ForcedIdleReq));
  command.set32(base + fwif::RogueFwifPowerRequest::power_req_data_pow_request_type.offset, static_cast<uint32_t>(request));
  return command;
}

FwCommand make_power_off_command(bool forced) {
  FwCommand command(kccb::kPow);
  const uint32_t base = RogueFwifKccbCmd::cmd_data_pow_data.offset;
  command.set32(base + fwif::RogueFwifPowerRequest::pow_type.offset, static_cast<uint32_t>(PowType::OffReq));
  command.set8(base + fwif::RogueFwifPowerRequest::power_req_data_forced.offset, forced ? 1 : 0);
  return command;
}

FwCommand make_log_type_command() { return FwCommand(kccb::kLogTypeUpdate); }

FwCommand make_zs_buffer_update(bool backing, uint32_t prbuffer_fw_address, bool done) {
  FwCommand command(backing ? kccb::kZsBufferBackingUpdate : kccb::kZsBufferUnbackingUpdate);
  const uint32_t base = RogueFwifKccbCmd::cmd_data_zs_buffer_backing_data.offset;
  command.set32(base + fwif::RogueFwifZsbufferBackingData::zs_buffer_fw_addr.offset, prbuffer_fw_address);
  command.set8(base + fwif::RogueFwifZsbufferBackingData::done.offset, done ? 1 : 0);
  return command;
}

namespace {
FwCommand make_slc_flush(uint32_t context_fw_address, bool dm_context, uint64_t address, uint64_t size, bool invalidate) {
  using Slc = fwif::RogueFwifSlcflushinvaldata;
  FwCommand command(kccb::kSlcFlushInval);
  const uint32_t base = RogueFwifKccbCmd::cmd_data_slc_flush_inval_data.offset;
  command.set32(base + Slc::context_fw_addr.offset, context_fw_address);
  command.set8(base + Slc::inval.offset, invalidate ? 1 : 0);
  command.set8(base + Slc::dm_context.offset, dm_context ? 1 : 0);
  command.set64(base + Slc::address.offset, address);
  command.set64(base + Slc::size.offset, size);
  return command;
}
}  // namespace

FwCommand make_slc_flush_context(uint32_t context_fw_address, bool invalidate) { return make_slc_flush(context_fw_address, true, 0, 0, invalidate); }

FwCommand make_slc_flush_range(uint64_t address, uint64_t size, bool invalidate) { return make_slc_flush(0, false, address, size, invalidate); }

FwCommand make_reg_config_command(RegConfigCommand kind, RegConfigType type, const RegConfigRecord& record) {
  using Data = fwif::RogueFwifRegconfigData;
  using Rec = fwif::RogueFwifRegCfgRec;
  FwCommand command(kccb::kRegConfig);
  const uint32_t base = RogueFwifKccbCmd::cmd_data_reg_config_data.offset;
  command.set32(base + Data::cmd_type.offset, static_cast<uint32_t>(kind));
  command.set32(base + Data::reg_config_type.offset, static_cast<uint32_t>(type));
  command.set64(base + Data::reg_config.offset + Rec::sddr.offset, record.address);
  command.set64(base + Data::reg_config.offset + Rec::mask.offset, record.mask);
  command.set64(base + Data::reg_config.offset + Rec::value.offset, record.value);
  return command;
}

FwCommand make_core_clock_change_command(uint32_t hertz) {
  FwCommand command(kccb::kCoreClkSpeedChange);
  command.set32(RogueFwifKccbCmd::cmd_data_core_clk_speed_change_data.offset + fwif::RogueFwifCoreclkspeedchangeData::new_clock_speed.offset, hertz);
  return command;
}

}  // namespace hardware::pvr_rogue
