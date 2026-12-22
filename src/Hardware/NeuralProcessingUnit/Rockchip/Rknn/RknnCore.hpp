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

// One NPU core of the RK3588 (docs/Hardware/Rockchip/RknnNpu.md): its three register windows, its IOMMU, its power, and the few things the CPU does to it
// directly: read its version (1.3), start a task (10.3), take its interrupt (14), stop it (10.4) and reset it after a hang (15.2). Everything else reaches
// the core through the register-command list a task names. Which task runs when is RknnDevice's business.
//
// Locking: mutex() serializes the start sequence and the stop write (6: a stop that lands after the next start stops the new task), attach/detach of
// the IOMMU and power changes. RknnDevice holds it around every call here except the interrupt routine, which takes no lock: it only reads and writes
// registers and atomics, and is fenced off from a core that is losing its clocks by quiesce().
#pragma once
#include <stdint.h>
#include "Hardware/Driver/InterruptLines.hpp"
#include "Hardware/Driver/PlatformDevice.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/Driver/ResourceControl.hpp"
#include "Hardware/NeuralProcessingUnit/Rockchip/Rknn/RknnIommu.hpp"
#include "Hardware/NeuralProcessingUnit/Rockchip/Rknn/RknnRegcmd.hpp"
#include "Kernel/Sync.hpp"

namespace hardware::rknn {

inline constexpr uint64_t kResetPulseUs = 10;                 // 15.2: both resets held this long
inline constexpr uint32_t kTaskInterruptMask = reg::kInterruptDpu0 | reg::kInterruptDpu1;   // 0x300: only a DPU completion interrupts
inline constexpr uint32_t kTaskControl = 0x7001;              // PC_TASK_CON: bit 14, TASK_COUNT_CLEAR, TASK_PP_EN, TASK_NUMBER = 1

enum class CoreError : uint8_t {
  None,
  NoPower,        // the power domain or a clock did not come on: resource_status() and failed_step() say which
  NoAnswer,       // PC_VERSION and PC_VERSION_NUM read all-ones: nothing on the bus
  Iommu,          // the IOMMU did not take the address space: iommu_status()
  BadList,        // check_regcmd_list() refused the task's list: list_error()
  NotMapped,      // the list, or an address it programs, is not mapped in the address space
  Off,            // the core is not powered
};
const char* core_error_name(CoreError error);

class RknnCore {
 public:
  struct Config {
    driver::IRegisterSpace* pc = nullptr;      // 4 KiB each
    driver::IRegisterSpace* cna = nullptr;
    driver::IRegisterSpace* core = nullptr;
    driver::IRegisterSpace* iommu[RknnIommu::kMaxInstances] = {};
    uint32_t iommu_count = 0;
    const driver::PlatformDevice* device = nullptr;   // names the clocks, resets and the power domain; must outlive the core
    uint32_t index = 0;                               // the hardware index (position of the node, 1.2): 0..2
    driver::IResourceControl* resources = nullptr;
    driver::ITimeSource* time = nullptr;
  };
  explicit RknnCore(const Config& config);
  RknnCore(const RknnCore&) = delete;
  RknnCore& operator=(const RknnCore&) = delete;

  kernel::Mutex& mutex() const { return mutex_; }
  uint32_t index() const { return config_.index; }
  const driver::PlatformDevice& device() const { return *config_.device; }
  RknnIommu& iommu() { return iommu_; }
  const RknnIommu& iommu() const { return iommu_; }

  // --- power (mutex held)
  // The power domain, then aclk, hclk, npu, pclk, then both resets released. The "npu" clock is the firmware's (SCMI): a platform that cannot switch it
  // (Unsupported, NotFound) is taken to have left it running, and npu_clock_assumed() says so. On a failure everything taken is given back.
  [[nodiscard]] CoreError power_up();
  // The mirror. The interrupt routine is fenced off first.
  void power_down();
  bool powered() const { return __atomic_load_n(&powered_, __ATOMIC_ACQUIRE); }
  bool npu_clock_assumed() const { return npu_clock_assumed_; }
  driver::ResourceStatus resource_status() const { return resource_status_; }
  const char* failed_step() const { return failed_step_; }   // "power domain", "aclk", ... ; "" if none failed
  // PC_VERSION and PC_VERSION_NUM. NoAnswer when both read all-ones.
  [[nodiscard]] CoreError read_version(uint32_t* version, uint32_t* version_number);

  // --- tasks (mutex held)
  // Turns the core's IOMMU on with `space`; detach() turns it off again (10.4: one address space is live on a core while its job runs).
  [[nodiscard]] CoreError attach(RknnAddressSpace& space);
  // detach() runs the IOMMU's whole turn-off sequence whatever fails in it; detach_status() says what did (the next attach() resets the IOMMU first,
  // 9.2 step 2, so a stall or paging bit a broken IOMMU kept does not outlive it).
  void detach();
  IommuStatus iommu_status() const { return iommu_status_; }      // of the last attach()
  IommuStatus detach_status() const { return detach_status_; }    // of the last detach() that had an IOMMU to turn off
  // Looks at the list a task names before the hardware does: the words lie in mapped memory, check_regcmd_list() accepts them, and every address the
  // list programs (feature, weights, destination, bias, the element-wise and source operands) is mapped. Static: RknnDevice checks at submit too.
  [[nodiscard]] static CoreError check_task(const RknnAddressSpace& space, uint32_t regcmd_iova, uint32_t words, RegcmdCheck* check);
  // check_task(), then the ten writes of 10.3.
  [[nodiscard]] CoreError start_task(const RknnAddressSpace& space, uint32_t regcmd_iova, uint32_t words);
  RegcmdError list_error() const { return list_error_; }
  // PC_OPERATION_ENABLE = 0, PC_INTERRUPT_CLEAR = 0x1FFFF.
  void stop_task();
  // 15.2, steps 2 to 5: interrupts masked and cleared, the routine waited out, the IOMMU detached, both resets asserted together, 10 us, both released.
  void recover();

  // --- interrupt (no lock)
  // The fast routine of 14: PC_INTERRUPT_RAW_STATUS; bus error bits are counted; not ours unless DPU_0 or DPU_1 is set; then the mask is cleared, the
  // completion is noted and `completion` (set_completion()) is signalled. Also what polling calls when the line could not be attached.
  bool handle_interrupt();
  static bool interrupt_routine(void* context) { return static_cast<RknnCore*>(context)->handle_interrupt(); }
  void set_completion(driver::DeferredWork* completion) { completion_ = completion; }
  // Whether a task completed since the last call (the thread half takes it, under the mutex).
  bool take_completion() { return __atomic_exchange_n(&completed_, false, __ATOMIC_ACQ_REL); }
  // The bus error bits (reg::kInterruptDmaReadError / WriteError) seen since the last call. With `look` the raw status is read first (mutex held, core on).
  uint32_t take_errors(bool look);
  uint32_t reset_count() const { return __atomic_load_n(&resets_, __ATOMIC_RELAXED); }

 private:
  // Keeps the interrupt routine away from the registers and returns when no core is inside it.
  void quiesce();
  [[nodiscard]] bool clock_on(StringView name, const char* step, bool firmware_owned);
  void clocks_off(uint32_t count);

  Config config_;
  RknnIommu iommu_;
  mutable kernel::Mutex mutex_;
  driver::DeferredWork* completion_ = nullptr;
  bool powered_ = false;
  bool armed_ = false;          // the interrupt routine may touch the registers
  uint32_t in_routine_ = 0;
  bool completed_ = false;
  uint32_t errors_ = 0;
  uint32_t resets_ = 0;
  bool npu_clock_assumed_ = false;
  bool npu_clock_held_ = false;
  driver::ResourceStatus resource_status_ = driver::ResourceStatus::Ok;
  const char* failed_step_ = "";
  IommuStatus iommu_status_ = IommuStatus::Ok;
  IommuStatus detach_status_ = IommuStatus::Ok;
  RegcmdError list_error_ = RegcmdError::None;
};

}  // namespace hardware::rknn
