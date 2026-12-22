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

// The RK3588's clocks, resets and power domains as far as the three NPU cores need them (docs/Hardware/Rockchip/RknnNpu.md, section 4): the CRU gates and
// soft resets of each core, the PMU power domains NPU -> NPUTOP -> NPU1 / NPU2 with the whole Rockchip power-domain sequence, the QoS registers saved and
// restored around a power cycle, and the Rockchip SIP call that tells the firmware about a domain. It is the driver::IResourceControl the RKNN unit uses
// when the platform lends none (DriverServices::resources is null): the unit talks to either through the same interface, by the names of the devicetree
// binding ("aclk", "hclk", "npu", "pclk"; "srst_a", "srst_h"; the device's one power domain).
//
// Which core a call is for is PlatformDevice::compatible_index (0, 1, 2: the position of the node among the "rockchip,rk3588-rknn-core" nodes).
//
//   driver::MmioRegisterSpace cru(mapper->map_registers(0xFD7C0000, 0x1000)), pmu(...), qos0(...) ...;   // Rk3588NpuPower::ranges() lists them
//   Rk3588NpuPower power({cru, pmu, {&qos_npu1, &qos_npu2, &qos_npu0_write, &qos_npu0_read, &qos_mcu}}, time, firmware_call, nullptr);
//   if (power.power_on(device, "") != driver::ResourceStatus::Ok) ...
//   (void)power.clock_enable(device, "aclk"); ... (void)power.reset_release(device, "srst_a");
//
// What it cannot do, and says so:
//   - "npu" is SCMI clock 6, owned by the platform firmware; this OS has no SCMI transport, so clock_enable/clock_disable/clock_set_rate for it answer
//     Unsupported and the clock stays as the firmware left it (200 MHz by the devicetree's assignment). The caller goes on.
//   - The NPU domain's regulator ("domain-supply": an RK8602 on I2C on the boards known) is asked of the upstream IResourceControl as supply "domain" of
//     the device. With no upstream, or one that answers Unsupported or NotFound, the rail is taken to be on as the firmware left it: rail_assumed(). The regulator
//     is enabled for the core whose power-on first needs the NPU domain, and disabled, for that same core, when the NPU domain goes off.
//
// Thread-safe: one Mutex around every call (the three cores share gates and parent domains). Calls wait (polls of up to 10 ms): never from an interrupt
// handler.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/FirmwareCall.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/Driver/ResourceControl.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::rknn {

namespace rk3588 {
// --- CRU (0xFD7C0000). Every register is write-masked: bits 31:16 say which of bits 15:0 the write changes.
inline constexpr uint64_t kCruBase = 0xFD7C0000, kCruBytes = 0x1000;
constexpr uint32_t cru_clksel(uint32_t n) { return 0x300 + 4 * n; }
constexpr uint32_t cru_clkgate(uint32_t n) { return 0x800 + 4 * n; }
constexpr uint32_t cru_softrst(uint32_t n) { return 0xA00 + 4 * n; }
// --- PMU (0xFD8D8000): the first register of each power-domain group.
inline constexpr uint64_t kPmuBase = 0xFD8D8000, kPmuBytes = 0x400;
inline constexpr uint32_t kPmuIdleRequest = 0x10C, kPmuIdleAcknowledge = 0x118, kPmuIdleStatus = 0x120, kPmuPower = 0x14C, kPmuStatus = 0x180,
                          kPmuMemoryPower = 0x1A0, kPmuChainStatus = 0x1F0, kPmuMemoryStatus = 0x1F8, kPmuRepairStatus = 0x290;
// --- QoS blocks, in the order the constructor takes them.
inline constexpr uint32_t kQosBlocks = 5, kQosBytes = 0x20, kQosRegisters = 5;
inline constexpr uint64_t kQosBase[kQosBlocks] = {0xFDF70000 /* NPU1 */, 0xFDF71000 /* NPU2 */, 0xFDF72000 /* NPU0 write */, 0xFDF72200 /* NPU0 read */,
                                                  0xFDF72400 /* NPU MCU */};
inline constexpr uint32_t kQosRegisterOffsets[kQosRegisters] = {0x08 /* priority */, 0x0C /* mode */, 0x10 /* bandwidth */, 0x14 /* saturation */, 0x18 /* extcontrol */};
// --- The firmware call of a power-domain change: Rockchip SIP "suspend mode", sub-function "PD config".
inline constexpr uint32_t kSipSuspendMode = 0x82000003, kSipPdConfig = 0xFF;
// Every poll of the power-domain sequence.
inline constexpr uint64_t kPollLimitUs = 10'000, kPollIntervalUs = 50, kMemoryChainSettleUs = 20;
}  // namespace rk3588

class Rk3588NpuPower final : public driver::IResourceControl {
 public:
  static constexpr uint32_t kCores = 3;

  // A physical range the caller maps (IRegisterMapper) and wraps in a register space.
  struct Range {
    const char* name;   // "cru", "pmu", "qos-npu1", "qos-npu2", "qos-npu0-write", "qos-npu0-read", "qos-npu-mcu"
    uint64_t base;
    uint64_t bytes;
  };
  // The seven ranges, in this order: CRU, PMU, then the five QoS blocks in the order of Registers::qos.
  static ArrayView<const Range> ranges();

  struct Registers {
    driver::IRegisterSpace& cru;                         // at least rk3588::kCruBytes
    driver::IRegisterSpace& pmu;                         // at least rk3588::kPmuBytes
    driver::IRegisterSpace* qos[rk3588::kQosBlocks];     // each rk3588::kQosBytes; a null one is neither saved nor restored
  };
  // `firmware` may be null (no SMCCC conduit: the SIP call is left out). `upstream` may be null (see the file comment). Everything passed must outlive
  // this object, and so must the PlatformDevice of every core that is powered on (the bus's descriptions do).
  Rk3588NpuPower(const Registers& registers, driver::ITimeSource& time, driver::IFirmwareCall* firmware = nullptr, driver::IResourceControl* upstream = nullptr);

  // --- driver::IResourceControl. `device` is an NPU core (compatible_index 0..2); any other device: NotFound. Unknown names: NotFound.
  // Clocks "aclk", "hclk", "pclk": CRU gates, counted (the parents CLK_NPU_DSU0 and HCLK_NPU_ROOT are held with them). A disable without an enable: Failed.
  // "npu": Unsupported (firmware's).
  [[nodiscard]] driver::ResourceStatus clock_enable(const driver::PlatformDevice& device, StringView name) override;
  [[nodiscard]] driver::ResourceStatus clock_disable(const driver::PlatformDevice& device, StringView name) override;
  [[nodiscard]] driver::ResourceStatus clock_set_rate(const driver::PlatformDevice& device, StringView name, uint64_t hertz) override;   // Unsupported
  // "hclk" and "pclk": the rate their root mux selects. "aclk" and "npu": 0 (they come from PLLs / the firmware, whose rates are not readable here).
  uint64_t clock_rate(const driver::PlatformDevice& device, StringView name) override;
  // "srst_a", "srst_h".
  [[nodiscard]] driver::ResourceStatus reset_assert(const driver::PlatformDevice& device, StringView name) override;
  [[nodiscard]] driver::ResourceStatus reset_release(const driver::PlatformDevice& device, StringView name) override;
  // Forwarded upstream; Unsupported without one.
  [[nodiscard]] driver::ResourceStatus supply_enable(const driver::PlatformDevice& device, StringView name) override;
  [[nodiscard]] driver::ResourceStatus supply_disable(const driver::PlatformDevice& device, StringView name) override;
  [[nodiscard]] driver::ResourceStatus supply_set_voltage(const driver::PlatformDevice& device, StringView name, uint32_t min_microvolts, uint32_t max_microvolts) override;
  // The core's domain (name empty): NPUTOP for core 0, NPU1 / NPU2 for cores 1 / 2, with the parents first (NPU, NPUTOP). Counted per domain.
  //   power_on: on a failure everything this call switched on is switched off again and its counts are given back; Timeout (a poll ran out) or what the
  //     regulator answered.
  //   power_off: the core's hold on its domains is always given up. A domain nobody holds any more is switched off unless one of its children still reads
  //     on; if a domain does not go off (Timeout) it is left on, its bus un-idled again, and the domains above it are left on too. Without a matching
  //     power_on: Failed.
  [[nodiscard]] driver::ResourceStatus power_on(const driver::PlatformDevice& device, StringView name) override;
  [[nodiscard]] driver::ResourceStatus power_off(const driver::PlatformDevice& device, StringView name) override;
  [[nodiscard]] driver::ResourceStatus set_bandwidth(const driver::PlatformDevice& device, StringView path, uint32_t average_kbps, uint32_t peak_kbps) override;   // Unsupported
  [[nodiscard]] driver::ResourceStatus set_operating_point(const driver::PlatformDevice& device, uint64_t hertz, uint32_t microvolts) override;                      // Unsupported

  // --- State, for status lines and tests.
  enum class Domain : uint8_t { Npu, NpuTop, Npu1, Npu2, Count };
  enum class Gate : uint8_t { AclkNpu0, HclkNpu0, AclkNpu1, HclkNpu1, AclkNpu2, HclkNpu2, HclkNpuRoot, ClkNpuDsu0, PclkNpuRoot, HclkNpuCm0Root, Count };
  // How many holders a domain / a gate has.
  uint32_t domain_holders(Domain domain) const;
  uint32_t gate_holders(Gate gate) const;
  // What the PMU says now (reads registers).
  bool domain_is_on(Domain domain);
  // True once the NPU rail was needed and no regulator could be asked for it: it is taken to be on as the firmware left it.
  bool rail_assumed() const { return __atomic_load_n(&rail_assumed_, __ATOMIC_RELAXED); }
  // Polls of the power sequence that ran out since the start.
  uint32_t timeouts() const { return __atomic_load_n(&timeouts_, __ATOMIC_RELAXED); }

 private:
  static constexpr uint32_t kDomains = static_cast<uint32_t>(Domain::Count), kGates = static_cast<uint32_t>(Gate::Count);
  void gate_hold(Gate gate);                 // (mutex_ held, as for everything below)
  [[nodiscard]] bool gate_drop(Gate gate);
  void domain_clocks(Domain domain, bool on);
  bool is_on(Domain domain);
  [[nodiscard]] driver::ResourceStatus domain_on(Domain domain, const driver::PlatformDevice& device);
  [[nodiscard]] driver::ResourceStatus domain_off(Domain domain);
  [[nodiscard]] bool idle_request(Domain domain, bool idle);
  void save_qos(Domain domain);
  void restore_qos(Domain domain);
  void tell_firmware(Domain domain, bool on);
  [[nodiscard]] bool poll_pmu(uint32_t offset, uint32_t mask, uint32_t expected);
  [[nodiscard]] bool poll_state(Domain domain, bool on);

  Registers registers_;
  driver::ITimeSource& time_;
  driver::IFirmwareCall* firmware_;
  driver::IResourceControl* upstream_;
  mutable kernel::Mutex mutex_;
  uint32_t gate_holders_[kGates] = {};
  uint32_t domain_holders_[kDomains] = {};
  uint32_t core_holds_[kCores] = {};                                      // power_on calls not yet matched, per core
  uint32_t qos_saved_[rk3588::kQosBlocks][rk3588::kQosRegisters] = {};
  bool qos_valid_[rk3588::kQosBlocks] = {};                               // a block is restored only after it was saved
  bool supply_held_ = false;                                              // our enable of the upstream "domain" supply is outstanding
  const driver::PlatformDevice* supply_device_ = nullptr;                 // ... and the core it was asked for (the disable names the same one)
  bool rail_assumed_ = false;
  uint32_t timeouts_ = 0;
};

}  // namespace hardware::rknn
