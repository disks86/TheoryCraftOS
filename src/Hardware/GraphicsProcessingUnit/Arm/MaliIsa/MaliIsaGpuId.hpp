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

// Which Mali GPU a GPU_ID value names, which shader instruction set it runs, and the shader-side quirks of section 16 of
// docs/Hardware/Arm/MaliShaderIsa.md. The family units read GPU_ID (its address is in their documents) and ask here.
//
// GPU_ID comes in three forms (section 1, "Decoding the GPU ID"): Midgard (bits 31:16 a product ID 0x0600 to 0x0880), the 32-bit form of Bifrost
// and later (arch major 31:28, minor 27:24, revision 23:20, product major 19:16, version major 15:12, minor 11:4, status 3:0), and the 64-bit form
// of v15 and later, used when bits 31:28 of the low word read 0xF (arch major 63:56, minor 55:48, revision 47:40, product major 39:32, version
// major 23:16, minor 15:8, status 7:0).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Arm/MaliIsa/MaliIsaTables.hpp"

namespace hardware::mali_isa {

enum class Family : uint8_t { Unknown, Midgard, Bifrost, Valhall, FifthGeneration, MaliG2 };

// Shader-side quirks (MaliShaderIsa.md section 16). Encoder rules that hold for a whole family (the Bifrost reg2 = reg3 rule, the Valhall
// destination byte, the padding rules) are not flags: the encoders always keep them.
namespace quirk {
inline constexpr uint32_t kBrokenBlendLoads = 1u << 0;           // T600, T620: typed tile buffer loads are broken; load raw data
inline constexpr uint32_t kNoUpperAlu = 1u << 1;                 // T600, T620, T720, T760: the writeout tags 12 to 15 fault; use 8 to 11
inline constexpr uint32_t kInterpipeRegAliasing = 1u << 2;       // T720, T820, T830: texture inputs in r26/r27, results in r0/r1
inline constexpr uint32_t kLodIgnoresSamplerLimits = 1u << 3;    // v4: textureLod ignores the sampler's LOD limits and bias
inline constexpr uint32_t kNoLdTilebuffer = 1u << 4;             // v4: no LD_TILEBUFFER; LD_SPECIAL selectors 1 and 16
inline constexpr uint32_t kNoFp32Transcendentals = 1u << 5;      // G71 (v6 minor < 2): no FRCP_FAST and the other fast FP32 forms
inline constexpr uint32_t kLimitedClper = 1u << 6;               // every v6, v7 minor < 2: only the old CLPER form
inline constexpr uint32_t kNoRegisterAllocationField = 1u << 7;  // v6: 64 registers always, no first-clause slot 6/7 wait bits
inline constexpr uint32_t kTemporarySwizzleLimits = 1u << 8;     // Bifrost G72 and later: temporaries cannot be swizzled freely (8.5)
inline constexpr uint32_t kLdPkaByteLaneBug = 1u << 9;           // v9 to v15: LD_PKA into lane b1/b3 lands in b0/b2
inline constexpr uint32_t kZeroConstantUsesFau = 1u << 10;       // v9 to v11: the zero constant counts against the 64-bit FAU limit
}  // namespace quirk

struct GpuId {
  bool known_form = false;        // the value is one of the three forms (a Midgard product ID, or arch major 6 or above)
  bool known_product = false;     // and names a chip of the table in section 1
  Family family = Family::Unknown;
  Isa isa = Isa::Midgard;
  uint8_t arch_major = 0, arch_minor = 0, arch_revision = 0, product_major = 0;
  uint16_t version_major = 0, version_minor = 0, version_status = 0;   // rXpY: X the version major, Y the version minor
  uint16_t midgard_product = 0;   // 0x0600 ... 0x0880 (Midgard only)
  uint32_t product_key = 0;       // Midgard: the product ID; later: arch_major << 16 | arch_minor << 8 | product_major (sorts after every Midgard ID)
  uint8_t table_arch = 0;         // the architecture byte of the instruction tables (major << 4 | minor; Midgard: 0x40 or 0x50)
  uint8_t warp_width = 0;         // threads in lockstep: 1 (Midgard), 4 (v6), 8 (v7), 16 (v9 and later)
  uint32_t quirks = 0;
  const char* product = "unknown Mali";
};

// `raw`: the GPU_ID register; for the 64-bit form the full 64 bits, otherwise the 32-bit value (higher bits are ignored).
[[nodiscard]] GpuId decode_gpu_id(uint64_t raw);

// The instruction-table architecture byte for an architecture major and minor: Bifrost minors start at 1 in Arm's description (6.1 is the
// oldest, Mali-G71 reads minor 0), every other minor is kept.
constexpr uint8_t table_architecture(uint8_t arch_major, uint8_t arch_minor) {
  const uint8_t minor = (arch_major == 6 && arch_minor == 0) ? 1 : (arch_minor > 15 ? 15 : arch_minor);
  return static_cast<uint8_t>((arch_major > 15 ? 15 : arch_major) << 4 | minor);
}

const char* family_name(Family family);

}  // namespace hardware::mali_isa
