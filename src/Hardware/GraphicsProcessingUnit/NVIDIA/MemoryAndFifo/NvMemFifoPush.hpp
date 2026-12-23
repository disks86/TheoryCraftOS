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

// Pushbuffers and GPFIFO entries (docs/Hardware/Nvidia/MemoryAndFifo.md 10.3, 10.4 and 10.8).
//
// NvMemFifoPushWriter encodes every method-header form of the three header families (NV04-NV4x DMA channels, NV50-GT21x and GF100+
// GPFIFO channels) and the host synchronization methods, into a caller-supplied word buffer. A call that does not fit, or whose arguments
// the chip's channel class does not accept, writes nothing and returns false; the writer then refuses every later call (failed()) so a
// half-built stream cannot be submitted by accident.
//
// NvMemFifoPushReader decodes a stream as the PBDMA / DMA pusher would and is the validator the driver runs on a pushbuffer it did not
// write itself (and that tests run on every truncated prefix and bit flip). It reports each command with its data, and stops at the
// first word that breaks a rule of the document: a reserved opcode, a form the chip's class does not have, data running past the end.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoChip.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::nv_memfifo {

enum class NvMemFifoHeaderFormat : uint8_t { Nv04, Nv50, Gf100 };
NvMemFifoHeaderFormat nvmf_header_format(const NvMemFifoChip& chip);

// ---- Header words (10.3). Arguments are not checked here: the writer checks them before it uses these. ----
inline constexpr uint32_t kNvmfNop = 0x00000000;
inline constexpr uint32_t kNvmfReturn = 0x00020000;          // NV25+ RETURN
inline constexpr uint32_t kNvmfEndSegment = 0xe0000000;      // GF100+ END_PB_SEGMENT
constexpr uint32_t nvmf_nv04_increasing(uint32_t subc, uint32_t method, uint32_t count) { return (count << 18) | (subc << 13) | method; }
constexpr uint32_t nvmf_nv04_non_increasing(uint32_t subc, uint32_t method, uint32_t count) { return 0x40000000u | (count << 18) | (subc << 13) | method; }
constexpr uint32_t nvmf_nv04_jump(uint32_t offset) { return 0x20000000u | (offset & 0x1ffffffcu); }
constexpr uint32_t nvmf_nv04_jump_long(uint32_t offset) { return (offset & ~3u) | 1u; }
constexpr uint32_t nvmf_nv04_call(uint32_t offset) { return (offset & ~3u) | 2u; }
constexpr uint32_t nvmf_nv50_double_header(uint32_t subc, uint32_t method) { return 0x00030000u | (subc << 13) | method; }
constexpr uint32_t nvmf_subdevice_mask_set(uint32_t mask) { return 0x00010000u | (mask << 4); }
constexpr uint32_t nvmf_subdevice_mask_store(uint32_t mask) { return 0x00020000u | (mask << 4); }
inline constexpr uint32_t kNvmfSubdeviceMaskUse = 0x00030000;
constexpr uint32_t nvmf_gf100_increasing(uint32_t subc, uint32_t method, uint32_t count) { return 0x20000000u | (count << 16) | (subc << 13) | (method >> 2); }
constexpr uint32_t nvmf_gf100_non_increasing(uint32_t subc, uint32_t method, uint32_t count) { return 0x60000000u | (count << 16) | (subc << 13) | (method >> 2); }
constexpr uint32_t nvmf_gf100_immediate(uint32_t subc, uint32_t method, uint32_t data) { return 0x80000000u | (data << 16) | (subc << 13) | (method >> 2); }
constexpr uint32_t nvmf_gf100_increase_once(uint32_t subc, uint32_t method, uint32_t count) { return 0xa0000000u | (count << 16) | (subc << 13) | (method >> 2); }

// ---- Host-method arguments (10.8) ----
enum class NvMemFifoSemaphoreOp : uint8_t { Acquire, Release, AcquireGeq, AcquireAnd };

// SEM_EXECUTE (0xc36f+) operations.
enum class NvMemFifoSemExecuteOp : uint8_t { Acquire = 0, Release = 1, AcquireStrictGeq = 2, AcquireCircGeq = 3, AcquireAnd = 4, AcquireNor = 5,
                                             Reduction = 6 };
enum class NvMemFifoReduction : uint8_t { Imin = 0, Imax = 1, Ixor = 2, Iand = 3, Ior = 4, Iadd = 5, Inc = 6, Dec = 7 };

struct NvMemFifoSemExecute {
  NvMemFifoSemExecuteOp op = NvMemFifoSemExecuteOp::Release;
  bool acquire_switch_tsg = false;
  bool release_wait_for_idle = false;   // bit 20: 1 = wait for idle in this interface
  bool payload_64 = false;
  bool release_timestamp = false;
  NvMemFifoReduction reduction = NvMemFifoReduction::Imin;
  bool reduction_unsigned = false;
};
// The SEM_EXECUTE word; empty when the class does not accept the combination (Blackwell keeps only ACQUIRE/RELEASE, RELEASE_WFI and
// PAYLOAD_SIZE).
[[nodiscard]] bool nvmf_sem_execute_value(const NvMemFifoChip& chip, const NvMemFifoSemExecute& op, uint32_t* out);

// The SEMAPHORED word (0x826f-0xc86f). `wait_for_idle` and `four_byte` apply to releases and are encoded with this interface's polarity
// (bit 20: 0 = wait); NV84 (0x826f) knows only ACQUIRE, RELEASE and ACQ_GEQ and neither bit 12, 20 nor 24.
[[nodiscard]] bool nvmf_semaphored_value(const NvMemFifoChip& chip, NvMemFifoSemaphoreOp op, bool acquire_switch, bool wait_for_idle,
                                         bool four_byte, uint32_t* out);

// MEM_OP TLB invalidate and membar arguments.
struct NvMemFifoMemOpInvalidate {
  bool all_pdbs = true;                 // ignore pdb_address
  uint64_t pdb_address = 0;             // page directory, 4 KiB aligned
  uint8_t pdb_aperture = 0;             // 0 VRAM, 2 system coherent, 3 system non-coherent
  bool disable_gpc = false;
  // Volta+ fields
  uint8_t replay = 0;                   // 0 none ... 5 CANCEL_VA_GLOBAL
  uint8_t ack_type = 0;                 // 0 none, 1 globally, 2 intranode
  uint8_t page_table_level = 0;         // 0 all, 1 PTE only, 2..7 up to PDE0..PDE5
  bool sysmembar = false;               // also order system-memory writes
};

class NvMemFifoPushWriter {
 public:
  NvMemFifoPushWriter(const NvMemFifoChip& chip, ArrayView<uint32_t> buffer);

  uint64_t size() const { return used_; }
  ArrayView<const uint32_t> words() const { return ArrayView<const uint32_t>(buffer_.data(), used_); }
  bool failed() const { return failed_; }
  void reset() { used_ = 0; failed_ = false; }
  // Takes back the words written after `size` (an earlier size()) and clears the failed state: a caller that appends a group of commands
  // that must go in whole undoes a partial group with it. False (nothing changed) for a size beyond what was written.
  [[nodiscard]] bool rewind(uint64_t size) {
    if (size > used_) [[unlikely]] return false;
    used_ = size;
    failed_ = false;
    return true;
  }
  uint64_t remaining() const { return buffer_.size() - used_; }
  NvMemFifoHeaderFormat format() const { return format_; }

  // Method data. Counts above one header's limit are split into several headers (NV50 non-increasing writes use the double header); a
  // method range that would run past the class's last method is refused.
  [[nodiscard]] bool increasing(uint32_t subc, uint32_t method, ArrayView<const uint32_t> data);
  [[nodiscard]] bool non_increasing(uint32_t subc, uint32_t method, ArrayView<const uint32_t> data);
  [[nodiscard]] bool increase_once(uint32_t subc, uint32_t method, ArrayView<const uint32_t> data);    // GF100+
  [[nodiscard]] bool immediate(uint32_t subc, uint32_t method, uint32_t value);                         // GF100+, value <= 0x1fff
  // One method: the immediate form where it fits (GF100+), else an increasing header with one data word.
  [[nodiscard]] bool method(uint32_t subc, uint32_t method, uint32_t value);
  // The NV04 header forms on a GPFIFO channel ("old format", still accepted).
  [[nodiscard]] bool legacy_increasing(uint32_t subc, uint32_t method, ArrayView<const uint32_t> data);
  [[nodiscard]] bool legacy_non_increasing(uint32_t subc, uint32_t method, ArrayView<const uint32_t> data);

  // Control words.
  [[nodiscard]] bool nop();
  [[nodiscard]] bool end_segment();                               // GF100+
  [[nodiscard]] bool jump(uint32_t offset);                       // NV04-NV4x: offset < 0x20000000, 4-byte aligned
  [[nodiscard]] bool jump_long(uint32_t offset);                  // NV17-NV4x
  [[nodiscard]] bool call(uint32_t offset);                       // chipset 0x25-NV4x
  [[nodiscard]] bool ret();                                       // chipset 0x25-NV4x
  [[nodiscard]] bool set_subdevice_mask(uint32_t mask);           // NV50+, mask <= 0xfff
  [[nodiscard]] bool store_subdevice_mask(uint32_t mask);         // GF100+
  [[nodiscard]] bool use_subdevice_mask();                        // GF100+

  // Host methods (10.8), on any subchannel.
  [[nodiscard]] bool set_object(uint32_t subc, uint32_t handle_or_class);
  [[nodiscard]] bool set_reference(uint32_t subc, uint32_t value);                                    // 0x006e+
  [[nodiscard]] bool non_stall_interrupt(uint32_t subc);                                              // 0x826f+
  [[nodiscard]] bool fb_flush(uint32_t subc);                                                         // 0x826f-0xc86f
  [[nodiscard]] bool yield(uint32_t subc, uint32_t value);                                            // 0x506f+
  [[nodiscard]] bool wait_for_idle(uint32_t subc, bool all_subcontexts);                              // 0xc36f+
  [[nodiscard]] bool clear_faulted(uint32_t subc, uint32_t handle, bool engine_faulted);              // 0xc36f+
  // SEMAPHOREA-D (0x826f-0xc86f): `va` is 4-byte aligned and below 2^40.
  [[nodiscard]] bool semaphore(uint32_t subc, uint64_t va, uint32_t payload, uint32_t semaphored);
  // SEM_ADDR_LO/HI, SEM_PAYLOAD_LO/HI, SEM_EXECUTE (0xc36f+): `va` 4-byte aligned, below 2^40 (2^57 on 0xc86f+, whose SEM_ADDR_HI
  // is 25 bits); a payload above 32 bits needs PAYLOAD_SIZE (bit 24) in the SEM_EXECUTE value.
  [[nodiscard]] bool sem_execute(uint32_t subc, uint64_t va, uint64_t payload, uint32_t sem_execute_value);
  // DMA-object semaphores (0x176e-0x826f): SET_CONTEXT_DMA_SEMAPHORE, SEMAPHORE_OFFSET, then ACQUIRE or RELEASE.
  [[nodiscard]] bool dma_semaphore(uint32_t subc, uint32_t dma_handle, uint32_t offset, bool release, uint32_t value);
  // MEM_OP: a TLB invalidate (0x866f+), or a membar (SYSMEMBAR_FLUSH before Volta, MEMBAR from 0xc36f).
  [[nodiscard]] bool mem_op_invalidate(uint32_t subc, const NvMemFifoMemOpInvalidate& invalidate);
  [[nodiscard]] bool mem_op_membar(uint32_t subc, bool system);

 private:
  bool reserve(uint64_t words);
  bool put(uint32_t word);
  bool fail();
  bool split_methods(uint32_t subc, uint32_t method, ArrayView<const uint32_t> data, uint8_t kind, bool legacy);
  bool method_ok(uint32_t subc, uint32_t method, uint64_t last_increment) const;
  bool class_at_least(uint32_t cls) const { return chip_.channel_class >= cls; }

  NvMemFifoChip chip_;
  NvMemFifoHeaderFormat format_;
  ArrayView<uint32_t> buffer_;
  uint64_t used_ = 0;
  bool failed_ = false;
};

// ---- Decoding ----
enum class NvMemFifoPushKind : uint8_t {
  Increasing, NonIncreasing, IncreaseOnce, Immediate,
  Jump, JumpLong, Call, Return,
  SetSubdeviceMask, StoreSubdeviceMask, UseSubdeviceMask,
  EndSegment,
};

struct NvMemFifoPushCommand {
  NvMemFifoPushKind kind = NvMemFifoPushKind::Increasing;
  uint32_t subchannel = 0;
  uint32_t method = 0;                    // byte offset
  uint32_t value = 0;                     // Immediate: the data; Jump/JumpLong/Call: the byte offset; subdevice masks: the mask
  ArrayView<const uint32_t> data;         // the data words that follow the header(s)
  uint64_t word_index = 0;                // where the header is
  bool legacy = false;                    // the NV04 format on a GPFIFO channel
  bool double_header = false;             // NV50 double header
};

enum class NvMemFifoPushError : uint8_t {
  None,
  Truncated,            // a header's data (or a double header's count word) runs past the end
  ReservedOpcode,       // an opcode the format reserves
  NotInClass,           // a form the chip's class does not have (JUMP on GPFIFO, CALL before NV25, IMMD before GF100, ...)
  BadMethod,            // an increasing run past the last method of the format
};
const char* nvmf_push_error_name(NvMemFifoPushError error);

class NvMemFifoPushReader {
 public:
  NvMemFifoPushReader(const NvMemFifoChip& chip, ArrayView<const uint32_t> words);
  // The next command: true with `out` filled, false at the end of the stream or on an error (error() tells which).
  [[nodiscard]] bool next(NvMemFifoPushCommand* out);
  NvMemFifoPushError error() const { return error_; }
  uint64_t error_word() const { return error_word_; }
  uint64_t position() const { return position_; }

 private:
  bool fail(NvMemFifoPushError error);
  bool take_data(uint32_t count, NvMemFifoPushCommand* out);
  bool decode_nv04(uint32_t h, NvMemFifoPushCommand* out, bool legacy);
  bool decode_nv50(uint32_t h, NvMemFifoPushCommand* out);
  bool decode_gf100(uint32_t h, NvMemFifoPushCommand* out);

  NvMemFifoChip chip_;
  NvMemFifoHeaderFormat format_;
  ArrayView<const uint32_t> words_;
  uint64_t position_ = 0;
  NvMemFifoPushError error_ = NvMemFifoPushError::None;
  uint64_t error_word_ = 0;
  bool ended_ = false;
};

// Validates a whole stream: true when every word decodes. `commands` (optional) counts the commands.
[[nodiscard]] NvMemFifoPushError nvmf_check_push(const NvMemFifoChip& chip, ArrayView<const uint32_t> words, uint64_t* commands = nullptr);

// ---- GPFIFO entries (10.4) ----
struct NvMemFifoGpEntry {
  uint64_t address = 0;           // segment address (4-byte aligned, below 2^40)
  uint32_t length_words = 0;      // 0: a control entry
  bool subroutine = false;        // LEVEL
  bool privileged = false;        // PRIV (NV50-0xc36f)
  bool no_context_switch = false; // NV50 and 0x906f
  bool disable = false;           // NV50: skip this entry
  bool conditional_fetch = false; // GF100+: FETCH = 1
  bool sync = false;              // GF100+: do not prefetch ("no prefetch")
  uint8_t control_opcode = 0;     // control entries: 0 NOP, 1 ILLEGAL, 2 GP_CRC, 3 PB_CRC, 4 SET_PB_SEGMENT_EXTENDED_BASE (Volta+)
  uint32_t extended_base = 0;     // SET_PB_SEGMENT_EXTENDED_BASE: word 0 [24:8]
};
inline constexpr uint32_t kNvmfMaxSegmentBytes = 0x7fffff;   // NV50_DMA_PUSH_MAX_LENGTH

enum class NvMemFifoGpError : uint8_t { None, NotGpfifo, BadAddress, BadLength, NotInClass, BadOpcode };
// Encodes one entry into two words; an entry the class cannot carry is refused.
[[nodiscard]] NvMemFifoGpError nvmf_encode_gp_entry(const NvMemFifoChip& chip, const NvMemFifoGpEntry& entry, uint32_t* word0, uint32_t* word1);
// Decodes two words; a control opcode the class does not define, or a segment crossing the top of the 40-bit space, is an error (the
// PBDMA raises GPENTRY for it).
[[nodiscard]] NvMemFifoGpError nvmf_decode_gp_entry(const NvMemFifoChip& chip, uint32_t word0, uint32_t word1, NvMemFifoGpEntry* out);

}  // namespace hardware::nv_memfifo
