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

// The A2xx chips and how to tell them apart (docs/Hardware/Qualcomm/AdrenoA2xx.md 1, 5, 7, 8, 9, 17).
//
// Two chip-ID numberings exist and both are `core << 24 | major << 16 | minor << 8 | patch`:
//   - the device-tree ("XYZ.W") numbering of Linux and Mesa: A200 = 0x02000000, A201 = 0x02000001, A220 = 0x02020000, A225 = 0x02020506. It comes
//     from the compatible string (`qcom,adreno-XYZ.W`, `amd,imageon-XYZ.W`, `qcom,adreno-%08x`) or the legacy `qcom,chipid` property;
//   - the KGSL numbering, read from the GPU (RBBM_PERIPHID1/2, RBBM_PATCH_RELEASE): A200 = (0, 2), A203 = (0, 1, 1), A205 = (0, 1, 0),
//     A220 = (2, 1), A225 = (2, 2), with the per-SoC corrections of section 1.
// A ChipIdentity says which numbering its chip_id is in; the model and the per-chip facts are the same either way.
#pragma once
#include <stdint.h>
#include "Utility/ArrayView.hpp"
#include "Utility/Optional.hpp"
#include "Utility/StringView.hpp"

namespace hardware::adreno_a2xx {

enum class Model : uint8_t { A200, A201, A203, A205, A220, A225 };

struct ChipInfo {
  Model model;
  const char* name;            // "A225"
  uint32_t gpu_id;             // GPU_ID (revn) reported to user mode (17)
  uint32_t gmem_bytes;         // on-chip GMEM (1)
  uint32_t istore_instructions;   // instruction store size, 3 dwords per instruction
  uint32_t pixel_start;        // KGSL's pixel-shader start in the store (384; A225 768)
  const char* pm4_firmware;    // linux-firmware names (8)
  const char* pfp_firmware;
  bool a20x;                   // GPU_ID 200-209 (Yamato): the A20x workarounds
  bool a225;                   // the large store, SQ_FLOW_CONTROL, its own CP_ME_INIT split
  bool a22x() const { return !a20x; }
};
const ChipInfo& chip_info(Model model);
inline constexpr uint32_t kModelCount = 6;
ArrayView<const ChipInfo> all_chips();

// MSM8960 v2 (A225 at patch level 5) needs this ME image with the normal A225 PFP; it is not in linux-firmware (8).
inline constexpr const char* kA225Patch5Pm4 = "a225p5_pm4.fw";

enum class IdScheme : uint8_t { DeviceTree, Kgsl };

struct ChipIdentity {
  Model model = Model::A200;
  uint32_t chip_id = 0;        // in `scheme`'s numbering
  IdScheme scheme = IdScheme::DeviceTree;
  bool a225_patch5 = false;    // KGSL numbering A225 with patch 5: the a225p5 ME image
  const ChipInfo& info() const { return chip_info(model); }
  // The ME image this chip needs (8): the chip's own, or a225p5_pm4.fw on MSM8960 v2.
  const char* pm4_firmware() const { return a225_patch5 ? kA225Patch5Pm4 : info().pm4_firmware; }
};

constexpr uint32_t make_chip_id(uint32_t core, uint32_t major, uint32_t minor, uint32_t patch) {
  return (core & 0xFF) << 24 | (major & 0xFF) << 16 | (minor & 0xFF) << 8 | (patch & 0xFF);
}

// --- The device-tree numbering ---
// "qcom,adreno-XYZ.W" and "amd,imageon-XYZ.W": rev = XYZ (3 digits), core = rev / 100, major = (rev % 100) / 10, minor = rev % 10, patch = W
// (decimal, 0-255); "qcom,adreno-%08x": a literal chip ID of 8 hex digits. Empty for any other string.
[[nodiscard]] Optional<uint32_t> chip_id_from_compatible(StringView compatible);
// The legacy `qcom,chipid` property: one big-endian 32-bit cell. Empty when it is not exactly 4 bytes.
[[nodiscard]] Optional<uint32_t> chip_id_from_property(ConstByteView property);
// The chip of a device-tree chip ID: the four exact IDs Linux lists, then Mesa's entries that match any patch level (A200 0x020000xx, A205 0x020005xx,
// A220 0x020200xx, A225 0x020205xx). A201 is only 0x02000001. Empty for any other ID (A203 has no device-tree ID in any source).
[[nodiscard]] Optional<ChipIdentity> identify_device_tree(uint32_t chip_id);

// --- The KGSL numbering, read from the GPU ---
// The SoCs whose reading section 1 corrects, and MSM8960 before v3 (no ID correction, but KGSL's clock overrides of section 7 step 14 apply to
// every MSM8960). Unknown applies no correction.
enum class Soc : uint8_t { Unknown, Msm8x60, Qsd8x50, Msm8625, Msm8960, Msm8960v3 };
constexpr bool is_msm8960(Soc soc) { return soc == Soc::Msm8960 || soc == Soc::Msm8960v3; }
struct IdRegisters {
  uint32_t periphid1 = 0;      // RBBM_PERIPHID1 (0x03f9): core in bits 3:0
  uint32_t periphid2 = 0;      // RBBM_PERIPHID2 (0x03fa): major in bits 7:4
  uint32_t patch_release = 0;  // RBBM_PATCH_RELEASE (0x0001): minor in bits 7:0, patch in bits 23:16
};
// The KGSL chip ID from the three registers, corrected for `soc`: MSM8x60 reads core 0 (forced to 2), QSD8x50 reads patch 0 (forced to 1),
// MSM8625 reads minor 0 (forced to 1), MSM8960 v3 is 2.2.0.6 whatever it reads.
uint32_t kgsl_chip_id(const IdRegisters& registers, Soc soc);
// The chip of a KGSL chip ID: core.major.minor = 0.2.x A200, 0.1.1 A203, 0.1.0 A205, 2.1.x A220, 2.2.x A225 (patch 5: the a225p5 image). Empty
// otherwise.
[[nodiscard]] Optional<ChipIdentity> identify_kgsl(uint32_t chip_id);

// --- Values derived from the chip (5, 7, 9) ---
// CP_ME_INIT dword 11 / CP_SET_SHADER_BASES: bits 31:29 = log2(store size) - 5 (on A225 the microcode multiplies the size by 3, so 1536 / 3 is
// encoded), bits 11:0 = pixel start, vertex start 0. A20x/A220 0x80000180, A225 0x80000300.
uint32_t shader_bases_word(const ChipInfo& chip);
// RB_EDRAM_INFO: EDRAM_SIZE = log2(GMEM / 16 KiB) (3, 4, 5), mapping mode 0, range = GMEM base >> 14 (base 0 on every A2xx).
uint32_t edram_info_value(const ChipInfo& chip);

// --- Parameters reported to user mode (17) ---
inline constexpr uint64_t kGmemBaseParameter = 0x100000;   // GMEM_BASE: reported, not meaningful on A2xx
inline constexpr uint64_t kDefaultMaxFrequencyHz = 200'000'000;   // without an OPP table (15)
enum class Parameter : uint8_t { GpuId, ChipId, GmemSize, GmemBase, MaxFrequency };
uint64_t parameter(const ChipIdentity& chip, Parameter which, uint64_t max_frequency_hz = kDefaultMaxFrequencyHz);

}  // namespace hardware::adreno_a2xx
