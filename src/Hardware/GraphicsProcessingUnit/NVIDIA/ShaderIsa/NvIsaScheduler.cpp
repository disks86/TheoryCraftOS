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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/ShaderIsa/NvIsaScheduler.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/ShaderIsa/NvIsaLatency.hpp"

namespace hardware::nv_isa {
namespace {

// One slot per register the scheduler tracks: GPRs, uniform GPRs, predicates, uniform predicates, the carry flag.
constexpr uint32_t kGprBase = 0, kUGprBase = 256, kPredBase = 512, kUPredBase = 520, kCarrySlot = 528, kRegSlots = 529;
constexpr uint32_t kGuardSrc = kSchedSrcs;     // source index given for a guard read (the tables' "any other source")
constexpr uint32_t kKeplerTexDepBarCycles = 5;  // what codegen reads back from the 0xc2 byte
constexpr uint32_t kKeplerSyncCycles = 16;      // the 0x00 long wait: 16 cycles (NAK) or 32 (envytools); the shorter is assumed
constexpr uint32_t kMaxTexDepBar = 62;
constexpr int32_t kNoWriter = -1;

uint32_t slot_base(SchedFile file) {
  switch (file) {
    case SchedFile::Gpr: return kGprBase;
    case SchedFile::UGpr: return kUGprBase;
    case SchedFile::Pred: return kPredBase;
    case SchedFile::UPred: return kUPredBase;
    case SchedFile::Carry: return kCarrySlot;
    default: return kRegSlots;
  }
}

// Calls f(slot, file) for every tracked register of `reg` (zero registers and convergence barriers carry no dependency here).
template <class F>
void for_each_slot(const SchedReg& reg, const RegisterFiles& files, F&& f) {
  if (reg.count == 0 || reg.file == SchedFile::None || reg.file == SchedFile::Barrier) return;
  const uint32_t base = slot_base(reg.file);
  for (uint32_t i = 0; i < reg.count; ++i) {
    const uint32_t r = uint32_t{reg.first} + i;
    if (reg.file == SchedFile::Gpr && r == files.zero_register) continue;
    if (reg.file == SchedFile::UGpr && r == files.uniform_zero) continue;
    if ((reg.file == SchedFile::Pred || reg.file == SchedFile::UPred) && r == 7) continue;
    f(base + (reg.file == SchedFile::Carry ? 0 : r), reg.file);
  }
}

bool reg_valid(const SchedReg& reg, const RegisterFiles& files) {
  if (reg.count == 0) return true;
  const uint32_t end = uint32_t{reg.first} + reg.count;
  switch (reg.file) {
    case SchedFile::None: return false;
    case SchedFile::Gpr: return end <= 256;
    case SchedFile::UGpr: return files.uniform_gprs != 0 && end <= 256;
    case SchedFile::Pred: return end <= 8;
    case SchedFile::UPred: return files.uniform_gprs != 0 && end <= 8;
    case SchedFile::Carry: return reg.first == 0 && reg.count == 1;
    case SchedFile::Barrier: return files.barriers != 0 && end <= files.barriers;
  }
  return false;
}

bool is_branch_like(SchedOp op) {
  return op == SchedOp::Bra || op == SchedOp::Exit || op == SchedOp::Sync || op == SchedOp::Brk || op == SchedOp::Cont;
}

bool is_control_flow(SchedOp op) {
  switch (op) {
    case SchedOp::Bra: case SchedOp::Exit: case SchedOp::Sync: case SchedOp::Brk: case SchedOp::Cont: case SchedOp::Kill: case SchedOp::BSync:
    case SchedOp::Break:
      return true;
    default:
      return false;
  }
}

bool is_texture(SchedOp op) {
  return op == SchedOp::Tex || op == SchedOp::Tld || op == SchedOp::Tld4 || op == SchedOp::Tmml || op == SchedOp::Txd || op == SchedOp::Txq;
}

SchedReg guard_reg(const SchedInstr& i) {
  if (!i.has_guard()) return SchedReg{};
  return i.guard_uniform ? SchedReg::upred(i.guard) : SchedReg::pred(i.guard);
}

constexpr uint8_t kWaitsOnPrevious = 1;

struct Item {
  uint32_t instruction = ScheduledInstr::kNop;
  uint32_t block = 0;
  uint8_t texdepbar = 0;
  uint8_t flags = 0;
  ControlFields control;
};

struct RegScoreboards {
  int8_t write_sb = -1;
  uint8_t read_mask = 0;
  uint32_t write_gen = 0;
  uint32_t read_gen[kScoreboards] = {};
};

struct RegTime {
  int32_t writer = kNoWriter;   // item index of the last write in the block
  int32_t writer_cycle = 0;
  uint8_t writer_dst = 0;
  int32_t read_floor = 0;       // a reader may issue at or after this cycle
  int32_t write_floor = 0;      // a writer may issue at or after this cycle
};

class Scheduler {
 public:
  Scheduler(const Generation& generation, ArrayView<const SchedInstr> program, ArrayView<const SchedBlock> blocks, ScheduleMode mode,
            List<ScheduledInstr>& out, List<uint32_t>& block_starts, allocators::IAllocator& allocator)
      : allocator_(allocator), generation_(generation), model_(generation), files_(register_files(generation)), program_(program), blocks_(blocks), mode_(mode),
        out_(out), block_starts_(block_starts), items_(allocator), block_first_item_(allocator), need_write_sb_(allocator),
        need_read_sb_(allocator), predecessors_(allocator), entry_(allocator), cycles_(allocator), regs_sb_(allocator), regs_time_(allocator) {}

  ScheduleError run() {
    if (!model_.scheduled()) [[unlikely]] return ScheduleError::NotScheduled;
    if (!validate()) [[unlikely]] return ScheduleError::BadProgram;
    if (!later_uses() || !build_items()) [[unlikely]] return ScheduleError::OutOfMemory;
    if (!timing()) [[unlikely]] return ScheduleError::OutOfMemory;
    if (!emit()) [[unlikely]] return ScheduleError::OutOfMemory;
    return ScheduleError::None;
  }

 private:
  bool validate() {
    uint64_t next = 0;
    for (const SchedBlock& b : blocks_) {
      if (b.first != next || b.count == 0 || b.count > program_.size() - next) return false;
      next += b.count;
      for (const uint32_t s : b.successors)
        if (s != kNoBlock && s >= blocks_.size()) return false;
    }
    if (next != program_.size()) return false;
    for (const SchedInstr& i : program_) {
      if (static_cast<uint8_t>(i.op) >= static_cast<uint8_t>(SchedOp::Count)) return false;
      for (const SchedReg& r : i.dst)
        if (!reg_valid(r, files_)) return false;
      for (const SchedReg& r : i.src)
        if (!reg_valid(r, files_)) return false;
      if (i.has_guard() && (i.guard > 7 || (i.guard_uniform && files_.uniform_gprs == 0))) return false;
    }
    return true;
  }

  // Step 1's "later": a backward scan for later readers and writers of every register, everything counting as later when a branch at or
  // after the instruction can bring control back to it.
  bool later_uses() {
    if (!need_write_sb_.resize(program_.size()) || !need_read_sb_.resize(program_.size()) || !predecessors_.resize(blocks_.size())) return false;
    for (uint32_t& p : predecessors_.view()) p = 0;
    for (const SchedBlock& b : blocks_)
      for (const uint32_t s : b.successors)
        if (s != kNoBlock) ++predecessors_[s];
    List<uint8_t> read_later(items_allocator()), written_later(items_allocator());
    if (!read_later.resize(kRegSlots) || !written_later.resize(kRegSlots)) return false;
    for (uint8_t& v : read_later.view()) v = 0;
    for (uint8_t& v : written_later.view()) v = 0;
    uint64_t min_target_after = blocks_.size();
    for (uint64_t bi = blocks_.size(); bi-- > 0;) {
      const SchedBlock& b = blocks_[bi];
      for (const uint32_t s : b.successors)
        if (s != kNoBlock && s < min_target_after) min_target_after = s;
      const bool loop = min_target_after <= bi;
      for (uint64_t k = b.count; k-- > 0;) {
        const uint64_t idx = b.first + k;
        const SchedInstr& in = program_[idx];
        bool w = loop, r = loop;
        for (const SchedReg& d : in.dst) for_each_slot(d, files_, [&](uint32_t s, SchedFile) { w = w || read_later[s] != 0 || written_later[s] != 0; });
        for (const SchedReg& src : in.src) for_each_slot(src, files_, [&](uint32_t s, SchedFile) { r = r || written_later[s] != 0; });
        for_each_slot(guard_reg(in), files_, [&](uint32_t s, SchedFile) { r = r || written_later[s] != 0; });
        need_write_sb_[idx] = w ? 1 : 0;
        need_read_sb_[idx] = r ? 1 : 0;
        for (const SchedReg& d : in.dst) for_each_slot(d, files_, [&](uint32_t s, SchedFile) { written_later[s] = 1; });
        for (const SchedReg& src : in.src) for_each_slot(src, files_, [&](uint32_t s, SchedFile) { read_later[s] = 1; });
        for_each_slot(guard_reg(in), files_, [&](uint32_t s, SchedFile) { read_later[s] = 1; });
      }
    }
    return true;
  }

  allocators::IAllocator& items_allocator() { return allocator_; }

  // --- pass 2: items (instructions, Kepler TEXDEPBARs) with scoreboards and waits -------------------------------------------------------

  bool push_item(uint32_t instruction, uint32_t block, uint8_t texdepbar) {
    Item item;
    item.instruction = instruction;
    item.block = block;
    item.texdepbar = texdepbar;
    return items_.push_back(item);
  }

  bool build_items() {
    if (!block_first_item_.resize(blocks_.size() + 1)) return false;
    if (model_.uses_scoreboards()) {
      if (!regs_sb_.resize(kRegSlots)) return false;
      for (RegScoreboards& r : regs_sb_.view()) r = RegScoreboards{};
    }
    // Kepler's texture queue: issue numbers of the texture results still in flight, per GPR.
    List<uint32_t> texture_of(items_allocator());
    if (!texture_of.resize(256)) return false;
    for (uint32_t& t : texture_of.view()) t = 0;
    uint32_t issued = 0, retired = 0;
    uint8_t serial_used = 0;

    for (uint32_t bi = 0; bi < blocks_.size(); ++bi) {
      const SchedBlock& b = blocks_[bi];
      block_first_item_[bi] = static_cast<uint32_t>(items_.count());
      for (uint32_t k = 0; k < b.count; ++k) {
        const uint32_t idx = b.first + k;
        const SchedInstr& in = program_[idx];
        const bool last = k + 1 == b.count;
        if (model_.family() == LatencyFamily::Kepler) {
          // TEXDEPBAR before the first use of a texture result.
          uint32_t newest_needed = 0;
          auto need = [&](const SchedReg& reg) {
            if (reg.file != SchedFile::Gpr) return;
            for_each_slot(reg, files_, [&](uint32_t s, SchedFile) {
              const uint32_t t = texture_of[s - kGprBase];
              if (t > retired && t > newest_needed) newest_needed = t;
            });
          };
          for (const SchedReg& r : in.src) need(r);
          for (const SchedReg& r : in.dst) need(r);
          // Leaving the block with texture results outstanding: wait for all of them before the control transfer (or at the end).
          // (The merge test is made after this instruction, which may itself be a texture fetch.)
          bool drain_before = false, drain_after = false;
          if (last) {
            bool merge = false;
            for (const uint32_t s : b.successors)
              if (s != kNoBlock && (s != bi + 1 || predecessors_[s] > 1)) merge = true;
            if (is_control_flow(in.op)) drain_before = issued > retired;
            else drain_after = merge;
          }
          if (drain_before) newest_needed = issued;
          if (newest_needed != 0) {
            uint32_t n = issued - newest_needed;
            n = n > kMaxTexDepBar ? kMaxTexDepBar : n;
            if (!push_item(ScheduledInstr::kTexDepBar, bi, static_cast<uint8_t>(n))) return false;
            retired = issued - n;
          }
          if (!push_item(idx, bi, 0)) return false;
          if (is_texture(in.op)) {
            ++issued;
            for (const SchedReg& r : in.dst)
              if (r.file == SchedFile::Gpr) for_each_slot(r, files_, [&](uint32_t s, SchedFile) { texture_of[s - kGprBase] = issued; });
          }
          if (drain_after && issued > retired) {
            if (!push_item(ScheduledInstr::kTexDepBar, bi, 0)) return false;
            retired = issued;
          }
          continue;
        }
        if (!push_item(idx, bi, 0)) return false;
        Item& item = items_[items_.count() - 1];
        if (mode_ == ScheduleMode::Serial) serial(item, in, serial_used);
        else scoreboards(item, in, idx);
      }
    }
    block_first_item_[blocks_.size()] = static_cast<uint32_t>(items_.count());
    return true;
  }

  void serial(Item& item, const SchedInstr& in, uint8_t& used) {
    ControlFields& c = item.control;
    if (in.op == SchedOp::Bar || in.op == SchedOp::BClear || in.op == SchedOp::BSSy || in.op == SchedOp::BSync) {
      c.yield = true;
      return;
    }
    if (is_branch_like(in.op)) {
      c.wait_mask = 0x3f;
      used = 0;   // every scoreboard has been waited for
      return;
    }
    c.wait_mask = used;
    bool has_dst = false, has_src = in.has_guard();
    for (const SchedReg& d : in.dst) has_dst = has_dst || d.count != 0;
    for (const SchedReg& s : in.src) has_src = has_src || s.count != 0;
    if (has_dst) c.write_barrier = 0;
    if (has_src) c.read_barrier = 1;
    used = static_cast<uint8_t>(used | (has_dst ? 1u : 0u) | (has_src ? 2u : 0u));
    c.yield = LatencyModel::sets_yield(in.op);
  }

  bool live(uint32_t sb, uint32_t gen) const { return busy_[sb] && gen_[sb] == gen; }

  void release(uint8_t mask) {
    for (uint32_t s = 0; s < kScoreboards; ++s)
      if ((mask >> s) & 1) {
        busy_[s] = false;
        ++gen_[s];
      }
  }

  // Takes a free scoreboard, or frees the one allocated longest ago (the instruction waits on it). `avoid`: a scoreboard this instruction
  // already took.
  uint8_t allocate(uint8_t& wait, int8_t avoid) {
    int32_t pick = -1;
    for (uint32_t s = 0; s < kScoreboards && pick < 0; ++s)
      if (!busy_[s] && static_cast<int32_t>(s) != avoid) pick = static_cast<int32_t>(s);
    if (pick < 0) {
      uint64_t oldest = ~uint64_t{0};
      for (uint32_t s = 0; s < kScoreboards; ++s)
        if (static_cast<int32_t>(s) != avoid && stamp_[s] < oldest) {
          oldest = stamp_[s];
          pick = static_cast<int32_t>(s);
        }
      wait = static_cast<uint8_t>(wait | (1u << pick));
      release(static_cast<uint8_t>(1u << pick));
    }
    busy_[pick] = true;
    stamp_[pick] = ++clock_;
    setter_[pick] = static_cast<uint32_t>(items_.count() - 1);
    return static_cast<uint8_t>(pick);
  }

  void scoreboards(Item& item, const SchedInstr& in, uint32_t idx) {
    ControlFields& c = item.control;
    uint8_t wait = 0;
    auto reads = [&](uint32_t s, SchedFile) {
      const RegScoreboards& r = regs_sb_[s];
      if (r.write_sb >= 0 && live(static_cast<uint32_t>(r.write_sb), r.write_gen)) wait = static_cast<uint8_t>(wait | (1u << r.write_sb));
    };
    auto writes = [&](uint32_t s, SchedFile f) {
      reads(s, f);
      const RegScoreboards& r = regs_sb_[s];
      for (uint32_t sb = 0; sb < kScoreboards; ++sb)
        if (((r.read_mask >> sb) & 1) && live(sb, r.read_gen[sb])) wait = static_cast<uint8_t>(wait | (1u << sb));
    };
    for (const SchedReg& src : in.src) for_each_slot(src, files_, reads);
    for_each_slot(guard_reg(in), files_, reads);
    for (const SchedReg& d : in.dst) for_each_slot(d, files_, writes);
    if (is_branch_like(in.op))
      for (uint32_t s = 0; s < kScoreboards; ++s)
        if (busy_[s]) wait = static_cast<uint8_t>(wait | (1u << s));
    release(wait);

    int8_t write_sb = -1, read_sb = -1;
    if (model_.needs_scoreboards(in)) {
      bool has_dst = false, has_src = false;
      for (const SchedReg& d : in.dst) for_each_slot(d, files_, [&](uint32_t, SchedFile) { has_dst = true; });
      for (const SchedReg& s : in.src) for_each_slot(s, files_, [&](uint32_t, SchedFile) { has_src = true; });
      for_each_slot(guard_reg(in), files_, [&](uint32_t, SchedFile) { has_src = true; });
      if (has_dst && need_write_sb_[idx]) write_sb = static_cast<int8_t>(allocate(wait, -1));
      if (has_src && need_read_sb_[idx]) read_sb = static_cast<int8_t>(allocate(wait, write_sb));
    }
    // A wait on a scoreboard the instruction just before set needs one more cycle (6.4).
    const uint32_t me = static_cast<uint32_t>(items_.count() - 1);
    for (uint32_t s = 0; s < kScoreboards; ++s)
      if (((wait >> s) & 1) && me > 0 && last_setter_of_wait_[s] == me - 1) item.flags |= kWaitsOnPrevious;

    for (const SchedReg& d : in.dst)
      for_each_slot(d, files_, [&](uint32_t s, SchedFile) {
        RegScoreboards& r = regs_sb_[s];
        r.write_sb = write_sb;
        r.write_gen = write_sb >= 0 ? gen_[write_sb] : 0;
        r.read_mask = 0;
      });
    if (read_sb >= 0) {
      auto mark = [&](uint32_t s, SchedFile) {
        RegScoreboards& r = regs_sb_[s];
        r.read_mask = static_cast<uint8_t>(r.read_mask | (1u << read_sb));
        r.read_gen[read_sb] = gen_[read_sb];
      };
      for (const SchedReg& src : in.src) for_each_slot(src, files_, mark);
      for_each_slot(guard_reg(in), files_, mark);
    }
    for (uint32_t s = 0; s < kScoreboards; ++s) last_setter_of_wait_[s] = busy_[s] ? setter_[s] : kNoBlock;
    c.wait_mask = wait;
    c.write_barrier = write_sb >= 0 ? static_cast<uint8_t>(write_sb) : kNoBarrier;
    c.read_barrier = read_sb >= 0 ? static_cast<uint8_t>(read_sb) : kNoBarrier;
    c.yield = LatencyModel::sets_yield(in.op);
  }

  // --- pass 3: cycles ------------------------------------------------------------------------------------------------------------------

  // The least gap after an item before the next may issue.
  uint32_t min_gap(const Item& item) const {
    if (item.instruction == ScheduledInstr::kTexDepBar) return kKeplerTexDepBarCycles;
    const SchedInstr& in = program_[item.instruction];
    if (model_.family() == LatencyFamily::Kepler && in.op == SchedOp::Sync) return kKeplerSyncCycles;
    uint32_t e = model_.exec_latency(in);
    if (mode_ == ScheduleMode::Serial) return e > 2 ? e : 2;
    if (model_.needs_trailing_nop(in)) e += 2;
    return e;
  }

  int32_t at_least(int32_t a, int64_t b) const { return b > a ? static_cast<int32_t>(b) : a; }

  // Simulates one block from its entry state; fills cycles_ for its items and the exit residuals.
  void time_block(uint32_t bi, ArrayView<const uint8_t> entry_read, ArrayView<const uint8_t> entry_write, uint8_t* exit_read, uint8_t* exit_write) {
    ArrayView<RegTime> regs = regs_time_.view();
    for (uint32_t s = 0; s < kRegSlots; ++s) {
      regs[s] = RegTime{};
      regs[s].read_floor = entry_read[s];
      regs[s].write_floor = entry_write[s];
    }
    const uint32_t first = block_first_item_[bi], end = block_first_item_[bi + 1];
    int32_t prev_cycle = 0;
    for (uint32_t j = first; j < end; ++j) {
      const Item& item = items_[j];
      int32_t t = j == first ? 0 : prev_cycle + static_cast<int32_t>(min_gap(items_[j - 1]));
      if (item.flags & kWaitsOnPrevious) t = at_least(t, j == first ? 1 : int64_t{prev_cycle} + 2);
      if (item.instruction != ScheduledInstr::kTexDepBar && mode_ == ScheduleMode::Normal) {
        const SchedInstr& in = program_[item.instruction];
        auto raw_from = [&](uint32_t s, SchedFile f, const SchedInstr* reader, uint32_t src) {
          const RegTime& r = regs[s];
          t = at_least(t, r.read_floor);
          if (r.writer != kNoWriter)
            t = at_least(t, int64_t{r.writer_cycle} + model_.raw(program_[items_[static_cast<uint32_t>(r.writer)].instruction], r.writer_dst, f, reader, src));
        };
        for (uint32_t k = 0; k < kSchedSrcs; ++k) for_each_slot(in.src[k], files_, [&](uint32_t s, SchedFile f) { raw_from(s, f, &in, k); });
        for_each_slot(guard_reg(in), files_, [&](uint32_t s, SchedFile f) { raw_from(s, f, nullptr, 0); });
        if (generation_.sm == 30 && in.op == SchedOp::MemBar) {
          // SM 3.0: MEMBAR waits for every outstanding predicate and carry write.
          for (uint32_t p = 0; p < 7; ++p) raw_from(kPredBase + p, SchedFile::Pred, nullptr, 0);
          if (files_.carry) raw_from(kCarrySlot, SchedFile::Carry, nullptr, 0);
        }
        for (uint32_t d = 0; d < kSchedDsts; ++d)
          for_each_slot(in.dst[d], files_, [&](uint32_t s, SchedFile f) {
            const RegTime& r = regs[s];
            t = at_least(t, r.write_floor);
            if (r.writer != kNoWriter)
              t = at_least(t, int64_t{r.writer_cycle} + model_.waw(program_[items_[static_cast<uint32_t>(r.writer)].instruction], r.writer_dst, in, d, f));
          });
        // Record this instruction's reads and writes. Sources a read scoreboard covers need no fixed distance: the writer waits on it.
        const bool read_covered = item.control.read_barrier != kNoBarrier;
        for (uint32_t k = 0; k <= kSchedSrcs && !read_covered; ++k) {
          const SchedReg reg = k < kSchedSrcs ? in.src[k] : guard_reg(in);
          for_each_slot(reg, files_, [&](uint32_t s, SchedFile f) {
            regs[s].write_floor = at_least(regs[s].write_floor, int64_t{t} + model_.war_bound(in, k < kSchedSrcs ? k : kGuardSrc, f));
          });
        }
        for (uint32_t d = 0; d < kSchedDsts; ++d)
          for_each_slot(in.dst[d], files_, [&](uint32_t s, SchedFile f) {
            RegTime& r = regs[s];
            if (in.has_guard() && r.writer != kNoWriter) {
              // A guarded write may not happen: a later reader may still see the previous writer's value.
              r.read_floor = at_least(r.read_floor, int64_t{r.writer_cycle} +
                                                        model_.raw(program_[items_[static_cast<uint32_t>(r.writer)].instruction], r.writer_dst, f, nullptr, 0));
            }
            r.writer = static_cast<int32_t>(j);
            r.writer_cycle = t;
            r.writer_dst = static_cast<uint8_t>(d);
          });
      }
      cycles_[j] = t;
      prev_cycle = t;
    }
    const int32_t exit = prev_cycle + static_cast<int32_t>(min_gap(items_[end - 1]));
    auto residual = [&](int64_t ready) -> uint8_t {
      const int64_t r = ready - exit;
      return r <= 0 ? 0 : r > 255 ? 255 : static_cast<uint8_t>(r);
    };
    for (uint32_t s = 0; s < kRegSlots; ++s) {
      const RegTime& r = regs[s];
      int64_t read_ready = r.read_floor, write_ready = r.write_floor;
      if (r.writer != kNoWriter && mode_ == ScheduleMode::Normal) {
        const SchedFile f = s >= kCarrySlot ? SchedFile::Carry : s >= kUPredBase ? SchedFile::UPred : s >= kPredBase ? SchedFile::Pred
                          : s >= kUGprBase ? SchedFile::UGpr : SchedFile::Gpr;
        const SchedInstr& w = program_[items_[static_cast<uint32_t>(r.writer)].instruction];
        const int64_t a = int64_t{r.writer_cycle} + model_.raw(w, r.writer_dst, f, nullptr, 0);
        const int64_t b = int64_t{r.writer_cycle} + model_.waw_bound(w, r.writer_dst, f);
        read_ready = a > read_ready ? a : read_ready;
        write_ready = b > write_ready ? b : write_ready;
      }
      exit_read[s] = residual(read_ready);
      exit_write[s] = residual(write_ready);
    }
  }

  bool timing() {
    const uint64_t n = blocks_.size();
    if (!cycles_.resize(items_.count()) || !regs_time_.resize(kRegSlots) || !entry_.resize(n * kRegSlots * 2)) return false;
    for (uint8_t& v : entry_.view()) v = 0;
    List<uint8_t> exit(items_allocator());
    if (!exit.resize(kRegSlots * 2)) return false;
    // Fixpoint over the blocks: entry states only grow (merged by maximum) and are bounded, so this ends.
    bool changed = true;
    while (changed) {
      changed = false;
      for (uint32_t bi = 0; bi < n; ++bi) {
        ArrayView<const uint8_t> e = entry_.view().subview(uint64_t{bi} * kRegSlots * 2, kRegSlots * 2);
        time_block(bi, e.first(kRegSlots), e.subview(kRegSlots, kRegSlots), &exit[0], &exit[kRegSlots]);
        for (const uint32_t s : blocks_[bi].successors) {
          if (s == kNoBlock) continue;
          ArrayView<uint8_t> target = entry_.view().subview(uint64_t{s} * kRegSlots * 2, kRegSlots * 2);
          for (uint32_t k = 0; k < kRegSlots * 2; ++k)
            if (exit[k] > target[k]) {
              target[k] = exit[k];
              changed = true;
            }
        }
      }
    }
    return true;
  }

  // --- emission ------------------------------------------------------------------------------------------------------------------------

  bool push(uint32_t instruction, uint32_t stall, uint8_t texdepbar, const ControlFields& control) {
    ScheduledInstr e;
    e.instruction = instruction;
    e.stall = static_cast<uint8_t>(stall);
    e.texdepbar = texdepbar;
    e.control = control;
    if (model_.uses_scoreboards()) e.control.stall = static_cast<uint8_t>(stall);
    return out_.push_back(e);
  }

  bool nops(uint32_t cycles) {
    const uint32_t max = model_.max_stall();
    while (cycles > 0) {
      const uint32_t s = cycles > max ? max : cycles;
      if (!push(ScheduledInstr::kNop, s, 0, ControlFields{})) return false;
      cycles -= s;
    }
    return true;
  }

  bool emit() {
    const uint32_t max = model_.max_stall();
    for (uint32_t bi = 0; bi < blocks_.size(); ++bi) {
      if (!block_starts_.push_back(static_cast<uint32_t>(out_.count()))) return false;
      const uint32_t first = block_first_item_[bi], end = block_first_item_[bi + 1];
      if (cycles_[first] > 0 && !nops(static_cast<uint32_t>(cycles_[first]))) return false;
      for (uint32_t j = first; j < end; ++j) {
        const Item& item = items_[j];
        const uint32_t floor = min_gap(item);
        const uint32_t gap = j + 1 < end ? static_cast<uint32_t>(cycles_[j + 1] - cycles_[j]) : floor;
        if (item.instruction == ScheduledInstr::kTexDepBar) {
          if (!push(item.instruction, kKeplerTexDepBarCycles, item.texdepbar, item.control) || !nops(gap - kKeplerTexDepBarCycles)) return false;
          continue;
        }
        const SchedInstr& in = program_[item.instruction];
        if (model_.family() == LatencyFamily::Kepler && in.op == SchedOp::Sync) {
          if (!push(item.instruction, kKeplerSyncCycles, 0, item.control)) return false;   // the long-wait byte; nothing follows in the block
          continue;
        }
        if (mode_ == ScheduleMode::Normal && model_.needs_trailing_nop(in)) {
          // The instruction keeps its execution latency, then the NOP with at least two cycles takes the rest of the gap.
          const uint32_t e = model_.exec_latency(in);
          if (!push(item.instruction, e, 0, item.control)) return false;
          const uint32_t rest = gap - e;
          const uint32_t nop = rest > max ? max : rest;
          if (!push(ScheduledInstr::kNop, nop, 0, ControlFields{}) || !nops(rest - nop)) return false;
          continue;
        }
        const uint32_t s = gap > max ? max : gap;
        if (!push(item.instruction, s, 0, item.control) || !nops(gap - s)) return false;
      }
    }
    return true;
  }

  allocators::IAllocator& allocator_;
  const Generation generation_;
  const LatencyModel model_;
  const RegisterFiles files_;
  ArrayView<const SchedInstr> program_;
  ArrayView<const SchedBlock> blocks_;
  ScheduleMode mode_;
  List<ScheduledInstr>& out_;
  List<uint32_t>& block_starts_;
  List<Item> items_;
  List<uint32_t> block_first_item_;
  List<uint8_t> need_write_sb_, need_read_sb_;
  List<uint32_t> predecessors_;
  List<uint8_t> entry_;
  List<int32_t> cycles_;
  List<RegScoreboards> regs_sb_;
  List<RegTime> regs_time_;
  bool busy_[kScoreboards] = {};
  uint32_t gen_[kScoreboards] = {};
  uint64_t stamp_[kScoreboards] = {};
  uint32_t setter_[kScoreboards] = {};
  uint32_t last_setter_of_wait_[kScoreboards] = {kNoBlock, kNoBlock, kNoBlock, kNoBlock, kNoBlock, kNoBlock};
  uint64_t clock_ = 0;
};

}  // namespace

ScheduleError schedule_program(const Generation& generation, ArrayView<const SchedInstr> program, ArrayView<const SchedBlock> blocks,
                               ScheduleMode mode, allocators::IAllocator& allocator, List<ScheduledInstr>& out, List<uint32_t>& block_starts) {
  out.clear();
  block_starts.clear();
  Scheduler scheduler(generation, program, blocks, mode, out, block_starts, allocator);
  const ScheduleError error = scheduler.run();
  if (error != ScheduleError::None) [[unlikely]] {
    out.clear();
    block_starts.clear();
  }
  return error;
}

bool kepler_schedule_byte(const ScheduledInstr& entry, ArrayView<const SchedInstr> program, uint8_t* out) {
  if (entry.instruction == ScheduledInstr::kTexDepBar) {
    *out = kKeplerTexBar;
    return true;
  }
  bool attribute_store = false;
  if (entry.instruction != ScheduledInstr::kNop) {
    if (entry.instruction >= program.size()) [[unlikely]] return false;
    const SchedOp op = program[entry.instruction].op;
    if (op == SchedOp::Sync) {
      *out = kKeplerLongWait;
      return true;
    }
    attribute_store = op == SchedOp::ASt;
  }
  return kepler_stall_byte(entry.stall, attribute_store, out);
}

}  // namespace hardware::nv_isa
