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

// An NV50 (Tesla) program built from encoded instructions and labels (docs/Hardware/Nvidia/ShaderIsa.md 6.1, 7; the PRERETEmu helper of
// ShaderIsa.Nv50Tesla.md): basic blocks start at labels, the layout (NvIsaNv50Layout.hpp) pairs short forms and places the exit bit, and
// the flow instructions get the absolute code addresses of their labels (6.1: in 4-byte units at 26:11 and 51:46, relative to the start of
// the program; nv50_relocate adds the program's offset in the code segment when it is placed).
//
// PRERET (push a return address for a later RET) exists only on GT21x (envydis fmask D3D10_1). Before GT21x the builder emulates it as codegen
// does: at the PRERET a BRA to the target + 8; at the start of the target block a BRA to the target + 16 (skipping what follows when the
// block is entered normally) and a CALL to the PRERET + 8 (which pushes the target + 16 as the return address and continues after the PRERET).
// A later RET then lands at the target + 16. As in codegen, one PRERET may name a given block.
//
// Not thread-safe (one builder per compile); its lists come from the caller's allocator.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/ShaderIsa/NvIsaNv50Encoder.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::nv_isa {

// One instruction as it was placed: the operation with its resolved code target, where it lies and in which form.
struct Nv50Listed {
  Nv50Instr instr;
  uint32_t offset = 0;
  bool long_form = true;
  bool exit_bit = false;
  bool appended_exit = false;   // an EXIT the layout added (instr is an Exit)
};

struct Nv50ProgramStats {
  uint32_t instructions = 0;    // placed instructions, an appended EXIT included
  uint32_t code_bytes = 0;
  uint32_t targets = 0;         // flow instructions holding an absolute code address (nv50_relocate adjusts them)
  uint32_t short_forms = 0;
};

class Nv50ProgramBuilder {
 public:
  Nv50ProgramBuilder(allocators::IAllocator& allocator, const Generation& generation, Nv50ProgramType type)
      : encoder_(generation, type), generation_(generation), items_(allocator), labels_(allocator), allocator_(allocator) {}

  // A new label, bound later with bind(). False when memory runs out.
  [[nodiscard]] bool new_label(uint32_t* label);
  // The next instruction starts a block at `label`. BadOperand for an unknown or already bound label.
  [[nodiscard]] Nv50Status bind(uint32_t label);
  // Every call below answers the encoder's status for an instruction it cannot encode, and BadOperand once memory ran out
  // (out_of_memory()) or after finish.
  // Encodes and appends an instruction without a code target (BadOperand for BRA, CALL, PREBREAK, JOINAT, PRERET: use branch()).
  [[nodiscard]] Nv50Status add(const Nv50Instr& instr);
  // Appends BRA, CALL, PREBREAK, JOINAT or (GT21x) PRERET to `label`. `instr.target` must be 0.
  [[nodiscard]] Nv50Status branch(const Nv50Instr& instr, uint32_t label);
  // PRERET to `label`: the instruction on GT21x, the CALL / BRA emulation before. BadOperand when another PRERET already names the label.
  [[nodiscard]] Nv50Status preret(uint32_t label);

  // Lays the program out and writes it: `words` the code, `listing` (optional) every placed instruction with its resolved target. With
  // `terminate` the last instruction carries the exit bit (an EXIT is appended where it cannot); without it the code ends without one (a
  // piece another program is appended to). A label bound after the last instruction gets an EXIT (or a NOP) to name. Errors: an unbound
  // label that an instruction names (BadOperand), a target beyond 22 bits of units (OutOfRange), a second finish (BadOperand); when memory
  // runs out the status is BadOperand with `*out_of_memory` set. On error `words` and `listing` are left empty.
  [[nodiscard]] Nv50Status finish(bool terminate, List<uint32_t>& words, List<Nv50Listed>* listing, Nv50ProgramStats* stats, bool* out_of_memory);

  uint32_t instruction_count() const { return static_cast<uint32_t>(items_.count()); }
  // An allocation failed (add, branch, preret and bind then answered BadOperand, new_label false).
  bool out_of_memory() const { return oom_; }

 private:
  // How an instruction's code target is found after layout.
  enum class Target : uint8_t { None, Label, LabelPlus16, SitePlus8 };
  static constexpr uint32_t kNone = 0xffffffffu;
  struct Item {
    Nv50Instr instr;
    Nv50Encoded encoded;
    Target target = Target::None;
    uint32_t label = 0;      // Label / LabelPlus16: the label; SitePlus8: the item of the emulated PRERET
    uint32_t delta = 0;      // Label: added to the label's address (0, or 8 for the emulated PRERET's BRA)
    uint32_t block = 0;      // the block it belongs to; kNone for the emulation pair placed at the start of a label's block
  };
  struct LabelInfo {
    uint32_t block = kNone;       // the block it starts, kNone while unbound
    uint32_t emulation = kNone;   // the first item of the PRERET emulation pair that starts its block
    bool preret = false;          // a PRERET names it (native or emulated)
  };

  [[nodiscard]] Nv50Status append(const Nv50Instr& instr, Target target, uint32_t label, uint32_t delta, uint32_t block, uint32_t* index);
  [[nodiscard]] Nv50Status finish_into(bool terminate, List<uint32_t>& words, List<Nv50Listed>* listing, Nv50ProgramStats* stats, bool* out_of_memory);

  Nv50Encoder encoder_;
  Generation generation_;
  List<Item> items_;
  List<LabelInfo> labels_;
  allocators::IAllocator& allocator_;
  uint32_t blocks_ = 1;        // blocks so far; the current one is blocks_ - 1
  bool block_empty_ = true;    // the current block has no instruction yet (a bind then names it instead of starting another)
  bool finished_ = false;
  bool oom_ = false;           // an allocation failed: every later call fails, finish reports it
};

// Adds `base` (the program's byte offset in the code segment) to the code address of every BRA, CALL, PREBREAK, JOINAT and PRERET in
// `words` (6.1). The words are left unchanged and false returned when a long instruction is cut off, or a target would pass 22 bits of units
// or is not a multiple of 4.
[[nodiscard]] bool nv50_relocate(ArrayView<uint32_t> words, uint32_t base);

}  // namespace hardware::nv_isa
