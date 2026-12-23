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

#include "Hardware/GraphicsProcessingUnit/AMD/GcnIsa/AmdIsaSchedule.hpp"

#include "Hardware/GraphicsProcessingUnit/AMD/GcnIsa/AmdIsaDecoder.hpp"

namespace hardware::amd_isa {

namespace {

using namespace sched_flag;

constexpr bool between(const IsaTarget& t, GfxLevel first, GfxLevel last) {
  return at_least(t, first) && static_cast<uint8_t>(t.level) <= static_cast<uint8_t>(last);
}
constexpr bool gfx10_family(const IsaTarget& t) { return t.level == GfxLevel::Gfx10 || t.level == GfxLevel::Gfx10_3; }
constexpr bool gfx11_family(const IsaTarget& t) { return between(t, GfxLevel::Gfx11, GfxLevel::Gfx11_7); }

constexpr bool overlaps(const RegRange& a, const RegRange& b) {
  return a.count != 0 && b.count != 0 && a.file == b.file && a.first < b.first + b.count && b.first < a.first + a.count;
}
constexpr RegRange sgprs(uint16_t first, uint8_t count) { return RegRange{first, count, RegFile::Sgpr, RegRole::Plain}; }

constexpr bool valu_like(InstrClass c) {
  return c == InstrClass::Valu || c == InstrClass::Vintrp || c == InstrClass::Vinterp || c == InstrClass::Wmma || c == InstrClass::Mfma;
}
constexpr bool vmem_like(InstrClass c) {
  return c == InstrClass::Vmem || c == InstrClass::Flat || c == InstrClass::Global || c == InstrClass::Scratch;
}
constexpr bool memory_like(InstrClass c) { return vmem_like(c) || c == InstrClass::Ds || c == InstrClass::Export; }
// Vector instructions read EXEC implicitly.
constexpr bool reads_exec_implicitly(InstrClass c) {
  return vmem_like(c) || c == InstrClass::Ds || c == InstrClass::Export || c == InstrClass::Ldsdir;
}
constexpr bool is_branch(const SchedInstr& in) { return (in.flags & (kCondBranch | kJump)) != 0; }
constexpr bool falls_through(const SchedInstr& in) { return (in.flags & (kJump | kIndirect | kEndpgm)) == 0; }

uint16_t file_limit(RegFile file) {
  return file == RegFile::Sgpr ? sched_reg::kScalarCount : file == RegFile::Vgpr ? sched_reg::kVectorCount : uint16_t{256};
}

bool ranges_valid(ArrayView<const RegRange> ranges) {
  for (const RegRange& r : ranges) {
    if (r.count == 0 || uint32_t{r.first} + r.count > file_limit(r.file)) [[unlikely]] return false;
  }
  return true;
}

ArrayView<const RegRange> defs_of(const SchedInstr& in) { return ArrayView<const RegRange>(in.defs, in.def_count); }
ArrayView<const RegRange> uses_of(const SchedInstr& in) { return ArrayView<const RegRange>(in.uses, in.use_count); }

bool any_overlap(ArrayView<const RegRange> list, const RegRange& r) {
  for (const RegRange& x : list) {
    if (overlaps(x, r)) return true;
  }
  return false;
}

// Whether the level has the instruction class (and its counters).
bool class_on_target(const IsaTarget& t, const SchedInstr& in) {
  switch (in.cls) {
    case InstrClass::Mfma: return t.cdna != Cdna::None;
    case InstrClass::Ldsdir: return at_least(t, GfxLevel::Gfx11) && t.level != GfxLevel::Gfx12_5;
    case InstrClass::Vinterp: return at_least(t, GfxLevel::Gfx11) && t.level != GfxLevel::Gfx12_5;
    case InstrClass::Wmma: return at_least(t, GfxLevel::Gfx11);
    case InstrClass::Vintrp: return below(t, GfxLevel::Gfx11);
    case InstrClass::Export: return t.level != GfxLevel::Gfx12_5;
    case InstrClass::Flat: return at_least(t, GfxLevel::Gfx7);
    case InstrClass::Global:
    case InstrClass::Scratch: return at_least(t, GfxLevel::Gfx9);
    case InstrClass::Ds: return (in.flags & kGds) == 0 || below(t, GfxLevel::Gfx12);
    case InstrClass::Vmem:
      // GFX12.5 has no image or BVH instructions (5.9.8).
      return t.level != GfxLevel::Gfx12_5 || (in.flags & (kSample | kBvh)) == 0;
    default: return true;
  }
}

SchedStatus validate(const IsaTarget& t, ArrayView<const SchedInstr> code) {
  const uint64_t n = code.size();
  for (const SchedInstr& in : code) {
    if (in.def_count > 4 || in.use_count > 6) [[unlikely]] return SchedStatus::BadInstruction;
    if (!ranges_valid(defs_of(in)) || !ranges_valid(uses_of(in))) [[unlikely]] return SchedStatus::BadInstruction;
    if (is_branch(in) && in.branch_target >= n) [[unlikely]] return SchedStatus::BadInstruction;
    if (!class_on_target(t, in)) [[unlikely]] return SchedStatus::NotOnTarget;
  }
  return SchedStatus::Ok;
}

// Marks the instructions some branch goes to (and the entries).
[[nodiscard]] bool mark_targets(ArrayView<const SchedInstr> code, List<uint8_t>& is_target) {
  if (!is_target.resize(code.size())) [[unlikely]] return false;
  is_target.view().fill(0);
  for (uint64_t i = 0; i < code.size(); ++i) {
    const SchedInstr& in = code[i];
    if (is_branch(in)) is_target[in.branch_target] = 1;
    if ((in.flags & kEntry) != 0) is_target[i] = 1;
  }
  return true;
}

// ================================================================ the wait-counter tracker

enum Counter : uint8_t { kCntVm, kCntVs, kCntExp, kCntLgkm, kCntDs, kCntKm, kCntSample, kCntBvh, kCntX, kCounterCount };
enum Event : uint8_t { kEvLoad, kEvSample, kEvBvh, kEvStore, kEvFlat, kEvSmem, kEvLds, kEvGds, kEvMsg, kEvExport, kEvLdsdir, kEvStoreData,
                       kEventCount };

struct Pending {
  RegRange regs;
  uint8_t counter;
  uint8_t event;
  bool war;        // a read of the register that is still in flight (store or export data): only a write must wait
  uint32_t seq;
};

class WaitTracker {
 public:
  WaitTracker(allocators::IAllocator& allocator, const IsaTarget& target) : pending_(allocator), t_(target) {
    const bool gfx12 = at_least(t_, GfxLevel::Gfx12);
    const WaitcntMax m = waitcnt_max(t_);
    max_[kCntVm] = gfx12 ? 63 : m.vm;
    max_[kCntVs] = 63;
    max_[kCntExp] = 7;
    max_[kCntLgkm] = gfx12 ? 0 : m.lgkm;
    max_[kCntDs] = 63;
    max_[kCntKm] = 31;
    max_[kCntSample] = 63;
    max_[kCntBvh] = 7;
    max_[kCntX] = 63;
  }

  [[nodiscard]] bool step(const SchedInstr& in, bool block_start, WaitCounts* out) {
    uint8_t need[kCounterCount];
    for (uint8_t& v : need) v = kNoWait;
    // Results read, and registers about to be written while a load into them or a read of them is in flight.
    for (const Pending& p : pending_) {
      bool hit = false;
      if (!p.war) hit = any_overlap(uses_of(in), p.regs);
      hit = hit || any_overlap(defs_of(in), p.regs);
      if (hit) lower(need, p.counter, count_for(p.counter, p.event, p.seq));
    }
    // LDS written by a load-to-LDS is read by DS (and FLAT, which may reach LDS) only after the load has finished.
    if ((in.cls == InstrClass::Ds || in.cls == InstrClass::Flat) && lds_dma_seq_ > completed_[kCntVm]) {
      lower(need, kCntVm, count_for(kCntVm, kEvLoad, lds_dma_seq_));
    }
    // GFX12.5: flat and global atomics start with xcnt = 0 (5.9.8).
    if (t_.level == GfxLevel::Gfx12_5 && (in.flags & kAtomic) != 0 && (in.cls == InstrClass::Flat || in.cls == InstrClass::Global) &&
        issued_[kCntX] > completed_[kCntX]) {
      need[kCntX] = 0;
    }
    // Control flow: drain everything at block boundaries.
    if (block_start || is_branch(in) || (in.flags & kIndirect) != 0) {
      for (uint32_t c = 0; c < kCounterCount; ++c) {
        if (issued_[c] > completed_[c]) need[c] = 0;
      }
    }
    apply(need);
    *out = to_counts(need);

    // An explicit wait in the program.
    if (in.cls == InstrClass::Wait) {
      uint8_t w[kCounterCount];
      from_counts(in.wait, w);
      apply(w);
    }
    if ((in.flags & kSetVgprMsb) != 0 && t_.level == GfxLevel::Gfx12_5) completed_[kCntX] = issued_[kCntX];   // implicit xcnt 0 (5.9.5)
    return issue(in);
  }

 private:
  void lower(uint8_t* need, uint8_t counter, uint8_t value) {
    if (value < need[counter]) need[counter] = value;
  }

  // The count that guarantees event `seq` of `event` on `counter` has completed.
  uint8_t count_for(uint8_t counter, uint8_t event, uint32_t seq) const {
    if (seq <= completed_[counter]) return kNoWait;
    if (event == kEvSmem) return 0;   // SMEM returns out of order (6.2)
    uint32_t kinds = 0;
    for (uint32_t e = 0; e < kEventCount; ++e) kinds += last_seq_[counter][e] > completed_[counter];
    if (kinds > 1) return 0;          // several kinds outstanding: their order is not defined
    uint32_t after = issued_[counter] - seq;
    const uint32_t limit = max_[counter] > 0 ? max_[counter] - 1u : 0u;   // the field maximum means "no wait"
    after = after < limit ? after : limit;
    return static_cast<uint8_t>(after);
  }

  void apply(const uint8_t* need) {
    uint32_t lowest = kNoWait;
    for (uint32_t c = 0; c < kCounterCount; ++c) {
      if (need[c] == kNoWait) continue;
      const uint32_t done = issued_[c] > need[c] ? issued_[c] - need[c] : 0u;
      if (done > completed_[c]) completed_[c] = done;
      lowest = need[c] < lowest ? need[c] : lowest;
    }
    // GFX12.5: waiting for any memory counter to reach N also waits for xcnt to reach N (5.9.8).
    if (t_.level == GfxLevel::Gfx12_5 && lowest != kNoWait) {
      const uint32_t done = issued_[kCntX] > lowest ? issued_[kCntX] - lowest : 0u;
      if (done > completed_[kCntX]) completed_[kCntX] = done;
    }
    uint64_t keep = 0;
    for (uint64_t i = 0; i < pending_.count(); ++i) {
      const Pending& p = pending_[i];
      if (p.seq > completed_[p.counter]) pending_[keep++] = p;
    }
    (void)pending_.resize(keep);   // shrinking never allocates
  }

  WaitCounts to_counts(const uint8_t* need) const {
    WaitCounts c;
    if (at_least(t_, GfxLevel::Gfx12)) {
      c.load = need[kCntVm];
      c.store = need[kCntVs];
      c.exp = need[kCntExp];
      c.ds = need[kCntDs];
      c.km = need[kCntKm];
      c.sample = need[kCntSample];
      c.bvh = need[kCntBvh];
      c.x = need[kCntX];
    } else {
      c.vm = need[kCntVm];
      c.vs = need[kCntVs];
      c.exp = need[kCntExp];
      c.lgkm = need[kCntLgkm];
    }
    return c;
  }

  void from_counts(const WaitCounts& c, uint8_t* w) const {
    for (uint32_t i = 0; i < kCounterCount; ++i) w[i] = kNoWait;
    if (at_least(t_, GfxLevel::Gfx12)) {
      w[kCntVm] = c.load;
      w[kCntVs] = c.store;
      w[kCntDs] = c.ds;
      w[kCntKm] = c.km;
      w[kCntSample] = c.sample;
      w[kCntBvh] = c.bvh;
      w[kCntX] = c.x;
    } else {
      w[kCntVm] = c.vm;
      w[kCntVs] = c.vs;
      w[kCntLgkm] = c.lgkm;
    }
    w[kCntExp] = c.exp;
  }

  [[nodiscard]] bool event(uint8_t counter, uint8_t ev, ArrayView<const RegRange> raw, ArrayView<const RegRange> war, uint32_t* seq_out) {
    const uint32_t seq = ++issued_[counter];
    last_seq_[counter][ev] = seq;
    if (seq_out) *seq_out = seq;
    for (const RegRange& r : raw) {
      const Pending p{r, counter, ev, false, seq};
      if (!pending_.append(ArrayView<const Pending>(&p, 1))) [[unlikely]] return false;
    }
    for (const RegRange& r : war) {
      if (r.file == RegFile::Sgpr) continue;   // only VGPR (and AGPR) data is released late
      const Pending p{r, counter, ev, true, seq};
      if (!pending_.append(ArrayView<const Pending>(&p, 1))) [[unlikely]] return false;
    }
    return true;
  }

  // Data-role uses of a GFX6 store, all VGPR uses of an export: read after issue (3.3, 6.2).
  static uint32_t data_uses(const SchedInstr& in, RegRange* out) {
    uint32_t n = 0;
    for (const RegRange& u : uses_of(in)) {
      if (u.role == RegRole::Data && u.file != RegFile::Sgpr) out[n++] = u;
    }
    return n;
  }

  [[nodiscard]] bool issue(const SchedInstr& in) {
    const bool gfx10 = at_least(t_, GfxLevel::Gfx10), gfx12 = at_least(t_, GfxLevel::Gfx12);
    const ArrayView<const RegRange> defs = defs_of(in);
    const ArrayView<const RegRange> none;
    if ((in.flags & kSendmsg) != 0) {
      if (!event(gfx12 ? kCntKm : kCntLgkm, kEvMsg, defs, none, nullptr)) [[unlikely]] return false;
    }
    switch (in.cls) {
      case InstrClass::Smem:
        if (!event(gfx12 ? kCntKm : kCntLgkm, kEvSmem, defs, none, nullptr)) [[unlikely]] return false;
        if (t_.level == GfxLevel::Gfx12_5 && !event(kCntX, kEvLoad, none, none, nullptr)) [[unlikely]] return false;
        return true;
      case InstrClass::Ds:
        return event(gfx12 ? kCntDs : kCntLgkm, (in.flags & kGds) != 0 ? kEvGds : kEvLds, defs, none, nullptr);
      case InstrClass::Export: {
        RegRange data[6];
        uint32_t n = 0;
        for (const RegRange& u : uses_of(in)) {
          if (u.file != RegFile::Sgpr) data[n++] = u;
        }
        return event(kCntExp, kEvExport, none, ArrayView<const RegRange>(data, n), nullptr);
      }
      case InstrClass::Ldsdir: return event(kCntExp, kEvLdsdir, defs, none, nullptr);
      case InstrClass::Vmem:
      case InstrClass::Flat:
      case InstrClass::Global:
      case InstrClass::Scratch: {
        const bool flat = in.cls == InstrClass::Flat;
        const bool returns = (in.flags & kLoad) != 0 || (in.flags & kStore) == 0;   // a load, a returning atomic, or no data (invalidates)
        if (returns) {
          uint8_t counter = kCntVm, ev = flat ? uint8_t{kEvFlat} : uint8_t{kEvLoad};
          if ((in.flags & kSample) != 0) {
            counter = gfx12 ? uint8_t{kCntSample} : uint8_t{kCntVm};
            ev = kEvSample;
          } else if ((in.flags & kBvh) != 0) {
            counter = gfx12 ? uint8_t{kCntBvh} : uint8_t{kCntVm};
            ev = kEvBvh;
          }
          uint32_t seq = 0;
          if (!event(counter, ev, defs, none, &seq)) [[unlikely]] return false;
          if ((in.flags & kLdsDma) != 0 && counter == kCntVm) lds_dma_seq_ = seq;
        } else {
          const uint8_t counter = gfx10 ? uint8_t{kCntVs} : uint8_t{kCntVm};
          if (!event(counter, flat ? uint8_t{kEvFlat} : uint8_t{kEvStore}, defs, none, nullptr)) [[unlikely]] return false;
        }
        // FLAT may reach LDS: it counts on the LDS counter too (3.3).
        if (flat && !event(gfx12 ? kCntDs : kCntLgkm, kEvFlat, defs, none, nullptr)) [[unlikely]] return false;
        // GFX6: store data VGPRs are released through expcnt (3.3).
        if (t_.level == GfxLevel::Gfx6 && (in.flags & kStore) != 0) {
          RegRange data[6];
          const uint32_t n = data_uses(in, data);
          if (n != 0 && !event(kCntExp, kEvStoreData, none, ArrayView<const RegRange>(data, n), nullptr)) [[unlikely]] return false;
        }
        if (t_.level == GfxLevel::Gfx12_5 && !event(kCntX, kEvLoad, none, none, nullptr)) [[unlikely]] return false;
        return true;
      }
      default: return true;
    }
  }

  List<Pending> pending_;
  IsaTarget t_;
  uint32_t issued_[kCounterCount] = {};
  uint32_t completed_[kCounterCount] = {};
  uint32_t last_seq_[kCounterCount][kEventCount] = {};
  uint32_t lds_dma_seq_ = 0;
  uint8_t max_[kCounterCount] = {};
};

// ================================================================ the hazard pass

struct Bits128 {
  uint64_t w[2] = {0, 0};
  void set(uint32_t first, uint32_t count) {
    for (uint32_t r = first; r < first + count && r < 128; ++r) w[r >> 6] |= 1ull << (r & 63);
  }
  bool any(uint32_t first, uint32_t count) const {
    for (uint32_t r = first; r < first + count && r < 128; ++r) {
      if ((w[r >> 6] >> (r & 63)) & 1u) return true;
    }
    return false;
  }
  bool empty() const { return (w[0] | w[1]) == 0; }
  void clear() { w[0] = w[1] = 0; }
  void fill() { w[0] = w[1] = ~0ull; }
  bool merge(const Bits128& o) {
    const uint64_t a = w[0] | o.w[0], b = w[1] | o.w[1];
    const bool changed = a != w[0] || b != w[1];
    w[0] = a;
    w[1] = b;
    return changed;
  }
};

struct Bits1024 {
  uint64_t w[16] = {};
  void set(uint32_t first, uint32_t count) {
    for (uint32_t r = first; r < first + count && r < 1024; ++r) w[r >> 6] |= 1ull << (r & 63);
  }
  bool any(uint32_t first, uint32_t count) const {
    for (uint32_t r = first; r < first + count && r < 1024; ++r) {
      if ((w[r >> 6] >> (r & 63)) & 1u) return true;
    }
    return false;
  }
  void clear() {
    for (uint64_t& x : w) x = 0;
  }
  void fill() {
    for (uint64_t& x : w) x = ~0ull;
  }
  bool merge(const Bits1024& o) {
    bool changed = false;
    for (uint32_t i = 0; i < 16; ++i) {
      const uint64_t v = w[i] | o.w[i];
      changed |= v != w[i];
      w[i] = v;
    }
    return changed;
  }
};

// Writers of the wait-state hazards (section 16 GFX6-9, GFX10 FP atomic / NSA, 5.8, 5.9.5).
enum class Writer : uint8_t { ValuSgpr, SaluSgpr, Setreg, ValuExec, ValuVgpr, WideStore, Vintrp, FpAtomic, Mfma, AccWrite, MfmaSrcC, Nsa,
                              Writelane, SaluExec, DgemmAny };

struct Entry {
  RegRange regs;
  Writer kind = Writer::ValuSgpr;
  uint8_t elapsed = 0;       // wait states since the writer
  uint8_t passes = 0;        // Mfma / MfmaSrcC: N
  MatrixKind mkind = MatrixKind::None;
  uint8_t hw = 0;            // Setreg: register id
  uint8_t bits = 0;          // Setreg: 1 covers MODE.vskip, 2 writes MODE; ValuVgpr: 1 a DGEMM issued since (gfx90a bug)
  bool same(const Entry& o) const {
    return kind == o.kind && regs.first == o.regs.first && regs.count == o.regs.count && regs.file == o.regs.file && passes == o.passes &&
           mkind == o.mkind && hw == o.hw;
  }
};

struct TransWrite {
  uint16_t first = 0, count = 0;
  uint8_t valu_since = 0, trans_since = 0;
};

constexpr uint32_t kMaxEntries = 64, kMaxTrans = 8;   // an overflow of the entries sets `drain`

struct HazardState {
  Entry entries[kMaxEntries];
  uint32_t entry_count = 0;
  bool drain = false;             // the entries overflowed, or the state is unknown: wait out every wait-state hazard
  bool prev_nop = true;           // the previous instruction was an s_nop (GFX11 DEALLOC_VGPRS)
  // GFX8/9 SMEM clause
  bool in_clause = false, clause_store = false;
  Bits128 clause_defs, clause_uses;
  // GFX10/10.3
  Bits128 vmem_sgpr_reads, smem_sgpr_reads;
  bool vcmpx = false, nonvalu_exec_read = false;
  bool has_vmem = false, has_ds = false, branch_after_vmem = false, branch_after_ds = false;
  // GFX11+
  TransWrite trans[kMaxTrans];
  uint32_t trans_count = 0;
  bool pf_armed = false;
  uint8_t pf_valus_after = 0, pf_valu_recent = 0;
  Bits128 mask_read, written_salu, written_valu, written_vcc;   // VALUMaskWriteHazard (GFX11) and VALUReadSGPRHazard (GFX12)
  uint8_t salu_age_salu[128] = {}, salu_age_valu[128] = {};    // GFX12: age of a SALU write in written_salu
  Bits1024 vmem_vgpr_reads;
  RegRange wmma_defs[4];
  uint8_t wmma_def_count = 0;
  bool wmma_last = false, wmma_unknown = false;

  bool add(const Entry& e) {
    for (uint32_t i = 0; i < entry_count; ++i) {
      if (entries[i].same(e)) {
        entries[i].elapsed = e.elapsed < entries[i].elapsed ? e.elapsed : entries[i].elapsed;
        entries[i].bits |= e.bits;
        return true;
      }
    }
    if (entry_count == kMaxEntries) {
      drain = true;
      return false;
    }
    entries[entry_count++] = e;
    return true;
  }

  // The union of what may be pending on two paths. True when this state grew.
  bool merge(const HazardState& o) {
    bool changed = false;
    for (uint32_t i = 0; i < o.entry_count; ++i) {
      bool found = false;
      for (uint32_t j = 0; j < entry_count; ++j) {
        if (entries[j].same(o.entries[i])) {
          found = true;
          if (o.entries[i].elapsed < entries[j].elapsed) {
            entries[j].elapsed = o.entries[i].elapsed;
            changed = true;
          }
          if ((entries[j].bits | o.entries[i].bits) != entries[j].bits) {
            entries[j].bits |= o.entries[i].bits;
            changed = true;
          }
        }
      }
      if (!found) {
        (void)add(o.entries[i]);   // an overflow sets drain
        changed = true;
      }
    }
    const auto merge_flag = [&](bool& a, bool b) {
      if (b && !a) {
        a = true;
        changed = true;
      }
    };
    merge_flag(drain, o.drain);
    if (prev_nop && !o.prev_nop) {
      prev_nop = false;
      changed = true;
    }
    merge_flag(in_clause, o.in_clause);
    merge_flag(clause_store, o.clause_store);
    changed |= clause_defs.merge(o.clause_defs);
    changed |= clause_uses.merge(o.clause_uses);
    changed |= vmem_sgpr_reads.merge(o.vmem_sgpr_reads);
    changed |= smem_sgpr_reads.merge(o.smem_sgpr_reads);
    merge_flag(vcmpx, o.vcmpx);
    merge_flag(nonvalu_exec_read, o.nonvalu_exec_read);
    merge_flag(has_vmem, o.has_vmem);
    merge_flag(has_ds, o.has_ds);
    merge_flag(branch_after_vmem, o.branch_after_vmem);
    merge_flag(branch_after_ds, o.branch_after_ds);
    for (uint32_t i = 0; i < o.trans_count; ++i) {
      const TransWrite& w = o.trans[i];
      bool found = false;
      for (uint32_t j = 0; j < trans_count; ++j) {
        TransWrite& v = trans[j];
        if (v.first == w.first && v.count == w.count) {
          found = true;
          if (w.valu_since < v.valu_since || w.trans_since < v.trans_since) {
            v.valu_since = w.valu_since < v.valu_since ? w.valu_since : v.valu_since;
            v.trans_since = w.trans_since < v.trans_since ? w.trans_since : v.trans_since;
            changed = true;
          }
        }
      }
      if (!found) {
        changed = true;
        if (trans_count < kMaxTrans) {
          trans[trans_count++] = w;
        } else {
          trans[0] = TransWrite{0, sched_reg::kVectorCount, 0, 0};   // too many to track: any VGPR
          trans_count = 1;
        }
      }
    }
    if (o.pf_armed && (!pf_armed || o.pf_valus_after < pf_valus_after)) {
      pf_armed = true;
      pf_valus_after = o.pf_valus_after;
      changed = true;
    }
    if (o.pf_valu_recent > pf_valu_recent) {
      pf_valu_recent = o.pf_valu_recent;
      changed = true;
    }
    changed |= mask_read.merge(o.mask_read);
    changed |= written_salu.merge(o.written_salu);
    changed |= written_valu.merge(o.written_valu);
    changed |= written_vcc.merge(o.written_vcc);
    for (uint32_t r = 0; r < 128; ++r) {
      if (!o.written_salu.any(r, 1)) continue;
      if (o.salu_age_salu[r] < salu_age_salu[r]) {
        salu_age_salu[r] = o.salu_age_salu[r];
        changed = true;
      }
      if (o.salu_age_valu[r] < salu_age_valu[r]) {
        salu_age_valu[r] = o.salu_age_valu[r];
        changed = true;
      }
    }
    changed |= vmem_vgpr_reads.merge(o.vmem_vgpr_reads);
    if (o.wmma_last) {
      if (!wmma_last) {
        wmma_last = true;
        changed = true;
      }
      for (uint32_t i = 0; i < o.wmma_def_count; ++i) {
        if (any_overlap(ArrayView<const RegRange>(wmma_defs, wmma_def_count), o.wmma_defs[i])) continue;
        if (wmma_def_count < 4) {
          wmma_defs[wmma_def_count++] = o.wmma_defs[i];
        } else {
          wmma_unknown = true;
        }
        changed = true;
      }
      merge_flag(wmma_unknown, o.wmma_unknown);
    }
    return changed;
  }

  // The state at an entry reached from an unknown place: everything may be pending.
  void make_unknown() {
    entry_count = 0;
    drain = true;
    prev_nop = false;
    in_clause = clause_store = true;
    clause_defs.fill();
    clause_uses.fill();
    vmem_sgpr_reads.fill();
    smem_sgpr_reads.fill();
    vcmpx = nonvalu_exec_read = true;
    has_vmem = has_ds = branch_after_vmem = branch_after_ds = true;
    trans[0] = TransWrite{0, sched_reg::kVectorCount, 0, 0};
    trans_count = 1;
    pf_armed = true;
    pf_valus_after = 1;
    pf_valu_recent = 1;
    mask_read.fill();
    written_salu.fill();
    written_valu.fill();
    written_vcc.fill();
    for (uint32_t r = 0; r < 128; ++r) salu_age_salu[r] = salu_age_valu[r] = 0;
    vmem_vgpr_reads.fill();
    wmma_last = wmma_unknown = true;
    wmma_def_count = 0;
  }
};

uint8_t max_wait_states(const IsaTarget& t) {
  if (t.cdna != Cdna::None) return 20;
  if (below(t, GfxLevel::Gfx10)) return 5;
  if (gfx10_family(t)) return 3;
  return 1;
}

constexpr bool is_mode_setreg_vskip(const HwregField& f) { return f.id == hwreg::kMode && f.offset <= 28 && f.offset + f.size > 28; }
constexpr bool is_denorm_change(const SchedInstr& in) {
  // s_denorm_mode, or an s_setreg of MODE that covers the denormal bits [7:4].
  return (in.flags & kDenormMode) != 0 ||
         ((in.flags & kSetreg) != 0 && in.hwreg.id == hwreg::kMode && in.hwreg.offset < 8 && in.hwreg.offset + in.hwreg.size > 4);
}
constexpr bool m0_reader_gfx6_9(const IsaTarget& t, const SchedInstr& in) {
  if ((in.flags & (kSendmsg | kTtrace)) != 0) return true;
  if (in.cls == InstrClass::Ds && (in.flags & kGds) != 0) return true;
  if (t.level != GfxLevel::Gfx9) return false;
  return (in.flags & (kMovrel | kAddtid | kLdsDma)) != 0 || in.cls == InstrClass::Vintrp;
}

uint32_t size_class(uint8_t passes) { return passes <= 2 ? 0u : passes <= 8 ? 1u : 2u; }

class HazardPass {
 public:
  HazardPass(const IsaTarget& target, const HazardOptions& options) : t_(target), o_(options), max_states_(max_wait_states(target)) {}

  // Computes the fix for `in` from `s`, then moves `s` past the fix and the instruction.
  HazardFix step(HazardState& s, const SchedInstr& in) const {
    HazardFix fix;
    uint32_t nops = 0;
    if (s.drain) {
      nops = max_states_;
      s.entry_count = 0;
      s.drain = false;
    }
    for (uint32_t i = 0; i < s.entry_count; ++i) {
      const uint32_t need = needed(s.entries[i], in);
      if (need > s.entries[i].elapsed && need - s.entries[i].elapsed > nops) nops = need - s.entries[i].elapsed;
    }
    // GFX11+: s_sendmsg DEALLOC_VGPRS directly after another instruction needs an s_nop before it.
    if ((in.flags & kDeallocVgprs) != 0 && at_least(t_, GfxLevel::Gfx11) && !s.prev_nop && nops == 0) nops = 1;
    // GFX8/9 SMEM clauses with stores or (XNACK) a register dependency are broken by any other instruction.
    if (in.cls == InstrClass::Smem && between(t_, GfxLevel::Gfx8, GfxLevel::Gfx9) && s.in_clause && nops == 0) {
      const bool store = (in.flags & (kStore | kAtomic)) != 0;
      bool dependency = false;
      if ((t_.quirks & kQuirkXnack) != 0) {
        for (const RegRange& u : uses_of(in)) dependency |= u.file == RegFile::Sgpr && s.clause_defs.any(u.first, u.count);
        for (const RegRange& d : defs_of(in)) dependency |= d.file == RegFile::Sgpr && s.clause_uses.any(d.first, d.count);
      }
      if (s.clause_store || store || dependency) nops = 1;
    }
    fix.nops = static_cast<uint8_t>(nops);

    DepCtr dep;
    bool dep_used = false;
    flag_hazards(s, in, fix, dep, dep_used);
    if (dep_used) {
      const Optional<uint16_t> imm = depctr_imm(dep);
      fix.depctr = imm.has_value() ? imm.value() : uint16_t{0};
    }
    apply_fix(s, fix, dep_used ? &dep : nullptr);
    advance(s, in);
    return fix;
  }

 private:
  // ---------------------------------------------------------------- wait-state hazards

  uint32_t needed(const Entry& e, const SchedInstr& in) const {
    const bool gfx6_9 = below(t_, GfxLevel::Gfx10);
    const ArrayView<const RegRange> uses = uses_of(in), defs = defs_of(in);
    uint32_t need = 0;
    const auto at_least_n = [&](uint32_t n) { need = n > need ? n : need; };
    switch (e.kind) {
      case Writer::ValuSgpr:
        for (const RegRange& u : uses) {
          if (!overlaps(u, e.regs)) continue;
          if (t_.level == GfxLevel::Gfx6 && in.cls == InstrClass::Smem && u.role == RegRole::Address) at_least_n(4);
          if ((in.flags & (kReadlane | kWritelane)) != 0 && u.role == RegRole::LaneSelect) at_least_n(4);
          if (vmem_like(in.cls)) at_least_n(5);
        }
        if ((in.flags & kDivFmas) != 0 && overlaps(e.regs, sgprs(sched_reg::kVcc, 2))) at_least_n(4);
        break;
      case Writer::SaluSgpr:
        if (t_.level == GfxLevel::Gfx6 && in.cls == InstrClass::Smem) {
          for (const RegRange& u : uses) {
            if (u.role == RegRole::Address && overlaps(u, e.regs)) at_least_n(4);
          }
        }
        if (gfx6_9 && overlaps(e.regs, sgprs(sched_reg::kM0, 1)) && m0_reader_gfx6_9(t_, in)) at_least_n(1);
        break;
      case Writer::Setreg:
        if (gfx6_9 && (in.flags & (kGetreg | kSetreg)) != 0 && in.hwreg.id == e.hw) at_least_n(2);
        if (gfx6_9 && (e.bits & 1u) != 0 && (valu_like(in.cls) || memory_like(in.cls))) at_least_n(2);
        if (t_.level == GfxLevel::Gfx12_5 && (e.bits & 2u) != 0 && (in.flags & kSetVgprMsb) != 0) at_least_n(1);
        break;
      case Writer::ValuExec:
        if (gfx6_9 && (in.flags & kDpp) != 0) at_least_n(5);
        if (t_.cdna != Cdna::None && (in.cls == InstrClass::Mfma || (in.flags & kAccWrite) != 0)) at_least_n(4);
        break;
      case Writer::ValuVgpr:
        if (!any_overlap(uses, e.regs)) break;
        if (gfx6_9 && (in.flags & kDpp) != 0) at_least_n(2);
        if (t_.cdna != Cdna::None && in.cls == InstrClass::Mfma) at_least_n(2);
        if (t_.cdna == Cdna::Gfx90a && (e.bits & 1u) != 0 && vmem_like(in.cls)) at_least_n(2);   // DMFMABetweenVALUWriteVMEMRead
        break;
      case Writer::WideStore:
        if (gfx6_9 && valu_like(in.cls) && any_overlap(defs, e.regs)) at_least_n(1);
        break;
      case Writer::Vintrp:
        if (t_.level == GfxLevel::Gfx6 && (in.flags & kReadlane) != 0) at_least_n(1);
        break;
      case Writer::FpAtomic:
        if (gfx10_family(t_) && is_denorm_change(in)) at_least_n(3);
        break;
      case Writer::Nsa:
        if (gfx10_family(t_) && in.cls == InstrClass::Vmem && in.nsa_dwords == 0 && (in.offset & 6u) != 0) at_least_n(1);
        break;
      case Writer::Writelane:
        if (gfx10_family(t_) && in.cls == InstrClass::Vmem && in.nsa_dwords > 0) at_least_n(1);
        break;
      case Writer::SaluExec:
        if (gfx10_family(t_) && in.cls == InstrClass::Vmem && in.nsa_dwords >= 2) at_least_n(1);
        break;
      case Writer::DgemmAny:
        if ((in.flags & kFma64) != 0) at_least_n(2);
        break;
      case Writer::AccWrite:
        if (in.cls == InstrClass::Mfma) {
          for (const RegRange& u : uses) {
            if (overlaps(u, e.regs)) at_least_n(u.role == RegRole::SrcC ? 1 : 3);
          }
        }
        if ((in.flags & kAccRead) != 0 && any_overlap(uses, e.regs)) at_least_n(3);
        break;
      case Writer::MfmaSrcC: need = srcc_war(e, in); break;
      case Writer::Mfma: need = mfma_rule(e, in); break;
    }
    return need;
  }

  // 5.8: an MFMA reading srcC, then an instruction overwriting it.
  uint32_t srcc_war(const Entry& e, const SchedInstr& in) const {
    if (!any_overlap(defs_of(in), e.regs)) return 0;
    const uint32_t size = size_class(e.passes);
    if (t_.cdna == Cdna::Gfx908) {
      constexpr uint8_t kAccWriteWar[3] = {0, 5, 13};
      return (in.flags & kAccWrite) != 0 ? kAccWriteWar[size] : 0u;
    }
    if (!(valu_like(in.cls) || memory_like(in.cls))) return 0;
    if (t_.cdna == Cdna::Gfx90a) {
      constexpr uint8_t kWar[3] = {1, 7, 15};
      return kWar[size];
    }
    // gfx942 / gfx950: XDL readers only, N - 1.
    const bool xdl = e.mkind != MatrixKind::SGEMM && e.mkind != MatrixKind::DGEMM;
    return xdl && e.passes > 0 ? e.passes - 1u : 0u;
  }

  // 5.8: the result of an MFMA, then a reader or an overwriter.
  uint32_t mfma_rule(const Entry& e, const SchedInstr& in) const {
    const ArrayView<const RegRange> uses = uses_of(in), defs = defs_of(in);
    const uint32_t n = e.passes, size = size_class(e.passes);
    const bool reads = any_overlap(uses, e.regs), writes = any_overlap(defs, e.regs);
    if (!reads && !writes) return 0;
    bool reads_c = false, reads_ab = false;
    for (const RegRange& u : uses) {
      if (!overlaps(u, e.regs)) continue;
      if (u.role == RegRole::SrcC) reads_c = true;
      else reads_ab = true;
    }
    uint32_t need = 0;
    const auto at_least_n = [&](uint32_t v) { need = v > need ? v : need; };
    if (t_.cdna == Cdna::Gfx908) {
      constexpr uint8_t kAccReadWait[3] = {4, 10, 18}, kAccWriteWaw[3] = {1, 7, 15};
      if ((in.flags & kAccRead) != 0 && reads) at_least_n(kAccReadWait[size]);
      if ((in.flags & kAccWrite) != 0 && writes) at_least_n(kAccWriteWaw[size]);
      return need;
    }
    const bool gfx950 = t_.cdna == Cdna::Gfx950, gfx90a = t_.cdna == Cdna::Gfx90a;
    const bool reader_mfma = in.cls == InstrClass::Mfma;
    const bool reader_dgemm = reader_mfma && in.mfma_kind == MatrixKind::DGEMM;
    if (e.mkind == MatrixKind::DGEMM) {
      const bool small = n == 4;
      if (reader_mfma) {
        if (reads_c) at_least_n(small ? 4u : gfx950 ? 17u : 9u);
        if (reads_ab) at_least_n(small ? 6u : gfx950 ? 19u : 11u);
      } else if (reads) {
        if (memory_like(in.cls)) at_least_n(small ? 9u : 18u);
        if (valu_like(in.cls)) at_least_n(small ? 6u : gfx950 ? 19u : 11u);
      }
      if (writes && !reader_mfma && (valu_like(in.cls) || memory_like(in.cls))) at_least_n(small ? 6u : 11u);
      return need;
    }
    const bool xdl = e.mkind != MatrixKind::SGEMM;   // XDL, SMFMAC, or unknown: the larger values
    uint32_t c_rule = 0, ab_rule = 0;
    if (gfx90a) {
      constexpr uint8_t kSrcC[3] = {2, 8, 16}, kSrcCDgemm[3] = {3, 9, 17}, kSrcAB[3] = {5, 11, 19};
      c_rule = reader_dgemm ? kSrcCDgemm[size] : kSrcC[size];
      ab_rule = kSrcAB[size];
    } else {
      if (reader_dgemm) c_rule = gfx950 && n != 2 ? n + 2 : n + 1;   // non-XDL writers: not given, the XDL value is used
      else c_rule = xdl ? (gfx950 ? n + 2 : n + 1) : n;
      ab_rule = xdl ? (gfx950 && n != 2 ? n + 4 : n + 3) : n + 2;
    }
    if (reader_mfma) {
      if (reads_c) at_least_n(c_rule);
      if (reads_ab) at_least_n(ab_rule);
    } else {
      if (reads && (valu_like(in.cls) || memory_like(in.cls))) at_least_n(ab_rule);
      if (writes && (valu_like(in.cls) || memory_like(in.cls))) at_least_n(ab_rule);
    }
    return need;
  }

  // ---------------------------------------------------------------- hazards fixed by other instructions

  void flag_hazards(const HazardState& s, const SchedInstr& in, HazardFix& fix, DepCtr& dep, bool& dep_used) const {
    const ArrayView<const RegRange> uses = uses_of(in), defs = defs_of(in);
    const bool valu = valu_like(in.cls);
    const auto writes_sgpr_in = [&](const Bits128& set) {
      for (const RegRange& d : defs) {
        if (d.file == RegFile::Sgpr && set.any(d.first, d.count)) return true;
      }
      return false;
    };
    const auto reads_sgpr_in = [&](const Bits128& set) {
      for (const RegRange& u : uses) {
        if (u.file == RegFile::Sgpr && set.any(u.first, u.count)) return true;
      }
      return false;
    };
    const bool writes_exec = any_overlap(defs, sgprs(sched_reg::kExec, 2));

    if (gfx10_family(t_)) {
      // VMEMtoScalarWriteHazard
      if ((in.cls == InstrClass::Salu || in.cls == InstrClass::Smem) && writes_sgpr_in(s.vmem_sgpr_reads)) {
        dep.vm_vsrc = 0;
        dep_used = true;
      }
      // VcmpxPermlaneHazard (GFX10: a v_mov)
      if ((in.flags & kPermlane) != 0 && s.vcmpx) fix.v_mov_v0 = true;
      // VcmpxExecWARHazard
      if (valu && writes_exec && s.nonvalu_exec_read) {
        dep.sa_sdst = 0;
        dep_used = true;
      }
      // SMEMtoVectorWriteHazard
      if (valu && writes_sgpr_in(s.smem_sgpr_reads)) fix.s_mov_null = true;
      // LdsBranchVmemWARHazard
      if ((vmem_like(in.cls) && s.branch_after_ds) || (in.cls == InstrClass::Ds && s.branch_after_vmem)) fix.vscnt0 = true;
    }
    if (at_least(t_, GfxLevel::Gfx11)) {
      if ((in.flags & kPermlane) != 0 && s.vcmpx) fix.v_nops = 1;
      // WMMA reading the previous WMMA's result as A, B or the third source.
      if (in.cls == InstrClass::Wmma && s.wmma_last) {
        bool hit = s.wmma_unknown;
        for (const RegRange& u : uses) {
          if (u.role == RegRole::SrcA || u.role == RegRole::SrcB || u.role == RegRole::SrcC) {
            hit |= any_overlap(ArrayView<const RegRange>(s.wmma_defs, s.wmma_def_count), u);
          }
        }
        if (hit) fix.v_nops = 1;
      }
      // LDSDIR overwriting a VGPR that a VMEM instruction may still read.
      if (in.cls == InstrClass::Ldsdir) {
        bool hit = false;
        for (const RegRange& d : defs) hit |= d.file == RegFile::Vgpr && s.vmem_vgpr_reads.any(d.first, d.count);
        if (hit) {
          if (at_least(t_, GfxLevel::Gfx12)) {
            fix.ldsdir_wait_vsrc = true;
          } else {
            dep.vm_vsrc = 0;
            dep_used = true;
          }
        }
      }
    }
    if (t_.level == GfxLevel::Gfx11 && valu) {
      // Transcendental results read too early (GFX11, not 11.5).
      for (uint32_t i = 0; i < s.trans_count; ++i) {
        const TransWrite& w = s.trans[i];
        for (const RegRange& u : uses) {
          if (u.file == RegFile::Vgpr && u.first < w.first + w.count && w.first < u.first + u.count) {
            dep.va_vdst = 0;
            dep_used = true;
          }
        }
      }
    }
    if (gfx11_family(t_) && o_.wave64) {
      // VALU partial forwarding: a VALU with two or more VGPR sources shortly after an SALU write of EXEC that followed VALU writes.
      if (valu && s.pf_armed && s.pf_valus_after >= 1 && s.pf_valus_after <= 7 && distinct_vgpr_sources(in) >= 2) {
        dep.va_vdst = 0;
        dep_used = true;
      }
    }
    // VALUMaskWriteHazard (GFX11, wave64) and VALUReadSGPRHazard (GFX12): a register read by a VALU, written since, now read again.
    const bool mask_hazard = gfx11_family(t_) && o_.wave64;
    const bool read_hazard = t_.level == GfxLevel::Gfx12;
    if ((mask_hazard || read_hazard) && (valu || in.cls == InstrClass::Salu || in.cls == InstrClass::Smem)) {
      if (reads_sgpr_in(s.written_salu)) {
        dep.sa_sdst = 0;
        dep_used = true;
      }
      if (reads_sgpr_in(s.written_valu)) {
        dep.va_sdst = 0;
        dep_used = true;
      }
      if (reads_sgpr_in(s.written_vcc)) {
        dep.va_vcc = 0;
        dep_used = true;
      }
    }
  }

  static uint32_t distinct_vgpr_sources(const SchedInstr& in) {
    uint32_t n = 0;
    for (uint32_t i = 0; i < in.use_count; ++i) {
      if (in.uses[i].file != RegFile::Vgpr) continue;
      bool seen = false;
      for (uint32_t j = 0; j < i; ++j) seen |= in.uses[j].file == RegFile::Vgpr && in.uses[j].first == in.uses[i].first;
      n += !seen;
    }
    return n;
  }

  // The effect of a wait on the depctr counters (from a fix, or an instruction of the program).
  static void depctr_effect(HazardState& s, const DepCtr& d) {
    if (d.va_vdst == 0) {
      s.trans_count = 0;
      s.pf_armed = false;
      s.pf_valu_recent = 0;
    }
    if (d.sa_sdst == 0) {
      s.written_salu.clear();
      s.nonvalu_exec_read = false;
    }
    if (d.va_sdst == 0) s.written_valu.clear();
    if (d.va_vcc == 0) s.written_vcc.clear();
    if (d.va_ssrc == 0) s.mask_read.clear();
    if (d.vm_vsrc == 0) {
      s.vmem_sgpr_reads.clear();
      s.vmem_vgpr_reads.clear();
    }
  }

  void age(HazardState& s, uint32_t states) const {
    uint32_t keep = 0;
    for (uint32_t i = 0; i < s.entry_count; ++i) {
      Entry e = s.entries[i];
      const uint32_t elapsed = uint32_t{e.elapsed} + states;
      if (elapsed >= max_states_) continue;
      e.elapsed = static_cast<uint8_t>(elapsed);
      s.entries[keep++] = e;
    }
    s.entry_count = keep;
  }

  void apply_fix(HazardState& s, const HazardFix& fix, const DepCtr* dep) const {
    uint32_t inserted = fix.nops;
    if (dep) {
      depctr_effect(s, *dep);
      ++inserted;
    }
    if (fix.v_nops != 0 || fix.v_mov_v0) {
      inserted += fix.v_nops + (fix.v_mov_v0 ? 1u : 0u);
      s.vcmpx = false;
      s.wmma_last = false;
      s.wmma_unknown = false;
      s.wmma_def_count = 0;
      s.vmem_sgpr_reads.clear();   // a VALU in between
    }
    if (fix.s_mov_null) {
      ++inserted;
      s.smem_sgpr_reads.clear();
    }
    if (fix.vscnt0) {
      ++inserted;
      s.has_vmem = s.has_ds = s.branch_after_vmem = s.branch_after_ds = false;
    }
    if (fix.ldsdir_wait_vsrc) s.vmem_vgpr_reads.clear();
    if (inserted != 0) {
      age(s, inserted);
      s.in_clause = false;   // any non-SMEM instruction ends an SMEM clause
    }
    if (fix.nops != 0) s.prev_nop = true;
  }

  void add_entry(HazardState& s, Writer kind, const RegRange& regs, uint8_t passes = 0, MatrixKind mkind = MatrixKind::None, uint8_t hw = 0,
                 uint8_t bits = 0) const {
    Entry e;
    e.regs = regs;
    e.kind = kind;
    e.passes = passes;
    e.mkind = mkind;
    e.hw = hw;
    e.bits = bits;
    (void)s.add(e);   // an overflow sets drain
  }

  // Moves the state past `in` itself.
  void advance(HazardState& s, const SchedInstr& in) const {
    const ArrayView<const RegRange> uses = uses_of(in), defs = defs_of(in);
    const bool gfx6_9 = below(t_, GfxLevel::Gfx10);
    const bool cdna = t_.cdna != Cdna::None;
    const bool valu = valu_like(in.cls);
    const bool writes_exec = any_overlap(defs, sgprs(sched_reg::kExec, 2));

    age(s, in.cls == InstrClass::Nop ? in.nop_states : 1u);
    s.prev_nop = in.cls == InstrClass::Nop;
    if (in.cls == InstrClass::DepCtr) depctr_effect(s, decode_depctr(in.depctr));

    // GFX8/9 SMEM clause.
    if (in.cls == InstrClass::Smem) {
      if (!s.in_clause) {
        s.in_clause = true;
        s.clause_store = false;
        s.clause_defs.clear();
        s.clause_uses.clear();
      }
      s.clause_store |= (in.flags & (kStore | kAtomic)) != 0;
      for (const RegRange& d : defs) {
        if (d.file == RegFile::Sgpr) s.clause_defs.set(d.first, d.count);
      }
      for (const RegRange& u : uses) {
        if (u.file == RegFile::Sgpr) s.clause_uses.set(u.first, u.count);
      }
    } else {
      s.in_clause = false;
    }

    // ---- writers of wait-state hazards
    const uint8_t mfma_passes = in.mfma_passes == 0 ? uint8_t{16} : in.mfma_passes;
    for (const RegRange& d : defs) {
      if (d.file == RegFile::Sgpr) {
        if (valu && in.cls != InstrClass::Mfma && gfx6_9) add_entry(s, Writer::ValuSgpr, d);
        if (in.cls == InstrClass::Salu && gfx6_9 && (t_.level == GfxLevel::Gfx6 || overlaps(d, sgprs(sched_reg::kM0, 1)))) {
          add_entry(s, Writer::SaluSgpr, d);
        }
        if (valu && overlaps(d, sgprs(sched_reg::kExec, 2)) && (gfx6_9 || cdna)) add_entry(s, Writer::ValuExec, sgprs(sched_reg::kExec, 2));
        if (in.cls == InstrClass::Salu && gfx10_family(t_) && overlaps(d, sgprs(sched_reg::kExec, 2))) {
          add_entry(s, Writer::SaluExec, sgprs(sched_reg::kExec, 2));
        }
      } else {
        if ((in.cls == InstrClass::Valu || in.cls == InstrClass::Vintrp) && d.file == RegFile::Vgpr && (gfx6_9 || cdna)) {
          add_entry(s, Writer::ValuVgpr, d);
        }
        if (cdna && in.cls == InstrClass::Mfma) add_entry(s, Writer::Mfma, d, mfma_passes, in.mfma_kind);
        if (t_.cdna == Cdna::Gfx908 && (in.flags & kAccWrite) != 0) add_entry(s, Writer::AccWrite, d);
      }
    }
    if (cdna && in.cls == InstrClass::Mfma) {
      for (const RegRange& u : uses) {
        if (u.role == RegRole::SrcC && u.file != RegFile::Sgpr) add_entry(s, Writer::MfmaSrcC, u, mfma_passes, in.mfma_kind);
      }
      if (in.mfma_kind == MatrixKind::DGEMM) {
        add_entry(s, Writer::DgemmAny, RegRange{});
        for (uint32_t i = 0; i < s.entry_count; ++i) {
          if (s.entries[i].kind == Writer::ValuVgpr) s.entries[i].bits |= 1u;   // a DGEMM between the VALU write and a VMEM read
        }
      }
    }
    if ((in.flags & kSetreg) != 0) {
      const bool mode = in.hwreg.id == hwreg::kMode;
      const uint8_t bits = static_cast<uint8_t>((is_mode_setreg_vskip(in.hwreg) ? 1u : 0u) | (mode ? 2u : 0u));
      if (gfx6_9 || (t_.level == GfxLevel::Gfx12_5 && mode)) add_entry(s, Writer::Setreg, RegRange{}, 0, MatrixKind::None, in.hwreg.id, bits);
    }
    if (gfx6_9 && memory_like(in.cls) && (in.flags & kStore) != 0) {
      for (const RegRange& u : uses) {
        if (u.role == RegRole::Data && u.file != RegFile::Sgpr && u.count > 2) add_entry(s, Writer::WideStore, u);
      }
    }
    if (in.cls == InstrClass::Vintrp && t_.level == GfxLevel::Gfx6) add_entry(s, Writer::Vintrp, RegRange{});
    if (gfx10_family(t_)) {
      if ((in.flags & kFpAtomic) != 0) add_entry(s, Writer::FpAtomic, RegRange{});
      if (in.cls == InstrClass::Vmem && in.nsa_dwords > 0) add_entry(s, Writer::Nsa, RegRange{});
      if ((in.flags & kWritelane) != 0) add_entry(s, Writer::Writelane, RegRange{});
    }

    // ---- GFX10 flag hazards
    if (gfx10_family(t_)) {
      if (vmem_like(in.cls) || in.cls == InstrClass::Ds) {
        for (const RegRange& u : uses) {
          if (u.file == RegFile::Sgpr) s.vmem_sgpr_reads.set(u.first, u.count);
        }
        s.vmem_sgpr_reads.set(sched_reg::kExec, 2);
      }
      if (valu) s.vmem_sgpr_reads.clear();
      if (in.cls == InstrClass::Wait && (in.wait.vm == 0 || in.wait.lgkm == 0 || in.wait.vs == 0)) s.vmem_sgpr_reads.clear();

      bool reads_exec = reads_exec_implicitly(in.cls) || any_overlap(uses, sgprs(sched_reg::kExec, 2));
      if (!valu && reads_exec) s.nonvalu_exec_read = true;
      if (valu) {
        for (const RegRange& d : defs) {
          if (d.file == RegFile::Sgpr) s.nonvalu_exec_read = false;
        }
      }

      if (in.cls == InstrClass::Smem) {
        for (const RegRange& u : uses) {
          if (u.file == RegFile::Sgpr) s.smem_sgpr_reads.set(u.first, u.count);
        }
      }
      if (in.cls == InstrClass::Salu && in.def_count > 0) s.smem_sgpr_reads.clear();
      if (in.cls == InstrClass::Wait && in.wait.lgkm == 0) s.smem_sgpr_reads.clear();

      if (in.cls == InstrClass::Wait && in.wait.vs == 0) s.has_vmem = s.has_ds = s.branch_after_vmem = s.branch_after_ds = false;
      if (is_branch(in)) {
        s.branch_after_vmem |= s.has_vmem;
        s.branch_after_ds |= s.has_ds;
      }
      if (vmem_like(in.cls)) s.has_vmem = true;
      if (in.cls == InstrClass::Ds) s.has_ds = true;
    }
    if (at_least(t_, GfxLevel::Gfx10) && valu) s.vcmpx = (in.flags & kVcmpx) != 0;

    // ---- GFX11+ flag hazards
    if (at_least(t_, GfxLevel::Gfx11)) {
      if (in.cls == InstrClass::Wmma) {
        s.wmma_last = true;
        s.wmma_unknown = false;
        s.wmma_def_count = 0;
        for (const RegRange& d : defs) {
          if (s.wmma_def_count < 4) s.wmma_defs[s.wmma_def_count++] = d;
        }
      } else if (valu) {
        s.wmma_last = false;
        s.wmma_unknown = false;
        s.wmma_def_count = 0;
      }
      if (vmem_like(in.cls)) {
        for (const RegRange& u : uses) {
          if (u.file == RegFile::Vgpr) s.vmem_vgpr_reads.set(u.first, u.count);
        }
      }
      if (in.cls == InstrClass::Wait) {
        const bool gfx12 = at_least(t_, GfxLevel::Gfx12);
        const bool drained = gfx12 ? (in.wait.load == 0 && in.wait.store == 0 && (in.wait.sample == 0 || t_.level == GfxLevel::Gfx12_5) &&
                                      (in.wait.bvh == 0 || t_.level == GfxLevel::Gfx12_5))
                                   : (in.wait.vm == 0 && in.wait.vs == 0);
        if (drained) s.vmem_vgpr_reads.clear();
      }
    }
    if (t_.level == GfxLevel::Gfx11 && valu) {
      uint32_t keep = 0;
      for (uint32_t i = 0; i < s.trans_count; ++i) {
        TransWrite w = s.trans[i];
        ++w.valu_since;
        if ((in.flags & kTrans) != 0) ++w.trans_since;
        if (w.valu_since >= 6 || w.trans_since >= 2) continue;
        s.trans[keep++] = w;
      }
      s.trans_count = keep;
      if ((in.flags & kTrans) != 0) {
        for (const RegRange& d : defs) {
          if (d.file != RegFile::Vgpr) continue;
          if (s.trans_count < kMaxTrans) {
            s.trans[s.trans_count++] = TransWrite{d.first, d.count, 0, 0};
          } else {
            s.trans[0] = TransWrite{0, sched_reg::kVectorCount, 0, 0};
            s.trans_count = 1;
          }
        }
      }
    }
    if (gfx11_family(t_) && o_.wave64) {
      if (in.cls == InstrClass::Salu && writes_exec) {
        s.pf_armed = s.pf_valu_recent > 0;
        s.pf_valus_after = 0;
      }
      if (valu) {
        if (s.pf_armed) {
          ++s.pf_valus_after;
          if (s.pf_valus_after > 7) s.pf_armed = false;
        }
        if (s.pf_valu_recent < 255) ++s.pf_valu_recent;
      }
    }
    const bool mask_hazard = gfx11_family(t_) && o_.wave64;
    const bool read_hazard = t_.level == GfxLevel::Gfx12;
    if (mask_hazard || read_hazard) {
      if (read_hazard) {
        // SALU writes are tracked for 10 SALU or 11 VALU instructions.
        for (uint32_t r = 0; r < 128; ++r) {
          if (!s.written_salu.any(r, 1)) continue;
          if (in.cls == InstrClass::Salu && s.salu_age_salu[r] < 255) ++s.salu_age_salu[r];
          if (valu && s.salu_age_valu[r] < 255) ++s.salu_age_valu[r];
          if (s.salu_age_salu[r] >= 10 || s.salu_age_valu[r] >= 11) s.written_salu.w[r >> 6] &= ~(1ull << (r & 63));
        }
      }
      if (valu) {
        for (const RegRange& u : uses) {
          if (u.file == RegFile::Sgpr && (read_hazard || u.role == RegRole::LaneMask)) s.mask_read.set(u.first, u.count);
        }
      }
      if (valu || in.cls == InstrClass::Salu) {
        for (const RegRange& d : defs) {
          if (d.file != RegFile::Sgpr) continue;
          for (uint32_t r = d.first; r < uint32_t{d.first} + d.count && r < 128; ++r) {
            if (!s.mask_read.any(r, 1)) continue;
            if (in.cls == InstrClass::Salu) {
              s.written_salu.set(r, 1);
              s.salu_age_salu[r] = 0;
              s.salu_age_valu[r] = 0;
            } else if (r == sched_reg::kVcc || r == sched_reg::kVcc + 1u) {
              s.written_vcc.set(r, 1);
            } else {
              s.written_valu.set(r, 1);
            }
          }
        }
      }
    }
  }

  IsaTarget t_;
  HazardOptions o_;
  uint8_t max_states_;
};

}  // namespace

const char* sched_status_name(SchedStatus status) {
  switch (status) {
    case SchedStatus::Ok: return "ok";
    case SchedStatus::OutOfMemory: return "out of memory";
    case SchedStatus::BadInstruction: return "bad instruction";
    case SchedStatus::NotOnTarget: return "not on target";
    case SchedStatus::SizeMismatch: return "size mismatch";
    case SchedStatus::NotConverged: return "not converged";
    case SchedStatus::PcRelative: return "PC-relative code";
    case SchedStatus::BadCode: return "bad code";
  }
  return "?";
}

bool mfma_sched_info(const IsaTarget& target, uint8_t opcode, bool scaled, SchedInstr* out) {
  uint8_t bit = 0;
  switch (target.cdna) {
    case Cdna::Gfx908: bit = kCdnaGfx908; break;
    case Cdna::Gfx90a: bit = kCdnaGfx90a; break;
    case Cdna::Gfx942: bit = kCdnaGfx942; break;
    case Cdna::Gfx950: bit = kCdnaGfx950; break;
    case Cdna::None: return false;
  }
  const CdnaMatrixRow* row = find_cdna_matrix(opcode, bit, scaled);
  if (!row) [[unlikely]] return false;
  out->cls = InstrClass::Mfma;
  out->mfma_kind = row->kind;
  out->mfma_passes = row->passes;
  return true;
}

SchedStatus compute_waits(allocators::IAllocator& allocator, const IsaTarget& target, ArrayView<const SchedInstr> code,
                          ArrayView<WaitCounts> before) {
  if (before.size() != code.size()) [[unlikely]] return SchedStatus::SizeMismatch;
  const SchedStatus valid = validate(target, code);
  if (valid != SchedStatus::Ok) [[unlikely]] return valid;
  List<uint8_t> is_target(allocator);
  if (!mark_targets(code, is_target)) [[unlikely]] return SchedStatus::OutOfMemory;
  WaitTracker tracker(allocator, target);
  for (uint64_t i = 0; i < code.size(); ++i) {
    if (!tracker.step(code[i], is_target[i] != 0, &before[i])) [[unlikely]] return SchedStatus::OutOfMemory;
  }
  return SchedStatus::Ok;
}

SchedStatus compute_hazards(allocators::IAllocator& allocator, const IsaTarget& target, const HazardOptions& options,
                            ArrayView<const SchedInstr> code, ArrayView<HazardFix> before) {
  if (before.size() != code.size()) [[unlikely]] return SchedStatus::SizeMismatch;
  const SchedStatus valid = validate(target, code);
  if (valid != SchedStatus::Ok) [[unlikely]] return valid;
  if (code.empty()) return SchedStatus::Ok;

  // One incoming state per branch target.
  List<uint32_t> slot_of(allocator);
  if (!slot_of.resize(code.size())) [[unlikely]] return SchedStatus::OutOfMemory;
  slot_of.view().fill(UINT32_MAX);
  uint32_t slots = 0;
  for (const SchedInstr& in : code) {
    if (is_branch(in) && slot_of[in.branch_target] == UINT32_MAX) slot_of[in.branch_target] = slots++;
  }
  List<HazardState> incoming(allocator);
  List<uint8_t> reached(allocator);
  if (!incoming.resize(slots) || !reached.resize(slots)) [[unlikely]] return SchedStatus::OutOfMemory;
  reached.view().fill(0);
  List<HazardState> current_holder(allocator);   // the running state lives in allocated memory, not on the (kernel) stack
  if (!current_holder.resize(1)) [[unlikely]] return SchedStatus::OutOfMemory;
  HazardState& s = current_holder[0];

  const HazardPass pass(target, options);
  constexpr uint32_t kMaxIterations = 64;
  for (uint32_t iteration = 0; iteration < kMaxIterations; ++iteration) {
    s = HazardState();
    bool live = true;          // the previous instruction is reachable and falls through into this one
    bool changed = false;      // a backward branch brought a new state to a target already visited
    for (uint64_t i = 0; i < code.size(); ++i) {
      const SchedInstr& in = code[i];
      const uint32_t slot = slot_of[i];
      bool reachable = live;
      if (slot != UINT32_MAX && reached[slot] != 0) {
        if (live) (void)s.merge(incoming[slot]);
        else s = incoming[slot];
        reachable = true;
      } else if (!live) {
        s = HazardState();   // no predecessor seen (yet): a later iteration brings the state of a backward branch
      }
      if ((in.flags & kEntry) != 0 && i != 0) {
        s.make_unknown();
        reachable = true;
      }
      before[i] = pass.step(s, in);
      if (reachable && is_branch(in)) {
        const uint32_t target_slot = slot_of[in.branch_target];
        if (reached[target_slot] == 0) {
          incoming[target_slot] = s;
          reached[target_slot] = 1;
          if (in.branch_target <= i) changed = true;
        } else if (incoming[target_slot].merge(s) && in.branch_target <= i) {
          changed = true;
        }
      }
      live = reachable && falls_through(in);
    }
    if (!changed) return SchedStatus::Ok;
  }
  return SchedStatus::NotConverged;
}

void emit_hazard_fix(AmdIsaAssembler& code, const HazardFix& fix) {
  if (code.status() != EncodeStatus::Ok) return;
  const IsaTarget& t = code.target();
  emit_nops(code, fix.nops);
  if (fix.depctr != 0xFFFF) code.sopp(Sopp::s_waitcnt_depctr, fix.depctr);
  for (uint32_t i = 0; i < fix.v_nops; ++i) {
    const uint16_t opc = opcode_of(Vop1::v_nop, opcode_column(t.level));
    if (opc == kNo) [[unlikely]] {
      code.set_error(EncodeStatus::NotOnTarget);
      return;
    }
    code.emit(0x7E000000u | uint32_t{opc} << 9);   // VOP1 v_nop: vdst 0, src0 0, as LLVM encodes it
  }
  if (fix.v_mov_v0) code.vop1(Vop1::v_mov_b32, vgpr(0), vgpr(0));
  if (fix.s_mov_null) code.sop1(Sop1::s_mov_b32, null(), inline_int(0));
  if (fix.vscnt0) code.sopk(Sopk::s_waitcnt_vscnt, null(), 0);
}

namespace {
// s_branch and the s_cbranch_* instructions (consecutive in the Sopp enumeration), and s_call_b64: simm16 is relative to the next PC.
bool pc_relative_branch(const DecodedInstruction& d) {
  if (d.format == Format::Sopp) {
    return d.index >= static_cast<uint16_t>(Sopp::s_branch) && d.index <= static_cast<uint16_t>(Sopp::s_cbranch_vccz);
  }
  return d.format == Format::Sopk && d.index == static_cast<uint16_t>(Sopk::s_call_b64);
}
}  // namespace

SchedStatus fix_branch_offset_bug(const IsaTarget& target, ArrayView<const uint32_t> code, List<uint32_t>& out) {
  out.clear();
  if (!out.append(code)) [[unlikely]] return SchedStatus::OutOfMemory;
  const bool affected = gfx10_family(target);
  const uint16_t nop = opcode_of(Sopp::s_nop, opcode_column(target.level));
  // Each pass inserts at most one s_nop; the program cannot need more than one per branch.
  for (uint64_t pass = 0; pass <= code.size(); ++pass) {
    uint64_t at = 0;
    uint64_t insert_after = UINT64_MAX;
    // First walk: decode, refuse PC-relative code, find the first branch with offset 0x3F.
    while (at < out.count()) {
      DecodedInstruction d;
      if (decode_instruction(target, out.view().subview(at), &d) != DecodeStatus::Ok) [[unlikely]] return SchedStatus::BadCode;
      if (d.format == Format::Sop1 && (d.index == static_cast<uint16_t>(Sop1::s_getpc_b64) ||
                                       d.index == static_cast<uint16_t>(Sop1::s_get_pc_i64))) [[unlikely]] {
        return SchedStatus::PcRelative;
      }
      const bool branch = pc_relative_branch(d);
      if (affected && branch && insert_after == UINT64_MAX && (out[at] & 0xFFFFu) == 0x3Fu) insert_after = at + 1;
      at += d.dwords;
    }
    if (insert_after == UINT64_MAX) return SchedStatus::Ok;
    // Re-target every branch across the insertion point, then insert the s_nop.
    const auto moved = [&](int64_t position) { return position >= static_cast<int64_t>(insert_after) ? position + 1 : position; };
    at = 0;
    while (at < out.count()) {
      DecodedInstruction d;
      if (decode_instruction(target, out.view().subview(at), &d) != DecodeStatus::Ok) [[unlikely]] return SchedStatus::BadCode;
      const bool branch = pc_relative_branch(d);
      if (branch) {
        const int64_t source = static_cast<int64_t>(at);
        const int64_t dest = source + 1 + static_cast<int16_t>(out[at] & 0xFFFFu);
        if (dest < 0 || dest > static_cast<int64_t>(out.count())) [[unlikely]] return SchedStatus::BadCode;
        const int64_t offset = moved(dest) - (moved(source) + 1);
        if (offset < INT16_MIN || offset > INT16_MAX) [[unlikely]] return SchedStatus::BadCode;
        out[at] = (out[at] & 0xFFFF0000u) | static_cast<uint16_t>(offset);
      }
      at += d.dwords;
    }
    if (!out.resize(out.count() + 1)) [[unlikely]] return SchedStatus::OutOfMemory;
    for (uint64_t i = out.count() - 1; i > insert_after; --i) out[i] = out[i - 1];
    out[insert_after] = 0xBF800000u | uint32_t{nop} << 16;   // SOPP s_nop 0
  }
  return SchedStatus::BadCode;
}

bool export_priority_required(const IsaTarget& target) { return target.level == GfxLevel::Gfx11_5; }

void emit_export_priority_prologue(AmdIsaAssembler& code) {
  if (!export_priority_required(code.target())) [[unlikely]] {
    code.set_error(EncodeStatus::NotOnTarget);
    return;
  }
  code.sopp(Sopp::s_setprio, 2);
}

void emit_export_priority_epilogue(AmdIsaAssembler& code) {
  if (!export_priority_required(code.target())) [[unlikely]] {
    code.set_error(EncodeStatus::NotOnTarget);
    return;
  }
  code.sopp(Sopp::s_setprio, 0);
  WaitCounts w;
  w.exp = 0;
  emit_wait(code, w);
  code.sopp(Sopp::s_nop, 0);
  code.sopp(Sopp::s_nop, 0);
  code.sopp(Sopp::s_setprio, 2);
}

}  // namespace hardware::amd_isa
