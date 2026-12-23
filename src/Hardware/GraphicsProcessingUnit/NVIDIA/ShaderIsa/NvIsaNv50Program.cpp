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

// NV50 programs from labels and encoded instructions, PRERET emulation, relocation (docs/Hardware/Nvidia/ShaderIsa.md 6.1, 7).
#include "Hardware/GraphicsProcessingUnit/NVIDIA/ShaderIsa/NvIsaNv50Program.hpp"

namespace hardware::nv_isa {

namespace {

bool takes_target(Nv50Op op) {
  return op == Nv50Op::Bra || op == Nv50Op::Call || op == Nv50Op::PreBreak || op == Nv50Op::JoinAt || op == Nv50Op::PreRet;
}

// The flow operations of 6.1 whose word holds a code address: BRA 1, CALL 2, PREBREAK 4, JOINAT 0xa, PRERET 0xd (bits 31:28 of word 0, with
// bits 1:0 = 3). The indirect BRA (0xc) reads its target from c[].
constexpr uint32_t kTargetOps = 1u << 1 | 1u << 2 | 1u << 4 | 1u << 0xa | 1u << 0xd;

// The target field: units of 4 bytes, 16 bits at 26:11 and 6 bits at 51:46 (word 1 bits 19:14).
uint32_t target_units(uint32_t w0, uint32_t w1) { return ((w0 >> 11) & 0xffffu) | (((w1 >> 14) & 0x3fu) << 16); }

}  // namespace

bool Nv50ProgramBuilder::new_label(uint32_t* label) {
  if (!labels_.push_back(LabelInfo{})) [[unlikely]] {
    oom_ = true;
    return false;
  }
  *label = static_cast<uint32_t>(labels_.count() - 1);
  return true;
}

Nv50Status Nv50ProgramBuilder::bind(uint32_t label) {
  if (finished_ || oom_ || label >= labels_.count() || labels_[label].block != kNone) [[unlikely]] return Nv50Status::BadOperand;
  if (!block_empty_) {
    ++blocks_;
    block_empty_ = true;
  }
  labels_[label].block = blocks_ - 1;
  return Nv50Status::Ok;
}

Nv50Status Nv50ProgramBuilder::append(const Nv50Instr& instr, Target target, uint32_t label, uint32_t delta, uint32_t block, uint32_t* index) {
  if (finished_ || oom_) [[unlikely]] return Nv50Status::BadOperand;
  Item item;
  item.instr = instr;
  item.target = target;
  item.label = label;
  item.delta = delta;
  item.block = block;
  const Nv50Status s = encoder_.encode(instr, &item.encoded);
  if (s != Nv50Status::Ok) [[unlikely]] return s;
  if ((target != Target::None) != item.encoded.has_target) [[unlikely]] return Nv50Status::BadOperand;
  if (!items_.push_back(item)) [[unlikely]] {
    oom_ = true;
    return Nv50Status::BadOperand;
  }
  if (index != nullptr) *index = static_cast<uint32_t>(items_.count() - 1);
  if (block != kNone) block_empty_ = false;
  return Nv50Status::Ok;
}

Nv50Status Nv50ProgramBuilder::add(const Nv50Instr& instr) {
  if (takes_target(instr.op)) [[unlikely]] return Nv50Status::BadOperand;
  return append(instr, Target::None, 0, 0, blocks_ - 1, nullptr);
}

Nv50Status Nv50ProgramBuilder::branch(const Nv50Instr& instr, uint32_t label) {
  if (!takes_target(instr.op) || instr.target != 0 || label >= labels_.count()) [[unlikely]] return Nv50Status::BadOperand;
  return append(instr, Target::Label, label, 0, blocks_ - 1, nullptr);
}

Nv50Status Nv50ProgramBuilder::preret(uint32_t label) {
  if (label >= labels_.count() || labels_[label].preret) [[unlikely]] return Nv50Status::BadOperand;
  if (encoder_.d3d10_1()) {
    Nv50Instr p;
    p.op = Nv50Op::PreRet;
    const Nv50Status s = branch(p, label);
    labels_[label].preret = s == Nv50Status::Ok;
    return s;
  }
  // The emulation (PRERETEmu): here a BRA to the target + 8 (the CALL); at the target a BRA to the target + 16 and that CALL to here + 8.
  Nv50Instr bra;
  bra.op = Nv50Op::Bra;
  uint32_t site = 0;
  Nv50Status s = append(bra, Target::Label, label, 8, blocks_ - 1, &site);
  if (s != Nv50Status::Ok) [[unlikely]] return s;
  uint32_t first = 0;
  s = append(bra, Target::LabelPlus16, label, 0, kNone, &first);
  if (s != Nv50Status::Ok) [[unlikely]] return s;
  Nv50Instr call;
  call.op = Nv50Op::Call;
  s = append(call, Target::SitePlus8, site, 0, kNone, nullptr);
  if (s != Nv50Status::Ok) [[unlikely]] return s;
  labels_[label].emulation = first;
  labels_[label].preret = true;
  return Nv50Status::Ok;
}

Nv50Status Nv50ProgramBuilder::finish(bool terminate, List<uint32_t>& words, List<Nv50Listed>* listing, Nv50ProgramStats* stats,
                                      bool* out_of_memory) {
  *out_of_memory = oom_;
  words.clear();
  if (listing != nullptr) listing->clear();
  if (finished_ || oom_) [[unlikely]] return Nv50Status::BadOperand;
  const Nv50Status s = finish_into(terminate, words, listing, stats, out_of_memory);
  finished_ = true;
  if (s != Nv50Status::Ok) [[unlikely]] {
    words.clear();
    if (listing != nullptr) listing->clear();
  }
  return s;
}

Nv50Status Nv50ProgramBuilder::finish_into(bool terminate, List<uint32_t>& words, List<Nv50Listed>* listing, Nv50ProgramStats* stats,
                                           bool* out_of_memory) {
  // A label after the last instruction (or an empty program) needs an instruction to name: the EXIT, or a NOP for an open-ended piece.
  if (block_empty_) {
    Nv50Instr end;
    end.op = terminate ? Nv50Op::Exit : Nv50Op::Nop;
    const Nv50Status s = append(end, Target::None, 0, 0, blocks_ - 1, nullptr);
    if (s != Nv50Status::Ok) [[unlikely]] {
      *out_of_memory = oom_;
      return s;
    }
  }
  for (const Item& item : items_) {
    if (item.target == Target::Label || item.target == Target::LabelPlus16) {
      if (labels_[item.label].block == kNone) [[unlikely]] return Nv50Status::BadOperand;   // a branch to a label never bound
    }
  }

  // The final order: block by block, the PRERET emulation pairs of the block's labels first, then its own instructions.
  const uint64_t n = items_.count();
  List<uint32_t> order(allocator_);              // final position -> item
  List<uint32_t> position(allocator_);           // item -> final position
  List<Nv50LayoutInstr> layout(allocator_);
  List<SchedBlock> blocks(allocator_);
  List<Nv50Encoded> encoded(allocator_);
  if (!order.reserve(n) || !position.resize(n) || !layout.reserve(n) || !blocks.reserve(blocks_) || !encoded.reserve(n)) [[unlikely]] {
    *out_of_memory = true;
    return Nv50Status::BadOperand;
  }
  uint64_t next_own = 0;
  for (uint32_t b = 0; b < blocks_; ++b) {
    SchedBlock block;
    block.first = static_cast<uint32_t>(order.count());
    for (const LabelInfo& l : labels_) {
      if (l.block != b || l.emulation == kNone) continue;
      (void)order.push_back(l.emulation);       // reserved above
      (void)order.push_back(l.emulation + 1);
    }
    while (next_own < n && (items_[next_own].block == kNone || items_[next_own].block == b)) {
      if (items_[next_own].block == b) (void)order.push_back(static_cast<uint32_t>(next_own));
      ++next_own;
    }
    block.count = static_cast<uint32_t>(order.count()) - block.first;
    (void)blocks.push_back(block);
  }
  if (order.count() != n) [[unlikely]] return Nv50Status::BadOperand;   // an emulation pair for a label that was never bound
  for (uint64_t k = 0; k < n; ++k) {
    position[order[k]] = static_cast<uint32_t>(k);
    (void)layout.push_back(items_[order[k]].encoded.layout);
    (void)encoded.push_back(items_[order[k]].encoded);
  }

  List<Nv50Placed> placed(allocator_);
  List<uint32_t> block_offsets(allocator_);
  const Nv50LayoutError le = nv50_layout(layout.view(), blocks.view(), placed, block_offsets);
  if (le != Nv50LayoutError::None) [[unlikely]] {
    *out_of_memory = le == Nv50LayoutError::OutOfMemory;
    return Nv50Status::BadOperand;
  }
  if (!terminate) {
    // An open-ended piece: no exit bit. The layout only adds one at the end (the builder adds no EXIT here).
    Nv50Placed& last = placed[placed.count() - 1];
    if (last.instruction == Nv50Placed::kAddedExit) {
      (void)placed.remove_at(placed.count() - 1);
    } else if (!layout[last.instruction].exit) {
      last.exit_bit = false;
    }
  }
  List<uint32_t> offset_of(allocator_);   // final position -> byte offset (folded EXITs keep 0: no target names them)
  if (!offset_of.resize(n)) [[unlikely]] {
    *out_of_memory = true;
    return Nv50Status::BadOperand;
  }
  for (const Nv50Placed& p : placed)
    if (p.instruction != Nv50Placed::kAddedExit) offset_of[p.instruction] = p.offset;

  Nv50ProgramStats st;
  for (const Nv50Placed& p : placed) {
    ++st.instructions;
    st.short_forms += p.long_form ? 0u : 1u;
    if (p.instruction == Nv50Placed::kAddedExit) continue;
    const Item& item = items_[order[p.instruction]];
    if (item.target == Target::None) continue;
    uint64_t target = 0;
    switch (item.target) {
      case Target::Label: target = uint64_t{block_offsets[labels_[item.label].block]} + item.delta; break;
      case Target::LabelPlus16: target = uint64_t{block_offsets[labels_[item.label].block]} + 16; break;
      case Target::SitePlus8: target = uint64_t{offset_of[position[item.label]]} + 8; break;
      case Target::None: break;
    }
    if (target > 0xffffffffu || !nv50_patch_target(encoded[p.instruction].long_word, static_cast<uint32_t>(target))) [[unlikely]] {
      return Nv50Status::OutOfRange;
    }
    ++st.targets;
  }
  if (!nv50_emit(encoded.view(), placed.view(), words)) [[unlikely]] {
    *out_of_memory = true;   // the layout's own output is always writable: only a failed push remains
    return Nv50Status::BadOperand;
  }
  st.code_bytes = nv50_code_size(placed.view());
  if (listing != nullptr) {
    if (!listing->reserve(placed.count())) [[unlikely]] {
      *out_of_memory = true;
      return Nv50Status::BadOperand;
    }
    for (const Nv50Placed& p : placed) {
      Nv50Listed l;
      l.offset = p.offset;
      l.long_form = p.long_form;
      l.exit_bit = p.exit_bit;
      if (p.instruction == Nv50Placed::kAddedExit) {
        l.instr.op = Nv50Op::Exit;
        l.appended_exit = true;
      } else {
        const Item& item = items_[order[p.instruction]];
        l.instr = item.instr;
        if (item.target != Target::None) {
          const uint64_t w = encoded[p.instruction].long_word;
          l.instr.target = target_units(static_cast<uint32_t>(w), static_cast<uint32_t>(w >> 32)) * 4u;
        }
      }
      (void)listing->push_back(l);
    }
  }
  if (stats != nullptr) *stats = st;
  return Nv50Status::Ok;
}

bool nv50_relocate(ArrayView<uint32_t> words, uint32_t base) {
  if ((base & 3) != 0) [[unlikely]] return false;
  // First check every target, then write: all or nothing.
  for (uint32_t pass = 0; pass < 2; ++pass) {
    uint64_t i = 0;
    while (i < words.size()) {
      const uint32_t w0 = words[i];
      if ((w0 & 1) == 0) {
        ++i;
        continue;
      }
      if (i + 1 >= words.size()) [[unlikely]] return false;   // a long instruction cut off
      const uint32_t w1 = words[i + 1];
      if ((w0 & 3) == 3 && ((kTargetOps >> (w0 >> 28)) & 1) != 0) {
        const uint64_t units = uint64_t{target_units(w0, w1)} + (base >> 2);
        if (units >= (uint64_t{1} << 22)) [[unlikely]] return false;
        if (pass == 1) {
          uint64_t word = uint64_t{w0} | (uint64_t{w1} << 32);
          (void)nv50_patch_target(word, static_cast<uint32_t>(units << 2));   // a flow word and a checked target: cannot fail
          words[i] = static_cast<uint32_t>(word);
          words[i + 1] = static_cast<uint32_t>(word >> 32);
        }
      }
      i += 2;
    }
  }
  return true;
}

}  // namespace hardware::nv_isa
