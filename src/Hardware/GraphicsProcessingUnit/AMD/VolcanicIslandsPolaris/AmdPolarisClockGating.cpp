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
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisClockGating.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisSdma.hpp"

namespace hardware::amd_polaris {
namespace {

template <class... Gates>
constexpr uint32_t bits(Gates... gates) {
  return (0u | ... | system_gate_bit(gates));
}

// The nine MC registers of 15.4; every one has ENABLE at bit 18 and MEM_LS_ENABLE at bit 19 (KernelRegisters companion).
constexpr uint32_t kMcGatingRegisters[] = {reg::kMcHubMiscHubCg, reg::kMcHubMiscSipCg, reg::kMcHubMiscVmCg,  reg::kMcXpbClkGat,
                                           reg::kAtcMiscCg,      reg::kMcCitfMiscWrCg, reg::kMcCitfMiscRdCg, reg::kMcCitfMiscVmCg,
                                           reg::kVmL2Cg};
static_assert(reg::kMcHubMiscHubCg_Enable.shift == 18 && reg::kMcXpbClkGat_Enable.shift == 18 && reg::kVmL2Cg_Enable.shift == 18 &&
              reg::kAtcMiscCg_MemLsEnable.shift == 19 && reg::kMcCitfMiscVmCg_MemLsEnable.shift == 19);
constexpr uint32_t kMcEnable = reg::kMcHubMiscHubCg_Enable.mask();
constexpr uint32_t kMcLightSleep = reg::kMcHubMiscHubCg_MemLsEnable.mask();

// SDMA0_CLK_CTRL SOFT_OVERRIDE0..7: bits 31:24.
constexpr uint32_t kSdmaSoftOverrides = 0xFF000000u;
static_assert(reg::kSdma0ClkCtrl_SoftOverride7.shift == 24 && reg::kSdma0ClkCtrl_SoftOverride0.shift == 31);

uint32_t with(uint32_t value, uint32_t mask, bool set) { return set ? (value | mask) : (value & ~mask); }

void write_if_changed(AmdPolarisAccess& access, uint32_t index, uint32_t mask, bool set) {
  const uint32_t old = access.read(index), value = with(old, mask, set);
  if (value != old) access.write(index, value);
}

void indirect_if_changed(AmdPolarisAccess& access, IndirectSpace space, uint32_t address, uint32_t mask, bool set) {
  const uint32_t old = access.indirect_read(space, address), value = with(old, mask, set);
  if (value != old) access.indirect_write(space, address, value);
}

}  // namespace

const char* system_gate_name(SystemGate gate) {
  switch (gate) {
    case SystemGate::BifLs: return "BIF LS";
    case SystemGate::HdpMgcg: return "HDP MGCG";
    case SystemGate::HdpLs: return "HDP LS";
    case SystemGate::RomMgcg: return "ROM MGCG";
    case SystemGate::DrmLs: return "DRM LS";
    case SystemGate::McMgcg: return "MC MGCG";
    case SystemGate::McLs: return "MC LS";
    case SystemGate::SdmaMgcg: return "SDMA MGCG";
    case SystemGate::SdmaLs: return "SDMA LS";
    case SystemGate::Count: break;
  }
  return "?";
}

uint32_t direct_system_gates(Chip chip) {
  using G = SystemGate;
  switch (chip) {
    case Chip::Fiji: return bits(G::BifLs, G::HdpMgcg, G::HdpLs, G::RomMgcg, G::McMgcg, G::McLs, G::SdmaMgcg, G::SdmaLs);
    case Chip::Carrizo: case Chip::Stoney: return bits(G::BifLs, G::HdpMgcg, G::HdpLs, G::DrmLs, G::SdmaMgcg, G::SdmaLs);
    default: return 0;
  }
}

uint32_t default_system_gates(Chip chip) {
  using G = SystemGate;
  switch (chip) {
    case Chip::Fiji: return direct_system_gates(chip);
    case Chip::Carrizo: case Chip::Stoney: return bits(G::BifLs, G::HdpMgcg, G::HdpLs, G::SdmaMgcg, G::SdmaLs);
    default: return 0;
  }
}

uint32_t set_system_gating(AmdPolarisAccess& access, uint32_t gates, bool gate) {
  const uint32_t handled = gates & direct_system_gates(access.info().chip);
  const auto has = [handled](SystemGate g) { return (handled & system_gate_bit(g)) != 0; };
  if (has(SystemGate::BifLs)) {
    indirect_if_changed(access, IndirectSpace::Pcie, reg::kPcieCntl2,
                        reg::kPcieCntl2_SlvMemLsEn.mask() | reg::kPcieCntl2_MstMemLsEn.mask() | reg::kPcieCntl2_ReplayMemLsEn.mask(), gate);
  }
  // HDP clock gating: CLOCK_GATING_DIS = 0 gates.
  if (has(SystemGate::HdpMgcg)) write_if_changed(access, reg::kHdpHostPathCntl, reg::kHdpHostPathCntl_ClockGatingDis.mask(), !gate);
  if (has(SystemGate::HdpLs)) write_if_changed(access, reg::kHdpMemPowerLs, reg::kHdpMemPowerLs_LsEnable.mask(), gate);
  // ROM clock gating: the two soft overrides cleared gate.
  if (has(SystemGate::RomMgcg)) {
    indirect_if_changed(access, IndirectSpace::Smc, reg::kCgttRomClkCtrl0,
                        reg::kCgttRomClkCtrl0_SoftOverride0.mask() | reg::kCgttRomClkCtrl0_SoftOverride1.mask(), !gate);
  }
  if (has(SystemGate::DrmLs)) write_if_changed(access, kDrmLightSleep, 1u, gate);
  if (has(SystemGate::McMgcg) || has(SystemGate::McLs)) {
    const uint32_t mask = (has(SystemGate::McMgcg) ? kMcEnable : 0u) | (has(SystemGate::McLs) ? kMcLightSleep : 0u);
    for (const uint32_t index : kMcGatingRegisters) write_if_changed(access, index, mask, gate);
  }
  for (uint32_t engine = 0; engine < access.info().sdma_engines; ++engine) {
    // SDMA clock gating: the eight soft overrides cleared gate. Light sleep: MEM_POWER_OVERRIDE set enables it.
    if (has(SystemGate::SdmaMgcg)) write_if_changed(access, sdma_register(engine, reg::kSdma0ClkCtrl), kSdmaSoftOverrides, !gate);
    if (has(SystemGate::SdmaLs)) {
      write_if_changed(access, sdma_register(engine, reg::kSdma0PowerCntl), reg::kSdma0PowerCntl_MemPowerOverride.mask(), gate);
    }
  }
  return handled;
}

}  // namespace hardware::amd_polaris
