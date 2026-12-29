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

#include "Hardware/GraphicsProcessingUnit/Imagination/PowerVrRogue/PvrRogueFwInit.hpp"

namespace hardware::pvr_rogue {

using namespace fwif;

FwMemoryError PvrRogueFwInit::create(PvrRogueFirmwareHeap& heap, const FwInitInputs& inputs) {
  destroy();
  if (inputs.info == nullptr || !heap.ready()) [[unlikely]] return FwMemoryError::NotReady;
  inputs_ = inputs;
  const uint64_t config = heap.layout().config_area;
  struct General {
    PvrRogueFwObject* object;
    uint64_t bytes;
  };
  const General general[] = {
      {&sysdata_, RogueFwifSysdata::kSize},
      {&osdata_, RogueFwifOsdata::kSize},
      {&runtime_cfg_, RogueFwifRuntimeCfg::kSize},
      {&power_sync_, 4},
      {&hwr_info_, RogueFwifHwrinfobuf::kSize},
      {&mmu_sync_, 4},
      {&gpu_util_, RogueFwifGpuUtilFwcb::kSize},
      {&reg_cfg_, RogueFwifRegCfg::kSize},
      {&trace_ctl_, RogueFwifTracebuf::kSize},
      {&trace_buffers_[0], kTraceBufferDwords * 4},
      {&trace_buffers_[1], kTraceBufferDwords * 4},
      {&kccb_ctl_, RogueFwifCcbCtl::kSize},
      {&kccb_, uint64_t{kccb::kSlots} * RogueFwifKccbCmd::kSize},
      {&kccb_rtn_, uint64_t{kccb::kSlots} * 4},
      {&fwccb_ctl_, RogueFwifCcbCtl::kSize},
      {&fwccb_, uint64_t{fwccb::kSlots} * RogueFwifFwccbCmd::kSize},
  };
  FwMemoryError error = heap.allocate_at(config + kConfigConnectionOffset, RogueFwifConnectionCtl::kSize, false, connection_);
  if (error == FwMemoryError::None) error = heap.allocate_at(config + kConfigOsInitOffset, RogueFwifOsinit::kSize, false, osinit_);
  if (error == FwMemoryError::None) error = heap.allocate_at(config + kConfigSysInitOffset, RogueFwifSysinit::kSize, false, sysinit_);
  for (const General& item : general) {
    if (error != FwMemoryError::None) break;
    error = heap.allocate(item.bytes, false, *item.object);
  }
  if (error == FwMemoryError::None && !fault_page_.allocate(allocator_, 4096, 4096, heap.phys_bus_width() <= 32 ? driver::DmaZone::Below4G : driver::DmaZone::Anywhere))
      [[unlikely]] {
    error = FwMemoryError::OutOfMemory;
  }
  if (error != FwMemoryError::None) [[unlikely]] {
    destroy();
    return error;
  }
  ByteWriter fill(fault_page_.view());
  for (uint32_t i = 0; i < 4096 / 4; ++i) fill.le32(kFaultPagePattern);
  fault_page_.clean();
  write_trace_values();
  write_init_values();
  return FwMemoryError::None;
}

void PvrRogueFwInit::destroy() {
  PvrRogueFwObject* objects[] = {&connection_, &osinit_, &sysinit_, &sysdata_, &osdata_, &runtime_cfg_, &power_sync_, &hwr_info_, &mmu_sync_, &gpu_util_,
                                 &reg_cfg_, &trace_ctl_, &trace_buffers_[0], &trace_buffers_[1], &kccb_ctl_, &kccb_, &kccb_rtn_, &fwccb_ctl_, &fwccb_};
  for (PvrRogueFwObject* object : objects) object->release();
  fault_page_.release();
}

void PvrRogueFwInit::reinitialize() {
  if (!created()) [[unlikely]] return;
  const PvrRogueFwObject* objects[] = {&connection_, &osinit_, &sysinit_, &sysdata_, &osdata_, &runtime_cfg_, &power_sync_, &hwr_info_, &mmu_sync_,
                                       &gpu_util_, &reg_cfg_, &kccb_ctl_, &kccb_, &kccb_rtn_, &fwccb_ctl_, &fwccb_};
  for (const PvrRogueFwObject* object : objects) object->zero();
  write_init_values();
}

void PvrRogueFwInit::set_core_clock(uint32_t hertz) {
  inputs_.core_clock_hz = hertz;
  if (runtime_cfg_.valid()) runtime_cfg_.write(RogueFwifRuntimeCfg::core_clock_speed, hertz);
}

void PvrRogueFwInit::set_trace_groups(uint32_t groups) {
  inputs_.trace_groups = groups;
  if (trace_ctl_.valid()) trace_ctl_.write(RogueFwifTracebuf::log_type, trace_log_type(groups));
}

void PvrRogueFwInit::init_ccb(const PvrRogueFwObject& ctl, uint32_t slots) {
  ctl.write(RogueFwifCcbCtl::write_offset, 0);
  ctl.write(RogueFwifCcbCtl::read_offset, 0);
  ctl.write(RogueFwifCcbCtl::wrap_mask, slots - 1);
  ctl.write(RogueFwifCcbCtl::cmd_size, RogueFwifKccbCmd::kSize);
}

void PvrRogueFwInit::write_trace_values() {
  trace_ctl_.zero();
  trace_ctl_.write(RogueFwifTracebuf::log_type, trace_log_type(inputs_.trace_groups));
  trace_ctl_.write(RogueFwifTracebuf::tracebuf_size_in_dwords, kTraceBufferDwords);
  trace_ctl_.write(RogueFwifTracebuf::tracebuf_flags, 0);
  for (uint32_t thread = 0; thread < kTraceThreads; ++thread) {
    trace_buffers_[thread].zero();
    const uint32_t space = RogueFwifTracebuf::tracebuf.offset + thread * RogueFwifTracebufSpace::kSize;
    trace_ctl_.write32(space + RogueFwifTracebufSpace::trace_buffer_fw_addr.offset, trace_buffers_[thread].fw_address());
  }
}

void PvrRogueFwInit::write_init_values() {
  const PvrRogueDeviceInfo& info = *inputs_.info;

  // The connection control stays zero.
  connection_.zero();

  init_ccb(kccb_ctl_, kccb::kSlots);
  init_ccb(fwccb_ctl_, fwccb::kSlots);

  // OS data: the power-sync word's address.
  osdata_.write(RogueFwifOsdata::power_sync_fw_addr, power_sync_.fw_address());

  // System data.
  const uint32_t config_flags = info.value(Feature::SlcSizeInKilobytes) < 4 ? kSysdataDisableDmOverlap : 0;
  sysdata_.write(RogueFwifSysdata::config_flags, config_flags);

  // Runtime configuration: clock, APM latency 0 (persistent), dusts at init = NUM_CLUSTERS, hardware watchdog off.
  runtime_cfg_.write(RogueFwifRuntimeCfg::core_clock_speed, inputs_.core_clock_hz);
  runtime_cfg_.write(RogueFwifRuntimeCfg::active_pm_latency_ms, 0);
  runtime_cfg_.write(RogueFwifRuntimeCfg::active_pm_latency_persistant, 1);
  runtime_cfg_.write(RogueFwifRuntimeCfg::default_dusts_num_init, info.value(Feature::NumClusters));
  runtime_cfg_.write(RogueFwifRuntimeCfg::wdg_period_us, 0);

  gpu_util_.write(RogueFwifGpuUtilFwcb::last_word, kGpuUtilStateIdle);

  // OS init.
  osinit_.write(RogueFwifOsinit::kernel_ccbctl_fw_addr, kccb_ctl_.fw_address());
  osinit_.write(RogueFwifOsinit::kernel_ccb_fw_addr, kccb_.fw_address());
  osinit_.write(RogueFwifOsinit::kernel_ccb_rtn_slots_fw_addr, kccb_rtn_.fw_address());
  osinit_.write(RogueFwifOsinit::firmware_ccbctl_fw_addr, fwccb_ctl_.fw_address());
  osinit_.write(RogueFwifOsinit::firmware_ccb_fw_addr, fwccb_.fw_address());
  osinit_.write(RogueFwifOsinit::work_est_firmware_ccbctl_fw_addr, 0);
  osinit_.write(RogueFwifOsinit::work_est_firmware_ccb_fw_addr, 0);
  osinit_.write(RogueFwifOsinit::rogue_fwif_hwr_info_buf_ctl_fw_addr, hwr_info_.fw_address());
  osinit_.write(RogueFwifOsinit::hwr_debug_dump_limit, 0);
  osinit_.write(RogueFwifOsinit::fw_os_data_fw_addr, osdata_.fw_address());
  const uint32_t checks = RogueFwifOsinit::rogue_comp_checks.offset;
  osinit_.write32(checks + RogueFwifCompchecks::hw_bvnc.offset + RogueFwifCompchecksBvnc::layout_version.offset, kCompChecksLayoutVersion);
  osinit_.write32(checks + RogueFwifCompchecks::fw_bvnc.offset + RogueFwifCompchecksBvnc::layout_version.offset, kCompChecksLayoutVersion);

  // System init.
  sysinit_.write(RogueFwifSysinit::fault_phys_addr, fault_page_.bus());
  sysinit_.write(RogueFwifSysinit::pds_exec_base, kPdsExecBase);
  sysinit_.write(RogueFwifSysinit::usc_exec_base, kUscExecBase);
  sysinit_.write(RogueFwifSysinit::runtime_cfg_fw_addr, runtime_cfg_.fw_address());
  sysinit_.write(RogueFwifSysinit::trace_buf_ctl_fw_addr, trace_ctl_.fw_address());
  sysinit_.write(RogueFwifSysinit::fw_sys_data_fw_addr, sysdata_.fw_address());
  sysinit_.write(RogueFwifSysinit::gpu_util_fw_cb_ctl_fw_addr, gpu_util_.fw_address());
  // The register-configuration lists (FirmwareServices section 4): empty, filled by the firmware from REGCONFIG ADD commands.
  sysinit_.write(RogueFwifSysinit::reg_cfg_fw_addr, reg_cfg_.fw_address());
  sysinit_.write32(RogueFwifSysinit::coremem_data_store.offset + RogueFwifDmaAddr::fw_addr.offset, inputs_.coremem_data_fw_address);
  sysinit_.write32(RogueFwifSysinit::counter_dump_ctl.offset + RogueFwifCounterDumpCtl::buffer_fw_addr.offset, 0);
  sysinit_.write32(RogueFwifSysinit::counter_dump_ctl.offset + RogueFwifCounterDumpCtl::size_in_dwords.offset, 0);
  sysinit_.write(RogueFwifSysinit::align_checks, 0);
  sysinit_.write(RogueFwifSysinit::filter_flags, 0);
  sysinit_.write(RogueFwifSysinit::hw_perf_filter, 0);
  sysinit_.write(RogueFwifSysinit::firmware_perf, 0);
  sysinit_.write(RogueFwifSysinit::initial_core_clock_speed, inputs_.core_clock_hz);
  sysinit_.write(RogueFwifSysinit::active_pm_latency_ms, 0);
  sysinit_.write(RogueFwifSysinit::gpio_validation_mode, 0);
  sysinit_.write(RogueFwifSysinit::firmware_started, 0);
  sysinit_.write(RogueFwifSysinit::marker_val, 1);
}

}  // namespace hardware::pvr_rogue
