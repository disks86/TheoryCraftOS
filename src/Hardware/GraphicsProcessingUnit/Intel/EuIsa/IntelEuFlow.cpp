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

// Structured control flow linking (docs/Hardware/Intel/ExecutionUnitIsa.md 11.6, 11.6.1, 11.6.2, 11.7). Three passes over the input:
// match the blocks with a stack, place every instruction in the output (NOPs of the ELSE workaround in, DO and the SPF ENDIF out), then
// emit with the offsets of the generation's rules. Every pass is linear in the program.

#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuFlow.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuInstructionInternal.hpp"

namespace hardware::intel_eu {

namespace {

constexpr uint32_t kNone = ~0u;
constexpr int64_t kInstructionBytes = 16;

bool unstructured(Mnemonic m) {
  switch (m) {
    case Mnemonic::Goto:
    case Mnemonic::Join:
    case Mnemonic::Jmpi:
    case Mnemonic::Call:
    case Mnemonic::Calla:
    case Mnemonic::Ret:
    case Mnemonic::Brd:
    case Mnemonic::Brc:
    case Mnemonic::Iff:
      return true;
    default:
      return false;
  }
}

// Per input instruction: its partners in the block structure (see match()) and its Gen4/5 pop count.
struct Links {
  List<uint32_t> a, b, end, pops, pos, start;
  explicit Links(allocators::IAllocator& al) : a(al), b(al), end(al), pops(al), pos(al), start(al) {}
  bool init(uint64_t n) {
    List<uint32_t>* const all[6] = {&a, &b, &end, &pops, &pos, &start};
    for (List<uint32_t>* l : all) {
      if (!l->resize(n)) return false;
      for (uint32_t& v : l->view()) v = kNone;
    }
    for (uint32_t& v : pops.view()) v = 0;
    return true;
  }
};

// IF: a = ELSE (kNone without), b = ENDIF. ELSE: a = IF, b = ENDIF. ENDIF: a = IF, b = ELSE. DO: a = WHILE. WHILE: a = DO.
// BREAK, CONTINUE: a = the loop's DO, pops = the IF blocks open inside the loop. end: the end of the innermost block that encloses the
// instruction after it is executed (ELSE, ENDIF or WHILE; kNone outside every block).
FlowStatus match(ArrayView<const Instruction> code, allocators::IAllocator& allocator, Links& l) {
  List<uint32_t> stack(allocator);
  for (uint32_t i = 0; i < code.size(); ++i) {
    const Mnemonic op = code[i].op;
    if (unstructured(op)) [[unlikely]]
      return FlowStatus::Unstructured;
    switch (op) {
      case Mnemonic::If:
      case Mnemonic::Do:
        if (!stack.push_back(i)) [[unlikely]]
          return FlowStatus::OutOfMemory;
        break;
      case Mnemonic::Else: {
        if (stack.count() == 0) [[unlikely]]
          return FlowStatus::Unbalanced;
        const uint32_t top = stack[stack.count() - 1];
        if (code[top].op != Mnemonic::If || l.a[top] != kNone) [[unlikely]]
          return FlowStatus::Unbalanced;
        l.a[top] = i;
        l.a[i] = top;
        break;
      }
      case Mnemonic::Endif: {
        if (stack.count() == 0 || code[stack[stack.count() - 1]].op != Mnemonic::If) [[unlikely]]
          return FlowStatus::Unbalanced;
        const uint32_t top = stack[stack.count() - 1];
        (void)stack.remove_at(stack.count() - 1);
        l.b[top] = i;
        l.a[i] = top;
        l.b[i] = l.a[top];
        if (l.a[top] != kNone) l.b[l.a[top]] = i;
        break;
      }
      case Mnemonic::While: {
        if (stack.count() == 0 || code[stack[stack.count() - 1]].op != Mnemonic::Do) [[unlikely]]
          return FlowStatus::Unbalanced;
        const uint32_t top = stack[stack.count() - 1];
        (void)stack.remove_at(stack.count() - 1);
        l.a[top] = i;
        l.a[i] = top;
        break;
      }
      case Mnemonic::Break:
      case Mnemonic::Continue: {
        uint32_t ifs = 0;
        uint32_t loop = kNone;
        for (uint64_t k = stack.count(); k-- > 0;) {
          if (code[stack[k]].op == Mnemonic::Do) {
            loop = stack[k];
            break;
          }
          ++ifs;
        }
        if (loop == kNone) [[unlikely]]
          return FlowStatus::Unbalanced;
        l.a[i] = loop;
        l.pops[i] = ifs;
        break;
      }
      default:
        break;
    }
  }
  if (stack.count() != 0) [[unlikely]]
    return FlowStatus::Unbalanced;
  // The innermost block end after each instruction: replay the nesting.
  for (uint32_t i = 0; i < code.size(); ++i) {
    const Mnemonic op = code[i].op;
    if (op == Mnemonic::If || op == Mnemonic::Do) {
      if (!stack.push_back(i)) [[unlikely]]
        return FlowStatus::OutOfMemory;
    } else if (op == Mnemonic::Endif || op == Mnemonic::While) {
      (void)stack.remove_at(stack.count() - 1);
    }
    if (stack.count() == 0) continue;
    const uint32_t top = stack[stack.count() - 1];
    if (code[top].op == Mnemonic::Do) l.end[i] = l.a[top];
    else l.end[i] = (l.a[top] != kNone && i < l.a[top]) ? l.a[top] : l.b[top];
  }
  return FlowStatus::Ok;
}

struct Emitter {
  const DeviceTraits& device;
  const FlowOptions& options;
  ArrayView<const Instruction> code;
  Links& l;
  bool gen4() const { return device.generation <= Generation::Gen5; }
  bool spf() const { return options.single_program_flow; }
  bool workaround_nop_before(uint32_t i) const {
    return needs_else_workaround(device.generation) && code[i].op == Mnemonic::Endif && l.b[i] != kNone;
  }
  bool emitted(uint32_t i) const {
    const Mnemonic op = code[i].op;
    if (op == Mnemonic::Do) return gen4() && !spf();
    if (op == Mnemonic::Endif) return !spf();
    return true;
  }
};

// A byte offset between two output positions, checked against what the generation stores.
bool offset(const DeviceTraits& d, uint32_t from, uint32_t to, int32_t& out) {
  const int64_t bytes = (int64_t(to) - int64_t(from)) * kInstructionBytes;
  const Generation g = d.generation;
  int64_t limit;
  if (g <= Generation::G45) limit = 32767ll * 16;
  else if (g <= Generation::Gen7_5) limit = 32767ll * 8;
  else limit = INT32_MAX;
  if (bytes > limit || bytes < -limit - (g <= Generation::Gen7_5 ? (g <= Generation::G45 ? 16 : 8) : 1)) return false;
  out = static_cast<int32_t>(bytes);
  return true;
}

// An SPF "ADD ip, ip, offset" (11.6.2): ip in bytes, from the instruction itself.
Instruction ip_add(const Instruction& from, int32_t bytes, bool predicated, bool invert) {
  Instruction x;
  x.op = Mnemonic::Add;
  x.exec_size = 1;
  x.dst = detail::ip_destination();
  x.src[0] = detail::ip_source();
  x.src[1] = immediate(Type::D, static_cast<uint32_t>(bytes));
  if (predicated) {
    x.pred_control = from.pred_control;
    x.pred_inv = invert ? !from.pred_inv : from.pred_inv;
    x.flag_nr = from.flag_nr;
    x.flag_subnr = from.flag_subnr;
  }
  x.debug = from.debug;
  return x;
}

}  // namespace

const char* flow_status_name(FlowStatus status) {
  switch (status) {
    case FlowStatus::Ok: return "ok";
    case FlowStatus::Unbalanced: return "unbalanced blocks";
    case FlowStatus::Unstructured: return "unstructured branch";
    case FlowStatus::BadHaltTarget: return "bad halt target";
    case FlowStatus::NotInSpf: return "not in single program flow";
    case FlowStatus::OffsetTooFar: return "offset too far";
    case FlowStatus::OutOfMemory: return "out of memory";
  }
  return "?";
}

FlowStatus link_control_flow(const DeviceTraits& device, ArrayView<const Instruction> code, allocators::IAllocator& allocator,
                             List<Instruction>& out, List<uint32_t>& new_index, const FlowOptions& options) {
  const Generation g = device.generation;
  out.clear();
  new_index.clear();
  if (options.single_program_flow && g > Generation::Gen5) [[unlikely]]
    return FlowStatus::NotInSpf;
  const uint32_t n = static_cast<uint32_t>(code.size());
  Links l(allocator);
  if (!l.init(n) || !new_index.resize(n)) [[unlikely]]
    return FlowStatus::OutOfMemory;
  FlowStatus st = match(code, allocator, l);
  if (st != FlowStatus::Ok) [[unlikely]]
    return st;
  // HALT: a join target that is itself a HALT, and a rule for the generation (Gen6 and later).
  bool has_halt = false;
  for (const Instruction& i : code) has_halt |= i.op == Mnemonic::Halt;
  if (has_halt && (g <= Generation::Gen5 || options.halt_target >= n || code[options.halt_target].op != Mnemonic::Halt)) [[unlikely]]
    return FlowStatus::BadHaltTarget;
  if (!has_halt && options.halt_target != kNone) [[unlikely]]
    return FlowStatus::BadHaltTarget;

  const Emitter e{device, options, code, l};
  // Placement.
  uint32_t p = 0;
  for (uint32_t i = 0; i < n; ++i) {
    l.start[i] = p;
    if (e.workaround_nop_before(i)) ++p;
    l.pos[i] = p;
    if (e.emitted(i)) ++p;
    new_index[i] = l.start[i];
  }
  if (!out.reserve(p)) [[unlikely]]
    return FlowStatus::OutOfMemory;

  for (uint32_t i = 0; i < n; ++i) {
    const Instruction& in = code[i];
    if (e.workaround_nop_before(i)) {
      Instruction nop;
      nop.op = Mnemonic::Nop;
      nop.exec_size = in.exec_size;
      if (!out.push_back(nop)) [[unlikely]]
        return FlowStatus::OutOfMemory;
    }
    if (!e.emitted(i)) continue;
    Instruction x = in;
    const uint32_t self = l.pos[i];
    int32_t jip = 0, uip = 0;
    bool ok = true;
    const Mnemonic op = in.op;
    const bool is_flow = op == Mnemonic::If || op == Mnemonic::Else || op == Mnemonic::Endif || op == Mnemonic::Do || op == Mnemonic::While ||
                         op == Mnemonic::Break || op == Mnemonic::Continue || op == Mnemonic::Halt;
    if (!is_flow) {
      if (!out.push_back(x)) [[unlikely]]
        return FlowStatus::OutOfMemory;
      continue;
    }
    x.jip = x.uip = 0;
    x.pop_count = 0;
    x.branch_control = false;
    if (e.gen4() && e.spf()) {
      // IP arithmetic: IF a predicated, inverted ADD; ELSE an unconditional one; WHILE a predicated ADD back to the loop start.
      int32_t bytes = 0;
      switch (op) {
        case Mnemonic::If: {
          if (in.pred_control == 0) [[unlikely]]
            return FlowStatus::NotInSpf;
          const uint32_t target = l.a[i] != kNone ? l.pos[l.a[i]] + 1 : l.pos[l.b[i]];
          ok = offset(device, self, target, bytes);
          x = ip_add(in, bytes, true, true);
          break;
        }
        case Mnemonic::Else:
          ok = offset(device, self, l.pos[l.b[i]], bytes);
          x = ip_add(in, bytes, false, false);
          break;
        case Mnemonic::While:
          ok = offset(device, self, l.pos[l.a[i]], bytes);
          x = ip_add(in, bytes, in.pred_control != 0, false);
          break;
        default:
          return FlowStatus::NotInSpf;
      }
      if (!ok) [[unlikely]]
        return FlowStatus::OffsetTooFar;
      if (!out.push_back(x)) [[unlikely]]
        return FlowStatus::OutOfMemory;
      continue;
    }
    if (e.gen4()) {
      // Mask stacks (11.6.2): counts in instructions, stored here as bytes from the instruction.
      switch (op) {
        case Mnemonic::If:
          if (l.a[i] != kNone) {
            ok = offset(device, self, l.pos[l.a[i]], jip);
          } else {
            x.op = Mnemonic::Iff;
            ok = offset(device, self, l.pos[l.b[i]] + 1, jip);
          }
          x.thread_control = 2;
          break;
        case Mnemonic::Else:
          ok = offset(device, self, l.pos[l.b[i]] + 1, jip);
          x.pop_count = 1;
          x.thread_control = 2;
          break;
        case Mnemonic::Endif:
          x.pop_count = 1;
          x.thread_control = 2;
          break;
        case Mnemonic::Do:
          break;
        case Mnemonic::While:
          ok = offset(device, self, l.pos[l.a[i]] + 1, jip);
          break;
        case Mnemonic::Break:
          ok = offset(device, self, l.pos[l.a[l.a[i]]] + 1, jip);
          x.pop_count = static_cast<uint8_t>(l.pops[i]);
          ok = ok && l.pops[i] <= 15;
          break;
        case Mnemonic::Continue:
          ok = offset(device, self, l.pos[l.a[l.a[i]]], jip);
          x.pop_count = static_cast<uint8_t>(l.pops[i]);
          ok = ok && l.pops[i] <= 15;
          break;
        default:
          return FlowStatus::BadHaltTarget;
      }
    } else {
      const bool gen6_count = g == Generation::Gen6 && (op == Mnemonic::If || op == Mnemonic::Else || op == Mnemonic::Endif || op == Mnemonic::While);
      const uint32_t halt_join = has_halt ? l.pos[options.halt_target] + 1 : 0;
      switch (op) {
        case Mnemonic::If: {
          const uint32_t endif = l.pos[l.b[i]];
          ok = offset(device, self, l.a[i] != kNone ? l.pos[l.a[i]] + 1 : endif, jip);
          if (!gen6_count) ok = ok && offset(device, self, endif, uip);
          break;
        }
        case Mnemonic::Else: {
          const uint32_t endif = l.pos[l.b[i]];
          const bool wa = needs_else_workaround(g);
          ok = offset(device, self, wa ? endif - 1 : endif, jip);
          if (!gen6_count) ok = ok && offset(device, self, endif, uip);
          x.branch_control = wa;
          break;
        }
        case Mnemonic::Endif:
          // Gen6: the next instruction; later: the end of the next enclosing block, or the next instruction outside every block.
          ok = offset(device, self, (!gen6_count && l.end[i] != kNone) ? l.pos[l.end[i]] : self + 1, jip);
          break;
        case Mnemonic::While:
          ok = offset(device, self, l.pos[l.a[i]], jip);
          break;
        case Mnemonic::Break:
        case Mnemonic::Continue:
          ok = offset(device, self, l.pos[l.end[i]], jip) && offset(device, self, l.pos[l.a[l.a[i]]], uip);
          break;
        case Mnemonic::Halt:
          if (i == options.halt_target) {
            ok = offset(device, self, self + 1, jip) && offset(device, self, self + 1, uip);
          } else {
            ok = offset(device, self, halt_join, uip) && offset(device, self, l.end[i] != kNone ? l.pos[l.end[i]] : halt_join, jip);
          }
          break;
        default:
          return FlowStatus::Unbalanced;   // DO is not emitted after Gen5
      }
    }
    if (!ok) [[unlikely]]
      return FlowStatus::OffsetTooFar;
    x.jip = jip;
    x.uip = uip;
    if (!out.push_back(x)) [[unlikely]]
      return FlowStatus::OutOfMemory;
  }
  return FlowStatus::Ok;
}

Optional<LiveChannelSequence> live_channel_mask(const DeviceTraits& device, uint8_t flag_nr, uint8_t flag_subnr, uint8_t exec_size) {
  const Generation g = device.generation;
  if (flag_nr >= flag_register_count(g) || flag_subnr > 1 || !exec_size_code(exec_size).has_value() || exec_size < 8) [[unlikely]]
    return {};
  // A 32-wide mask fills a whole flag register (both 16-bit subregisters).
  const bool wide = exec_size == 32;
  if (wide && flag_subnr != 0) [[unlikely]]
    return {};
  const Type ft = wide ? Type::UD : Type::UW;
  LiveChannelSequence s;
  Instruction& clear = s.clear;
  clear.op = Mnemonic::Mov;
  clear.exec_size = 1;
  clear.no_mask = true;
  clear.dst = arf_reg(static_cast<uint16_t>(arf::kFlag0 | flag_nr), static_cast<uint8_t>(flag_subnr * 2), ft);
  clear.dst.hstride = 1;
  clear.src[0] = immediate(ft, 0);
  Instruction& cmp = s.compare;
  cmp.op = Mnemonic::Cmp;
  cmp.exec_size = exec_size;
  cmp.cond_modifier = enums::kConditionZe;
  cmp.flag_nr = flag_nr;
  cmp.flag_subnr = flag_subnr;
  cmp.dst = null_operand(Type::UW);
  cmp.src[0] = grf(0, 0, Type::UW, kScalarRegion);
  cmp.src[1] = grf(0, 0, Type::UW, kScalarRegion);
  if (g <= Generation::Gen6 && exec_size == 16) cmp.compression = 2;
  return s;
}

}  // namespace hardware::intel_eu
