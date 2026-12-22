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

#include "Hardware/NeuralProcessingUnit/Rockchip/Rknn/RknnRegcmd.hpp"

namespace hardware::rknn {

void RegcmdWriter::tail(uint32_t enable_mask) {
  ok_ &= list_.push_back(0);
  emit(reg::kTargetPc, reg::kPcRegisterAmounts, 0);
  ok_ &= list_.push_back(encode_regcmd(reg::kTargetTailMarker, 0, 0));
  emit(reg::kTargetTailEnable, reg::kPcOperationEnable, enable_mask);
}

bool chain_regcmd_list(ArrayView<uint64_t> list, uint32_t next_address, uint32_t next_words) {
  if (list.size() < kRegcmdTailWords || (next_address & 0xF) != 0 || next_words < kRegcmdTailWords || next_words > kMostRegcmdWords) [[unlikely]] return false;
  const uint64_t n = list.size();
  const Regcmd amounts = decode_regcmd(list[n - 3]);
  if (amounts.target != reg::kTargetPc || amounts.offset != reg::kPcRegisterAmounts || list[n - 2] != encode_regcmd(reg::kTargetTailMarker, 0, 0)) [[unlikely]] return false;
  list[n - 4] = encode_regcmd(reg::kTargetPc, reg::kPcBaseAddress, next_address);
  list[n - 3] = encode_regcmd(reg::kTargetPc, reg::kPcRegisterAmounts, chained_fetch_amount(next_words));
  return true;
}

const char* regcmd_error_name(RegcmdError error) {
  static constexpr const char* kNames[] = {"none", "bad length", "bad target", "bad offset", "bad tail", "bad enable mask"};
  return kNames[static_cast<uint8_t>(error) < 6 ? static_cast<uint8_t>(error) : 0];
}

namespace {
// The table is sorted by offset: a binary search.
const reg::RegisterName* find_register(uint16_t offset) {
  uint32_t low = 0, high = reg::kRegisterCount;
  while (low < high) {
    const uint32_t middle = (low + high) / 2;
    if (reg::kRegisterNames[middle].offset < offset) low = middle + 1;
    else high = middle;
  }
  return low < reg::kRegisterCount && reg::kRegisterNames[low].offset == offset ? &reg::kRegisterNames[low] : nullptr;
}

uint64_t word_at(ConstByteView bytes, uint64_t index) {
  const ConstByteView word = bytes.subview(index * 8, 8);
  uint64_t value = 0;
  for (uint32_t i = 0; i < 8; ++i) value |= uint64_t{word[i]} << (8 * i);
  return value;
}

void append_hex(FixedString<96>& out, uint64_t value, uint32_t digits) {
  for (uint32_t i = digits; i-- > 0;) (void)out.push_back("0123456789ABCDEF"[(value >> (4 * i)) & 0xF]);
}

bool fail(RegcmdCheck* out, RegcmdError error, uint64_t word) {
  out->error = error;
  out->word = static_cast<uint32_t>(word);
  return false;
}
}  // namespace

const char* register_name(uint16_t offset) {
  const reg::RegisterName* found = find_register(offset);
  return found ? found->name : nullptr;
}

const reg::BlockInfo* block_of_target(uint16_t target) {
  for (const reg::BlockInfo& block : reg::kBlocks)
    if (block.target <= 0xFFFF && (block.target & ~1u) == (uint32_t{target} & ~1u)) return &block;
  return nullptr;
}

bool check_regcmd_list(ConstByteView bytes, RegcmdCheck* out) {
  *out = RegcmdCheck();
  const uint64_t words = bytes.size() / 8;
  if ((bytes.size() & 7) != 0 || words < kRegcmdTailWords || words > kMostRegcmdWords) [[unlikely]] return fail(out, RegcmdError::BadLength, 0);
  out->words = static_cast<uint32_t>(words);
  const uint64_t body = words - kRegcmdTailWords;
  for (uint64_t i = 0; i < body; ++i) {
    const Regcmd command = decode_regcmd(word_at(bytes, i));
    const reg::BlockInfo* block = (command.target & 1) != 0 ? block_of_target(command.target) : nullptr;
    if (!block || block->block == reg::Block::Pc) [[unlikely]] return fail(out, RegcmdError::BadTarget, i);
    const reg::RegisterName* name = find_register(command.offset);
    if (command.offset < block->first || command.offset > block->last || !name || name->block != block->block) [[unlikely]] return fail(out, RegcmdError::BadOffset, i);
    switch (command.offset) {
      case reg::kCnaFeatureDataAddr: out->has_feature = true; out->feature = command.value; break;
      case reg::kCnaDcompAddr0: out->has_weights = true; out->weights = command.value; break;
      case reg::kDpuDstBaseAddr: out->has_destination = true; out->destination = command.value; break;
      case reg::kDpuRdmaRdmaBsBaseAddr: out->has_bias = true; out->bias = command.value; break;
      case reg::kDpuRdmaRdmaBnBaseAddr: out->has_batch_norm = true; out->batch_norm = command.value; break;
      case reg::kDpuRdmaRdmaEwBaseAddr: out->has_element_wise = true; out->element_wise = command.value; break;
      case reg::kDpuRdmaRdmaSrcBaseAddr: out->has_source = true; out->source = command.value; break;
      default: break;
    }
  }
  const uint64_t next_word = word_at(bytes, body);
  const Regcmd next = decode_regcmd(next_word), amounts = decode_regcmd(word_at(bytes, body + 1)), enable = decode_regcmd(word_at(bytes, body + 3));
  if (next_word != 0) {
    if (next.target != reg::kTargetPc || next.offset != reg::kPcBaseAddress || (next.value & 0xF) != 0) [[unlikely]] return fail(out, RegcmdError::BadTail, body);
    out->chained = true;
    out->next_address = next.value;
  }
  if (amounts.target != reg::kTargetPc || amounts.offset != reg::kPcRegisterAmounts || amounts.value > 0xFFFF || (!out->chained && amounts.value != 0)) [[unlikely]] {
    return fail(out, RegcmdError::BadTail, body + 1);
  }
  out->next_amount = amounts.value;
  if (word_at(bytes, body + 2) != encode_regcmd(reg::kTargetTailMarker, 0, 0)) [[unlikely]] return fail(out, RegcmdError::BadTail, body + 2);
  if (enable.target != reg::kTargetTailEnable || enable.offset != reg::kPcOperationEnable) [[unlikely]] return fail(out, RegcmdError::BadTail, body + 3);
  constexpr uint32_t kBlocks = reg::kEnableCna | reg::kEnableCore | reg::kEnableDpu | reg::kEnableDpuRdma | reg::kEnablePpu | reg::kEnablePpuRdma;
  if ((enable.value & ~kBlocks) != 0 || (enable.value & reg::kEnableDpu) == 0) [[unlikely]] return fail(out, RegcmdError::BadEnableMask, body + 3);
  out->enable_mask = enable.value;
  return true;
}

void format_regcmd(uint64_t word, FixedString<96>& out) {
  const Regcmd command = decode_regcmd(word);
  const reg::BlockInfo* block = (command.target & 1) != 0 ? block_of_target(command.target) : nullptr;
  const reg::RegisterName* name = find_register(command.offset);
  out.clear();
  if (block && name && name->block == block->block) {
    (void)out.append(block->name);
    (void)out.append(" ");
    (void)out.append(name->name);
    (void)out.append(" = 0x");
    append_hex(out, command.value, 8);
  } else {
    (void)out.append("word 0x");
    append_hex(out, word, 16);
  }
}

}  // namespace hardware::rknn
