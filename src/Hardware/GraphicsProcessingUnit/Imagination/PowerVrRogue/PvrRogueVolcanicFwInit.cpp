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

#include "Hardware/GraphicsProcessingUnit/Imagination/PowerVrRogue/PvrRogueVolcanicFwInit.hpp"

namespace hardware::pvr_rogue {

using namespace vfwif;

namespace {

constexpr uint32_t mask_of(uint32_t count) { return count >= 32 ? ~0u : ((1u << count) - 1); }

VolcanicInitError from_memory(FwMemoryError error) {
  switch (error) {
    case FwMemoryError::None: return VolcanicInitError::None;
    case FwMemoryError::NotReady: return VolcanicInitError::NotReady;
    case FwMemoryError::BadRange: return VolcanicInitError::BadRange;
    case FwMemoryError::OutOfSpace: return VolcanicInitError::OutOfSpace;
    case FwMemoryError::OutOfMemory: return VolcanicInitError::OutOfMemory;
    case FwMemoryError::Unreachable: return VolcanicInitError::Unreachable;
  }
  return VolcanicInitError::BadRange;
}

static_assert(CcbCtl::kSize == 16, "Volcanic section 8: a 16-byte CCB control block in the default build");
static_assert(Osinit::kSize == 128 && Sysinit::kSize == 544, "Volcanic section 8: OSINIT 128 bytes, SYSINIT 544 bytes");

}  // namespace

const char* volcanic_init_error_name(VolcanicInitError error) {
  switch (error) {
    case VolcanicInitError::None: return "none";
    case VolcanicInitError::NotReady: return "firmware heap or core information missing";
    case VolcanicInitError::SpuMask: return "no SPU left to power";
    case VolcanicInitError::OutOfSpace: return "firmware heap full";
    case VolcanicInitError::OutOfMemory: return "out of memory";
    case VolcanicInitError::BadRange: return "fixed placement failed";
    case VolcanicInitError::Unreachable: return "memory not reachable by the GPU";
  }
  return "?";
}

uint32_t volcanic_firmware_threads(const PvrRogueVolcanicInfo& info) {
  const bool two = info.processor() == FirmwareProcessor::Meta && info.value(VValue::MetaCorememSize) >= 96 && info.pipelined_dm_version() == 0;
  return two ? 2 : 1;
}

VolcanicFwLayout volcanic_fw_layout(const PvrRogueVolcanicInfo& info) {
  VolcanicFwLayout layout;
  if (volcanic_firmware_threads(info) == 2) return layout;   // the default members are the two-thread layout
  layout.threads = 1;
  layout.sysdata_bytes = SysdataOneThread::kSize;
  layout.sysdata_pow_state = SysdataOneThread::ePowState;
  layout.sysdata_config_flags = SysdataOneThread::ui32ConfigFlags;
  layout.sysdata_hwr_state_flags = SysdataOneThread::ui32HWRStateFlags;
  layout.osdata_bytes = OsdataOneThread::kSize;
  layout.osdata_interrupt_count = OsdataOneThread::aui32InterruptCount;
  layout.osdata_kccb_executed = OsdataOneThread::ui32KCCBCmdsExecuted;
  layout.osdata_power_sync = OsdataOneThread::sPowerSync;
  layout.tracebuf_bytes = TracebufOneThread::kSize;
  layout.tracebuf_log_type = TracebufOneThread::ui32LogType;
  layout.tracebuf_spaces = TracebufOneThread::sTraceBuf;
  layout.tracebuf_size_dwords = TracebufOneThread::ui32TraceBufSizeInDWords;
  layout.tracebuf_flags = TracebufOneThread::ui32TracebufFlags;
  return layout;
}

uint32_t volcanic_all_spu_mask(const PvrRogueVolcanicInfo& info) { return mask_of(info.num_spu()); }

uint32_t volcanic_rac_count(const PvrRogueVolcanicInfo& info) {
  if (info.value(VValue::RayTracingArch) <= 1) return 0;
  return info.has(VFeature::RtRacPerSpu) ? info.num_spu() : 1;
}

uint32_t volcanic_all_rac_mask(const PvrRogueVolcanicInfo& info) { return mask_of(volcanic_rac_count(info)); }

VolcanicInitError PvrRogueVolcanicFwInit::create(PvrRogueFirmwareHeap& heap, const VolcanicFwInitInputs& inputs) {
  destroy();
  if (inputs.info == nullptr || !heap.ready() || !heap.layout().volcanic) [[unlikely]] return VolcanicInitError::NotReady;
  const uint32_t all_spu = volcanic_all_spu_mask(*inputs.info);
  if ((inputs.available_spu_mask & all_spu) == 0) [[unlikely]] return VolcanicInitError::SpuMask;
  inputs_ = inputs;
  layout_ = volcanic_fw_layout(*inputs.info);
  all_spu_ = all_spu;
  all_rac_ = volcanic_all_rac_mask(*inputs.info);
  spu_state_ = inputs.available_spu_mask & all_spu_;
  rac_state_ = inputs.available_rac_mask & all_rac_;
  apm_persistent_ = true;

  const uint64_t config = heap.layout().config_area;
  struct General {
    PvrRogueFwObject* object;
    uint64_t bytes;
  };
  const General general[] = {
      {&sysdata_, layout_.sysdata_bytes},
      {&osdata_, layout_.osdata_bytes},
      {&runtime_cfg_, RuntimeCfg::kSize},
      {&power_sync_, 4},
      {&hwr_info_, Hwrinfobuf::kSize},
      {&mmu_sync_, 4},
      {&gpu_util_, GpuUtilFw::kSize},
      {&reg_cfg_, RegCfg::kSize},
      {&trace_ctl_, layout_.tracebuf_bytes},
      {&kccb_ctl_, CcbCtl::kSize},
      {&kccb_, uint64_t{vkccb::kSlots} * KccbCmd::kSize},
      {&kccb_rtn_, uint64_t{vkccb::kSlots} * 4},
      {&fwccb_ctl_, CcbCtl::kSize},
      {&fwccb_, uint64_t{vfwccb::kSlots} * FwccbCmd::kSize},
  };
  FwMemoryError error = heap.allocate_at(config + kConfigConnectionOffset, ConnectionCtl::kSize, false, connection_);
  if (error == FwMemoryError::None) error = heap.allocate_at(config + kConfigOsInitOffset, Osinit::kSize, false, osinit_);
  if (error == FwMemoryError::None) error = heap.allocate_at(config + kConfigSysInitOffset, Sysinit::kSize, false, sysinit_);
  for (const General& item : general) {
    if (error != FwMemoryError::None) break;
    error = heap.allocate(item.bytes, false, *item.object);
  }
  for (uint32_t thread = 0; thread < layout_.threads && error == FwMemoryError::None; ++thread) {
    error = heap.allocate(uint64_t{kVolcanicTraceBufferDwords} * 4, false, trace_buffers_[thread]);
  }
  if (error == FwMemoryError::None &&
      !fault_page_.allocate(allocator_, 4096, 4096, heap.phys_bus_width() <= 32 ? driver::DmaZone::Below4G : driver::DmaZone::Anywhere)) [[unlikely]] {
    error = FwMemoryError::OutOfMemory;
  }
  if (error != FwMemoryError::None) [[unlikely]] {
    destroy();
    return from_memory(error);
  }
  ByteWriter fill(fault_page_.view());
  for (uint32_t i = 0; i < 4096 / 4; ++i) fill.le32(kVolcanicFaultPagePattern);
  fault_page_.clean();
  write_trace_values();
  write_init_values();
  return VolcanicInitError::None;
}

void PvrRogueVolcanicFwInit::destroy() {
  PvrRogueFwObject* objects[] = {&connection_, &osinit_,  &sysinit_, &sysdata_,  &osdata_,           &runtime_cfg_,      &power_sync_,
                                 &hwr_info_,   &mmu_sync_, &gpu_util_, &reg_cfg_, &trace_ctl_,       &trace_buffers_[0], &trace_buffers_[1],
                                 &kccb_ctl_,   &kccb_,     &kccb_rtn_, &fwccb_ctl_, &fwccb_};
  for (PvrRogueFwObject* object : objects) object->release();
  fault_page_.release();
}

void PvrRogueVolcanicFwInit::reinitialize() {
  if (!created()) [[unlikely]] return;
  const PvrRogueFwObject* objects[] = {&connection_, &osinit_, &sysinit_,  &sysdata_,  &osdata_, &runtime_cfg_, &power_sync_, &hwr_info_,
                                       &mmu_sync_,   &gpu_util_, &reg_cfg_, &trace_ctl_, &kccb_ctl_, &kccb_,     &kccb_rtn_,   &fwccb_ctl_, &fwccb_};
  for (const PvrRogueFwObject* object : objects) object->zero();
  write_trace_values();
  write_init_values();
}

void PvrRogueVolcanicFwInit::set_spu_state(uint32_t mask) {
  spu_state_ = mask;
  if (runtime_cfg_.valid()) runtime_cfg_.write(RuntimeCfg::ui32PowUnitsState, mask);
}

void PvrRogueVolcanicFwInit::set_core_clock(uint32_t hertz) {
  inputs_.core_clock_hz = hertz;
  if (runtime_cfg_.valid()) runtime_cfg_.write(RuntimeCfg::ui32CoreClockSpeed, hertz);
}

void PvrRogueVolcanicFwInit::set_active_pm_latency(uint32_t ms, bool persistent) {
  inputs_.active_pm_latency_ms = ms;
  apm_persistent_ = persistent;
  if (!runtime_cfg_.valid()) [[unlikely]] return;
  runtime_cfg_.write(RuntimeCfg::ui32ActivePMLatencyms, ms);
  runtime_cfg_.write(RuntimeCfg::bActivePMLatencyPersistant, persistent ? 1 : 0);
}

void PvrRogueVolcanicFwInit::set_log_type(uint32_t log_type) {
  inputs_.log_type = log_type;
  if (trace_ctl_.valid()) trace_ctl_.write(layout_.tracebuf_log_type, log_type);
}

void PvrRogueVolcanicFwInit::write_trace_values() {
  trace_ctl_.zero();
  trace_ctl_.write(layout_.tracebuf_log_type, inputs_.log_type);
  trace_ctl_.write(layout_.tracebuf_size_dwords, kVolcanicTraceBufferDwords);
  trace_ctl_.write(layout_.tracebuf_flags, 0);
  for (uint32_t thread = 0; thread < layout_.threads; ++thread) {
    const uint32_t space = layout_.tracebuf_spaces.offset + thread * TracebufSpace::kSize;
    trace_ctl_.write32(space + TracebufSpace::pui32RGXFWIfTraceBuffer.offset, trace_buffers_[thread].fw_address());
  }
}

void PvrRogueVolcanicFwInit::write_init_values() {
  const PvrRogueVolcanicInfo& info = *inputs_.info;
  connection_.zero();

  // Section 8, "Protocol after boot": the rings start empty; the wrap mask is the slot count - 1.
  const PvrRogueFwObject* rings[] = {&kccb_ctl_, &fwccb_ctl_};
  const uint32_t slots[] = {vkccb::kSlots, vfwccb::kSlots};
  for (uint32_t i = 0; i < 2; ++i) {
    rings[i]->write(CcbCtl::ui32WriteOffset, 0);
    rings[i]->write(CcbCtl::ui32ReadOffset, 0);
    rings[i]->write(CcbCtl::ui32WrapMask, slots[i] - 1);
  }

  osdata_.write(layout_.osdata_power_sync, power_sync_.fw_address());

  // Section 15: the power units the firmware starts with, the clocks and the active-power-management latency.
  runtime_cfg_.write(RuntimeCfg::ui32ActivePMLatencyms, inputs_.active_pm_latency_ms);
  runtime_cfg_.write(RuntimeCfg::bActivePMLatencyPersistant, apm_persistent_ ? 1 : 0);
  runtime_cfg_.write(RuntimeCfg::ui32CoreClockSpeed, inputs_.core_clock_hz);
  runtime_cfg_.write(RuntimeCfg::ui32SOCClockSpeed, inputs_.soc_clock_hz);
  runtime_cfg_.write(RuntimeCfg::ui32PowUnitsState, spu_state_);
  runtime_cfg_.write(RuntimeCfg::ui32RACUnitsState, rac_state_);
  runtime_cfg_.write(RuntimeCfg::ui32WdgPeriodUs, 0);

  // OSINIT: the kernel CCB, its return slots, the firmware CCB, the HWR info buffer, OS data, the GPU-utilisation block; the compatibility-check block
  // carries its layout version for the firmware to fill in.
  osinit_.write(Osinit::psKernelCCBCtl, kccb_ctl_.fw_address());
  osinit_.write(Osinit::psKernelCCB, kccb_.fw_address());
  osinit_.write(Osinit::psKernelCCBRtnSlots, kccb_rtn_.fw_address());
  osinit_.write(Osinit::psFirmwareCCBCtl, fwccb_ctl_.fw_address());
  osinit_.write(Osinit::psFirmwareCCB, fwccb_.fw_address());
  osinit_.write(Osinit::psWorkEstFirmwareCCBCtl, 0);
  osinit_.write(Osinit::psWorkEstFirmwareCCB, 0);
  osinit_.write(Osinit::sRGXFWIfHWRInfoBufCtl, hwr_info_.fw_address());
  osinit_.write(Osinit::ui32HWRDebugDumpLimit, 0);
  osinit_.write(Osinit::sFwOsData, osdata_.fw_address());
  osinit_.write(Osinit::sGpuUtilFWCtl, gpu_util_.fw_address());
  const uint32_t checks = Osinit::sRGXCompChecks.offset;
  const uint32_t version = static_cast<uint32_t>(RGXFWIF_COMPCHECKS_LAYOUT_VERSION);
  osinit_.write32(checks + Compchecks::sHWBVNC.offset + CompchecksBvnc::ui32LayoutVersion.offset, version);
  osinit_.write32(checks + Compchecks::sFWBVNC.offset + CompchecksBvnc::ui32LayoutVersion.offset, version);

  // SYSINIT, the table of section 8.
  sysinit_.write(Sysinit::sFaultPhysAddr, fault_page_.bus());
  sysinit_.write(Sysinit::sPDSExecBase, vheap::kPdsExecBase);
  sysinit_.write(Sysinit::sUSCExecBase, vheap::kUscExecBase);
  const bool bindless = info.has(VFeature::BindlessImageAndTextureState);
  sysinit_.write(Sysinit::sFBCDCStateTableBase, bindless ? vheap::kFbcdcStateTableBase : 0);
  sysinit_.write(Sysinit::sFBCDCLargeStateTableBase, bindless ? vheap::kFbcdcLargeStateTableBase : 0);
  sysinit_.write(Sysinit::sTextureHeapBase, bindless ? vheap::kTextureHeapBase : 0);
  sysinit_.write(Sysinit::sPDSIndirectHeapBase, vheap::kPdsIndirectHeapBase);
  sysinit_.write(Sysinit::sRuntimeCfg, runtime_cfg_.fw_address());
  sysinit_.write(Sysinit::sTraceBufCtl, trace_ctl_.fw_address());
  sysinit_.write(Sysinit::sFwSysData, sysdata_.fw_address());
  sysinit_.write(Sysinit::sRegCfg, reg_cfg_.fw_address());
  sysinit_.write(Sysinit::sAlignChecks, 0);
  sysinit_.write(Sysinit::ui32FilterFlags, 0);
  sysinit_.write(Sysinit::ui32InitialCoreClockSpeed, inputs_.core_clock_hz);
  sysinit_.write(Sysinit::ui32InitialSOCClockSpeed, inputs_.soc_clock_hz);
  sysinit_.write(Sysinit::ui32InitialActivePMLatencyms, inputs_.active_pm_latency_ms);
  sysinit_.write(Sysinit::bFirmwareStarted, 0);
  sysinit_.write(Sysinit::ui32MarkerVal, 1);
  sysinit_.write(Sysinit::eFirmwarePerf, 0);
  sysinit_.write(Sysinit::eGPIOValidationMode, 0);   // off
}

}  // namespace hardware::pvr_rogue
