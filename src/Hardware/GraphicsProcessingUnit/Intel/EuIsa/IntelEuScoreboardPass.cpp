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

// The scoreboard pass (docs/Hardware/Intel/ExecutionUnitIsa.md 11.9.3; checklist item F3).
//
// State per tracked unit (a GRF, a flag register, acc0, acc1, a0, s0): for each in-order pipe the ordinal of the last instruction of that
// pipe that wrote it, and the tokens of unordered instructions that write it or still read it as payload. Inside a block ordinals count
// the instructions issued in each pipe; at block boundaries they become distances (1 to 7, beyond that nothing is needed, rule 2), and
// the state at a block with several predecessors is the worst case of all of them (the nearest writer per pipe, the union of the tokens,
// rule 9), computed to a fixed point over the control-flow graph before anything is emitted.
//
// Distances are only ever under-estimated: instructions whose pipe is not certain (branches, SYNC, NOP) are not counted, and waiting for a
// younger instruction of an in-order pipe implies the older ones have completed. A RegDist against all pipes with distance 1 is taken as
// "every earlier in-order instruction has completed", the meaning rule 7 relies on.

#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuScoreboard.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuSend.hpp"

namespace hardware::intel_eu {

namespace {

constexpr uint32_t kSlots = 5;   // Float, Int, Long, Math, Scalar; Gen12.0's single pipe uses the Int slot
constexpr uint32_t kMaxDistance = 7;
constexpr uint32_t kGrfUnits = 256;
constexpr uint32_t kFlagUnit = kGrfUnits;         // four flag registers
constexpr uint32_t kAccUnit = kFlagUnit + 4;      // acc0, acc1
constexpr uint32_t kAddressUnit = kAccUnit + 2;   // a0
constexpr uint32_t kScalarUnit = kAddressUnit + 1;
constexpr uint32_t kUnits = kScalarUnit + 1;
constexpr uint32_t kWords = (kUnits + 63) / 64;

struct UnitSet {
  uint64_t w[kWords] = {};
  void set(uint32_t u) { w[u >> 6] |= uint64_t(1) << (u & 63); }
  bool test(uint32_t u) const { return (w[u >> 6] >> (u & 63)) & 1u; }
  void set_grf_range(uint32_t first, uint32_t last) {
    for (uint32_t r = first; r <= last && r < kGrfUnits; ++r) set(r);
  }
};

struct Access {
  UnitSet read, write;
  bool untracked = false;   // touches a register the hardware does not track (rule 7)
};

int slot_of(Generation g, Pipe p) {
  switch (p) {
    case Pipe::Float: return 0;
    case Pipe::Int: return 1;
    case Pipe::Long: return 2;
    case Pipe::Math: return 3;
    case Pipe::Scalar: return 4;
    case Pipe::All: return g == Generation::Gen12 ? 1 : -1;
    default: return -1;
  }
}

Pipe pipe_of_slot(Generation g, uint32_t s) {
  if (g == Generation::Gen12) return Pipe::None;   // the RegDist form of Gen12.0 has no pipe
  constexpr Pipe kPipes[kSlots] = {Pipe::Float, Pipe::Int, Pipe::Long, Pipe::Math, Pipe::Scalar};
  return kPipes[s];
}

// --- Which registers an instruction touches ---------------------------------------------------------------------------------------------

uint32_t elem_bytes(Type t) { return type_size(t) ? type_size(t) : 1u; }

uint32_t source_bytes(const Operand& o, uint32_t exec) {
  const uint32_t w = o.region.width ? o.region.width : 1u;
  const uint32_t rows = (exec + w - 1) / w;
  const uint32_t vs = o.region.vstride == kVxH ? 0u : o.region.vstride;
  const uint32_t elems = (rows - 1) * vs + (w - 1) * o.region.hstride + 1;
  return elems * elem_bytes(o.type);
}

uint32_t dest_bytes(const Operand& o, uint32_t exec) { return ((exec - 1) * (o.hstride ? o.hstride : 1u) + 1) * elem_bytes(o.type); }

struct Footprint {
  const DeviceTraits& device;
  uint32_t reg_bytes;
  uint32_t last_grf;

  // A GRF range of `bytes` from the operand's start, or from it to the last register when the length is unknown (bytes == 0 and
  // `to_end`).
  void grf(UnitSet& set, const Operand& o, uint32_t bytes) const {
    if (bytes == 0) return;
    const uint32_t start = uint32_t(o.nr) * reg_bytes + o.subnr;
    set.set_grf_range(start / reg_bytes, (start + bytes - 1) / reg_bytes);
  }
  void grf_regs(UnitSet& set, const Operand& o, uint32_t regs, bool unknown) const {
    if (unknown) {
      set.set_grf_range(o.nr, last_grf);
      return;
    }
    if (regs) set.set_grf_range(o.nr, o.nr + regs - 1);
  }
  void operand(Access& a, const Operand& o, uint32_t bytes, bool write) const {
    UnitSet& set = write ? a.write : a.read;
    if (o.file == RegFile::Immediate) return;
    if (o.indirect) {
      // The registers are chosen at run time from a0: every GRF.
      a.read.set(kAddressUnit);
      set.set_grf_range(0, last_grf);
      return;
    }
    if (o.file == RegFile::Grf) {
      grf(set, o, bytes);
      return;
    }
    if (o.file != RegFile::Arf) return;
    const uint32_t kind = o.nr & 0xF0u, n = o.nr & 0x0Fu;
    switch (kind) {
      case arf::kNull:
        return;
      case arf::kAddress:
        set.set(kAddressUnit);
        return;
      case arf::kAcc0:
        if (n < 2) {
          set.set(kAccUnit + n);
          if (n == 0 && o.subnr + bytes > reg_bytes) set.set(kAccUnit + 1);
        } else {
          a.untracked = true;   // acc2 to acc9, the math-macro registers
        }
        return;
      case arf::kFlag0:
        if (n < 4) set.set(kFlagUnit + n);
        return;
      case arf::kScalar:
        if (has_scalar_register(device.generation)) set.set(kScalarUnit);
        else a.untracked = true;
        return;
      default:
        a.untracked = true;   // sr0, cr0, n0, ip, tdr, tm0, fc, dbg, mask, msg
        return;
    }
  }
};

bool counts_in_no_pipe(Mnemonic m) {
  return is_branch(m) || m == Mnemonic::Sync || m == Mnemonic::Nop || m == Mnemonic::Nenop || m == Mnemonic::Illegal;
}

Access access_of(const DeviceTraits& device, const Instruction& inst) {
  const Generation g = device.generation;
  const uint32_t reg = grf_bytes(g);
  const uint32_t limit = register_limit(g, device.registers_per_thread);
  const Footprint f{device, reg, (limit ? limit : kGrfUnits) - 1};
  Access a;
  const uint32_t exec = inst.exec_size ? inst.exec_size : 1u;
  // Predication reads a flag register; a condition modifier writes one (6.5).
  if (inst.pred_control != 0) a.read.set(kFlagUnit + (inst.flag_nr & 3u));
  if (inst.cond_modifier != 0 && !is_send(inst.op)) a.write.set(kFlagUnit + (inst.flag_nr & 3u));
  if (inst.op == Mnemonic::Nop || inst.op == Mnemonic::Nenop || inst.op == Mnemonic::Illegal || is_branch(inst.op)) return a;
  if (inst.op == Mnemonic::Sync) {
    if (inst.sync_function == enums::kSyncBar || inst.sync_function == enums::kSyncHost) a.untracked = true;   // the notification registers
    return a;
  }
  if (is_send(inst.op)) {
    const SendFields& m = inst.send;
    const bool sendg = inst.op == Mnemonic::Sendg || inst.op == Mnemonic::Sendgc;
    const Optional<MessageLengths> l = message_lengths(g, inst);
    const bool known = l.has_value();
    const MessageLengths len = known ? l.value() : MessageLengths{};
    if (inst.dst.file == RegFile::Grf) f.grf_regs(a.write, inst.dst, len.rlen, !known);   // SENDG: implied by the function
    if (inst.src[0].file == RegFile::Arf && inst.src[0].nr == arf::kScalar) {
      a.read.set(kScalarUnit);                       // gather send: s0 lists the registers
      a.read.set_grf_range(0, f.last_grf);
    } else if (inst.src[0].file == RegFile::Grf) {
      f.grf_regs(a.read, inst.src[0], sendg ? m.src0_len : len.mlen, !sendg && !known);
    }
    if (inst.src[1].file == RegFile::Grf) f.grf_regs(a.read, inst.src[1], sendg ? m.src1_len : len.ex_mlen, !sendg && !known);
    if (m.desc_is_reg || m.ex_desc_is_reg) a.read.set(kAddressUnit);
    for (uint32_t i = 0; i < 2; ++i)
      if (m.ind_desc_present[i]) a.read.set(kScalarUnit);
    return a;
  }
  if (inst.op == Mnemonic::Dpas) {
    // Rows of the result and accumulator, the systolic depth of B (src1) and of A (src2), in dwords (11.4).
    const uint32_t rep = inst.dpas_repeat ? inst.dpas_repeat : 1u, depth = inst.dpas_depth ? inst.dpas_depth : 1u;
    f.operand(a, inst.dst, rep * exec * elem_bytes(inst.dst.type), true);
    f.operand(a, inst.src[0], rep * exec * elem_bytes(inst.src[0].type), false);
    f.operand(a, inst.src[1], depth * exec * 4, false);
    f.operand(a, inst.src[2], rep * depth * 4, false);
    return a;
  }
  f.operand(a, inst.dst, dest_bytes(inst.dst, exec), true);
  const uint32_t n = source_count(g, inst);
  for (uint32_t i = 0; i < n && i < 3; ++i) f.operand(a, inst.src[i], source_bytes(inst.src[i], exec), false);
  // Implicit accumulator accesses (Wa_22012725308 makes the accumulator a tracked register).
  const bool reads_acc = inst.op == Mnemonic::Mac || inst.op == Mnemonic::Mach || inst.op == Mnemonic::Macl || inst.op == Mnemonic::Sada2;
  const bool writes_acc = inst.acc_wr_control || inst.op == Mnemonic::Mach || inst.op == Mnemonic::Macl;
  if (reads_acc) a.read.set(kAccUnit), a.read.set(kAccUnit + 1);
  if (writes_acc) a.write.set(kAccUnit), a.write.set(kAccUnit + 1);
  return a;
}

// --- State ------------------------------------------------------------------------------------------------------------------------------

// At a block boundary.
struct BoundaryState {
  uint8_t dist[kUnits][kSlots];
  uint32_t tw[kUnits], tr[kUnits];
  uint32_t live;
  bool untracked;
  bool valid;
};

// Inside a block.
struct WorkState {
  uint32_t ord[kUnits][kSlots];
  uint32_t tw[kUnits], tr[kUnits];
  uint32_t count[kSlots], done[kSlots];
  uint32_t live;
  bool untracked;
};

void clear(BoundaryState& s) {
  for (uint32_t u = 0; u < kUnits; ++u) {
    for (uint32_t p = 0; p < kSlots; ++p) s.dist[u][p] = 0;
    s.tw[u] = s.tr[u] = 0;
  }
  s.live = 0;
  s.untracked = false;
  s.valid = false;
}

void load(WorkState& w, const BoundaryState& s) {
  // Distance d becomes ordinal 9 - d with 8 instructions counted, so that count - ordinal + 1 == d.
  for (uint32_t p = 0; p < kSlots; ++p) {
    w.count[p] = kMaxDistance + 1;
    w.done[p] = 1;
  }
  for (uint32_t u = 0; u < kUnits; ++u) {
    for (uint32_t p = 0; p < kSlots; ++p) w.ord[u][p] = s.dist[u][p] ? kMaxDistance + 2 - s.dist[u][p] : 0;
    w.tw[u] = s.tw[u];
    w.tr[u] = s.tr[u];
  }
  w.live = s.live;
  w.untracked = s.untracked;
}

uint32_t distance(const WorkState& w, uint32_t u, uint32_t p) {
  const uint32_t o = w.ord[u][p];
  if (o == 0 || o <= w.done[p]) return 0;
  const uint32_t d = w.count[p] - o + 1;
  return d <= kMaxDistance ? d : 0;
}

void store(BoundaryState& s, const WorkState& w) {
  for (uint32_t u = 0; u < kUnits; ++u) {
    for (uint32_t p = 0; p < kSlots; ++p) s.dist[u][p] = static_cast<uint8_t>(distance(w, u, p));
    s.tw[u] = w.tw[u] & w.live;
    s.tr[u] = w.tr[u] & w.live;
  }
  s.live = w.live;
  s.untracked = w.untracked;
  s.valid = true;
}

// The worst case of two predecessors: the nearer writer per pipe, every token of either.
bool merge(BoundaryState& into, const BoundaryState& from) {
  if (!into.valid) {
    into = from;
    return true;
  }
  bool changed = false;
  for (uint32_t u = 0; u < kUnits; ++u) {
    for (uint32_t p = 0; p < kSlots; ++p) {
      const uint8_t a = into.dist[u][p], b = from.dist[u][p];
      const uint8_t m = a == 0 ? b : (b == 0 ? a : (a < b ? a : b));
      changed |= m != a;
      into.dist[u][p] = m;
    }
    const uint32_t tw = into.tw[u] | from.tw[u], tr = into.tr[u] | from.tr[u];
    changed |= tw != into.tw[u] || tr != into.tr[u];
    into.tw[u] = tw;
    into.tr[u] = tr;
  }
  const uint32_t live = into.live | from.live;
  changed |= live != into.live || (from.untracked && !into.untracked);
  into.live = live;
  into.untracked |= from.untracked;
  return changed;
}

// --- One instruction ----------------------------------------------------------------------------------------------------------------

struct Item {
  bool token;       // a token wait (else a RegDist)
  Pipe pipe;
  uint8_t value;    // distance or token
  SbidMode mode;    // Dst or Src for a token wait
};

struct Pass {
  const DeviceTraits& device;
  Generation g;
  const ScoreboardOptions& options;
  WorkState& w;
  List<Instruction>* out;   // null while computing the fixed point

  void wait_effect(const Item& it) {
    if (it.token) {
      const uint32_t bit = 1u << it.value;
      for (uint32_t u = 0; u < kUnits; ++u) {
        w.tr[u] &= ~bit;
        if (it.mode == SbidMode::Dst) w.tw[u] &= ~bit;
      }
      if (it.mode == SbidMode::Dst) w.live &= ~bit;
      return;
    }
    const bool all = it.pipe == Pipe::All || g == Generation::Gen12;
    for (uint32_t p = 0; p < kSlots; ++p) {
      if (!all && static_cast<int>(p) != slot_of(g, it.pipe)) continue;
      if (w.count[p] + 1 > it.value) {
        const uint32_t completed = w.count[p] + 1 - it.value;
        if (completed > w.done[p]) w.done[p] = completed;
      }
    }
    if (it.value == 1 && all) w.untracked = false;   // rule 7 is met
  }

  void clear_tokens(uint32_t mask, bool writes) {
    for (uint32_t u = 0; u < kUnits; ++u) {
      w.tr[u] &= ~mask;
      if (writes) w.tw[u] &= ~mask;
    }
    if (writes) w.live &= ~mask;
  }

  [[nodiscard]] bool emit(const Instruction& inst) { return !out || out->push_back(inst); }

  [[nodiscard]] ScoreboardStatus emit_sync(const Item& it) {
    Instruction s;
    s.op = Mnemonic::Sync;
    s.exec_size = 1;
    s.no_mask = true;
    s.sync_function = static_cast<uint8_t>(enums::kSyncNop);
    s.dst = null_operand(Type::UD);
    s.src[0] = null_operand(Type::UD);
    const Swsb sw = it.token ? swsb_token(it.mode, it.value) : swsb_regdist(it.value, it.pipe);
    const Optional<uint16_t> v = encode_swsb(g, sw, SwsbClass::Ordered);
    if (!v.has_value()) [[unlikely]]
      return ScoreboardStatus::Unencodable;
    s.swsb = v.value();
    if (!emit(s)) [[unlikely]]
      return ScoreboardStatus::OutOfMemory;
    wait_effect(it);
    return ScoreboardStatus::Ok;
  }

  // Whether a RegDist on `pipe` can share the field with the token part on this instruction, and the pipe value to encode it with.
  bool combine_regdist(const Instruction& inst, SwsbClass cls, SbidMode mode, Pipe pipe, Pipe& encoded) const {
    if (g == Generation::Gen12) {
      encoded = Pipe::None;
      return cls == SwsbClass::Ordered ? mode == SbidMode::Dst : mode == SbidMode::Set;
    }
    if (g == Generation::Gen12_5) {
      encoded = Pipe::None;
      if (cls == SwsbClass::Send) return mode == SbidMode::Set && pipe == Pipe::All;
      const Pipe inferred = combined_inferred_pipe(device, inst);
      const bool mode_ok = cls == SwsbClass::Ordered ? mode == SbidMode::Dst : mode == SbidMode::Set;
      return mode_ok && inferred != Pipe::Long && pipe == inferred;
    }
    if (cls == SwsbClass::Send) {
      encoded = pipe;
      return mode == SbidMode::Set && (pipe == Pipe::All || pipe == Pipe::Float || pipe == Pipe::Int);
    }
    if (cls != SwsbClass::Ordered) return false;   // DPAS and the math-pipe DF forms: the RegDist goes on a SYNC.nop
    if (mode == SbidMode::Dst && pipe == Pipe::All) {
      encoded = Pipe::All;
      return true;
    }
    encoded = Pipe::None;
    return (mode == SbidMode::Dst || mode == SbidMode::Src) && pipe == execution_pipe(device, inst);
  }

  [[nodiscard]] ScoreboardStatus step(const Instruction& input, uint8_t token) {
    Instruction inst = input;
    const SwsbClass cls = swsb_class(device, inst);
    const bool unordered = cls != SwsbClass::Ordered;
    int own = -1;
    if (!unordered && !counts_in_no_pipe(inst.op)) own = slot_of(g, execution_pipe(device, inst));
    Access a = access_of(device, inst);
    const bool eot = is_send(inst.op) && inst.send.eot;
    if (eot && options.eot_writes_accumulator) a.write.set(kAccUnit), a.write.set(kAccUnit + 1);

    // Rule 8 (optional): no token outstanding at the end of the thread.
    if (is_send(inst.op) && inst.send.eot && options.sync_before_eot && w.live != 0) {
      Instruction s;
      s.op = Mnemonic::Sync;
      s.exec_size = 1;
      s.no_mask = true;
      s.sync_function = static_cast<uint8_t>(enums::kSyncAllwr);
      s.dst = null_operand(Type::UD);
      s.src[0] = null_operand(Type::UD);
      if (!emit(s)) [[unlikely]]
        return ScoreboardStatus::OutOfMemory;
      clear_tokens(~0u, true);
    }

    // Rules 2, 3 and 7: what this instruction waits for.
    uint8_t rd[kSlots] = {};
    uint32_t wait_dst = 0, wait_src = 0;
    auto need = [&](uint32_t u, int exclude) {
      for (uint32_t p = 0; p < kSlots; ++p) {
        if (static_cast<int>(p) == exclude) continue;
        const uint32_t d = distance(w, u, p);
        if (d && (rd[p] == 0 || d < rd[p])) rd[p] = static_cast<uint8_t>(d);
      }
    };
    for (uint32_t u = 0; u < kUnits; ++u) {
      if (a.read.test(u)) {
        need(u, -1);
        wait_dst |= w.tw[u];
      }
      if (a.write.test(u)) {
        need(u, own);   // write after write across pipes; the same in-order pipe completes in order
        wait_dst |= w.tw[u];
        wait_src |= w.tr[u];
      }
    }
    // Rule 4: the token this instruction takes must be free.
    if (unordered && (w.live >> token) & 1u) wait_dst |= 1u << token;
    wait_dst &= w.live;
    wait_src &= w.live & ~wait_dst;

    Item items[kSlots + 64];
    uint32_t count = 0;
    if (w.untracked) {
      items[count++] = Item{false, g == Generation::Gen12 ? Pipe::None : Pipe::All, 1, SbidMode::None};
    } else {
      for (uint32_t p = 0; p < kSlots; ++p)
        if (rd[p]) items[count++] = Item{false, pipe_of_slot(g, p), rd[p], SbidMode::None};
    }
    for (uint32_t t = 0; t < 32; ++t) {
      if ((wait_dst >> t) & 1u) items[count++] = Item{true, Pipe::None, static_cast<uint8_t>(t), SbidMode::Dst};
      else if ((wait_src >> t) & 1u) items[count++] = Item{true, Pipe::None, static_cast<uint8_t>(t), SbidMode::Src};
    }

    // Rule 5: one RegDist and one token in the instruction's own field, the rest on SYNC.nop before it.
    Swsb own_field;
    bool used[kSlots + 64] = {};
    int regdist = -1, tok = -1;
    for (uint32_t i = 0; i < count; ++i) {
      if (!items[i].token && regdist < 0) regdist = static_cast<int>(i);
      if (items[i].token && tok < 0) tok = static_cast<int>(i);
    }
    const bool all_on_sync = (eot && options.eot_regdist_one) || (options.masked_waits_on_sync && !inst.no_mask);
    if (all_on_sync) {
      // Every wait on a SYNC.nop before the instruction; the field keeps only its own token and, for the EOT SEND of Wa_14013672992,
      // RegDist 1 against all pipes.
      if (unordered) own_field = swsb_token(SbidMode::Set, token);
      if (eot && options.eot_regdist_one) {
        Pipe enc = Pipe::None;
        if (!combine_regdist(inst, cls, SbidMode::Set, g == Generation::Gen12 ? Pipe::None : Pipe::All, enc)) [[unlikely]]
          return ScoreboardStatus::Unencodable;
        own_field.regdist = 1;
        own_field.pipe = enc;
      }
    } else if (unordered) {
      own_field = swsb_token(SbidMode::Set, token);
      Pipe enc = Pipe::None;
      if (regdist >= 0 && combine_regdist(inst, cls, SbidMode::Set, items[regdist].pipe, enc)) {
        own_field.regdist = items[regdist].value;
        own_field.pipe = enc;
        used[regdist] = true;
      }
    } else {
      Pipe enc = Pipe::None;
      if (regdist >= 0 && tok >= 0 && combine_regdist(inst, cls, items[tok].mode, items[regdist].pipe, enc)) {
        own_field = Swsb{items[regdist].value, enc, items[tok].value, items[tok].mode, false};
        used[regdist] = used[tok] = true;
      } else if (regdist >= 0) {
        own_field = swsb_regdist(items[regdist].value, items[regdist].pipe);
        used[regdist] = true;
      } else if (tok >= 0) {
        own_field = swsb_token(items[tok].mode, items[tok].value);
        used[tok] = true;
      }
    }
    const Optional<uint16_t> field = encode_swsb(g, own_field, cls);
    if (!field.has_value()) [[unlikely]]
      return ScoreboardStatus::Unencodable;
    for (uint32_t i = 0; i < count; ++i) {
      if (used[i]) continue;
      const ScoreboardStatus s = emit_sync(items[i]);
      if (s != ScoreboardStatus::Ok) [[unlikely]]
        return s;
    }
    for (uint32_t i = 0; i < count; ++i)
      if (used[i]) wait_effect(items[i]);
    if (all_on_sync && own_field.regdist) wait_effect(Item{false, g == Generation::Gen12 ? Pipe::None : Pipe::All, 1, SbidMode::None});
    inst.swsb = field.value();
    if (!emit(inst)) [[unlikely]]
      return ScoreboardStatus::OutOfMemory;

    // What the instruction leaves behind.
    if (inst.op == Mnemonic::Sync && (inst.sync_function == enums::kSyncAllwr || inst.sync_function == enums::kSyncAllrd)) {
      const uint32_t mask = inst.src[0].file == RegFile::Immediate ? static_cast<uint32_t>(inst.src[0].imm) : ~0u;
      clear_tokens(mask, inst.sync_function == enums::kSyncAllwr);
    }
    if (own >= 0) {
      const uint32_t p = static_cast<uint32_t>(own);
      ++w.count[p];
      for (uint32_t u = 0; u < kUnits; ++u) {
        if (!a.write.test(u)) continue;
        for (uint32_t q = 0; q < kSlots; ++q) w.ord[u][q] = 0;
        w.ord[u][p] = w.count[p];
      }
    } else if (unordered) {
      const uint32_t bit = 1u << token;
      for (uint32_t u = 0; u < kUnits; ++u) {
        if (a.write.test(u)) {
          for (uint32_t q = 0; q < kSlots; ++q) w.ord[u][q] = 0;
          w.tw[u] |= bit;
        }
        if (a.read.test(u)) w.tr[u] |= bit;
      }
      w.live |= bit;
    }
    if (a.untracked) w.untracked = true;
    return ScoreboardStatus::Ok;
  }
};

}  // namespace

ScoreboardStatus assign_scoreboard(const DeviceTraits& device, ArrayView<const Instruction> code, ArrayView<const ScoreboardBlock> blocks,
                                   allocators::IAllocator& allocator, List<Instruction>& out, List<uint32_t>& new_index,
                                   const ScoreboardOptions& options) {
  const Generation g = device.generation;
  if (!has_software_scoreboard(g)) [[unlikely]]
    return ScoreboardStatus::NoScoreboard;
  if (code.size() > UINT32_MAX / 2) [[unlikely]]
    return ScoreboardStatus::BadBlocks;
  const uint32_t n = static_cast<uint32_t>(code.size());
  ScoreboardBlock whole;
  whole.count = n;
  const ArrayView<const ScoreboardBlock> bl = blocks.size() ? blocks : ArrayView<const ScoreboardBlock>(&whole, 1);
  // The blocks must cover the program in order.
  uint32_t next = 0;
  for (const ScoreboardBlock& b : bl) {
    if (b.first != next || b.count > n - next || b.successor_count > 2) [[unlikely]]
      return ScoreboardStatus::BadBlocks;
    for (uint32_t s = 0; s < b.successor_count; ++s)
      if (b.successors[s] >= bl.size()) [[unlikely]]
        return ScoreboardStatus::BadBlocks;
    next += b.count;
  }
  if (next != n) [[unlikely]]
    return ScoreboardStatus::BadBlocks;

  // Tokens round robin in program order, so a given unordered instruction always gets the same one (rule 4).
  List<uint8_t> tokens(allocator);
  if (!tokens.resize(n)) [[unlikely]]
    return ScoreboardStatus::OutOfMemory;
  uint32_t unordered = 0;
  for (uint32_t i = 0; i < n; ++i)
    if (is_unordered(device, code[i])) tokens[i] = static_cast<uint8_t>(unordered++ % sbid_count(g));

  List<BoundaryState> entry(allocator);
  List<BoundaryState> scratch(allocator);
  List<WorkState> work(allocator);
  if (!entry.resize(bl.size()) || !scratch.resize(1) || !work.resize(1)) [[unlikely]]
    return ScoreboardStatus::OutOfMemory;
  for (BoundaryState& s : entry.view()) clear(s);
  clear(scratch[0]);
  entry[0].valid = true;
  WorkState& w = work[0];
  BoundaryState& exit = scratch[0];

  // The fixed point of the block entry states (rule 9).
  Pass dry{device, g, options, w, nullptr};
  for (bool changed = true; changed;) {
    changed = false;
    for (uint32_t b = 0; b < bl.size(); ++b) {
      if (!entry[b].valid) continue;
      load(w, entry[b]);
      for (uint32_t i = bl[b].first; i < bl[b].first + bl[b].count; ++i) {
        const ScoreboardStatus s = dry.step(code[i], tokens[i]);
        if (s != ScoreboardStatus::Ok) [[unlikely]]
          return s;
      }
      store(exit, w);
      for (uint32_t k = 0; k < bl[b].successor_count; ++k) changed |= merge(entry[bl[b].successors[k]], exit);
    }
  }

  // Emission in program order.
  out.clear();
  new_index.clear();
  if (!new_index.resize(n)) [[unlikely]]
    return ScoreboardStatus::OutOfMemory;
  Pass pass{device, g, options, w, &out};
  for (uint32_t b = 0; b < bl.size(); ++b) {
    if (!entry[b].valid) clear(entry[b]);   // unreachable: nothing outstanding
    load(w, entry[b]);
    for (uint32_t i = bl[b].first; i < bl[b].first + bl[b].count; ++i) {
      new_index[i] = static_cast<uint32_t>(out.count());   // a branch to i lands on the SYNC.nops that protect it
      const ScoreboardStatus s = pass.step(code[i], tokens[i]);
      if (s != ScoreboardStatus::Ok) [[unlikely]]
        return s;
    }
  }
  return ScoreboardStatus::Ok;
}

}  // namespace hardware::intel_eu
