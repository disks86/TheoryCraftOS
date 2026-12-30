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

// The helper program and scratch memory of Agx.md 10.7. See AgxHelper.hpp.
#include "Hardware/GraphicsProcessingUnit/Apple/Agx/AgxHelper.hpp"
#include "Hardware/GraphicsProcessingUnit/Apple/Agx/AgxIdentity.hpp"
#include "Hardware/GraphicsProcessingUnit/Apple/Agx/AgxShaderEncoder.hpp"
#include "Utility/ByteStream.hpp"

namespace hardware::agx {
namespace {

// Registers of the helper (32-bit units; 64-bit values on aligned pairs of 32-bit registers).
constexpr uint32_t kHeader = 2;      // r2:r3   the scratch header
constexpr uint32_t kRecord = 4;      // r4:r5   this core's record
constexpr uint32_t kSubgroups = 6;   // r6      subgroups per core
constexpr uint32_t kOp = 7;          // r7      the request
constexpr uint32_t kBucket = 8;      // r8      its argument (the size bucket)
constexpr uint32_t kCurrent = 10;    // r10:r11 the address of the record's counters (current, maximum, failures)
constexpr uint32_t kAddress = 12;    // r12:r13 a computed address
constexpr uint32_t kState = 14;      // r14..r17 current, maximum, failures, pad
constexpr uint32_t kList = 18;       // r18:r19 the block-list address
constexpr uint32_t kWords = 20;      // r20..r23 four block words
constexpr uint32_t kTemp = 24;       // r24:r25
constexpr uint32_t kZero = 26;       // r26
constexpr uint32_t kHighest = 26;

AgxOperand r32(uint32_t reg) { return AgxOperand::reg(reg * 2, 32); }
AgxOperand r64(uint32_t reg) { return AgxOperand::reg(reg * 2, 64); }
AgxOperand vec(uint32_t reg, uint32_t count) {
  AgxOperand o = r32(reg);
  o.count = static_cast<uint8_t>(count);
  o.mask = static_cast<uint8_t>((1u << count) - 1);
  return o;
}

class HelperWriter {
 public:
  explicit HelperWriter(ByteBuffer& code) : w_(code) {}

  template <uint64_t N>
  void emit(AgxOp op, const AgxOperand (&operands)[N]) {
    (void)w_.emit(op, ArrayView<const AgxOperand>(operands));
  }
  template <uint64_t N, uint64_t M>
  void emit(AgxOp op, const AgxOperand (&operands)[N], const AgxFieldValue (&fields)[M]) {
    (void)w_.emit(op, ArrayView<const AgxOperand>(operands), ArrayView<const AgxFieldValue>(fields));
  }
  template <uint64_t M>
  void fields(AgxOp op, const AgxFieldValue (&f)[M]) {
    (void)w_.emit(op, ArrayView<const AgxOperand>(), ArrayView<const AgxFieldValue>(f));
  }
  void plain(AgxOp op) { (void)w_.emit(op); }

  void ldimm(uint32_t reg, uint32_t bits) { emit(AgxOp::Ldimm32, {r32(reg)}, {{AgxField::Imm, bits}}); }
  void sr(uint32_t reg, AgxSr which) { emit(AgxOp::Mfsr, {r32(reg)}, {{AgxField::Sr, static_cast<uint32_t>(which)}}); }
  // Rings doorbell n: the hardware's jump over it when the doorbell is to be skipped, then the doorbell (Mesa's pair).
  void doorbell(uint32_t n) {
    fields(AgxOp::JmpIfSkippingDoorbell, {{AgxField::Offset, 6}});
    fields(AgxOp::Doorbell, {{AgxField::Imm, n}});
  }
  void wait() { fields(AgxOp::Wait, {{AgxField::Group, static_cast<uint32_t>(AgxGroup::A)}}); }
  void memory(AgxOp op, AgxOperand value, uint32_t address) {
    const AgxFieldValue f[] = {{AgxField::Format, static_cast<uint32_t>(AgxFormat::I32)},
                               {AgxField::Mask, value.mask},
                               {AgxField::Shift, 0},
                               {AgxField::Coherency, static_cast<uint32_t>(AgxCoherent::Incoherent)},
                               {AgxField::Waitgroup, static_cast<uint32_t>(AgxGroup::A)}};
    emit(op, {value, r64(address), AgxOperand::imm(0)}, f);
  }
  void load(uint32_t reg, uint32_t count, uint32_t address) { memory(AgxOp::Load, vec(reg, count), address); }
  void store(uint32_t reg, uint32_t count, uint32_t address) { memory(AgxOp::Store, vec(reg, count), address); }
  // dest = base + imm (64-bit).
  void add64(uint32_t dest, uint32_t base, uint32_t imm) { emit(AgxOp::Iadd, {r64(dest), r64(base), AgxOperand::imm(imm)}); }
  // Deactivates the thread unless `a cond b`, then jumps to a site bound later when it went inactive.
  void if_jump(AgxOperand a, AgxIcond cond, AgxOperand b, uint32_t* site) {
    emit(AgxOp::IfIcmp, {a, b}, {{AgxField::Nest, 1}, {AgxField::Cond, static_cast<uint32_t>(cond)}});
    (void)w_.jump(AgxOp::JmpNone, site);
  }
  void pop(uint32_t levels) { fields(AgxOp::PopExec, {{AgxField::Nest, levels}}); }
  void jump_to(uint32_t target) {
    uint32_t site = 0;
    if (w_.jump(AgxOp::JmpAny, &site)) (void)w_.bind(site, target);
  }
  void bind_here(uint32_t site) { (void)w_.bind(site, w_.offset()); }
  // The helper-exit fence (Mesa's sequence).
  void fence() {
    plain(AgxOp::MemoryBarrier);
    plain(AgxOp::UnknownBarrier1);
    plain(AgxOp::MemoryBarrier2);
    plain(AgxOp::UnknownBarrier2);
    plain(AgxOp::MemoryBarrier3);
  }
  void stack(AgxOp op, uint32_t reg, uint32_t slot) {
    emit(op, {r32(reg)}, {{AgxField::Target, 0}, {AgxField::V, slot}});
  }

  uint32_t offset() const { return w_.offset(); }
  AgxProgramWriter& writer() { return w_; }

 private:
  AgxProgramWriter w_;
};

uint32_t next_pow2(uint32_t v) { return v <= 1 ? 1u : 1u << (32 - __builtin_clz(v - 1)); }

}  // namespace

uint32_t agx_spill_size_bucket(uint32_t dwords) {
  if (dwords == 0) return 0;
  const uint32_t units = dwords / kAgxScratchUnitDwords + (dwords % kAgxScratchUnitDwords != 0);   // >= 1, cannot wrap
  const uint32_t log2_up = units <= 1 ? 0u : 32u - static_cast<uint32_t>(__builtin_clz(units - 1));
  const uint32_t bucket = 1 + log2_up;
  return bucket > 15 ? 15u : bucket;
}

gpu::ShaderError agx_helper_program(ByteBuffer& code, uint32_t* general_halves, const char** message) {
  *message = "";
  *general_halves = 0;
  code.clear();
  HelperWriter h(code);

  // Entry: the header from the arguments, this core's record = header + 8 + 88 x core id, the subgroup count.
  h.sr(kHeader, AgxSr::HelperArgL);
  h.sr(kHeader + 1, AgxSr::HelperArgH);
  h.sr(kTemp, AgxSr::CoreIndex);
  h.ldimm(kZero, 0);
  h.ldimm(kTemp + 1, kAgxScratchCoreRecordBytes);
  h.emit(AgxOp::Imul, {r64(kAddress), r32(kTemp), r32(kTemp + 1)});
  h.emit(AgxOp::Iadd, {r64(kRecord), r64(kHeader), r64(kAddress)});
  h.add64(kRecord, kRecord, 8);
  h.add64(kCurrent, kRecord, kAgxScratchRecordCurrent);
  h.load(kSubgroups, 1, kHeader);
  h.wait();

  // The request loop.
  const uint32_t loop = h.offset();
  h.doorbell(kAgxHelperDoorbellNext);
  h.sr(kOp, AgxSr::HelperOp);
  h.sr(kBucket, AgxSr::HelperArgL);
  h.emit(AgxOp::And, {r32(kBucket), r32(kBucket), AgxOperand::imm(kAgxScratchSizeBuckets - 1)});
  h.load(kState, 4, kCurrent);
  h.load(kList, 2, kRecord);
  h.wait();

  // Op 0: stack allocate.
  uint32_t not_allocate = 0, allocate_refused = 0;
  h.if_jump(r32(kOp), AgxIcond::Ieq, AgxOperand::imm(static_cast<uint32_t>(AgxHelperOp::StackAllocate)), &not_allocate);
  h.if_jump(r32(kState), AgxIcond::Ult, r32(kSubgroups), &allocate_refused);
  {
    // The block list of index `current` (old value, kept in r25), then current + 1 and the maximum.
    h.emit(AgxOp::Mov, {r32(kTemp + 1), r32(kState)});
    h.emit(AgxOp::Iadd, {r32(kState), r32(kState), AgxOperand::imm(1)});
    const AgxFieldValue ugt[] = {{AgxField::Condition, static_cast<uint32_t>(AgxIcond::Ugt)}};
    h.emit(AgxOp::Icsel, {r32(kState + 1), r32(kState), r32(kState + 1), r32(kState), r32(kState + 1)}, ugt);
    h.store(kState, 2, kCurrent);
    // The bucket's counter at record + 24 + 4 x bucket.
    h.emit(AgxOp::Shl, {r32(kAddress), r32(kBucket), AgxOperand::imm(2)});
    h.emit(AgxOp::Iadd, {r32(kAddress), r32(kAddress), AgxOperand::imm(kAgxScratchRecordCounters)});
    h.emit(AgxOp::Mov, {r32(kAddress + 1), r32(kZero)});
    h.emit(AgxOp::Iadd, {r64(kAddress), r64(kRecord), r64(kAddress)});
    h.load(kTemp, 1, kAddress);
    h.wait();
    h.emit(AgxOp::Iadd, {r32(kTemp), r32(kTemp), AgxOperand::imm(1)});
    h.store(kTemp, 1, kAddress);
    // The four block words of list `old current` into slots 0 to 3.
    h.emit(AgxOp::Shl, {r32(kAddress), r32(kTemp + 1), AgxOperand::imm(4)});
    h.emit(AgxOp::Mov, {r32(kAddress + 1), r32(kZero)});
    h.emit(AgxOp::Iadd, {r64(kAddress), r64(kList), r64(kAddress)});
    h.load(kWords, 4, kAddress);
    h.wait();
    for (uint32_t slot = 0; slot < 4; ++slot) h.stack(AgxOp::Map, kWords + slot, slot);
    h.doorbell(kAgxHelperDoorbellAccept);
    h.pop(2);
    h.jump_to(loop);
  }
  h.bind_here(allocate_refused);
  h.pop(1);
  h.emit(AgxOp::Iadd, {r32(kState + 2), r32(kState + 2), AgxOperand::imm(1)});
  h.add64(kAddress, kCurrent, kAgxScratchRecordFailures - kAgxScratchRecordCurrent);
  h.store(kState + 2, 1, kAddress);
  h.doorbell(kAgxHelperDoorbellRefuse);
  h.pop(1);
  h.jump_to(loop);

  // Op 1: stack free.
  h.bind_here(not_allocate);
  h.pop(1);
  uint32_t not_free = 0, free_refused = 0;
  h.if_jump(r32(kOp), AgxIcond::Ieq, AgxOperand::imm(static_cast<uint32_t>(AgxHelperOp::StackFree)), &not_free);
  h.if_jump(r32(kState), AgxIcond::Ine, AgxOperand::imm(0), &free_refused);
  {
    h.emit(AgxOp::Isub, {r32(kState), r32(kState), AgxOperand::imm(1)});
    h.store(kState, 1, kCurrent);
    h.emit(AgxOp::Shl, {r32(kAddress), r32(kState), AgxOperand::imm(4)});
    h.emit(AgxOp::Mov, {r32(kAddress + 1), r32(kZero)});
    h.emit(AgxOp::Iadd, {r64(kAddress), r64(kList), r64(kAddress)});
    for (uint32_t slot = 0; slot < 4; ++slot) h.stack(AgxOp::Unmap, kWords + slot, slot);
    h.store(kWords, 4, kAddress);
    h.doorbell(kAgxHelperDoorbellAccept);
    h.pop(2);
    h.jump_to(loop);
  }
  h.bind_here(free_refused);
  h.pop(1);
  h.doorbell(kAgxHelperDoorbellRefuse);
  h.pop(1);
  h.jump_to(loop);

  // Ops 4 and 5: threadgroup allocation and free are refused.
  h.bind_here(not_free);
  h.pop(1);
  uint32_t not_threadgroup = 0;
  // op >> 1 == 2 holds for 4 and 5 only.
  h.emit(AgxOp::Shr, {r32(kTemp), r32(kOp), AgxOperand::imm(1)});
  h.if_jump(r32(kTemp), AgxIcond::Ieq, AgxOperand::imm(static_cast<uint32_t>(AgxHelperOp::ThreadgroupAllocate) >> 1), &not_threadgroup);
  h.doorbell(kAgxHelperDoorbellRefuse);
  h.pop(1);
  h.jump_to(loop);

  // Op 15 ends; any other op stores a zero word at 0xdead0000 | (op << 8) first. Both end with the fence.
  h.bind_here(not_threadgroup);
  h.pop(1);
  h.emit(AgxOp::IfIcmp, {r32(kOp), AgxOperand::imm(static_cast<uint32_t>(AgxHelperOp::End))},
         {{AgxField::Nest, 1}, {AgxField::Cond, static_cast<uint32_t>(AgxIcond::Ine)}});
  h.emit(AgxOp::Shl, {r32(kTemp), r32(kOp), AgxOperand::imm(8)});
  h.ldimm(kTemp + 1, kAgxHelperFaultBase);
  h.emit(AgxOp::Or, {r32(kTemp), r32(kTemp), r32(kTemp + 1)});
  h.emit(AgxOp::Mov, {r32(kTemp + 1), r32(kZero)});
  h.store(kZero, 1, kTemp);
  h.pop(1);
  h.fence();
  (void)h.writer().end();

  AgxProgramWriter& w = h.writer();
  if (!w.ok()) [[unlikely]] {
    *message = w.out_of_memory() ? "out of memory" : "a helper instruction that does not encode";
    return w.out_of_memory() ? gpu::ShaderError::OutOfMemory : gpu::ShaderError::BadArgument;
  }
  *general_halves = (2 * (kHighest + 1) + 7) & ~7u;
  return gpu::ShaderError::None;
}

Status agx_scratch_plan(const AgxScratchConfig& config, AgxScratchLayout& layout) {
  layout = AgxScratchLayout{};
  if (config.clusters == 0 || config.clusters > kMaxClusters || config.core_masks.size() < config.clusters ||
      config.cores_per_cluster == 0 || config.cores_per_cluster > 32 || config.subgroups == 0 ||
      config.subgroups > kAgxScratchMaxSubgroups || config.dwords == 0) [[unlikely]]
    return Status::Invalid;
  const uint32_t stride = next_pow2(config.cores_per_cluster);
  const uint32_t allowed = config.cores_per_cluster >= 32 ? 0xFFFFFFFFu : (1u << config.cores_per_cluster) - 1;
  uint32_t cores = 0;
  for (uint32_t c = 0; c < config.clusters; ++c) {
    const uint32_t mask = config.core_masks[c];
    if ((mask & ~allowed) != 0) [[unlikely]] return Status::Invalid;
    if (mask == 0) continue;
    const uint32_t highest = c * stride + 31 - static_cast<uint32_t>(__builtin_clz(mask));
    if (highest >= kAgxScratchCores) [[unlikely]] return Status::Invalid;
    cores += static_cast<uint32_t>(__builtin_popcount(mask));
  }
  if (cores == 0) [[unlikely]] return Status::Invalid;

  // The smallest block size that serves `dwords` per thread with at most four blocks.
  uint32_t log4 = 0;
  while (log4 <= kAgxScratchMaxLog4 && static_cast<uint64_t>(kAgxScratchMaxBlocks) * (kAgxScratchUnitDwords << (2 * log4)) < config.dwords) ++log4;
  if (log4 > kAgxScratchMaxLog4) [[unlikely]] return Status::Range;
  const uint32_t block_dwords = kAgxScratchUnitDwords << (2 * log4);
  layout.log4 = log4;
  layout.blocks = (config.dwords + block_dwords - 1) / block_dwords;
  layout.block_bytes = static_cast<uint64_t>(kAgxScratchThreads) * 4 * block_dwords;
  layout.dwords = layout.blocks * block_dwords;
  layout.bucket = agx_spill_size_bucket(config.dwords);
  layout.cores = cores;
  layout.subgroups = config.subgroups;
  layout.lists_offset = kAgxScratchHeaderBytes;
  const uint64_t lists_end = layout.lists_offset + static_cast<uint64_t>(cores) * config.subgroups * kAgxScratchBlockListBytes;
  layout.blocks_offset = (lists_end + layout.block_bytes - 1) & ~(layout.block_bytes - 1);
  layout.total_bytes = layout.blocks_offset + static_cast<uint64_t>(cores) * config.subgroups * layout.blocks * layout.block_bytes;
  layout.alignment = layout.block_bytes < 0x4000 ? 0x4000 : layout.block_bytes;
  return Status::Ok;
}

Status agx_scratch_write(const AgxScratchConfig& config, const AgxScratchLayout& layout, uint64_t gpu_base, ByteView memory) {
  if (memory.size() < layout.total_bytes) [[unlikely]] return Status::Invalid;
  return agx_scratch_write_lists(config, layout, gpu_base, memory);
}

Status agx_scratch_write_lists(const AgxScratchConfig& config, const AgxScratchLayout& layout, uint64_t gpu_base, ByteView memory) {
  if (layout.block_bytes == 0 || layout.cores == 0 || layout.subgroups != config.subgroups || memory.size() < layout.blocks_offset ||
      layout.blocks_offset > layout.total_bytes ||
      (gpu_base & (layout.alignment - 1)) != 0 || gpu_base > ~0ull - layout.total_bytes ||
      ((gpu_base + layout.total_bytes - 1) >> 40) != 0) [[unlikely]]
    return Status::Invalid;
  // Block words hold the address >> 8 in 32 bits: the memory must be below 2^40 (checked above).
  ByteWriter header(memory.first(layout.lists_offset));
  header.le32(config.subgroups);
  header.le32(0);
  header.zeros(static_cast<uint64_t>(kAgxScratchCores) * kAgxScratchCoreRecordBytes);
  if (!header.ok()) [[unlikely]] return Status::Invalid;

  const uint32_t stride = next_pow2(config.cores_per_cluster);
  const uint32_t first_word_flags = (1u << (layout.log4 + 1)) - 1;
  uint64_t list = layout.lists_offset, block = layout.blocks_offset;
  for (uint32_t c = 0; c < config.clusters; ++c) {
    uint32_t mask = config.core_masks[c];
    while (mask != 0) {
      const uint32_t core = static_cast<uint32_t>(__builtin_ctz(mask));
      mask &= mask - 1;
      const uint32_t id = c * stride + core;
      if (id >= kAgxScratchCores) [[unlikely]] return Status::Invalid;
      ByteWriter record(memory.subview(8 + static_cast<uint64_t>(id) * kAgxScratchCoreRecordBytes, 8));
      record.le64(gpu_base + list);
      ByteWriter lists(memory.subview(list, static_cast<uint64_t>(config.subgroups) * kAgxScratchBlockListBytes));
      for (uint32_t s = 0; s < config.subgroups; ++s) {
        for (uint32_t b = 0; b < kAgxScratchMaxBlocks; ++b) {
          const uint32_t address = static_cast<uint32_t>((gpu_base + block + b * layout.block_bytes) >> 8);
          const uint32_t word = b >= layout.blocks ? 0u : b == 0 ? (address | first_word_flags) : (address | 1u);
          lists.le32(word);
        }
        block += layout.blocks * layout.block_bytes;
      }
      if (!record.ok() || !lists.ok()) [[unlikely]] return Status::Invalid;
      list += static_cast<uint64_t>(config.subgroups) * kAgxScratchBlockListBytes;
    }
  }
  return Status::Ok;
}

bool agx_scratch_core_state(ConstByteView memory, uint32_t core_id, AgxScratchCoreState& out) {
  out = AgxScratchCoreState{};
  ConstByteView view;
  if (core_id >= kAgxScratchCores || !memory.try_subview(8 + static_cast<uint64_t>(core_id) * kAgxScratchCoreRecordBytes,
                                                         kAgxScratchCoreRecordBytes, &view)) [[unlikely]]
    return false;
  ByteReader in(view);
  out.block_list = in.le64();
  out.current = in.le32();
  out.maximum = in.le32();
  out.failures = in.le32();
  (void)in.le32();
  for (uint32_t& counter : out.counters) counter = in.le32();
  return in.ok();
}

bool agx_helper_fields(uint64_t helper_code, bool preamble_scratch, uint64_t scratch_header, AgxHelperProgram& out) {
  out = AgxHelperProgram{};
  if (helper_code == 0 || (helper_code & 1) != 0 || helper_code > 0xFFFFFFFFull || scratch_header == 0) [[unlikely]] return false;
  out.binary = static_cast<uint32_t>(helper_code) | 1u;
  out.cfg = preamble_scratch ? kAgxHelperPreambleScratch : 0;
  out.data = scratch_header;
  return true;
}

}  // namespace hardware::agx
