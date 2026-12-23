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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoCommandStream/AdrenoCsSubmit.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoCommandStream/AdrenoCsTables.hpp"

namespace hardware::adreno_cs {

namespace {

constexpr uint32_t lo(uint64_t v) { return static_cast<uint32_t>(v); }
constexpr uint32_t hi(uint64_t v) { return static_cast<uint32_t>(v >> 32); }

// Little-endian stores into device memory (the GPU reads its records little-endian).
void store32(ByteView view, uint64_t offset, uint32_t value) {
  for (uint32_t i = 0; i < 4; ++i) view[offset + i] = static_cast<uint8_t>(value >> (8 * i));
}
void store64(ByteView view, uint64_t offset, uint64_t value) {
  store32(view, offset, lo(value));
  store32(view, offset + 4, hi(value));
}

bool reg_ok(uint32_t reg) { return reg != kNoRegister && reg <= kPkt4MaxRegister; }

}  // namespace

// --- 10.7 ---

void cond_exec(StreamWriter& out, uint64_t bool_address, uint64_t timestamp_address, uint32_t active_timestamp, uint32_t dwords) {
  if (!out.ok() || !out.require_generation(Generation::A5xx)) [[unlikely]] return;
  if (((bool_address | timestamp_address) & 3) != 0) [[unlikely]] return out.reject(WriterError::BadArgument);
  out.packet(op::kCpCondExec, {lo(bool_address), hi(bool_address), lo(timestamp_address), hi(timestamp_address), active_timestamp, dwords});
}

void cond_exec_a3xx(StreamWriter& out, uint32_t flag_address, uint32_t second_address, uint32_t reference, uint32_t dwords) {
  if (!out.ok() || !out.require_generation(Generation::A3xx, Generation::A4xx)) [[unlikely]] return;
  if (((flag_address | second_address) & 3) != 0) [[unlikely]] return out.reject(WriterError::BadArgument);
  out.packet(op::kCpCondExec, {flag_address, second_address, reference, dwords});
}

void cond_reg_exec_predicate(StreamWriter& out, uint32_t pred_bit, uint32_t dwords) {
  if (!out.ok() || !out.require_generation(Generation::A5xx)) [[unlikely]] return;
  if (pred_bit > 31 || dwords > 0xFFFFFF) [[unlikely]] return out.reject(WriterError::BadArgument);
  out.packet(op::kCpCondRegExec, {pkt::cp_cond_reg_exec::kPredBit.place(pred_bit) | pkt::cp_cond_reg_exec::kMode.place(enums::compare_mode::kPredTest),
                                  dwords});
}

void cond_reg_exec_compare(StreamWriter& out, uint32_t reg0, uint32_t reg1, uint32_t dwords) {
  if (!out.ok() || !out.require_generation(Generation::A3xx)) [[unlikely]] return;
  if (reg0 > 0x3FFFF || reg1 > 0x3FFFF || dwords > 0xFFFFFF) [[unlikely]] return out.reject(WriterError::BadArgument);
  out.packet(op::kCpCondRegExec, {reg0 | pkt::cp_cond_reg_exec::kMode.place(enums::compare_mode::kRegCompare), reg1, dwords});
}

void cond_reg_exec_render_mode(StreamWriter& out, bool binning, bool gmem, bool sysmem, uint32_t dwords) {
  if (!out.ok() || !out.require_generation(Generation::A6xx)) [[unlikely]] return;
  if (dwords > 0xFFFFFF) [[unlikely]] return out.reject(WriterError::BadArgument);
  using namespace pkt::cp_cond_reg_exec;
  out.packet(op::kCpCondRegExec, {kBinning.place(binning) | kGmem.place(gmem) | kSysmem.place(sysmem) | kMode.place(enums::compare_mode::kRenderMode),
                                  dwords});
}

void cond_reg_exec_thread(StreamWriter& out, uint32_t threads, uint32_t dwords) {
  if (!out.ok() || !out.require_generation(Generation::A7xx)) [[unlikely]] return;
  if (threads == 0 || threads > kThreadBoth || dwords > 0xFFFFFF) [[unlikely]] return out.reject(WriterError::BadArgument);
  using namespace pkt::cp_cond_reg_exec;
  out.packet(op::kCpCondRegExec, {kBr.place((threads & kThreadBr) != 0) | kBv.place((threads & kThreadBv) != 0) |
                                      kMode.place(enums::compare_mode::kThreadMode),
                                  dwords});
}

void reg_test(StreamWriter& out, uint32_t reg, uint32_t bit) {
  if (!out.ok() || !out.require_generation(Generation::A5xx)) [[unlikely]] return;
  if (reg > 0x3FFFF || bit > 31) [[unlikely]] return out.reject(WriterError::BadArgument);
  out.packet(op::kCpRegTest, {pkt::cp_reg_test::kReg.place(reg) | pkt::cp_reg_test::kBit.place(bit)});
}

void cond_write(StreamWriter& out, Compare compare, bool poll_memory, uint64_t poll, uint32_t reference, uint32_t mask, uint64_t write_address,
                uint32_t value) {
  if (!out.ok() || !out.require_generation(Generation::A2xx)) [[unlikely]] return;
  if ((write_address & 3) != 0 || (poll_memory && (poll & 3) != 0) || (!poll_memory && poll > 0x3FFFF)) [[unlikely]] {
    return out.reject(WriterError::BadArgument);
  }
  const uint32_t control = static_cast<uint32_t>(compare) | (poll_memory ? 1u << 4 : 0u) | (1u << 8);   // write to memory
  if (uses_pkt4_pkt7(out.generation())) {
    out.packet(op::kCpCondWrite5, {control, lo(poll), hi(poll), reference, mask, lo(write_address), hi(write_address), value});
    return;
  }
  if (poll > 0xFFFFFFFFull || write_address > 0xFFFFFFFFull) [[unlikely]] return out.reject(WriterError::BadArgument);
  out.packet(op::kCpCondWrite, {control, lo(poll), reference, mask, lo(write_address), value});
}

void wait_mem_gte(StreamWriter& out, uint64_t address, uint32_t reference) {
  if (!out.ok() || !out.require_generation(Generation::A6xx, Generation::A6xx)) [[unlikely]] return;
  if ((address & 3) != 0) [[unlikely]] return out.reject(WriterError::BadArgument);
  out.packet(op::kCpWaitMemGte, {0, lo(address), hi(address), reference});
}

void set_pseudo_regs(StreamWriter& out, ArrayView<const PseudoReg> regs) {
  if (!out.ok() || !out.require_generation(Generation::A6xx)) [[unlikely]] return;
  if (regs.empty() || regs.size() > pkt::cp_set_pseudo_reg::kEntryRepeats) [[unlikely]] return out.reject(WriterError::BadArgument);
  uint32_t words[3 * pkt::cp_set_pseudo_reg::kEntryRepeats];
  uint32_t n = 0;
  for (const PseudoReg& r : regs) {
    if (r.id > 0x7FF) [[unlikely]] return out.reject(WriterError::BadArgument);
    words[n++] = r.id;
    words[n++] = lo(r.value);
    words[n++] = hi(r.value);
  }
  out.packet(op::kCpSetPseudoReg, ArrayView<const uint32_t>(words, n));
}

void set_amble(StreamWriter& out, uint64_t address, uint32_t dwords, uint32_t type) {
  if (!out.ok() || !out.require_generation(Generation::A6xx)) [[unlikely]] return;
  if ((address & 3) != 0 || dwords > 0xFFFFF || type > 3) [[unlikely]] return out.reject(WriterError::BadArgument);
  out.packet(op::kCpSetAmble, {lo(address), hi(address), pkt::cp_set_amble::kDwords.place(dwords) | pkt::cp_set_amble::kType.place(type)});
}

// --- 9.3 ---

void emit_pagetable_switch(StreamWriter& out, const PageTableSwitch& p) {
  if (!out.ok()) [[unlikely]] return;
  if (p.generation != out.generation() || !out.require_generation(Generation::A5xx) || p.memptrs == nullptr || !p.memptrs->valid()) [[unlikely]] {
    return out.reject(WriterError::BadArgument);
  }
  const uint64_t ttbr = p.ttbr0 | uint64_t{p.asid} << 48;
  const uint32_t record[] = {lo(ttbr), hi(ttbr), p.context_seqno};
  const uint64_t ttbr_slot = p.memptrs->address_of(kMemptrsTtbr0);
  // 9.3.1: A5xx, and A6xx without APRIV in the vendor driver's form.
  if (p.generation == Generation::A5xx || (p.generation == Generation::A6xx && !p.has_apriv && p.form == TableUpdateForm::Kgsl3)) {
    if (p.form == TableUpdateForm::Kgsl3) out.smmu_table_update_3(ttbr, p.context_seqno);
    else out.smmu_table_update(p.ttbr0, p.asid, 0, 0);
    const uint32_t privilege = cp_registers(p.generation).cp_privilege_cntl;
    const bool toggle = !p.has_apriv;
    if (toggle && !reg_ok(privilege)) [[unlikely]] return out.reject(WriterError::BadArgument);
    if (toggle) {
      out.wait_for_idle();
      out.wait_for_me();
      out.write_register(privilege, 1);
    }
    out.mem_write(ttbr_slot, ArrayView<const uint32_t>(record, 3));
    if (toggle) {
      out.wait_for_idle();
      out.wait_for_me();
      out.write_register(privilege, 0);
    }
    return;
  }
  const bool threads = has_threads(p.generation);
  if (!p.sysprof && (!reg_ok(p.perfctr_sram_init_cmd) || !reg_ok(p.perfctr_sram_init_status) ||
                     (p.generation >= Generation::A8xx && !reg_ok(p.slice_perfctr_sram_init_cmd)))) [[unlikely]] {
    return out.reject(WriterError::BadArgument);
  }
  // Step 1 (A7xx+).
  if (threads) {
    out.wait_timestamp(p.memptrs->address_of(kMemptrsFence), p.submit_seqno - 1);
    out.thread_control(kThreadSync | kThreadBoth);
    out.reset_context_state(0xF);
    out.thread_control(kThreadSync | kThreadBoth);
    out.event_write7_no_data(event::kLrzFlushInvalidate, 0);
    out.thread_control(kThreadSync | kThreadBr);
  }
  // Step 2.
  if (!p.sysprof) {
    if (p.generation == Generation::A6xx) out.set_protected_mode(false);
    out.write_register(p.perfctr_sram_init_cmd, 1);
    if (p.generation >= Generation::A8xx) out.write_register(p.slice_perfctr_sram_init_cmd, 1);
  }
  // Step 3.
  if (p.form == TableUpdateForm::Kgsl3) out.smmu_table_update_3(ttbr, p.context_seqno);
  else out.smmu_table_update(p.ttbr0, p.asid, 0, 0);
  // Step 4.
  out.mem_write(ttbr_slot, ArrayView<const uint32_t>(record, 3));
  // Step 5.
  if (threads) out.thread_control(kThreadSync | kThreadBr);
  // Step 6: event 0x31 (CACHE_INVALIDATE on A6xx, CACHE_CLEAN from A7xx).
  if (threads) out.event_write7_no_data(event::kCacheInvalidate, 0);
  else out.event_write(event::kCacheInvalidate);
  // Step 7.
  if (!p.sysprof) {
    out.wait_register(p.perfctr_sram_init_status, Compare::Equal, 1, 1, 0);
    if (p.generation == Generation::A6xx) out.set_protected_mode(true);
  }
}

void emit_legacy_smmu_switch(StreamWriter& out, const LegacySmmuSwitch& p) {
  if (!out.ok()) [[unlikely]] return;
  if (p.generation != out.generation() || !out.require_generation(Generation::A3xx, Generation::A4xx)) [[unlikely]] return;
  if ((p.window_base_bytes & 3) != 0 || p.nop_ib_address == 0 || p.context_bank > 0xFF) [[unlikely]] return out.reject(WriterError::BadArgument);
  const bool a4xx = p.generation == Generation::A4xx;
  const CpRegisters& cp = cp_registers(p.generation);
  const uint32_t bank = (p.window_base_bytes + p.context_bank * 0x1000u) / 4;
  constexpr uint32_t kTtbr0 = 0x20 / 4, kTlbiAll = 0x618 / 4, kTlbSync = 0x7f0 / 4, kTlbStatus = 0x7f4 / 4;
  constexpr uint32_t kInterval = 0xf, kAll = 0xFFFFFFFFu;
  auto write = [&](uint32_t reg, uint32_t value) {
    if (a4xx) out.packet(op::kCpWideRegWrite, {reg, value});
    else out.reg_write_no_context(reg, value);
  };
  auto wait_equal = [&](uint32_t reg, uint32_t value, uint32_t mask) {
    if (a4xx) {
      out.wait_register(reg, Compare::Equal, value, mask, kInterval);
      out.set_protected_mode(false);   // CP_WAIT_REG_MEM turned protection back on (10.7)
    } else {
      out.wait_register_equal(reg, value, mask, kInterval);
    }
  };
  if (a4xx) {
    out.wait_for_idle();
    out.wait_for_me();
    out.write_register(cp.cp_privilege_cntl, 1);
  }
  // 1.
  out.wait_for_me();
  out.indirect_buffer_with(op::kCpIndirectBufferPfe, p.nop_ib_address, 2);
  out.wait_for_idle();
  out.wait_for_idle();
  if (!a4xx) out.wait_for_me();
  // 2.
  wait_equal(cp.wfi_pend_ctr, 1, kAll);
  // 3.
  out.reg_rmw(kVbifHaltCtrl0, ~1u, 1);
  wait_equal(kVbifHaltCtrl1, 1, kAll);
  // 4.
  const uint64_t ttbr0 = (p.default_ttbr0 & ~kLegacyTtbr0TableMask) | (p.table & kLegacyTtbr0TableMask);
  write(bank + kTtbr0, lo(ttbr0));
  if (p.write_high) write(bank + kTtbr0 + 1, hi(ttbr0));
  // 5.
  out.reg_rmw(kVbifHaltCtrl0, ~1u, 0);
  out.wait_for_me();
  // 6.
  write(bank + kTlbiAll, 1);
  write(bank + kTlbSync, 0);
  wait_equal(bank + kTlbStatus, 0, 1);
  out.wait_for_me();
  // 7.
  out.wait_for_idle();
  if (!a4xx) out.wait_for_me();
  out.invalidate_state(0x7fff);
  if (a4xx) {
    out.wait_for_idle();
    out.wait_for_me();
    out.write_register(cp.cp_privilege_cntl, 0);
  }
}

// --- 10.5 ---

bool build_kernel_postamble(uint32_t sram_init_cmd, uint32_t sram_init_status, bool sysprof, uint32_t (&out)[kKernelPostambleDwords]) {
  if (!reg_ok(sram_init_cmd) || !reg_ok(sram_init_status)) [[unlikely]] return false;
  const uint32_t words[kKernelPostambleDwords] = {
      sysprof ? pkt7(op::kCpNop, kKernelPostambleDwords - 1) : pkt7(op::kCpRegRmw, 3), sram_init_cmd, 0, 1,
      pkt7(op::kCpWaitRegMem, 6), static_cast<uint32_t>(Compare::Equal), sram_init_status, 0, 1, 1, 0};
  for (uint32_t i = 0; i < kKernelPostambleDwords; ++i) out[i] = words[i];
  return true;
}

void emit_preemption_setup(StreamWriter& out, uint64_t preempt_record, uint64_t kernel_postamble) {
  if (!out.ok() || !out.require_generation(Generation::A6xx)) [[unlikely]] return;
  if (preempt_record == 0) [[unlikely]] return out.reject(WriterError::BadArgument);
  const PseudoReg regs[] = {{enums::pseudo_reg::kSmmuInfo, 0},
                            {enums::pseudo_reg::kNonSecureSaveAddr, preempt_record},
                            {enums::pseudo_reg::kNonPrivSaveAddr, 0},
                            {enums::pseudo_reg::kCounter, 0}};
  set_pseudo_regs(out, ArrayView<const PseudoReg>(regs, 4));
  if (out.generation() >= Generation::A7xx) {
    if (kernel_postamble == 0) [[unlikely]] return out.reject(WriterError::BadArgument);
    set_amble(out, kernel_postamble, kKernelPostambleDwords, enums::amble_type::kKmdAmbleType);
  }
}

void emit_preemption_start(StreamWriter& out, const PreemptStart& p) {
  if (!out.ok() || p.generation != out.generation() || !out.require_generation(Generation::A6xx)) [[unlikely]] return;
  out.set_protected_mode(false);
  emit_preemption_setup(out, p.preempt_record, p.kernel_postamble);
  out.context_switch_yield(0, 1, 0);
}

SubmitEmitted emit_submit(StreamWriter& out, const SubmitParams& p) {
  SubmitEmitted result;
  if (!out.ok()) [[unlikely]] return result;
  if (p.generation != out.generation() || p.memptrs == nullptr || !p.memptrs->valid() || p.ring_count == 0) [[unlikely]] {
    out.reject(WriterError::BadArgument);
    return result;
  }
  const CpRegisters& cp = cp_registers(p.generation);
  const Memptrs& m = *p.memptrs;
  const uint32_t scratch2 = cp.scratch_base + 2;
  for (const SubmitCmd& cmd : p.cmds) {
    if (cmd.dwords == 0 || cmd.dwords > kMaxIbDwords || (cmd.address & 3) != 0) [[unlikely]] {
      out.reject(WriterError::BadArgument);
      return result;
    }
  }

  // --- A2xx to A4xx ---
  if (p.generation <= Generation::A4xx) {
    for (const SubmitCmd& cmd : p.cmds) {
      if (!cmd_is_called(cmd.type, p.same_context)) continue;
      out.indirect_buffer(cmd.address, cmd.dwords);
      if (p.generation >= Generation::A3xx) out.filler();
    }
    out.write_register(scratch2, p.seqno);
    if (p.generation == Generation::A3xx) out.event_write(event::kHlsqFlush);
    out.wait_for_idle();
    out.event_write(event::kCacheFlushTs, true, m.address_of(kMemptrsFence), p.seqno);
    return result;
  }

  const bool where_am_i = !p.has_apriv && p.firmware_where_am_i && p.rptr_shadow != 0 && p.generation <= Generation::A6xx;
  auto call_ibs = [&](bool with_where_am_i) {
    uint32_t called = 0;
    for (const SubmitCmd& cmd : p.cmds) {
      if (!cmd_is_called(cmd.type, p.same_context)) continue;
      out.indirect_buffer(cmd.address, cmd.dwords);
      ++called;
      if (with_where_am_i && called % kWhereAmIEvery == 0) out.where_am_i(p.rptr_shadow);
    }
  };
  auto stats = [&](uint32_t cycles, uint32_t always_on) {
    out.reg_to_mem(p.perfctr_cp0, 2, m.address_of(memptrs_stat_offset(p.seqno, cycles)), true);
    out.reg_to_mem(cp.always_on_context, 2, m.address_of(memptrs_stat_offset(p.seqno, always_on)), true);
  };

  // --- A5xx ---
  if (p.generation == Generation::A5xx) {
    if (!reg_ok(p.context_switch_save_addr)) [[unlikely]] {
      out.reject(WriterError::BadArgument);
      return result;
    }
    out.packet(op::kCpPreemptEnableGlobal, {2});
    out.set_protected_mode(false);
    out.write_register64(p.context_switch_save_addr, p.preempt_record);
    out.set_protected_mode(true);
    out.packet(op::kCpPreemptEnableLocal, {0});
    out.packet(op::kCpYieldEnable, {2});
    call_ibs(where_am_i);
    out.packet(op::kCpSetRenderMode, {0, 0, 0, 0, 0});
    out.packet(op::kCpYieldEnable, {1});
    out.write_register(scratch2, p.seqno);
    out.event_write(event::kCacheFlushTs, true, m.address_of(kMemptrsFence), p.seqno);
    out.context_switch_yield(0, 1, 1);
    result.where_am_i_on_flush = false;   // never right after a yield
    result.check_preemption = true;
    return result;
  }

  if (!reg_ok(p.perfctr_cp0)) [[unlikely]] {
    out.reject(WriterError::BadArgument);
    return result;
  }
  // --- A6xx ---
  if (p.generation == Generation::A6xx) {
    if (!p.same_context && p.pagetable != nullptr) emit_pagetable_switch(out, *p.pagetable);
    stats(kStatCpCyclesStart, kStatAlwaysOnStart);
    out.event_write(event::kPcCcuInvalidateDepth);
    out.event_write(event::kPcCcuInvalidateColor);
    call_ibs(where_am_i);
    stats(kStatCpCyclesEnd, kStatAlwaysOnEnd);
    out.write_register(scratch2, p.seqno);
    out.event_write(event::kCacheFlushTs, true, m.address_of(kMemptrsFence), p.seqno);
    result.where_am_i_on_flush = where_am_i;
    return result;
  }

  // --- A7xx and A8xx ---
  const bool rings = p.ring_count > 1;
  out.thread_control(kThreadSync | kThreadBr);
  if (!p.same_context && p.pagetable != nullptr) emit_pagetable_switch(out, *p.pagetable);
  if (rings) emit_preemption_setup(out, p.preempt_record, p.kernel_postamble);
  stats(kStatCpCyclesStart, kStatAlwaysOnStart);
  out.thread_control(kThreadBoth);
  out.set_marker(0x101);
  if (p.allow_preempt) out.set_marker(0x00d);
  call_ibs(false);
  if (p.allow_preempt) out.set_marker(0x00e);
  stats(kStatCpCyclesEnd, kStatAlwaysOnEnd);
  out.write_register(scratch2, p.seqno);
  out.thread_control(kThreadBr);
  out.event_write7_no_data(event::kPcCcuInvalidateDepth, 0);
  out.event_write7_no_data(event::kPcCcuInvalidateColor, 0);
  out.thread_control(kThreadBv);
  const uint32_t seqno[] = {p.seqno};
  out.event_write7(event::kCacheClean, kEvent7WriteEnabled, m.address_of(kMemptrsBvFence), ArrayView<const uint32_t>(seqno, 1));
  out.thread_control(kThreadBr);
  out.wait_timestamp(m.address_of(kMemptrsBvFence), p.seqno);
  out.event_write7(event::kCacheClean, kEvent7WriteEnabled | kEvent7Irq, m.address_of(kMemptrsFence), ArrayView<const uint32_t>(seqno, 1));
  out.thread_control(kThreadBoth);
  out.set_marker(0x100);
  if (rings) out.context_switch_yield(0, 1, 0);
  result.check_preemption = rings;
  return result;
}

// --- 10.10 ---

uint64_t preempt_buffer_bytes(Generation generation, uint32_t chip_id, uint64_t record_bytes_override) {
  if (generation < Generation::A5xx) return 0;
  if (generation == Generation::A5xx) return kA5xxPreemptRecordBytes + kPreemptCounterBytes;
  const uint64_t record = record_bytes_override != 0 ? record_bytes_override : uint64_t{preemption_record_kib(chip_id)} * 1024;
  return record + kPreemptCounterBytes;
}

bool write_preempt_record(Generation generation, ByteView record, const PreemptRecordInit& init) {
  if (generation < Generation::A5xx) [[unlikely]] return false;
  const bool a5xx = generation == Generation::A5xx;
  const uint64_t header = a5xx ? kA5xxRecordHeaderBytes : kA6xxRecordHeaderBytes;
  if (record.size() < header) [[unlikely]] return false;
  record.fill(0);
  if (a5xx) {
    store32(record, 0, kA5xxPreemptMagic);
    store32(record, 12, init.cntl);   // info, data at 4 and 8; rptr, wptr at 16 and 20 stay 0
    store64(record, 24, init.rptr_shadow);
    store64(record, 32, init.ring_base);
    store64(record, 40, init.counter);
    return true;
  }
  store32(record, 0, kA6xxPreemptMagic);
  store32(record, 16, init.cntl);     // info, errno, data at 4, 8, 12; rptr, wptr, pad at 20, 24, 28 stay 0
  store64(record, 32, init.rptr_shadow);
  store64(record, 40, init.ring_base);
  store64(record, 48, init.counter);
  store64(record, 56, init.bv_rptr_shadow);
  return true;
}

bool write_smmu_info(ByteView block, uint64_t ttbr0, uint32_t asid, uint32_t context_id, uint32_t context_bank) {
  if (block.size() < kSmmuInfoHeaderBytes) [[unlikely]] return false;
  store32(block, 0, kSmmuInfoMagic);
  store32(block, 4, 0);
  store64(block, 8, ttbr0);
  store32(block, 16, asid);
  store32(block, 20, context_id);
  store32(block, 24, context_bank);
  return true;
}

// --- Rings ---

AdrenoCsRingSchedule::Admit AdrenoCsRingSchedule::admit(uint32_t ring, uint64_t cookie, uint32_t* seqno) {
  kernel::ScopedMutex guard(mutex_);
  if (ring >= rings_) [[unlikely]] return Admit::BadRing;
  RingState& r = state_[ring];
  if (r.count >= kMaxInflightPerRing) return Admit::Full;
  const uint32_t next = r.issued + 1;
  const uint32_t slot = (r.head + r.count) % kMaxInflightPerRing;
  r.cookie[slot] = cookie;
  r.seqno[slot] = next;
  ++r.count;
  r.issued = next;
  *seqno = next;
  return Admit::Ok;
}

bool AdrenoCsRingSchedule::switch_context(uint32_t ring, uint32_t context_seqno) {
  kernel::ScopedMutex guard(mutex_);
  if (ring >= rings_) [[unlikely]] return false;
  const bool same = state_[ring].last_context == context_seqno && context_seqno != 0;
  state_[ring].last_context = context_seqno;
  return same;
}

uint32_t AdrenoCsRingSchedule::inflight(uint32_t ring) const {
  kernel::ScopedMutex guard(mutex_);
  return ring < rings_ ? state_[ring].count : 0;
}

bool AdrenoCsRingSchedule::oldest(uint32_t ring, uint64_t* cookie, uint32_t* seqno) const {
  kernel::ScopedMutex guard(mutex_);
  if (ring >= rings_ || state_[ring].count == 0) return false;
  const RingState& r = state_[ring];
  *cookie = r.cookie[r.head];
  *seqno = r.seqno[r.head];
  return true;
}

uint32_t AdrenoCsRingSchedule::last_issued(uint32_t ring) const {
  kernel::ScopedMutex guard(mutex_);
  return ring < rings_ ? state_[ring].issued : 0;
}

uint32_t AdrenoCsRingSchedule::last_completed(uint32_t ring) const {
  kernel::ScopedMutex guard(mutex_);
  return ring < rings_ ? state_[ring].completed : 0;
}

void AdrenoCsRingSchedule::forget_contexts() {
  kernel::ScopedMutex guard(mutex_);
  for (RingState& r : state_) r.last_context = 0;
}

uint32_t AdrenoCsRingSchedule::ring_to_run(uint32_t current) const {
  kernel::ScopedMutex guard(mutex_);
  for (uint32_t i = 0; i < rings_; ++i) {
    if (state_[i].count != 0) return i;
  }
  return current;
}

}  // namespace hardware::adreno_cs
