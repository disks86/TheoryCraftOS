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

// Which ir3 instruction set an Adreno GPU has, and every per-chip fact the shader side keys on (docs/Hardware/Qualcomm/Ir3ShaderIsa.md
// section 1: the generation table 1.1, the ISA parameters and register budgets of 1.2, the feature table of 1.2 and the quirks of 16).
//
// A GPU is identified by its chip id: `core << 24 | major << 16 | minor << 8 | patch`, optionally with a 16-bit speed bin above it (a
// 48-bit id; 0xffff in the speed bin means "any bin"). Chips with a decimal chip id (cores 3 to 7: 0x06030001 is the A630) are found by
// their GPU id, `core * 100 + major * 10 + minor`; chips whose core byte is a product code (0x43 for newer A7xx, 0x44 for A8xx) and the
// few decimal ids the device table names individually are found by chip id. The chip ids of the second kind come from the device
// documents of the family (AdrenoA6xx.Tables.md, AdrenoA7xx.md, AdrenoA8xx.md), which list the same device table.
//
// The instruction-set generation of a chip is its Mesa generation, not its GPU id: the A702 and A704 (GPU ids 702, 704) are A6xx designs
// and use the A6xx encodings.
#pragma once

#include <stdint.h>
#include "Utility/Optional.hpp"

namespace hardware::adreno_ir3 {

enum class Generation : uint8_t { A3xx = 3, A4xx = 4, A5xx = 5, A6xx = 6, A7xx = 7, A8xx = 8 };

// The groups of section 1.1, in the order their features accumulate (a later group has every feature of an earlier one of the same
// line). Before A6xx a generation has a single group.
enum class SubGeneration : uint8_t {
  A3xx, A4xx, A5xx,
  A6xxGen1Low,   // 605, 608, 610, 612, 613, and the A6xx-class 702/704
  A6xxGen1, A6xxGen2, A6xxGen3, A6xxGen4,
  A7xxGen1, A7xxGen2, A7xxGen3,
  A8xxGen1, A8xxGen2,
};

constexpr Generation generation_of(SubGeneration sub) {
  return sub <= SubGeneration::A3xx   ? Generation::A3xx
         : sub == SubGeneration::A4xx ? Generation::A4xx
         : sub == SubGeneration::A5xx ? Generation::A5xx
         : sub <= SubGeneration::A6xxGen4 ? Generation::A6xx
         : sub <= SubGeneration::A7xxGen3 ? Generation::A7xx
                                          : Generation::A8xx;
}

// The instruction and feature availability of section 1.2 ("First available"), as bits of ChipInfo::features.
inline constexpr uint32_t kFeatureA6xxBase = 1u << 0;          // flat.b, getlast, shfl, ldg.k, stc, bindless cat6, ldc.k, p0.x-p0.w, predt/predf/prede, merged registers
inline constexpr uint32_t kFeatureDp2acc = 1u << 1;            // A6xx gen3/gen4 and every A7xx (not A6xx gen1/gen2, removed on A8xx)
inline constexpr uint32_t kFeatureA6xxGen4 = 1u << 2;          // getfiberid, movs, isam.v, SSBO immediate offsets, sad, sel.b with fneg, dp4acc
inline constexpr uint32_t kFeatureDp4accSigned = 1u << 3;      // dp4acc signed x signed: A7xx gen3, A8xx
inline constexpr uint32_t kFeatureA7xx = 1u << 4;              // (eolm)/(eogm), scalar predicates, lock/unlock, alias, ccinv, stsc, mul2/div2 forms, mad32.u16
inline constexpr uint32_t kFeatureA7xxGen2 = 1u << 5;          // ray_intersection, img_bindless, resbase, mad32.bf16, 64-bit atomics
inline constexpr uint32_t kFeatureA7xxGen3 = 1u << 6;          // alias.rt, ldg.k for inline uniforms, constants loaded by the preamble
inline constexpr uint32_t kFeatureA8xx = 1u << 7;              // mova.r, the SP bit of ldc, cat3 float-lookup and 8-bit immediates
inline constexpr uint32_t kFeatureSharedRegisters = 1u << 8;   // r48-r55 (A5xx+)
inline constexpr uint32_t kFeatureMergedRegisters = 1u << 9;   // half registers alias the full file (A6xx+)
inline constexpr uint32_t kFeatureEarlyPreamble = 1u << 10;    // A6xx gen3 (off on gen4), A7xx, A8xx
inline constexpr uint32_t kFeatureScalarAlu = 1u << 11;        // uniform GPR writes by the scalar ALU (A6xx gen3+)
inline constexpr uint32_t kFeatureDoubleWave = 1u << 12;       // 128-fiber waves for FS and CS (A6xx except gen1 low, A702/A704 have it; A7xx)
inline constexpr uint32_t kFeatureDualWaveDispatch = 1u << 13; // A8xx: pairs of waves instead of double waves
inline constexpr uint32_t kFeatureTexturePrefetch = 1u << 14;  // fragment texture prefetch (all but 810, 812 and A8xx gen2)
inline constexpr uint32_t kFeaturePreamble = 1u << 15;         // a shader preamble (shps/shpe) may be used: A6xx gen3+

// The quirks of section 16, as bits of ChipInfo::quirks.
inline constexpr uint32_t kQuirkNoJpOnEnd = 1u << 0;             // A5xx: `end` must not carry (jp)
inline constexpr uint32_t kQuirkSplitSamgq = 1u << 1;            // A6xx+: samgq outside CS/FS split into samgp0-3, (sy) on samgp2/3
inline constexpr uint32_t kQuirkNoSatOnCat4 = 1u << 2;           // A6xx: (sat) ignored on cat4
inline constexpr uint32_t kQuirkCat3RelOffset0 = 1u << 3;        // A3xx-A5xx: cat3 src3 relative with offset 0 does not work
inline constexpr uint32_t kQuirkPredtfNop = 1u << 4;             // A6xx gen4, A7xx, A8xx: 4 nop slots after the second predt/predf
inline constexpr uint32_t kQuirkPredeNop = 1u << 5;              // A6xx gen3, gen4, A7xx, A8xx: 6 nop slots after prede
inline constexpr uint32_t kQuirkRoundRobin = 1u << 6;            // A6xx gen3, gen4, A7xx: fair scheduling only with <= 8 waves
inline constexpr uint32_t kQuirkAliasTexCacheLine = 1u << 7;     // A7xx, A8xx: alias + cat5 within one 16-instruction line
inline constexpr uint32_t kQuirkMovsHalfToFull = 1u << 8;        // QCTDD06363318, A6xx: movs with a half source writes full
inline constexpr uint32_t kQuirkAliasHalfFullClash = 1u << 9;    // QCTDD07824087, A7xx gen1
inline constexpr uint32_t kQuirkOddVaryingPad = 1u << 10;        // QCTDD08049535, A7xx gen1/gen2: NUMNONPOSVAR + 4 when odd vec4 count
inline constexpr uint32_t kQuirkComputeLockUnlock = 1u << 11;    // QCTDD08407086, A7xx gen1: (ss)(sy)(jp)lock; unlock; end
inline constexpr uint32_t kQuirkFsMinConstlen = 1u << 12;        // QCTDD08517960, A7xx gen1/gen2: FS constlen >= 4
inline constexpr uint32_t kQuirkStscRepeat = 1u << 13;           // QCTDD08901551, A7xx gen2: stsc; (ss)nop; stsc
inline constexpr uint32_t kQuirkFlatLastNeedsDummy = 1u << 14;   // QCTDD10204462, A7xx: flat.b last needs the dummy (ss)bary.f (ei)
inline constexpr uint32_t kQuirkNoA0InEarlyPreamble = 1u << 15;  // QCTDD10789828, 750/753
inline constexpr uint32_t kQuirkPerWavePvtDouble = 1u << 16;     // QCTDD10982019, A8xx gen1: double per-SP private size, per-wave layout
inline constexpr uint32_t kQuirkAliasAfterMova = 1u << 17;       // QCTDD11147232, A7xx: no alias.tex between mova and its (ul)
inline constexpr uint32_t kQuirkLdckHighConst = 1u << 18;        // QCTDD11168486, A7xx gen2: (sy)nop before shpe after ldc.k >= c255.x
inline constexpr uint32_t kQuirkAliasInPredication = 1u << 19;   // QCTDD11183148, A7xx, A8xx: no alias.tex inside predt/predf ... prede
inline constexpr uint32_t kQuirkSingleAluConst = 1u << 20;       // QCTDD13523866, 750/753, A8xx: dummy mov.f32f32 r0.x, r0.x before end
inline constexpr uint32_t kQuirkPrefetchSamHelpers = 1u << 21;   // A7xx, A8xx: helpers alive until the prefetch ran
inline constexpr uint32_t kQuirkSaluIntNarrowing = 1u << 22;     // A8xx: GPR -> uniform integer narrowing saturates
inline constexpr uint32_t kQuirkShadingRateNeedsSmask = 1u << 23;// A7xx gen1/gen2
inline constexpr uint32_t kQuirkMapEveryFsInput = 1u << 24;      // A3xx-A5xx: VS output map covers every FS-read location (and A3xx a position)
inline constexpr uint32_t kQuirkBitfieldMaskBroken = 1u << 25;   // A3xx: mgen.b / bfm give wrong results

struct ChipInfo {
  uint64_t chip_id = 0;               // the id the chip was identified from (48-bit form when a speed bin was given)
  uint32_t gpu_id = 0;                // Mesa's GPU id: 630 for the A630; for product-code ids the model number (740), 0 for the X1/X2 parts
  const char* name = "";
  SubGeneration sub = SubGeneration::A3xx;
  Generation generation = Generation::A3xx;
  // Section 1.2.
  uint8_t wave_size = 0;              // fibers per single wave ("threadsize")
  uint8_t reg_size_vec4 = 0;          // register-file budget per fiber slot for occupancy
  uint8_t wave_granularity = 0;
  uint8_t max_waves = 16;             // per SP, compiler model
  uint8_t max_workgroup_waves = 16;
  uint8_t instruction_cache_units = 0;  // units of 16 instructions; 0 before A6xx (no cache to preload)
  uint8_t sp_count = 0;               // number of SPs (A4xx: 16, an upper bound)
  uint8_t instruction_align = 0;      // instructions per `instrlen` unit: 4 (A3xx) or 16
  uint8_t const_upload_unit = 0;      // vec4 per constant upload unit: 8 (A3xx) or 4
  uint8_t branch_immediate_bits = 0;  // cat0 branch offset width: 16 (A3xx), 20 (A4xx), 32
  uint8_t boolean_bits = 0;           // 32 (A3xx, A4xx) or 16
  uint8_t predicate_count = 0;        // 1 (p0.x) or 4
  uint8_t alu_delay = 0;              // ALU result to ALU consumer, slots
  uint8_t other_delay = 0;            // ALU result to any other consumer, slots
  uint16_t private_unit_bytes = 0;    // per-fiber private memory rounding: 128 (A3xx) or 512
  uint32_t fibers_per_sp = 0;         // private-memory multiplier (9.2)
  uint32_t cs_shared_mem_size = 0;    // bytes of compute shared memory per SP
  uint32_t compute_lb_size = 0;       // bytes of the A6xx+ compute local buffer (0 before A6xx)
  uint16_t const_file_vec4 = 512;
  uint16_t max_const_vec4 = 0;        // usable by VS/HS/DS/GS/FS
  uint16_t max_const_compute_vec4 = 0;
  uint16_t safe_constlen = 0;         // the per-stage limit when the other stages are unknown
  uint32_t features = 0;
  uint32_t quirks = 0;

  constexpr bool has(uint32_t feature) const { return (features & feature) != 0; }
  constexpr bool quirk(uint32_t q) const { return (quirks & q) != 0; }
  constexpr uint8_t gen() const { return static_cast<uint8_t>(generation); }
};

// GPU id from a decimal chip id (section 1.1). Meaningless for product-code ids (core byte 0x43, 0x44).
constexpr uint32_t gpu_id_of_chip(uint32_t chip_id) {
  return ((chip_id >> 24) & 0xFF) * 100 + ((chip_id >> 16) & 0xFF) * 10 + ((chip_id >> 8) & 0xFF);
}

// Identifies a chip from its 32-bit chip id or its 48-bit form (speed bin in bits 47:32; 0xffff or 0 above 32 bits for "any"). An exact
// 48-bit row wins over an "any bin" row, which wins over a match by GPU id. Empty for a chip the device table does not know: the
// caller refuses such a GPU rather than guess its parameters.
[[nodiscard]] Optional<ChipInfo> identify_chip(uint64_t chip_id);

// The same parameters for a GPU id (305 ... 690, 702, 710, 730), for tests and for callers that only know the model number.
[[nodiscard]] Optional<ChipInfo> identify_gpu_id(uint32_t gpu_id);

// Number of rows of the device table (for tests that walk it) and row i as a ChipInfo.
uint32_t chip_table_size();
[[nodiscard]] Optional<ChipInfo> chip_table_entry(uint32_t index);

}  // namespace hardware::adreno_ir3
