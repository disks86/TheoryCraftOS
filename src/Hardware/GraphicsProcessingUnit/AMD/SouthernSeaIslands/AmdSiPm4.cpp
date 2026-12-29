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

#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiPm4.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiRegisterAccess.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiRegisters.hpp"

namespace hardware::amd_si {
namespace {

namespace g6 = reg::gfx6;
namespace g7 = reg::gfx7;

// The opcodes both generations share have the same value in both register sets; the generation-specific ones are taken from their own set.
static_assert(g6::kPacket3Nop == g7::kPacket3Nop && g6::kPacket3SetBase == g7::kPacket3SetBase && g6::kPacket3ClearState == g7::kPacket3ClearState);
static_assert(g6::kPacket3ContextControl == g7::kPacket3ContextControl && g6::kPacket3WriteData == g7::kPacket3WriteData);
static_assert(g6::kPacket3WaitRegMem == g7::kPacket3WaitRegMem && g6::kPacket3MemSemaphore == g7::kPacket3MemSemaphore);
static_assert(g6::kPacket3PfpSyncMe == g7::kPacket3PfpSyncMe && g6::kPacket3SurfaceSync == g7::kPacket3SurfaceSync);
static_assert(g6::kPacket3EventWrite == g7::kPacket3EventWrite && g6::kPacket3EventWriteEop == g7::kPacket3EventWriteEop);
static_assert(g6::kPacket3PreambleCntl == g7::kPacket3PreambleCntl && g6::kPacket3SwitchBuffer == g7::kPacket3SwitchBuffer);
static_assert(g6::kPacket3SetConfigReg == g7::kPacket3SetConfigReg && g6::kPacket3SetContextReg == g7::kPacket3SetContextReg);
static_assert(g6::kPacket3SetShReg == g7::kPacket3SetShReg && g6::kPacket3CondExec == g7::kPacket3CondExec);
static_assert(g6::kPacket3IndirectBuffer == 0x32 && g7::kPacket3IndirectBuffer == 0x3F && g6::kPacket3IndirectBufferConst == 0x31);

constexpr uint32_t kIbLengthMask = 0xFFFFF;          // 10.3 word 3 bits 19:0
constexpr uint32_t kIbVmidShift = 24;                // bits 27:24
constexpr uint32_t kIbValid = 1u << 23;
constexpr uint32_t kWaitOperationShift = 6;
constexpr uint32_t kEventIndex5 = 5u << 8;
constexpr uint32_t kDataSel32 = 1u << 29;
constexpr uint32_t kDataSel64 = 2u << 29;
constexpr uint32_t kIntSelConfirmed = 2u << 24;
constexpr uint32_t kEopTcl1Action = 1u << 16;        // GFX7 word 1
constexpr uint32_t kEopTcAction = 1u << 17;
constexpr uint32_t kSemaphoreMailbox = 1u << 16;
constexpr uint32_t kSemaphoreSignal = 6u << 29;
constexpr uint32_t kSemaphoreWait = 7u << 29;
constexpr uint32_t kWriteNoIncrement = 1u << 16;
constexpr uint32_t kWriteConfirm = 1u << 20;
constexpr uint32_t kCpSync = 1u << 31;
constexpr uint32_t kCpDmaSourceData = 2u << 29;
constexpr uint32_t kBigEndianIbSwap =
#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__
    2;   // 10.3: bits 1:0 = 2 select byte swapping on big-endian hosts
#else
    0;
#endif

struct Range {
  uint32_t start, end, opcode;
};

bool range_of(Generation generation, RegisterRange range, Range* out) {
  switch (range) {
    case RegisterRange::Config:
      *out = {g6::kPacket3SetConfigReg_Packet3SetConfigRegStart, g6::kPacket3SetConfigReg_Packet3SetConfigRegEnd, g6::kPacket3SetConfigReg};
      return true;
    case RegisterRange::Sh:
      *out = {g6::kPacket3SetShReg_Packet3SetShRegStart, g6::kPacket3SetShReg_Packet3SetShRegEnd, g6::kPacket3SetShReg};
      return true;
    case RegisterRange::Context:
      *out = {g6::kPacket3SetContextReg_Packet3SetContextRegStart, g6::kPacket3SetContextReg_Packet3SetContextRegEnd, g6::kPacket3SetContextReg};
      return true;
    case RegisterRange::Uconfig:
      if (generation != Generation::Gfx7) [[unlikely]] return false;
      *out = {g7::kPacket3SetUconfigReg_Packet3SetUconfigRegStart, g7::kPacket3SetUconfigReg_Packet3SetUconfigRegEnd, g7::kPacket3SetUconfigReg};
      return true;
  }
  return false;
}

uint32_t low(uint64_t value) { return static_cast<uint32_t>(value); }
uint32_t high(uint64_t value) { return static_cast<uint32_t>(value >> 32); }

}  // namespace

uint8_t hdp_flush_requester_bit(RingKind kind, uint32_t mec, uint32_t pipe) {
  if (kind == RingKind::Graphics) return 0;
  if (pipe > 3 || mec < 1 || mec > 2) [[unlikely]] return 0xFF;
  return static_cast<uint8_t>((mec == 1 ? 2 : 6) + pipe);
}

uint8_t hdp_flush_sdma_bit(uint32_t engine) {
  if (engine > 1) [[unlikely]] return 0xFF;
  return static_cast<uint8_t>(10 + engine);
}

AmdSiPm4Writer::AmdSiPm4Writer(Generation generation, ArrayView<uint32_t> buffer, uint8_t ib_opcode)
    : generation_(generation),
      buffer_(buffer.size() > 0xFFFFFFFFu ? buffer.first(0xFFFFFFFFu) : buffer),
      ib_opcode_(ib_opcode != 0 ? ib_opcode
                                : static_cast<uint8_t>(generation == Generation::Gfx6 ? g6::kPacket3IndirectBuffer : g7::kPacket3IndirectBuffer)) {
  // 10.1: GFX6 images take 0x32 (radeon) or 0x3F (amdgpu); GFX7 only 0x3F.
  const bool known = generation == Generation::Gfx6 ? (ib_opcode_ == 0x32 || ib_opcode_ == 0x3F) : ib_opcode_ == 0x3F;
  if (!known) [[unlikely]] ok_ = false;
}

void AmdSiPm4Writer::reset() {
  position_ = 0;
  const bool known = generation_ == Generation::Gfx6 ? (ib_opcode_ == 0x32 || ib_opcode_ == 0x3F) : ib_opcode_ == 0x3F;
  ok_ = known;
}

bool AmdSiPm4Writer::room(uint64_t words) {
  if (!ok_) [[unlikely]] return false;
  if (words > remaining()) [[unlikely]] {
    ok_ = false;
    return false;
  }
  return true;
}

uint64_t AmdSiPm4Writer::address_limit() const {
  return generation_ == Generation::Gfx6 ? kGfx6PacketAddressLimit : kGfx7PacketAddressLimit;
}

bool AmdSiPm4Writer::address_fits(uint64_t address, uint64_t alignment) const {
  return address < address_limit() && (address & (alignment - 1)) == 0;
}

void AmdSiPm4Writer::raw(ArrayView<const uint32_t> words) {
  if (!room(words.size())) [[unlikely]] return;
  for (const uint32_t w : words) put(w);
}

void AmdSiPm4Writer::type0(uint32_t offset, ArrayView<const uint32_t> values) {
  // Bits 15:0 hold the dword index: registers up to 0x3FFFC.
  if (values.size() == 0 || values.size() > kPm4MaxBody || (offset & 3) != 0 ||
      uint64_t{offset} + 4 * values.size() > 0x40000) [[unlikely]] {
    fail();
    return;
  }
  if (!room(1 + values.size())) [[unlikely]] return;
  put(pm4_type0(offset, static_cast<uint32_t>(values.size())));
  for (const uint32_t v : values) put(v);
}

void AmdSiPm4Writer::type3(uint32_t opcode, ArrayView<const uint32_t> body, bool compute, bool predicate) {
  if (body.size() == 0 || body.size() > kPm4MaxBody || opcode > 0xFF) [[unlikely]] {
    fail();
    return;
  }
  if (!room(1 + body.size())) [[unlikely]] return;
  put(pm4_type3(opcode, static_cast<uint32_t>(body.size()), compute, predicate));
  for (const uint32_t w : body) put(w);
}

void AmdSiPm4Writer::nop(uint32_t body_words) {
  // A count of 0x3FFF is the GFX7 header-only form: refuse it here so that a NOP always skips what it says.
  if (body_words == 0 || body_words >= kPm4MaxBody) [[unlikely]] {
    fail();
    return;
  }
  if (!room(1 + uint64_t{body_words})) [[unlikely]] return;
  put(pm4_type3(g6::kPacket3Nop, body_words));
  for (uint32_t i = 0; i < body_words; ++i) put(0);
}

void AmdSiPm4Writer::pad(uint32_t alignment) {
  if (alignment == 0 || (alignment & (alignment - 1)) != 0) [[unlikely]] {
    fail();
    return;
  }
  const uint32_t missing = (alignment - (position_ & (alignment - 1))) & (alignment - 1);
  if (!room(missing)) [[unlikely]] return;
  const uint32_t filler = generation_ == Generation::Gfx6 ? kPm4Type2 : kPm4Gfx7Filler;
  for (uint32_t i = 0; i < missing; ++i) put(filler);
}

void AmdSiPm4Writer::set_registers(RegisterRange range, uint32_t offset, ArrayView<const uint32_t> values) {
  Range r{};
  // 10.1: a register outside the packet's range cannot be set by it; the whole run must lie inside.
  if (!range_of(generation_, range, &r) || values.size() == 0 || values.size() >= kPm4MaxBody || (offset & 3) != 0 || offset < r.start ||
      offset >= r.end || values.size() > (r.end - offset) / 4) [[unlikely]] {
    fail();
    return;
  }
  if (!room(2 + values.size())) [[unlikely]] return;
  put(pm4_type3(r.opcode, static_cast<uint32_t>(values.size() + 1)));
  put((offset - r.start) >> 2);
  for (const uint32_t v : values) put(v);
}

void AmdSiPm4Writer::set_register(RegisterRange range, uint32_t offset, uint32_t value) {
  const uint32_t values[1] = {value};
  set_registers(range, offset, ArrayView<const uint32_t>(values, 1));
}

uint32_t AmdSiPm4Writer::scratch_register(Generation generation) {
  return generation == Generation::Gfx6 ? g6::kScratchReg0 : g7::kScratchReg0;
}

void AmdSiPm4Writer::scratch_write(uint32_t value) {
  set_register(generation_ == Generation::Gfx6 ? RegisterRange::Config : RegisterRange::Uconfig, scratch_register(generation_), value);
}

void AmdSiPm4Writer::me_initialize(uint32_t hardware_contexts) {
  if (generation_ != Generation::Gfx6 || hardware_contexts == 0) [[unlikely]] {
    fail();
    return;
  }
  const uint32_t body[6] = {1, 0, hardware_contexts - 1, 1u << g6::kPacket3MeInitialize_Packet3MeInitializeDeviceIdShift, 0, 0};
  type3(g6::kPacket3MeInitialize, body);
}

void AmdSiPm4Writer::set_ce_partition_bases(uint32_t first, uint32_t second) {
  const uint32_t body[3] = {g6::kPacket3SetBase_CePartitionBase, first, second};
  type3(g6::kPacket3SetBase, body);
}

void AmdSiPm4Writer::clear_state(bool compute) {
  const uint32_t body[1] = {0};
  type3(g6::kPacket3ClearState, body, compute);
}

void AmdSiPm4Writer::preamble_begin_clear_state() {
  const uint32_t body[1] = {g6::kPacket3PreambleCntl_Packet3PreambleBeginClearState};
  type3(g6::kPacket3PreambleCntl, body);
}

void AmdSiPm4Writer::preamble_end_clear_state() {
  const uint32_t body[1] = {g6::kPacket3PreambleCntl_Packet3PreambleEndClearState};
  type3(g6::kPacket3PreambleCntl, body);
}

void AmdSiPm4Writer::context_control(uint32_t load_enables, uint32_t shadow_enables) {
  const uint32_t body[2] = {load_enables, shadow_enables};
  type3(g6::kPacket3ContextControl, body);
}

void AmdSiPm4Writer::switch_buffer() {
  const uint32_t body[1] = {0};
  type3(g6::kPacket3SwitchBuffer, body);
}

void AmdSiPm4Writer::event_write(uint32_t event_type, uint32_t event_index) {
  if (event_type > 0x3F || event_index > 0xF) [[unlikely]] {
    fail();
    return;
  }
  const uint32_t body[1] = {event_type << g6::kPacket3EventWrite_EventTypeShift | event_index << g6::kPacket3EventWrite_EventIndexShift};
  type3(g6::kPacket3EventWrite, body);
}

void AmdSiPm4Writer::indirect_buffer(IbEngine engine, uint64_t address, uint32_t words, uint32_t vmid, bool valid) {
  if ((address & 3) != 0 || address >= kGfx7PacketAddressLimit || words == 0 || words > kIbLengthMask || (words & 7) != 0 || vmid > 15 ||
      (valid && generation_ != Generation::Gfx7)) [[unlikely]] {
    fail();
    return;
  }
  uint32_t opcode = ib_opcode_;
  if (engine == IbEngine::Constant) opcode = generation_ == Generation::Gfx6 ? g6::kPacket3IndirectBufferConst : g7::kPacket3IndirectBufferConst;
  const uint32_t body[3] = {low(address) | kBigEndianIbSwap, high(address) & 0xFFFF, words | vmid << kIbVmidShift | (valid ? kIbValid : 0)};
  type3(opcode, body);
}

void AmdSiPm4Writer::surface_sync(uint32_t actions, uint32_t size, uint32_t base, uint32_t interval) {
  const uint32_t body[4] = {actions, size, base, interval};
  type3(g6::kPacket3SurfaceSync, body);
}

void AmdSiPm4Writer::acquire_mem(uint32_t actions) {
  if (generation_ != Generation::Gfx7) [[unlikely]] {
    fail();
    return;
  }
  const uint32_t body[6] = {actions, 0xFFFFFFFFu, 0xFF, 0, 0, 0xA};
  type3(g7::kPacket3AquireMem, body);
}

void AmdSiPm4Writer::flush_shader_caches(RingKind ring, uint32_t vmid) {
  if (vmid > 15) [[unlikely]] {
    fail();
    return;
  }
  if (generation_ == Generation::Gfx6) {
    if (!room(3 + 5)) [[unlikely]] return;
    set_register(RegisterRange::Config, g6::kCpCoherCntl2, vmid);
    surface_sync(kCoherShaderCaches, 0xFFFFFFFFu, 0, 10);
    return;
  }
  if (ring == RingKind::Graphics) {
    surface_sync(kCoherShaderCaches, 0xFFFFFFFFu, 0, 0xA);
  } else {
    acquire_mem(kCoherShaderCaches);
  }
}

void AmdSiPm4Writer::fence(RingKind ring, uint64_t address, uint64_t sequence, bool interrupt, bool data64) {
  const uint64_t alignment = data64 ? 8 : 4;
  if (!address_fits(address, alignment) || (data64 && generation_ == Generation::Gfx6) || (!data64 && sequence > 0xFFFFFFFFu)) [[unlikely]] {
    fail();
    return;
  }
  const uint32_t int_sel = interrupt ? kIntSelConfirmed : 0;
  const uint32_t data_sel = data64 ? kDataSel64 : kDataSel32;
  if (generation_ == Generation::Gfx6) {
    // 10.4 GFX6: flush for VMID 0, then the end-of-pipe write.
    if (!room(3 + 5 + 6)) [[unlikely]] return;
    flush_shader_caches(ring, 0);
    const uint32_t body[5] = {kEventCacheFlushAndInvTs | kEventIndex5, low(address), (high(address) & 0xFF) | data_sel | int_sel,
                              low(sequence), 0};
    type3(g6::kPacket3EventWriteEop, body);
    return;
  }
  const uint32_t action = kEopTcl1Action | kEopTcAction | kEventCacheFlushAndInvTs | kEventIndex5;
  if (ring == RingKind::Graphics) {
    // 10.4 GFX7 graphics: sequence - 1 without an interrupt, then the sequence with it (the end-of-pipe flush ordering workaround).
    if (!room(12)) [[unlikely]] return;
    const uint64_t previous = data64 ? sequence - 1 : static_cast<uint32_t>(sequence - 1);
    const uint32_t first[5] = {action, low(address), (high(address) & 0xFFFF) | data_sel, low(previous), high(previous)};
    type3(g7::kPacket3EventWriteEop, first);
    const uint32_t second[5] = {action, low(address), (high(address) & 0xFFFF) | data_sel | int_sel, low(sequence), high(sequence)};
    type3(g7::kPacket3EventWriteEop, second);
    return;
  }
  const uint32_t body[6] = {action, data_sel | int_sel, low(address), high(address) & 0xFFFF, low(sequence), high(sequence)};
  type3(g7::kPacket3ReleaseMem, body);
}

void AmdSiPm4Writer::wait_reg_mem(const Pm4WaitRegMem& wait) {
  const bool bad_engine = wait.engine == Pm4Engine::Ce;
  // Write-wait-write works on registers (10.5); the GFX6 register set has no operation field.
  const bool bad_operation = wait.write_wait_write && (wait.memory || generation_ != Generation::Gfx7);
  const bool bad_address = wait.memory ? !address_fits(wait.address, 4) : (wait.address & 3) != 0 || wait.address >= 0x40000;
  if (bad_engine || bad_operation || bad_address || (wait.second_register & 3) != 0 || wait.second_register >= 0x40000) [[unlikely]] {
    fail();
    return;
  }
  const uint32_t word1 = static_cast<uint32_t>(wait.function) << g6::kPacket3WaitRegMem_WaitRegMemFunctionShift |
                         uint32_t{wait.memory} << g6::kPacket3WaitRegMem_WaitRegMemMemSpaceShift |
                         uint32_t{wait.write_wait_write} << kWaitOperationShift |
                         static_cast<uint32_t>(wait.engine) << g6::kPacket3WaitRegMem_WaitRegMemEngineShift;
  uint32_t word2 = 0, word3 = 0;
  if (wait.memory) {
    word2 = low(wait.address);
    word3 = high(wait.address) & 0xFFFF;
  } else {
    word2 = low(wait.address) >> 2;
    word3 = wait.second_register >> 2;
  }
  const uint32_t body[6] = {word1, word2, word3, wait.reference, wait.mask, wait.interval};
  type3(g6::kPacket3WaitRegMem, body);
}

void AmdSiPm4Writer::pipeline_sync(RingKind ring, uint64_t address, uint32_t sequence) {
  Pm4WaitRegMem wait;
  wait.function = WaitFunction::Equal;
  wait.memory = true;
  wait.engine = ring == RingKind::Graphics ? Pm4Engine::Pfp : Pm4Engine::Me;
  wait.address = address;
  wait.reference = sequence;
  wait.mask = 0xFFFFFFFFu;
  wait.interval = 4;
  wait_reg_mem(wait);
}

void AmdSiPm4Writer::mem_semaphore(uint64_t address, bool signal, SemaphoreClient client, bool mailbox) {
  if ((address & 7) != 0 || address >= kGfx6PacketAddressLimit) [[unlikely]] {
    fail();
    return;
  }
  const uint32_t body[2] = {low(address), (high(address) & 0xFF) | (mailbox ? kSemaphoreMailbox : 0) | static_cast<uint32_t>(client) << 24 |
                                              (signal ? kSemaphoreSignal : kSemaphoreWait)};
  type3(g6::kPacket3MemSemaphore, body);
}

void AmdSiPm4Writer::pfp_sync_me() {
  const uint32_t body[1] = {0};
  type3(g6::kPacket3PfpSyncMe, body);
}

void AmdSiPm4Writer::cond_exec(uint64_t address, uint32_t count) {
  if (generation_ != Generation::Gfx7 || !address_fits(address, 4) || count >= kPm4MaxBody) [[unlikely]] {
    fail();
    return;
  }
  const uint32_t body[4] = {low(address), high(address), 0, count};
  type3(g7::kPacket3CondExec, body);
}

void AmdSiPm4Writer::write_data(WriteDestination destination, Pm4Engine engine, uint64_t address, ArrayView<const uint32_t> data, bool confirm,
                                bool increment) {
  const bool to_register = destination == WriteDestination::Register;
  const bool bad_address = to_register ? (address & 3) != 0 || address >= 0x40000 : !address_fits(address, 4);
  // GDS, TC L2 and asynchronous memory are GFX7 destinations; GFX6 knows register and memory (10.4, StateRegisters 7: MEM_GRBM = 1).
  const bool bad_destination = generation_ == Generation::Gfx6 && destination != WriteDestination::Register && destination != WriteDestination::Memory;
  if (bad_address || bad_destination || data.size() == 0 || data.size() + 3 > kPm4MaxBody) [[unlikely]] {
    fail();
    return;
  }
  if (!room(4 + data.size())) [[unlikely]] return;
  put(pm4_type3(g6::kPacket3WriteData, static_cast<uint32_t>(data.size() + 3)));
  put(static_cast<uint32_t>(destination) << g6::kPacket3WriteData_WriteDataDstSelShift | (increment ? 0 : kWriteNoIncrement) |
      (confirm ? kWriteConfirm : 0) | static_cast<uint32_t>(engine) << g6::kPacket3WriteData_WriteDataEngineSelShift);
  put(to_register ? low(address) >> 2 : low(address));
  put(to_register ? 0 : high(address));
  for (const uint32_t v : data) put(v);
}

void AmdSiPm4Writer::write_register(Pm4Engine engine, uint32_t offset, uint32_t value) {
  const uint32_t data[1] = {value};
  write_data(WriteDestination::Register, engine, offset, ArrayView<const uint32_t>(data, 1));
}

void AmdSiPm4Writer::hdp_flush(RingKind ring, uint8_t requester_bit) {
  if (generation_ == Generation::Gfx6) {
    write_register(ring == RingKind::Graphics ? Pm4Engine::Pfp : Pm4Engine::Me, g6::kHdpMemCoherencyFlushCntl, 1);
    return;
  }
  if (requester_bit > 11) [[unlikely]] {
    fail();
    return;
  }
  Pm4WaitRegMem wait;
  wait.function = WaitFunction::Equal;
  wait.write_wait_write = true;
  wait.engine = ring == RingKind::Graphics ? Pm4Engine::Pfp : Pm4Engine::Me;
  wait.address = g7::kGpuHdpFlushReq;
  wait.second_register = g7::kGpuHdpFlushDone;
  wait.reference = 1u << requester_bit;
  wait.mask = 1u << requester_bit;
  wait.interval = 0x20;
  wait_reg_mem(wait);
}

uint32_t AmdSiPm4Writer::cp_dma_packets(uint64_t bytes) {
  return static_cast<uint32_t>((bytes + kCpDmaMaxBytes - 1) / kCpDmaMaxBytes);
}

void AmdSiPm4Writer::cp_dma_one(uint64_t destination, uint64_t source_or_data, uint32_t bytes, bool fill, bool sync, Pm4Engine engine) {
  const uint32_t sync_bit = sync ? kCpSync : 0;
  const uint32_t source_select = fill ? kCpDmaSourceData : 0;
  const uint32_t engine_bit = engine == Pm4Engine::Pfp ? 1 : 0;
  if (generation_ == Generation::Gfx6) {
    const uint32_t body[5] = {low(source_or_data), (fill ? 0 : high(source_or_data) & 0xFF) | sync_bit | source_select |
                                                       engine_bit << g6::kPacket3CpDma_Packet3CpDmaEngineShift,
                              low(destination), high(destination) & 0xFF, bytes};
    type3(g6::kPacket3CpDma, body);
    return;
  }
  const uint32_t body[6] = {engine_bit | sync_bit | source_select, low(source_or_data), fill ? 0 : high(source_or_data) & 0xFFFF,
                            low(destination), high(destination) & 0xFFFF, bytes};
  type3(g7::kPacket3DmaData, body);
}

void AmdSiPm4Writer::cp_dma_copy(uint64_t destination, uint64_t source, uint64_t bytes, Pm4Engine engine) {
  const uint64_t limit = address_limit();
  if (engine == Pm4Engine::Ce || destination >= limit || source >= limit || bytes > limit - destination || bytes > limit - source) [[unlikely]] {
    fail();
    return;
  }
  const uint32_t packets = cp_dma_packets(bytes);
  if (!room(uint64_t{packets} * (generation_ == Generation::Gfx6 ? 6 : 7))) [[unlikely]] return;
  for (uint32_t i = 0; i < packets; ++i) {
    const uint64_t done = uint64_t{i} * kCpDmaMaxBytes;
    const uint64_t left = bytes - done;
    const uint32_t chunk = left < kCpDmaMaxBytes ? static_cast<uint32_t>(left) : kCpDmaMaxBytes;
    cp_dma_one(destination + done, source + done, chunk, false, i + 1 == packets, engine);
  }
}

void AmdSiPm4Writer::cp_dma_fill(uint64_t destination, uint32_t value, uint64_t bytes, Pm4Engine engine) {
  const uint64_t limit = address_limit();
  if (engine == Pm4Engine::Ce || destination >= limit || bytes > limit - destination) [[unlikely]] {
    fail();
    return;
  }
  const uint32_t packets = cp_dma_packets(bytes);
  if (!room(uint64_t{packets} * (generation_ == Generation::Gfx6 ? 6 : 7))) [[unlikely]] return;
  for (uint32_t i = 0; i < packets; ++i) {
    const uint64_t done = uint64_t{i} * kCpDmaMaxBytes;
    const uint64_t left = bytes - done;
    const uint32_t chunk = left < kCpDmaMaxBytes ? static_cast<uint32_t>(left) : kCpDmaMaxBytes;
    cp_dma_one(destination + done, value, chunk, true, i + 1 == packets, engine);
  }
}

void AmdSiPm4Writer::vm_flush(RingKind ring, uint32_t vmid, uint64_t directory, bool program_sh_mem, uint8_t hdp_requester_bit) {
  if (vmid == 0 || vmid > 15 || (directory & 0xFFF) != 0 || directory >= kGfx6PacketAddressLimit) [[unlikely]] {
    fail();
    return;
  }
  const Pm4Engine engine = ring == RingKind::Graphics ? Pm4Engine::Pfp : Pm4Engine::Me;
  const bool sh_mem = generation_ == Generation::Gfx7 && program_sh_mem;
  // Words: base 5, SH_MEM 6 * 5, HDP 5 (GFX6) or 7 (GFX7), invalidate 5, wait 7, PFP_SYNC_ME 2.
  const uint64_t words = 5 + (sh_mem ? 30 : 0) + (generation_ == Generation::Gfx6 ? 5 : 7) + 5 + 7 + (ring == RingKind::Graphics ? 2 : 0);
  if (!room(words)) [[unlikely]] return;
  const uint32_t base_register = vmid < 8 ? g6::kVmContext0PageTableBaseAddr + 4 * vmid : g6::kVmContext8PageTableBaseAddr + 4 * (vmid - 8);
  write_register(engine, base_register, static_cast<uint32_t>(directory >> 12));
  if (sh_mem) {
    write_register(engine, g7::kSrbmGfxCntl, AmdSiRegisterAccess::srbm_value(0, 0, 0, vmid));
    write_register(engine, g7::kShMemBases, 0);
    write_register(engine, g7::kShMemConfig, 0);
    write_register(engine, g7::kShMemApe1Base, 1);
    write_register(engine, g7::kShMemApe1Limit, 0);
    write_register(engine, g7::kSrbmGfxCntl, 0);
  }
  hdp_flush(ring, hdp_requester_bit);
  write_register(engine, g6::kVmInvalidateRequest, 1u << vmid);
  Pm4WaitRegMem wait;
  wait.function = WaitFunction::Always;
  wait.engine = Pm4Engine::Me;
  wait.address = g6::kVmInvalidateRequest;
  wait.reference = 0;
  wait.mask = 0;
  wait.interval = 0x20;
  wait_reg_mem(wait);
  if (ring == RingKind::Graphics) pfp_sync_me();
}

void AmdSiPm4Writer::increment_ce_counter() {
  const uint32_t body[1] = {1};   // bit 0: increment the CE counter
  type3(g6::kPacket3IncrementCeCounter, body);
}

void AmdSiPm4Writer::increment_de_counter() {
  const uint32_t body[1] = {0};
  type3(g6::kPacket3IncrementDeCounter, body);
}

void AmdSiPm4Writer::wait_on_ce_counter(bool conditional_surface_sync, bool force_sync) {
  const uint32_t body[1] = {uint32_t{conditional_surface_sync} | uint32_t{force_sync} << 1};
  type3(g6::kPacket3WaitOnCeCounter, body);
}

void AmdSiPm4Writer::wait_on_de_counter_diff(uint32_t difference) {
  const uint32_t body[1] = {difference};
  type3(g6::kPacket3WaitOnDeCounterDiff, body);
}

void AmdSiPm4Writer::write_const_ram(uint32_t offset, ArrayView<const uint32_t> data) {
  const uint64_t end = uint64_t{offset} + 4 * uint64_t{data.size()};
  if ((offset & 3) != 0 || data.size() == 0 || end > kCeRamBytes || data.size() + 1 > kPm4MaxBody) [[unlikely]] {
    fail();
    return;
  }
  if (!room(2 + data.size())) [[unlikely]] return;
  put(pm4_type3(g6::kPacket3WriteConstRam, static_cast<uint32_t>(data.size() + 1)));
  put(offset);
  for (const uint32_t v : data) put(v);
}

void AmdSiPm4Writer::load_const_ram(uint64_t address, uint32_t dwords, uint32_t offset) {
  const uint64_t end = uint64_t{offset} + 4 * uint64_t{dwords};
  if (!address_fits(address, 32) || dwords == 0 || (dwords & 7) != 0 || dwords >= (1u << 15) || (offset & 31) != 0 || end > kCeRamBytes)
      [[unlikely]] {
    fail();
    return;
  }
  const uint32_t body[4] = {low(address), high(address), dwords, offset};
  type3(g6::kPacket3LoadConstRam, body);
}

void AmdSiPm4Writer::dump_const_ram(uint32_t offset, uint32_t dwords, uint64_t address) {
  const uint64_t end = uint64_t{offset} + 4 * uint64_t{dwords};
  if (!address_fits(address, 4) || dwords == 0 || dwords >= (1u << 15) || (offset & 3) != 0 || end > kCeRamBytes) [[unlikely]] {
    fail();
    return;
  }
  const uint32_t body[4] = {offset, dwords, low(address), high(address)};
  type3(g6::kPacket3DumpConstRam, body);
}

void AmdSiPm4Writer::gds_switch(uint32_t vmid, uint32_t gds_base, uint32_t gds_size, uint32_t gws_base, uint32_t gws_size, uint32_t oa_base,
                                uint32_t oa_size) {
  const bool bad_gws = gws_base > 0xFFFF || gws_size > 0xFFFF;
  const bool bad_oa = oa_base > 16 || oa_size > 16 - oa_base;
  if (generation_ != Generation::Gfx7 || vmid > 15 || bad_gws || bad_oa) [[unlikely]] {
    fail();
    return;
  }
  if (!room(4 * 5)) [[unlikely]] return;
  const uint32_t oa_mask = static_cast<uint32_t>((uint64_t{1} << (oa_size + oa_base)) - (uint64_t{1} << oa_base));
  write_register(Pm4Engine::Me, kGdsVmid0Base + 8 * vmid, gds_base);
  write_register(Pm4Engine::Me, kGdsVmid0Base + 8 * vmid + 4, gds_size);
  write_register(Pm4Engine::Me, kGdsGwsVmid0 + 4 * vmid, gws_size << 16 | gws_base);
  write_register(Pm4Engine::Me, kGdsOaVmid0 + 4 * vmid, oa_mask);
}

void AmdSiPm4Writer::gds_compute_max_wave_id(uint32_t value) {
  if (generation_ != Generation::Gfx7) [[unlikely]] {
    fail();
    return;
  }
  write_register(Pm4Engine::Me, kGdsComputeMaxWaveId, value);
}

}  // namespace hardware::amd_si
