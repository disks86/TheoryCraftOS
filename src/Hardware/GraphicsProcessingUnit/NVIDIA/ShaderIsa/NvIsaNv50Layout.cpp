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

// NV50 program layout: short/long pairing, the exit bit and EXIT folding (docs/Hardware/Nvidia/ShaderIsa.md 6.1).
#include "Hardware/GraphicsProcessingUnit/NVIDIA/ShaderIsa/NvIsaNv50Layout.hpp"

namespace hardware::nv_isa {

namespace {

// Whether an instruction can take the exit bit itself (the folding rule of 6.1, also used for the program's last instruction).
constexpr bool can_carry_exit(const Nv50LayoutInstr& i) { return !i.flow && !i.immediate && !i.predicated && !i.exit; }

// Blocks in order, each starting where the previous one ended, covering the whole program.
bool blocks_cover(ArrayView<const SchedBlock> blocks, uint64_t program_size) {
  uint64_t next = 0;
  for (const SchedBlock& b : blocks) {
    if (b.first != next || b.count > program_size - next) [[unlikely]] return false;
    next += b.count;
  }
  return next == program_size;
}

Nv50LayoutError run(ArrayView<const Nv50LayoutInstr> program, ArrayView<const SchedBlock> blocks, List<Nv50Placed>& out,
                    List<uint32_t>& block_offsets) {
  if (program.size() == 0 || program.size() >= Nv50Placed::kAddedExit || !blocks_cover(blocks, program.size())) [[unlikely]] {
    return Nv50LayoutError::BadProgram;
  }
  if (!out.reserve(program.size() + 1) || !block_offsets.reserve(blocks.size())) [[unlikely]] return Nv50LayoutError::OutOfMemory;

  uint32_t offset = 0;
  for (const SchedBlock& block : blocks) {
    if (!block_offsets.push_back(offset)) [[unlikely]] return Nv50LayoutError::OutOfMemory;
    // First the instructions that stay (folding EXITs), with their exit bits; then the pairing over what stays.
    const uint64_t block_begin = out.count();
    for (uint32_t k = 0; k < block.count; ++k) {
      const uint32_t index = block.first + k;
      const Nv50LayoutInstr& instr = program[index];
      if (instr.exit && !instr.predicated && k > 0) {
        const uint64_t prev = out.count() - 1;   // k > 0 and nothing is dropped but EXITs, so an earlier one of this block remains
        Nv50Placed& before = out[prev];
        if (prev >= block_begin && before.instruction != Nv50Placed::kAddedExit && can_carry_exit(program[before.instruction]) &&
            !before.exit_bit) {
          before.exit_bit = true;
          continue;
        }
      }
      Nv50Placed placed;
      placed.instruction = index;
      placed.exit_bit = instr.exit;
      if (!out.push_back(placed)) [[unlikely]] return Nv50LayoutError::OutOfMemory;
    }
    // The program's last instruction carries the exit bit.
    if (&block == &blocks[blocks.size() - 1]) {
      const bool has_last = out.count() > 0;
      Nv50Placed* last = has_last ? &out[out.count() - 1] : nullptr;
      if (last == nullptr || !last->exit_bit) {
        if (last != nullptr && out.count() > block_begin && can_carry_exit(program[last->instruction])) {
          last->exit_bit = true;
        } else {
          Nv50Placed added;
          added.exit_bit = true;
          if (!out.push_back(added)) [[unlikely]] return Nv50LayoutError::OutOfMemory;
        }
      }
    }
    // Pairing: greedy over runs of short-capable instructions; a run of n gives n / 2 pairs, the odd one out is lengthened.
    uint64_t i = block_begin;
    while (i < out.count()) {
      Nv50Placed& a = out[i];
      const bool a_short = a.instruction != Nv50Placed::kAddedExit && !a.exit_bit && program[a.instruction].short_form &&
                           !program[a.instruction].join;
      bool b_short = false;
      if (a_short && i + 1 < out.count()) {
        const Nv50Placed& b = out[i + 1];
        b_short = b.instruction != Nv50Placed::kAddedExit && !b.exit_bit && program[b.instruction].short_form && !program[b.instruction].join;
      }
      if (a_short && b_short) {
        a.long_form = false;
        a.offset = offset;
        out[i + 1].long_form = false;
        out[i + 1].offset = offset + 4;
        offset += 8;
        i += 2;
      } else {
        a.long_form = true;
        a.offset = offset;
        offset += 8;
        i += 1;
      }
      if (offset < 8) [[unlikely]] return Nv50LayoutError::BadProgram;   // the code would pass 4 GiB
    }
  }
  return Nv50LayoutError::None;
}

}  // namespace

Nv50LayoutError nv50_layout(ArrayView<const Nv50LayoutInstr> program, ArrayView<const SchedBlock> blocks, List<Nv50Placed>& out,
                            List<uint32_t>& block_offsets) {
  out.clear();
  block_offsets.clear();
  const Nv50LayoutError error = run(program, blocks, out, block_offsets);
  if (error != Nv50LayoutError::None) [[unlikely]] {
    out.clear();
    block_offsets.clear();
  }
  return error;
}

uint32_t nv50_code_size(ArrayView<const Nv50Placed> placed) {
  if (placed.size() == 0) return 0;
  const Nv50Placed& last = placed[placed.size() - 1];
  return last.offset + (last.long_form ? 8u : 4u);
}

bool nv50_set_exit(InstructionBits& instruction) {
  if (instruction.bits() != 64 || instruction.get(32, 2) == 3) [[unlikely]] return false;
  return instruction.set_bit(32, true);
}

bool nv50_set_join(InstructionBits& instruction) {
  if (instruction.bits() != 64) [[unlikely]] return false;
  return instruction.set_bit(33, true);
}

}  // namespace hardware::nv_isa
