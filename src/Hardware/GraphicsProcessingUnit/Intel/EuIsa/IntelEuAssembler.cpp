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

// The kernel assembler (docs/Hardware/Intel/ExecutionUnitIsa.md section 18; checklist item K1).
//
// Each step maps the instructions of its input to the start of their code in its output (instructions a step inserts for an instruction
// come before it, so a branch to it runs them) and keeps the instruction itself last; positions are carried through the steps with that
// rule, and branch targets are kept as instruction positions until the final distances are written.
#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuAssembler.hpp"

namespace hardware::intel_eu {

namespace {

constexpr uint32_t kNone = ~0u;
constexpr uint32_t kUnbound = ~0u;

// Flow instructions whose targets link_control_flow does not place: they pass through it as NOP placeholders.
bool unstructured(Mnemonic m) {
  return m == Mnemonic::Jmpi || m == Mnemonic::Goto || m == Mnemonic::Join || m == Mnemonic::Call || m == Mnemonic::Calla ||
         m == Mnemonic::Ret || m == Mnemonic::Brd || m == Mnemonic::Brc;
}

bool register_form(const Instruction& inst) {
  return (inst.op == Mnemonic::Jmpi || inst.op == Mnemonic::Call || inst.op == Mnemonic::Brd || inst.op == Mnemonic::Brc) &&
         inst.src[0].file == RegFile::Grf;
}

// Instruction position maps of one step: start[i] for i in [0, n], the end included.
struct Map {
  explicit Map(allocators::IAllocator& a) : start(a) {}
  List<uint32_t> start;
  uint32_t self(uint32_t i) const { return start[uint64_t(i) + 1] - 1; }
};

[[nodiscard]] bool identity(Map& m, uint32_t n) {
  if (!m.start.resize(uint64_t(n) + 1)) [[unlikely]]
    return false;
  for (uint32_t i = 0; i <= n; ++i) m.start[i] = i;
  return true;
}

// A map whose new_index has one entry per input instruction (link_control_flow, assign_scoreboard): the end appended.
[[nodiscard]] bool close_map(Map& m, uint32_t output_count) { return m.start.push_back(output_count); }

// The target position of a byte distance from `self` in an uncompacted program of `count` instructions; false when it is not one.
[[nodiscard]] bool target_of(uint32_t self, int32_t bytes, uint32_t count, uint32_t& target) {
  target = kNone;
  if (bytes == 0) return true;
  if (bytes % 16 != 0) return false;
  const int64_t t = int64_t(self) + bytes / 16;
  if (t < 0 || t > int64_t(count)) return false;
  target = static_cast<uint32_t>(t);
  return true;
}

void write_distances(List<Instruction>& p, ArrayView<const uint32_t> jt, ArrayView<const uint32_t> ut) {
  for (uint32_t k = 0; k < p.count(); ++k) {
    if (jt[k] != kNone) p[k].jip = (static_cast<int32_t>(jt[k]) - static_cast<int32_t>(k)) * 16;
    if (ut[k] != kNone) p[k].uip = (static_cast<int32_t>(ut[k]) - static_cast<int32_t>(k)) * 16;
  }
}

// Basic blocks of `p` for the scoreboard pass: leaders at 0, at every branch target and after every flow instruction and EOT. A block's
// successors: the next block unless it ends in an unconditional jump, RET or EOT; the branch targets; every block for a target known only
// at run time (register JMPI, CALLA, RET). More than two successors are fanned out through empty blocks placed right after the block.
[[nodiscard]] bool build_blocks(allocators::IAllocator& allocator, ArrayView<const Instruction> p, ArrayView<const uint32_t> jt,
                                ArrayView<const uint32_t> ut, List<ScoreboardBlock>& blocks) {
  const uint32_t n = static_cast<uint32_t>(p.size());
  blocks.clear();
  if (n == 0) return true;
  List<uint8_t> leader(allocator);
  if (!leader.resize(uint64_t(n) + 1)) [[unlikely]]
    return false;
  for (uint8_t& l : leader.view()) l = 0;
  leader[0] = 1;
  for (uint32_t k = 0; k < n; ++k) {
    const Instruction& x = p[k];
    if (is_branch(x.op) || (is_send(x.op) && x.send.eot)) leader[k + 1] = 1;
    if (jt[k] != kNone) leader[jt[k]] = 1;
    if (ut[k] != kNone) leader[ut[k]] = 1;
  }
  // Real blocks.
  List<uint32_t> first(allocator), block_of(allocator);
  if (!block_of.resize(uint64_t(n) + 1)) [[unlikely]]
    return false;
  for (uint32_t k = 0; k < n; ++k) {
    if (leader[k] && !first.push_back(k)) [[unlikely]]
      return false;
    block_of[k] = static_cast<uint32_t>(first.count() - 1);
  }
  block_of[n] = kNone;
  const uint32_t nb = static_cast<uint32_t>(first.count());
  // Successor lists (real block ids).
  List<uint32_t> succ(allocator), succ_start(allocator);
  for (uint32_t b = 0; b < nb; ++b) {
    if (!succ_start.push_back(static_cast<uint32_t>(succ.count()))) [[unlikely]]
      return false;
    const uint32_t end = b + 1 < nb ? first[b + 1] : n;
    const Instruction& last = p[end - 1];
    const bool eot = is_send(last.op) && last.send.eot;
    bool fall = !eot;
    bool everything = false;
    if (is_branch(last.op)) {
      if (last.op == Mnemonic::Jmpi && last.pred_control == 0) fall = false;
      if (last.op == Mnemonic::Ret) fall = false;
      everything = register_form(last) || last.op == Mnemonic::Calla || last.op == Mnemonic::Ret;
    }
    auto add = [&](uint32_t block) {
      for (uint32_t i = succ_start[b]; i < succ.count(); ++i)
        if (succ[i] == block) return true;
      return succ.push_back(block);
    };
    bool ok = true;
    if (everything) {
      for (uint32_t s = 0; s < nb && ok; ++s) ok = add(s);
    } else {
      if (fall && b + 1 < nb) ok = add(b + 1);
      if (ok && jt[end - 1] != kNone && block_of[jt[end - 1]] != kNone) ok = add(block_of[jt[end - 1]]);
      if (ok && ut[end - 1] != kNone && block_of[ut[end - 1]] != kNone) ok = add(block_of[ut[end - 1]]);
    }
    if (!ok) [[unlikely]]
      return false;
  }
  if (!succ_start.push_back(static_cast<uint32_t>(succ.count()))) [[unlikely]]
    return false;
  // Final ids: each block followed by its helpers (successors - 2 of them when above two).
  List<uint32_t> id(allocator);
  if (!id.resize(nb)) [[unlikely]]
    return false;
  uint32_t next = 0;
  for (uint32_t b = 0; b < nb; ++b) {
    id[b] = next;
    const uint32_t m = succ_start[b + 1] - succ_start[b];
    next += 1 + (m > 2 ? m - 2 : 0);
  }
  if (!blocks.reserve(next)) [[unlikely]]
    return false;
  for (uint32_t b = 0; b < nb; ++b) {
    const uint32_t end = b + 1 < nb ? first[b + 1] : n;
    const uint32_t s0 = succ_start[b], m = succ_start[b + 1] - s0;
    ScoreboardBlock blk;
    blk.first = first[b];
    blk.count = end - first[b];
    if (m <= 2) {
      blk.successor_count = static_cast<uint8_t>(m);
      for (uint32_t i = 0; i < m; ++i) blk.successors[i] = id[succ[s0 + i]];
      if (!blocks.push_back(blk)) [[unlikely]]
        return false;
      continue;
    }
    blk.successor_count = 2;
    blk.successors[0] = id[succ[s0]];
    blk.successors[1] = id[b] + 1;
    if (!blocks.push_back(blk)) [[unlikely]]
      return false;
    for (uint32_t h = 1; h + 1 < m; ++h) {
      ScoreboardBlock helper;
      helper.first = end;
      helper.count = 0;
      helper.successor_count = 2;
      helper.successors[0] = id[succ[s0 + h]];
      helper.successors[1] = h + 2 < m ? id[b] + h + 1 : id[succ[s0 + h + 1]];
      if (!blocks.push_back(helper)) [[unlikely]]
        return false;
    }
  }
  return true;
}

}  // namespace

const char* build_status_name(BuildStatus status) {
  switch (status) {
    case BuildStatus::Ok: return "ok";
    case BuildStatus::BadLabel: return "bad label";
    case BuildStatus::NotALabelBranch: return "not a label branch";
    case BuildStatus::BadOperand: return "bad operand";
    case BuildStatus::BadHaltTarget: return "bad halt target";
    case BuildStatus::OutOfMemory: return "out of memory";
  }
  return "?";
}

const char* assemble_status_name(AssembleStatus status) {
  switch (status) {
    case AssembleStatus::Ok: return "ok";
    case AssembleStatus::BuildFailed: return "build failed";
    case AssembleStatus::UnboundLabel: return "unbound label";
    case AssembleStatus::Workaround: return "workaround";
    case AssembleStatus::Flow: return "control flow";
    case AssembleStatus::Scoreboard: return "scoreboard";
    case AssembleStatus::Compaction: return "compaction";
    case AssembleStatus::BadBranch: return "bad branch";
    case AssembleStatus::RelocationLost: return "relocation lost";
    case AssembleStatus::OutOfMemory: return "out of memory";
  }
  return "?";
}

bool takes_label(Mnemonic m) {
  return m == Mnemonic::Jmpi || m == Mnemonic::Goto || m == Mnemonic::Join || m == Mnemonic::Call || m == Mnemonic::Brd || m == Mnemonic::Brc;
}

KernelBuilder::KernelBuilder(allocators::IAllocator& allocator, const DeviceTraits& device)
    : allocator_(allocator), device_(device), code_(allocator), labels_(allocator), branches_(allocator), relocations_(allocator) {}

Label KernelBuilder::create_label() {
  if (!labels_.push_back(kUnbound)) [[unlikely]] {
    (void)fail(BuildStatus::OutOfMemory);
    return Label{};
  }
  return Label{static_cast<uint32_t>(labels_.count() - 1)};
}

bool KernelBuilder::bind(Label label) {
  if (!label.valid() || label.id >= labels_.count() || labels_[label.id] != kUnbound) [[unlikely]]
    return fail(BuildStatus::BadLabel);
  labels_[label.id] = count();
  return true;
}

bool KernelBuilder::emit(const Instruction& inst) {
  if (status_ != BuildStatus::Ok) [[unlikely]]
    return false;
  if (takes_label(inst.op) && !register_form(inst)) [[unlikely]]
    return fail(BuildStatus::NotALabelBranch);
  if (halt_pending_) {
    if (inst.op != Mnemonic::Halt) [[unlikely]]
      return fail(BuildStatus::BadHaltTarget);
    halt_target_ = count();
    halt_pending_ = false;
  }
  if (!code_.push_back(inst)) [[unlikely]]
    return fail(BuildStatus::OutOfMemory);
  return true;
}

bool KernelBuilder::emit(ArrayView<const Instruction> code) {
  for (const Instruction& inst : code)
    if (!emit(inst)) [[unlikely]]
      return false;
  return true;
}

bool KernelBuilder::emit_branch(const Instruction& inst, Label jip, Label uip) {
  if (status_ != BuildStatus::Ok) [[unlikely]]
    return false;
  if (!takes_label(inst.op) || register_form(inst)) [[unlikely]]
    return fail(BuildStatus::NotALabelBranch);
  const bool two = inst.op == Mnemonic::Goto || inst.op == Mnemonic::Brc;
  if (!jip.valid() || jip.id >= labels_.count() || (two && (!uip.valid() || uip.id >= labels_.count()))) [[unlikely]]
    return fail(BuildStatus::BadLabel);
  if (halt_pending_) [[unlikely]]
    return fail(BuildStatus::BadHaltTarget);
  Instruction x = inst;
  x.jip = x.uip = 0;
  if (!branches_.push_back(BranchRef{count(), jip.id, two ? uip.id : kNone}) || !code_.push_back(x)) [[unlikely]]
    return fail(BuildStatus::OutOfMemory);
  return true;
}

bool KernelBuilder::emit_relocatable_constant(const Operand& dst, uint32_t relocation_id, uint8_t exec_size, bool no_mask) {
  if (status_ != BuildStatus::Ok) [[unlikely]]
    return false;
  if (dst.file != RegFile::Grf || dst.indirect || (dst.type != Type::UD && dst.type != Type::D)) [[unlikely]]
    return fail(BuildStatus::BadOperand);
  if (halt_pending_) [[unlikely]]
    return fail(BuildStatus::BadHaltTarget);
  Instruction mov;
  mov.op = Mnemonic::Mov;
  mov.exec_size = exec_size;
  mov.no_mask = no_mask;
  mov.dst = dst;
  mov.src[0] = immediate(Type::UD, kRelocationPlaceholder);
  if (!relocations_.push_back(RelocationRef{count(), relocation_id}) || !code_.push_back(mov)) [[unlikely]]
    return fail(BuildStatus::OutOfMemory);
  return true;
}

bool KernelBuilder::mark_halt_target() {
  if (status_ != BuildStatus::Ok) [[unlikely]]
    return false;
  if (halt_pending_ || halt_target_ != kNone) [[unlikely]]
    return fail(BuildStatus::BadHaltTarget);
  halt_pending_ = true;
  return true;
}

AssembleStatus KernelBuilder::assemble(const AssembleOptions& options, AssembledKernel& out) const {
  out.qwords.clear();
  out.instruction_offsets.clear();
  out.relocations.clear();
  out.program.clear();
  out.failed_index = 0;
  out.workaround_status = WorkaroundStatus::Ok;
  out.workaround_report = WorkaroundReport{};
  out.flow_status = FlowStatus::Ok;
  out.scoreboard_status = ScoreboardStatus::Ok;
  out.compaction_status = CompactProgramStatus::Ok;
  if (status_ != BuildStatus::Ok || halt_pending_) [[unlikely]]
    return AssembleStatus::BuildFailed;
  const uint32_t n = count();
  for (const BranchRef& b : branches_.view()) {
    if (labels_[b.jip_label] == kUnbound || (b.uip_label != kNone && labels_[b.uip_label] == kUnbound)) [[unlikely]] {
      out.failed_index = b.index;
      return AssembleStatus::UnboundLabel;
    }
  }
  const Generation g = device_.generation;
  allocators::IAllocator& a = allocator_;

  // 1. Workarounds.
  List<Instruction> w(a);
  Map mw(a);
  if (options.workarounds) {
    out.workaround_status = apply_workarounds(device_, code_.view(), options.workaround, a, w, mw.start, &out.workaround_report);
    if (out.workaround_status != WorkaroundStatus::Ok) [[unlikely]] {
      out.failed_index = out.workaround_report.failed_index;
      return out.workaround_status == WorkaroundStatus::OutOfMemory ? AssembleStatus::OutOfMemory : AssembleStatus::Workaround;
    }
  } else {
    if (!w.reserve(n) || !identity(mw, n)) [[unlikely]]
      return AssembleStatus::OutOfMemory;
    for (const Instruction& x : code_.view())
      if (!w.push_back(x)) [[unlikely]]
        return AssembleStatus::OutOfMemory;
  }
  const uint32_t nw = static_cast<uint32_t>(w.count());

  // 2. Structured flow control; the other flow instructions pass as NOP placeholders.
  List<Instruction> placeholder(a);
  if (!placeholder.reserve(nw)) [[unlikely]]
    return AssembleStatus::OutOfMemory;
  for (const Instruction& x : w.view()) {
    Instruction y = x;
    if (unstructured(x.op)) {
      y = Instruction{};
      y.op = Mnemonic::Nop;
      y.exec_size = x.exec_size;
    }
    if (!placeholder.push_back(y)) [[unlikely]]
      return AssembleStatus::OutOfMemory;
  }
  FlowOptions fo;
  fo.single_program_flow = options.single_program_flow;
  fo.halt_target = halt_target_ == kNone ? kNone : mw.self(halt_target_);
  List<Instruction> l(a);
  Map ml(a);
  out.flow_status = link_control_flow(device_, placeholder.view(), a, l, ml.start, fo);
  if (out.flow_status != FlowStatus::Ok) [[unlikely]]
    return out.flow_status == FlowStatus::OutOfMemory ? AssembleStatus::OutOfMemory : AssembleStatus::Flow;
  if (!close_map(ml, static_cast<uint32_t>(l.count()))) [[unlikely]]
    return AssembleStatus::OutOfMemory;
  for (uint32_t j = 0; j < nw; ++j)
    if (unstructured(w[j].op)) l[ml.self(j)] = w[j];
  const uint32_t nl = static_cast<uint32_t>(l.count());

  // 3. Branch targets as positions of the linked program.
  auto start_of_builder = [&](uint32_t i) { return ml.start[mw.start[i]]; };
  List<uint32_t> jt(a), ut(a);
  if (!jt.resize(nl) || !ut.resize(nl)) [[unlikely]]
    return AssembleStatus::OutOfMemory;
  for (uint32_t k = 0; k < nl; ++k) {
    jt[k] = ut[k] = kNone;
    const Instruction& x = l[k];
    // Structured flow: link_control_flow wrote byte distances over uncompacted instructions. Unstructured flow placed with emit() has
    // no distance of its own (register forms, CALLA's absolute address, RET); label branches are placed below.
    if (!is_branch(x.op) || unstructured(x.op)) continue;
    if (!target_of(k, x.jip, nl, jt[k]) || !target_of(k, x.uip, nl, ut[k])) [[unlikely]] {
      out.failed_index = k;
      return AssembleStatus::BadBranch;
    }
  }
  for (const BranchRef& b : branches_.view()) {
    const uint32_t k = ml.self(mw.self(b.index));
    jt[k] = start_of_builder(labels_[b.jip_label]);
    if (b.uip_label != kNone) ut[k] = start_of_builder(labels_[b.uip_label]);
  }

  // 4. The scoreboard.
  List<Instruction> s(a);
  Map ms(a);
  List<uint32_t> jt2(a), ut2(a);
  const bool scoreboard = has_software_scoreboard(g) && options.scoreboard;
  if (scoreboard) {
    List<ScoreboardBlock> blocks(a);
    if (!build_blocks(a, l.view(), jt.view(), ut.view(), blocks)) [[unlikely]]
      return AssembleStatus::OutOfMemory;
    ScoreboardOptions so = options.workarounds ? scoreboard_workaround_options(device_) : ScoreboardOptions{};
    so.sync_before_eot = options.sync_before_eot;
    out.scoreboard_status = assign_scoreboard(device_, l.view(), blocks.view(), a, s, ms.start, so);
    if (out.scoreboard_status != ScoreboardStatus::Ok) [[unlikely]]
      return out.scoreboard_status == ScoreboardStatus::OutOfMemory ? AssembleStatus::OutOfMemory : AssembleStatus::Scoreboard;
    if (!close_map(ms, static_cast<uint32_t>(s.count()))) [[unlikely]]
      return AssembleStatus::OutOfMemory;
    const uint32_t ns = static_cast<uint32_t>(s.count());
    if (!jt2.resize(ns) || !ut2.resize(ns)) [[unlikely]]
      return AssembleStatus::OutOfMemory;
    for (uint32_t k = 0; k < ns; ++k) jt2[k] = ut2[k] = kNone;
    for (uint32_t k = 0; k < nl; ++k) {
      const uint32_t ks = ms.self(k);
      if (jt[k] != kNone) jt2[ks] = ms.start[jt[k]];
      if (ut[k] != kNone) ut2[ks] = ms.start[ut[k]];
    }
  } else {
    if (!s.reserve(nl) || !identity(ms, nl) || !jt2.resize(nl) || !ut2.resize(nl)) [[unlikely]]
      return AssembleStatus::OutOfMemory;
    for (uint32_t k = 0; k < nl; ++k) {
      if (!s.push_back(l[k])) [[unlikely]]
        return AssembleStatus::OutOfMemory;
      jt2[k] = jt[k];
      ut2[k] = ut[k];
    }
  }
  write_distances(s, jt2.view(), ut2.view());
  const uint32_t ns = static_cast<uint32_t>(s.count());

  // 5. Compaction, with relocatable constants native.
  List<uint8_t> keep(a);
  if (!keep.resize(ns)) [[unlikely]]
    return AssembleStatus::OutOfMemory;
  for (uint8_t& k : keep.view()) k = 0;
  auto final_self = [&](uint32_t i) { return ms.self(ml.self(mw.self(i))); };
  for (const RelocationRef& r : relocations_.view()) keep[final_self(r.index)] = 1;
  CompactProgramOptions co = options.compaction;
  co.keep_native = keep.view();
  CompactedProgram cp(a);
  out.compaction_status = compact_program(device_, s.view(), cp, co);
  if (out.compaction_status != CompactProgramStatus::Ok) [[unlikely]] {
    out.failed_index = cp.failed_index;
    return out.compaction_status == CompactProgramStatus::OutOfMemory ? AssembleStatus::OutOfMemory : AssembleStatus::Compaction;
  }

  // Results.
  if (!out.qwords.reserve(cp.qwords.count()) || !out.instruction_offsets.resize(uint64_t(n) + 1) || !out.program.reserve(ns)) [[unlikely]]
    return AssembleStatus::OutOfMemory;
  for (const uint64_t q : cp.qwords.view())
    if (!out.qwords.push_back(q)) [[unlikely]]
      return AssembleStatus::OutOfMemory;
  for (const Instruction& x : s.view())
    if (!out.program.push_back(x)) [[unlikely]]
      return AssembleStatus::OutOfMemory;
  const uint32_t end_bytes = ns ? cp.offsets[ns - 1] + (cp.compacted[ns - 1] ? kCompactedBytes : kNativeBytes) : 0;
  for (uint32_t i = 0; i <= n; ++i) {
    const uint32_t k = ms.start[ml.start[mw.start[i]]];
    out.instruction_offsets[i] = k < ns ? cp.offsets[k] : end_bytes;
  }
  for (const RelocationRef& r : relocations_.view()) {
    const uint32_t k = final_self(r.index);
    const uint32_t at = cp.offsets[k];
    const uint64_t q0 = cp.qwords[at / 8], q1 = cp.qwords[at / 8 + 1];
    const uint32_t dw[4] = {static_cast<uint32_t>(q0), static_cast<uint32_t>(q0 >> 32), static_cast<uint32_t>(q1), static_cast<uint32_t>(q1 >> 32)};
    uint32_t found = kNone, hits = 0;
    for (uint32_t d = 0; d < 4; ++d) {
      if (dw[d] == kRelocationPlaceholder) {
        found = d;
        ++hits;
      }
    }
    if (hits != 1) [[unlikely]] {
      out.failed_index = r.index;
      return AssembleStatus::RelocationLost;
    }
    if (!out.relocations.push_back(Relocation{r.id, at + 4 * found})) [[unlikely]]
      return AssembleStatus::OutOfMemory;
  }
  return AssembleStatus::Ok;
}

}  // namespace hardware::intel_eu
