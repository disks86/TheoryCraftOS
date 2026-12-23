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

#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCorePm4.hpp"

namespace hardware::amd_core {

namespace {

namespace g10 = packet::pm4_gfx10;
namespace g9 = packet::pm4_gfx9;

constexpr bool same(const char* a, const char* b) {
  while (*a && *a == *b) ++a, ++b;
  return *a == *b;
}
// The opcode of a packet that only the user-mode table names (PROTECTED_FENCE_SIGNAL, FENCE_WAIT_MULTI).
constexpr uint8_t user_opcode(const char* name) {
  for (const packet::Pm4Opcode& entry : packet::pm4_user::kOpcodes) {
    if (same(entry.name, name)) return entry.opcode;
  }
  return 0;
}
constexpr uint8_t kProtectedFenceSignal = user_opcode("PROTECTED_FENCE_SIGNAL");
constexpr uint8_t kFenceWaitMulti = user_opcode("FENCE_WAIT_MULTI");
static_assert(kProtectedFenceSignal == 0xD0 && kFenceWaitMulti == 0xD1, "user-mode opcode table");
static_assert(pm4::kPaddingNop == 0xFFFF1000u, "padding NOP");

// 10.5 RELEASE_MEM event and cache words.
constexpr uint32_t kCacheFlushAndInvTsEvent = 0x14;
constexpr uint32_t kEventIndexEop = 5;
constexpr uint32_t kDataSel32 = 1, kDataSel64 = 2, kIntSelConfirmed = 2;
// 10.5 WRITE_DATA / COPY_DATA selections.
constexpr uint32_t kDstSelRegister = 0, kDstSelMemory = 5, kSrcSelRegister = 0;
constexpr uint32_t kRegisterLimit = 1u << 18;   // DST_MMREG_ADDR / REG_POLL_ADDR [17:0]
// 10.7.
constexpr uint32_t kUnmapLatency = 0xA;
constexpr uint32_t kQueryStatusCommand = 2;
// 10.4 step 7: the INHERIT_VMID bit, which the packet table does not name (GFX ring bit 22, compute ring bit 30).
constexpr uint32_t kGfxInheritVmidShift = 22, kComputeInheritVmidShift = 30;

constexpr uint32_t lo32(uint64_t v) { return static_cast<uint32_t>(v); }
constexpr uint32_t hi32(uint64_t v) { return static_cast<uint32_t>(v >> 32); }

}  // namespace

Optional<CpGeneration> cp_generation(IpVersion gc) {
  switch (gc.major) {
    case 9: return CpGeneration::kGfx9;
    case 10: return CpGeneration::kGfx10;
    case 11: return CpGeneration::kGfx11;
    case 12: return CpGeneration::kGfx12;
    default: return {};
  }
}

uint32_t pm4::Header::words() const {
  switch (type) {
    case 0: return count + 2;
    case 2: return 1;
    case 3: return count == 0x3FFF ? 1 : count + 2;
    default: return 0;   // type 1 does not exist
  }
}

pm4::Header pm4::decode_header(uint32_t word) {
  Header h;
  h.type = static_cast<uint8_t>(word >> 30);
  if (h.type == 0) {
    h.count = (word >> 16) & 0x3FFF;
    h.first_register = static_cast<uint16_t>(word);
  } else if (h.type == 3) {
    h.count = (word >> 16) & 0x3FFF;
    h.opcode = static_cast<uint8_t>(word >> 8);
    h.compute = (word & 2) != 0;
    h.predicate = (word & 1) != 0;
  }
  return h;
}

pm4::RegisterRange pm4::register_range(RegisterSpace space) {
  switch (space) {
    case RegisterSpace::kConfig: return {g10::set_config_reg::kStart, g10::set_config_reg::kEnd, g10::set_config_reg::kOpcode};
    case RegisterSpace::kSh: return {g10::set_sh_reg::kStart, g10::set_sh_reg::kEnd, g10::set_sh_reg::kOpcode};
    case RegisterSpace::kContext: return {g10::set_context_reg::kStart, g10::set_context_reg::kEnd, g10::set_context_reg::kOpcode};
    case RegisterSpace::kUconfig: break;
  }
  return {g10::set_uconfig_reg::kStart, g10::set_uconfig_reg::kEnd, g10::set_uconfig_reg::kOpcode};
}

uint32_t release_mem_event_word(CpGeneration generation, uint32_t flags) {
  uint32_t word = kCacheFlushAndInvTsEvent << g10::release_mem::kEventTypeShift | kEventIndexEop << g10::release_mem::kEventIndexShift;
  if (generation == CpGeneration::kGfx9) {
    word |= g9::release_mem::kEopTcWbActionEn.place(1);
    word |= (flags & kFenceFlagWritebackOnly) ? g9::release_mem::kEopTcNcActionEn.place(1)
                                              : g9::release_mem::kEopTcl1ActionEn.place(1) | g9::release_mem::kEopTcActionEn.place(1);
    word |= (flags & kFenceFlagExec) ? g9::release_mem::kEopExec.place(1) : 0;
    return word;
  }
  word |= g10::release_mem::kGcrGl2Wb.place(1) | g10::release_mem::kGcrSeq.place(1) | 3u << g10::release_mem::kCachePolicyShift;
  if (generation != CpGeneration::kGfx12) word |= g10::release_mem::kGcrGlmWb.place(1) | g10::release_mem::kGcrGlmInv.place(1);
  word |= (flags & kFenceFlagExec) ? g10::release_mem::kExecute.place(1) : 0;
  return word;
}

const char* pm4_opcode_name(CpGeneration generation, uint8_t opcode) {
  ArrayView<const packet::Pm4Opcode> table =
      generation == CpGeneration::kGfx9 ? ArrayView<const packet::Pm4Opcode>(g9::kOpcodes) : ArrayView<const packet::Pm4Opcode>(g10::kOpcodes);
  for (const packet::Pm4Opcode& entry : table) {
    if (entry.opcode == opcode) return entry.name;
  }
  return nullptr;
}

AmdCorePm4Writer::AmdCorePm4Writer(ArrayView<uint32_t> buffer, CpGeneration generation)
    : buffer_(buffer), room_(buffer.size() > 0xFFFFFFFFull ? 0xFFFFFFFFu : static_cast<uint32_t>(buffer.size())), generation_(generation) {}

AmdCorePm4Writer::AmdCorePm4Writer(ArrayView<uint32_t> ring, uint32_t start, uint32_t room, CpGeneration generation)
    : buffer_(ring), generation_(generation) {
  const uint64_t size = ring.size();
  if (size == 0 || size > 0x80000000ull || (size & (size - 1)) != 0 || room > size) [[unlikely]] {
    ok_ = false;
    return;
  }
  mask_ = static_cast<uint32_t>(size - 1);
  start_ = start & mask_;
  room_ = room;
}

bool AmdCorePm4Writer::reserve(uint32_t words) {
  if (!ok_ || words > room_ - count_) [[unlikely]] {
    ok_ = false;
    return false;
  }
  return true;
}

void AmdCorePm4Writer::put(uint32_t value) {
  buffer_[wrap(start_ + count_)] = value;
  ++count_;
}

void AmdCorePm4Writer::word(uint32_t value) {
  if (!reserve(1)) [[unlikely]] return;
  put(value);
}

void AmdCorePm4Writer::pad(uint32_t words) {
  if (!reserve(words)) [[unlikely]] return;
  for (uint32_t i = 0; i < words; ++i) put(pm4::kPaddingNop);
}

void AmdCorePm4Writer::nop(uint32_t words) {
  if (words == 0 || words > 0x4000 || !reserve(words)) [[unlikely]] {
    fail();
    return;
  }
  if (words == 1) {
    put(pm4::kPaddingNop);
    return;
  }
  header(g10::nop::kOpcode, words - 2);
  for (uint32_t i = 1; i < words; ++i) put(0);
}

void AmdCorePm4Writer::set_registers(pm4::RegisterSpace space, uint32_t reg, ArrayView<const uint32_t> values) {
  const pm4::RegisterRange range = pm4::register_range(space);
  const uint64_t n = values.size();
  if (n == 0 || n > 0x3FFF || reg < range.start || reg >= range.end || n > range.end - reg) [[unlikely]] {
    fail();
    return;
  }
  if (!reserve(static_cast<uint32_t>(n) + 2)) [[unlikely]] return;
  header(range.opcode, static_cast<uint32_t>(n));
  put(reg - range.start);
  for (uint32_t v : values) put(v);
}

void AmdCorePm4Writer::write_register(uint32_t reg, uint32_t value, CpEngine engine, bool confirm, bool one_address) {
  if (reg >= kRegisterLimit || !reserve(5)) [[unlikely]] {
    fail();
    return;
  }
  header(g10::write_data::kOpcode, 3);
  put(g10::write_data::kDstSel.place(kDstSelRegister) | g10::write_data::kAddrIncr.place(one_address) |
      g10::write_data::kWrConfirm.place(confirm) | static_cast<uint32_t>(engine) << g10::write_data::kWriteDataEngineSelShift);
  put(reg);
  put(0);
  put(value);
}

void AmdCorePm4Writer::write_memory(uint64_t address, ArrayView<const uint32_t> values, CpEngine engine, bool confirm) {
  const uint64_t n = values.size();
  if (n == 0 || n > 0x3FFF - 2 || (address & 3) != 0) [[unlikely]] {
    fail();
    return;
  }
  if (!reserve(static_cast<uint32_t>(n) + 4)) [[unlikely]] return;
  header(g10::write_data::kOpcode, static_cast<uint32_t>(n) + 2);
  put(g10::write_data::kDstSel.place(kDstSelMemory) | g10::write_data::kWrConfirm.place(confirm) |
      static_cast<uint32_t>(engine) << g10::write_data::kWriteDataEngineSelShift);
  put(lo32(address));
  put(hi32(address));
  for (uint32_t v : values) put(v);
}

namespace {
uint32_t wait_control(WaitFunction function, bool memory, uint32_t operation, CpEngine engine) {
  return g10::wait_reg_mem::kFunction.place(static_cast<uint32_t>(function)) | g10::wait_reg_mem::kMemSpace.place(memory) |
         g10::wait_reg_mem::kOperation.place(operation) | static_cast<uint32_t>(engine) << g10::wait_reg_mem::kWaitRegMemEngineShift;
}
}  // namespace

void AmdCorePm4Writer::wait_memory(uint64_t address, uint32_t reference, uint32_t mask, WaitFunction function, uint32_t interval, CpEngine engine) {
  if ((address & 3) != 0 || interval > 0xFFFF || !reserve(7)) [[unlikely]] {
    fail();
    return;
  }
  header(g10::wait_reg_mem::kOpcode, 5);
  put(wait_control(function, true, g10::wait_reg_mem::kOperationWaitRegMem, engine));
  put(lo32(address));
  put(hi32(address));
  put(reference);
  put(mask);
  put(interval);
}

void AmdCorePm4Writer::wait_register(uint32_t reg, uint32_t reference, uint32_t mask, WaitFunction function, uint32_t interval, CpEngine engine) {
  if (reg >= kRegisterLimit || interval > 0xFFFF || !reserve(7)) [[unlikely]] {
    fail();
    return;
  }
  header(g10::wait_reg_mem::kOpcode, 5);
  put(wait_control(function, false, g10::wait_reg_mem::kOperationWaitRegMem, engine));
  put(reg);
  put(0);
  put(reference);
  put(mask);
  put(interval);
}

void AmdCorePm4Writer::write_then_wait(uint32_t write_reg, uint32_t wait_reg, uint32_t reference, uint32_t mask, uint32_t interval,
                                       CpEngine engine) {
  if (write_reg >= kRegisterLimit || wait_reg >= kRegisterLimit || interval > 0xFFFF || !reserve(7)) [[unlikely]] {
    fail();
    return;
  }
  header(g10::wait_reg_mem::kOpcode, 5);
  put(wait_control(WaitFunction::kEqual, false, g10::wait_reg_mem::kOperationWrWaitWrReg, engine));
  put(write_reg);
  put(wait_reg);
  put(reference);
  put(mask);
  put(interval);
}

void AmdCorePm4Writer::copy_register_to_memory(uint32_t reg, uint64_t address) {
  if (reg >= kRegisterLimit || (address & 3) != 0 || !reserve(6)) [[unlikely]] {
    fail();
    return;
  }
  header(g10::copy_data::kOpcode, 4);
  put(g10::copy_data::kSrcSel.place(kSrcSelRegister) | g10::copy_data::kDstSel.place(kDstSelMemory) | g10::copy_data::kWrConfirm.place(1));
  put(reg);
  put(0);
  put(lo32(address));
  put(hi32(address));
}

void AmdCorePm4Writer::release_mem(uint64_t address, uint64_t sequence, uint32_t flags) {
  const bool wide = (flags & kFenceFlag64Bit) != 0;
  const uint64_t align = wide ? 7 : 3;
  if ((address & align) != 0 || (!wide && sequence > 0xFFFFFFFFull) || flags > 0xF || !reserve(8)) [[unlikely]] {
    fail();
    return;
  }
  header(g10::release_mem::kOpcode, 6);
  put(release_mem_event_word(generation_, flags));
  put((wide ? kDataSel64 : kDataSel32) << g10::release_mem::kDataSelShift |
      ((flags & kFenceFlagInterrupt) ? kIntSelConfirmed : 0) << g10::release_mem::kIntSelShift | 0u << g10::release_mem::kDstSelShift);
  put(lo32(address));
  put(hi32(address));
  put(lo32(sequence));
  put(hi32(sequence));
  put(0);
}

Optional<uint32_t> AmdCorePm4Writer::ib_control(uint32_t size_words, const IbOptions& o) const {
  const bool has_cache_policy = generation_ == CpGeneration::kGfx11 || generation_ == CpGeneration::kGfx12;
  if (size_words >= (1u << 20) || o.vmid > 15 || o.cache_policy > 3 || (o.cache_policy != 0 && !has_cache_policy)) [[unlikely]] return {};
  uint32_t word = g10::indirect_buffer::kIbSize.place(size_words) | g10::indirect_buffer::kChain.place(o.chain) |
                  g10::indirect_buffer::kVmid.place(o.vmid) | g10::indirect_buffer::kCachePolicy.place(o.cache_policy) |
                  g10::indirect_buffer::kPriv.place(o.privileged);
  if (o.compute) {
    if (o.preemptible || o.pre_resume) [[unlikely]] return {};   // no such bits on the MEC
    word |= g10::indirect_buffer::kValid.place(1) | uint32_t{o.inherit_vmid} << kComputeInheritVmidShift;
  } else {
    word |= uint32_t{o.preemptible} << g10::indirect_buffer::kIndirectBufferPreEnbShift | uint32_t{o.inherit_vmid} << kGfxInheritVmidShift |
            uint32_t{o.pre_resume} << g10::indirect_buffer::kIndirectBufferPreResumeShift;
  }
  return word;
}

void AmdCorePm4Writer::indirect_buffer(uint64_t address, uint32_t size_words, const IbOptions& options) {
  const Optional<uint32_t> control = ib_control(size_words, options);
  if (!control || (address & 3) != 0 || !reserve(4)) [[unlikely]] {
    fail();
    return;
  }
  header(g10::indirect_buffer::kOpcode, 2);
  put(lo32(address));
  put(hi32(address));
  put(control.value());
}

void AmdCorePm4Writer::context_control(bool context_switch) {
  if (!reserve(3)) [[unlikely]] return;
  header(g10::context_control::kOpcode, 1);
  put(0x80000000u | (context_switch ? 0x8001u | 0x01000000u | 0x10002u : 0u));
  put(0);
}

void AmdCorePm4Writer::frame_control(bool end, bool tmz) {
  if (!reserve(2)) [[unlikely]] return;
  header(g10::frame_control::kOpcode, 0);
  put(g10::frame_control::kFrameTmz.place(tmz) | uint32_t{end} << g10::frame_control::kFrameCmdShift);
}

void AmdCorePm4Writer::pfp_sync_me() {
  if (!reserve(2)) [[unlikely]] return;
  header(g10::pfp_sync_me::kOpcode, 0);
  put(0);
}

void AmdCorePm4Writer::switch_buffer() {
  if (!reserve(2)) [[unlikely]] return;
  header(g10::switch_buffer::kOpcode, 0);
  put(0);
}

Optional<uint32_t> AmdCorePm4Writer::cond_exec(uint64_t address, bool userq_overrule) {
  if ((address & 3) != 0 || !reserve(5)) [[unlikely]] {
    fail();
    return {};
  }
  header(g10::cond_exec::kOpcode, 3);
  put(lo32(address));
  put(hi32(address));
  put(0);
  const uint32_t at = position();
  put(userq_overrule ? 0x80000000u : 0u);   // EXEC_USERQ_OVERRULE_CMD (10.11); the count is patched in
  return at;
}

void AmdCorePm4Writer::patch_cond_exec(uint32_t count_position) {
  if (!ok_) [[unlikely]] return;
  const uint32_t at = wrap(count_position);
  const uint32_t after = wrap(at + 1);
  const uint32_t skip = wrap(position() - after);
  if (skip > 0x3FFF) [[unlikely]] {
    fail();
    return;
  }
  buffer_[at] = (buffer_[at] & 0x80000000u) | skip;
}

void AmdCorePm4Writer::set_resources(uint64_t queue_mask, uint64_t cleaner_shader_address) {
  if ((cleaner_shader_address & 0xFF) != 0 || !reserve(8)) [[unlikely]] {
    fail();
    return;
  }
  const uint64_t cleaner = cleaner_shader_address >> 8;
  header(g10::set_resources::kOpcode, 6);
  put(0u << g10::set_resources::kVmidMaskShift | kUnmapLatency << g10::set_resources::kUnmapLatentyShift |
      0u << g10::set_resources::kQueueTypeShift);
  put(lo32(queue_mask));
  put(hi32(queue_mask));
  put(lo32(cleaner));
  put(hi32(cleaner));
  put(0);
  put(0);
}

void AmdCorePm4Writer::map_queues(const MapQueue& q) {
  // Field widths run to the next documented field (AmdgpuCore.Packets.md gives first bits only).
  if (q.vmid > 15 || q.queue > 7 || q.pipe > 3 || q.me > 2 || q.queue_type > 7 || q.doorbell_slot >= (1u << 26) ||
      (q.mqd_address & 3) != 0 || (q.wptr_address & 3) != 0 || !reserve(7)) [[unlikely]] {
    fail();
    return;
  }
  namespace mq = g10::map_queues;
  header(mq::kOpcode, 5);
  put(0u << mq::kQueueSelShift | q.vmid << mq::kVmidShift | q.queue << mq::kQueueShift | q.pipe << mq::kPipeShift | q.me << mq::kMeShift |
      q.queue_type << mq::kQueueTypeShift | 0u << mq::kAllocFormatShift | static_cast<uint32_t>(q.engine) << mq::kEngineSelShift |
      1u << mq::kNumQueuesShift);
  put(q.doorbell_slot << mq::kDoorbellOffsetShift);
  put(lo32(q.mqd_address));
  put(hi32(q.mqd_address));
  put(lo32(q.wptr_address));
  put(hi32(q.wptr_address));
}

void AmdCorePm4Writer::unmap_queues(const UnmapQueue& q) {
  const bool fenced = q.action == UnmapAction::kPreemptNoUnmap;
  if (q.doorbell_slot >= (1u << 26) || (fenced && ((q.fence_address & 3) != 0 || q.fence_value > 0xFFFFFFFFull)) || !reserve(6)) [[unlikely]] {
    fail();
    return;
  }
  namespace uq = g10::unmap_queues;
  header(uq::kOpcode, 4);
  put(static_cast<uint32_t>(q.action) << uq::kActionShift | 0u << uq::kQueueSelShift | static_cast<uint32_t>(q.engine) << uq::kEngineSelShift |
      1u << uq::kNumQueuesShift);
  put(q.doorbell_slot << uq::kDoorbellOffset0Shift);
  put(fenced ? lo32(q.fence_address) : 0);
  put(fenced ? hi32(q.fence_address) : 0);
  put(fenced ? lo32(q.fence_value) : 0);
}

void AmdCorePm4Writer::query_status(uint32_t doorbell_slot, KiqEngine engine, uint64_t fence_address, uint64_t fence_value) {
  namespace qs = g10::query_status;
  if (doorbell_slot >= (1u << (qs::kEngSelShift - qs::kDoorbellOffsetShift)) || (fence_address & 7) != 0 || !reserve(7)) [[unlikely]] {
    fail();
    return;
  }
  header(qs::kOpcode, 5);
  put(0u << qs::kContextIdShift | 0u << qs::kInterruptSelShift | kQueryStatusCommand << qs::kCommandShift);
  put(doorbell_slot << qs::kDoorbellOffsetShift | static_cast<uint32_t>(engine) << qs::kEngSelShift);
  put(lo32(fence_address));
  put(hi32(fence_address));
  put(lo32(fence_value));
  put(hi32(fence_value));
}

void AmdCorePm4Writer::invalidate_tlbs(uint32_t pasid, uint32_t flush_type, bool all_hub) {
  namespace it = g10::invalidate_tlbs;
  if (pasid > 0xFFFF || flush_type > 2 || !reserve(2)) [[unlikely]] {
    fail();
    return;
  }
  header(it::kOpcode, 0);
  put(1u << it::kDstSelShift | uint32_t{all_hub} << it::kAllHubShift | pasid << it::kPasidShift | flush_type << it::kFlushTypeShift);
}

void AmdCorePm4Writer::kiq_fence(uint64_t address, uint32_t sequence, bool interrupt, uint32_t int_status_reg) {
  write_memory(address, ArrayView<const uint32_t>(&sequence, 1));
  if (interrupt) write_register(int_status_reg, 0x20000000u);
}

void AmdCorePm4Writer::fence_wait_multi(ArrayView<const uint64_t> addresses, ArrayView<const uint64_t> values, bool pfp, bool preemptible,
                                        uint32_t cache_policy) {
  const uint64_t n = addresses.size();
  if (generation_ < CpGeneration::kGfx11 || n == 0 || n > 32 || values.size() != n || cache_policy > 3) [[unlikely]] {
    fail();
    return;
  }
  for (uint64_t a : addresses) {
    if ((a & 7) != 0 || (a >> 56) != 0) [[unlikely]] {
      fail();
      return;
    }
  }
  if (!reserve(2 + 4 * static_cast<uint32_t>(n))) [[unlikely]] return;
  header(kFenceWaitMulti, 4 * static_cast<uint32_t>(n));
  put(uint32_t{pfp} | uint32_t{preemptible} << 1 | cache_policy << 2 | 4u << 16);
  for (uint64_t i = 0; i < n; ++i) {
    put(lo32(addresses[i]));
    put(hi32(addresses[i]) & 0xFFFFFF);
    put(lo32(values[i]));
    put(hi32(values[i]));
  }
}

void AmdCorePm4Writer::hdp_flush_packet() {
  if (!reserve(2)) [[unlikely]] return;
  header(g10::hdp_flush::kOpcode, 0);
  put(0);
}

void AmdCorePm4Writer::protected_fence_signal() {
  if (generation_ < CpGeneration::kGfx11 || !reserve(2)) [[unlikely]] {
    fail();
    return;
  }
  header(kProtectedFenceSignal, 0);
  put(0);
}

}  // namespace hardware::amd_core
