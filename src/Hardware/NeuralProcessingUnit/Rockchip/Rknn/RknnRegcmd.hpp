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

// Register commands: what the NPU's program control block fetches from memory and writes into the other blocks (docs/Hardware/Rockchip/RknnNpu.md 10.2).
// One command is a little-endian 64-bit word: target (block select) in bits 63:48, the 32-bit value in bits 47:16, the register offset in bits 15:0.
// A list is one task: the configuration of one hardware operation, ending in a tail of four words whose last one starts the blocks.
//
//   List<uint64_t> list(allocator);
//   RegcmdWriter writer(list);
//   writer.emit(reg::kTargetDpu, reg::kDpuSPointer, reg::kPointerPingPong);
//   ...
//   writer.tail(reg::kEnableConvolution);
//   if (!writer.ok()) [[unlikely]] return Error::OutOfMemory;
//
// check_regcmd_list() is the gate before the hardware: a driver runs it on the bytes of every list it is about to start, whoever built it.
#pragma once
#include <stdint.h>
#include "Hardware/NeuralProcessingUnit/Rockchip/Rknn/RknnRegisters.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/FixedString.hpp"

namespace hardware::rknn {

inline constexpr uint32_t kRegcmdTailWords = 4;
inline constexpr uint32_t kMostRegcmdWords = 131072;   // PC_REGISTER_AMOUNTS has 16 bits

struct Regcmd {
  uint16_t target = 0;
  uint16_t offset = 0;
  uint32_t value = 0;
};
constexpr uint64_t encode_regcmd(uint16_t target, uint16_t offset, uint32_t value) { return (uint64_t{target} << 48) | (uint64_t{value} << 16) | offset; }
constexpr Regcmd decode_regcmd(uint64_t word) { return Regcmd{static_cast<uint16_t>(word >> 48), static_cast<uint16_t>(word), static_cast<uint32_t>(word >> 16)}; }

// PC_REGISTER_AMOUNTS for a list the driver starts itself: 128-bit fetch units, minus one. `words` counts the tail too.
constexpr uint32_t fetch_amount(uint32_t words) { return (words + 1) / 2 - 1; }
// The amount written into the tail of the previous task of a split operation: align((words - 4) / 2, 2).
constexpr uint32_t chained_fetch_amount(uint32_t words) { return (((words - kRegcmdTailWords) / 2) + 1) & ~1u; }

// Appends commands to a list. A failed append (out of memory) is remembered: check ok() once at the end.
class RegcmdWriter {
 public:
  explicit RegcmdWriter(List<uint64_t>& list) : list_(list), start_(list.count()) {}
  void emit(uint16_t target, uint16_t offset, uint32_t value) { ok_ &= list_.push_back(encode_regcmd(target, offset, value)); }
  // The four words that end a list: no next list, an amount of 0, the marker, and the enable of the blocks in `enable_mask` (reg::kEnable*).
  void tail(uint32_t enable_mask);
  bool ok() const { return ok_; }
  // The words appended through this writer.
  uint32_t words() const { return static_cast<uint32_t>(list_.count() - start_); }

 private:
  List<uint64_t>& list_;
  uint64_t start_;
  bool ok_ = true;
};
// Makes a finished list name the list that follows it in a split operation: its tail gets the PC_BASE_ADDRESS of the next list (16-byte aligned) and the
// chained fetch amount for the next list's `next_words`. False if `list` has no tail or the address is not aligned. (The driver starts every task itself;
// the chain is written because the vendor stream carries it.)
[[nodiscard]] bool chain_regcmd_list(ArrayView<uint64_t> list, uint32_t next_address, uint32_t next_words);

enum class RegcmdError : uint8_t {
  None,
  BadLength,        // not a multiple of 8 bytes, fewer than the 4 words of a tail or more than kMostRegcmdWords
  BadTarget,        // a word whose target is no block's (or a tail target outside the tail, or the PC block before the tail)
  BadOffset,        // an offset outside the target block, or no register of it
  BadTail,          // the last four words are not a tail
  BadEnableMask,    // the enable word names no DPU, or blocks that do not exist
};
const char* regcmd_error_name(RegcmdError error);

struct RegcmdCheck {
  RegcmdError error = RegcmdError::None;
  uint32_t word = 0;          // the word the error is at
  uint32_t words = 0;         // commands in the list, tail included
  uint32_t enable_mask = 0;
  bool chained = false;       // the tail names a next list
  uint32_t next_address = 0, next_amount = 0;
  // The memory the task will touch: the last value written to each address register, if any (has_* false: not written, the block keeps what it had,
  // which a driver must treat as "not programmed").
  bool has_feature = false, has_weights = false, has_destination = false, has_bias = false, has_batch_norm = false, has_element_wise = false, has_source = false;
  uint32_t feature = 0;        // CNA_FEATURE_DATA_ADDR
  uint32_t weights = 0;        // CNA_DCOMP_ADDR0
  uint32_t destination = 0;    // DPU_DST_BASE_ADDR
  uint32_t bias = 0;           // DPU_RDMA_RDMA_BS_BASE_ADDR
  uint32_t batch_norm = 0;     // DPU_RDMA_RDMA_BN_BASE_ADDR
  uint32_t element_wise = 0;   // DPU_RDMA_RDMA_EW_BASE_ADDR
  uint32_t source = 0;         // DPU_RDMA_RDMA_SRC_BASE_ADDR
};
// Checks the bytes of a list (untrusted): the length; every word before the tail has the target of one of the seven blocks a command can reach except the
// PC, and the offset of a register of that block; the tail is word n-4 zero or a PC_BASE_ADDRESS command with an aligned address, word n-3 a
// PC_REGISTER_AMOUNTS command (0 when there is no next list), word n-2 the 0x0041 marker with nothing else, word n-1 target 0x0081, offset
// PC_OPERATION_ENABLE and a mask of existing blocks that has the DPU in it (only a DPU completion interrupts). True when all of that holds.
[[nodiscard]] bool check_regcmd_list(ConstByteView bytes, RegcmdCheck* out);

// The database name of the register at `offset` ("DPU_BS_CFG"), or nullptr.
const char* register_name(uint16_t offset);
// The block a command target selects (the low bit ignored), or nullptr.
const reg::BlockInfo* block_of_target(uint16_t target);
// One command as text for logs: "DPU DPU_BS_CFG = 0x00020150", or the raw word for what is not a register write.
void format_regcmd(uint64_t word, FixedString<96>& out);

}  // namespace hardware::rknn
