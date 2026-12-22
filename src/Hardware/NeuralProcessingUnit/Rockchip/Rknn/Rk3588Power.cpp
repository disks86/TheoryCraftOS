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

#include "Hardware/NeuralProcessingUnit/Rockchip/Rknn/Rk3588Power.hpp"

namespace hardware::rknn {

using driver::PlatformDevice;
using driver::ResourceStatus;
using namespace rk3588;

namespace {

using Domain = Rk3588NpuPower::Domain;
using Gate = Rk3588NpuPower::Gate;
constexpr uint8_t kNone = 0xFF;

// RknnNpu.md 4.2: the gate register and bit of each clock (1 = gated).
struct GateInfo {
  uint16_t offset;
  uint8_t bit;
};
constexpr GateInfo kGateInfo[] = {
    {cru_clkgate(30), 6}, {cru_clkgate(30), 8},   // ACLK_NPU0, HCLK_NPU0
    {cru_clkgate(27), 0}, {cru_clkgate(27), 2},   // ACLK_NPU1, HCLK_NPU1
    {cru_clkgate(28), 0}, {cru_clkgate(28), 2},   // ACLK_NPU2, HCLK_NPU2
    {cru_clkgate(29), 0},                         // HCLK_NPU_ROOT
    {cru_clkgate(29), 1},                         // CLK_NPU_DSU0
    {cru_clkgate(29), 4},                         // PCLK_NPU_ROOT
    {cru_clkgate(30), 1},                         // HCLK_NPU_CM0_ROOT
};
static_assert(sizeof(kGateInfo) / sizeof(kGateInfo[0]) == static_cast<uint32_t>(Gate::Count));
static_assert(cru_clkgate(30) == 0x878 && cru_clkgate(27) == 0x86C && cru_clkgate(28) == 0x870 && cru_clkgate(29) == 0x874);

// RknnNpu.md 4.3: the soft reset register and the bits of srst_a and srst_h per core.
struct ResetInfo {
  uint16_t offset;
  uint8_t bit_a, bit_h;
};
constexpr ResetInfo kResetInfo[Rk3588NpuPower::kCores] = {{cru_softrst(30), 6, 8}, {cru_softrst(27), 0, 2}, {cru_softrst(28), 0, 2}};
static_assert(cru_softrst(30) == 0xA78 && cru_softrst(27) == 0xA6C && cru_softrst(28) == 0xA70);

// RknnNpu.md 4.4: bit positions per domain (kNone: the domain has no such bit), its parent, the gates held around its power sequence and its QoS blocks.
struct DomainInfo {
  uint8_t power_bit, request_bit, memory_bit, repair_bit;
  Domain parent;
  Gate clocks[4];
  uint8_t clock_count;
  uint8_t qos[3];
  uint8_t qos_count;
};
constexpr DomainInfo kDomainInfo[] = {
    {1, kNone, kNone, kNone, Domain::Count, {}, 0, {}, 0},                                                                             // NPU
    {3, 1, 11, 2, Domain::Npu, {Gate::HclkNpuRoot, Gate::PclkNpuRoot, Gate::ClkNpuDsu0, Gate::HclkNpuCm0Root}, 4, {2, 3, 4}, 3},     // NPUTOP
    {4, 2, 12, 3, Domain::NpuTop, {Gate::HclkNpuRoot, Gate::PclkNpuRoot, Gate::ClkNpuDsu0}, 3, {0}, 1},                              // NPU1
    {5, 3, 13, 4, Domain::NpuTop, {Gate::HclkNpuRoot, Gate::PclkNpuRoot, Gate::ClkNpuDsu0}, 3, {1}, 1},                              // NPU2
};
static_assert(sizeof(kDomainInfo) / sizeof(kDomainInfo[0]) == static_cast<uint32_t>(Domain::Count));
const DomainInfo& info(Domain d) { return ArrayView<const DomainInfo>(kDomainInfo)[static_cast<uint32_t>(d)]; }

constexpr Domain kCoreDomain[Rk3588NpuPower::kCores] = {Domain::NpuTop, Domain::Npu1, Domain::Npu2};

constexpr Rk3588NpuPower::Range kRanges[] = {
    {"cru", kCruBase, kCruBytes},          {"pmu", kPmuBase, kPmuBytes},          {"qos-npu1", kQosBase[0], kQosBytes},      {"qos-npu2", kQosBase[1], kQosBytes},
    {"qos-npu0-write", kQosBase[2], kQosBytes}, {"qos-npu0-read", kQosBase[3], kQosBytes}, {"qos-npu-mcu", kQosBase[4], kQosBytes},
};

enum class ClockName : uint8_t { Aclk, Hclk, Npu, Pclk, Unknown };
ClockName clock_name(StringView name) {
  if (name.equals("aclk")) return ClockName::Aclk;
  if (name.equals("hclk")) return ClockName::Hclk;
  if (name.equals("npu")) return ClockName::Npu;
  if (name.equals("pclk")) return ClockName::Pclk;
  return ClockName::Unknown;
}
// The gates a clock name stands for on a core, parent first; 0 for none.
uint32_t clock_gates(ClockName clock, uint32_t core, Gate out[2]) {
  switch (clock) {
    case ClockName::Aclk:
      out[0] = Gate::ClkNpuDsu0;
      out[1] = static_cast<Gate>(static_cast<uint32_t>(Gate::AclkNpu0) + 2 * core);
      return 2;
    case ClockName::Hclk:
      out[0] = Gate::HclkNpuRoot;
      out[1] = static_cast<Gate>(static_cast<uint32_t>(Gate::HclkNpu0) + 2 * core);
      return 2;
    case ClockName::Pclk:
      out[0] = Gate::PclkNpuRoot;
      return 1;
    default:
      return 0;
  }
}
bool core_of(const PlatformDevice& device, uint32_t* core) {
  *core = device.compatible_index;
  return device.compatible_index < Rk3588NpuPower::kCores;
}
constexpr uint16_t bit16(uint8_t bit) { return static_cast<uint16_t>(1u << bit); }

}  // namespace

ArrayView<const Rk3588NpuPower::Range> Rk3588NpuPower::ranges() { return ArrayView<const Range>(kRanges); }

Rk3588NpuPower::Rk3588NpuPower(const Registers& registers, driver::ITimeSource& time, driver::IFirmwareCall* firmware, driver::IResourceControl* upstream)
    : registers_(registers), time_(time), firmware_(firmware), upstream_(upstream) {}

// --- Gates

void Rk3588NpuPower::gate_hold(Gate gate) {
  const uint32_t index = static_cast<uint32_t>(gate);
  const GateInfo g = ArrayView<const GateInfo>(kGateInfo)[index];
  if (gate_holders_[index]++ == 0) registers_.cru.write_masked16(g.offset, bit16(g.bit), 0);   // 0 = running
}

bool Rk3588NpuPower::gate_drop(Gate gate) {
  const uint32_t index = static_cast<uint32_t>(gate);
  const GateInfo g = ArrayView<const GateInfo>(kGateInfo)[index];
  if (gate_holders_[index] == 0) [[unlikely]] return false;
  if (--gate_holders_[index] == 0) registers_.cru.write_masked16(g.offset, bit16(g.bit), bit16(g.bit));
  return true;
}

void Rk3588NpuPower::domain_clocks(Domain domain, bool on) {
  const DomainInfo& d = info(domain);
  for (uint32_t i = 0; i < d.clock_count; ++i) {
    if (on) gate_hold(d.clocks[i]);
    else (void)gate_drop(d.clocks[i]);   // (held by the matching domain_clocks(domain, true))
  }
}

driver::ResourceStatus Rk3588NpuPower::clock_enable(const PlatformDevice& device, StringView name) {
  uint32_t core = 0;
  const ClockName clock = clock_name(name);
  if (!core_of(device, &core) || clock == ClockName::Unknown) [[unlikely]] return ResourceStatus::NotFound;
  if (clock == ClockName::Npu) return ResourceStatus::Unsupported;   // the firmware's (SCMI): left as it is
  Gate gates[2];
  const uint32_t count = clock_gates(clock, core, gates);
  kernel::ScopedMutex guard(mutex_);
  for (uint32_t i = 0; i < count; ++i) gate_hold(gates[i]);
  return ResourceStatus::Ok;
}

driver::ResourceStatus Rk3588NpuPower::clock_disable(const PlatformDevice& device, StringView name) {
  uint32_t core = 0;
  const ClockName clock = clock_name(name);
  if (!core_of(device, &core) || clock == ClockName::Unknown) [[unlikely]] return ResourceStatus::NotFound;
  if (clock == ClockName::Npu) return ResourceStatus::Unsupported;
  Gate gates[2];
  const uint32_t count = clock_gates(clock, core, gates);
  kernel::ScopedMutex guard(mutex_);
  // Nothing is changed unless every gate of the name is held (an unbalanced disable must not take a parent away from another core).
  for (uint32_t i = 0; i < count; ++i)
    if (gate_holders_[static_cast<uint32_t>(gates[i])] == 0) [[unlikely]] return ResourceStatus::Failed;
  for (uint32_t i = count; i-- > 0;) (void)gate_drop(gates[i]);   // the core's gate, then its parent
  return ResourceStatus::Ok;
}

driver::ResourceStatus Rk3588NpuPower::clock_set_rate(const PlatformDevice& device, StringView name, uint64_t) {
  uint32_t core = 0;
  if (!core_of(device, &core) || clock_name(name) == ClockName::Unknown) [[unlikely]] return ResourceStatus::NotFound;
  return ResourceStatus::Unsupported;   // no driver changes these rates, and the PLL rates behind them are not known here
}

uint64_t Rk3588NpuPower::clock_rate(const PlatformDevice& device, StringView name) {
  uint32_t core = 0;
  if (!core_of(device, &core)) [[unlikely]] return 0;
  // The root muxes: value n selects the n-th rate of the list (RknnNpu.md 4.2).
  static constexpr uint32_t kHclkRootHz[4] = {200'000'000, 100'000'000, 50'000'000, 24'000'000};
  static constexpr uint32_t kPclkRootHz[4] = {100'000'000, 50'000'000, 24'000'000, 0};   // (value 3 is not a listed parent)
  const ClockName clock = clock_name(name);
  kernel::ScopedMutex guard(mutex_);
  if (clock == ClockName::Hclk) return kHclkRootHz[registers_.cru.read32(cru_clksel(73)) & 3u];
  if (clock == ClockName::Pclk) return kPclkRootHz[(registers_.cru.read32(cru_clksel(74)) >> 1) & 3u];
  return 0;
}

// --- Resets

driver::ResourceStatus Rk3588NpuPower::reset_assert(const PlatformDevice& device, StringView name) {
  uint32_t core = 0;
  const bool a = name.equals("srst_a"), h = name.equals("srst_h");
  if (!core_of(device, &core) || !(a | h)) [[unlikely]] return ResourceStatus::NotFound;
  const ResetInfo r = ArrayView<const ResetInfo>(kResetInfo)[core];
  const uint16_t bit = bit16(a ? r.bit_a : r.bit_h);
  kernel::ScopedMutex guard(mutex_);
  registers_.cru.write_masked16(r.offset, bit, bit);
  return ResourceStatus::Ok;
}

driver::ResourceStatus Rk3588NpuPower::reset_release(const PlatformDevice& device, StringView name) {
  uint32_t core = 0;
  const bool a = name.equals("srst_a"), h = name.equals("srst_h");
  if (!core_of(device, &core) || !(a | h)) [[unlikely]] return ResourceStatus::NotFound;
  const ResetInfo r = ArrayView<const ResetInfo>(kResetInfo)[core];
  const uint16_t bit = bit16(a ? r.bit_a : r.bit_h);
  kernel::ScopedMutex guard(mutex_);
  registers_.cru.write_masked16(r.offset, bit, 0);
  return ResourceStatus::Ok;
}

// --- Supplies, bandwidth, operating point

driver::ResourceStatus Rk3588NpuPower::supply_enable(const PlatformDevice& device, StringView name) {
  return upstream_ ? upstream_->supply_enable(device, name) : ResourceStatus::Unsupported;
}
driver::ResourceStatus Rk3588NpuPower::supply_disable(const PlatformDevice& device, StringView name) {
  return upstream_ ? upstream_->supply_disable(device, name) : ResourceStatus::Unsupported;
}
driver::ResourceStatus Rk3588NpuPower::supply_set_voltage(const PlatformDevice& device, StringView name, uint32_t min_microvolts, uint32_t max_microvolts) {
  return upstream_ ? upstream_->supply_set_voltage(device, name, min_microvolts, max_microvolts) : ResourceStatus::Unsupported;
}
driver::ResourceStatus Rk3588NpuPower::set_bandwidth(const PlatformDevice&, StringView, uint32_t, uint32_t) { return ResourceStatus::Unsupported; }
driver::ResourceStatus Rk3588NpuPower::set_operating_point(const PlatformDevice&, uint64_t, uint32_t) { return ResourceStatus::Unsupported; }

// --- Power domains

bool Rk3588NpuPower::poll_pmu(uint32_t offset, uint32_t mask, uint32_t expected) {
  if (registers_.pmu.poll32(offset, mask, expected, time_, kPollLimitUs, kPollIntervalUs)) return true;
  __atomic_fetch_add(&timeouts_, 1u, __ATOMIC_RELAXED);
  return false;
}

bool Rk3588NpuPower::is_on(Domain domain) {
  const DomainInfo& d = info(domain);
  // NPUTOP, NPU1, NPU2: the repair status bit is 1 when on. NPU has none: its bit in the status register is 1 when off.
  if (d.repair_bit != kNone) return (registers_.pmu.read32(kPmuRepairStatus) >> d.repair_bit) & 1u;
  return ((registers_.pmu.read32(kPmuStatus) >> d.power_bit) & 1u) == 0;
}

bool Rk3588NpuPower::poll_state(Domain domain, bool on) {
  if (driver::IRegisterSpace::poll(time_, kPollLimitUs, kPollIntervalUs, [&] { return is_on(domain) == on; })) return true;
  __atomic_fetch_add(&timeouts_, 1u, __ATOMIC_RELAXED);
  return false;
}

bool Rk3588NpuPower::domain_is_on(Domain domain) {
  if (domain >= Domain::Count) [[unlikely]] return false;
  kernel::ScopedMutex guard(mutex_);
  return is_on(domain);
}

void Rk3588NpuPower::tell_firmware(Domain domain, bool on) {
  if (!firmware_ || !firmware_->available()) return;   // no conduit on this platform: the PMU write alone switches the domain
  // The answer is not acted on: the PMU has already switched, and the firmware only keeps its own record of the domain.
  (void)firmware_->call(kSipSuspendMode, kSipPdConfig, kPmuPower, uint64_t{1} << info(domain).power_bit, on ? 1 : 0);
}

bool Rk3588NpuPower::idle_request(Domain domain, bool idle) {
  const DomainInfo& d = info(domain);
  if (d.request_bit == kNone) return true;
  const uint32_t bit = 1u << d.request_bit;
  registers_.pmu.write_masked16(kPmuIdleRequest, bit16(d.request_bit), idle ? bit16(d.request_bit) : 0);
  const uint32_t expected = idle ? bit : 0;
  return poll_pmu(kPmuIdleAcknowledge, bit, expected) && poll_pmu(kPmuIdleStatus, bit, expected);
}

void Rk3588NpuPower::save_qos(Domain domain) {
  const DomainInfo& d = info(domain);
  for (uint32_t i = 0; i < d.qos_count; ++i) {
    const uint32_t block = d.qos[i];
    driver::IRegisterSpace* qos = registers_.qos[block];
    if (!qos) continue;
    for (uint32_t r = 0; r < kQosRegisters; ++r) qos_saved_[block][r] = qos->read32(kQosRegisterOffsets[r]);
    qos_valid_[block] = true;
  }
}

void Rk3588NpuPower::restore_qos(Domain domain) {
  const DomainInfo& d = info(domain);
  for (uint32_t i = 0; i < d.qos_count; ++i) {
    const uint32_t block = d.qos[i];
    driver::IRegisterSpace* qos = registers_.qos[block];
    if (!qos || !qos_valid_[block]) continue;   // never saved (the first power-on): the reset values stand
    for (uint32_t r = 0; r < kQosRegisters; ++r) qos->write32(kQosRegisterOffsets[r], qos_saved_[block][r]);
  }
}

// RknnNpu.md 4.4, power-on steps 1 to 10 for one domain whose parent is on.
driver::ResourceStatus Rk3588NpuPower::domain_on(Domain domain, const PlatformDevice& device) {
  const DomainInfo& d = info(domain);
  const uint16_t power = bit16(d.power_bit);
  // 1. The rail (NPU domain only). Taken whether or not the domain already reads on, so that the disable after the last power-off has its match.
  if (domain == Domain::Npu && !supply_held_) {
    const ResourceStatus rail = upstream_ ? upstream_->supply_enable(device, "domain") : ResourceStatus::Unsupported;
    if (rail == ResourceStatus::Ok) {
      supply_held_ = true;
      supply_device_ = &device;
    } else if (rail == ResourceStatus::Unsupported || rail == ResourceStatus::NotFound) {
      __atomic_store_n(&rail_assumed_, true, __ATOMIC_RELAXED);
    } else [[unlikely]] {
      return rail;
    }
  }
  if (is_on(domain)) return ResourceStatus::Ok;   // left on by the firmware, or by a power-off that did not complete
  // 2.
  domain_clocks(domain, true);
  // 3.
  const bool memory_was_on = d.memory_bit != kNone && ((registers_.pmu.read32(kPmuMemoryStatus) >> d.memory_bit) & 1u) == 0;
  // 4. (0 = on)
  registers_.pmu.write_masked16(kPmuPower, power, 0);
  bool ok = true;
  // 5. The memory was on although the domain was off: cycle it (the memory power register uses the power bit's position, and so does the chain status).
  if (memory_was_on) {
    const uint32_t memory = 1u << d.memory_bit;
    ok = poll_pmu(kPmuChainStatus, power, power);
    if (ok) {
      time_.delay_us(kMemoryChainSettleUs);
      registers_.pmu.write_masked16(kPmuMemoryPower, power, power);
      ok = poll_pmu(kPmuMemoryStatus, memory, memory);
    }
    if (ok) {
      registers_.pmu.write_masked16(kPmuMemoryPower, power, 0);
      ok = poll_pmu(kPmuMemoryStatus, memory, 0);
    }
  }
  // 6.
  if (ok) ok = poll_state(domain, true);
  if (!ok) [[unlikely]] {
    // Back to off, as it was: the power bit, the clocks of step 2, the rail.
    registers_.pmu.write_masked16(kPmuPower, power, power);
    domain_clocks(domain, false);
    if (domain == Domain::Npu && supply_held_) {
      (void)upstream_->supply_disable(*supply_device_, "domain");
      supply_held_ = false;
    }
    return ResourceStatus::Timeout;
  }
  // 7.
  tell_firmware(domain, true);
  // 8. Let the bus out of idle. If it does not come, the domain is idled and switched off again.
  if (!idle_request(domain, false)) [[unlikely]] {
    (void)idle_request(domain, true);
    registers_.pmu.write_masked16(kPmuPower, power, power);
    (void)poll_state(domain, false);
    tell_firmware(domain, false);
    domain_clocks(domain, false);
    if (domain == Domain::Npu && supply_held_) {
      (void)upstream_->supply_disable(*supply_device_, "domain");
      supply_held_ = false;
    }
    return ResourceStatus::Timeout;
  }
  // 9., 10.
  restore_qos(domain);
  domain_clocks(domain, false);
  return ResourceStatus::Ok;
}

// The mirror, for a domain whose children are off.
driver::ResourceStatus Rk3588NpuPower::domain_off(Domain domain) {
  const DomainInfo& d = info(domain);
  const uint16_t power = bit16(d.power_bit);
  if (is_on(domain)) {
    domain_clocks(domain, true);
    save_qos(domain);
    bool ok = idle_request(domain, true);
    if (ok) {
      registers_.pmu.write_masked16(kPmuPower, power, power);   // 1 = off
      ok = poll_state(domain, false);
      if (!ok) registers_.pmu.write_masked16(kPmuPower, power, 0);   // it stays on: say so in the register too
    }
    if (!ok) [[unlikely]] {
      (void)idle_request(domain, false);   // usable again for whoever powers it on next (it will read on and be taken as it is)
      domain_clocks(domain, false);
      return ResourceStatus::Timeout;
    }
    tell_firmware(domain, false);
    domain_clocks(domain, false);
  }
  if (domain == Domain::Npu && supply_held_) {
    supply_held_ = false;
    const ResourceStatus rail = upstream_->supply_disable(*supply_device_, "domain");   // the device it was enabled for
    if (rail != ResourceStatus::Ok) [[unlikely]] return rail;
  }
  return ResourceStatus::Ok;
}

driver::ResourceStatus Rk3588NpuPower::power_on(const PlatformDevice& device, StringView name) {
  uint32_t core = 0;
  if (!core_of(device, &core) || !name.empty()) [[unlikely]] return ResourceStatus::NotFound;
  // Root first: NPU, NPUTOP, then the core's own (core 0's own is NPUTOP).
  Domain chain[3] = {Domain::Npu, Domain::NpuTop, kCoreDomain[core]};
  const uint32_t length = core == 0 ? 2 : 3;
  kernel::ScopedMutex guard(mutex_);
  for (uint32_t i = 0; i < length; ++i) {
    const uint32_t index = static_cast<uint32_t>(chain[i]);
    ResourceStatus status = ResourceStatus::Ok;
    if (domain_holders_[index] == 0) status = domain_on(chain[i], device);
    if (status != ResourceStatus::Ok) [[unlikely]] {
      // Give back what this call took, leaf first; what nobody else holds goes off again (best effort: the error reported is the first one).
      for (uint32_t j = i; j-- > 0;) {
        const uint32_t held = static_cast<uint32_t>(chain[j]);
        if (--domain_holders_[held] == 0) (void)domain_off(chain[j]);
      }
      return status;
    }
    ++domain_holders_[index];
  }
  ++core_holds_[core];
  return ResourceStatus::Ok;
}

driver::ResourceStatus Rk3588NpuPower::power_off(const PlatformDevice& device, StringView name) {
  uint32_t core = 0;
  if (!core_of(device, &core) || !name.empty()) [[unlikely]] return ResourceStatus::NotFound;
  Domain chain[3] = {Domain::Npu, Domain::NpuTop, kCoreDomain[core]};
  const uint32_t length = core == 0 ? 2 : 3;
  kernel::ScopedMutex guard(mutex_);
  if (core_holds_[core] == 0) [[unlikely]] return ResourceStatus::Failed;
  --core_holds_[core];
  ResourceStatus result = ResourceStatus::Ok;
  bool physical = true;   // false once a domain stayed on: everything above it stays on too
  for (uint32_t i = length; i-- > 0;) {
    const Domain domain = chain[i];
    if (--domain_holders_[static_cast<uint32_t>(domain)] != 0 || !physical) continue;   // still used (and so are its parents), or something below it stayed on
    // A child that reads on (the firmware's, or one that would not go off earlier) keeps its parent on.
    bool child_on = false;
    for (uint32_t c = 0; c < kDomains; ++c) {
      const Domain child = static_cast<Domain>(c);
      if (info(child).parent == domain) child_on |= is_on(child);
    }
    if (child_on) {
      physical = false;
      continue;
    }
    result = domain_off(domain);
    physical = result == ResourceStatus::Ok;
  }
  // (the holders of the domains above a failure were given up in the loop; they stay on physically)
  return result;
}

uint32_t Rk3588NpuPower::domain_holders(Domain domain) const {
  if (domain >= Domain::Count) [[unlikely]] return 0;
  kernel::ScopedMutex guard(mutex_);
  return domain_holders_[static_cast<uint32_t>(domain)];
}

uint32_t Rk3588NpuPower::gate_holders(Gate gate) const {
  if (gate >= Gate::Count) [[unlikely]] return 0;
  kernel::ScopedMutex guard(mutex_);
  return gate_holders_[static_cast<uint32_t>(gate)];
}

}  // namespace hardware::rknn
