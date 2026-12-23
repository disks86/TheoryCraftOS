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

// Host test of the Adreno PM4 layer (src/Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoCommandStream: AdrenoCsTables, AdrenoCsGeneration,
// AdrenoCsPm4, AdrenoCsWriter) against docs/Hardware/Qualcomm/AdrenoCommandStream.md: the worked header examples of 10.2, the parity rule computed
// here bit by bit, the detection rules, the per-generation register map of section 5, and the packet forms of 10.3 to 10.11 written out by hand.
#include <stdio.h>
#include <string.h>
#include <vector>
#include "DmaArena.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoCommandStream/AdrenoCsWriter.hpp"

using namespace hardware;
using namespace hardware::adreno_cs;
using drivertest::DmaArena;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

// Odd parity the slow way: count the ones.
uint32_t reference_parity(uint32_t value) {
  uint32_t ones = 0;
  for (uint32_t i = 0; i < 32; ++i) ones += (value >> i) & 1;
  return (ones & 1) ? 0 : 1;
}

const uint32_t kOne[1] = {1};
const uint32_t kTwo[2] = {1, 2};
const uint32_t* seq_one() { return kOne; }
const uint32_t* seq_two() { return kTwo; }

std::vector<uint32_t> words(const List<uint32_t>& list) {
  std::vector<uint32_t> out;
  for (uint64_t i = 0; i < list.count(); ++i) out.push_back(list[i]);
  return out;
}

bool same(const List<uint32_t>& list, std::vector<uint32_t> expected) {
  const std::vector<uint32_t> got = words(list);
  if (got == expected) return true;
  printf("  got:     ");
  for (uint32_t w : got) printf("%08x ", w);
  printf("\n  expected:");
  for (uint32_t w : expected) printf("%08x ", w);
  printf("\n");
  return false;
}

void test_parity_and_examples() {
  for (uint32_t v = 0; v < 0x40000; ++v) {
    if (odd_parity(v) != reference_parity(v)) {
      CHECK(odd_parity(v) == reference_parity(v));
      break;
    }
  }
  CHECK(odd_parity(0xFFFFFFFFu) == reference_parity(0xFFFFFFFFu));
  CHECK(odd_parity(0x80000000u) == 0);
  // The worked examples of 10.2.
  CHECK_EQ(pkt7(op::kCpNop, 0), 0x70108000u);
  CHECK_EQ(pkt7(op::kCpIndirectBuffer, 3), 0x70bf8003u);
  CHECK_EQ(pkt7(op::kCpEventWrite, 4), 0x70460004u);
  CHECK_EQ(pkt7(op::kCpMeInit, 8), 0x70c80008u);
  CHECK_EQ(pkt7(op::kCpSmmuTableUpdate, 4), 0x70d30004u);
  CHECK_EQ(pkt7(op::kCpWaitRegMem, 6), 0x70bc8006u);
  CHECK_EQ(pkt7(op::kCpMemWrite, 5), 0x703d8005u);
  CHECK_EQ(pkt7(op::kCpRegToMem, 3), 0x703e8003u);
  CHECK_EQ(pkt7(op::kCpLoadState4, 11), 0x70b0000bu);
  CHECK_EQ(pkt4(0x885, 1), 0x48088501u);
  CHECK_EQ(pkt3(op::kCpIndirectBufferPfd, 2), 0xc0013700u);
  CHECK_EQ(pkt0(0x57a, 1), 0x0000057au);
  CHECK_EQ(pkt3(op::kCpMeInit, 17), 0xc0104800u);
  CHECK_EQ(pkt0(0x57a, 3, true), 0x0002857au);
  CHECK_EQ(pkt3(op::kCpNop, 1, true), 0xc0001001u);
}

void test_tables() {
  CHECK(kOpcodeCount == 144);
  for (uint32_t i = 1; i < kOpcodeCount; ++i) CHECK(kOpcodes[i - 1].opcode <= kOpcodes[i].opcode);
  // Reused numbers resolve by generation (Opcodes companion).
  CHECK(strcmp(opcode_name(Generation::A6xx, 0x14), "CP_WAIT_MEM_GTE") == 0);
  CHECK(strcmp(opcode_name(Generation::A7xx, 0x14), "CP_WAIT_TIMESTAMP") == 0);
  CHECK(strcmp(opcode_name(Generation::A2xx, 0x17), "IN_IB_PREFETCH_END") == 0);
  CHECK(strcmp(opcode_name(Generation::A8xx, 0x17), "CP_THREAD_CONTROL") == 0);
  CHECK(opcode_name(Generation::A3xx, 0x17) == nullptr);
  CHECK(strcmp(opcode_name(Generation::A6xx, 0x46), "CP_EVENT_WRITE") == 0);
  CHECK(strcmp(opcode_name(Generation::A7xx, 0x46), "CP_EVENT_WRITE7") == 0);
  CHECK(strcmp(opcode_name(Generation::A4xx, 0x74), "CP_WIDE_REG_WRITE") == 0);
  CHECK(strcmp(opcode_name(Generation::A6xx, 0x74), "CP_REG_TO_MEM_OFFSET_MEM") == 0);
  CHECK(strcmp(opcode_name(Generation::A5xx, 0x53), "CP_SMMU_TABLE_UPDATE") == 0);
  CHECK(strcmp(opcode_name(Generation::A3xx, 0x53), "CP_WAIT_REG_GTE") == 0);
  CHECK(opcode_name(Generation::A6xx, 0x7e) == nullptr);
  CHECK(strcmp(event_name(Generation::A6xx, 0x31), "CACHE_INVALIDATE") == 0);
  CHECK(strcmp(event_name(Generation::A7xx, 0x31), "CACHE_CLEAN") == 0);
  CHECK(strcmp(event_name(Generation::A3xx, 0x07), "HLSQ_FLUSH") == 0);
  CHECK(strcmp(event_name(Generation::A2xx, 0x07), "VIZQUERY_START") == 0);
  CHECK(event_name(Generation::A2xx, 0x31) == nullptr);
  CHECK(event::kCacheFlushTs == 4 && event::kPcCcuInvalidateDepth == 0x18 && event::kLrzFlushInvalidate == 0x26);
  // A few packet fields against the companion.
  CHECK(pkt::cp_set_draw_state::kGroupId.shift == 24 && pkt::cp_set_draw_state::kGroupId.bits == 6 && pkt::cp_set_draw_state::kEntryStride == 3);
  CHECK(pkt::cp_indirect_buffer::kIbSize.dword == 2 && pkt::cp_indirect_buffer::kIbSize.bits == 20);
  CHECK(pkt::cp_smmu_table_update::kAsid.place(0x1234) == 0x12340000u);
  CHECK(pkt::cp_event_write7::kWriteEnabled.place(1) == kEvent7WriteEnabled);
  CHECK(pkt::cp_thread_control::kSyncThreads.place(1) == kThreadSync);
  CHECK(enums::cp_thread::kCpSetThreadBoth == kThreadBoth);
  CHECK(enums::cp_cond_function::kWriteEq == static_cast<uint32_t>(Compare::Equal));
  CHECK(kPacketFieldCount > 400);
}

void test_decode() {
  // Every legal type-4 and type-7 header round-trips; flipping one bit of the parity-covered fields is caught.
  for (uint32_t reg : {0u, 1u, 0x885u, 0x3FFFFu, 0x12345u}) {
    for (uint32_t count : {1u, 2u, 63u, 127u}) {
      const PacketHeader h = decode_header(Generation::A6xx, pkt4(reg, count));
      CHECK(h.ok() && h.type == PacketType::Type4 && h.reg == reg && h.count == count && h.total_dwords() == count + 1);
    }
  }
  for (uint32_t opcode = 0; opcode < 0x80; ++opcode) {
    for (uint32_t count : {0u, 1u, 0x3FFFu}) {
      const uint32_t word = pkt7(opcode, count);
      const PacketHeader h = decode_header(Generation::A7xx, word);
      CHECK(h.ok() && h.type == PacketType::Type7 && h.opcode == opcode && h.count == count);
      for (uint32_t bit = 0; bit < 28; ++bit) {
        // Any single flip of bits 27:0 breaks a parity or a reserved bit: none of them may decode as the same header.
        const PacketHeader flipped = decode_header(Generation::A7xx, word ^ (1u << bit));
        CHECK(!flipped.ok());
      }
    }
  }
  // Type-4 single flips of bits 27:0: always caught too (the register and count are covered by parity, bit 26 is reserved).
  for (uint32_t bit = 0; bit < 28; ++bit) CHECK(!decode_header(Generation::A5xx, pkt4(0x885, 1) ^ (1u << bit)).ok());
  // Bit 14 of a type 7 is refused even with the parity recomputed over 15 bits.
  CHECK(decode_header(Generation::A6xx, 0x70100000u | (1u << 14) | (odd_parity(1u << 14) << 15) | (odd_parity(0x10) << 23)).error == HeaderError::ReservedBits);
  // A5xx+: older headers are a generation mistake, other nibbles bad.
  CHECK(decode_header(Generation::A6xx, pkt3(op::kCpNop, 1)).error == HeaderError::WrongGeneration);
  CHECK(decode_header(Generation::A6xx, kPkt2).error == HeaderError::WrongGeneration);
  CHECK(decode_header(Generation::A6xx, 0x00000885u).error == HeaderError::WrongGeneration);
  CHECK(decode_header(Generation::A6xx, 0x50000000u).error == HeaderError::BadTopNibble);
  // A2xx-A4xx.
  PacketHeader h = decode_header(Generation::A3xx, pkt3(op::kCpMeInit, 17));
  CHECK(h.ok() && h.type == PacketType::Type3 && h.opcode == op::kCpMeInit && h.count == 17);
  h = decode_header(Generation::A2xx, pkt0(0x57a, 3, true));
  CHECK(h.ok() && h.type == PacketType::Type0 && h.reg == 0x57a && h.count == 3 && h.same_register);
  CHECK(decode_header(Generation::A4xx, kPkt2).type == PacketType::Type2);
  CHECK(decode_header(Generation::A4xx, kPkt2 | 1).error == HeaderError::BadFiller);
  CHECK(decode_header(Generation::A4xx, pkt3(0x10, 1) | (1u << 15)).error == HeaderError::ReservedBits);
  CHECK(decode_header(Generation::A4xx, pkt3(0x10, 1) | 0x2).error == HeaderError::ReservedBits);
  CHECK(decode_header(Generation::A3xx, 0x40000000u | 0x578).error == HeaderError::Type1);
  CHECK(decode_header(Generation::A3xx, pkt7(op::kCpNop, 0)).error == HeaderError::WrongGeneration);
  CHECK(decode_header(Generation::A3xx, pkt4(0x885, 1)).error == HeaderError::WrongGeneration);
  // Text.
  FixedString<128> text;
  format_header(Generation::A6xx, decode_header(Generation::A6xx, pkt7(op::kCpEventWrite, 4)), text);
  CHECK(text.view().equals(StringView("CP_EVENT_WRITE (0x46) count 4")));
  format_header(Generation::A6xx, decode_header(Generation::A6xx, pkt4(0x885, 1)), text);
  CHECK(text.view().equals(StringView("WRITE 0x885 x1")));
  format_header(Generation::A6xx, decode_header(Generation::A6xx, 0x50000000u), text);
  CHECK(text.view().equals(StringView("INVALID 0x50000000: bad top nibble")));
  format_header(Generation::A2xx, decode_header(Generation::A2xx, pkt0(0x57a, 2, true)), text);
  CHECK(text.view().equals(StringView("WRITE 0x57a x2 (same register)")));
}

void test_registers() {
  const CpRegisters& a2 = cp_registers(Generation::A2xx);
  const CpRegisters& a3 = cp_registers(Generation::A3xx);
  const CpRegisters& a4 = cp_registers(Generation::A4xx);
  const CpRegisters& a5 = cp_registers(Generation::A5xx);
  const CpRegisters& a6 = cp_registers(Generation::A6xx);
  const CpRegisters& a7 = cp_registers(Generation::A7xx);
  const CpRegisters& a8 = cp_registers(Generation::A8xx);
  CHECK(a2.rb_base == 0x1c0 && a2.rb_cntl == 0x1c1 && a2.rb_rptr == 0x1c4 && a2.rb_wptr == 0x1c5 && a2.pfp_ucode_addr == 0xc0 && a2.int_ack == 0x1f4);
  CHECK(a2.cp_privilege_cntl == kNoRegister && a2.protect_base == kNoRegister);
  CHECK(a3.pfp_ucode_addr == 0x1c9 && a3.cp_privilege_cntl == 0x1f4 && a3.protect_base == 0x460 && a3.protect_cntl == 0x45e && a3.int_ack == kNoRegister);
  CHECK(a4.rb_base == 0x200 && a4.ib1_base == 0x206 && a4.scratch_count == 23 && a4.me_cntl == 0x22d && a4.protect_base == 0x240);
  CHECK(a5.rb_base == 0x800 && a5.rb_base_64 && a5.ib1_base == 0xb1f && a5.pfp_me_cntl == 0x832 && a5.protect_count == 32 && a5.protect_cntl == 0x8a0);
  CHECK(a6.ib1_base == 0x928 && a6.scratch_base == 0x883 && a6.sqe_cntl == 0x808 && a6.protect_cntl == 0x84f && a6.rb_rptr_wr == kNoRegister);
  CHECK(a7.rb_rptr_wr == 0x803 && a7.bv_rb_rptr_addr == 0xa98 && a7.bv_apriv_cntl == 0xad0 && a7.aqe_apriv_cntl == 0xb78);
  CHECK(a8.ib1_base == 0x900 && a8.scratch_base == 0x82a && a8.scratch_count == 4 && a8.sqe_instr_base == 0x816 && a8.protect_pipe_base == 0x8a0);
  CHECK(a8.lpac_rb_wptr == 0x812 && a8.lpac_smmu_stream_id == 0x814 && a8.interrupt_status == 0x8b5);
  CHECK(reg_byte(0x885) == 0x2214);
  // Chip facts.
  CHECK(generation_of_legacy_chip_id(0x07030001).value() == Generation::A7xx);
  CHECK(generation_of_legacy_chip_id(0x02000000).value() == Generation::A2xx);
  CHECK(!generation_of_legacy_chip_id(0x43050a01).has_value());
  CHECK(!generation_of_legacy_chip_id(0x44050001).has_value());
  CHECK(!generation_of_legacy_chip_id(0x01000000).has_value());
  CHECK(chip_id_listed_with_apriv(0x06060300) && !chip_id_listed_with_apriv(0x06030001));
  CHECK(preemption_record_kib(0x07030001) == 2860 && preemption_record_kib(0x44070001) == 23088 && preemption_record_kib(0x06030001) == 4192);
  CHECK(draw_state_groups(0x43051401, Generation::A7xx) == 64 && draw_state_groups(0x43050a01, Generation::A7xx) == 32);
  CHECK(draw_state_groups(0x44050001, Generation::A8xx) == 64 && draw_state_group_id_bits(64) == 6 && draw_state_group_id_bits(32) == 5);
  CHECK(gmem_base_parameter(Generation::A5xx, 0) == 0x100000 && gmem_base_parameter(Generation::A6xx, 2) == 0x100000);
  CHECK(gmem_base_parameter(Generation::A6xx, 3) == 0 && gmem_base_parameter(Generation::A7xx, 0) == 0 && gmem_base_parameter(Generation::A8xx, 0) == 64u << 20);
  CHECK(decode_chip_id(0x07030001).core == 7 && decode_chip_id(0x07030001).major == 3 && decode_chip_id(0x07030001).patch == 1);
}

void test_writer(DmaArena& arena) {
  {
    List<uint32_t> s(arena);
    StreamWriter w(Generation::A6xx, s);
    w.write_register(0x885, 0x1234);
    w.event_write(event::kCacheFlushTs, true, 0x1'0000'1004ull, 7);
    w.indirect_buffer(0x2'0000'0000ull, 0x100);
    w.wait_for_idle();
    w.wait_for_me();
    w.where_am_i(0x3000);
    w.set_marker(0x101);
    w.nop(2);
    CHECK(w.ok());
    CHECK(same(s, {0x48088501, 0x1234, 0x70460004, 0x80000004, 0x00001004, 1, 7, 0x70bf8003, 0, 2, 0x100, pkt7(0x26, 0), pkt7(0x13, 0),
                   pkt7(0x62, 2), 0x3000, 0, pkt7(0x65, 1), 0x101, pkt7(0x10, 2), 0, 0}));
    CHECK(w.dwords() == s.count());
  }
  {
    // 10.5 A2xx-A4xx forms: PFD call, type-0 seqno, WFI with 0, CACHE_FLUSH_TS with IRQ and a 32-bit address.
    List<uint32_t> s(arena);
    StreamWriter w(Generation::A3xx, s);
    w.indirect_buffer(0x10000, 0x40);
    w.filler();
    w.write_register(0x57a, 9);
    w.event_write(event::kHlsqFlush);
    w.wait_for_idle();
    w.event_write(event::kCacheFlushTs, true, 0x2004, 9);
    w.nop(0);
    CHECK(w.ok());
    CHECK(same(s, {0xc0013700, 0x10000, 0x40, 0x80000000, 0x0000057a, 9, pkt3(0x46, 1), 7, pkt3(0x26, 1), 0, pkt3(0x46, 3), 0x80000004, 0x2004, 9,
                   0x80000000}));
  }
  {
    // Type-4 splitting at 127 registers, type-0 splitting at 0x4000.
    std::vector<uint32_t> values(300);
    for (uint32_t i = 0; i < 300; ++i) values[i] = i * 3;
    List<uint32_t> s(arena);
    StreamWriter w(Generation::A5xx, s);
    w.write_registers(0x1000, ArrayView<const uint32_t>(values.data(), values.size()));
    CHECK(w.ok() && s.count() == 303);
    CHECK(s[0] == pkt4(0x1000, 127) && s[128] == pkt4(0x1000 + 127, 127) && s[256] == pkt4(0x1000 + 254, 46) && s[257] == 254 * 3);
    std::vector<uint32_t> many(0x4001, 5);
    List<uint32_t> t(arena);
    StreamWriter w0(Generation::A2xx, t);
    w0.write_registers(0x100, ArrayView<const uint32_t>(many.data(), many.size()));
    CHECK(w0.ok() && t.count() == 0x4003 && t[0] == pkt0(0x100, 0x4000) && t[0x4001] == pkt0(0x4100, 1));
  }
  {
    // 10.11 vendor packets (A3xx/A4xx, type 3, 32-bit addresses).
    List<uint32_t> s(arena);
    StreamWriter w(Generation::A3xx, s);
    w.reg_to_scratch(0x57e, 3, 2);
    w.scratch_to_reg(0x2820, 3, 2);
    w.test_two_mems(0x1000, 0x1004, 1);
    w.context_update();
    CHECK(w.ok());
    CHECK(same(s, {pkt3(0x4a, 1), 0x0203057e, pkt3(0x4d, 1), 0x02032820, pkt3(0x71, 3), 0x1000, 0x1004, 1, pkt3(0x5e, 1), 0}));
    List<uint32_t> a4(arena);
    StreamWriter w4(Generation::A4xx, a4);
    w4.context_update();   // A2xx/A3xx only
    CHECK(w4.error() == WriterError::NotInGeneration && a4.count() == 0);
    List<uint32_t> bad(arena);
    StreamWriter wb(Generation::A4xx, bad);
    wb.reg_to_scratch(0x10000, 0, 1);
    CHECK(wb.error() == WriterError::BadArgument && bad.count() == 0);
    List<uint32_t> zero(arena);
    StreamWriter wz(Generation::A3xx, zero);
    wz.scratch_to_reg(0x100, 0, 0);
    CHECK(wz.error() == WriterError::BadArgument);
    List<uint32_t> mis(arena);
    StreamWriter wm(Generation::A2xx, mis);
    wm.test_two_mems(0x1002, 0x1004, 0);
    CHECK(wm.error() == WriterError::BadArgument);
    // The A5xx-and-later CNT meaning is unknown: refused.
    List<uint32_t> late(arena);
    StreamWriter wl(Generation::A6xx, late);
    wl.reg_to_scratch(0x100, 0, 1);
    CHECK(wl.error() == WriterError::NotInGeneration && late.count() == 0);
  }
  {
    // 10.11 Mesa packets (A7xx/A8xx).
    List<uint32_t> s(arena);
    StreamWriter w(Generation::A8xx, s);
    w.wait_for_idle();
    w.cche_invalidate();
    w.barrier();
    w.scope_cntl(true);
    w.scope_cntl(false);
    CHECK(w.ok());
    CHECK(same(s, {pkt7(0x26, 0), pkt7(0x3a, 0), pkt7(0x59, 1), 1, pkt7(0x6c, 1), 1, pkt7(0x6c, 1), 0}));
    List<uint32_t> a7(arena);
    StreamWriter w7(Generation::A7xx, a7);
    w7.barrier();   // A8xx only
    CHECK(w7.error() == WriterError::NotInGeneration && a7.count() == 0);
    List<uint32_t> a6(arena);
    StreamWriter w6(Generation::A6xx, a6);
    w6.cche_invalidate();
    CHECK(w6.error() == WriterError::NotInGeneration);
    List<uint32_t> a6b(arena);
    StreamWriter w6b(Generation::A6xx, a6b);
    w6b.scope_cntl(true);
    CHECK(w6b.error() == WriterError::NotInGeneration);
  }
  {
    // A4xx: registers beyond the type-0 field go through CP_WIDE_REG_WRITE; A3xx refuses them.
    List<uint32_t> s(arena);
    StreamWriter w(Generation::A4xx, s);
    const uint32_t v[2] = {1, 2};
    w.write_registers(0xa008, ArrayView<const uint32_t>(v, 2));
    CHECK(w.ok() && same(s, {pkt3(0x74, 2), 0xa008, 1, pkt3(0x74, 2), 0xa009, 2}));
    List<uint32_t> t(arena);
    StreamWriter w3(Generation::A3xx, t);
    w3.write_register(0xa008, 1);
    CHECK(w3.error() == WriterError::BadArgument && t.count() == 0);
  }
  {
    // A7xx packets of 9.3 and 10.5.
    List<uint32_t> s(arena);
    StreamWriter w(Generation::A7xx, s);
    w.thread_control(kThreadSync | kThreadBr);
    w.wait_timestamp(0x1000, 41);
    w.reset_context_state(0xf);
    w.smmu_table_update(0x12'3456'7000ull, 0, 0, 0);
    const uint32_t seq[1] = {42};
    w.event_write7(0x31, kEvent7WriteEnabled | kEvent7Irq, 0x1004, ArrayView<const uint32_t>(seq, 1));
    w.wait_register(0x123, Compare::Equal, 1, 1, 0);
    w.context_switch_yield(0, 1, 0);
    CHECK(w.ok());
    CHECK(same(s, {pkt7(0x17, 1), 0x80000001, pkt7(0x14, 4), 0, 0x1000, 0, 41, pkt7(0x1f, 1), 0xf, pkt7(0x53, 4), 0x34567000, 0x12, 0, 0,
                   pkt7(0x46, 4), 0x88000031, 0x1004, 0, 42, pkt7(0x3c, 6), 3, 0x123, 0, 1, 1, 0, pkt7(0x6b, 4), 0, 0, 1, 0}));
  }
  {
    // Generation limits and argument checks: nothing is appended, the first error stays.
    List<uint32_t> s(arena);
    StreamWriter w(Generation::A6xx, s);
    w.thread_control(1);
    CHECK(w.error() == WriterError::NotInGeneration && s.count() == 0);
    w.nop(1);
    CHECK(s.count() == 0 && w.error() == WriterError::NotInGeneration);
    List<uint32_t> t(arena);
    StreamWriter a(Generation::A6xx, t);
    a.indirect_buffer(0x1002, 4);
    CHECK(a.error() == WriterError::BadArgument && t.count() == 0);
    List<uint32_t> u(arena);
    StreamWriter b(Generation::A6xx, u);
    b.indirect_buffer(0x1000, kMaxIbDwords + 1);
    CHECK(b.error() == WriterError::BadArgument && u.count() == 0);
    List<uint32_t> v(arena);
    StreamWriter c(Generation::A3xx, v);
    c.mem_write(0x1'0000'0000ull, ArrayView<const uint32_t>(seq_one(), 1));
    CHECK(c.error() == WriterError::BadArgument && v.count() == 0);
    List<uint32_t> x(arena);
    StreamWriter d(Generation::A3xx, x);
    d.event_write(event::kCacheFlushTs, false, 0x1000, 1, true);
    CHECK(d.error() == WriterError::NotInGeneration);
    List<uint32_t> y(arena);
    StreamWriter e(Generation::A7xx, y);
    e.event_write(event::kCacheFlushTs);
    CHECK(e.error() == WriterError::NotInGeneration);
    List<uint32_t> z(arena);
    StreamWriter f(Generation::A5xx, z);
    f.write_registers(kPkt4MaxRegister, ArrayView<const uint32_t>(seq_two(), 2));
    CHECK(f.error() == WriterError::BadArgument && z.count() == 0);
  }
  {
    // A3xx CP_MEM_TO_REG in the vendor form, A5xx in the database form; CP_REG_TO_MEM; CP_REG_RMW; CP_SMMU_TABLE_UPDATE 3-dword form.
    List<uint32_t> s(arena);
    StreamWriter w(Generation::A3xx, s);
    w.mem_to_reg(0x57e, 2, 0x8000);
    w.reg_rmw(0x3800, ~1u, 1);
    w.wait_memory(0x9000, Compare::Equal, 1, 0xffffffff, 0xf);
    CHECK(w.ok() && same(s, {pkt3(0x42, 2), 0x2057e, 0x8000, pkt3(0x21, 3), 0x3800, 0xfffffffe, 1, pkt3(0x3c, 5), 0x13, 0x9000, 1, 0xffffffff, 0xf}));
    List<uint32_t> t(arena);
    StreamWriter v(Generation::A5xx, t);
    v.mem_to_reg(0x100, 4, 0x1'0000'0000ull);
    v.reg_to_mem(0x980, 2, 0x2000, true);
    v.smmu_table_update_3(0xABCD'0012'3456'7000ull, 9);
    CHECK(v.ok() && same(t, {pkt7(0x42, 3), 0x100 | (4u << 19), 0, 1, pkt7(0x3e, 3), 0x980 | (2u << 18) | (1u << 30), 0x2000, 0, pkt7(0x53, 3), 0x34567000,
                             0xABCD0012, 9}));
  }
  {
    // Out of memory at every allocation: the writer reports it and leaves no partial packet.
    for (uint32_t n = 0; n < 8; ++n) {
      arena.fail_after(n);
      List<uint32_t> s(arena);
      StreamWriter w(Generation::A6xx, s);
      std::vector<uint32_t> values(200, 1);
      w.write_registers(0x1000, ArrayView<const uint32_t>(values.data(), values.size()));
      w.mem_write(0x1000, ArrayView<const uint32_t>(values.data(), 100));
      arena.fail_after(UINT32_MAX);
      if (!w.ok()) {
        CHECK(w.error() == WriterError::OutOfMemory);
        // Whatever is in the list is whole packets.
        uint64_t i = 0;
        while (i < s.count()) i += decode_header(Generation::A6xx, s[i]).total_dwords();
        CHECK(i == s.count());
      }
    }
  }
}

}  // namespace

int main() {
  DmaArena arena;
  const uint64_t heap = arena.live_heap_allocations();
  test_parity_and_examples();
  test_tables();
  test_decode();
  test_registers();
  test_writer(arena);
  CHECK(arena.live_heap_allocations() == heap);
  if (g_failed) {
    printf("AdrenoCsPm4Test: %d failed\n", g_failed);
    return 1;
  }
  printf("AdrenoCsPm4Test: all passed\n");
  return 0;
}
