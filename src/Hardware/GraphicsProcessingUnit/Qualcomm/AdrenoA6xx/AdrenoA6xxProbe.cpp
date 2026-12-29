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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA6xx/AdrenoA6xxProbe.hpp"

namespace hardware::adreno_a6xx {

namespace {

constexpr StringView kRegisterRegion = "kgsl_3d0_reg_memory";

// Section 4.1: the register region by name; a tree without reg-names has it first.
const driver::PlatformRange* region(const driver::PlatformDevice& node, StringView name, bool first_if_unnamed) {
  const driver::PlatformRange* range = node.range(name);
  if (!range && first_if_unnamed && node.range_count > 0 && node.ranges[0].name.empty()) range = &node.ranges[0];
  return range;
}

// The bytes [start, start + length) of a string property as text. A device tree string is bytes of chars; reading the same bytes through a char
// pointer is always allowed (char may alias anything), and the view stays inside `bytes`.
StringView text_of(ConstByteView bytes, uint64_t start, uint64_t length) { return StringView(reinterpret_cast<const char*>(bytes.data()) + start, length); }

}  // namespace

const char* probe_error_name(ProbeError error) {
  switch (error) {
    case ProbeError::None: return "none";
    case ProbeError::NoChipId: return "no chip id in the device tree";
    case ProbeError::UnknownChip: return "not an A6xx chip of the catalog";
    case ProbeError::NoRegisters: return "no GPU register region";
    case ProbeError::NoInterrupt: return "no interrupt";
    case ProbeError::NoGmuNode: return "no qcom,gmu node";
    case ProbeError::BadGmuNode: return "the qcom,gmu node does not fit the chip";
    case ProbeError::NoUbwcConfig: return "no UBWC configuration for this SoC";
  }
  return "unknown";
}

uint32_t machine_compatibles(const driver::IPlatformBus& bus, StringView (&out)[driver::PlatformDevice::kMaxCompatibles]) {
  for (uint32_t i = 0, count = bus.device_count(); i < count; ++i) {
    const driver::PlatformDevice* d = bus.device(i);
    if (!d || !d->name.empty() || d->compatible_count == 0) continue;
    uint32_t n = 0;
    for (; n < d->compatible_count && n < driver::PlatformDevice::kMaxCompatibles; ++n) out[n] = d->compatible[n].view();
    return n;
  }
  return 0;
}

bool node_chip_id(const driver::IPlatformBus& bus, const driver::PlatformDevice& gpu, uint32_t* chip_id) {
  for (uint32_t i = 0; i < gpu.compatible_count; ++i) {
    uint32_t id = 0;
    if (adreno_gmu::chip_id_from_compatible(gpu.compatible[i].view(), &id) && id != 0) {
      *chip_id = id;
      return true;
    }
  }
  ConstByteView property;
  uint32_t id = 0;
  if (!bus.property(gpu, "qcom,chipid", &property) || !adreno_gmu::chip_id_from_property(property, &id) || id == 0) [[unlikely]] return false;
  *chip_id = id;
  return true;
}

bool node_chip(const driver::IPlatformBus& bus, const driver::PlatformDevice& gpu, uint32_t chip_id, ChipInfo* out) {
  StringView machine[driver::PlatformDevice::kMaxCompatibles];
  const uint32_t machine_count = machine_compatibles(bus, machine);
  // The GPU node's own compatibles: KGSL matches the A662 by `qcom,adreno-gpu-a662` (AdrenoA6xx.Kgsl.md section 1).
  StringView node[driver::PlatformDevice::kMaxCompatibles];
  uint32_t node_count = 0;
  for (; node_count < gpu.compatible_count && node_count < driver::PlatformDevice::kMaxCompatibles; ++node_count)
    node[node_count] = gpu.compatible[node_count].view();
  return find_chip(chip_id, ArrayView<const StringView>(machine, machine_count), out, ArrayView<const StringView>(node, node_count));
}

bool parse_phandle(ConstByteView property, uint32_t* phandle) {
  if (property.size() != 4) [[unlikely]] return false;
  const uint32_t value = (uint32_t{property[0]} << 24) | (uint32_t{property[1]} << 16) | (uint32_t{property[2]} << 8) | property[3];
  // 0 and 0xffffffff are not phandles (the device tree specification reserves them).
  if (value == 0 || value == 0xffffffffu) [[unlikely]] return false;
  *phandle = value;
  return true;
}

bool string_list_has(ConstByteView property, StringView wanted) {
  uint64_t start = 0;
  for (uint64_t i = 0; i < property.size(); ++i) {
    if (property[i] != 0) continue;
    if (text_of(property, start, i - start).equals(wanted)) return true;
    start = i + 1;
  }
  return false;
}

adreno_gmu::PowerControl driven_power(const GpuDescription& description) {
  const bool linux_rgmu = description.power == adreno_gmu::PowerControl::Rgmu && !description.kgsl_rgmu;
  return linux_rgmu ? adreno_gmu::PowerControl::Wrapper : description.power;
}

ProbeError describe_gpu(const driver::IPlatformBus& bus, const driver::PlatformDevice& gpu, GpuDescription* out, uint8_t smem_hbb) {
  GpuDescription d;
  // 1.1: the chip id and the machine.
  if (!node_chip_id(bus, gpu, &d.chip_id)) [[unlikely]] return ProbeError::NoChipId;
  StringView machine[driver::PlatformDevice::kMaxCompatibles];
  const uint32_t machine_count = machine_compatibles(bus, machine);
  const ArrayView<const StringView> machine_view(machine, machine_count);
  if (!node_chip(bus, gpu, d.chip_id, &d.chip)) return ProbeError::UnknownChip;
  // 4.1 / 4.2: regions and the interrupt.
  d.registers = region(gpu, kRegisterRegion, true);
  if (!d.registers || d.registers->bytes < kGpuRegionMinBytes) [[unlikely]] return ProbeError::NoRegisters;
  d.cx_mem = gpu.range("cx_mem");
  d.cx_dbgc = gpu.range("cx_dbgc");
  d.interrupt = gpu.interrupt_count > 0 ? &gpu.interrupts[0] : nullptr;
  if (!d.interrupt) [[unlikely]] return ProbeError::NoInterrupt;
  // 4.2: the GMU node, and with it the power control (a wrapper node makes the A619 a "holi").
  ConstByteView property;
  uint32_t phandle = 0;
  if (!bus.property(gpu, "qcom,gmu", &property) || !parse_phandle(property, &phandle)) [[unlikely]] return ProbeError::NoGmuNode;
  d.gmu = bus.by_phandle(phandle);
  if (!d.gmu || !d.gmu->enabled) [[unlikely]] return ProbeError::NoGmuNode;
  for (uint32_t i = 0; i < d.gmu->compatible_count && d.gmu_kind == adreno_gmu::GmuNodeKind::None; ++i)
    d.gmu_kind = adreno_gmu::gmu_node_kind(d.gmu->compatible[i].view());
  d.power = adreno_gmu::power_control(*d.chip.gmu, d.gmu_kind);
  const bool wrapper_chip = d.chip.gmu->power == adreno_gmu::PowerControl::Wrapper;
  const bool fits = d.gmu_kind == adreno_gmu::GmuNodeKind::Wrapper ? (wrapper_chip || d.chip.entry->chip == Chip::A619)
                    : d.gmu_kind == adreno_gmu::GmuNodeKind::Rgmu  ? d.chip.gmu->power == adreno_gmu::PowerControl::Rgmu
                    : d.gmu_kind == adreno_gmu::GmuNodeKind::Gmu   ? !wrapper_chip && d.chip.gmu->power != adreno_gmu::PowerControl::Rgmu
                                                                   : false;
  if (!fits || d.gmu->range_count == 0) [[unlikely]] return ProbeError::BadGmuNode;
  d.holi = d.chip.entry->chip == Chip::A619 && d.power == adreno_gmu::PowerControl::Wrapper;
  d.kgsl_rgmu = d.gmu_kind == adreno_gmu::GmuNodeKind::Rgmu && d.gmu->is_compatible(kKgslRgmuCompatible);
  // 4.2: the SMMU, and the speed-bin cell.
  const driver::PlatformReference* iommu = gpu.reference(driver::PlatformReferenceKind::Iommu, StringView());
  const driver::PlatformDevice* smmu = iommu ? bus.by_phandle(iommu->provider) : nullptr;
  d.mmu500 = smmu && smmu->is_compatible(kMmu500Compatible);
  d.has_speed_bin_cell = bus.property(gpu, "nvmem-cell-names", &property) && string_list_has(property, "speed_bin");
  // 7.5: the SoC's UBWC row.
  const Optional<UbwcConfig> ubwc = ubwc_for_machine(machine_view, smem_hbb);
  if (!ubwc) [[unlikely]] return ProbeError::NoUbwcConfig;
  d.ubwc = *ubwc;
  *out = d;
  return ProbeError::None;
}

}  // namespace hardware::adreno_a6xx
