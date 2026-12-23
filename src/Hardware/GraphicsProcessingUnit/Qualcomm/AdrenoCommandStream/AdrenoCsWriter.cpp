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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoCommandStream/AdrenoCsWriter.hpp"

namespace hardware::adreno_cs {

const char* writer_error_name(WriterError error) {
  static constexpr const char* kNames[] = {"none", "out of memory", "bad argument", "not in this generation"};
  const uint8_t index = static_cast<uint8_t>(error);
  return index < 4 ? kNames[index] : "unknown";
}

void StreamWriter::undo(uint64_t mark, WriterError error) {
  if (out_.count() > mark) (void)out_.resize(mark);   // shrinking does not allocate
  fail(error);
}

void StreamWriter::address_dwords(uint64_t address) {
  if (uses_pkt4_pkt7(generation_)) {
    (void)push(static_cast<uint32_t>(address));
    (void)push(static_cast<uint32_t>(address >> 32));
  } else {
    (void)push(static_cast<uint32_t>(address));
  }
}

void StreamWriter::packet(uint8_t opcode, ArrayView<const uint32_t> payload) { packet_parts(opcode, payload, ArrayView<const uint32_t>()); }

void StreamWriter::packet_parts(uint8_t opcode, ArrayView<const uint32_t> head, ArrayView<const uint32_t> tail) {
  if (!ok()) [[unlikely]] return;
  const uint64_t limit = uses_pkt4_pkt7(generation_) ? kPkt7MaxCount : kPkt3MaxCount;
  if (!require(head.size() <= limit && tail.size() <= limit - head.size(), WriterError::BadArgument)) [[unlikely]] return;
  const uint32_t count = static_cast<uint32_t>(head.size() + tail.size());
  const uint64_t mark = out_.count();
  if (uses_pkt4_pkt7(generation_)) {
    if (!require(pkt7_fits(opcode, count), WriterError::BadArgument)) [[unlikely]] return;
    if (!push(pkt7(opcode, count))) [[unlikely]] return;
  } else {
    if (!require(pkt3_fits(opcode, count), WriterError::BadArgument)) [[unlikely]] return;
    if (!push(pkt3(opcode, count))) [[unlikely]] return;
  }
  if (!out_.append(head) || !out_.append(tail)) [[unlikely]] undo(mark, WriterError::OutOfMemory);
}

void StreamWriter::predicated_packet(uint8_t opcode, ArrayView<const uint32_t> payload) {
  if (!ok()) [[unlikely]] return;
  if (!at_most(Generation::A4xx)) [[unlikely]] return;
  if (!require(payload.size() <= kPkt3MaxCount && pkt3_fits(opcode, static_cast<uint32_t>(payload.size())), WriterError::BadArgument)) [[unlikely]] return;
  const uint64_t mark = out_.count();
  (void)push(pkt3(opcode, static_cast<uint32_t>(payload.size()), true));
  if (!out_.append(payload)) [[unlikely]] undo(mark, WriterError::OutOfMemory);
}

void StreamWriter::write_registers(uint32_t reg, ArrayView<const uint32_t> values) {
  if (!ok()) [[unlikely]] return;
  if (!require(!values.empty() && values.size() <= 0xFFFFFFFFull, WriterError::BadArgument)) [[unlikely]] return;
  const uint64_t mark = out_.count();
  const uint64_t count = values.size();
  if (uses_pkt4_pkt7(generation_)) {
    if (!require(reg <= kPkt4MaxRegister && count - 1 <= kPkt4MaxRegister - reg, WriterError::BadArgument)) [[unlikely]] return;
    for (uint64_t done = 0; done < count;) {
      const uint32_t chunk = static_cast<uint32_t>(count - done < kPkt4MaxCount ? count - done : kPkt4MaxCount);
      (void)push(pkt4(reg + static_cast<uint32_t>(done), chunk));
      if (!out_.append(values.subview(done, chunk))) [[unlikely]] return undo(mark, WriterError::OutOfMemory);
      done += chunk;
    }
    if (!ok()) [[unlikely]] undo(mark, error_);
    return;
  }
  // A2xx-A4xx: type 0 while the registers fit its 15-bit field; on A4xx the rest one by one with CP_WIDE_REG_WRITE.
  const bool wide = reg > kPkt0MaxRegister || count - 1 > kPkt0MaxRegister - reg;
  if (wide) {
    if (!require(generation_ == Generation::A4xx && reg <= 0xFFFFFFFFu - static_cast<uint32_t>(count - 1), WriterError::BadArgument)) [[unlikely]] return;
    for (uint64_t i = 0; i < count; ++i) {
      (void)push(pkt3(op::kCpWideRegWrite, 2));
      (void)push(reg + static_cast<uint32_t>(i));
      (void)push(values[i]);
    }
    if (!ok()) [[unlikely]] undo(mark, error_);
    return;
  }
  for (uint64_t done = 0; done < count;) {
    const uint32_t chunk = static_cast<uint32_t>(count - done < kPkt0MaxCount ? count - done : kPkt0MaxCount);
    (void)push(pkt0(reg + static_cast<uint32_t>(done), chunk));
    if (!out_.append(values.subview(done, chunk))) [[unlikely]] return undo(mark, WriterError::OutOfMemory);
    done += chunk;
  }
  if (!ok()) [[unlikely]] undo(mark, error_);
}

void StreamWriter::write_register64(uint32_t reg, uint64_t value) {
  const uint32_t values[2] = {static_cast<uint32_t>(value), static_cast<uint32_t>(value >> 32)};
  write_registers(reg, ArrayView<const uint32_t>(values, 2));
}

void StreamWriter::write_same_register(uint32_t reg, ArrayView<const uint32_t> values) {
  if (!ok()) [[unlikely]] return;
  if (!at_most(Generation::A4xx)) [[unlikely]] return;
  if (!require(!values.empty() && values.size() <= kPkt0MaxCount && reg <= kPkt0MaxRegister, WriterError::BadArgument)) [[unlikely]] return;
  const uint64_t mark = out_.count();
  (void)push(pkt0(reg, static_cast<uint32_t>(values.size()), true));
  if (!out_.append(values)) [[unlikely]] undo(mark, WriterError::OutOfMemory);
}

void StreamWriter::nop(uint32_t dwords) {
  if (!ok()) [[unlikely]] return;
  if (dwords == 0 && !uses_pkt4_pkt7(generation_)) return filler();
  if (!require(dwords <= (uses_pkt4_pkt7(generation_) ? kPkt7MaxCount : kPkt3MaxCount), WriterError::BadArgument)) [[unlikely]] return;
  const uint64_t mark = out_.count();
  (void)push(uses_pkt4_pkt7(generation_) ? pkt7(op::kCpNop, dwords) : pkt3(op::kCpNop, dwords));
  for (uint32_t i = 0; i < dwords && ok(); ++i) (void)push(0);
  if (!ok()) [[unlikely]] undo(mark, error_);
}

void StreamWriter::nop_payload(ArrayView<const uint32_t> payload) {
  if (payload.empty()) return nop(0);
  packet(op::kCpNop, payload);
}

void StreamWriter::filler() {
  if (!ok()) [[unlikely]] return;
  if (!at_most(Generation::A4xx)) [[unlikely]] return;
  (void)push(kPkt2);
}

void StreamWriter::wait_for_idle() {
  if (uses_pkt4_pkt7(generation_)) return packet(op::kCpWaitForIdle, ArrayView<const uint32_t>());
  packet(op::kCpWaitForIdle, {0});
}

void StreamWriter::wait_for_me() {
  if (uses_pkt4_pkt7(generation_)) return packet(op::kCpWaitForMe, ArrayView<const uint32_t>());
  packet(op::kCpWaitForMe, {0});
}

void StreamWriter::wait_mem_writes() {
  if (uses_pkt4_pkt7(generation_)) return packet(op::kCpWaitMemWrites, ArrayView<const uint32_t>());
  packet(op::kCpWaitMemWrites, {0});
}

void StreamWriter::wait_register(uint32_t reg, Compare compare, uint32_t reference, uint32_t mask, uint32_t delay, bool signed_compare) {
  if (!ok()) [[unlikely]] return;
  if (uses_pkt4_pkt7(generation_)) {
    if (!require(reg <= kPkt4MaxRegister, WriterError::BadArgument)) [[unlikely]] return;
    const uint32_t control = static_cast<uint32_t>(compare) | (signed_compare ? 1u << 3 : 0u) | (static_cast<uint32_t>(PollSource::Register) << 4);
    return packet(op::kCpWaitRegMem, {control, reg, 0, reference, mask, delay});
  }
  // A2xx-A4xx: bits 2:0 the function, bit 4 "poll memory"; no signed compare.
  if (!require(!signed_compare, WriterError::NotInGeneration)) [[unlikely]] return;
  packet(op::kCpWaitRegMem, {static_cast<uint32_t>(compare), reg, reference, mask, delay});
}

void StreamWriter::wait_memory(uint64_t address, Compare compare, uint32_t reference, uint32_t mask, uint32_t delay, bool signed_compare) {
  if (!ok()) [[unlikely]] return;
  if (!require((address & 3) == 0, WriterError::BadArgument) || !fits_address(address)) [[unlikely]] return;
  if (uses_pkt4_pkt7(generation_)) {
    const uint32_t control = static_cast<uint32_t>(compare) | (signed_compare ? 1u << 3 : 0u) | (static_cast<uint32_t>(PollSource::Memory) << 4);
    return packet(op::kCpWaitRegMem, {control, static_cast<uint32_t>(address), static_cast<uint32_t>(address >> 32), reference, mask, delay});
  }
  if (!require(!signed_compare, WriterError::NotInGeneration)) [[unlikely]] return;
  packet(op::kCpWaitRegMem, {static_cast<uint32_t>(compare) | (1u << 4), static_cast<uint32_t>(address), reference, mask, delay});
}

void StreamWriter::wait_register_equal(uint32_t reg, uint32_t value, uint32_t mask, uint32_t interval) {
  if (!ok() || !at_most(Generation::A4xx)) [[unlikely]] return;
  packet(op::kCpWaitRegEq, {reg, value, mask, interval});
}

void StreamWriter::wait_register_greater_equal(uint32_t reg, uint32_t value, uint32_t mask, uint32_t interval) {
  if (!ok() || !at_most(Generation::A4xx)) [[unlikely]] return;
  packet(op::kCpWaitRegGte, {reg, value, mask, interval});
}

void StreamWriter::wait_timestamp(uint64_t address, uint32_t reference) {
  if (!ok() || !at_least(Generation::A7xx)) [[unlikely]] return;
  if (!require((address & 3) == 0, WriterError::BadArgument)) [[unlikely]] return;
  packet(op::kCpWaitTimestamp, {0, static_cast<uint32_t>(address), static_cast<uint32_t>(address >> 32), reference});
}

void StreamWriter::thread_control(uint32_t value) {
  if (!ok() || !at_least(Generation::A7xx)) [[unlikely]] return;
  packet(op::kCpThreadControl, {value});
}

void StreamWriter::indirect_buffer(uint64_t address, uint32_t dwords) {
  indirect_buffer_with(uses_pkt4_pkt7(generation_) ? op::kCpIndirectBuffer : op::kCpIndirectBufferPfd, address, dwords);
}

void StreamWriter::indirect_buffer_with(uint8_t opcode, uint64_t address, uint32_t dwords) {
  if (!ok()) [[unlikely]] return;
  const bool call = opcode == op::kCpIndirectBuffer || opcode == op::kCpIndirectBufferPfd;
  if (!require(call, WriterError::BadArgument)) [[unlikely]] return;
  if (!require((address & 3) == 0 && dwords >= 1 && dwords <= kMaxIbDwords, WriterError::BadArgument) || !fits_address(address)) [[unlikely]] return;
  if (uses_pkt4_pkt7(generation_)) return packet(opcode, {static_cast<uint32_t>(address), static_cast<uint32_t>(address >> 32), dwords});
  packet(opcode, {static_cast<uint32_t>(address), dwords});
}

void StreamWriter::indirect_buffer_chain(uint64_t address, uint32_t dwords) {
  if (!ok() || !at_least(Generation::A5xx)) [[unlikely]] return;
  if (!require((address & 3) == 0 && dwords >= 1 && dwords <= kMaxIbDwords, WriterError::BadArgument)) [[unlikely]] return;
  packet(op::kCpIndirectBufferChain, {static_cast<uint32_t>(address), static_cast<uint32_t>(address >> 32), dwords});
}

void StreamWriter::mem_write(uint64_t address, ArrayView<const uint32_t> values) {
  if (!ok()) [[unlikely]] return;
  const uint64_t address_words = uses_pkt4_pkt7(generation_) ? 2 : 1;
  const uint64_t limit = uses_pkt4_pkt7(generation_) ? kPkt7MaxCount : kPkt3MaxCount;
  if (!require((address & 3) == 0 && !values.empty() && values.size() <= limit - address_words, WriterError::BadArgument) || !fits_address(address)) [[unlikely]]
    return;
  const uint64_t mark = out_.count();
  const uint32_t count = static_cast<uint32_t>(values.size() + address_words);
  (void)push(uses_pkt4_pkt7(generation_) ? pkt7(op::kCpMemWrite, count) : pkt3(op::kCpMemWrite, count));
  address_dwords(address);
  if (!ok() || !out_.append(values)) [[unlikely]] undo(mark, WriterError::OutOfMemory);
}

void StreamWriter::reg_to_mem(uint32_t reg, uint32_t count, uint64_t address, bool read_64, bool accumulate) {
  if (!ok()) [[unlikely]] return;
  if (!require(reg <= 0x3FFFF && count >= 1 && count <= 0xFFF && (address & 3) == 0, WriterError::BadArgument) || !fits_address(address)) [[unlikely]] return;
  const uint32_t control = reg | (count << 18) | (read_64 ? 1u << 30 : 0u) | (accumulate ? 1u << 31 : 0u);
  if (uses_pkt4_pkt7(generation_)) return packet(op::kCpRegToMem, {control, static_cast<uint32_t>(address), static_cast<uint32_t>(address >> 32)});
  packet(op::kCpRegToMem, {control, static_cast<uint32_t>(address)});
}

void StreamWriter::mem_to_reg(uint32_t reg, uint32_t count, uint64_t address, bool one_register) {
  if (!ok()) [[unlikely]] return;
  if (!require((address & 3) == 0, WriterError::BadArgument) || !fits_address(address)) [[unlikely]] return;
  if (generation_ == Generation::A3xx || generation_ == Generation::A4xx) {
    // The vendor driver's form for these two generations (10.11): count in bits 31:16 (1 or 2), register in the low bits.
    if (!require(!one_register && reg <= 0xFFFF && (count == 1 || count == 2), WriterError::BadArgument)) [[unlikely]] return;
    return packet(op::kCpMemToReg, {(count << 16) | reg, static_cast<uint32_t>(address)});
  }
  if (!require(reg <= 0x3FFFF && count >= 1 && count <= 0x7FF, WriterError::BadArgument)) [[unlikely]] return;
  const uint32_t control = reg | (one_register ? 1u << 18 : 0u) | (count << 19);
  if (uses_pkt4_pkt7(generation_)) return packet(op::kCpMemToReg, {control, static_cast<uint32_t>(address), static_cast<uint32_t>(address >> 32)});
  packet(op::kCpMemToReg, {control, static_cast<uint32_t>(address)});
}

void StreamWriter::reg_rmw(uint32_t reg, uint32_t and_mask, uint32_t or_value) {
  if (!ok()) [[unlikely]] return;
  if (!require(reg <= 0x3FFFF, WriterError::BadArgument)) [[unlikely]] return;
  packet(op::kCpRegRmw, {reg, and_mask, or_value});
}

void StreamWriter::reg_write_no_context(uint32_t reg, uint32_t value) {
  if (!ok() || !at_most(Generation::A4xx)) [[unlikely]] return;
  packet(op::kCpRegWrNoCtxt, {reg, value});
}

void StreamWriter::where_am_i(uint64_t address) {
  if (!ok() || !at_least(Generation::A5xx)) [[unlikely]] return;
  if (!require((address & 3) == 0, WriterError::BadArgument)) [[unlikely]] return;
  packet(op::kCpWhereAmI, {static_cast<uint32_t>(address), static_cast<uint32_t>(address >> 32)});
}

void StreamWriter::event_write(uint8_t event, bool irq, uint64_t address, uint32_t value, bool timestamp_64) {
  if (!ok() || !at_most(Generation::A6xx)) [[unlikely]] return;
  // Bit 30 is defined for A5xx and later only (10.6).
  if (!require(!timestamp_64 || uses_pkt4_pkt7(generation_), WriterError::NotInGeneration)) [[unlikely]] return;
  const uint32_t control = event | (timestamp_64 ? kEventTimestamp64 : 0u) | (irq ? kEventIrq : 0u);
  if (address == 0) return packet(op::kCpEventWrite, {control});
  if (!require((address & 3) == 0, WriterError::BadArgument) || !fits_address(address)) [[unlikely]] return;
  if (uses_pkt4_pkt7(generation_)) return packet(op::kCpEventWrite, {control, static_cast<uint32_t>(address), static_cast<uint32_t>(address >> 32), value});
  packet(op::kCpEventWrite, {control, static_cast<uint32_t>(address), value});
}

void StreamWriter::event_write7(uint8_t event, uint32_t flags, uint64_t address, ArrayView<const uint32_t> payload) {
  if (!ok() || !at_least(Generation::A7xx)) [[unlikely]] return;
  if (!require((flags & 0xFFu) == 0 && payload.size() <= 2 && (address & 3) == 0, WriterError::BadArgument)) [[unlikely]] return;
  uint32_t words[5] = {event | flags, static_cast<uint32_t>(address), static_cast<uint32_t>(address >> 32), 0, 0};
  for (uint64_t i = 0; i < payload.size(); ++i) words[3 + i] = payload[i];
  packet(op::kCpEventWrite7, ArrayView<const uint32_t>(words, 3 + payload.size()));
}

void StreamWriter::event_write7_no_data(uint8_t event, uint32_t flags) {
  if (!ok() || !at_least(Generation::A7xx)) [[unlikely]] return;
  if (!require((flags & (0xFFu | kEvent7WriteEnabled)) == 0, WriterError::BadArgument)) [[unlikely]] return;
  packet(op::kCpEventWrite7, {event | flags});
}

void StreamWriter::set_protected_mode(bool on) { packet(op::kCpSetProtectedMode, {on ? 1u : 0u}); }

void StreamWriter::set_secure_mode(bool on) { packet(op::kCpSetSecureMode, {on ? 1u : 0u}); }

void StreamWriter::set_marker(uint32_t value) {
  if (!ok() || !at_least(Generation::A6xx)) [[unlikely]] return;
  packet(op::kCpSetMarker, {value});
}

void StreamWriter::reset_context_state(uint32_t bits) {
  if (!ok() || !at_least(Generation::A7xx)) [[unlikely]] return;
  if (!require(bits <= 0xF, WriterError::BadArgument)) [[unlikely]] return;
  packet(op::kCpResetContextState, {bits});
}

void StreamWriter::smmu_table_update(uint64_t ttbr0, uint16_t asid, uint32_t contextidr, uint32_t context_bank) {
  if (!ok() || !at_least(Generation::A5xx)) [[unlikely]] return;
  if (!require(ttbr0 < (uint64_t{1} << 48), WriterError::BadArgument)) [[unlikely]] return;
  packet(op::kCpSmmuTableUpdate, {static_cast<uint32_t>(ttbr0), static_cast<uint32_t>((ttbr0 >> 32) & 0xFFFF) | (uint32_t{asid} << 16), contextidr, context_bank});
}

void StreamWriter::smmu_table_update_3(uint64_t ttbr0_with_asid, uint32_t context_id) {
  if (!ok() || !at_least(Generation::A5xx)) [[unlikely]] return;
  packet(op::kCpSmmuTableUpdate, {static_cast<uint32_t>(ttbr0_with_asid), static_cast<uint32_t>(ttbr0_with_asid >> 32), context_id});
}

void StreamWriter::context_switch_yield(uint64_t address, uint32_t third, uint32_t interrupt) {
  if (!ok() || !at_least(Generation::A5xx)) [[unlikely]] return;
  if (!require((address & 3) == 0, WriterError::BadArgument)) [[unlikely]] return;
  packet(op::kCpContextSwitchYield, {static_cast<uint32_t>(address), static_cast<uint32_t>(address >> 32), third, interrupt});
}

void StreamWriter::invalidate_state(uint32_t mask) { packet(op::kCpInvalidateState, {mask}); }

namespace {

// The [KGSL-8994] scratch-RAM word: count 31:24, index 23:16, register 15:0.
constexpr uint32_t scratch_word(uint32_t reg, uint32_t scratch_index, uint32_t count) { return (count << 24) | (scratch_index << 16) | reg; }

}  // namespace

void StreamWriter::reg_to_scratch(uint32_t reg, uint32_t scratch_index, uint32_t count) {
  if (!ok() || !require_generation(Generation::A3xx, Generation::A4xx)) [[unlikely]] return;
  if (!require(reg <= 0xFFFF && scratch_index <= 0xFF && count >= 1 && count <= 0xFF, WriterError::BadArgument)) [[unlikely]] return;
  packet(op::kCpRegToScratch, {scratch_word(reg, scratch_index, count)});
}

void StreamWriter::scratch_to_reg(uint32_t reg, uint32_t scratch_index, uint32_t count) {
  if (!ok() || !require_generation(Generation::A3xx, Generation::A4xx)) [[unlikely]] return;
  if (!require(reg <= 0xFFFF && scratch_index <= 0xFF && count >= 1 && count <= 0xFF, WriterError::BadArgument)) [[unlikely]] return;
  packet(op::kCpScratchToReg, {scratch_word(reg, scratch_index, count)});
}

void StreamWriter::test_two_mems(uint32_t address_a, uint32_t address_b, uint32_t value) {
  if (!ok() || !at_most(Generation::A4xx)) [[unlikely]] return;
  if (!require(((address_a | address_b) & 3) == 0, WriterError::BadArgument)) [[unlikely]] return;
  packet(op::kCpTestTwoMems, {address_a, address_b, value});
}

void StreamWriter::context_update() {
  if (!ok() || !at_most(Generation::A3xx)) [[unlikely]] return;
  packet(op::kCpContextUpdate, {0});
}

void StreamWriter::cche_invalidate() {
  if (!ok() || !at_least(Generation::A7xx)) [[unlikely]] return;
  packet(op::kCpCcheInvalidate, ArrayView<const uint32_t>());
}

void StreamWriter::barrier() {
  if (!ok() || !at_least(Generation::A8xx)) [[unlikely]] return;
  packet(op::kCpBarrier, {1});
}

void StreamWriter::scope_cntl(bool disable_preemption) {
  if (!ok() || !at_least(Generation::A7xx)) [[unlikely]] return;
  packet(op::kCpScopeCntl, {pkt::cp_scope_cntl::kDisablePreemption.place(disable_preemption) |
                            pkt::cp_scope_cntl::kScope.place(enums::cp_scope::kInterrupts)});
}

}  // namespace hardware::adreno_cs
