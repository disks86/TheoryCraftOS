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
// The Carrizo GPR initialisation of docs/Hardware/AMD/VolcanicIslandsPolaris.md 16.2: the shader register files carry ECC and must be
// written once per power-up before first use. One IB of three compute dispatches (a VGPR pass and two SGPR passes, the register values
// of the 16.2 table) runs on the first compute ring with EDC off; then GB_EDC_MODE and CC_GC_EDC_CONFIG turn EDC on and the 25 EDC
// counters are read once to clear them. The two shaders are encoded here from the GFX8 encodings of GcnShaderIsa.md (5.4, the SOP1,
// SOPP and VOP1 formats and their GFX8 opcodes): the VGPR shader moves the user-data SGPRs into v0..v63 in turn, the SGPR shader writes
// every allocated SGPR (s0..s79) and VCC the same way; both end with s_waitcnt and s_endpgm.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisAccess.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisCp.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::amd_polaris {

inline constexpr uint32_t kGprInitVgprs = 64, kGprInitSgprs = 80, kGprInitUserSgprs = 10;
inline constexpr uint32_t kGprInitShaderAlign = 256;
inline constexpr uint32_t kGprInitUserDataBase = 0xEDCEDC00;
inline constexpr uint32_t kGprInitVgprRsrc1 = 0x100004F, kGprInitSgprRsrc1 = 0x240, kGprInitRsrc2 = 20;
inline constexpr uint32_t kGprInitResourceLimits = 0x1000000;
inline constexpr uint32_t kGprInitGroupsX = 8;
inline constexpr uint32_t kEventCsPartialFlushIndex = 4;   // kEventCsPartialFlush: AmdPolarisPm4.hpp
inline constexpr uint32_t kGprInitIbBytes = 4096;   // the GPU memory asked for: one page
// The image built on the stack: 192 command dwords (3 passes of 62, padded), the VGPR shader (66 words) at 768, the SGPR shader (84
// words) at 1280: 1616 bytes.
inline constexpr uint32_t kGprInitImageDwords = 416;

// GFX8 instruction words (GcnShaderIsa.md section 5: formats; GcnShaderIsa.Opcodes.md: the GFX8 column).
inline constexpr uint32_t gfx8_v_mov_b32(uint32_t vdst, uint32_t src0) { return 0x3Fu << 25 | (vdst & 0xFF) << 17 | 0x1u << 9 | (src0 & 0x1FF); }
inline constexpr uint32_t gfx8_s_mov_b32(uint32_t sdst, uint32_t ssrc0) { return 0x17Du << 23 | (sdst & 0x7F) << 16 | 0x0u << 8 | (ssrc0 & 0xFF); }
inline constexpr uint32_t kGfx8VccLo = 106, kGfx8VccHi = 107;
inline constexpr uint32_t kGfx8SWaitcntAll = 0x17Fu << 23 | 0xCu << 16 | 0xF000u;   // vmcnt 0, expcnt 0, lgkmcnt 0, unused bits set
inline constexpr uint32_t kGfx8SEndpgm = 0x17Fu << 23 | 0x1u << 16;

// The shaders, words into `out`; the count, 0 when `out` is too small (nothing written past it).
uint32_t gpr_init_vgpr_shader(ArrayView<uint32_t> out);
uint32_t gpr_init_sgpr_shader(ArrayView<uint32_t> out);

enum class GprPass : uint8_t { Vgpr, Sgpr1, Sgpr2 };
// The register writes of one pass (the 16.2 table), in order: STATIC_THREAD_MGMT_SE0, RESOURCE_LIMITS, NUM_THREAD_X/Y/Z, PGM_RSRC1/2,
// USER_DATA_0..9.
struct GprPassRegister {
  uint32_t index, value;
};
inline constexpr uint32_t kGprPassRegisters = 7 + kGprInitUserSgprs;
void gpr_pass_registers(GprPass pass, GprPassRegister out[kGprPassRegisters]);

// The IB (commands, the VGPR shader at the next 256-byte boundary, the SGPR shader at the boundary after it) for the GPU address
// `ib_address` (256-byte aligned). Returns the command dwords (the IB length to execute); 0 when `ib` (dwords) is too small or the
// address is not aligned.
struct GprInitLayout {
  uint32_t command_dwords = 0;
  uint32_t vgpr_offset = 0, sgpr_offset = 0;   // bytes from the IB start
  uint32_t total_bytes = 0;
};
[[nodiscard]] bool build_gpr_init_ib(ArrayView<uint32_t> ib, uint64_t ib_address, GprInitLayout* out);

// The 25 EDC counters of step 5.
inline constexpr uint32_t kEdcCounterCount = 25;
extern const uint32_t kEdcCounters[kEdcCounterCount];
void clear_edc_counters(AmdPolarisAccess& access);

enum class GprInitStatus : uint8_t {
  Done,
  NotNeeded,     // not Carrizo (nothing done)
  Busy,          // the first compute ring is not ready (nothing done)
  BadArgument,   // the IB memory is too small, misaligned or not 256-byte aligned on the GPU side (nothing done)
  Failed,        // the IB did not run or its fence did not signal (GB_EDC_MODE restored, EDC left off)
};
const char* gpr_init_status_name(GprInitStatus status);
// 16.2 steps 1 to 5 on `ring` (the first compute ring). `ib`: CPU view of GPU memory at `ib_address`, at least kGprInitIbBytes.
[[nodiscard]] GprInitStatus carrizo_gpr_init(AmdPolarisAccess& access, AmdPolarisCpRing& ring, ByteView ib, uint64_t ib_address,
                                             uint64_t timeout_us = kUsecTimeout);

}  // namespace hardware::amd_polaris
