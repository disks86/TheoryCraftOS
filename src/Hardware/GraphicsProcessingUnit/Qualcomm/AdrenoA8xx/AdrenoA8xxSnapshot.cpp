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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA8xx/AdrenoA8xxSnapshot.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA8xx/AdrenoA8xxPower.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA8xx/AdrenoA8xxRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuAccess.hpp"

namespace hardware::adreno_a8xx {

namespace sf = snapshot_format;
using snapshot::ClusterEntry;
using snapshot::IndexedEntry;
using snapshot::ListEntry;
using snapshot::Range;
using snapshot::RangeList;
using snapshot::Region;

const char* snapshot_status_name(SnapshotStatus status) {
  switch (status) {
    case SnapshotStatus::Ok: return "ok";
    case SnapshotStatus::Truncated: return "truncated";
    case SnapshotStatus::BadInput: return "incomplete device description";
    case SnapshotStatus::GxOff: return "GX is off";
    case SnapshotStatus::NoVote: return "the GMU did not grant the GPU vote";
  }
  return "?";
}

const snapshot::FamilyTables& snapshot_family(const ChipInfo& chip) {
  switch (chip.kgsl_minor) {
    case 0: return snapshot::kFamily80;
    case 3: return snapshot::kFamily83;
    default: return snapshot::kFamily82;
  }
}

namespace {

// Debug-bus registers relative to the start of DBGC / CX_DBGC (the two blocks share the layout: section 15 "Debug bus" step 1).
inline constexpr uint32_t kSelA = reg::cx_dbgc::kCfgDbgbusSelA, kSelD = reg::cx_dbgc::kCfgDbgbusSelD;
inline constexpr uint32_t kCntlt = reg::cx_dbgc::kCfgDbgbusCntlt, kCntlm = reg::cx_dbgc::kCfgDbgbusCntlm, kOpl = reg::cx_dbgc::kCfgDbgbusOpl;
inline constexpr uint32_t kIvtl0 = reg::cx_dbgc::kCfgDbgbusIvtl0, kMaskl0 = reg::cx_dbgc::kCfgDbgbusMaskl0;
inline constexpr uint32_t kBytel0 = reg::cx_dbgc::kCfgDbgbusBytel0, kBytel1 = reg::cx_dbgc::kCfgDbgbusBytel1;
inline constexpr uint32_t kIdx = reg::cx_dbgc::kCfgDbgbusIdx, kOver = reg::cx_dbgc::kCfgDbgbusOver;
inline constexpr uint32_t kTraceBuf1 = reg::cx_dbgc::kCfgDbgbusTraceBuf1, kTraceBuf2 = reg::cx_dbgc::kCfgDbgbusTraceBuf2;
inline constexpr uint32_t kTraceBuf3 = reg::cx_dbgc::kCfgDbgbusTraceBuf3;
static_assert(reg::gpu::kDbgcCfgDbgbusOver - kGxDbgcFirstRegister == kOver, "DBGC and CX_DBGC share the layout");
static_assert(reg::gpu::kDbgcCfgDbgbusTraceBuf1 - kGxDbgcFirstRegister == kTraceBuf1, "DBGC and CX_DBGC share the layout");
static_assert(reg::gpu::kDbgcCfgDbgbusIdx - kGxDbgcFirstRegister == kIdx, "DBGC and CX_DBGC share the layout");

// Block 3 (CX_GC_US_I_0) through the internal trace buffer (section 15 "Debug bus" step 4).
inline constexpr uint32_t kBlock3Cntlm0 = 0x70000000, kBlock3Opl = 0x28000000, kBlock3Bytel0 = 0x0c, kBlock3Maskl0 = 0xf0, kBlock3Cntlm1 = 0x07000000;
inline constexpr uint32_t kBlock3IdxLow = 0x1918, kBlock3IdxHigh = 0x1a1b;

inline constexpr uint32_t kStabiliseBit = 1u << 2;     // CP_CHICKEN_DBG_PIPE / CP_SLICE_CHICKEN_DBG_PIPE bit 2
inline constexpr uint64_t kRecordCopyBytes = 128 * 1024, kAqeCopyBytes = 16 * 1024;

uint32_t get32(ConstByteView bytes) {
  return uint32_t{bytes[0]} | uint32_t{bytes[1]} << 8 | uint32_t{bytes[2]} << 16 | uint32_t{bytes[3]} << 24;
}

}  // namespace

// One capture: the output writer, the register windows and the steps.
class AdrenoA8xxSnapshot::Run {
 public:
  Run(AdrenoA8xxSnapshot& owner, const SnapshotDevice& device, const SnapshotRequest& request, AdrenoA8xxAperture::Scope& scope)
      : owner_(owner), d_(device), r_(request), scope_(scope), family_(snapshot_family(*device.chip)),
        slices_(device.aperture->slice_mask()), first_slice_(device.aperture->first_slice()) {}

  SnapshotReport& report() { return report_; }
  bool full() const { return full_; }

  // ------------------------------------------------------------------------------------------------------------------------ output
  void begin(uint32_t type) {
    open_ = !full_;
    if (!open_) return;
    section_start_ = owner_.out_.count();
    push(type);
    push(0);
  }
  void push(uint32_t word) {
    if (full_) return;
    if (owner_.out_.count() >= r_.max_dwords || !owner_.out_.push_back(word)) [[unlikely]] full_ = true;
  }
  void end() {
    if (!open_) return;
    open_ = false;
    if (full_) {
      // The section did not fit: it is dropped whole, so a reader never meets a cut section.
      (void)owner_.out_.resize(section_start_);
      return;
    }
    owner_.out_.view()[section_start_ + 1] = static_cast<uint32_t>(owner_.out_.count() - section_start_ - 2);
    ++report_.sections;
  }

  // ------------------------------------------------------------------------------------------------------------------------ windows
  // Where GPU-numbered register `reg` is reached over AHB: CX_DBGC, CX_MISC, the GMU region or the GPU block (through the aperture).
  struct Where {
    driver::IRegisterSpace* space = nullptr;   // null with `gmu`: through the register map's GMU window
    uint64_t byte = 0;
    bool gmu = false;
    bool ok() const { return space != nullptr || gmu; }
    bool same(const Where& other) const { return space == other.space && gmu == other.gmu; }
  };
  static bool inside(const driver::IRegisterSpace* space, uint64_t offset, uint64_t at) {
    return space && at >= offset && at - offset < space->length() && space->length() - (at - offset) >= 4;
  }
  Where window(uint32_t reg) {
    const uint64_t at = uint64_t{reg} * 4;
    const SnapshotWindows& w = d_.windows;
    Where where;
    if (inside(w.cx_dbgc, w.cx_dbgc_offset, at)) {
      where.space = w.cx_dbgc;
      where.byte = at - w.cx_dbgc_offset;
    } else if (inside(w.cx_mem, w.cx_mem_offset, at)) {
      where.space = w.cx_mem;
      where.byte = at - w.cx_mem_offset;
    } else if (d_.map->gmu_covers(reg)) {
      // The GMU region before the GPU block: where the GMU window starts inside the block's length, its registers are the GMU's.
      where.gmu = true;
      where.byte = d_.map->gmu_byte(reg);
    } else if (inside(&scope_.space(), 0, at)) {
      where.space = &scope_.space();
      where.byte = at;
    }
    return where;
  }
  uint32_t read_at(const Where& where, uint32_t reg, uint32_t i) {
    return where.gmu ? d_.map->gmu_read(reg + i) : where.space->read32(where.byte + uint64_t{i} * 4);
  }

  // ------------------------------------------------------------------------------------------------------------------------ register groups
  // The ranges of `list` read over AHB with the current selection. `window_base` != 0: SP/TP registers, register r of a block based at
  // `list_base` read at window_base + (r - list_base).
  void ahb_ranges(const RangeList& list, uint32_t window_base = 0, uint32_t list_base = 0) {
    for (const Range& range : list.ranges) {
      if (full_) return;
      const uint32_t first = range.first, count = range.count();
      Where where;
      if (window_base != 0) {
        if (first >= list_base && range.last - list_base <= UINT32_MAX - window_base) {
          const uint32_t at = window_base + (first - list_base);
          if (inside(&scope_.space(), 0, uint64_t{at + count - 1} * 4)) {
            where.space = &scope_.space();
            where.byte = uint64_t{at} * 4;
          }
        }
      } else {
        where = window(first);
        // Every register of the range must be in the same window (checked, not assumed).
        const Where last = window(range.last);
        if (!where.ok() || !last.same(where) || last.byte - where.byte != uint64_t{count - 1} * 4) where = Where{};
      }
      push(first);
      if (!where.ok()) [[unlikely]] {
        push(count | sf::kUnreadable);
        report_.unreadable += count;
        continue;
      }
      push(count);
      for (uint32_t i = 0; i < count && !full_; ++i) push(read_at(where, first, i));
    }
  }

  // Crash dumper: the selection writes in `writes` (register, value pairs), then one read per range. `window_base`: SP/TP registers (read at
  // window_base + (r - list_base)). False: the script did not run (no dumper, no room, a timeout): the caller reads the group over AHB.
  bool cd_ranges(ArrayView<const uint32_t> writes, const RangeList& list, uint32_t window_base = 0, uint32_t list_base = 0) {
    AdrenoA8xxCrashDumper& cd = owner_.dumper_;
    if (!cd_allowed()) return false;
    cd.begin_script();
    for (uint32_t i = 0; i + 1 < writes.size(); i += 2) {
      if (cd.add_write(writes[i], writes[i + 1]) != AdrenoA8xxCrashDumper::Status::Ok) [[unlikely]] return false;
    }
    if (!cd.fits(static_cast<uint32_t>(list.ranges.size()), list.registers)) return false;
    for (const Range& range : list.ranges) {
      if (window_base != 0 && range.first < list_base) [[unlikely]] return false;
      // The dumper reads the GPU block only: a list that reaches CX_MISC, CX_DBGC or the GMU region (8.2's plain lists carry CX_MISC) goes
      // over AHB, where the resolver finds its window.
      if (window_base == 0 && !in_gpu_block(range)) return false;
      const uint32_t reg = window_base != 0 ? window_base + (range.first - list_base) : range.first;
      uint32_t index = 0;
      if (cd.add_read(reg, range.count(), &index) != AdrenoA8xxCrashDumper::Status::Ok) [[unlikely]] return false;
    }
    if (!run_script()) return false;
    uint32_t index = 0;
    for (const Range& range : list.ranges) {
      push(range.first);
      push(range.count());
      for (uint32_t i = 0; i < range.count(); ++i) {
        uint32_t value = 0;
        (void)cd.data(index++, &value);
        push(value);
      }
    }
    return true;
  }

  bool in_gpu_block(const Range& range) {
    const Where first = window(range.first), last = window(range.last);
    return first.space == &scope_.space() && last.space == first.space;
  }

  bool cd_allowed() const { return r_.use_crash_dumper && !r_.smmu_stalled && owner_.dumper_.usable(); }

  bool run_script() {
    // The dumper's control registers are global: the host view is put back first.
    scope_.clear();
    const AdrenoA8xxCrashDumper::Status status = owner_.dumper_.run(scope_.space(), *d_.time);
    if (status != AdrenoA8xxCrashDumper::Status::Ok) [[unlikely]] {
      report_.crash_dumper_failed = true;
      report_.crash_dumper_status = status;
      return false;
    }
    ++report_.scripts;
    return true;
  }

  // CP_APERTURE_CNTL_CD for a group: USESLICEID = 1 with the slice (the first enabled slice for an unsliced group), pipe, cluster and context.
  uint32_t cd_aperture(Pipe pipe, uint32_t slice, uint32_t cluster, uint32_t context) const {
    return aperture_value(pipe, slice == sf::kUnslice ? first_slice_ : slice, true, cluster, context);
  }

  // One register group: its section, through the crash dumper when it may run, else over AHB with the host aperture.
  void group(uint32_t kind, uint32_t index, const RangeList& list, Pipe pipe, uint32_t slice, uint32_t cluster, uint32_t context, int32_t sub_block,
             bool may_use_dumper) {
    if (full_) return;
    const uint32_t cd_ap = cd_aperture(pipe, slice, cluster, context);
    const uint32_t writes[4] = {reg::gpu::kCpApertureCntlCd, cd_ap, reg::gpu::kRbSubBlockSelCntlCd, static_cast<uint32_t>(sub_block)};
    if (may_use_dumper && cd_allowed()) {
      const size_t mark = owner_.out_.count();
      begin(sf::kRegisters);
      push(kind);
      push(index);
      push(slice);
      push(sf::kCrashDumper);
      push(cd_ap);
      push(sub_block < 0 ? sf::kNone : static_cast<uint32_t>(sub_block));
      if (cd_ranges(ArrayView<const uint32_t>(writes, sub_block < 0 ? 2 : 4), list)) {
        end();
        return;
      }
      // Not run (no room, or a timeout): the partial section goes, the group is read over AHB below.
      open_ = false;
      (void)owner_.out_.resize(mark);
      if (full_) return;
    }
    ++report_.ahb_groups;
    uint32_t host_ap = 0;
    if (slice == sf::kUnslice) {
      scope_.select_cluster(pipe, cluster, context);
      host_ap = aperture_value(pipe, 0, false, cluster, context);
    } else {
      if (!scope_.select_slice_cluster(pipe, slice, cluster, context)) [[unlikely]] return;
      host_ap = aperture_value(pipe, slice, true, cluster, context);
    }
    if (sub_block >= 0) {
      scope_.write(reg::gpu::kRbSubBlockSelCntlHost, static_cast<uint32_t>(sub_block));
      adreno_gmu::device_write_barrier();
    }
    begin(sf::kRegisters);
    push(kind);
    push(index);
    push(slice);
    push(sf::kAhb);
    push(host_ap);
    push(sub_block < 0 ? sf::kNone : static_cast<uint32_t>(sub_block));
    ahb_ranges(list);
    end();
    scope_.clear();
  }

  // A list group of the family (pre-dumper, plain, GMU side, external): unsliced once, a slice list once per enabled slice.
  void lists(uint32_t kind, ArrayView<const ListEntry> entries, bool may_use_dumper) {
    uint32_t index = 0;
    for (const ListEntry& entry : entries) {
      if (entry.region == Region::Unslice) {
        group(kind, index, *entry.list, Pipe::None, sf::kUnslice, 0, 0, -1, may_use_dumper);
      } else {
        for (uint32_t slice = 0; slice < 8; ++slice)
          if ((slices_ & (1u << slice)) != 0) group(kind, index, *entry.list, Pipe::None, slice, 0, 0, -1, may_use_dumper);
      }
      ++index;
    }
  }

  void clusters(uint32_t kind, ArrayView<const ClusterEntry> entries) {
    uint32_t index = 0;
    for (const ClusterEntry& e : entries) {
      const uint32_t cluster = static_cast<uint32_t>(e.cluster), context = static_cast<uint32_t>(e.context);
      if (e.region == Region::Unslice) {
        group(kind, index, *e.list, e.pipe, sf::kUnslice, cluster, context, e.sub_block, true);
      } else {
        for (uint32_t slice = 0; slice < 8; ++slice)
          if ((slices_ & (1u << slice)) != 0) group(kind, index, *e.list, e.pipe, slice, cluster, context, e.sub_block, true);
      }
      ++index;
    }
  }

  // ------------------------------------------------------------------------------------------------------------------------ indexed state
  void indexed_one(uint32_t kind, uint32_t index, const IndexedEntry& e, uint32_t slice) {
    if (full_) return;
    if (slice == sf::kUnslice) {
      // NONE: the registers are the pipe's own (BV's resource table, LPAC's FIFO): the aperture cleared.
      if (e.pipe == Pipe::None) scope_.clear();
      else scope_.select(e.pipe);
    } else if (!scope_.select_slice(e.pipe, slice)) [[unlikely]] {
      return;
    }
    begin(sf::kIndexed);
    push(kind);
    push(index);
    push(slice);
    push(e.count);
    scope_.write(e.addr, 0);
    for (uint32_t i = 0; i < e.count && !full_; ++i) push(scope_.read(e.data));
    end();
  }

  void indexed() {
    uint32_t index = 0;
    for (const IndexedEntry& e : family_.indexed) indexed_one(0, index++, e, sf::kUnslice);
    scope_.clear();
  }

  void set_stabilise(Pipe pipe, bool on) {
    scope_.select(pipe);
    const uint32_t value = scope_.read(reg::gpu::kCpChickenDbgPipe);
    scope_.write(reg::gpu::kCpChickenDbgPipe, on ? (value | kStabiliseBit) : (value & ~kStabiliseBit));
    for (uint32_t slice = 0; slice < 8; ++slice) {
      if ((slices_ & (1u << slice)) == 0 || !scope_.select_slice(pipe, slice)) continue;
      const uint32_t v = scope_.read(reg::gpu::kCpSliceChickenDbgPipe);
      scope_.write(reg::gpu::kCpSliceChickenDbgPipe, on ? (v | kStabiliseBit) : (v & ~kStabiliseBit));
    }
    adreno_gmu::device_write_barrier();
  }

  void mem_pool() {
    // Per pipe: stabilise, read the unsliced pool and each slice's, release.
    uint32_t done_pipes = 0;
    for (const IndexedEntry& first : family_.mem_pool) {
      const uint32_t bit = 1u << static_cast<uint32_t>(first.pipe);
      if ((done_pipes & bit) != 0) continue;
      done_pipes |= bit;
      set_stabilise(first.pipe, true);
      uint32_t index = 0;
      for (const IndexedEntry& e : family_.mem_pool) {
        if (e.pipe == first.pipe) {
          if (e.region == Region::Unslice) {
            indexed_one(1, index, e, sf::kUnslice);
          } else {
            for (uint32_t slice = 0; slice < 8; ++slice)
              if ((slices_ & (1u << slice)) != 0) indexed_one(1, index, e, slice);
          }
        }
        ++index;
      }
      set_stabilise(first.pipe, false);
    }
    scope_.clear();
  }

  // ------------------------------------------------------------------------------------------------------------------------ SP, TP, HLSQ
  void sp_select_ahb(uint32_t select) {
    scope_.clear();
    scope_.write(reg::gpu::kSpReadSel, select);
    adreno_gmu::device_write_barrier();
  }

  void sp_registers() {
    uint32_t index = 0;
    for (const snapshot::SpRegisterEntry& e : family_.sp_registers) {
      for (uint32_t slice = 0; slice < 8 && !full_; ++slice) {
        if (e.region == Region::Unslice ? slice != first_slice_ : (slices_ & (1u << slice)) == 0) continue;
        const uint32_t out_slice = e.region == Region::Unslice ? sf::kUnslice : slice;
        for (uint32_t sp = 0; sp < e.sps; ++sp) {
          for (uint32_t usptp = 0; usptp < e.usptps; ++usptp) {
            const uint32_t select = sp_read_select(e.context, slice, e.location, e.pipe, e.state_type, usptp, sp);
            sp_block(index, out_slice, sp, usptp, select, *e.list, e.base);
          }
        }
      }
      ++index;
    }
    scope_.clear();
  }

  void sp_block(uint32_t index, uint32_t slice, uint32_t sp, uint32_t usptp, uint32_t select, const RangeList& list, uint32_t base) {
    if (full_) return;
    const uint32_t writes[2] = {reg::gpu::kSpReadSel, select};
    if (cd_allowed()) {
      const size_t mark = owner_.out_.count();
      begin(sf::kSpRegisters);
      push(index);
      push(slice);
      push(sp);
      push(usptp);
      push(sf::kCrashDumper);
      push(select);
      if (cd_ranges(writes, list, reg::gpu::kSpAhbReadAperture, base)) {
        end();
        return;
      }
      open_ = false;
      (void)owner_.out_.resize(mark);
      if (full_) return;
    }
    ++report_.ahb_groups;
    sp_select_ahb(select);
    begin(sf::kSpRegisters);
    push(index);
    push(slice);
    push(sp);
    push(usptp);
    push(sf::kAhb);
    push(select);
    ahb_ranges(list, reg::gpu::kSpAhbReadAperture, base);
    end();
  }

  void shader_memory() {
    uint32_t index = 0;
    for (const snapshot::ShaderMemoryEntry& e : family_.shader_memory) {
      for (uint32_t slice = 0; slice < 8 && !full_; ++slice) {
        if (e.region == Region::Unslice ? slice != first_slice_ : (slices_ & (1u << slice)) == 0) continue;
        const uint32_t out_slice = e.region == Region::Unslice ? sf::kUnslice : slice;
        for (uint32_t sp = 0; sp < e.sps; ++sp)
          for (uint32_t context = 0; context < e.contexts; ++context)
            memory_block(index, out_slice, sp, context, sp_read_select(context, slice, e.location, e.pipe, e.state_type, e.usptp, sp), e.size);
      }
      ++index;
    }
    scope_.clear();
  }

  void memory_block(uint32_t index, uint32_t slice, uint32_t sp, uint32_t context, uint32_t select, uint32_t size) {
    if (full_) return;
    AdrenoA8xxCrashDumper& cd = owner_.dumper_;
    bool from_dumper = false;
    if (cd_allowed() && size <= AdrenoA8xxCrashDumper::kDataDwords) {
      cd.begin_script();
      uint32_t first = 0;
      from_dumper = cd.add_write(reg::gpu::kSpReadSel, select) == AdrenoA8xxCrashDumper::Status::Ok &&
                    cd.add_read(reg::gpu::kSpAhbReadAperture, size, &first) == AdrenoA8xxCrashDumper::Status::Ok && run_script();
    }
    if (!from_dumper) {
      ++report_.ahb_groups;
      sp_select_ahb(select);
    }
    begin(sf::kShaderMemory);
    push(index);
    push(slice);
    push(sp);
    push(context);
    push(from_dumper ? sf::kCrashDumper : sf::kAhb);
    push(select);
    push(size);
    for (uint32_t i = 0; i < size && !full_; ++i) {
      uint32_t value = 0;
      if (from_dumper) (void)cd.data(i, &value);
      else value = scope_.read(reg::gpu::kSpAhbReadAperture + i);
      push(value);
    }
    end();
  }

  // ------------------------------------------------------------------------------------------------------------------------ debug bus
  // A debug-bus block of registers (DBGC in the GPU block, or CX_DBGC).
  struct Bus {
    driver::IRegisterSpace* space = nullptr;
    uint64_t base = 0;   // byte offset of the block's first register in `space`
    uint32_t read(uint32_t rel) const { return space->read32(base + uint64_t{rel} * 4); }
    void write(uint32_t rel, uint32_t value) const { space->write32(base + uint64_t{rel} * 4, value); }
  };

  Bus cx_bus() {
    Bus bus;
    const Where first = window(kCxDbgcFirstRegister);
    const Where last = window(kCxDbgcFirstRegister + kTraceBuf3);
    // The whole block (up to TRACE_BUF3) in one plain register window.
    if (first.space && last.same(first) && last.byte - first.byte == uint64_t{kTraceBuf3} * 4) {
      bus.space = first.space;
      bus.base = first.byte;
    }
    return bus;
  }

  static void set_up(const Bus& bus, bool cx) {
    bus.write(kCntlt, 0xfu << 28);
    bus.write(kCntlm, 0xfu << 24);
    for (uint32_t i = 0; i < 4; ++i) bus.write(kIvtl0 + i, 0);
    bus.write(kBytel0, 0x76543210);
    bus.write(kBytel1, 0xfedcba98);
    // KGSL clears only MASKL_0 and _1 on CX_DBGC.
    for (uint32_t i = 0; i < (cx ? 2u : 4u); ++i) bus.write(kMaskl0 + i, 0);
  }

  void select_index(const Bus& bus, uint32_t block, uint32_t index) {
    const uint32_t select = (index & 0xffu) | (block & 0x1ffu) << 16;
    for (uint32_t i = 0; i < 4; ++i) bus.write(kSelA + i, select);
    bus.write(kSelD, select);   // SEL_D a second time (section 16: flushes the last segment)
    d_.time->delay_us(1);
  }

  void bus_block(const Bus& bus, uint32_t which, uint32_t block) {
    if (full_) return;
    begin(sf::kDebugBus);
    push(which);
    push(block);
    for (uint32_t index = 0; index < sf::kDebugBusIndices && !full_; ++index) {
      select_index(bus, block, index);
      push(bus.read(kTraceBuf2));
      push(bus.read(kTraceBuf1));
      push((bus.read(kOver) >> 24) & 0xfu);
    }
    end();
    ++report_.debug_bus_blocks;
  }

  // Block 3 through the internal buffer, indices 0-127, 192-255, then 128-191 (KGSL's order); stored by index.
  void cx_block3(const Bus& bus) {
    if (full_) return;
    bus.write(kCntlm, kBlock3Cntlm0);
    bus.write(kOpl, kBlock3Opl);
    bus.write(kBytel0, kBlock3Bytel0);
    bus.write(kMaskl0, kBlock3Maskl0);
    bus.write(kCntlm, kBlock3Cntlm1);
    uint32_t* scratch = owner_.scratch_;
    static constexpr uint32_t kOrder[3][2] = {{0, 128}, {192, 256}, {128, 192}};
    for (const auto& span : kOrder) {
      for (uint32_t index = span[0]; index < span[1]; ++index) {
        select_index(bus, snapshot::kCxBlockCx, index);
        bus.write(kIdx, kBlock3IdxLow);
        d_.time->delay_us(1);
        const uint32_t low = bus.read(kTraceBuf3);
        bus.write(kIdx, kBlock3IdxHigh);
        d_.time->delay_us(1);
        const uint32_t high = bus.read(kTraceBuf3);
        const uint32_t side = (bus.read(kOver) >> 24) & 0xfu;
        scratch[index * 3] = low;
        scratch[index * 3 + 1] = high;
        scratch[index * 3 + 2] = side;
      }
    }
    begin(sf::kDebugBus);
    push(1);
    push(snapshot::kCxBlockCx);
    for (uint32_t i = 0; i < sf::kDebugBusIndices * 3; ++i) push(scratch[i]);
    end();
    ++report_.debug_bus_blocks;
  }

  void debug_bus() {
    scope_.clear();
    Bus gx;
    gx.space = &scope_.space();
    gx.base = uint64_t{kGxDbgcFirstRegister} * 4;
    set_up(gx, false);
    for (const snapshot::DebugBusBlock& block : family_.debug_bus) {
      // Blocks of slice n are at 128 + 128 * n: a slice that is not enabled is not read.
      if (block.id >= 128) {
        const uint32_t slice = (block.id - 128u) / 128u;
        if (slice >= 8 || (slices_ & (1u << slice)) == 0) continue;
      }
      bus_block(gx, 0, block.id);
    }
    bus_block(gx, 0, snapshot::kGxBlockGbif);
    const Bus cx = cx_bus();
    report_.cx_dbgc = cx.space != nullptr;
    if (!cx.space) [[unlikely]] return;
    set_up(cx, true);
    bus_block(cx, 1, snapshot::kCxBlockGbif);
    bus_block(cx, 1, snapshot::kCxBlockGmu);
    cx_block3(cx);
  }

  // ------------------------------------------------------------------------------------------------------------------------ trace buffer
  void trace_buffer() {
    if (full_) return;
    scope_.clear();
    const uint32_t status = scope_.read(reg::gpu::kDbgcTraceBufferStatus);
    const uint32_t wraps = status >> 12, write_pointer = status & 0x1ffu;
    // Status 0: empty. No wrap: entries 0 up to the write pointer. After a wrap: all 512 from the write pointer + 1.
    const uint32_t count = status == 0 ? 0 : (wraps == 0 ? write_pointer : sf::kTraceBufferDwords);
    const uint32_t start = wraps == 0 ? 0 : (write_pointer + 1) % sf::kTraceBufferDwords;
    begin(sf::kTraceBuffer);
    push(status);
    push(count);
    for (uint32_t i = 0; i < count && !full_; ++i) {
      scope_.write(reg::gpu::kDbgcDbgTraceBufferRdAddr, (start + i) % sf::kTraceBufferDwords);
      push(scope_.read(reg::gpu::kDbgcDbgTraceBufferRdData));
    }
    end();
  }

  // ------------------------------------------------------------------------------------------------------------------------ memory
  void memory(uint32_t kind, ConstByteView bytes, uint64_t address) {
    if (full_ || bytes.size() < 4) return;
    AdrenoA8xxGpuMemory::invalidate(bytes);
    const uint64_t dwords = bytes.size() / 4;
    begin(sf::kMemory);
    push(kind);
    push(r_.ring);
    push(static_cast<uint32_t>(address));
    push(static_cast<uint32_t>(address >> 32));
    push(static_cast<uint32_t>(dwords * 4));
    for (uint64_t i = 0; i < dwords && !full_; ++i) push(get32(bytes.subview(i * 4, 4)));
    end();
  }

  void record() {
    const ConstByteView all = r_.record;
    if (all.empty() || r_.aqe_bytes > all.size()) return;
    const uint64_t cp_bytes = all.size() - r_.aqe_bytes;
    memory(0, all.first(cp_bytes < kRecordCopyBytes ? cp_bytes : kRecordCopyBytes), r_.record_address);
    if (r_.aqe_bytes != 0) {
      const uint64_t take = r_.aqe_bytes < kAqeCopyBytes ? r_.aqe_bytes : kAqeCopyBytes;
      memory(1, all.subview(cp_bytes, take), r_.record_address + cp_bytes);
    }
  }

 private:
  AdrenoA8xxSnapshot& owner_;
  const SnapshotDevice& d_;
  const SnapshotRequest& r_;
  AdrenoA8xxAperture::Scope& scope_;
  const snapshot::FamilyTables& family_;
  const uint32_t slices_, first_slice_;
  SnapshotReport report_{};
  uint64_t section_start_ = 0;
  bool full_ = false, open_ = false;
};

SnapshotReport AdrenoA8xxSnapshot::capture(const SnapshotDevice& device, const SnapshotRequest& request) {
  SnapshotReport bad;
  if (!device.chip || !device.aperture || !device.map || !device.time) [[unlikely]] return bad;
  // The OOB GPU vote first (it brings GX up from IFPC), then GX must be on before anything of the GPU block is touched.
  if (device.oob && device.oob->set(adreno_gmu::OobRequest::Gpu) != adreno_gmu::OobStatus::Ok) [[unlikely]] {
    bad.status = SnapshotStatus::NoVote;
    return bad;
  }
  if (!gx_is_on(*device.map, *device.chip)) [[unlikely]] {
    if (device.oob) (void)device.oob->clear(adreno_gmu::OobRequest::Gpu);
    bad.status = SnapshotStatus::GxOff;
    return bad;
  }
  out_.clear();
  ++captures_;
  dumper_.begin_capture();
  SnapshotReport report;
  {
    AdrenoA8xxAperture::Scope scope(*device.aperture);
    Run run(*this, device, request, scope);
    const uint32_t slices = device.aperture->slice_mask();
    // Step 1.
    scope.clear();
    scope.write(reg::gpu::kRbbmSnapshotStatus, 1u | 2u | (slices << 4));
    const uint32_t parts = request.parts;
    run.begin(sf::kHeader);
    run.push(sf::kVersion);
    run.push(device.chip_id);
    run.push(slices);
    run.push(device.chip->kgsl_minor);
    run.push(parts);
    run.push(request.smmu_stalled ? sf::kFlagSmmuStalled : 0u);
    run.push(scope.read(reg::gpu::kRbbmStatus));
    run.end();
    const snapshot::FamilyTables& family = snapshot_family(*device.chip);
    // Step 2: over AHB before the dumper disturbs anything.
    if ((parts & kSnapshotPreCrashDumper) != 0) run.lists(sf::kPreCrashDumper, family.pre_crash_dumper, false);
    // Step 3.
    if ((parts & kSnapshotPlain) != 0) run.lists(sf::kPlain, family.plain, true);
    // Step 4.
    if ((parts & kSnapshotIndexed) != 0 && !run.full()) run.indexed();
    if ((parts & kSnapshotMemPool) != 0 && !run.full()) run.mem_pool();
    // Step 5.
    if ((parts & kSnapshotCpPipe) != 0) run.clusters(sf::kCpPipe, family.cp_pipe);
    if ((parts & kSnapshotCluster) != 0) run.clusters(sf::kCluster, family.cluster);
    if ((parts & kSnapshotSpRegisters) != 0 && !run.full()) run.sp_registers();
    if ((parts & kSnapshotShaderMemory) != 0 && !run.full()) run.shader_memory();
    // Step 6.
    if ((parts & kSnapshotDebugBus) != 0 && !run.full()) run.debug_bus();
    if ((parts & kSnapshotGmu) != 0) {
      run.lists(sf::kGmuGx, family.gmu_gx, false);
      run.lists(sf::kExternal, family.external, false);
      run.lists(sf::kGmuSide, family.gmu_side, false);
    }
    if ((parts & kSnapshotTraceBuffer) != 0) run.trace_buffer();
    if ((parts & kSnapshotRecord) != 0) run.record();
    report = run.report();
    const bool truncated = run.full();
    const uint32_t flags = (report.scripts != 0 ? sf::kFlagCrashDumperUsed : 0u) | (request.smmu_stalled ? sf::kFlagSmmuStalled : 0u) |
                           (report.crash_dumper_failed ? sf::kFlagCrashDumperFailed : 0u) |
                           ((parts & kSnapshotDebugBus) != 0 && !report.cx_dbgc ? sf::kFlagNoCxDbgc : 0u);
    // A capture that was cut has no end section: a reader tells the two apart by it.
    if (!truncated) {
      run.begin(sf::kEnd);
      run.push(report.sections);
      run.push(flags);
      run.end();
      report = run.report();
    }
    report.status = run.full() ? SnapshotStatus::Truncated : SnapshotStatus::Ok;
    scope.clear();
    scope.write(reg::gpu::kRbbmSnapshotStatus, 0);
  }
  if (device.oob) (void)device.oob->clear(adreno_gmu::OobRequest::Gpu);
  report.dwords = out_.count();
  return report;
}

}  // namespace hardware::adreno_a8xx
