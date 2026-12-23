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

// The instruction builder and kernel assembler the Intel family units and the shader back end use (docs/Hardware/Intel/ExecutionUnitIsa.md
// section 18 items 5 to 11; checklist item K1).
//
// A KernelBuilder collects logical instructions in program order: structured flow control (IF, ELSE, ENDIF, DO, WHILE, BREAK, CONTINUE,
// HALT) without offsets, branches whose targets are labels (JMPI, GOTO, JOIN, CALL, BRD, BRC), relocatable constants and plain
// instructions. assemble() then runs the steps of section 18 in their order:
//
//   1. the workarounds of section 16 that change instructions (apply_workarounds),
//   2. structured control flow linked (link_control_flow; label branches pass through it untouched),
//   3. label branches given their byte distances,
//   4. Gen12 and later: the scoreboard pass over the program's basic blocks (assign_scoreboard), with the options of section 16, then every
//      branch distance recomputed over the SYNC instructions it inserted,
//   5. compaction with branch fix-up and padding (compact_program), relocatable constants kept native.
//
// The result holds the kernel's 8-byte units, the byte offset of each builder instruction's code and the place of every relocatable
// constant; IntelEuKernelImage lays several kernels out in one binary (section 10).
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuCompaction.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuFlow.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuScoreboard.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuWorkarounds.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::intel_eu {

// The placeholder of a relocatable constant: Mesa's value, which no generation can compact (section 10).
inline constexpr uint32_t kRelocationPlaceholder = 0x4a7cc037u;

struct Label {
  static constexpr uint32_t kNone = ~0u;
  uint32_t id = kNone;
  constexpr bool valid() const { return id != kNone; }
};

enum class BuildStatus : uint8_t {
  Ok,
  BadLabel,          // a label not created by this builder, bound twice, or a branch given an unbound-able label
  NotALabelBranch,   // emit_branch with an instruction that takes no label (or emit with one that needs a label)
  BadOperand,        // a relocatable constant into something other than a GRF dword
  BadHaltTarget,     // mark_halt_target followed by something other than HALT, or marked twice
  OutOfMemory,
};

enum class AssembleStatus : uint8_t {
  Ok,
  BuildFailed,       // an earlier emit failed (KernelBuilder::status says why)
  UnboundLabel,      // a branch to a label that was never bound
  Workaround,        // apply_workarounds refused (AssembledKernel::workaround_status, failed_index)
  Flow,              // link_control_flow refused (flow_status)
  Scoreboard,        // assign_scoreboard refused (scoreboard_status)
  Compaction,        // compact_program refused (compaction_status, failed_index in its program)
  BadBranch,         // a branch whose target lies outside the program
  RelocationLost,    // a relocatable constant's placeholder is not in its instruction's bits (an encoder disagreement)
  OutOfMemory,
};
const char* build_status_name(BuildStatus status);
const char* assemble_status_name(AssembleStatus status);

struct AssembleOptions {
  bool workarounds = true;              // step 1 (false: the program already is what the platform needs)
  WorkaroundOptions workaround;
  bool single_program_flow = false;     // Gen4, Gen5: flow control by ip arithmetic (11.6.2)
  bool scoreboard = true;               // Gen12 and later: run the pass (false: the SWSB fields are the caller's)
  bool sync_before_eot = false;         // rule 8 of 11.9.3
  CompactProgramOptions compaction;     // keep_native is set by the assembler; leave it empty
};

// A relocatable constant: `offset` is the byte offset, from the kernel's start, of the 32-bit immediate to patch.
struct Relocation {
  uint32_t id = 0;
  uint32_t offset = 0;
  constexpr bool operator==(const Relocation&) const = default;
};

struct AssembledKernel {
  explicit AssembledKernel(allocators::IAllocator& allocator)
      : qwords(allocator), instruction_offsets(allocator), relocations(allocator), program(allocator) {}
  List<uint64_t> qwords;                // the kernel, 8 bytes per element (a native instruction is two, low half first), a multiple of 16 bytes
  List<uint32_t> instruction_offsets;   // per builder instruction: the byte offset where its code starts; one more element, the end
  List<Relocation> relocations;
  List<Instruction> program;            // the final instructions before compaction (for decoding and tests)
  uint32_t bytes() const { return static_cast<uint32_t>(qwords.count() * 8u); }
  // Detail of a failure.
  uint32_t failed_index = 0;
  WorkaroundStatus workaround_status = WorkaroundStatus::Ok;
  WorkaroundReport workaround_report;
  FlowStatus flow_status = FlowStatus::Ok;
  ScoreboardStatus scoreboard_status = ScoreboardStatus::Ok;
  CompactProgramStatus compaction_status = CompactProgramStatus::Ok;
};

class KernelBuilder {
 public:
  KernelBuilder(allocators::IAllocator& allocator, const DeviceTraits& device);

  const DeviceTraits& device() const { return device_; }
  uint32_t count() const { return static_cast<uint32_t>(code_.count()); }
  BuildStatus status() const { return status_; }

  // A new label, bound later with bind(). An invalid label when memory ran out (status() says so).
  [[nodiscard]] Label create_label();
  // Binds `label` to the next instruction emitted (or the end of the kernel).
  [[nodiscard]] bool bind(Label label);
  // An instruction without a label: anything except JMPI (immediate form), GOTO, JOIN, CALL, BRD and BRC; structured flow control without
  // offsets.
  [[nodiscard]] bool emit(const Instruction& inst);
  [[nodiscard]] bool emit(ArrayView<const Instruction> code);
  // A branch to labels: JMPI (jip), GOTO and BRC (jip and uip), JOIN, CALL and BRD (jip). `uip` is ignored by the one-target branches.
  [[nodiscard]] bool emit_branch(const Instruction& inst, Label jip, Label uip = Label{});
  // MOV dst:UD, placeholder (section 10): the constant `relocation_id` patched at upload; never compacted.
  [[nodiscard]] bool emit_relocatable_constant(const Operand& dst, uint32_t relocation_id, uint8_t exec_size = 1, bool no_mask = true);
  // The next instruction emitted is the HALT every other HALT joins (11.6).
  [[nodiscard]] bool mark_halt_target();

  [[nodiscard]] AssembleStatus assemble(const AssembleOptions& options, AssembledKernel& out) const;

 private:
  struct BranchRef {
    uint32_t index;
    uint32_t jip_label, uip_label;
  };
  struct RelocationRef {
    uint32_t index;
    uint32_t id;
  };
  [[nodiscard]] bool fail(BuildStatus s) {
    if (status_ == BuildStatus::Ok) status_ = s;
    return false;
  }

  allocators::IAllocator& allocator_;
  DeviceTraits device_;
  List<Instruction> code_;
  List<uint32_t> labels_;              // label id -> instruction index (kUnbound until bound)
  List<BranchRef> branches_;
  List<RelocationRef> relocations_;
  uint32_t halt_target_ = ~0u;
  bool halt_pending_ = false;
  BuildStatus status_ = BuildStatus::Ok;
};

// Whether a mnemonic takes label targets in KernelBuilder::emit_branch.
bool takes_label(Mnemonic m);

}  // namespace hardware::intel_eu
