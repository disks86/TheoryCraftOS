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

// What the device tree says about an Adreno A6xx GPU node (docs/Hardware/Qualcomm/AdrenoA6xx.md 1.1, 4.1, 4.2 and 18 item 1): the chip id, the
// machine it sits on, the catalog entry, the GMU node and what kind it is, the SMMU (MMU-500 or not), the register regions by name, the interrupt,
// whether a speed-bin cell is named, and the UBWC parameters of the SoC.
//
// The machine compatibles are the root node's: FdtPlatformBus lists the root as a device (it has a "compatible"), the only one with an empty name.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/PlatformDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA6xx/AdrenoA6xxCatalog.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA6xx/AdrenoA6xxUbwc.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/Optional.hpp"
#include "Utility/StringView.hpp"

namespace hardware::adreno_a6xx {

inline constexpr StringView kGpuCompatible = "qcom,adreno";
inline constexpr StringView kGmuWrapperCompatible = "qcom,adreno-gmu-wrapper";
inline constexpr StringView kMmu500Compatible = "arm,mmu-500";
inline constexpr StringView kKgslRgmuCompatible = "qcom,gpu-rgmu";   // KGSL's RGMU binding (AdrenoGmu.md 1.3)
inline constexpr uint64_t kGpuRegionMinBytes = 0x40000;   // section 4.1: dword offsets 0x00000-0x0ffff

enum class ProbeError : uint8_t {
  None,
  NoChipId,        // neither a numbered compatible nor a valid qcom,chipid
  UnknownChip,     // not an A6xx chip of the catalog on this machine
  NoRegisters,     // no kgsl_3d0_reg_memory region (or no first region), or one smaller than the register space
  NoInterrupt,
  NoGmuNode,       // qcom,gmu missing, not one phandle, or pointing at no device
  BadGmuNode,      // the GMU node is not a GMU of this chip's kind, or has no register region
  NoUbwcConfig,    // the SoC has no row in the UBWC table (Linux fails the probe)
};
const char* probe_error_name(ProbeError error);

struct GpuDescription;
// The power control the device core runs with: the node's, except an A612 on a Linux RGMU node, which Linux drives as a wrapper part.
adreno_gmu::PowerControl driven_power(const GpuDescription& description);

struct GpuDescription {
  uint32_t chip_id = 0;
  ChipInfo chip;
  adreno_gmu::GmuNodeKind gmu_kind = adreno_gmu::GmuNodeKind::None;
  adreno_gmu::PowerControl power = adreno_gmu::PowerControl::Gmu;   // a wrapper node makes any chip a wrapper chip (A619 "holi")
  bool holi = false;
  // An RGMU node with KGSL's binding (`qcom,gpu-rgmu`, AdrenoGmu.md 1.3): the A612 then runs its RGMU firmware as KGSL does (15.2 "RGMU").
  // Linux's binding (`qcom,adreno-rgmu[-612.0]`) keeps Linux's wrapper path (no firmware, no OOB).
  bool kgsl_rgmu = false;
  const driver::PlatformDevice* gmu = nullptr;
  const driver::PlatformRange* registers = nullptr;   // kgsl_3d0_reg_memory
  const driver::PlatformRange* cx_mem = nullptr;      // optional
  const driver::PlatformRange* cx_dbgc = nullptr;     // optional
  const driver::PlatformInterrupt* interrupt = nullptr;
  bool mmu500 = false;                                // the `iommus` provider is an arm,mmu-500
  bool has_speed_bin_cell = false;                    // nvmem-cell-names lists "speed_bin"
  UbwcConfig ubwc;
};

// The machine's compatibles (the root node's), most specific first, as views into the bus's description; the count (0 when the bus has no root
// device: an ACPI machine).
uint32_t machine_compatibles(const driver::IPlatformBus& bus, StringView (&out)[driver::PlatformDevice::kMaxCompatibles]);

// The chip id of a GPU node: from the first "qcom,adreno-..." compatible that carries one, else from `qcom,chipid`.
[[nodiscard]] bool node_chip_id(const driver::IPlatformBus& bus, const driver::PlatformDevice& gpu, uint32_t* chip_id);
// The catalog row of a GPU node (find_chip with the machine's compatibles and the node's own). False: no A6xx row matches.
[[nodiscard]] bool node_chip(const driver::IPlatformBus& bus, const driver::PlatformDevice& gpu, uint32_t chip_id, ChipInfo* out);
// One phandle cell (big-endian), as `qcom,gmu` holds it. False for anything that is not exactly one non-zero cell.
[[nodiscard]] bool parse_phandle(ConstByteView property, uint32_t* phandle);
// Whether a string-list property (`nvmem-cell-names`) holds `wanted`. A list that is not NUL-terminated is read up to its last NUL.
bool string_list_has(ConstByteView property, StringView wanted);

// Section 18 item 1 for one GPU node. `smem_hbb`: the SMEM DDR highest bank bit when the platform knows one (0: none).
[[nodiscard]] ProbeError describe_gpu(const driver::IPlatformBus& bus, const driver::PlatformDevice& gpu, GpuDescription* out, uint8_t smem_hbb = 0);

}  // namespace hardware::adreno_a6xx
