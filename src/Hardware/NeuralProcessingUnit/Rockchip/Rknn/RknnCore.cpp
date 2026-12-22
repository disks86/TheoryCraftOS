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

#include "Hardware/NeuralProcessingUnit/Rockchip/Rknn/RknnCore.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Kernel/Interrupts.hpp"

namespace hardware::rknn {

namespace {
constexpr StringView kClockNames[] = {"aclk", "hclk", "npu", "pclk"};   // the order of 7.1 / 15.1
constexpr const char* kClockSteps[] = {"aclk", "hclk", "npu", "pclk"};
constexpr uint32_t kNpuClock = 2;
}  // namespace

const char* core_error_name(CoreError error) {
  static constexpr const char* kNames[] = {"none", "no power", "no answer", "IOMMU", "bad list", "not mapped", "off"};
  const uint32_t index = static_cast<uint32_t>(error);
  return index < sizeof(kNames) / sizeof(kNames[0]) ? kNames[index] : "?";
}

RknnCore::RknnCore(const Config& config)
    : config_(config), iommu_(ArrayView<driver::IRegisterSpace* const>(config_.iommu, config.iommu_count <= RknnIommu::kMaxInstances ? config.iommu_count : 0), *config.time) {}

void RknnCore::quiesce() {
  __atomic_store_n(&armed_, false, __ATOMIC_SEQ_CST);
  while (__atomic_load_n(&in_routine_, __ATOMIC_SEQ_CST) != 0) kernel::cpu_relax();
}

bool RknnCore::clock_on(StringView name, const char* step, bool firmware_owned) {
  const driver::ResourceStatus status = config_.resources->clock_enable(*config_.device, name);
  if (status == driver::ResourceStatus::Ok) {
    if (firmware_owned) npu_clock_held_ = true;
    return true;
  }
  if (firmware_owned && (status == driver::ResourceStatus::Unsupported || status == driver::ResourceStatus::NotFound)) {
    // The SCMI clock: nothing here can switch it. The firmware starts the machine with it running at the rate the devicetree assigns.
    npu_clock_assumed_ = true;
    npu_clock_held_ = false;
    return true;
  }
  resource_status_ = status;
  failed_step_ = step;
  return false;
}

void RknnCore::clocks_off(uint32_t count) {
  for (uint32_t i = count; i-- > 0;) {
    if (i == kNpuClock && !npu_clock_held_) continue;
    (void)config_.resources->clock_disable(*config_.device, kClockNames[i]);
  }
  npu_clock_held_ = false;
}

CoreError RknnCore::power_up() {
  if (powered()) return CoreError::None;
  resource_status_ = driver::ResourceStatus::Ok;
  failed_step_ = "";
  const driver::ResourceStatus domain = config_.resources->power_on(*config_.device, StringView());
  if (domain != driver::ResourceStatus::Ok) [[unlikely]] {
    resource_status_ = domain;
    failed_step_ = "power domain";
    return CoreError::NoPower;
  }
  for (uint32_t i = 0; i < 4; ++i) {
    if (!clock_on(kClockNames[i], kClockSteps[i], i == kNpuClock)) [[unlikely]] {
      clocks_off(i);
      (void)config_.resources->power_off(*config_.device, StringView());
      return CoreError::NoPower;
    }
  }
  // The resets are released when the machine starts; a core left in reset by a failed recovery is taken out here.
  static constexpr StringView kResets[] = {"srst_a", "srst_h"};
  for (const StringView reset : kResets) {
    const driver::ResourceStatus status = config_.resources->reset_release(*config_.device, reset);
    if (status != driver::ResourceStatus::Ok) [[unlikely]] {
      resource_status_ = status;
      failed_step_ = "reset";
      clocks_off(4);
      (void)config_.resources->power_off(*config_.device, StringView());
      return CoreError::NoPower;
    }
  }
  __atomic_store_n(&powered_, true, __ATOMIC_RELEASE);
  __atomic_store_n(&armed_, true, __ATOMIC_SEQ_CST);
  return CoreError::None;
}

void RknnCore::power_down() {
  if (!powered()) return;
  quiesce();
  detach();
  __atomic_store_n(&powered_, false, __ATOMIC_RELEASE);
  clocks_off(4);
  (void)config_.resources->power_off(*config_.device, StringView());
}

CoreError RknnCore::read_version(uint32_t* version, uint32_t* version_number) {
  if (!powered()) [[unlikely]] return CoreError::Off;
  *version = config_.pc->read32(reg::kPcVersion);
  *version_number = config_.pc->read32(reg::kPcVersionNum);
  const bool silent = (*version == 0xFFFFFFFFu) & (*version_number == 0xFFFFFFFFu);
  return silent ? CoreError::NoAnswer : CoreError::None;
}

CoreError RknnCore::attach(RknnAddressSpace& space) {
  if (!powered()) [[unlikely]] return CoreError::Off;
  iommu_status_ = iommu_.enable(space);
  return iommu_status_ == IommuStatus::Ok ? CoreError::None : CoreError::Iommu;
}

void RknnCore::detach() {
  if (iommu_.enabled()) detach_status_ = iommu_.disable();
}

CoreError RknnCore::check_task(const RknnAddressSpace& space, uint32_t regcmd_iova, uint32_t words, RegcmdCheck* check) {
  *check = RegcmdCheck{};
  if ((regcmd_iova & 0xF) != 0 || words < kRegcmdTailWords || words > kMostRegcmdWords) [[unlikely]] {
    check->error = RegcmdError::BadLength;
    return CoreError::BadList;
  }
  // The list as the CPU sees it: its pages must be mapped, and one after another in memory (a list lies in one buffer).
  const uint64_t bytes = uint64_t{words} * 8;
  if (bytes > 0x1'0000'0000ull - regcmd_iova) [[unlikely]] return CoreError::NotMapped;
  const Optional<uint64_t> first = space.translate(regcmd_iova);
  if (!first.has_value()) [[unlikely]] return CoreError::NotMapped;
  const uint64_t last_page = (uint64_t{regcmd_iova} + bytes - 1) & ~uint64_t{kPageBytes - 1};
  for (uint64_t page = (uint64_t{regcmd_iova} & ~uint64_t{kPageBytes - 1}) + kPageBytes; page <= last_page; page += kPageBytes) {
    const Optional<uint64_t> physical = space.translate(static_cast<uint32_t>(page));
    if (!physical.has_value() || physical.value() != first.value() + (page - regcmd_iova)) [[unlikely]] return CoreError::NotMapped;
  }
  const ConstByteView list(driver::dma_pointer(first.value()), bytes);
  if (!check_regcmd_list(list, check)) [[unlikely]] return CoreError::BadList;
  const struct {
    bool has;
    uint32_t address;
  } programmed[] = {{check->has_feature, check->feature},           {check->has_weights, check->weights},   {check->has_destination, check->destination},
                    {check->has_bias, check->bias},                 {check->has_batch_norm, check->batch_norm}, {check->has_element_wise, check->element_wise},
                    {check->has_source, check->source}};
  for (const auto& entry : programmed) {
    // (an address register written with 0 is an operand the task does not use: address 0 is never handed out)
    if (entry.has && entry.address != 0 && !space.translate(entry.address).has_value()) [[unlikely]] return CoreError::NotMapped;
  }
  return CoreError::None;
}

CoreError RknnCore::start_task(const RknnAddressSpace& space, uint32_t regcmd_iova, uint32_t words) {
  if (!powered()) [[unlikely]] return CoreError::Off;
  RegcmdCheck check;
  const CoreError error = check_task(space, regcmd_iova, words, &check);
  list_error_ = check.error;
  if (error != CoreError::None) [[unlikely]] return error;
  (void)__atomic_exchange_n(&completed_, false, __ATOMIC_ACQ_REL);
  const uint32_t pointer = reg::kPointerPingPong | (0x10000000u * config_.index);   // the per-core bit the vendor driver sets (16)
  driver::IRegisterSpace& pc = *config_.pc;
  pc.write32(reg::kPcBaseAddress, 1);                                              // 1: PC_SEL
  config_.cna->write32(reg::cna_offset(reg::kCnaSPointer), pointer);               // 2
  config_.core->write32(reg::core_offset(reg::kCoreSPointer), pointer);            // 3
  pc.write32(reg::kPcBaseAddress, regcmd_iova);                                    // 4
  pc.write32(reg::kPcRegisterAmounts, fetch_amount(words));                        // 5
  pc.write32(reg::kPcInterruptMask, kTaskInterruptMask);                           // 6
  pc.write32(reg::kPcInterruptClear, kTaskInterruptMask);                          // 7
  pc.write32(reg::kPcTaskCon, kTaskControl);                                       // 8
  pc.write32(reg::kPcTaskDmaBaseAddr, 0);                                          // 9
  pc.write32(reg::kPcOperationEnable, 1);                                          // 10
  return CoreError::None;
}

void RknnCore::stop_task() {
  if (!powered()) return;
  config_.pc->write32(reg::kPcOperationEnable, 0);
  config_.pc->write32(reg::kPcInterruptClear, reg::kInterruptClearAll);
}

void RknnCore::recover() {
  if (powered()) {
    config_.pc->write32(reg::kPcInterruptMask, 0);
    config_.pc->write32(reg::kPcInterruptClear, reg::kInterruptClearAll);
  }
  quiesce();
  (void)__atomic_exchange_n(&completed_, false, __ATOMIC_ACQ_REL);
  detach();
  // Both resets together, as one pulse. (A platform that cannot pulse them leaves the core as it is: the next task programs everything again.)
  (void)config_.resources->reset_assert(*config_.device, "srst_a");
  (void)config_.resources->reset_assert(*config_.device, "srst_h");
  config_.time->delay_us(kResetPulseUs);
  (void)config_.resources->reset_release(*config_.device, "srst_a");
  (void)config_.resources->reset_release(*config_.device, "srst_h");
  __atomic_fetch_add(&resets_, 1u, __ATOMIC_RELAXED);
  if (powered()) __atomic_store_n(&armed_, true, __ATOMIC_SEQ_CST);
}

bool RknnCore::handle_interrupt() {
  __atomic_fetch_add(&in_routine_, 1u, __ATOMIC_SEQ_CST);
  bool ours = false;
  if (__atomic_load_n(&armed_, __ATOMIC_SEQ_CST)) {
    const uint32_t raw = config_.pc->read32(reg::kPcInterruptRawStatus);
    if (raw != 0xFFFFFFFFu) {   // (all-ones: the clocks are gone; not a status)
      const uint32_t errors = raw & (reg::kInterruptDmaReadError | reg::kInterruptDmaWriteError);
      if (errors) __atomic_fetch_or(&errors_, errors, __ATOMIC_RELAXED);
      if (raw & kTaskInterruptMask) {
        config_.pc->write32(reg::kPcInterruptMask, 0);
        __atomic_store_n(&completed_, true, __ATOMIC_RELEASE);
        if (completion_) completion_->signal();
        ours = true;
      }
    }
  }
  __atomic_fetch_sub(&in_routine_, 1u, __ATOMIC_SEQ_CST);
  return ours;
}

uint32_t RknnCore::take_errors(bool look) {
  if (look && powered()) {
    const uint32_t raw = config_.pc->read32(reg::kPcInterruptRawStatus);
    if (raw != 0xFFFFFFFFu) __atomic_fetch_or(&errors_, raw & (reg::kInterruptDmaReadError | reg::kInterruptDmaWriteError), __ATOMIC_RELAXED);
  }
  return __atomic_exchange_n(&errors_, 0u, __ATOMIC_ACQ_REL);
}

}  // namespace hardware::rknn
