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

// Command-streamer (MI) commands of docs/Hardware/Intel/MemoryAndSubmission.md section 10 and its Commands companion: a bounded dword
// writer and the encoders a kernel driver emits itself (batch start and end, stores, register loads and stores, flushes, arbitration,
// semaphores, MI_SET_CONTEXT), each in the form of the generation it runs on. The constants come from the generated
// IntelMemCommandTables.hpp. The flush *recipes* (which PIPE_CONTROL or MI_FLUSH bits a generation needs before and after a batch) belong
// to the per-generation documents; the encoders here take the bits.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemCommandTables.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemPlatform.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemStatus.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::intel_mem {

// Dwords into a fixed space (a ring reservation, a batch page, a context image). A write that does not fit fails, writes nothing and
// leaves the writer failed: later writes fail too, so a sequence can be checked once at its end (ok()).
class IntelMemCommandWriter {
 public:
  IntelMemCommandWriter() = default;
  explicit IntelMemCommandWriter(ArrayView<uint32_t> space) : space_(space) {}

  [[nodiscard]] bool emit(uint32_t dword) {
    if (failed_ || used_ >= space_.size()) [[unlikely]] {
      failed_ = true;
      return false;
    }
    space_[used_++] = dword;
    return true;
  }
  [[nodiscard]] bool emit(ArrayView<const uint32_t> dwords) {
    if (failed_ || dwords.size() > space_.size() - used_) [[unlikely]] {
      failed_ = true;
      return false;
    }
    for (uint32_t d : dwords) space_[used_++] = d;
    return true;
  }
  // MI_NOOP until the count of written dwords is a multiple of `dwords` (a power of two).
  [[nodiscard]] bool pad_to(uint32_t dwords) {
    while ((used_ & (dwords - 1)) != 0)
      if (!emit(cmd::kMiNoop)) [[unlikely]] return false;
    return !failed_;
  }
  // Room for `dwords` more (for an encoder to check before it writes the first dword of a command).
  bool room(uint64_t dwords) const { return !failed_ && dwords <= space_.size() - used_; }
  void fail() { failed_ = true; }

  bool ok() const { return !failed_; }
  uint64_t count() const { return used_; }
  uint64_t capacity() const { return space_.size(); }
  ArrayView<uint32_t> written() const { return space_.first(used_); }
  ArrayView<uint32_t> space() const { return space_; }

 private:
  ArrayView<uint32_t> space_;
  uint64_t used_ = 0;
  bool failed_ = false;
};

// How a batch runs (10.1, MI_BATCH_BUFFER_START table).
enum class BatchMode : uint8_t {
  Privileged,   // the driver's own batch: secure, from the GGTT
  User,         // a user batch: non-secure; in the PPGTT where the generation has one (Haswell bit 8, gen 8+ bit 8)
};

// One register write of MI_LOAD_REGISTER_IMM.
struct RegisterWrite {
  uint32_t offset;
  uint32_t value;
};

struct RegisterCommandFlags {
  bool ggtt = true;          // the memory address is a GGTT address (bit 22); false: PPGTT
  bool engine_relative = false;   // bit 19: the register offset is taken relative to the engine base (gen 11 and later)
};

// MI_FLUSH_DW post-sync operation.
enum class PostSync : uint8_t { None, Dword, Qword };

// MI_SEMAPHORE_WAIT compare operations (Commands companion, MI_SEMAPHORE_SAD_*): the wait ends when "semaphore address data OP inline data".
enum class SemaphoreCompare : uint8_t { Greater = 0, GreaterOrEqual = 1, Less = 2, LessOrEqual = 3, Equal = 4, NotEqual = 5 };

// The encoders for one device. Every encoder checks its arguments and the room first, so on failure nothing of the command is written;
// a full writer gives NoSpace, a request the generation cannot encode Unsupported, an argument against the document BadArgument.
class IntelMemCommands {
 public:
  explicit IntelMemCommands(const IntelMemDevice& device) : version_(device.graphics_version) {}
  explicit IntelMemCommands(uint16_t graphics_version) : version_(graphics_version) {}
  uint16_t version() const { return version_; }

  // Bits of MI_SET_CONTEXT dword 1 (10.2 step 4).
  static constexpr uint32_t kSetContextGgtt = 1u << 8;
  static constexpr uint32_t kSetContextSaveExtended = 1u << 3;      // Haswell: save the resource-streamer state
  static constexpr uint32_t kSetContextRestoreExtended = 1u << 2;   // Haswell: restore the resource-streamer state
  static constexpr uint32_t kSetContextForceRestore = 1u << 1;
  static constexpr uint32_t kSetContextRestoreInhibit = 1u << 0;
  // MI_SEMAPHORE_MBOX header bits (10.2.1).
  static constexpr uint32_t kMboxCompare = 1u << 20, kMboxRegister = 1u << 18, kMboxUpdate = 1u << 21, kMboxGlobalGtt = 1u << 22;
  // MI_ARB_CHECK pre-parser control (xe, 10.3.5 step 2): bit 8 is the mask of bit 0.
  static constexpr uint32_t kArbCheckPreParserMask = 1u << 8;

  [[nodiscard]] MemStatus noop(IntelMemCommandWriter& w, uint32_t count = 1) const;
  [[nodiscard]] MemStatus user_interrupt(IntelMemCommandWriter& w) const;
  [[nodiscard]] MemStatus arb_on_off(IntelMemCommandWriter& w, bool enable) const;
  [[nodiscard]] MemStatus arb_check(IntelMemCommandWriter& w) const;
  // MI_ARB_CHECK with the pre-parser disable bit written (gen 12 and later).
  [[nodiscard]] MemStatus arb_check_pre_parser(IntelMemCommandWriter& w, bool disable) const;
  [[nodiscard]] MemStatus batch_buffer_end(IntelMemCommandWriter& w) const;
  // MI_SUSPEND_FLUSH (gen 5 context switch).
  [[nodiscard]] MemStatus suspend_flush(IntelMemCommandWriter& w, bool enable) const;
  // MI_FLUSH with its flag bits (gen 2 to 5; Unsupported later, where PIPE_CONTROL and MI_FLUSH_DW replace it).
  [[nodiscard]] MemStatus mi_flush(IntelMemCommandWriter& w, uint32_t flags) const;

  // MI_BATCH_BUFFER_START per generation (10.1). `second_level`: gen 8 and later only (bit 22). The address is dword aligned; before
  // gen 8 it must lie below 4 GiB.
  [[nodiscard]] MemStatus batch_buffer_start(IntelMemCommandWriter& w, uint64_t address, BatchMode mode, bool second_level = false) const;
  static uint32_t batch_buffer_start_dwords(uint16_t version) { return version >= 800 ? 3 : 2; }

  // MI_STORE_DWORD_INDEX: `value` to byte `offset` of the engine's status page (dword aligned, inside the page).
  [[nodiscard]] MemStatus store_dword_index(IntelMemCommandWriter& w, uint32_t offset, uint32_t value) const;
  // MI_STORE_DWORD_IMM in the form of the generation (3 dwords on gen 2/3, 4 from gen 4; gen 8+ with a 64-bit address).
  [[nodiscard]] MemStatus store_dword(IntelMemCommandWriter& w, uint64_t address, uint32_t value, bool ggtt = true) const;
  // MI_STORE_QWORD_IMM (gen 8 and later; the address 8-byte aligned).
  [[nodiscard]] MemStatus store_qword(IntelMemCommandWriter& w, uint64_t address, uint64_t value, bool ggtt = true) const;
  // MI_LOAD_REGISTER_IMM of 1 to 126 registers. `posted`: bit 12 (force-posted).
  [[nodiscard]] MemStatus load_register_imm(IntelMemCommandWriter& w, ArrayView<const RegisterWrite> writes, bool engine_relative = false,
                                            bool posted = false) const;
  [[nodiscard]] MemStatus load_register_imm(IntelMemCommandWriter& w, uint32_t offset, uint32_t value, bool engine_relative = false) const {
    const RegisterWrite one[1] = {{offset, value}};
    return load_register_imm(w, ArrayView<const RegisterWrite>(one), engine_relative);
  }
  // MI_STORE_REGISTER_MEM / MI_LOAD_REGISTER_MEM (3 dwords before gen 8, 4 from gen 8); the address dword aligned.
  [[nodiscard]] MemStatus store_register_mem(IntelMemCommandWriter& w, uint32_t offset, uint64_t address, RegisterCommandFlags flags = {}) const;
  [[nodiscard]] MemStatus load_register_mem(IntelMemCommandWriter& w, uint32_t offset, uint64_t address, RegisterCommandFlags flags = {}) const;
  // MI_LOAD_REGISTER_REG: `destination` = `source`.
  [[nodiscard]] MemStatus load_register_reg(IntelMemCommandWriter& w, uint32_t source, uint32_t destination, bool source_relative = false,
                                            bool destination_relative = false) const;

  // MI_FLUSH_DW (gen 6 and later; 3 dwords before gen 8, 4 or 5 from gen 8). `flags` are header bits (kMiInvalidateTlb, kMiInvalidateBsd,
  // kMiFlushDwStoreIndex, ...); a post-sync store adds kMiFlushDwOpStoredw and writes `value` to `address` (8-byte aligned; GGTT when
  // `ggtt`, or a status-page index with kMiFlushDwStoreIndex). A qword store needs gen 8.
  [[nodiscard]] MemStatus flush_dw(IntelMemCommandWriter& w, uint32_t flags, PostSync post = PostSync::None, uint64_t address = 0,
                                   uint64_t value = 0, bool ggtt = true) const;
  static uint32_t flush_dw_dwords(uint16_t version, PostSync post) { return version < 800 ? 3 : (post == PostSync::Qword ? 5 : 4); }

  // PIPE_CONTROL (gen 6 and later; 5 dwords on gen 6/7, 6 from gen 8). `flags` is dword 1 (the kPipeControl* bits). With a post-sync
  // write (kPipeControlQwWrite or a timestamp) the address is 8-byte aligned; `ggtt` selects the GGTT (address bit 2 on gen 6, flag bit 24
  // from gen 7). `header_flags` are the dword-0 bits of 12.50 and later (kPipeControl0HdcPipelineFlush, ...).
  [[nodiscard]] MemStatus pipe_control(IntelMemCommandWriter& w, uint32_t flags, uint64_t address = 0, uint64_t value = 0, bool ggtt = true,
                                       uint32_t header_flags = 0) const;
  static uint32_t pipe_control_dwords(uint16_t version) { return version < 800 ? 5 : 6; }

  // MI_SEMAPHORE_MBOX in register mode (10.2.1), gen 6 and 7: `select` 0 to 2, then the data dword and 0. Haswell select 3 with a general
  // register (`general_register`, bits 13:8).
  [[nodiscard]] MemStatus semaphore_mbox(IntelMemCommandWriter& w, uint32_t select, uint32_t data, uint32_t general_register = 0) const;
  // MI_SEMAPHORE_WAIT (gen 8 and later; 4 dwords, 5 with the token dword from gen 12).
  [[nodiscard]] MemStatus semaphore_wait(IntelMemCommandWriter& w, uint64_t address, uint32_t data, SemaphoreCompare compare, bool poll = true,
                                         bool ggtt = true) const;
  static uint32_t semaphore_wait_dwords(uint16_t version) { return version >= 1200 ? 5 : 4; }

  // MI_SET_CONTEXT (gen 4 to 7): the image's GGTT address (page aligned, below 4 GiB) with the kSetContext* flags (bit 8 always set).
  [[nodiscard]] MemStatus set_context(IntelMemCommandWriter& w, uint64_t image, uint32_t flags) const;

 private:
  uint16_t version_;
};

}  // namespace hardware::intel_mem
