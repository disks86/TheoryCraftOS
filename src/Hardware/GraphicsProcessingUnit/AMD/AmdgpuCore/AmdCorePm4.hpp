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

// The PM4 packets the kernel itself writes on the GFX, compute and KIQ rings of GC 9 to 12 (docs/Hardware/AMD/AmdgpuCore.md 10.3 to 10.7):
// the header types, the padding NOP, the register-setting packets with their ranges, WRITE_DATA, WAIT_REG_MEM (also "write then wait"),
// COPY_DATA, RELEASE_MEM per generation, INDIRECT_BUFFER with the GFX and compute control words, CONTEXT_CONTROL, FRAME_CONTROL, COND_EXEC,
// the KIQ packets SET_RESOURCES, MAP_QUEUES, UNMAP_QUEUES and QUERY_STATUS, and the user-queue packets of 10.11. Opcodes and control fields
// come from the generated AmdCorePacketTables.hpp.
//
// The writer works on a linear buffer (an IB) or on a ring (a power-of-two buffer written from a start position with wrap-around). Every
// emitter checks its arguments and the room left; the first failure makes the writer fail for good (ok() false), and nothing is written past
// the room it was given. Not synchronized: one writer per ring reservation.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreIdentify.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCorePacketTables.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/Optional.hpp"

namespace hardware::amd_core {

// The command-processor generation, from the GC major version (9, 10, 11, 12). Absent for anything else.
enum class CpGeneration : uint8_t { kGfx9, kGfx10, kGfx11, kGfx12 };
[[nodiscard]] Optional<CpGeneration> cp_generation(IpVersion gc);

namespace pm4 {
// 10.3: the header types.
inline constexpr uint32_t kType2Filler = 0x80000000u;
constexpr uint32_t type0_header(uint32_t first_register, uint32_t data_words) {
  return (0u << 30) | (((data_words - 1u) & 0x3FFFu) << 16) | (first_register & 0xFFFFu);
}
constexpr uint32_t type3_header(uint8_t opcode, uint32_t count, bool compute = false, bool predicate = false) {
  return (3u << 30) | ((count & 0x3FFFu) << 16) | (uint32_t{opcode} << 8) | (uint32_t{compute} << 1) | uint32_t{predicate};
}
// The one-word padding NOP of 10.1: a type-3 NOP whose count is 0x3FFF ("skip to the next packet header").
inline constexpr uint32_t kPaddingNop = type3_header(packet::pm4_gfx10::nop::kOpcode, 0x3FFF);

struct Header {
  uint8_t type = 0;
  uint32_t count = 0;            // type 0: data words - 1; type 3: words after the header - 1
  uint8_t opcode = 0;            // type 3
  uint16_t first_register = 0;   // type 0
  bool compute = false, predicate = false;
  // The words the packet takes, header included (type 2: 1; the padding NOP: 1).
  uint32_t words() const;
};
Header decode_header(uint32_t word);

// The register ranges of 10.3 (dword indices, end exclusive).
enum class RegisterSpace : uint8_t { kConfig, kSh, kContext, kUconfig };
struct RegisterRange {
  uint32_t start, end;
  uint8_t opcode;
};
RegisterRange register_range(RegisterSpace space);
}  // namespace pm4

// WAIT_REG_MEM compare functions and the other enumerations of 10.5.
enum class WaitFunction : uint8_t { kAlways = 0, kLess = 1, kLessEqual = 2, kEqual = 3, kNotEqual = 4, kGreaterEqual = 5, kGreater = 6 };
enum class CpEngine : uint8_t { kMe = 0, kPfp = 1 };
// RELEASE_MEM / fence emission flags of 10.6.
inline constexpr uint32_t kFenceFlag64Bit = 1, kFenceFlagInterrupt = 2, kFenceFlagWritebackOnly = 4, kFenceFlagExec = 8;

// The INDIRECT_BUFFER control word options of 10.4 step 7.
struct IbOptions {
  bool compute = false;        // compute ring (MEC) layout: VALID set, INHERIT_VMID at bit 30
  uint32_t vmid = 0;
  bool preemptible = false;    // GFX: PRE_ENA
  bool pre_resume = false;     // GFX: PRE_RESUME
  bool inherit_vmid = false;   // GFX bit 22, compute bit 30 (user queues, 10.11 step 4)
  bool chain = false;
  bool privileged = false;
  uint32_t cache_policy = 0;   // GC 11 and 12 only
};

// The KIQ packets of 10.7.
enum class KiqEngine : uint8_t { kCompute = 0, kGfx = 4, kMes = 5 };
struct MapQueue {
  uint32_t queue = 0, pipe = 0, me = 0;   // ME: GFX 0, compute 1, MES 2
  KiqEngine engine = KiqEngine::kCompute;
  uint32_t vmid = 0;
  uint32_t queue_type = 0;
  uint32_t doorbell_slot = 0;             // 32-bit slot index (4.4)
  uint64_t mqd_address = 0;
  uint64_t wptr_address = 0;
};
enum class UnmapAction : uint8_t { kPreempt = 0, kReset = 1, kDisableProcess = 2, kPreemptNoUnmap = 3 };
struct UnmapQueue {
  UnmapAction action = UnmapAction::kPreempt;
  KiqEngine engine = KiqEngine::kCompute;
  uint32_t doorbell_slot = 0;
  uint64_t fence_address = 0;   // action 3 only
  uint64_t fence_value = 0;
};
// The KIQ's queue mask bit for one kernel queue (10.7 SET_RESOURCES).
constexpr uint32_t kiq_queue_bit(uint32_t mec, uint32_t pipe, uint32_t queue) { return mec * 32 + pipe * 8 + queue; }

class AmdCorePm4Writer {
 public:
  // A linear buffer (an IB): words 0 .. buffer.size() - 1.
  AmdCorePm4Writer(ArrayView<uint32_t> buffer, CpGeneration generation);
  // A ring of `buffer.size()` words (a power of two): `room` words from word `start`, wrapping at the end.
  AmdCorePm4Writer(ArrayView<uint32_t> ring, uint32_t start, uint32_t room, CpGeneration generation);

  bool ok() const { return ok_; }
  // Marks the writer failed (a caller that found its own request invalid); nothing more is written.
  void refuse() { ok_ = false; }
  uint32_t written() const { return count_; }   // words written so far
  uint32_t room() const { return room_ - count_; }
  CpGeneration generation() const { return generation_; }
  // The position (ring word index) of the next word, for patching and for the skip counts of COND_EXEC.
  uint32_t position() const { return wrap(start_ + count_); }

  // Raw words (another packet the caller formed); fails without room.
  void word(uint32_t value);
  // 10.1: `words` one-word padding NOPs.
  void pad(uint32_t words);
  // A NOP packet that takes `words` words (at least 1).
  void nop(uint32_t words);

  // 10.3: SET_*_REG of consecutive registers from dword index `reg`; the run must lie inside the space's range.
  void set_registers(pm4::RegisterSpace space, uint32_t reg, ArrayView<const uint32_t> values);
  void set_register(pm4::RegisterSpace space, uint32_t reg, uint32_t value) { set_registers(space, reg, ArrayView<const uint32_t>(&value, 1)); }

  // 10.5 WRITE_DATA to a register (dword index, at most 18 bits): no address increment when `one_address`.
  void write_register(uint32_t reg, uint32_t value, CpEngine engine = CpEngine::kMe, bool confirm = true, bool one_address = false);
  // WRITE_DATA of `values` to memory at `address` (4-byte aligned), with write confirm.
  void write_memory(uint64_t address, ArrayView<const uint32_t> values, CpEngine engine = CpEngine::kMe, bool confirm = true);
  // WAIT_REG_MEM on memory (`address` 4-byte aligned) until (value & mask) <function> reference.
  void wait_memory(uint64_t address, uint32_t reference, uint32_t mask, WaitFunction function, uint32_t interval, CpEngine engine = CpEngine::kMe);
  // WAIT_REG_MEM on a register (dword index).
  void wait_register(uint32_t reg, uint32_t reference, uint32_t mask, WaitFunction function, uint32_t interval, CpEngine engine = CpEngine::kMe);
  // WAIT_REG_MEM operation 1: write `reference` to `write_reg`, then wait until (`wait_reg` & mask) == reference (HDP flush, TLB REQ/ACK).
  void write_then_wait(uint32_t write_reg, uint32_t wait_reg, uint32_t reference, uint32_t mask, uint32_t interval = 0x20,
                       CpEngine engine = CpEngine::kMe);
  // COPY_DATA of a register into memory (a write-back slot, `address` 4-byte aligned) with write confirm (6.8, 10.2).
  void copy_register_to_memory(uint32_t reg, uint64_t address);
  // RELEASE_MEM: the ring fence of 10.5 (flags kFenceFlag*). A 64-bit value needs an 8-byte aligned address, a 32-bit one 4 bytes.
  void release_mem(uint64_t address, uint64_t sequence, uint32_t flags);
  // The control word of an INDIRECT_BUFFER (absent on bad options or an IB of 2^20 words or more).
  [[nodiscard]] Optional<uint32_t> ib_control(uint32_t size_words, const IbOptions& options) const;
  void indirect_buffer(uint64_t address, uint32_t size_words, const IbOptions& options);
  // CONTEXT_CONTROL of 10.4 step 5.
  void context_control(bool context_switch);
  // FRAME_CONTROL start (command 0) or end (command 1), with TMZ.
  void frame_control(bool end, bool tmz);
  // PFP_SYNC_ME (9.7 ring flush step 5) and SWITCH_BUFFER (10.4 step 12): one data word 0 each.
  void pfp_sync_me();
  void switch_buffer();
  // COND_EXEC on `address` (8-byte aligned slot) with a skip count to be patched: returns the position of the count word, or absent.
  [[nodiscard]] Optional<uint32_t> cond_exec(uint64_t address, bool userq_overrule = false);
  // Writes the skip count of a COND_EXEC: the words from after its count word to the current position (wrapping in a ring).
  void patch_cond_exec(uint32_t count_position);

  // 10.7 KIQ packets.
  void set_resources(uint64_t queue_mask, uint64_t cleaner_shader_address);
  void map_queues(const MapQueue& queue);
  void unmap_queues(const UnmapQueue& queue);
  void query_status(uint32_t doorbell_slot, KiqEngine engine, uint64_t fence_address, uint64_t fence_value);
  // 9.7 flush by PASID: INVALIDATE_TLBS with DST_SEL 1, ALL_HUB, the PASID (16 bits) and the flush type (0 to 2).
  void invalidate_tlbs(uint32_t pasid, uint32_t flush_type, bool all_hub);
  // The KIQ fence of 10.5: WRITE_DATA of the sequence to memory and, when interrupting, 0x20000000 to CPC_INT_STATUS (`int_status_reg`).
  void kiq_fence(uint64_t address, uint32_t sequence, bool interrupt, uint32_t int_status_reg);

  // 10.11 user-queue packets.
  void fence_wait_multi(ArrayView<const uint64_t> addresses, ArrayView<const uint64_t> values, bool pfp, bool preemptible,
                        uint32_t cache_policy = 0);
  void hdp_flush_packet();                 // HDP_FLUSH (0x95), one data word 0
  void protected_fence_signal();           // PROTECTED_FENCE_SIGNAL (0xD0), one data word 0

 private:
  uint32_t wrap(uint32_t index) const { return index & mask_; }
  bool reserve(uint32_t words);
  void put(uint32_t value);
  void fail() { ok_ = false; }
  void header(uint8_t opcode, uint32_t count) { put(pm4::type3_header(opcode, count)); }

  ArrayView<uint32_t> buffer_;
  uint32_t mask_ = 0xFFFFFFFFu;
  uint32_t start_ = 0, room_ = 0, count_ = 0;
  CpGeneration generation_;
  bool ok_ = true;
};

// The RELEASE_MEM first control word of 10.5 for a generation and the fence flags.
uint32_t release_mem_event_word(CpGeneration generation, uint32_t flags);
// The packet's name in the generation's opcode table (GFX9 or GFX10+), or nullptr.
const char* pm4_opcode_name(CpGeneration generation, uint8_t opcode);

}  // namespace hardware::amd_core
