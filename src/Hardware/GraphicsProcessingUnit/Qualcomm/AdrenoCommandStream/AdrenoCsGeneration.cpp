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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoCommandStream/AdrenoCsGeneration.hpp"

namespace hardware::adreno_cs {

const char* generation_name(Generation generation) {
  static constexpr const char* kNames[] = {"A2xx", "A3xx", "A4xx", "A5xx", "A6xx", "A7xx", "A8xx"};
  const uint8_t number = generation_number(generation);
  return uint8_t(number - 2) < 7 ? kNames[number - 2] : "unknown";
}

Optional<Generation> generation_of_legacy_chip_id(uint32_t chip_id) {
  const uint8_t core = static_cast<uint8_t>(chip_id >> 24);
  if (uint8_t(core - 2) >= 6) return Optional<Generation>();   // not 2..7: Qualcomm numbering, or nothing
  return Optional<Generation>(static_cast<Generation>(core));
}

bool chip_id_listed_with_apriv(uint32_t chip_id) {
  bool found = false;
  for (const uint32_t listed : kAprivChipIds) found |= listed == chip_id;
  return found;
}

uint32_t preemption_record_kib(uint32_t chip_id) {
  struct Entry {
    uint32_t chip_id, kib;
  };
  static constexpr Entry kTable[] = {
      {0x07030001, 2860},  {0x43020100, 1536},  {0x43050a01, 4192},  {0x43050c01, 4192},  {0x43030c00, 4192}, {0x43051401, 3572},
      {0x44050001, 13536}, {0x44070001, 23088}, {0x44050a01, 19708}, {0x44051401, 19708}, {0x44010000, 4558}, {0x44060000, 17712},
      {0x44041400, 13564},
  };
  for (const Entry& entry : kTable) {
    if (entry.chip_id == chip_id) return entry.kib;
  }
  return kDefaultPreemptRecordKib;
}

uint8_t draw_state_groups(uint32_t chip_id, Generation generation) {
  const bool wide = generation == Generation::A8xx || chip_id == 0x43051401 || chip_id == 0x43051701;
  return wide ? 64 : 32;
}

uint64_t gmem_base_parameter(Generation generation, uint8_t a6xx_gen) {
  if (generation == Generation::A8xx) return uint64_t{64} << 20;
  if (generation == Generation::A7xx) return 0;
  if (generation == Generation::A6xx && a6xx_gen >= 3) return 0;
  return 0x100000;
}

namespace {

constexpr CpRegisters none() {
  CpRegisters r{};
  r.rb_base = r.rb_cntl = r.rb_rptr_wr = r.rb_rptr_addr = r.rb_rptr = r.rb_wptr = kNoRegister;
  r.bv_rb_rptr_addr = r.bv_rb_rptr = kNoRegister;
  r.ib1_base = r.ib1_rem_size = r.ib2_base = r.ib2_rem_size = kNoRegister;
  r.roq_avail_rb = r.roq_avail_ib1 = r.roq_avail_ib2 = kNoRegister;
  r.scratch_base = r.pipe_scratch_base = kNoRegister;
  r.always_on_counter = r.always_on_context = kNoRegister;
  r.lpac_rb_base = r.lpac_rb_cntl = r.lpac_rb_rptr_wr = r.lpac_rb_rptr_addr = r.lpac_rb_rptr = r.lpac_rb_wptr = r.lpac_smmu_stream_id = kNoRegister;
  r.me_ram_waddr = r.me_ram_data = r.pfp_ucode_addr = r.pfp_ucode_data = kNoRegister;
  r.me_instr_base = r.pfp_instr_base = r.pfp_me_cntl = kNoRegister;
  r.sqe_instr_base = r.sqe_cntl = kNoRegister;
  r.aqe_instr_base_0 = r.aqe_instr_base_1 = r.aqe_apriv_cntl = kNoRegister;
  r.me_cntl = r.cp_privilege_cntl = r.wfi_pend_ctr = r.debug = r.queue_thresholds = kNoRegister;
  r.int_cntl = r.int_status = r.int_ack = kNoRegister;
  r.sqe_stat_addr = r.sqe_stat_data = kNoRegister;
  r.apriv_cntl = r.bv_apriv_cntl = r.lpac_apriv_cntl = r.preempt_threshold = kNoRegister;
  r.interrupt_status = r.interrupt_status_pipe = r.hw_fault = r.protect_status = kNoRegister;
  r.protect_base = r.protect_pipe_base = r.protect_cntl = kNoRegister;
  return r;
}

// A2xx and A3xx share the AXXX block; the differences are noted.
constexpr CpRegisters axxx(bool a3xx) {
  CpRegisters r = none();
  r.rb_base = 0x1c0;
  r.rb_cntl = 0x1c1;
  r.rb_rptr_addr = 0x1c3;
  r.rb_rptr = 0x1c4;
  r.rb_wptr = 0x1c5;
  r.rb_rptr_wr = 0x1c7;
  r.ib1_base = 0x458;
  r.ib1_rem_size = 0x459;
  r.ib2_base = 0x45a;
  r.ib2_rem_size = 0x45b;
  r.scratch_base = 0x578;
  r.scratch_count = 8;
  r.me_ram_waddr = 0x1f8;
  r.me_ram_data = 0x1fa;
  r.pfp_ucode_addr = a3xx ? 0x1c9 : 0xc0;
  r.pfp_ucode_data = a3xx ? 0x1ca : 0xc1;
  r.me_cntl = 0x1f6;
  r.debug = 0x1fc;
  r.queue_thresholds = 0x1d5;
  if (a3xx) {
    r.cp_privilege_cntl = 0x1f4;   // CP_CNTL ([KGSL-8994] a3xx_reg.h); on A2xx 0x1f4 is CP_INT_ACK
    r.wfi_pend_ctr = 0x1f5;
    r.hw_fault = 0x45c;
    r.protect_status = 0x45f;
    r.protect_base = 0x460;
    r.protect_count = 16;
    r.protect_cntl = 0x45e;
  } else {
    r.int_cntl = 0x1f2;
    r.int_status = 0x1f3;
    r.int_ack = 0x1f4;
  }
  return r;
}

constexpr CpRegisters a4xx() {
  CpRegisters r = none();
  r.rb_base = 0x200;
  r.rb_cntl = 0x201;
  r.rb_rptr_addr = 0x203;
  r.rb_rptr = 0x204;
  r.rb_wptr = 0x205;
  r.ib1_base = 0x206;
  r.ib1_rem_size = 0x207;
  r.ib2_base = 0x208;
  r.ib2_rem_size = 0x209;
  r.scratch_base = 0x578;
  r.scratch_count = 23;
  r.me_ram_waddr = 0x225;
  r.me_ram_data = 0x227;
  r.pfp_ucode_addr = 0x223;
  r.pfp_ucode_data = 0x224;
  r.me_cntl = 0x22d;
  r.cp_privilege_cntl = 0x22c;
  r.wfi_pend_ctr = 0x4d2;
  r.debug = 0x22e;
  r.hw_fault = 0x4d8;
  r.protect_status = 0x4da;
  r.protect_base = 0x240;
  r.protect_count = 16;
  r.protect_cntl = 0x250;
  return r;
}

// The A5xx-and-later ring block at 0x800.
constexpr CpRegisters ring800(CpRegisters r) {
  r.rb_base = 0x800;
  r.rb_cntl = 0x802;
  r.rb_rptr_addr = 0x804;
  r.rb_rptr = 0x806;
  r.rb_wptr = 0x807;
  r.rb_base_64 = true;
  r.ib_base_64 = true;
  return r;
}

constexpr CpRegisters a5xx() {
  CpRegisters r = ring800(none());
  r.ib1_base = 0xb1f;
  r.ib1_rem_size = 0xb21;
  r.ib2_base = 0xb22;
  r.ib2_rem_size = 0xb24;
  r.scratch_base = 0xb78;
  r.scratch_count = 8;
  r.me_instr_base = 0x838;
  r.pfp_instr_base = 0x835;
  r.pfp_me_cntl = 0x832;
  r.cp_privilege_cntl = 0x831;
  r.wfi_pend_ctr = 0xb15;
  r.interrupt_status = 0xb18;
  r.hw_fault = 0xb1a;
  r.protect_status = 0xb1c;
  r.protect_base = 0x880;
  r.protect_count = 32;
  r.protect_cntl = 0x8a0;
  return r;
}

constexpr CpRegisters a6xx(bool a7xx) {
  CpRegisters r = ring800(none());
  r.ib1_base = 0x928;
  r.ib1_rem_size = 0x92a;
  r.ib2_base = 0x92b;
  r.ib2_rem_size = 0x92d;
  r.roq_avail_rb = 0x948;
  r.roq_avail_ib1 = 0x949;
  r.roq_avail_ib2 = 0x94a;
  r.scratch_base = 0x883;
  r.scratch_count = 8;
  r.always_on_counter = 0x980;
  r.always_on_context = 0x982;
  r.sqe_instr_base = 0x830;
  r.sqe_cntl = 0x808;
  r.cp_privilege_cntl = 0x840;   // CP_MISC_CNTL, used on chips without APRIV
  r.sqe_stat_addr = 0x908;
  r.sqe_stat_data = 0x909;
  r.apriv_cntl = 0x844;
  r.preempt_threshold = 0x8c0;
  r.interrupt_status = 0x823;
  r.hw_fault = 0x821;
  r.protect_status = 0x824;
  r.protect_base = 0x850;
  r.protect_count = 32;
  r.protect_cntl = 0x84f;
  if (a7xx) {
    r.rb_rptr_wr = 0x803;
    r.bv_rb_rptr_addr = 0xa98;
    r.bv_rb_rptr = 0xa66;
    r.bv_apriv_cntl = 0xad0;
    r.lpac_apriv_cntl = 0xb31;
    r.aqe_instr_base_0 = 0xb70;   // A750-class only ([KGSL-gen8], section 13)
    r.aqe_instr_base_1 = 0xb72;
    r.aqe_apriv_cntl = 0xb78;
  }
  return r;
}

constexpr CpRegisters a8xx() {
  CpRegisters r = ring800(none());
  r.rb_rptr_wr = 0x803;
  r.bv_rb_rptr_addr = 0x808;
  r.bv_rb_rptr = 0x80a;
  r.lpac_rb_base = 0x80b;
  r.lpac_rb_cntl = 0x80d;
  r.lpac_rb_rptr_wr = 0x80e;
  r.lpac_rb_rptr_addr = 0x80f;
  r.lpac_rb_rptr = 0x811;
  r.lpac_rb_wptr = 0x812;
  r.lpac_smmu_stream_id = 0x814;
  r.ib1_base = 0x900;
  r.ib1_rem_size = 0x902;
  r.ib2_base = 0x904;
  r.ib2_rem_size = 0x906;
  r.roq_avail_rb = 0x918;
  r.roq_avail_ib1 = 0x919;
  r.roq_avail_ib2 = 0x91a;
  r.scratch_base = 0x82a;
  r.scratch_count = 4;
  r.pipe_scratch_base = 0x830;
  r.pipe_scratch_count = 5;
  r.always_on_counter = 0x8e7;
  r.always_on_context = 0x8e9;
  r.sqe_instr_base = 0x816;
  r.sqe_cntl = 0x815;
  r.aqe_instr_base_0 = 0x818;
  r.aqe_instr_base_1 = 0x81a;
  r.cp_privilege_cntl = 0x84c;   // CP_MISC_CNTL (database name)
  r.apriv_cntl = 0x84d;          // CP_APRIV_CNTL_PIPE, per pipe through the A8xx pipe aperture
  r.preempt_threshold = 0x8ec;
  r.interrupt_status = 0x8b5;
  r.interrupt_status_pipe = 0x8b7;
  r.protect_status = 0x84f;      // CP_PROTECT_STATUS_PIPE
  r.protect_base = 0x850;
  r.protect_count = 64;
  r.protect_pipe_base = 0x8a0;
  r.protect_pipe_count = 16;
  r.protect_cntl = 0x84e;        // CP_PROTECT_CNTL_PIPE
  return r;
}

constexpr CpRegisters kRegisters[] = {axxx(false), axxx(true), a4xx(), a5xx(), a6xx(false), a6xx(true), a8xx()};

}  // namespace

const CpRegisters& cp_registers(Generation generation) {
  const uint8_t index = static_cast<uint8_t>(generation_number(generation) - 2);
  return kRegisters[index < 7 ? index : 4];
}

}  // namespace hardware::adreno_cs
