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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA6xx/AdrenoA6xxSnapshot.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA6xx/AdrenoA6xxHwInit.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA6xx/AdrenoA6xxRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuCpDebug.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuPower.hpp"

namespace hardware::adreno_a6xx {

using adreno_gmu::AdrenoGmuCrashDumper;
using adreno_gmu::AdrenoGmuRegisterMap;
using snapshot::Range;

namespace {

using namespace reg::gpu;

// The rows of Tables.md section 5's plain lists, by PlainList.
struct PlainListInfo {
  ArrayView<const Range> ranges;
  bool with_select;
  uint32_t select;
};
PlainListInfo plain_list(PlainList list) {
  switch (list) {
    case PlainList::A6xx: return {snapshot::kA6xxRegisters, false, 0};
    case PlainList::A660: return {snapshot::kA660Registers, false, 0};
    case PlainList::RbRac: return {snapshot::kA6xxRbRacRegisters, true, kRbSelectRac};
    case PlainList::RbRbp: return {snapshot::kA6xxRbRbpRegisters, true, kRbSelectRbp};
    case PlainList::Ahb: return {snapshot::kA6xxAhbRegisters, false, 0};
    case PlainList::Vbif: return {snapshot::kA6xxVbifRegisters, false, 0};
    case PlainList::Gbif: return {snapshot::kA6xxGbifRegisters, false, 0};
    case PlainList::GmuCx: return {snapshot::kA6xxGmuCxRegisters, false, 0};
    case PlainList::GmuGx: return {snapshot::kA6xxGmuGxRegisters, false, 0};
    case PlainList::GmuGpucc: return {snapshot::kA6xxGmuGpuccRegisters, false, 0};
    case PlainList::A621Gpucc: return {snapshot::kA621GmuGpuccRegisters, false, 0};
    case PlainList::A623Gpucc: return {snapshot::kA623GmuGpuccRegisters, false, 0};
    case PlainList::GmuRscc: return {snapshot::kA6xxGmuCxRsccRegisters, false, 0};
  }
  return {{}, false, 0};
}

// Reads the ranges one after the other into `out` through `read` (a register number -> value function).
template <class Read>
void read_ranges(ArrayView<const Range> ranges, ArrayView<uint32_t> out, Read&& read) {
  uint64_t at = 0;
  for (const Range& range : ranges) {
    for (uint32_t reg = range.first;; ++reg) {
      out[at++] = read(reg);
      if (reg == range.last) break;
    }
  }
}

// The writes that set an aperture up and the reads behind it, as one unit of a crash-dump script.
struct ScriptWrite {
  uint32_t reg, value;
};

}  // namespace

// ------------------------------------------------------------------------------------------------------------------ 6.4

bool cluster_read_on(const ChipEntry& chip, const snapshot::Cluster& cluster) {
  // The FE row of 0x9807 alone is the a660-only one (Linux a660_fe_cluster).
  const bool a660_only = cluster.ranges.data() == snapshot::kClusters[6].ranges.data();
  return !a660_only || is_a660_family(chip);
}

snapshot::ClusterId cluster_read_id(const ChipEntry& chip, const snapshot::Cluster& cluster) {
  // The PS row without a select (0x9200...) is read as VPC_PS on the a650 family (Linux a6xx_get_cluster).
  const bool plain_ps = cluster.id == snapshot::ClusterId::Ps && !cluster.has_select;
  return plain_ps && is_a650_family(chip) ? snapshot::ClusterId::VpcPs : cluster.id;
}

uint32_t range_words(ArrayView<const Range> ranges) {
  uint32_t total = 0;
  for (const Range& range : ranges) total += range.count();
  return total;
}

bool read_list_direct(AdrenoGmuRegisterMap& map, ArrayView<const Range> ranges, bool with_select, uint32_t select, ArrayView<uint32_t> out) {
  if (out.size() != range_words(ranges)) [[unlikely]] return false;
  uint32_t saved = 0;
  if (with_select) {
    saved = map.gpu_read(kRbSubBlockSelCntlCd);
    map.gpu_write(kRbSubBlockSelCntlCd, select);
  }
  read_ranges(ranges, out, [&](uint32_t reg) { return map.gpu_read(reg); });
  if (with_select) map.gpu_write(kRbSubBlockSelCntlCd, saved);
  return true;
}

bool read_cluster_direct(AdrenoGmuRegisterMap& map, const ChipEntry& chip, const snapshot::Cluster& cluster, uint32_t context,
                         ArrayView<uint32_t> out) {
  if (context >= kSnapshotContexts || out.size() != range_words(cluster.ranges)) [[unlikely]] return false;
  uint32_t saved_select = 0;
  if (cluster.has_select) {
    saved_select = map.gpu_read(kRbSubBlockSelCntlCd);
    map.gpu_write(kRbSubBlockSelCntlCd, cluster.select);
  }
  const uint32_t saved_aperture = map.gpu_read(kCpApertureCntlCd);
  map.gpu_write(kCpApertureCntlCd, cluster_aperture_value(cluster_read_id(chip, cluster), context));
  read_ranges(cluster.ranges, out, [&](uint32_t reg) { return map.gpu_read(reg); });
  map.gpu_write(kCpApertureCntlCd, saved_aperture);
  if (cluster.has_select) map.gpu_write(kRbSubBlockSelCntlCd, saved_select);
  return true;
}

namespace {

bool read_hlsq_window(AdrenoGmuRegisterMap& map, uint32_t select, uint32_t base, ArrayView<const Range> ranges, ArrayView<uint32_t> out) {
  if (out.size() != range_words(ranges)) [[unlikely]] return false;
  for (const Range& range : ranges) {
    if (range.first < base / 4) [[unlikely]] return false;   // the generated lists never are; a register below the window has no aperture slot
  }
  const uint32_t saved = map.gpu_read(kHlsqDbgReadSel);
  map.gpu_write(kHlsqDbgReadSel, select);
  read_ranges(ranges, out, [&](uint32_t reg) { return map.gpu_read(hlsq_aperture_register(base, reg)); });
  map.gpu_write(kHlsqDbgReadSel, saved);
  return true;
}

}  // namespace

bool read_dbgahb_direct(AdrenoGmuRegisterMap& map, const snapshot::DbgAhbCluster& cluster, uint32_t context, ArrayView<uint32_t> out) {
  if (context >= kSnapshotContexts) [[unlikely]] return false;
  return read_hlsq_window(map, hlsq_select_value(cluster.state_type, context), cluster.base, cluster.ranges, out);
}

bool read_hlsq_direct(AdrenoGmuRegisterMap& map, const snapshot::HlsqRegisters& list, ArrayView<uint32_t> out) {
  return read_hlsq_window(map, hlsq_select_value(list.state_type, 0), list.base, list.ranges, out);
}

bool read_shader_bank_direct(AdrenoGmuRegisterMap& map, const snapshot::ShaderBlock& block, uint32_t bank, ArrayView<uint32_t> out) {
  if (bank >= snapshot::kShaderBanks || out.size() != block.dwords) [[unlikely]] return false;
  const uint32_t saved = map.gpu_read(kHlsqDbgReadSel);
  map.gpu_write(kHlsqDbgReadSel, shader_select_value(block.type, bank));
  for (uint32_t i = 0; i < block.dwords; ++i) out[i] = map.gpu_read(kHlsqDbgAhbReadAperture + i);
  map.gpu_write(kHlsqDbgReadSel, saved);
  return true;
}

const char* cp_indexed_port_name(CpIndexedPort port) {
  switch (port) {
    case CpIndexedPort::SqeStat: return "CP_SQE_STAT";
    case CpIndexedPort::DrawState: return "CP_DRAW_STATE";
    case CpIndexedPort::UcodeDbg: return "CP_SQE_UCODE_DBG";
    case CpIndexedPort::Roq: return "CP_ROQ_DBG";
    case CpIndexedPort::MemPool: return "CP_MEM_POOL_DBG";
  }
  return "unknown";
}

namespace {

adreno_gmu::CpDebugPort gmu_port(CpIndexedPort port) {
  switch (port) {
    case CpIndexedPort::SqeStat: return adreno_gmu::CpDebugPort::SqeStat;
    case CpIndexedPort::UcodeDbg: return adreno_gmu::CpDebugPort::UcodeDbg;
    case CpIndexedPort::Roq: return adreno_gmu::CpDebugPort::Roq;
    case CpIndexedPort::MemPool:
    case CpIndexedPort::DrawState: break;
  }
  return adreno_gmu::CpDebugPort::MemPool;
}

}  // namespace

uint32_t cp_indexed_words(AdrenoGmuRegisterMap& map, const ChipInfo& chip, CpIndexedPort port) {
  if (port == CpIndexedPort::DrawState) return kCpDrawStateWords;
  return adreno_gmu::cp_debug_port_words(map, *chip.gmu, gmu_port(port));
}

bool read_cp_indexed(AdrenoGmuRegisterMap& map, const ChipInfo& chip, CpIndexedPort port, ArrayView<uint32_t> out, uint32_t* words) {
  *words = 0;
  if (port == CpIndexedPort::DrawState) {
    if (out.size() < kCpDrawStateWords) [[unlikely]] return false;
    map.gpu_write(kCpDrawStateAddr, 0);
    for (uint32_t i = 0; i < kCpDrawStateWords; ++i) out[i] = map.gpu_read(kCpDrawStateData);
    *words = kCpDrawStateWords;
    return true;
  }
  return adreno_gmu::read_cp_debug_port(map, *chip.gmu, gmu_port(port), out, words) == adreno_gmu::CpDebugStatus::Ok;
}

// ------------------------------------------------------------------------------------------------------------------ 6.6

DebugBusController gx_debug_bus(driver::IRegisterSpace& gpu) {
  DebugBusController c;
  c.space = &gpu;
  c.sel[0] = kDbgcCfgDbgbusSelA, c.sel[1] = kDbgcCfgDbgbusSelB, c.sel[2] = kDbgcCfgDbgbusSelC, c.sel[3] = kDbgcCfgDbgbusSelD;
  c.cntlt = kDbgcCfgDbgbusCntlt, c.cntlm = kDbgcCfgDbgbusCntlm;
  c.ivtl[0] = kDbgcCfgDbgbusIvtl0, c.ivtl[1] = kDbgcCfgDbgbusIvtl1, c.ivtl[2] = kDbgcCfgDbgbusIvtl2, c.ivtl[3] = kDbgcCfgDbgbusIvtl3;
  c.maskl[0] = kDbgcCfgDbgbusMaskl0, c.maskl[1] = kDbgcCfgDbgbusMaskl1, c.maskl[2] = kDbgcCfgDbgbusMaskl2, c.maskl[3] = kDbgcCfgDbgbusMaskl3;
  c.bytel0 = kDbgcCfgDbgbusBytel0, c.bytel1 = kDbgcCfgDbgbusBytel1;
  c.trace_buf1 = kDbgcCfgDbgbusTraceBuf1, c.trace_buf2 = kDbgcCfgDbgbusTraceBuf2;
  return c;
}

DebugBusController cx_debug_bus(driver::IRegisterSpace& cx_dbgc) {
  using namespace reg::cx_dbgc;
  DebugBusController c;
  c.space = &cx_dbgc;
  c.sel[0] = kCfgDbgbusSelA, c.sel[1] = kCfgDbgbusSelB, c.sel[2] = kCfgDbgbusSelC, c.sel[3] = kCfgDbgbusSelD;
  c.cntlt = kCfgDbgbusCntlt, c.cntlm = kCfgDbgbusCntlm;
  c.ivtl[0] = kCfgDbgbusIvtl0, c.ivtl[1] = kCfgDbgbusIvtl1, c.ivtl[2] = kCfgDbgbusIvtl2, c.ivtl[3] = kCfgDbgbusIvtl3;
  c.maskl[0] = kCfgDbgbusMaskl0, c.maskl[1] = kCfgDbgbusMaskl1, c.maskl[2] = kCfgDbgbusMaskl2, c.maskl[3] = kCfgDbgbusMaskl3;
  c.bytel0 = kCfgDbgbusBytel0, c.bytel1 = kCfgDbgbusBytel1;
  c.trace_buf1 = kCfgDbgbusTraceBuf1, c.trace_buf2 = kCfgDbgbusTraceBuf2;
  return c;
}

void program_debug_bus(const DebugBusController& c) {
  driver::IRegisterSpace& s = *c.space;
  s.write32(uint64_t{c.cntlt} * 4, kDbgbusSegt);
  s.write32(uint64_t{c.cntlm} * 4, kDbgbusEnable);
  for (const uint32_t reg : c.ivtl) s.write32(uint64_t{reg} * 4, 0);
  s.write32(uint64_t{c.bytel0} * 4, kDbgbusBytel0);
  s.write32(uint64_t{c.bytel1} * 4, kDbgbusBytel1);
  for (const uint32_t reg : c.maskl) s.write32(uint64_t{reg} * 4, 0);
}

bool read_debug_bus(const DebugBusController& c, uint8_t block, uint32_t count, driver::ITimeSource& time, ArrayView<uint32_t> out) {
  if (count > 0x100 || out.size() != uint64_t{count} * kDebugBusEntryWords) [[unlikely]] return false;
  driver::IRegisterSpace& s = *c.space;
  for (uint32_t index = 0; index < count; ++index) {
    const uint32_t select = (uint32_t{block} << 8) | index;
    for (const uint32_t reg : c.sel) s.write32(uint64_t{reg} * 4, select);
    time.delay_us(kDebugBusSettleUs);
    out[uint64_t{index} * 2] = s.read32(uint64_t{c.trace_buf2} * 4);
    out[uint64_t{index} * 2 + 1] = s.read32(uint64_t{c.trace_buf1} * 4);
  }
  return true;
}

uint32_t gx_debug_bus_blocks(const ChipEntry& chip, ArrayView<snapshot::DebugBusEntry> out) {
  uint32_t n = 0;
  const auto put = [&](const snapshot::DebugBusEntry& entry) {
    if (n < out.size()) out[n++] = entry;
  };
  for (const snapshot::DebugBusEntry& entry : snapshot::kA6xxDebugbusBlocks) put(entry);
  if (has_gbif(chip)) put({snapshot::DebugBusBlock::Vbif, 0x100});
  if (is_a650_family(chip)) {
    for (const snapshot::DebugBusEntry& entry : snapshot::kA650DebugbusBlocks) put(entry);
  }
  return n;
}

bool read_vbif_test_bus(driver::IRegisterSpace& gpu, ArrayView<uint32_t> out) {
  if (out.size() != kVbifTestBusWords) [[unlikely]] return false;
  const auto w = [&](uint32_t reg, uint32_t value) { gpu.write32(uint64_t{reg} * 4, value); };
  const auto r = [&](uint32_t reg) { return gpu.read32(uint64_t{reg} * 4); };
  const uint32_t clkon = r(kVbifClkon);
  w(kVbifClkon, clkon | kVbifClkon_ForceOnTestbus.mask());
  w(kVbifTestBus1Ctrl0, 0);
  w(kVbifTestBusOutCtrl, 1);
  uint64_t at = 0;
  const auto bus = [&](uint32_t ctrl0, uint32_t ctrl1, uint32_t select, uint32_t entries) {
    w(ctrl0, select);
    for (uint32_t index = 0; index < entries; ++index) {
      w(ctrl1, index);
      out[at++] = r(kVbifTestBusOut);
    }
  };
  for (uint32_t i = 0; i < 2; ++i) bus(kVbifTestBus2Ctrl0, kVbifTestBus2Ctrl1, 1u << (i + 16), 16);   // AXI arbiters
  for (uint32_t i = 0; i < 5; ++i) bus(kVbifTestBus2Ctrl0, kVbifTestBus2Ctrl1, 1u << i, 18);         // XIN AXI ports
  // The TEST_BUS2 selection is cleared before the XIN cores are read on TEST_BUS1 (Linux; the document does not order it).
  w(kVbifTestBus2Ctrl0, 0);
  for (uint32_t i = 0; i < 4; ++i) bus(kVbifTestBus1Ctrl0, kVbifTestBus1Ctrl1, 1u << i, 12);         // XIN cores
  w(kVbifClkon, clkon);
  return true;
}

// ------------------------------------------------------------------------------------------------------------------ the snapshot

const char* section_kind_name(SectionKind kind) {
  switch (kind) {
    case SectionKind::Registers: return "registers";
    case SectionKind::Cluster: return "cluster";
    case SectionKind::DbgAhb: return "hlsq-cluster";
    case SectionKind::Hlsq: return "hlsq";
    case SectionKind::Shader: return "shader";
    case SectionKind::CpIndexed: return "cp-indexed";
    case SectionKind::DebugBus: return "debug-bus";
    case SectionKind::CxDebugBus: return "cx-debug-bus";
    case SectionKind::VbifTestBus: return "vbif-test-bus";
    case SectionKind::Gmu: return "gmu";
    case SectionKind::Rscc: return "rscc";
  }
  return "unknown";
}

ArrayView<const uint32_t> AdrenoA6xxSnapshot::words(const SnapshotSection& section) const {
  const ArrayView<const uint32_t> all = words_.view();
  if (section.offset > all.size() || section.words > all.size() - section.offset) [[unlikely]] return {};
  return all.subview(section.offset, section.words);
}

const SnapshotSection* AdrenoA6xxSnapshot::find(SectionKind kind, uint16_t index, uint8_t context, uint32_t first_register) const {
  for (const SnapshotSection& s : sections_.view()) {
    if (s.kind == kind && s.index == index && s.context == context && s.first_register == first_register) return &s;
  }
  return nullptr;
}

bool AdrenoA6xxSnapshot::add(SectionKind kind, uint16_t index, uint8_t context, uint32_t first_register, uint32_t words, ArrayView<uint32_t>* out) {
  const uint64_t offset = words_.count();
  if (!words_.resize(offset + words)) [[unlikely]] return false;
  SnapshotSection section;
  section.kind = kind;
  section.context = context;
  section.index = index;
  section.first_register = first_register;
  section.words = words;
  section.offset = offset;
  if (!sections_.push_back(section)) [[unlikely]] {
    (void)words_.resize(offset);
    return false;
  }
  *out = words_.view().subview(offset, words);
  return true;
}

void AdrenoA6xxSnapshot::drop_last() {
  const uint64_t count = sections_.count();
  if (count == 0) return;
  const uint64_t offset = sections_[count - 1].offset;
  (void)sections_.remove_at(count - 1);
  (void)words_.resize(offset);
}

namespace {

// One capture in progress.
class Capture {
 public:
  Capture(const CaptureInput& in, AdrenoA6xxSnapshot& snapshot, CaptureReport& report)
      : in_(in), map_(*in.map), snapshot_(snapshot), report_(report), pending_(snapshot.allocator()) {}

  [[nodiscard]] bool add(SectionKind kind, uint16_t index, uint8_t context, uint32_t first, uint32_t words, ArrayView<uint32_t>* out) {
    if (!snapshot_.add(kind, index, context, first, words, out)) [[unlikely]] {
      report_.out_of_memory = true;
      return false;
    }
    ++report_.sections;
    return true;
  }

  // A section per range of a list, each register read by `read(reg)`.
  template <class Read>
  [[nodiscard]] bool list(SectionKind kind, uint16_t index, uint8_t context, ArrayView<const Range> ranges, Read&& read) {
    for (const Range& range : ranges) {
      ArrayView<uint32_t> out;
      if (!add(kind, index, context, range.first, range.count(), &out)) [[unlikely]] return false;
      read_ranges(ArrayView<const Range>(&range, 1), out, read);
    }
    return true;
  }

  // --- plain GPU lists (CPU reads; the RB lists with their select) ---
  [[nodiscard]] bool gpu_list(PlainList which) {
    const PlainListInfo info = plain_list(which);
    uint32_t saved = 0;
    if (info.with_select) {
      saved = map_.gpu_read(kRbSubBlockSelCntlCd);
      map_.gpu_write(kRbSubBlockSelCntlCd, info.select);
    }
    const bool ok = list(SectionKind::Registers, uint16_t(which), 0, info.ranges, [&](uint32_t reg) { return map_.gpu_read(reg); });
    if (info.with_select) map_.gpu_write(kRbSubBlockSelCntlCd, saved);
    return ok;
  }

  // --- GMU-space lists (GMU parts): only the ranges the `gmu` window holds (the GPU CC block may lie past it) ---
  [[nodiscard]] bool gmu_list(PlainList which) {
    const PlainListInfo info = plain_list(which);
    for (const Range& range : info.ranges) {
      if (!map_.gmu_covers(range.first) || !map_.gmu_covers(range.last)) continue;
      ArrayView<uint32_t> out;
      if (!add(SectionKind::Gmu, uint16_t(which), 0, range.first, range.count(), &out)) [[unlikely]] return false;
      read_ranges(ArrayView<const Range>(&range, 1), out, [&](uint32_t reg) { return map_.gmu_read(reg); });
    }
    return true;
  }

  [[nodiscard]] bool gmu_lists(bool gx_on) {
    if (!gmu_list(PlainList::GmuCx)) [[unlikely]] return false;
    // The GX block of the GMU space only answers with GX on.
    if (gx_on && !gmu_list(PlainList::GmuGx)) [[unlikely]] return false;
    const ChipEntry& entry = *in_.chip.entry;
    const PlainList gpucc = entry.chip == Chip::A621 && !is_kgsl_only(entry) ? PlainList::A621Gpucc
                            : entry.chip == Chip::A623                     ? PlainList::A623Gpucc
                                                                           : PlainList::GmuGpucc;
    if (!gmu_list(gpucc)) [[unlikely]] return false;
    if (map_.has_rscc()) {
      const PlainListInfo rscc = plain_list(PlainList::GmuRscc);
      if (!list(SectionKind::Rscc, uint16_t(PlainList::GmuRscc), 0, rscc.ranges, [&](uint32_t reg) { return map_.rscc_read(reg); }))
        [[unlikely]] return false;
    }
    return true;
  }

  // --- banked reads: through the crash dumper when it is usable, else directly (6.4) ---

  // One group: the aperture writes, then a read per range. `hlsq_base`: the ranges are read through the HLSQ aperture of that window.
  [[nodiscard]] bool group(ArrayView<const ScriptWrite> writes, SectionKind kind, uint16_t index, uint8_t context, ArrayView<const Range> ranges,
                           bool through_hlsq, uint32_t hlsq_base) {
    if (dumper_usable()) {
      if (dumper_group(writes, kind, index, context, ranges, through_hlsq, hlsq_base)) return true;
      if (report_.out_of_memory) [[unlikely]] return false;
      // The dumper refused or failed: everything still pending is read again directly below; this group as well.
    }
    return direct_group(writes, kind, index, context, ranges, through_hlsq, hlsq_base);
  }

  [[nodiscard]] bool direct_group(ArrayView<const ScriptWrite> writes, SectionKind kind, uint16_t index, uint8_t context,
                                  ArrayView<const Range> ranges, bool through_hlsq, uint32_t hlsq_base) {
    uint32_t saved[4]{};
    const uint64_t write_count = writes.size() < 4 ? writes.size() : 4;
    for (uint64_t i = 0; i < write_count; ++i) {
      saved[i] = map_.gpu_read(writes[i].reg);
      map_.gpu_write(writes[i].reg, writes[i].value);
    }
    const bool ok = list(kind, index, context, ranges, [&](uint32_t reg) {
      return map_.gpu_read(through_hlsq ? hlsq_aperture_register(hlsq_base, reg) : reg);
    });
    for (uint64_t i = write_count; i-- > 0;) map_.gpu_write(writes[i].reg, saved[i]);
    return ok;
  }

  // Runs what is left in the script (end of the capture).
  [[nodiscard]] bool finish() {
    if (!dumper_usable()) return redo_pending_directly();
    if (!flush()) return redo_pending_directly();
    return true;
  }

 private:
  struct Pending {
    uint64_t section;       // index into the snapshot's sections
    uint32_t data_offset;   // in the dumper's data area
    uint32_t reg;           // the register the CPU would read for the section's first word (aperture already applied)
    ScriptWrite writes[3];  // the group's writes, for a direct read again after a failed run
    uint8_t write_count;
  };

  bool dumper_usable() const { return in_.dumper != nullptr && in_.dumper->allocated() && !dumper_failed_; }

  [[nodiscard]] bool dumper_group(ArrayView<const ScriptWrite> writes, SectionKind kind, uint16_t index, uint8_t context,
                                  ArrayView<const Range> ranges, bool through_hlsq, uint32_t hlsq_base) {
    AdrenoGmuCrashDumper& d = *in_.dumper;
    // Room for the group and the end entry, and for its data; else run what is there first.
    const uint64_t entries = writes.size() + ranges.size();
    const uint64_t bytes = uint64_t{range_words(ranges)} * 4;
    if (entries + 1 > AdrenoGmuCrashDumper::kMaxEntries || bytes > AdrenoGmuCrashDumper::kDataBytes || writes.size() > 3) [[unlikely]] {
      return fail_dumper(AdrenoGmuCrashDumper::Status::ScriptFull, 0);
    }
    if (d.entries() + entries + 1 > AdrenoGmuCrashDumper::kMaxEntries || bytes > AdrenoGmuCrashDumper::kDataBytes - d.data_used()) {
      if (!flush()) [[unlikely]] return fail_dumper(report_.dumper, 0);
    }
    for (const ScriptWrite& write : writes) {
      const AdrenoGmuCrashDumper::Status status = d.add_write(write.reg, write.value);
      if (status != AdrenoGmuCrashDumper::Status::Ok) [[unlikely]] return fail_dumper(status, 0);
    }
    uint32_t added = 0;
    for (const Range& range : ranges) {
      const uint32_t reg = through_hlsq ? hlsq_aperture_register(hlsq_base, range.first) : range.first;
      uint32_t offset = 0;
      const AdrenoGmuCrashDumper::Status status = d.add_read(reg, range.count(), &offset);
      if (status != AdrenoGmuCrashDumper::Status::Ok) [[unlikely]] return fail_dumper(status, added);
      ArrayView<uint32_t> unused;
      if (!add(kind, index, context, range.first, range.count(), &unused)) [[unlikely]] return false;
      Pending p{snapshot_.sections().size() - 1, offset, reg, {}, static_cast<uint8_t>(writes.size())};
      for (uint64_t i = 0; i < writes.size(); ++i) p.writes[i] = writes[i];
      if (!pending_.push_back(p)) [[unlikely]] {
        report_.out_of_memory = true;
        return false;
      }
      ++added;
    }
    report_.used_dumper = true;
    return true;
  }

  // A dumper refusal or failure: the `added` sections of the group being built are taken back (the caller reads the whole group directly), the
  // reads already planned are made directly, and the dumper is not used again in this capture.
  [[nodiscard]] bool fail_dumper(AdrenoGmuCrashDumper::Status status, uint32_t added) {
    if (report_.dumper == AdrenoGmuCrashDumper::Status::Ok) report_.dumper = status;
    for (uint32_t i = 0; i < added; ++i) {
      snapshot_.drop_last();
      (void)pending_.remove_at(pending_.count() - 1);
      --report_.sections;
    }
    dumper_failed_ = true;
    if (in_.dumper) in_.dumper->begin_script();
    (void)redo_pending_directly();
    return false;
  }

  // Ends and runs the script, copies the data of every pending read into its section, and begins a new script.
  [[nodiscard]] bool flush() {
    AdrenoGmuCrashDumper& d = *in_.dumper;
    if (pending_.count() == 0 && d.entries() == 0) return true;
    AdrenoGmuCrashDumper::Status status = d.end_script();
    if (status == AdrenoGmuCrashDumper::Status::Ok) {
      AdrenoGmuCrashDumper::RunInput run;
      run.gpu_initialized = in_.gpu_initialized;
      run.after_hang = in_.after_hang;
      run.smmu_stalled = in_.smmu_stalled;
      status = d.run(map_, *in_.chip.gmu, in_.power, *in_.time, run);
      ++report_.dumper_runs;
    }
    if (status != AdrenoGmuCrashDumper::Status::Ok) [[unlikely]] {
      if (report_.dumper == AdrenoGmuCrashDumper::Status::Ok) report_.dumper = status;
      dumper_failed_ = true;
      d.begin_script();
      return false;
    }
    bool ok = true;
    for (const Pending& p : pending_.view()) {
      const ArrayView<uint32_t> out = snapshot_.writable_words(snapshot_.sections()[p.section]);
      ok = ok && d.data(p.data_offset, out);
    }
    d.begin_script();
    if (!ok) [[unlikely]] {
      dumper_failed_ = true;
      return false;
    }
    pending_.clear();
    return true;
  }

  // The reads a failed run did not deliver, made by the CPU (6.4) into the sections they already have.
  [[nodiscard]] bool redo_pending_directly() {
    for (const Pending& p : pending_.view()) {
      const ArrayView<uint32_t> out = snapshot_.writable_words(snapshot_.sections()[p.section]);
      uint32_t saved[3]{};
      for (uint8_t i = 0; i < p.write_count; ++i) {
        saved[i] = map_.gpu_read(p.writes[i].reg);
        map_.gpu_write(p.writes[i].reg, p.writes[i].value);
      }
      for (uint64_t i = 0; i < out.size(); ++i) out[i] = map_.gpu_read(p.reg + static_cast<uint32_t>(i));
      for (uint8_t i = p.write_count; i-- > 0;) map_.gpu_write(p.writes[i].reg, saved[i]);
    }
    pending_.clear();
    return true;
  }

  const CaptureInput& in_;
  AdrenoGmuRegisterMap& map_;
  AdrenoA6xxSnapshot& snapshot_;
  CaptureReport& report_;
  List<Pending> pending_;
  bool dumper_failed_ = false;
};

[[nodiscard]] bool capture_banked_rows(const CaptureInput& in, Capture& capture);

// The banked reads leave the three select registers as they found them, whichever path read them (a script cannot restore a value it never
// read, so the CPU saves and restores them around the whole set).
[[nodiscard]] bool capture_banked(const CaptureInput& in, Capture& capture) {
  AdrenoGmuRegisterMap& map = *in.map;
  const uint32_t aperture = map.gpu_read(kCpApertureCntlCd), select = map.gpu_read(kRbSubBlockSelCntlCd), hlsq = map.gpu_read(kHlsqDbgReadSel);
  const bool ok = capture_banked_rows(in, capture);
  map.gpu_write(kHlsqDbgReadSel, hlsq);
  map.gpu_write(kRbSubBlockSelCntlCd, select);
  map.gpu_write(kCpApertureCntlCd, aperture);
  return ok;
}

[[nodiscard]] bool capture_banked_rows(const CaptureInput& in, Capture& capture) {
  const ChipEntry& chip = *in.chip.entry;
  // Clusters (6.4), both contexts.
  uint16_t row = 0;
  for (const snapshot::Cluster& cluster : snapshot::kClusters) {
    if (cluster_read_on(chip, cluster)) {
      for (uint32_t context = 0; context < kSnapshotContexts; ++context) {
        ScriptWrite writes[2];
        uint32_t n = 0;
        if (cluster.has_select) writes[n++] = {kRbSubBlockSelCntlCd, cluster.select};
        writes[n++] = {kCpApertureCntlCd, cluster_aperture_value(cluster_read_id(chip, cluster), context)};
        if (!capture.group(ArrayView<const ScriptWrite>(writes, n), SectionKind::Cluster, row, static_cast<uint8_t>(context), cluster.ranges,
                           false, 0)) [[unlikely]]
          return false;
      }
    }
    ++row;
  }
  // HLSQ debug-AHB clusters, both contexts.
  row = 0;
  for (const snapshot::DbgAhbCluster& cluster : snapshot::kDbgAhbClusters) {
    for (uint32_t context = 0; context < kSnapshotContexts; ++context) {
      const ScriptWrite write{kHlsqDbgReadSel, hlsq_select_value(cluster.state_type, context)};
      if (!capture.group(ArrayView<const ScriptWrite>(&write, 1), SectionKind::DbgAhb, row, static_cast<uint8_t>(context), cluster.ranges, true,
                         cluster.base)) [[unlikely]]
        return false;
    }
    ++row;
  }
  // HLSQ debug register lists.
  row = 0;
  for (const snapshot::HlsqRegisters& list : snapshot::kHlsqRegisters) {
    const ScriptWrite write{kHlsqDbgReadSel, hlsq_select_value(list.state_type, 0)};
    if (!capture.group(ArrayView<const ScriptWrite>(&write, 1), SectionKind::Hlsq, row, 0, list.ranges, true, list.base)) [[unlikely]]
      return false;
    ++row;
  }
  // Shader and state RAM banks: the aperture from its first register on.
  row = 0;
  for (const snapshot::ShaderBlock& block : snapshot::kShaderBlocks) {
    for (uint32_t bank = 0; bank < snapshot::kShaderBanks; ++bank) {
      const ScriptWrite write{kHlsqDbgReadSel, shader_select_value(block.type, bank)};
      const Range range{kHlsqDbgAhbReadAperture, kHlsqDbgAhbReadAperture + block.dwords - 1};
      if (!capture.group(ArrayView<const ScriptWrite>(&write, 1), SectionKind::Shader, row, static_cast<uint8_t>(bank),
                         ArrayView<const Range>(&range, 1), false, 0)) [[unlikely]]
        return false;
    }
    ++row;
  }
  return capture.finish();
}

}  // namespace

ArrayView<uint32_t> AdrenoA6xxSnapshot::writable_words(const SnapshotSection& section) {
  const ArrayView<uint32_t> all = words_.view();
  if (section.offset > all.size() || section.words > all.size() - section.offset) [[unlikely]] return {};
  return all.subview(section.offset, section.words);
}

CaptureReport capture_state(const CaptureInput& in, AdrenoA6xxSnapshot& snapshot) {
  CaptureReport report;
  snapshot.clear();
  if (!in.map || !in.chip.entry || !in.chip.gmu || !in.time) [[unlikely]] {
    report.gx_off = true;
    return report;
  }
  AdrenoGmuRegisterMap& map = *in.map;
  Capture capture(in, snapshot, report);
  // The GMU lists of Tables.md 5 are those of a full GMU; the A612 RGMU's register dump is not in the document (status file, Open gaps).
  const bool gmu = host_has_gmu(in.chip, in.power) && host_power(in.chip, in.power) != adreno_gmu::PowerControl::Rgmu;
  const bool gx_on = adreno_gmu::gx_is_on(map, *in.chip.gmu, host_power(in.chip, in.power));
  // The GMU lists first: they answer with GX off too.
  if (gmu && !capture.gmu_lists(gx_on)) [[unlikely]] return report;
  if (!gx_on) {
    report.gx_off = true;
    return report;
  }
  const ChipEntry& chip = *in.chip.entry;
  // Plain lists.
  const PlainList gpu_lists[] = {PlainList::A6xx, PlainList::RbRac, PlainList::RbRbp, PlainList::Ahb};
  for (const PlainList list : gpu_lists) {
    if (!capture.gpu_list(list)) [[unlikely]] return report;
  }
  if (is_a660_family(chip) && !capture.gpu_list(PlainList::A660)) [[unlikely]] return report;
  if (!capture.gpu_list(has_gbif(chip) ? PlainList::Gbif : PlainList::Vbif)) [[unlikely]] return report;
  // Clusters, HLSQ and shader banks.
  if (!capture_banked(in, capture)) [[unlikely]] return report;
  // The indexed CP pairs.
  for (uint32_t p = 0; p < kCpIndexedPorts; ++p) {
    const CpIndexedPort port = static_cast<CpIndexedPort>(p);
    const uint32_t words = cp_indexed_words(map, in.chip, port);
    if (words == 0) continue;
    ArrayView<uint32_t> out;
    if (!capture.add(SectionKind::CpIndexed, static_cast<uint16_t>(p), 0, 0, words, &out)) [[unlikely]] return report;
    uint32_t got = 0;
    if (!read_cp_indexed(map, in.chip, port, out, &got) || got != words) [[unlikely]] {
      snapshot.drop_last();
      --report.sections;
    }
  }
  // The debug buses.
  const DebugBusController gx = gx_debug_bus(map.gpu());
  program_debug_bus(gx);
  snapshot::DebugBusEntry blocks[kMaxGxDebugBusBlocks];
  const uint32_t count = gx_debug_bus_blocks(chip, ArrayView<snapshot::DebugBusEntry>(blocks, kMaxGxDebugBusBlocks));
  for (uint32_t i = 0; i < count; ++i) {
    ArrayView<uint32_t> out;
    const uint8_t id = static_cast<uint8_t>(blocks[i].block);
    if (!capture.add(SectionKind::DebugBus, id, 0, 0, blocks[i].count * kDebugBusEntryWords, &out)) [[unlikely]] return report;
    (void)read_debug_bus(gx, id, blocks[i].count, *in.time, out);
  }
  if (in.cx_dbgc) {
    const DebugBusController cx = cx_debug_bus(*in.cx_dbgc);
    program_debug_bus(cx);
    for (const snapshot::DebugBusEntry& block : snapshot::kA6xxCxDebugbusBlocks) {
      ArrayView<uint32_t> out;
      const uint8_t id = static_cast<uint8_t>(block.block);
      if (!capture.add(SectionKind::CxDebugBus, id, 0, 0, block.count * kDebugBusEntryWords, &out)) [[unlikely]] return report;
      (void)read_debug_bus(cx, id, block.count, *in.time, out);
    }
  }
  if (!has_gbif(chip)) {
    ArrayView<uint32_t> out;
    if (!capture.add(SectionKind::VbifTestBus, 0, 0, 0, kVbifTestBusWords, &out)) [[unlikely]] return report;
    (void)read_vbif_test_bus(map.gpu(), out);
  }
  return report;
}

}  // namespace hardware::adreno_a6xx
