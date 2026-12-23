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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA7xx/AdrenoA7xxBoard.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoCommandStream/AdrenoCsSmmu.hpp"

namespace hardware::adreno_a7xx {

namespace {

using driver::FdtNode;
using driver::FdtReader;
using driver::PlatformDevice;
using driver::PlatformReference;
using driver::PlatformReferenceKind;

// A property that, when present, must be exactly `cells` cells (or at least one cell when `cells` is 0: a list whose first entry is used).
// Absent: true with *present false. Wrong size: false.
[[nodiscard]] bool optional_cell(const FdtReader& tree, FdtNode node, StringView name, bool list, uint32_t* out, bool* present) {
  ConstByteView value;
  *present = tree.property(node, name, &value);
  if (!*present) return true;
  if (value.size() == 0 || (value.size() & 3) != 0 || (!list && value.size() != 4)) [[unlikely]] return false;
  return FdtReader::cell(value, 0, out);
}

// The one-cell phandle property `name`; 0 when absent, false when present with another size.
[[nodiscard]] bool phandle_property(const FdtReader& tree, FdtNode node, StringView name, uint32_t* out) {
  bool present = false;
  *out = 0;
  if (!optional_cell(tree, node, name, false, out, &present)) [[unlikely]] return false;
  return !present || *out != 0;
}

bool copy_range(const PlatformDevice& device, StringView name, driver::PlatformRange* out) {
  const driver::PlatformRange* range = device.range(name);
  if (!range || range->bytes == 0) return false;
  *out = *range;
  return true;
}

// The stream entries of `device`'s `iommus` (two cells each). False when an entry has another cell count.
[[nodiscard]] bool read_streams(const PlatformDevice& device, IommuStream* out, uint32_t capacity, uint32_t* count) {
  *count = 0;
  for (const PlatformReference& reference : device.reference_view()) {
    if (reference.kind != PlatformReferenceKind::Iommu) continue;
    if (reference.cell_count != 2) [[unlikely]] return false;
    if (*count == capacity) continue;   // more entries than the GPU uses (section 4.3: two)
    out[*count] = IommuStream{reference.provider, reference.cells[0], reference.cells[1]};
    ++*count;
  }
  return true;
}

// The device's node in `tree`, checked against its first compatible.
FdtNode node_of(const FdtReader& tree, const PlatformDevice& device) {
  const FdtNode node{device.node};
  if (device.node == 0 || device.compatible_count == 0) [[unlikely]] return FdtNode{};
  // An offset of another blob may fall anywhere: is_compatible reads through the bounds-checked reader and fails on a non-node offset.
  if (!tree.is_compatible(node, device.compatible[0].view())) [[unlikely]] return FdtNode{};
  return node;
}

[[nodiscard]] BoardError read_opps_of(const FdtReader& tree, FdtNode node, bool need_level, OppTable* out) {
  uint32_t phandle = 0;
  if (!phandle_property(tree, node, "operating-points-v2", &phandle) || phandle == 0) [[unlikely]] return BoardError::NoOppTable;
  const FdtNode table = tree.by_phandle(phandle);
  if (!table.valid()) [[unlikely]] return BoardError::NoOppTable;
  if (!read_opp_table(tree, table, need_level, out)) [[unlikely]] return BoardError::BadOpp;
  if (out->count == 0) [[unlikely]] return BoardError::NoOpps;
  return BoardError::None;
}

[[nodiscard]] BoardError read_zap(const FdtReader& tree, FdtNode gpu, ZapRegion* out) {
  *out = ZapRegion{};
  for (FdtNode child = tree.first_child(gpu); child.valid(); child = tree.next_sibling(child)) {
    const StringView name = tree.name(child);
    // "zap-shader", with or without a unit address.
    if (!(name.equals("zap-shader") || name.starts_with("zap-shader@"))) continue;
    out->has_child = true;
    ConstByteView value;
    if (tree.property(child, "firmware-name", &value)) {
      StringView text;
      if (FdtReader::string_count(value) != 1 || !FdtReader::string_at(value, 0, &text) || text.empty() ||
          text.size() > out->firmware_name.capacity()) [[unlikely]] {
        return BoardError::BadZapNode;
      }
      if (!out->firmware_name.assign(text)) [[unlikely]] return BoardError::BadZapNode;
    }
    uint32_t region = 0;
    if (!phandle_property(tree, child, "memory-region", &region)) [[unlikely]] return BoardError::BadZapNode;
    if (region != 0) {
      const FdtNode carve_out = tree.by_phandle(region);
      if (!carve_out.valid()) [[unlikely]] return BoardError::BadZapNode;
      out->has_memory_region = true;
      uint64_t base = 0, bytes = 0;
      if (tree.reg_count(carve_out) != 0) {
        if (!tree.reg(carve_out, 0, &base, &bytes) && !tree.reg_raw(carve_out, 0, &base, &bytes)) [[unlikely]] return BoardError::BadZapNode;
        if (bytes == 0 || bytes - 1 > ~uint64_t{0} - base) [[unlikely]] return BoardError::BadZapNode;
        out->base = base;
        out->bytes = bytes;
      }
    }
    return BoardError::None;
  }
  return BoardError::None;
}

[[nodiscard]] BoardError read_speed_bin(const FdtReader& tree, FdtNode gpu, FuseCell* out) {
  *out = FuseCell{};
  ConstByteView names, cells;
  const bool has_names = tree.property(gpu, "nvmem-cell-names", &names);
  const bool has_cells = tree.property(gpu, "nvmem-cells", &cells);
  if (!has_names && !has_cells) return BoardError::None;
  if (has_names != has_cells || (cells.size() & 3) != 0) [[unlikely]] return BoardError::BadSpeedBinCell;
  const uint32_t count = FdtReader::string_count(names);
  if (count == 0 || uint64_t{count} * 4 != cells.size()) [[unlikely]] return BoardError::BadSpeedBinCell;   // one phandle per name
  for (uint32_t i = 0; i < count; ++i) {
    StringView name;
    if (!FdtReader::string_at(names, i, &name)) [[unlikely]] return BoardError::BadSpeedBinCell;
    if (!name.equals("speed_bin")) continue;
    uint32_t phandle = 0;
    if (!FdtReader::cell(cells, i, &phandle)) [[unlikely]] return BoardError::BadSpeedBinCell;
    const FdtNode cell = tree.by_phandle(phandle);
    const FdtNode provider = cell.valid() ? tree.parent(cell) : FdtNode{};
    if (!provider.valid()) [[unlikely]] return BoardError::BadSpeedBinCell;
    uint64_t offset = 0, bytes = 0, base = 0, window = 0;
    if (!tree.reg_raw(cell, 0, &offset, &bytes) || !tree.reg(provider, 0, &base, &window)) [[unlikely]] return BoardError::BadSpeedBinCell;
    // The cell lies inside the QFPROM window and holds at most 32 bits.
    if (bytes == 0 || bytes > 4 || offset > window || bytes > window - offset) [[unlikely]] return BoardError::BadSpeedBinCell;
    uint32_t bit_offset = 0, bits = static_cast<uint32_t>(bytes * 8);
    ConstByteView bit_value;
    if (tree.property(cell, "bits", &bit_value)) {
      if (bit_value.size() != 8 || !FdtReader::cell(bit_value, 0, &bit_offset) || !FdtReader::cell(bit_value, 1, &bits)) [[unlikely]] {
        return BoardError::BadSpeedBinCell;
      }
      if (bits == 0 || bit_offset >= bytes * 8 || bits > bytes * 8 - bit_offset) [[unlikely]] return BoardError::BadSpeedBinCell;
    }
    out->present = true;
    out->physical = base + offset;
    out->bytes = static_cast<uint32_t>(bytes);
    out->bit_offset = static_cast<uint8_t>(bit_offset);
    out->bits = static_cast<uint8_t>(bits);
    return BoardError::None;
  }
  return BoardError::None;
}

}  // namespace

bool OppTable::has_acd() const {
  for (const adreno_gmu::OperatingPoint& p : view()) {
    if (p.acd_level != 0) return true;
  }
  return false;
}

const char* board_error_name(BoardError error) {
  static constexpr const char* kNames[] = {
      "ok", "no device tree", "node not in the device tree", "no kgsl_3d0_reg_memory window", "no cx_mem window", "no qcom,gmu phandle",
      "qcom,gmu names no device", "GMU node disabled", "GMU node of the wrong kind", "no gmu window", "no rscc window", "no gmu_pdc window",
      "no GPU interrupt", "no hfi interrupt", "no gmu interrupt", "no cx power domain", "no gx power domain", "no GMU clock",
      "no GPU SMMU stream", "no GMU SMMU stream", "no operating-points-v2 table", "malformed operating point", "no enabled operating point",
      "malformed zap-shader node", "malformed speed_bin cell"};
  static_assert(sizeof(kNames) / sizeof(kNames[0]) == static_cast<uint32_t>(BoardError::BadSpeedBinCell) + 1);
  const uint32_t index = static_cast<uint32_t>(error);
  return index < sizeof(kNames) / sizeof(kNames[0]) ? kNames[index] : "unknown";
}

bool read_opp_table(const FdtReader& tree, FdtNode table, bool need_level, OppTable* out) {
  *out = OppTable{};
  for (FdtNode child = tree.first_child(table); child.valid(); child = tree.next_sibling(child)) {
    if (!tree.enabled(child)) continue;
    ConstByteView value;
    if (!tree.property(child, "opp-hz", &value)) [[unlikely]] return false;
    adreno_gmu::OperatingPoint point;
    // `opp-hz` is one 64-bit value (/bits/ 64) or, in older trees, one 32-bit cell.
    if ((value.size() != 4 && value.size() != 8) || !FdtReader::cells(value, 0, static_cast<uint32_t>(value.size() / 4), &point.hz)) [[unlikely]] {
      return false;
    }
    bool present = false;
    if (!optional_cell(tree, child, "opp-level", false, &point.level, &present)) [[unlikely]] return false;
    if (need_level && !present) [[unlikely]] return false;
    // One value per interconnect path; the GPU has one path (`gfx-mem`), the first value is its bandwidth.
    if (!optional_cell(tree, child, "opp-peak-kBps", true, &point.peak_kbps, &present)) [[unlikely]] return false;
    if (!optional_cell(tree, child, "qcom,opp-acd-level", false, &point.acd_level, &present)) [[unlikely]] return false;
    // One mask per hardware version; the Adreno tables use one (the speed bin, adreno_a7xx::speed_bin_of).
    if (!optional_cell(tree, child, "opp-supported-hw", true, &point.supported_hw, &present)) [[unlikely]] return false;
    if (out->count == kMaxOperatingPoints) {
      out->truncated = true;
      continue;
    }
    out->point[out->count++] = point;
  }
  return true;
}

bool read_fuse(driver::IRegisterSpace& window, const FuseCell& cell, uint32_t* value) {
  if (!cell.present || cell.bytes == 0 || cell.bytes > 4 || window.length() < cell.bytes) [[unlikely]] return false;
  uint32_t raw = 0;
  for (uint32_t i = 0; i < cell.bytes; ++i) raw |= uint32_t{window.read8(i)} << (8 * i);   // nvmem cells are little-endian bytes
  raw >>= cell.bit_offset;
  const uint32_t mask = cell.bits >= 32 ? ~uint32_t{0} : (uint32_t{1} << cell.bits) - 1;
  *value = raw & mask;
  return true;
}

BoardError read_board(const ChipConfig& chip, const PlatformDevice& gpu, const driver::IPlatformBus& bus, ConstByteView devicetree,
                      BoardResources* out) {
  *out = BoardResources{};
  FdtReader tree;
  if (devicetree.empty() || !tree.open(devicetree)) [[unlikely]] return BoardError::NoDeviceTree;
  const FdtNode gpu_node = node_of(tree, gpu);
  if (!gpu_node.valid()) [[unlikely]] return BoardError::NodeMismatch;
  const bool gmu_chip = has_gmu(chip);

  // 4.1 GPU windows.
  if (!copy_range(gpu, kGpuWindowName, &out->gpu)) [[unlikely]] return BoardError::NoGpuWindow;
  out->has_cx_mem = copy_range(gpu, kCxMemWindowName, &out->cx_mem);
  if (gmu_chip && !out->has_cx_mem) [[unlikely]] return BoardError::NoCxMem;
  out->has_cx_dbgc = copy_range(gpu, kCxDbgcWindowName, &out->cx_dbgc);

  // The GMU or wrapper node.
  uint32_t gmu_phandle = 0;
  if (!phandle_property(tree, gpu_node, "qcom,gmu", &gmu_phandle) || gmu_phandle == 0) [[unlikely]] return BoardError::NoGmuPhandle;
  const PlatformDevice* gmu = bus.by_phandle(gmu_phandle);
  if (!gmu) [[unlikely]] return BoardError::NoGmuNode;
  if (!gmu->enabled) [[unlikely]] return BoardError::GmuDisabled;
  out->wrapper = gmu->is_compatible(kGmuWrapperCompatible);
  if (out->wrapper == gmu_chip || (!out->wrapper && !gmu->is_compatible(kGmuCompatible))) [[unlikely]] return BoardError::WrongGmuNode;
  const FdtNode gmu_node = node_of(tree, *gmu);
  if (!gmu_node.valid()) [[unlikely]] return BoardError::NodeMismatch;
  out->gmu_node = gmu;
  if (!copy_range(*gmu, kGmuWindowName, &out->gmu)) [[unlikely]] return BoardError::NoGmuWindow;
  if (gmu_chip) {
    if (!copy_range(*gmu, kRsccWindowName, &out->rscc)) [[unlikely]] return BoardError::NoRsccWindow;
    if (!copy_range(*gmu, kPdcWindowName, &out->gmu_pdc)) [[unlikely]] return BoardError::NoPdcWindow;
  }

  // 4.2 interrupts: the GPU's single line (named or not), the GMU's two named lines.
  if (gpu.interrupt_count == 0) [[unlikely]] return BoardError::NoGpuInterrupt;
  out->gpu_irq = gpu.interrupts[0];
  if (gmu_chip) {
    const driver::PlatformInterrupt* hfi = gmu->interrupt(kHfiInterruptName);
    if (!hfi) [[unlikely]] return BoardError::NoHfiInterrupt;
    const driver::PlatformInterrupt* always_on = gmu->interrupt(kGmuInterruptName);
    if (!always_on) [[unlikely]] return BoardError::NoGmuInterrupt;
    out->hfi_irq = *hfi;
    out->gmu_irq = *always_on;
  }

  // 4.3 power domains (on the GMU or wrapper node) and clocks (the GMU's own; the GPU node's on the A702).
  if (!gmu->reference(PlatformReferenceKind::PowerDomain, kCxDomainName)) [[unlikely]] return BoardError::NoCxDomain;
  if (!gmu->reference(PlatformReferenceKind::PowerDomain, kGxDomainName)) [[unlikely]] return BoardError::NoGxDomain;
  if (gmu_chip) {
    if (!gmu->reference(PlatformReferenceKind::Clock, kGmuClockName)) [[unlikely]] return BoardError::NoGmuClock;
    out->has_hub_clock = gmu->reference(PlatformReferenceKind::Clock, kHubClockName) != nullptr;
  } else if (!gpu.reference(PlatformReferenceKind::Clock, kCoreClockName)) [[unlikely]] {
    return BoardError::NoGmuClock;
  }
  out->has_interconnect = gpu.reference(PlatformReferenceKind::Interconnect, kInterconnectName) != nullptr ||
                          gpu.reference_count_of(PlatformReferenceKind::Interconnect) == 1;

  // 4.3 IOMMU: the GPU's stream entries (kernel and per-process tables), the GMU's own stream.
  if (!read_streams(gpu, out->gpu_stream, 2, &out->gpu_stream_count) || out->gpu_stream_count == 0) [[unlikely]] return BoardError::NoGpuIommu;
  if (gmu_chip) {
    uint32_t count = 0;
    if (!read_streams(*gmu, &out->gmu_stream, 1, &count) || count == 0) [[unlikely]] return BoardError::NoGmuIommu;
    out->has_gmu_stream = true;
  }
  out->smmu = bus.by_phandle(out->gpu_stream[0].smmu);
  if (out->smmu) {
    out->prr = adreno_cs::prr_supported(out->smmu->is_compatible("qcom,smmu-500"), out->smmu->is_compatible("qcom,adreno-smmu"),
                                        out->smmu->is_compatible("qcom,sm8250-smmu-500"));
  }

  // 4.3 operating points: the GPU table (RPMh corners on GMU chips), the GMU's own table.
  BoardError error = read_opps_of(tree, gpu_node, gmu_chip, &out->gpu_opps);
  if (error != BoardError::None) [[unlikely]] return error;
  if (gmu_chip) {
    error = read_opps_of(tree, gmu_node, true, &out->gmu_opps);
    if (error != BoardError::None) [[unlikely]] return error;
    if (!phandle_property(tree, gmu_node, "qcom,qmp", &out->qmp)) [[unlikely]] return BoardError::WrongGmuNode;
  }

  // 8.4 zap node and 1.2 speed bin.
  error = read_zap(tree, gpu_node, &out->zap);
  if (error != BoardError::None) [[unlikely]] return error;
  return read_speed_bin(tree, gpu_node, &out->speed_bin);
}

}  // namespace hardware::adreno_a7xx
