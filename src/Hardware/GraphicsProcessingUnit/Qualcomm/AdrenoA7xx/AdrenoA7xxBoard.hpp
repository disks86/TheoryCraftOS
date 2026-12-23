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

// The bus resources of an Adreno A7xx (docs/Hardware/Qualcomm/AdrenoA7xx.md section 4, with 1.2 for the speed bin and 8.4 for the zap node):
//
//   read_board()       the GPU node and the GMU (or A702 GMU-wrapper) node it points at through `qcom,gmu`: the windows by `reg-names`
//                      (4.1), the GPU, `hfi` and `gmu` interrupt lines (4.2), the GMU clocks and the `cx` / `gx` domains, the interconnect,
//                      the GPU and GMU stream entries of the GPU SMMU and whether the SMMU supports PRR, the operating points of both nodes,
//                      the `zap-shader` child and its memory region, the AOSS QMP phandle and the `speed_bin` fuse cell (4.3)
//   read_opp_table()   one `operating-points-v2` table: `opp-hz`, `opp-level`, `opp-peak-kBps`, `qcom,opp-acd-level`, `opp-supported-hw`
//   read_fuse()        the speed-bin fuse value from the QFPROM window, as the nvmem cell's `reg` and `bits` describe it
//
// The windows, interrupts and references come from the bus's PlatformDevice; what the bus does not describe (the OPP children, the zap child,
// the nvmem cell) is read from the device-tree blob itself, which must be the blob the bus was built from (the node offsets are checked).
// The blob is untrusted input: every property is read through FdtReader's bounds-checked accessors and every size is checked here.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/Fdt.hpp"
#include "Hardware/Driver/PlatformDevice.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA7xx/AdrenoA7xxCatalog.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuVotes.hpp"
#include "Utility/FixedString.hpp"

namespace hardware::adreno_a7xx {

// Window names of section 4.1.
inline constexpr StringView kGpuWindowName = "kgsl_3d0_reg_memory";
inline constexpr StringView kCxMemWindowName = "cx_mem";
inline constexpr StringView kCxDbgcWindowName = "cx_dbgc";
inline constexpr StringView kGmuWindowName = "gmu";
inline constexpr StringView kRsccWindowName = "rscc";
inline constexpr StringView kPdcWindowName = "gmu_pdc";
// Interrupt names of section 4.2 (the GPU's single line has none).
inline constexpr StringView kHfiInterruptName = "hfi";
inline constexpr StringView kGmuInterruptName = "gmu";
// Section 4.3.
inline constexpr StringView kGmuClockName = "gmu", kHubClockName = "hub", kCoreClockName = "core";
inline constexpr StringView kCxDomainName = "cx", kGxDomainName = "gx";
inline constexpr StringView kInterconnectName = "gfx-mem";
inline constexpr StringView kGmuWrapperCompatible = "qcom,adreno-gmu-wrapper";
inline constexpr StringView kGmuCompatible = "qcom,adreno-gmu";

inline constexpr uint32_t kMaxOperatingPoints = adreno_gmu::FrequencyTable::kMaxEntries;

// One `operating-points-v2` table in tree order (disabled points left out).
struct OppTable {
  adreno_gmu::OperatingPoint point[kMaxOperatingPoints];
  uint32_t count = 0;
  bool truncated = false;   // the table had more enabled points than kMaxOperatingPoints; the later ones were left out
  bool has_acd() const;     // some point has `qcom,opp-acd-level`
  ArrayView<const adreno_gmu::OperatingPoint> view() const { return ArrayView<const adreno_gmu::OperatingPoint>(point, count); }
};

// A stream entry of `iommus` (the GPU SMMU's #iommu-cells = 2: stream id and mask).
struct IommuStream {
  uint32_t smmu = 0;   // the SMMU node's phandle
  uint32_t stream = 0;
  uint32_t mask = 0;
};

// The `zap-shader` child of the GPU node (section 8.4).
struct ZapRegion {
  bool has_child = false;
  bool has_memory_region = false;
  FixedString<64> firmware_name;   // empty when the child gives none
  uint64_t base = 0, bytes = 0;    // the reserved region (0 when it has no `reg`)
};

// The nvmem cell named `speed_bin` (section 1.2): `bytes` little-endian bytes at `physical` in the QFPROM, shifted right by `bit_offset`,
// `bits` wide.
struct FuseCell {
  bool present = false;
  uint64_t physical = 0;
  uint32_t bytes = 0;
  uint8_t bit_offset = 0;
  uint8_t bits = 0;
};

struct BoardResources {
  // Section 4.1. The GMU-node windows are absent on the A702 (its wrapper node has the `gmu` window only).
  driver::PlatformRange gpu{}, cx_mem{}, cx_dbgc{}, gmu{}, rscc{}, gmu_pdc{};
  bool has_cx_mem = false, has_cx_dbgc = false;
  const driver::PlatformDevice* gmu_node = nullptr;   // the GMU, or the A702's GMU wrapper
  bool wrapper = false;
  // Section 4.2. `hfi` and `gmu` exist on GMU chips only.
  driver::PlatformInterrupt gpu_irq{}, hfi_irq{}, gmu_irq{};
  // Section 4.3.
  bool has_hub_clock = false, has_interconnect = false;
  IommuStream gpu_stream[2];
  uint32_t gpu_stream_count = 0;
  IommuStream gmu_stream{};
  bool has_gmu_stream = false;
  const driver::PlatformDevice* smmu = nullptr;   // the GPU SMMU node, when it is a device of the bus
  bool prr = false;                               // adreno_cs::prr_supported() for that node's compatibles
  OppTable gpu_opps, gmu_opps;
  ZapRegion zap;
  uint32_t qmp = 0;                               // the AOSS QMP mailbox's phandle (`qcom,qmp`), 0: none
  FuseCell speed_bin;
};

enum class BoardError : uint8_t {
  None,
  NoDeviceTree,     // the blob is empty or does not open
  NodeMismatch,     // the device's node offset does not name a node of this blob with its compatible
  NoGpuWindow,      // no `kgsl_3d0_reg_memory`
  NoCxMem,          // a GMU chip without `cx_mem`
  NoGmuPhandle,     // no `qcom,gmu`, or not one cell
  NoGmuNode,        // the phandle names no device of the bus
  GmuDisabled,      // the GMU node has status "disabled"
  WrongGmuNode,     // a GMU where the chip has a wrapper, or the reverse, a node that is neither, or a malformed `qcom,qmp`
  NoGmuWindow,      // the GMU (or wrapper) node has no `gmu` window
  NoRsccWindow,
  NoPdcWindow,
  NoGpuInterrupt,
  NoHfiInterrupt,
  NoGmuInterrupt,
  NoCxDomain,
  NoGxDomain,
  NoGmuClock,       // GMU chip: no `gmu` clock on the GMU node; A702: no `core` clock on the GPU node
  NoGpuIommu,       // no GPU stream entry, or one with the wrong cell count
  NoGmuIommu,
  NoOppTable,       // no `operating-points-v2`, or it names no node
  BadOpp,           // a point without one `opp-hz`, or with a property of the wrong size, or (GMU chip GPU table) without `opp-level`
  NoOpps,           // a table with no enabled point
  BadZapNode,       // `memory-region` of the wrong size or naming no node, `firmware-name` that is not one string or too long
  BadSpeedBinCell,  // `nvmem-cells` / `nvmem-cell-names` inconsistent, or the cell's `reg` / `bits` impossible
};
const char* board_error_name(BoardError error);

// Section 4 for one GPU node. `bus` is the bus that described `gpu`; `devicetree` the blob it was built from.
[[nodiscard]] BoardError read_board(const ChipConfig& chip, const driver::PlatformDevice& gpu, const driver::IPlatformBus& bus,
                                    ConstByteView devicetree, BoardResources* out);

// Reads the children of an `operating-points-v2` node. `need_level`: every point must have `opp-level`. False (BadOpp) on a malformed point;
// an empty table is not an error here.
[[nodiscard]] bool read_opp_table(const driver::FdtReader& tree, driver::FdtNode table, bool need_level, OppTable* out);

// The fuse value of `cell` from `window`, a register space that starts at cell.physical and is at least cell.bytes long. False when the cell
// is not present or the window is too short.
[[nodiscard]] bool read_fuse(driver::IRegisterSpace& window, const FuseCell& cell, uint32_t* value);

}  // namespace hardware::adreno_a7xx
