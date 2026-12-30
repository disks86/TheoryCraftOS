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

#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xPerfCounters.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCorePacketTables.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xStateRegisters.hpp"
#include "Utility/ByteStream.hpp"

namespace hardware::amd_navi1x {

namespace {

namespace g10 = amd_core::packet::pm4_gfx10;
namespace ev = st::en::VgtEventType;
namespace pm4 = amd_core::pm4;
using amd_core::AmdCorePm4Writer;

static_assert(st::kCpPerfmonCntl == 0x036020 && st::kSqPerfcounterCtrl == 0x036780 && st::kRlcPerfmonClkCntl == 0x037390 &&
                  st::kRlcSpmPerfmonCntl == 0x037200 && st::kRlcSpmPerfmonRingBaseLo == 0x037204 &&
                  st::kRlcSpmPerfmonRingBaseHi == 0x037208 && st::kRlcSpmPerfmonRingSize == 0x03720C &&
                  st::kRlcSpmPerfmonSegmentSize == 0x037210 && st::kRlcSpmPerfmonSe3to0SegmentSize == 0x03727C &&
                  st::kRlcSpmPerfmonGlbSegmentSize == 0x037280 && st::kRlcSpmGlobalMuxselAddr == 0x037224 &&
                  st::kRlcSpmGlobalMuxselData == 0x037228 && st::kRlcSpmSeMuxselAddr == 0x03721C && st::kRlcSpmSeMuxselData == 0x037220,
              "11.13 performance-counter registers");
static_assert(g10::set_uconfig_reg::kOpcode == 0x79 && st::kUconfigBase == 0x30000, "SET_UCONFIG_REG");
static_assert(ev::kPerfcounterStart == 23 && ev::kPerfcounterStop == 24 && ev::kPerfcounterSample == 27, "11.13 events");
static_assert((st::kGrbmGfxIndex_SaBroadcastWrites.mask() | st::kGrbmGfxIndex_InstanceBroadcastWrites.mask() |
               st::kGrbmGfxIndex_SeBroadcastWrites.mask()) == kGrbmBroadcast,
              "GRBM_GFX_INDEX broadcast bits");
static_assert(perf::kBlockCount == sizeof(perf::kBlocks) / sizeof(perf::kBlocks[0]), "the generated block table");

constexpr uint64_t kAddressLimit = uint64_t{1} << 48;
constexpr uint32_t kPerfmonDisableAndReset = 0, kPerfmonStart = 1;
constexpr uint32_t kPartialFlushIndex = 4, kTimestampIndex = 5, kReleaseMemDataSel32 = 1;
constexpr uint32_t kSelectModeShift = 20;            // CNTR_MODE / SPM_MODE [23:20] of every SELECT register
constexpr uint32_t kSecondSelectShift = 10;          // PERF_SEL1 of SELECT, PERF_SEL3 of SELECT1
constexpr uint32_t kSelectEventMask = 0x3FF;
constexpr uint32_t kCopyDataSrcPerf = 4, kCopyDataDstMemory = 5;
constexpr uint32_t kWriteDataWords = 4 + kSpmLineDwords;   // header, control, register, 0, eight entries pairs
constexpr uint32_t kCopyDataWords = 6, kReleaseMemWords = 8, kWaitWords = 7, kUconfigWords = 3, kEventWords = 2;

uint32_t lo(uint64_t v) { return static_cast<uint32_t>(v); }
uint32_t hi(uint64_t v) { return static_cast<uint32_t>(v >> 32); }

// One emission routine serves the dry run that counts words and the run that writes them, so the two can never disagree.
class Out {
 public:
  explicit Out(AmdCorePm4Writer* writer) : writer_(writer) {}
  uint32_t words() const { return words_; }
  // SET_UCONFIG_REG of one register. Written here rather than through AmdCorePm4Writer::set_register, whose user-config range ends at
  // 0x31000 while GFX10's covers 0x30000-0x3FFFF (integration request R7 in the status file); every offset passed is one of the
  // generated user-config constants.
  void uconfig(uint32_t offset, uint32_t value) {
    words_ += kUconfigWords;
    if (writer_ == nullptr) return;
    writer_->word(pm4::type3_header(g10::set_uconfig_reg::kOpcode, 1));
    writer_->word(st::dword_index(offset - st::kUconfigBase));
    writer_->word(value);
  }
  void event(uint32_t type, uint32_t index) {
    words_ += kEventWords;
    if (writer_ == nullptr) return;
    writer_->word(pm4::type3_header(g10::event_write::kOpcode, 0));
    writer_->word(g10::event_write::kEventType.place(type) | g10::event_write::kEventIndex.place(index));
  }
  void word(uint32_t value) {
    ++words_;
    if (writer_ != nullptr) writer_->word(value);
  }
  void wait_memory(uint64_t address, uint32_t value) {
    words_ += kWaitWords;
    if (writer_ != nullptr) writer_->wait_memory(address, value, 0xFFFFFFFFu, amd_core::WaitFunction::kEqual, 4);
  }

 private:
  AmdCorePm4Writer* writer_;
  uint32_t words_ = 0;
};

// Wait for idle: the shader partial flushes (VS for geometry work, 11.10 step 3) on a graphics ring, the compute flush on a compute ring.
void wait_idle(Out& out, DispatchQueue queue) {
  if (queue == DispatchQueue::kGraphics) {
    out.event(ev::kVsPartialFlush, kPartialFlushIndex);
    out.event(ev::kPsPartialFlush, kPartialFlushIndex);
  }
  out.event(ev::kCsPartialFlush, kPartialFlushIndex);
}

bool is_sq(const perf::BlockInfo& block) { return (block.flags & perf::kFlagShader) != 0; }

bool same_instance(PerfInstance a, PerfInstance b) { return a.se == b.se && a.sa == b.sa && a.instance == b.instance; }

bool names_equal(const char* a, const char* b) {
  for (; *a != 0 && *a == *b; ++a, ++b) {
  }
  return *a == *b;
}

// Runs `emit` once to count, checks the request and the room, then once to write.
template <class Emit>
void emit_counted(AmdCorePm4Writer& writer, Emit&& emit) {
  if (!writer.ok()) [[unlikely]] return;
  Out count(nullptr);
  if (!emit(count) || writer.room() < count.words()) [[unlikely]] {
    writer.refuse();
    return;
  }
  Out out(&writer);
  (void)emit(out);
}

template <class Emit>
Optional<uint32_t> count_words(Emit&& emit) {
  Out count(nullptr);
  if (!emit(count)) [[unlikely]] return {};
  return count.words();
}

// --- sampled counters -----------------------------------------------------------------------------------------------------------------

bool build_start(Out& out, const PerfSession& session, const PerfChipShape& shape, DispatchQueue queue) {
  if (!perf_session_valid(session, shape)) [[unlikely]] return false;
  wait_idle(out, queue);
  out.uconfig(st::kCpPerfmonCntl, st::kCpPerfmonCntl_PerfmonState.place(kPerfmonDisableAndReset));
  bool sq = false;
  for (const PerfCounterSelect& c : session.counters) sq |= is_sq(perf::kBlocks[c.block]);
  if (sq) out.uconfig(st::kSqPerfcounterCtrl, session.sq_stages & kSqAllStages);
  out.uconfig(st::kRlcPerfmonClkCntl, st::kRlcPerfmonClkCntl_PerfmonClockState.place(1));
  // Each block instance once, in the order of its first counter.
  const uint64_t n = session.counters.size();
  for (uint64_t i = 0; i < n; ++i) {
    const PerfCounterSelect& first = session.counters[i];
    bool seen = false;
    for (uint64_t j = 0; j < i; ++j) {
      const PerfCounterSelect& earlier = session.counters[j];
      seen |= earlier.block == first.block && same_instance(earlier.instance, first.instance);
    }
    if (seen) continue;
    const perf::BlockInfo& block = perf::kBlocks[first.block];
    out.uconfig(st::kGrbmGfxIndex, *perf_grbm_gfx_index(block, shape, first.instance));
    for (uint64_t j = i; j < n; ++j) {
      const PerfCounterSelect& c = session.counters[j];
      if (c.block != first.block || !same_instance(c.instance, first.instance)) continue;
      out.uconfig(block.select[c.counter], (c.event & kSelectEventMask) | block.select_or);
    }
    for (uint32_t k = 0; k < block.select1_count; ++k) out.uconfig(block.select1[k], 0);
  }
  out.uconfig(st::kGrbmGfxIndex, kGrbmBroadcast);
  out.event(ev::kPerfcounterStart, 0);
  out.uconfig(st::kCpPerfmonCntl, st::kCpPerfmonCntl_PerfmonState.place(kPerfmonStart));
  return true;
}

bool build_stop(Out& out, const PerfSession& session, const PerfChipShape& shape, DispatchQueue queue, uint64_t fence_address,
                uint32_t fence_value, uint64_t results_address) {
  const bool addresses = fence_address < kAddressLimit && (fence_address & 3) == 0 && (results_address & 7) == 0 &&
                         results_address < kAddressLimit && session.counters.size() * 8 <= kAddressLimit - results_address;
  if (!addresses || !perf_session_valid(session, shape)) [[unlikely]] return false;
  // RELEASE_MEM bottom-of-pipe with a 32-bit value, and the wait for it.
  out.word(pm4::type3_header(g10::release_mem::kOpcode, kReleaseMemWords - 2));
  out.word(ev::kBottomOfPipeTs << g10::release_mem::kEventTypeShift | kTimestampIndex << g10::release_mem::kEventIndexShift);
  out.word(kReleaseMemDataSel32 << g10::release_mem::kDataSelShift);
  out.word(lo(fence_address));
  out.word(hi(fence_address));
  out.word(fence_value);
  out.word(0);
  out.word(0);
  out.wait_memory(fence_address, fence_value);
  out.event(ev::kPerfcounterSample, 0);
  wait_idle(out, queue);
  out.event(ev::kPerfcounterStop, 0);
  out.uconfig(st::kCpPerfmonCntl,
              st::kCpPerfmonCntl_PerfmonSampleEnable.place(1) | st::kCpPerfmonCntl_PerfmonState.place(kPerfmonStart));
  uint64_t destination = results_address;
  for (const PerfCounterSelect& c : session.counters) {
    const perf::BlockInfo& block = perf::kBlocks[c.block];
    out.uconfig(st::kGrbmGfxIndex, *perf_grbm_gfx_index(block, shape, c.instance));
    out.word(pm4::type3_header(g10::copy_data::kOpcode, kCopyDataWords - 2));
    out.word(g10::copy_data::kSrcSel.place(kCopyDataSrcPerf) | g10::copy_data::kDstSel.place(kCopyDataDstMemory) |
             g10::copy_data::kCountSel.place(1) | g10::copy_data::kWrConfirm.place(1));
    out.word(st::dword_index(*perf_counter_lo(block, c.counter)));
    out.word(0);
    out.word(lo(destination));
    out.word(hi(destination));
    destination += 8;
  }
  out.uconfig(st::kGrbmGfxIndex, kGrbmBroadcast);
  return true;
}

// --- SPM --------------------------------------------------------------------------------------------------------------------------------

uint32_t div_ceil(uint32_t a, uint32_t b) { return (a + b - 1) / b; }

// The selects entry of a block instance, added when new; null past the capacity.
SpmInstanceSelects* instance_selects(SpmPlan* plan, uint32_t block, PerfInstance instance, uint32_t grbm) {
  for (uint32_t i = 0; i < plan->instance_count; ++i) {
    SpmInstanceSelects& s = plan->instances[i];
    if (s.block == block && same_instance(s.instance, instance)) return &s;
  }
  if (plan->instance_count >= kSpmMaxInstances) [[unlikely]] return nullptr;
  SpmInstanceSelects& s = plan->instances[plan->instance_count++];
  s = SpmInstanceSelects{};
  s.block = block;
  s.instance = instance;
  s.grbm_gfx_index = grbm;
  return &s;
}

// Takes a wire for `event` in the instance: the SQ's next 32-bit counter, else the lowest free 16-bit slot of the first module that has
// one. Sets the wire and whether the counter is even.
bool take_wire(const perf::BlockInfo& block, SpmInstanceSelects* s, uint32_t event, uint32_t* wire, bool* even) {
  if (block.spm_modules == 0) {
    const uint32_t i = s->sq_counters;
    if (i >= block.spm_wires || i >= block.select_count) return false;
    s->select[i] = (event & kSelectEventMask) | kSpmSqMode << kSelectModeShift | block.select_or;
    s->used = static_cast<uint16_t>(s->used | 1u << i);
    s->sq_counters = static_cast<uint8_t>(i + 1);
    *wire = i;
    *even = true;   // 32-bit counters are always even
    return true;
  }
  const uint32_t wires_per_module = block.spm_wires / block.spm_modules;
  const uint32_t slots = 2 * wires_per_module < 4 ? 2 * wires_per_module : 4u;
  for (uint32_t m = 0; m < block.spm_modules && m < perf::kMaxSelect1; ++m) {
    const uint32_t open_slots = ~uint32_t{s->slots[m]} & ((1u << slots) - 1);
    if (open_slots == 0) continue;
    const uint32_t k = static_cast<uint32_t>(__builtin_ctz(open_slots));
    if (m >= block.select_count || (k >= 2 && m >= block.select1_count)) [[unlikely]] return false;
    const uint32_t sel = event & kSelectEventMask;
    switch (k) {
      case 0: s->select[m] |= sel | kSpmGenericCounterMode << kSelectModeShift; break;
      case 1: s->select[m] |= sel << kSecondSelectShift; break;
      case 2: s->select1[m] |= sel; break;
      default: s->select1[m] |= sel << kSecondSelectShift; break;
    }
    s->slots[m] = static_cast<uint8_t>(s->slots[m] | 1u << k);
    s->used = static_cast<uint16_t>(s->used | 1u << m);
    *wire = m * wires_per_module + k / 2;
    *even = k % 2 == 0;
    return true;
  }
  return false;
}

bool ring_valid(const SpmPlan& plan, const SpmRing& ring) {
  const bool address = ring.address < kAddressLimit && (ring.address & 31) == 0;
  const uint64_t need = kSpmRingHeaderBytes + uint64_t{kSpmLineBytes} * plan.total_lines;
  const bool size = (ring.bytes & 31) == 0 && ring.bytes >= need;
  const bool interval = ring.sample_interval >= kSpmMinSampleInterval && ring.sample_interval <= 0xFFFF;
  return address & size & interval & (plan.total_lines != 0) & (plan.shader_engines <= kSpmMaxShaderEngines);
}

void put_lines(Out& out, const SpmPlan& plan, uint32_t segment, uint32_t addr_reg, uint32_t data_reg) {
  for (uint32_t line = 0; line < plan.line_count[segment]; ++line) {
    out.uconfig(addr_reg, line * kSpmLineDwords);
    // WRITE_DATA of the eight dwords to the data register, no address increment, from the micro engine with write confirm.
    out.word(pm4::type3_header(g10::write_data::kOpcode, kWriteDataWords - 2));
    out.word(g10::write_data::kDstSel.place(0) | g10::write_data::kAddrIncr.place(1) | g10::write_data::kWrConfirm.place(1));
    out.word(st::dword_index(data_reg));
    out.word(0);
    uint32_t dwords[kSpmLineDwords];
    spm_line_dwords(plan, segment, line, ArrayView<uint32_t>(dwords));
    for (uint32_t d : dwords) out.word(d);
  }
}

bool build_spm_setup(Out& out, const SpmPlan& plan, const SpmRing& ring) {
  if (!ring_valid(plan, ring)) [[unlikely]] return false;
  // Step 1.
  out.uconfig(st::kRlcSpmPerfmonCntl, st::kRlcSpmPerfmonCntl_PerfmonRingMode.place(0) |
                                          st::kRlcSpmPerfmonCntl_PerfmonSampleInterval.place(ring.sample_interval));
  out.uconfig(st::kRlcSpmPerfmonRingBaseLo, lo(ring.address));
  out.uconfig(st::kRlcSpmPerfmonRingBaseHi, st::kRlcSpmPerfmonRingBaseHi_RingBaseHi.place(hi(ring.address)));
  out.uconfig(st::kRlcSpmPerfmonRingSize, ring.bytes);
  out.uconfig(st::kRlcSpmAccumMode, 0);
  // Step 2.
  out.uconfig(st::kRlcSpmPerfmonSegmentSize, 0);
  out.uconfig(st::kRlcSpmPerfmonSe3to0SegmentSize, st::kRlcSpmPerfmonSe3to0SegmentSize_Se0NumLine.place(plan.line_count[1]) |
                                                       st::kRlcSpmPerfmonSe3to0SegmentSize_Se1NumLine.place(plan.line_count[2]) |
                                                       st::kRlcSpmPerfmonSe3to0SegmentSize_Se2NumLine.place(plan.line_count[3]) |
                                                       st::kRlcSpmPerfmonSe3to0SegmentSize_Se3NumLine.place(plan.line_count[4]));
  out.uconfig(st::kRlcSpmPerfmonGlbSegmentSize, st::kRlcSpmPerfmonGlbSegmentSize_PerfmonSegmentSize.place(plan.total_lines) |
                                                    st::kRlcSpmPerfmonGlbSegmentSize_GlobalNumLine.place(plan.line_count[0]));
  // Step 3: the global lines broadcast, then each engine's.
  out.uconfig(st::kGrbmGfxIndex, kGrbmBroadcast);
  put_lines(out, plan, kSpmGlobalSegment, st::kRlcSpmGlobalMuxselAddr, st::kRlcSpmGlobalMuxselData);
  for (uint32_t se = 0; se < plan.shader_engines; ++se) {
    if (plan.line_count[1 + se] == 0) continue;
    out.uconfig(st::kGrbmGfxIndex, st::kGrbmGfxIndex_SeIndex.place(se) | st::kGrbmGfxIndex_SaBroadcastWrites.place(1) |
                                       st::kGrbmGfxIndex_InstanceBroadcastWrites.place(1));
    put_lines(out, plan, 1 + se, st::kRlcSpmSeMuxselAddr, st::kRlcSpmSeMuxselData);
  }
  // Step 4: the selects of each instance.
  for (uint32_t i = 0; i < plan.instance_count; ++i) {
    const SpmInstanceSelects& s = plan.instances[i];
    const perf::BlockInfo& block = perf::kBlocks[s.block];
    out.uconfig(st::kGrbmGfxIndex, s.grbm_gfx_index);
    for (uint32_t m = 0; m < block.select_count; ++m) {
      if ((s.used >> m & 1u) == 0) continue;
      out.uconfig(block.select[m], s.select[m]);
      if (m < block.select1_count) out.uconfig(block.select1[m], s.select1[m]);
    }
  }
  out.uconfig(st::kGrbmGfxIndex, kGrbmBroadcast);
  return true;
}

void emit_perfmon_state(AmdCorePm4Writer& writer, uint32_t spm_state) {
  emit_counted(writer, [&](Out& out) {
    out.uconfig(st::kCpPerfmonCntl, st::kCpPerfmonCntl_PerfmonState.place(kPerfmonDisableAndReset) |
                                        st::kCpPerfmonCntl_SpmPerfmonState.place(spm_state));
    return true;
  });
}

}  // namespace

// --- blocks and instances ---------------------------------------------------------------------------------------------------------

Optional<uint32_t> perf_block_index(const char* name) {
  if (name == nullptr) [[unlikely]] return {};
  for (uint32_t i = 0; i < perf::kBlockCount; ++i) {
    if (names_equal(perf::kBlocks[i].name, name)) return i;
  }
  return {};
}

uint32_t perf_block_instances(const perf::BlockInfo& block, const PerfChipShape& shape) {
  if (block.instances != 0) return block.instances;
  if ((block.flags & perf::kFlagInstanceGroups) != 0) return shape.instance_groups;
  return 1;
}

Optional<uint32_t> perf_grbm_gfx_index(const perf::BlockInfo& block, const PerfChipShape& shape, PerfInstance in) {
  const bool instance_ok = in.instance < perf_block_instances(block, shape) && in.instance <= 0xFF;
  uint32_t value = st::kGrbmGfxIndex_InstanceIndex.place(in.instance);
  switch (block.scope) {
    case perf::Scope::kGlobal:
      if (!instance_ok || in.se != 0 || in.sa != 0) [[unlikely]] return {};
      return value | st::kGrbmGfxIndex_SeBroadcastWrites.place(1) | st::kGrbmGfxIndex_SaBroadcastWrites.place(1);
    case perf::Scope::kShaderEngine:
      if (!instance_ok || in.se >= shape.shader_engines || in.sa != 0) [[unlikely]] return {};
      return value | st::kGrbmGfxIndex_SeIndex.place(in.se) | st::kGrbmGfxIndex_SaBroadcastWrites.place(1);
    case perf::Scope::kShaderArray:
      if (!instance_ok || in.se >= shape.shader_engines || in.sa >= shape.arrays_per_engine) [[unlikely]] return {};
      return value | st::kGrbmGfxIndex_SeIndex.place(in.se) | st::kGrbmGfxIndex_SaIndex.place(in.sa);
  }
  return {};
}

Optional<uint32_t> perf_counter_lo(const perf::BlockInfo& block, uint32_t counter) {
  if (counter >= block.counters) [[unlikely]] return {};
  if (block.counter_lo_count > 1) {
    if (counter >= block.counter_lo_count) [[unlikely]] return {};
    return block.counter_lo[counter];
  }
  return block.counter_lo[0] + 8 * counter;
}

// --- sampled counters -------------------------------------------------------------------------------------------------------------

bool perf_session_valid(const PerfSession& session, const PerfChipShape& shape) {
  const uint64_t n = session.counters.size();
  if (n == 0) [[unlikely]] return false;
  for (uint64_t i = 0; i < n; ++i) {
    const PerfCounterSelect& c = session.counters[i];
    if (c.block >= perf::kBlockCount) [[unlikely]] return false;
    const perf::BlockInfo& block = perf::kBlocks[c.block];
    const bool counter = c.counter < block.counters && c.counter < block.select_count && perf_counter_lo(block, c.counter).has_value();
    if (!counter || c.event >= block.selectors || !perf_grbm_gfx_index(block, shape, c.instance)) [[unlikely]] return false;
    for (uint64_t j = 0; j < i; ++j) {
      const PerfCounterSelect& e = session.counters[j];
      if (e.block == c.block && e.counter == c.counter && same_instance(e.instance, c.instance)) [[unlikely]] return false;
    }
  }
  return true;
}

Optional<uint32_t> perf_start_words(const PerfSession& session, const PerfChipShape& shape, DispatchQueue queue) {
  return count_words([&](Out& out) { return build_start(out, session, shape, queue); });
}

void emit_perf_start(AmdCorePm4Writer& writer, const PerfSession& session, const PerfChipShape& shape, DispatchQueue queue) {
  emit_counted(writer, [&](Out& out) { return build_start(out, session, shape, queue); });
}

Optional<uint32_t> perf_stop_words(const PerfSession& session, const PerfChipShape& shape, DispatchQueue queue) {
  return count_words([&](Out& out) { return build_stop(out, session, shape, queue, 0, 0, 0); });
}

void emit_perf_stop(AmdCorePm4Writer& writer, const PerfSession& session, const PerfChipShape& shape, DispatchQueue queue,
                    uint64_t fence_address, uint32_t fence_value, uint64_t results_address) {
  emit_counted(writer, [&](Out& out) { return build_stop(out, session, shape, queue, fence_address, fence_value, results_address); });
}

// --- SPM --------------------------------------------------------------------------------------------------------------------------------

SpmStatus plan_spm(ArrayView<const SpmCounter> counters, const PerfChipShape& shape, SpmPlan* plan) {
  *plan = SpmPlan{};
  if (shape.shader_engines > kSpmMaxShaderEngines) [[unlikely]] return SpmStatus::kBadCounter;
  if (counters.size() > kSpmMaxCounters) [[unlikely]] return SpmStatus::kTooMany;
  plan->shader_engines = shape.shader_engines;
  uint32_t even[kSpmSegments] = {kSpmTimestampEntries, 0, 0, 0, 0};
  uint32_t odd[kSpmSegments] = {};
  for (uint32_t e = 0; e < kSpmTimestampEntries; ++e) plan->lines[kSpmGlobalSegment][0][e] = kSpmTimestampEntry;
  for (const SpmCounter& c : counters) {
    if (c.block >= perf::kBlockCount) [[unlikely]] return SpmStatus::kBadCounter;
    const perf::BlockInfo& block = perf::kBlocks[c.block];
    const Optional<uint32_t> grbm = perf_grbm_gfx_index(block, shape, c.instance);
    const bool fits_entry = c.instance.instance < 32 && c.instance.sa < 2 && block.spm_block_select < 16;
    if (!block.spm || !grbm || c.event >= block.selectors || !fits_entry) [[unlikely]] return SpmStatus::kBadCounter;
    SpmInstanceSelects* s = instance_selects(plan, c.block, c.instance, *grbm);
    if (s == nullptr) [[unlikely]] return SpmStatus::kTooMany;
    uint32_t wire = 0;
    bool is_even = true;
    if (!take_wire(block, s, c.event, &wire, &is_even)) [[unlikely]] return SpmStatus::kNoWire;
    const uint32_t counter = 2 * wire + (is_even ? 0u : 1u);
    if (counter > 0x3F) [[unlikely]] return SpmStatus::kNoWire;
    const uint32_t segment = block.spm_se ? 1 + c.instance.se : kSpmGlobalSegment;
    uint32_t& filled = is_even ? even[segment] : odd[segment];
    const uint32_t line = 2 * (filled / kSpmEntriesPerLine) + (is_even ? 0u : 1u);
    if (line >= kSpmMaxLines) [[unlikely]] return SpmStatus::kTooMany;
    SpmCounterPlace& place = plan->places[plan->counter_count++];
    place.segment = static_cast<uint8_t>(segment);
    place.line = static_cast<uint8_t>(line);
    place.entry = static_cast<uint8_t>(filled % kSpmEntriesPerLine);
    place.even = is_even;
    const uint32_t sa = block.scope == perf::Scope::kShaderArray ? c.instance.sa : 0u;
    place.muxsel = static_cast<uint16_t>(counter | uint32_t{block.spm_block_select} << 6 | sa << 10 | c.instance.instance << 11);
    plan->lines[segment][line][place.entry] = place.muxsel;
    ++filled;
  }
  for (uint32_t s = 0; s < kSpmSegments; ++s) {
    const uint32_t e = div_ceil(even[s], kSpmEntriesPerLine), o = div_ceil(odd[s], kSpmEntriesPerLine);
    plan->line_count[s] = e > o ? 2 * e - 1 : 2 * o;
    if (s <= shape.shader_engines) plan->total_lines += plan->line_count[s];
  }
  return SpmStatus::kOk;
}

void spm_line_dwords(const SpmPlan& plan, uint32_t segment, uint32_t line, ArrayView<uint32_t> out) {
  if (segment >= kSpmSegments || line >= kSpmMaxLines || out.size() < kSpmLineDwords) [[unlikely]] return;
  for (uint32_t d = 0; d < kSpmLineDwords; ++d) {
    out[d] = uint32_t{plan.lines[segment][line][2 * d]} | uint32_t{plan.lines[segment][line][2 * d + 1]} << 16;
  }
}

Optional<uint32_t> spm_setup_words(const SpmPlan& plan, const SpmRing& ring) {
  return count_words([&](Out& out) { return build_spm_setup(out, plan, ring); });
}

void emit_spm_setup(AmdCorePm4Writer& writer, const SpmPlan& plan, const SpmRing& ring) {
  emit_counted(writer, [&](Out& out) { return build_spm_setup(out, plan, ring); });
}

void emit_spm_start(AmdCorePm4Writer& writer) { emit_perfmon_state(writer, kPerfmonStart); }
// GFX10 leaves SPM_PERFMON_STATE at "start" when stopping (as Mesa does for the SQ counters).
void emit_spm_stop(AmdCorePm4Writer& writer) { emit_perfmon_state(writer, kPerfmonStart); }
void emit_spm_reset(AmdCorePm4Writer& writer) { emit_perfmon_state(writer, kPerfmonDisableAndReset); }

Optional<SpmRingContents> spm_ring_contents(ArrayView<const uint8_t> ring, uint32_t total_lines) {
  if (total_lines == 0 || ring.size() < kSpmRingHeaderBytes) [[unlikely]] return {};
  ByteReader in(ring);
  const uint64_t written = in.le32();
  const uint64_t capacity = ring.size() - kSpmRingHeaderBytes;
  const uint64_t sample_bytes = uint64_t{kSpmLineBytes} * total_lines;
  const uint64_t usable = written < capacity ? written : capacity;
  SpmRingContents c;
  c.samples = static_cast<uint32_t>(usable / sample_bytes);
  c.overflow = written % sample_bytes != 0 || written > capacity;
  return c;
}

Optional<uint64_t> spm_sample_timestamp(ArrayView<const uint8_t> ring, uint32_t total_lines, uint32_t sample) {
  ArrayView<const uint8_t> bytes;
  const uint64_t at = kSpmRingHeaderBytes + uint64_t{sample} * total_lines * kSpmLineBytes;
  if (total_lines == 0 || !ring.try_subview(at, 8, &bytes)) [[unlikely]] return {};
  ByteReader in(bytes);
  return in.le64();
}

Optional<uint16_t> spm_counter_value(ArrayView<const uint8_t> ring, const SpmPlan& plan, uint32_t sample, uint32_t counter) {
  if (counter >= plan.counter_count || plan.total_lines == 0) [[unlikely]] return {};
  const SpmCounterPlace& place = plan.places[counter];
  uint64_t line = place.line;
  for (uint32_t s = 0; s < place.segment; ++s) line += plan.line_count[s];
  const uint64_t at = kSpmRingHeaderBytes + (uint64_t{sample} * plan.total_lines + line) * kSpmLineBytes + 2u * place.entry;
  ArrayView<const uint8_t> bytes;
  if (!ring.try_subview(at, 2, &bytes)) [[unlikely]] return {};
  ByteReader in(bytes);
  return in.le16();
}

}  // namespace hardware::amd_navi1x
