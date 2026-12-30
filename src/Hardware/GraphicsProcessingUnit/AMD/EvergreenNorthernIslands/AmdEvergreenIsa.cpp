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

#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenIsa.hpp"

namespace hardware::amd_evergreen::isa {

namespace {

const AluOpInfo& alu_info(AluOp op) { return kAluOps[static_cast<uint32_t>(op) < kAluOpCount ? static_cast<uint32_t>(op) : 0]; }
const CfOpInfo& cf_info(CfOp op) { return kCfOps[static_cast<uint32_t>(op)]; }

// R600R700.md 11.10: the read cycle of sources 0, 1, 2 under each bank swizzle.
constexpr uint8_t kVecCycle[6][3] = {{0, 1, 2}, {0, 2, 1}, {1, 2, 0}, {1, 0, 2}, {2, 0, 1}, {2, 1, 0}};
constexpr uint8_t kSclCycle[4][3] = {{2, 1, 0}, {1, 2, 2}, {2, 1, 2}, {2, 2, 1}};

// The GPR read ports of one group: per cycle and channel, the register read there (-1: free).
struct Ports {
  int16_t reg[3][4];
  void clear() {
    for (auto& cycle : reg)
      for (int16_t& r : cycle) r = -1;
  }
  [[nodiscard]] bool reserve(uint32_t cycle, uint32_t chan, uint32_t gpr) {
    int16_t& r = reg[cycle][chan];
    if (r >= 0 && static_cast<uint32_t>(r) != gpr) return false;
    r = static_cast<int16_t>(gpr);
    return true;
  }
};

constexpr uint32_t kEndCount = 5;   // slots x, y, z, w, t

bool valid_sel(uint8_t s, bool masked_ok) { return s <= 5 || (masked_ok && s == kSelMasked); }

}  // namespace

const char* isa_status_name(IsaStatus status) {
  static constexpr const char* kNames[] = {"ok", "bad operand", "not on this family", "slot taken", "bad group", "too many literals",
                                           "too many constant reads", "read-port conflict", "too large", "bad flow", "out of memory"};
  const uint32_t i = static_cast<uint32_t>(status);
  return i < sizeof(kNames) / sizeof(kNames[0]) ? kNames[i] : "unknown";
}

// One group as the hardware sees it: which instruction is in each slot, the resolved source selects and channels, the literals and
// the bank swizzles.
struct AmdEvergreenAssembler::Placed {
  int8_t slot[kEndCount] = {-1, -1, -1, -1, -1};
  uint16_t sel[kEndCount][3] = {};
  uint8_t chan[kEndCount][3] = {};
  uint8_t swizzle[kEndCount] = {};
  uint32_t literal[kMaxGroupLiterals] = {};
  uint32_t literal_count = 0;
  uint32_t instructions = 0;
  uint32_t slots() const { return instructions + ((literal_count + 1) & ~1u) / 2; }
};

AmdEvergreenAssembler::AmdEvergreenAssembler(allocators::IAllocator& allocator, IsaGeneration generation, bool vertex_cache,
                                             bool vertex_stage)
    : allocator_(allocator),
      generation_(generation),
      vertex_cache_(vertex_cache && generation == IsaGeneration::Evergreen),
      vertex_stage_(vertex_stage),
      cfs_(allocator),
      body_(allocator) {}

bool AmdEvergreenAssembler::use_gpr(uint32_t gpr) {
  if (gpr >= kGprCount) [[unlikely]]
    return false;
  max_gpr_ = gpr > max_gpr_ ? gpr : max_gpr_;
  any_gpr_ = true;
  return true;
}

bool AmdEvergreenAssembler::push_cf(const Cf& cf) {
  if (!cfs_.push_back(cf)) [[unlikely]] {
    fail(IsaStatus::OutOfMemory);
    return false;
  }
  return true;
}

IsaStatus AmdEvergreenAssembler::place(ArrayView<const AluInst> group, const Kcache (&sets)[2], Kcache (&out_sets)[2], Placed* p) const {
  const bool cayman = generation_ == IsaGeneration::Cayman;
  if (group.empty() || group.size() > (cayman ? 4u : 5u)) [[unlikely]]
    return IsaStatus::BadGroup;
  // --- operands and slots
  for (uint32_t i = 0; i < group.size(); ++i) {
    const AluInst& in = group[i];
    if (static_cast<uint32_t>(in.op) >= kAluOpCount) [[unlikely]]
      return IsaStatus::BadOperand;
    const AluOpInfo& info = alu_info(in.op);
    const AluSlots slots = cayman ? info.cayman : info.evergreen;
    if (slots == AluSlots::None) [[unlikely]]
      return IsaStatus::NotOnFamily;
    if ((info.flags & kAluLds) != 0) [[unlikely]]
      return IsaStatus::BadOperand;   // LDS_IDX_OP forms are not assembled (no TGSI program reaches the LDS)
    if (in.dst_gpr >= kGprCount) [[unlikely]]
      return IsaStatus::TooLarge;
    if (in.dst_chan > 3 || in.omod > 3 || in.pred_sel > 3) [[unlikely]]
      return IsaStatus::BadOperand;
    if (info.sources == 3 && (!in.write || in.omod != 0 || in.update_exec_mask || in.update_pred)) [[unlikely]]
      return IsaStatus::BadOperand;   // the three-operand form has no write mask, output modifier or predicate update
    if (in.force_swizzle != kNoForcedSwizzle && in.force_swizzle > 5) [[unlikely]]
      return IsaStatus::BadOperand;
    for (uint32_t j = 0; j < info.sources; ++j) {
      const AluSrc& s = in.src[j];
      if (s.abs && info.sources == 3) [[unlikely]]
        return IsaStatus::BadOperand;
      bool ok = true;
      switch (s.kind) {
        case AluSrc::Kind::Gpr: ok = s.index < kGprCount && s.chan <= 3; break;
        case AluSrc::Kind::Constant: ok = s.bank < 16 && s.index < 256u * 16u && s.chan <= 3; break;
        case AluSrc::Kind::Param: ok = s.index < 64 && s.chan <= 3; break;
        case AluSrc::Kind::Inline: ok = s.index >= kSqAluSrc0 && s.index <= kSqAluSrc05; break;
        case AluSrc::Kind::Literal: ok = true; break;
      }
      if (s.kind == AluSrc::Kind::Gpr && s.index >= kGprCount) [[unlikely]]
        return IsaStatus::TooLarge;
      if (!ok) [[unlikely]]
        return IsaStatus::BadOperand;
    }
    int8_t* target = nullptr;
    switch (slots) {
      case AluSlots::Any:
        if (p->slot[in.dst_chan] < 0) {
          target = &p->slot[in.dst_chan];
        } else if (!cayman && p->slot[4] < 0) {
          target = &p->slot[4];
        }
        break;
      case AluSlots::Trans:
        target = cayman ? &p->slot[in.dst_chan] : &p->slot[4];
        if (*target >= 0) target = nullptr;
        break;
      default:   // Vector, Vector4, Vector2
        if (p->slot[in.dst_chan] < 0) target = &p->slot[in.dst_chan];
        break;
    }
    if (target == nullptr) [[unlikely]]
      return IsaStatus::SlotTaken;
    *target = static_cast<int8_t>(i);
  }
  p->instructions = static_cast<uint32_t>(group.size());
  // --- the instructions that span slots
  auto at = [&](uint32_t s) -> const AluInst* { return p->slot[s] >= 0 ? &group[static_cast<uint32_t>(p->slot[s])] : nullptr; };
  auto same_sources = [](const AluInst& a, const AluInst& b, uint32_t n) {
    for (uint32_t j = 0; j < n; ++j)
      if (!a.src[j].same_value(b.src[j])) return false;
    return true;
  };
  for (uint32_t s = 0; s < 4; ++s) {
    const AluInst* in = at(s);
    if (!in) continue;
    const AluOpInfo& info = alu_info(in->op);
    const AluSlots slots = cayman ? info.cayman : info.evergreen;
    if (slots == AluSlots::Vector4) {
      for (uint32_t k = 0; k < 4; ++k) {
        const AluInst* other = at(k);
        if (!other || other->op != in->op) [[unlikely]]
          return IsaStatus::BadGroup;
        // Cayman's integer multiplies (trans-only on Evergreen): four copies with the same sources (11.10).
        if (cayman && info.evergreen == AluSlots::Trans && !same_sources(*in, *other, info.sources)) [[unlikely]]
          return IsaStatus::BadGroup;
      }
    } else if (slots == AluSlots::Vector2) {
      const uint32_t mate = s ^ 1u;
      const AluInst* other = at(mate);
      if (!other || other->op != in->op) [[unlikely]]
        return IsaStatus::BadGroup;
    } else if (cayman && slots == AluSlots::Trans) {
      // x, y and z copies (and w when that copy is there) with the same sources.
      for (uint32_t k = 0; k < 3; ++k) {
        const AluInst* other = at(k);
        if (!other || other->op != in->op || !same_sources(*in, *other, info.sources)) [[unlikely]]
          return IsaStatus::BadGroup;
      }
      const AluInst* w = at(3);
      if (w && alu_info(w->op).cayman == AluSlots::Trans && (w->op != in->op || !same_sources(*in, *w, info.sources))) [[unlikely]]
        return IsaStatus::BadGroup;
    }
  }
  // --- source selects: literals, kcache lines, parameters
  out_sets[0] = sets[0];
  out_sets[1] = sets[1];
  struct Pair {
    uint16_t sel;
    uint8_t pair;
  } pairs[2];
  uint32_t pair_count = 0;
  for (uint32_t s = 0; s < kEndCount; ++s) {
    const AluInst* in = at(s);
    if (!in) continue;
    const AluOpInfo& info = alu_info(in->op);
    for (uint32_t j = 0; j < info.sources; ++j) {
      const AluSrc& src = in->src[j];
      uint16_t sel = 0;
      uint8_t chan = src.chan;
      switch (src.kind) {
        case AluSrc::Kind::Gpr: sel = src.index; break;
        case AluSrc::Kind::Inline: sel = src.index; chan = 0; break;
        case AluSrc::Kind::Param: sel = static_cast<uint16_t>(kParamBase + src.index); break;
        case AluSrc::Kind::Literal: {
          uint32_t k = 0;
          while (k < p->literal_count && p->literal[k] != src.bits) ++k;
          if (k == p->literal_count) {
            if (p->literal_count == kMaxGroupLiterals) return IsaStatus::TooManyLiterals;
            p->literal[p->literal_count++] = src.bits;
          }
          sel = kSqAluSrcLiteral;
          chan = static_cast<uint8_t>(k);
          break;
        }
        case AluSrc::Kind::Constant: {
          const uint32_t line = src.index / 16u;
          int32_t set = -1;
          for (uint32_t k = 0; k < 2 && set < 0; ++k) {
            Kcache& c = out_sets[k];
            if (c.mode == 0 || c.bank != src.bank) continue;
            if (line == c.line || (c.mode == 2 && line == c.line + 1u)) {
              set = static_cast<int32_t>(k);
            } else if (c.mode == 1 && line == c.line + 1u) {
              c.mode = 2;   // the line after: lock two (the selects already given stay valid)
              set = static_cast<int32_t>(k);
            }
          }
          for (uint32_t k = 0; k < 2 && set < 0; ++k) {
            if (out_sets[k].mode != 0) continue;
            out_sets[k] = {1, src.bank, static_cast<uint8_t>(line)};
            set = static_cast<int32_t>(k);
          }
          if (set < 0) return IsaStatus::ConstantReads;
          sel = static_cast<uint16_t>(128u + 32u * static_cast<uint32_t>(set) + (src.index - 16u * out_sets[set].line));
          // 11.10 / R600R700.md: at most two distinct (constant, channel pair) reads per group.
          const uint8_t pair = static_cast<uint8_t>(src.chan >> 1);
          uint32_t k = 0;
          while (k < pair_count && !(pairs[k].sel == sel && pairs[k].pair == pair)) ++k;
          if (k == pair_count) {
            if (pair_count == 2) return IsaStatus::ConstantReads;
            pairs[pair_count++] = {sel, pair};
          }
          break;
        }
      }
      p->sel[s][j] = sel;
      p->chan[s][j] = chan;
    }
  }
  // --- bank swizzles: a depth-first search over the slots in use
  struct Search {
    const Placed* p;
    const ArrayView<const AluInst>* group;
    uint8_t chosen[kEndCount];
    bool run(uint32_t s, const Ports& ports) {
      while (s < kEndCount && p->slot[s] < 0) ++s;
      if (s == kEndCount) return true;
      const AluInst& in = (*group)[static_cast<uint32_t>(p->slot[s])];
      const AluOpInfo& info = alu_info(in.op);
      const bool trans = s == 4;
      uint32_t constants = 0;
      if (trans) {
        for (uint32_t j = 0; j < info.sources; ++j) constants += in.src[j].kind != AluSrc::Kind::Gpr;
        if (constants > 2) return false;
      }
      const uint32_t options = trans ? 4u : 6u;
      for (uint32_t swz = 0; swz < options; ++swz) {
        if (in.force_swizzle != kNoForcedSwizzle && swz != in.force_swizzle) continue;
        Ports next = ports;
        bool ok = true;
        for (uint32_t j = 0; j < info.sources && ok; ++j) {
          if (in.src[j].kind != AluSrc::Kind::Gpr) continue;
          const uint32_t cycle = trans ? kSclCycle[swz][j] : kVecCycle[swz][j];
          ok = !(trans && cycle < constants) && next.reserve(cycle, in.src[j].chan, in.src[j].index);
        }
        if (!ok) continue;
        chosen[s] = static_cast<uint8_t>(swz);
        if (run(s + 1, next)) return true;
      }
      return false;
    }
  } search{p, &group, {}};
  Ports ports;
  ports.clear();
  if (!search.run(0, ports)) return IsaStatus::ReadPorts;
  for (uint32_t s = 0; s < kEndCount; ++s) p->swizzle[s] = search.chosen[s];
  return IsaStatus::Ok;
}

IsaStatus AmdEvergreenAssembler::group_into(CfKind kind, ArrayView<const AluInst> group, bool new_clause) {
  if (status_ != IsaStatus::Ok) [[unlikely]]
    return status_;
  Placed placed;
  Kcache sets[2];
  IsaStatus st = IsaStatus::ConstantReads;
  const bool cont = !new_clause && kind == CfKind::Alu && open_ >= 0 && cfs_[static_cast<uint64_t>(open_)].kind == CfKind::Alu;
  if (cont) {
    const Cf& cf = cfs_[static_cast<uint64_t>(open_)];
    st = place(group, cf.kcache, sets, &placed);
    if (st == IsaStatus::Ok && cf.count + placed.slots() > kMaxClauseSlots) st = IsaStatus::ConstantReads;   // full: a new clause
    if (st != IsaStatus::Ok && st != IsaStatus::ConstantReads) return st;
  }
  bool opened = false;
  if (st != IsaStatus::Ok) {
    placed = Placed{};
    const Kcache fresh[2] = {};
    st = place(group, fresh, sets, &placed);
    if (st != IsaStatus::Ok) return st;
    opened = true;
  }
  // Commit.
  for (const AluInst& in : group) {
    bool ok = use_gpr(in.dst_gpr);
    const AluOpInfo& info = alu_info(in.op);
    for (uint32_t j = 0; j < info.sources; ++j)
      if (in.src[j].kind == AluSrc::Kind::Gpr) ok &= use_gpr(in.src[j].index);
    if (!ok) [[unlikely]]
      return fail(IsaStatus::TooLarge), status_;
  }
  if (opened) {
    close_clause();
    Cf cf;
    cf.kind = kind;
    cf.body = static_cast<uint32_t>(body_.count());
    if (!push_cf(cf)) [[unlikely]]
      return status_;
    open_ = static_cast<int32_t>(cfs_.count() - 1);
  }
  Cf& cf = cfs_[static_cast<uint64_t>(open_)];
  cf.kcache[0] = sets[0];
  cf.kcache[1] = sets[1];
  int32_t last = -1;
  for (uint32_t s = 0; s < kEndCount; ++s)
    if (placed.slot[s] >= 0) last = static_cast<int32_t>(s);
  for (uint32_t s = 0; s < kEndCount; ++s) {
    if (placed.slot[s] < 0) continue;
    const AluInst& in = group[static_cast<uint32_t>(placed.slot[s])];
    const AluOpInfo& info = alu_info(in.op);
    uint32_t w0 = kAluWord0Src0Sel.place(placed.sel[s][0]) | kAluWord0Src0Chan.place(placed.chan[s][0]) |
                  kAluWord0Src0Neg.place(info.sources > 0 && in.src[0].neg) | kAluWord0Src1Sel.place(placed.sel[s][1]) |
                  kAluWord0Src1Chan.place(placed.chan[s][1]) | kAluWord0Src1Neg.place(info.sources > 1 && in.src[1].neg) |
                  kAluWord0PredSel.place(in.pred_sel) | kAluWord0Last.place(static_cast<int32_t>(s) == last);
    uint32_t w1 = kAluWord1BankSwizzle.place(placed.swizzle[s]) | kAluWord1DstGpr.place(in.dst_gpr) |
                  kAluWord1DstChan.place(in.dst_chan) | kAluWord1Clamp.place(in.clamp);
    if (info.sources == 3) {
      w1 |= kAluWord1Op3Src2Sel.place(placed.sel[s][2]) | kAluWord1Op3Src2Chan.place(placed.chan[s][2]) |
            kAluWord1Op3Src2Neg.place(in.src[2].neg) | kAluWord1Op3AluInst.place(info.opcode);
    } else {
      w1 |= kAluWord1Op2Src0Abs.place(info.sources > 0 && in.src[0].abs) | kAluWord1Op2Src1Abs.place(info.sources > 1 && in.src[1].abs) |
            kAluWord1Op2UpdateExecuteMask.place(in.update_exec_mask) | kAluWord1Op2UpdatePred.place(in.update_pred) |
            kAluWord1Op2WriteMask.place(in.write) | kAluWord1Op2Omod.place(in.omod) | kAluWord1Op2AluInst.place(info.opcode);
    }
    if (!body_.push_back(w0) || !body_.push_back(w1)) [[unlikely]]
      return fail(IsaStatus::OutOfMemory), status_;
  }
  const uint32_t literal_words = (placed.literal_count + 1) & ~1u;
  for (uint32_t k = 0; k < literal_words; ++k)
    if (!body_.push_back(k < placed.literal_count ? placed.literal[k] : 0)) [[unlikely]]
      return fail(IsaStatus::OutOfMemory), status_;
  cf.count += placed.slots();
  cf.words += 2 * placed.instructions + literal_words;
  if (kind != CfKind::Alu) close_clause();
  return IsaStatus::Ok;
}

IsaStatus AmdEvergreenAssembler::alu(ArrayView<const AluInst> group) { return group_into(CfKind::Alu, group, false); }

IsaStatus AmdEvergreenAssembler::fetch_clause(CfKind kind, uint32_t src_gpr, uint32_t dst_gpr, Cf** out) {
  if (status_ != IsaStatus::Ok) [[unlikely]]
    return status_;
  if (!use_gpr(src_gpr) || !use_gpr(dst_gpr)) [[unlikely]]
    return fail(IsaStatus::TooLarge), status_;
  bool cont = open_ >= 0 && cfs_[static_cast<uint64_t>(open_)].kind == kind && cfs_[static_cast<uint64_t>(open_)].count < kMaxFetchClause;
  // 11.10: results become visible at the end of the clause, so a read of a register the clause writes starts a new one.
  if (cont && (fetch_written_[src_gpr / 32] >> (src_gpr % 32) & 1u) != 0) cont = false;
  if (!cont) {
    close_clause();
    Cf cf;
    cf.kind = kind;
    cf.body = static_cast<uint32_t>(body_.count());
    if (!push_cf(cf)) [[unlikely]]
      return status_;
    open_ = static_cast<int32_t>(cfs_.count() - 1);
    for (uint32_t& w : fetch_written_) w = 0;
  }
  fetch_written_[dst_gpr / 32] |= 1u << (dst_gpr % 32);
  *out = &cfs_[static_cast<uint64_t>(open_)];
  return IsaStatus::Ok;
}

IsaStatus AmdEvergreenAssembler::tex(const TexInst& in) {
  if (status_ != IsaStatus::Ok) [[unlikely]]
    return status_;
  if (static_cast<uint32_t>(in.op) >= kFetchOpCount) [[unlikely]]
    return fail(IsaStatus::BadOperand), status_;
  const FetchOpInfo& info = kFetchOps[static_cast<uint32_t>(in.op)];
  if ((info.flags & (kFetchVtx | kFetchGds | kFetchMem)) != 0) [[unlikely]]
    return fail(IsaStatus::BadOperand), status_;
  const int32_t value = generation_ == IsaGeneration::Cayman ? info.cayman : info.evergreen;
  if (value < 0) [[unlikely]]
    return fail(IsaStatus::NotOnFamily), status_;
  bool ok = in.sampler < 32 && in.lod_bias >= -64 && in.lod_bias <= 63;
  for (uint32_t c = 0; c < 4; ++c) ok &= valid_sel(in.src_sel[c], false) && valid_sel(in.dst_sel[c], true);
  for (const int8_t o : in.offset) ok &= o >= -16 && o <= 15;
  if (!ok) [[unlikely]]
    return fail(IsaStatus::BadOperand), status_;
  Cf* cf = nullptr;
  if (const IsaStatus st = fetch_clause(CfKind::Tex, in.src_gpr, in.dst_gpr, &cf); st != IsaStatus::Ok) [[unlikely]]
    return st;
  const uint32_t v = static_cast<uint32_t>(value);
  const uint32_t w0 = kTexWord0TexInst.place(v & 0x1F) | kTexWord0InstMod.place((v >> 8) & 3) | kTexWord0ResourceId.place(in.resource) |
                      kTexWord0SrcGpr.place(in.src_gpr);
  const uint32_t w1 = kTexWord1DstGpr.place(in.dst_gpr) | kTexWord1DstSelX.place(in.dst_sel[0]) | kTexWord1DstSelY.place(in.dst_sel[1]) |
                      kTexWord1DstSelZ.place(in.dst_sel[2]) | kTexWord1DstSelW.place(in.dst_sel[3]) |
                      kTexWord1LodBias.place(static_cast<uint32_t>(static_cast<int32_t>(in.lod_bias))) |
                      kTexWord1CoordTypeX.place(in.normalized[0]) | kTexWord1CoordTypeY.place(in.normalized[1]) |
                      kTexWord1CoordTypeZ.place(in.normalized[2]) | kTexWord1CoordTypeW.place(in.normalized[3]);
  const uint32_t w2 = kTexWord2OffsetX.place(static_cast<uint32_t>(static_cast<int32_t>(in.offset[0]))) |
                      kTexWord2OffsetY.place(static_cast<uint32_t>(static_cast<int32_t>(in.offset[1]))) |
                      kTexWord2OffsetZ.place(static_cast<uint32_t>(static_cast<int32_t>(in.offset[2]))) |
                      kTexWord2SamplerId.place(in.sampler) | kTexWord2SrcSelX.place(in.src_sel[0]) | kTexWord2SrcSelY.place(in.src_sel[1]) |
                      kTexWord2SrcSelZ.place(in.src_sel[2]) | kTexWord2SrcSelW.place(in.src_sel[3]);
  if (!body_.push_back(w0) || !body_.push_back(w1) || !body_.push_back(w2) || !body_.push_back(0)) [[unlikely]]
    return fail(IsaStatus::OutOfMemory), status_;
  cf->count += 1;
  cf->words += 4;
  return IsaStatus::Ok;
}

IsaStatus AmdEvergreenAssembler::vtx(const VtxInst& in) {
  if (status_ != IsaStatus::Ok) [[unlikely]]
    return status_;
  const bool cayman = generation_ == IsaGeneration::Cayman;
  bool ok = in.fetch_type < 3 && in.src_chan < 4 && in.data_format < 64 && in.num_format < 4 && in.endian_swap < 4 &&
            (cayman || (in.mega_fetch_bytes >= 1 && in.mega_fetch_bytes <= 64));
  for (const uint8_t s : in.dst_sel) ok &= valid_sel(s, true);
  if (!ok) [[unlikely]]
    return fail(IsaStatus::BadOperand), status_;
  Cf* cf = nullptr;
  if (const IsaStatus st = fetch_clause(vertex_cache_ ? CfKind::Vtx : CfKind::Tex, in.src_gpr, in.dst_gpr, &cf); st != IsaStatus::Ok)
    [[unlikely]]
    return st;
  const uint32_t value = static_cast<uint32_t>(kFetchOps[static_cast<uint32_t>(FetchOp::Vfetch)].evergreen);
  uint32_t w0 = kVtxWord0VtxInst.place(value) | kVtxWord0FetchType.place(in.fetch_type) | kVtxWord0BufferId.place(in.buffer) |
                kVtxWord0SrcGpr.place(in.src_gpr) | kVtxWord0SrcSelX.place(in.src_chan);
  const uint32_t w1 = kVtxWord1GprDstGpr.place(in.dst_gpr) | kVtxWord1DstSelX.place(in.dst_sel[0]) | kVtxWord1DstSelY.place(in.dst_sel[1]) |
                      kVtxWord1DstSelZ.place(in.dst_sel[2]) | kVtxWord1DstSelW.place(in.dst_sel[3]) |
                      kVtxWord1UseConstFields.place(in.use_const_fields) | kVtxWord1DataFormat.place(in.data_format) |
                      kVtxWord1NumFormatAll.place(in.num_format) | kVtxWord1FormatCompAll.place(in.format_signed) |
                      kVtxWord1SrfModeAll.place(in.srf_mode);
  uint32_t w2 = kVtxWord2Offset.place(in.offset) | kVtxWord2EndianSwap.place(in.endian_swap);
  if (!cayman) {   // 11.10: Cayman drops the mega-fetch fields
    w0 |= kVtxWord0MegaFetchCount.place(in.mega_fetch_bytes - 1u);
    w2 |= kVtxWord2MegaFetch.place(1);
  }
  if (!body_.push_back(w0) || !body_.push_back(w1) || !body_.push_back(w2) || !body_.push_back(0)) [[unlikely]]
    return fail(IsaStatus::OutOfMemory), status_;
  cf->count += 1;
  cf->words += 4;
  return IsaStatus::Ok;
}

IsaStatus AmdEvergreenAssembler::if_begin(const AluInst& predicate) {
  if (status_ != IsaStatus::Ok) [[unlikely]]
    return status_;
  if ((alu_info(predicate.op).flags & kAluPred) == 0 || !predicate.update_exec_mask || !predicate.update_pred) [[unlikely]]
    return fail(IsaStatus::BadOperand), status_;
  if (depth_ == kMaxFlowDepth) [[unlikely]]
    return fail(IsaStatus::TooLarge), status_;
  close_clause();
  const AluInst group[1] = {predicate};
  if (const IsaStatus st = group_into(CfKind::AluPushBefore, ArrayView<const AluInst>(group, 1), true); st != IsaStatus::Ok) [[unlikely]]
    return fail(st), status_;
  Cf jump;
  jump.kind = CfKind::Jump;
  if (!push_cf(jump)) [[unlikely]]
    return status_;
  flow_[depth_] = {static_cast<uint32_t>(cfs_.count() - 1), 0, false};
  ++depth_;
  // R600R700.md 11.10 with the Evergreen and Cayman additions: elements = open pushes, +1 for a non-WQM push on the Evergreen path,
  // +2 more on Cayman (a stack operation on an empty stack).
  const uint32_t elements = depth_ + (generation_ == IsaGeneration::Cayman ? 3u : 1u);
  max_elements_ = elements > max_elements_ ? elements : max_elements_;
  return IsaStatus::Ok;
}

IsaStatus AmdEvergreenAssembler::if_else() {
  if (status_ != IsaStatus::Ok) [[unlikely]]
    return status_;
  if (depth_ == 0 || flow_[depth_ - 1].has_else) [[unlikely]]
    return fail(IsaStatus::BadFlow), status_;
  close_clause();
  Cf cf;
  cf.kind = CfKind::Else;
  cf.pop_count = 1;
  if (!push_cf(cf)) [[unlikely]]
    return status_;
  Flow& f = flow_[depth_ - 1];
  f.else_cf = static_cast<uint32_t>(cfs_.count() - 1);
  f.has_else = true;
  cfs_[f.jump].target = f.else_cf;   // the JUMP lands on the ELSE, which flips the mask
  return IsaStatus::Ok;
}

IsaStatus AmdEvergreenAssembler::if_end() {
  if (status_ != IsaStatus::Ok) [[unlikely]]
    return status_;
  if (depth_ == 0) [[unlikely]]
    return fail(IsaStatus::BadFlow), status_;
  close_clause();
  Cf cf;
  cf.kind = CfKind::Pop;
  cf.pop_count = 1;
  if (!push_cf(cf)) [[unlikely]]
    return status_;
  const uint32_t after = static_cast<uint32_t>(cfs_.count());   // the instruction after the POP
  const Flow& f = flow_[depth_ - 1];
  if (f.has_else) {
    cfs_[f.else_cf].target = after;
  } else {
    cfs_[f.jump].target = after;
    cfs_[f.jump].pop_count = 1;
  }
  --depth_;
  return IsaStatus::Ok;
}

IsaStatus AmdEvergreenAssembler::exp(ExportType type, uint32_t array_base, uint32_t gpr, const uint8_t sel[4]) {
  if (status_ != IsaStatus::Ok) [[unlikely]]
    return status_;
  if (depth_ != 0) [[unlikely]]
    return fail(IsaStatus::BadFlow), status_;
  bool ok = array_base < 8192 && static_cast<uint32_t>(type) <= 2;
  for (uint32_t c = 0; c < 4; ++c) ok &= valid_sel(sel[c], true);
  if (!ok) [[unlikely]]
    return fail(IsaStatus::BadOperand), status_;
  if (!use_gpr(gpr)) [[unlikely]]
    return fail(IsaStatus::TooLarge), status_;
  close_clause();
  Cf cf;
  cf.kind = CfKind::Export;
  cf.type = type;
  cf.array_base = static_cast<uint16_t>(array_base);
  cf.gpr = static_cast<uint8_t>(gpr);
  for (uint32_t c = 0; c < 4; ++c) cf.sel[c] = sel[c];
  (void)push_cf(cf);
  return status_;
}

IsaStatus AmdEvergreenAssembler::finish(ByteBuffer& code, IsaProgramInfo* info) {
  if (status_ != IsaStatus::Ok) [[unlikely]]
    return status_;
  if (depth_ != 0) [[unlikely]]
    return fail(IsaStatus::BadFlow), status_;
  close_clause();
  const bool cayman = generation_ == IsaGeneration::Cayman;
  // The last export of each type is EXPORT_DONE.
  int64_t last[3] = {-1, -1, -1};
  for (uint64_t i = 0; i < cfs_.count(); ++i)
    if (cfs_[i].kind == CfKind::Export) last[static_cast<uint32_t>(cfs_[i].type)] = static_cast<int64_t>(i);
  for (const int64_t i : last)
    if (i >= 0) cfs_[static_cast<uint64_t>(i)].done = true;
  // The end of the program.
  if (cayman) {
    Cf end;
    end.kind = CfKind::CfEnd;
    if (!push_cf(end)) [[unlikely]]
      return status_;
  } else {
    const uint64_t n = cfs_.count();
    if (n == 0 || cfs_[n - 1].kind == CfKind::Alu || cfs_[n - 1].kind == CfKind::AluPushBefore) {
      Cf nop;
      nop.kind = CfKind::Nop;
      if (!push_cf(nop)) [[unlikely]]
        return status_;
    }
    cfs_[cfs_.count() - 1].end = true;
  }
  // Layout: the CF list, then the clauses (fetch clauses on 4-word boundaries).
  const uint64_t ncf = cfs_.count();
  List<uint32_t> addr(allocator_);
  if (!addr.resize(ncf)) [[unlikely]]
    return fail(IsaStatus::OutOfMemory), status_;
  uint64_t word = 2 * ncf;
  for (uint64_t i = 0; i < ncf; ++i) {
    const Cf& cf = cfs_[i];
    if (cf.kind != CfKind::Alu && cf.kind != CfKind::AluPushBefore && cf.kind != CfKind::Tex && cf.kind != CfKind::Vtx) continue;
    if (cf.kind == CfKind::Tex || cf.kind == CfKind::Vtx) word = (word + 3) & ~uint64_t{3};
    addr[i] = static_cast<uint32_t>(word / 2);
    word += cf.words;
  }
  if (word / 2 >= (uint64_t{1} << 22)) [[unlikely]]
    return fail(IsaStatus::TooLarge), status_;
  const uint64_t start = code.size();
  auto put = [&](uint32_t w) {
    if (!code.put32(w)) [[unlikely]]
      fail(IsaStatus::OutOfMemory);
  };
  auto cf_inst = [&](CfOp op) { return static_cast<uint32_t>(cayman ? cf_info(op).cayman : cf_info(op).evergreen); };
  for (uint64_t i = 0; i < ncf; ++i) {
    const Cf& cf = cfs_[i];
    uint32_t w0 = 0, w1 = 0;
    switch (cf.kind) {
      case CfKind::Alu:
      case CfKind::AluPushBefore:
        w0 = kCfAluWord0Addr.place(addr[i]) | kCfAluWord0KcacheBank0.place(cf.kcache[0].bank) |
             kCfAluWord0KcacheBank1.place(cf.kcache[1].bank) | kCfAluWord0KcacheMode0.place(cf.kcache[0].mode);
        w1 = kCfAluWord1KcacheMode1.place(cf.kcache[1].mode) | kCfAluWord1KcacheAddr0.place(cf.kcache[0].line) |
             kCfAluWord1KcacheAddr1.place(cf.kcache[1].line) | kCfAluWord1Count.place(cf.count - 1) |
             kCfAluWord1CfInst.place(cf_inst(cf.kind == CfKind::Alu ? CfOp::Alu : CfOp::AluPushBefore)) | kCfAluWord1Barrier.place(1);
        break;
      case CfKind::Tex:
      case CfKind::Vtx:
        w0 = kCfWord0Addr.place(addr[i]);
        w1 = kCfWord1Count.place(cf.count - 1) | kCfWord1CfInst.place(cf_inst(cf.kind == CfKind::Tex ? CfOp::Tex : CfOp::Vtx)) |
             kCfWord1EndOfProgram.place(cf.end) | kCfWord1Barrier.place(1);
        break;
      case CfKind::Export:
        w0 = kCfAllocExportWord0ArrayBase.place(cf.array_base) | kCfAllocExportWord0Type.place(static_cast<uint32_t>(cf.type)) |
             kCfAllocExportWord0RwGpr.place(cf.gpr) | kCfAllocExportWord0ElemSize.place(3);
        w1 = kCfAllocExportWord1SwizSelX.place(cf.sel[0]) | kCfAllocExportWord1SwizSelY.place(cf.sel[1]) |
             kCfAllocExportWord1SwizSelZ.place(cf.sel[2]) | kCfAllocExportWord1SwizSelW.place(cf.sel[3]) |
             kCfAllocExportWord1EndOfProgram.place(cf.end) | kCfAllocExportWord1CfInst.place(cf_inst(cf.done ? CfOp::ExportDone : CfOp::Export)) |
             kCfAllocExportWord1Barrier.place(1);
        break;
      case CfKind::Jump:
      case CfKind::Else:
      case CfKind::Pop:
      case CfKind::Nop:
      case CfKind::CfEnd: {
        const CfOp op = cf.kind == CfKind::Jump ? CfOp::Jump
                        : cf.kind == CfKind::Else ? CfOp::Else
                        : cf.kind == CfKind::Pop  ? CfOp::Pop
                        : cf.kind == CfKind::Nop  ? CfOp::Nop
                                                  : CfOp::CfEnd;
        w0 = kCfWord0Addr.place(cf.target);
        w1 = kCfWord1PopCount.place(cf.pop_count) | kCfWord1Cond.place(kSqCfCondActive) | kCfWord1CfInst.place(cf_inst(op)) |
             kCfWord1EndOfProgram.place(cf.end) | kCfWord1Barrier.place(1);
        break;
      }
    }
    put(w0);
    put(w1);
  }
  uint64_t at = 2 * ncf;
  for (uint64_t i = 0; i < ncf; ++i) {
    const Cf& cf = cfs_[i];
    if (cf.kind != CfKind::Alu && cf.kind != CfKind::AluPushBefore && cf.kind != CfKind::Tex && cf.kind != CfKind::Vtx) continue;
    for (; at < uint64_t{addr[i]} * 2; ++at) put(0);
    for (uint32_t k = 0; k < cf.words; ++k) put(body_[cf.body + k]);
    at += cf.words;
  }
  if (status_ != IsaStatus::Ok) [[unlikely]]
    return status_;
  if (info) {
    info->num_gprs = any_gpr_ ? max_gpr_ + 1 : 1;
    uint32_t stack = (max_elements_ + 3) / 4;
    if (stack == 0 && vertex_stage_) stack = 1;
    info->stack_size = stack;
    info->cf_count = static_cast<uint32_t>(ncf);
    info->code_words = static_cast<uint32_t>((code.size() - start) / 4);
  }
  return IsaStatus::Ok;
}

}  // namespace hardware::amd_evergreen::isa
