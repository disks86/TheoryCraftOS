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

// Adreno generations and the command processor's own registers in each of them (docs/Hardware/Qualcomm/AdrenoCommandStream.md 1.1, 5).
//
// Register offsets here are DWORD offsets in the GPU register space, as the document gives them; an IRegisterSpace access uses offset * 4
// (reg_byte()). kNoRegister marks a register the generation does not have.
//
// The generation of a newer chip cannot be read from its chip ID (Qualcomm's own numbering: 0x43..., 0x44...): the family units keep the table
// keyed by the full chip ID and fill a ChipTraits from it. What this document itself says about particular chip IDs is available here
// (preemption record sizes, the wider draw-state group field, the A6xx chips with APRIV).
#pragma once
#include <stdint.h>
#include "Utility/Optional.hpp"

namespace hardware::adreno_cs {

enum class Generation : uint8_t { A2xx = 2, A3xx = 3, A4xx = 4, A5xx = 5, A6xx = 6, A7xx = 7, A8xx = 8 };

constexpr uint8_t generation_number(Generation generation) { return static_cast<uint8_t>(generation); }
constexpr bool generation_in(Generation generation, uint8_t first, uint8_t last) {
  return generation_number(generation) >= first && generation_number(generation) <= last;
}
// A5xx and later: type-4/type-7 headers and two-dword (64-bit) addresses (1.1).
constexpr bool uses_pkt4_pkt7(Generation generation) { return generation >= Generation::A5xx; }
// A6xx and later: one SQE in place of PFP + ME.
constexpr bool has_sqe(Generation generation) { return generation >= Generation::A6xx; }
// A7xx and later: the BR and BV threads (CP_THREAD_CONTROL, a BV read pointer and fence).
constexpr bool has_threads(Generation generation) { return generation >= Generation::A7xx; }
const char* generation_name(Generation generation);

inline constexpr uint32_t kNoRegister = 0xFFFFFFFFu;
// The byte offset of a dword register, for IRegisterSpace.
constexpr uint64_t reg_byte(uint32_t dword_offset) { return uint64_t{dword_offset} * 4; }

// The chip ID: core << 24 | major << 16 | minor << 8 | patch (1.1).
struct ChipId {
  uint8_t core = 0, major = 0, minor = 0, patch = 0;
};
constexpr ChipId decode_chip_id(uint32_t chip_id) {
  return ChipId{static_cast<uint8_t>(chip_id >> 24), static_cast<uint8_t>(chip_id >> 16), static_cast<uint8_t>(chip_id >> 8), static_cast<uint8_t>(chip_id)};
}
// The generation of an A2xx to A7xx part numbered the old way, where the top byte is the generation (2 to 7). Empty for Qualcomm's own numbering
// (top byte 0x43 for gen7_x parts, 0x44 for A8xx, ...), whose generation only the family's chip table knows.
[[nodiscard]] Optional<Generation> generation_of_legacy_chip_id(uint32_t chip_id);

// Facts about one chip that the command-stream code needs. The family unit fills it from its chip table.
struct ChipTraits {
  uint32_t chip_id = 0;
  Generation generation = Generation::A6xx;
  bool has_apriv = false;           // HAS_HW_APRIV: expanded privileged CP accesses, hardware RPTR shadow (5.2, 5.5)
  bool has_gmu = false;             // WPTR writes go through the GMU AHB fence (6)
  bool has_ifpc = false;            // inter-frame power collapse: the progress check cannot read the CP (15.2)
  bool preemption = false;          // several rings with preemption (10.10)
  bool va_4gb_quirk = false;        // per-process VA limited to 4 GiB (9.1)
  bool has_aqe = false;             // AQE image present (13)
  uint32_t preempt_record_kib = 0;  // 0: the default of preemption_record_kib()
  uint8_t max_draw_states = 32;     // 32 or 64 (11.1)
  uint8_t a6xx_gen = 0;             // the A6xx sub-generation (1 to 4) where the family distinguishes them, else 0
};

// The A6xx and A7xx chip IDs that the document names as having APRIV (5.2: the A6xx entries and the two A702-class IDs). Every A7xx and A8xx entry
// of the family tables but two A8xx ones has it too: those come from the family units.
inline constexpr uint32_t kAprivChipIds[] = {0x06020100, 0x06020300, 0x06030500, 0x06050002, 0x06060001, 0x06060300, 0x06090000, 0x07000200, 0x07000400};
bool chip_id_listed_with_apriv(uint32_t chip_id);

// The preemption record size in KiB (10.10): the per-chip table, 4192 KiB for every other chip.
uint32_t preemption_record_kib(uint32_t chip_id);
inline constexpr uint32_t kDefaultPreemptRecordKib = 4192;
inline constexpr uint32_t kA5xxPreemptRecordBytes = 64 * 1024;
inline constexpr uint32_t kPreemptCounterBytes = 64;   // the 16-dword counter area after each record

// How many draw-state groups CP_SET_DRAW_STATE can hold (11.1): 64 on A750 (0x43051401), A753 (0x43051701) and every A8xx, 32 otherwise.
uint8_t draw_state_groups(uint32_t chip_id, Generation generation);
// The width of the GROUP_ID field that goes with it: 5 bits (28:24) or 6 bits (29:24).
constexpr uint8_t draw_state_group_id_bits(uint8_t groups) { return groups > 32 ? 6 : 5; }

// MSM_PARAM_GMEM_BASE (17.1): 0x100000 up to A6xx gen 2, 0 for A6xx gen 3 to A7xx, 64 MiB on A8xx. `a6xx_gen` is ChipTraits::a6xx_gen.
uint64_t gmem_base_parameter(Generation generation, uint8_t a6xx_gen);

// The CP registers of one generation (5.1, 5.3, 5.4, 5.5). Dword offsets; kNoRegister where the generation has none. "64-bit" registers are a
// low/high pair at consecutive offsets.
struct CpRegisters {
  // 5.1 ring and IB registers
  uint32_t rb_base, rb_cntl, rb_rptr_wr, rb_rptr_addr, rb_rptr, rb_wptr;
  bool rb_base_64;                                   // CP_RB_BASE and CP_RB_RPTR_ADDR are 64-bit pairs (A5xx and later)
  uint32_t bv_rb_rptr_addr, bv_rb_rptr;              // A7xx, A8xx
  uint32_t ib1_base, ib1_rem_size, ib2_base, ib2_rem_size;
  bool ib_base_64;
  uint32_t roq_avail_rb, roq_avail_ib1, roq_avail_ib2;   // A6xx and later
  uint32_t scratch_base;                             // CP_SCRATCH(0); A8xx: CP_SCRATCH_GLOBAL(0)
  uint8_t scratch_count;
  uint32_t pipe_scratch_base;                        // A8xx CP_SCRATCH per pipe
  uint8_t pipe_scratch_count;
  uint32_t always_on_counter, always_on_context;     // 64-bit, A6xx and later
  // A8xx LPAC ring
  uint32_t lpac_rb_base, lpac_rb_cntl, lpac_rb_rptr_wr, lpac_rb_rptr_addr, lpac_rb_rptr, lpac_rb_wptr, lpac_smmu_stream_id;
  // 5.3 firmware and control
  uint32_t me_ram_waddr, me_ram_data, pfp_ucode_addr, pfp_ucode_data;   // A2xx to A4xx upload ports
  uint32_t me_instr_base, pfp_instr_base, pfp_me_cntl;                  // A5xx
  uint32_t sqe_instr_base, sqe_cntl;                                    // A6xx and later
  uint32_t aqe_instr_base_0, aqe_instr_base_1, aqe_apriv_cntl;         // A750-class (A7xx offsets) and A8xx
  uint32_t me_cntl;                                  // A2xx to A4xx: bit 28 HALT, 29 BUSY
  uint32_t cp_privilege_cntl;                        // CP_CNTL (A3xx, A4xx, A5xx) or CP_MISC_CNTL (A6xx/A7xx without APRIV, A8xx): bit 0 privileged
  uint32_t wfi_pend_ctr;
  uint32_t debug, queue_thresholds;                  // AXXX
  uint32_t int_cntl, int_status, int_ack;            // A2xx CP interrupt registers
  uint32_t sqe_stat_addr, sqe_stat_data;
  uint32_t apriv_cntl, bv_apriv_cntl, lpac_apriv_cntl;
  uint32_t preempt_threshold;
  // 5.4 interrupt and fault status
  uint32_t interrupt_status;                         // A5xx CP_INTERRUPT_STATUS; A6xx/A7xx 0x823; A8xx CP_INTERRUPT_STATUS_GLOBAL
  uint32_t interrupt_status_pipe;                    // A8xx
  uint32_t hw_fault, protect_status;
  // 5.5 protection
  uint32_t protect_base;                             // CP_PROTECT(0); A8xx CP_PROTECT_GLOBAL(0)
  uint8_t protect_count;
  uint32_t protect_pipe_base;                        // A8xx CP_PROTECT_PIPE(0)
  uint8_t protect_pipe_count;
  uint32_t protect_cntl;                             // CP_PROTECT_CTRL / CP_PROTECT_CNTL; A8xx CP_PROTECT_CNTL_PIPE
};
const CpRegisters& cp_registers(Generation generation);

}  // namespace hardware::adreno_cs
