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
// Host test of docs/Hardware/AMD/VolcanicIslandsPolaris.Debug.md (wave dumps, performance counters, thread trace) and of the barriers of
// VolcanicIslandsPolaris.Descriptors.md section 7: the generated block and event tables against the companions' counts, every
// barrier step word by word, the counter sampling and the thread trace as PM4 and end to end on the board model (the CP model runs
// the packets, the GPU model answers the banked counter registers per SE), the wave dump through the SQ indirect registers (also from
// four threads), and every refusal, timeout and allocation failure.
#include <stdio.h>
#include <string.h>
#include <algorithm>
#include <atomic>
#include <thread>
#include <vector>
#include "FakeAmdPolarisBoard.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisBarrier.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisDebug.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisEngines.hpp"

using namespace hardware;
using namespace hardware::amd_polaris;
using namespace fakepolaris;
using tables::PerfBlockId;

static std::atomic<int> g_failed{0};
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

struct Board : BoardHardware {
  explicit Board(Chip chip_ = Chip::Polaris10) : BoardHardware(chip_), access(bar, time, chip_info(chip_)), engines(arena, access, &doorbells, &files) {
    gart_of = [this] { return engines.gart(); };
    BiosGfxCounts counts{4, 1, 4, 8, 9, 16};
    if (!gfx_config(chip_info(chip), &counts, &config.gfx)) printf("FAILED: gfx_config\n");
    config.vram = &vram;
    config.kernel_vram_offset = 0;
    config.fb = fb_range(0x00FF00F4);
    config.identity.chip = chip;
    config.identity.device = 0x67DF;
    config.identity.revision = 0xE7;
    config.num_kcq = 2;
  }
  ~Board() { engines.stop(); }
  bool start() {
    if (engines.load_firmware(Variants{}) != FirmwareSetStatus::Done) return false;
    const bool started = engines.start(config);
    if (!started) printf("bring-up stopped at %s: %s\n", engine_stage_name(engines.stage()), engines.detail());
    return started;
  }
  AmdPolarisAccess access;
  AmdPolarisEngines engines;
  EngineConfig config;
};

// A decoded type-3 packet.
struct Packet {
  uint32_t opcode;
  std::vector<uint32_t> body;
};
std::vector<Packet> decode(ArrayView<const uint32_t> words) {
  std::vector<Packet> out;
  uint64_t i = 0;
  while (i < words.size()) {
    const uint32_t header = words[i++];
    if (header == kPm4NopPad) continue;
    if ((header >> 30) != 3) {
      printf("FAILED: not a type-3 header 0x%x\n", header);
      ++g_failed;
      break;
    }
    Packet p;
    p.opcode = (header >> 8) & 0xFF;
    const uint32_t count = ((header >> 16) & 0x3FFF) + 1;
    for (uint32_t k = 0; k < count && i < words.size(); ++k) p.body.push_back(words[i++]);
    out.push_back(p);
  }
  return out;
}
// The (dword index, value) pairs of the SET_UCONFIG_REG packets.
std::vector<std::pair<uint32_t, uint32_t>> uconfig_writes(const std::vector<Packet>& packets) {
  std::vector<std::pair<uint32_t, uint32_t>> out;
  for (const Packet& p : packets) {
    if (p.opcode != pm4::kOpSetUconfigReg) continue;
    for (uint64_t k = 1; k < p.body.size(); ++k) out.push_back({0xC000 + (p.body[0] & 0xFFFF) + static_cast<uint32_t>(k - 1), p.body[k]});
  }
  return out;
}
uint32_t popcount(const uint32_t (&bits)[tables::kPerfEventWords]) {
  uint32_t n = 0;
  for (const uint32_t w : bits) n += static_cast<uint32_t>(__builtin_popcount(w));
  return n;
}

GfxConfig small_config() {
  GfxConfig config;
  config.shader_engines = 2;
  config.sh_per_se = 1;
  config.backends_per_se = 2;
  config.cu_per_sh = 8;
  config.texture_channel_caches = 8;
  return config;
}

// ------------------------------------------------------------------------------------------------------------------- tables

void test_tables() {
  // PerfCounters companion section 1: named entries per version.
  CHECK_EQ(popcount(perf_block(PerfBlockId::Cb).named80), 396);
  CHECK_EQ(popcount(perf_block(PerfBlockId::Cb).named81), 405);
  CHECK_EQ(popcount(perf_block(PerfBlockId::Db).named80), 257);
  CHECK_EQ(popcount(perf_block(PerfBlockId::Db).named81), 266);
  CHECK_EQ(popcount(perf_block(PerfBlockId::Sq).named80), 292);
  CHECK_EQ(popcount(perf_block(PerfBlockId::Tcc).named80), 236);
  CHECK_EQ(popcount(perf_block(PerfBlockId::Tcp).named81), 196);
  CHECK_EQ(popcount(perf_block(PerfBlockId::Td).named81), 56);
  CHECK_EQ(popcount(perf_block(PerfBlockId::PaSu).named80), 153);
  CHECK_EQ(popcount(perf_block(PerfBlockId::PaSc).named81), 397);
  CHECK_EQ(popcount(perf_block(PerfBlockId::Cpc).named80), 25);
  CHECK_EQ(popcount(perf_block(PerfBlockId::Wd).named80), 37);
  CHECK(!perf_block(PerfBlockId::Sx).has_named && !perf_block(PerfBlockId::Gds).has_named);
  // Debug companion 2.1: registers.
  const tables::PerfBlock& cb = perf_block(PerfBlockId::Cb);
  CHECK_EQ(cb.counters, 4);
  CHECK(cb.per_se && cb.instances);
  CHECK_EQ(cb.select[0], 0x37004);
  CHECK_EQ(cb.select[3], 0x37014);
  CHECK_EQ(cb.select1_count, 1);
  CHECK_EQ(cb.select1[0], 0x37008);
  CHECK_EQ(cb.counter_lo[0], 0x35018);
  CHECK_EQ(cb.counter_lo[3], 0x35030);
  const tables::PerfBlock& cpf = perf_block(PerfBlockId::Cpf);
  CHECK(!cpf.per_se);
  CHECK_EQ(cpf.counter_lo[1], 0x34020);
  CHECK_EQ(perf_block(PerfBlockId::Grbm).counter_lo[1], 0x3410C);
  CHECK_EQ(perf_block(PerfBlockId::Spi).select1_count, 4);
  CHECK_EQ(perf_block(PerfBlockId::Spi).select1[3], 0x3661C);
  const tables::PerfBlock& sq = perf_block(PerfBlockId::Sq);
  CHECK_EQ(sq.counters, 8);
  CHECK(sq.stage_filtered);
  CHECK_EQ(sq.select[15], 0x3673C);
  CHECK_EQ(sq.counter_lo[7], 0x34738);
  CHECK(perf_block(PerfBlockId::Ta).shader_window);
  // Events: GFX 8.1 additions only on Stoney; SX and GDS by count.
  CHECK(!perf_event_valid(chip_info(Chip::Polaris10), PerfBlockId::Cb, 0x18C));
  CHECK(perf_event_valid(chip_info(Chip::Stoney), PerfBlockId::Cb, 0x18C));
  CHECK(perf_event_valid(chip_info(Chip::Polaris10), PerfBlockId::Cb, 0x18B));
  CHECK(!perf_event_valid(chip_info(Chip::Polaris10), PerfBlockId::Sq, 0x124));   // a gap in SQ_PERF_SEL
  CHECK(perf_event_valid(chip_info(Chip::Polaris10), PerfBlockId::Sx, 33));
  CHECK(!perf_event_valid(chip_info(Chip::Polaris10), PerfBlockId::Sx, 34));
  CHECK(perf_event_valid(chip_info(Chip::Polaris10), PerfBlockId::Gds, 120));
  CHECK(!perf_event_valid(chip_info(Chip::Polaris10), PerfBlockId::Gds, 121));
  CHECK(!perf_event_valid(chip_info(Chip::Polaris10), PerfBlockId::Count, 0));
  CHECK(!perf_event_valid(chip_info(Chip::Polaris10), PerfBlockId::Cb, 0xFFFF));
  for (uint32_t s = 0; s <= static_cast<uint32_t>(PerfStatus::Busy); ++s) CHECK(strcmp(perf_status_name(static_cast<PerfStatus>(s)), "?") != 0);
}

// ------------------------------------------------------------------------------------------------------------------- barriers

void test_barriers() {
  BarrierState state;
  state.counter_address = 0x1000;
  state.eop_bug_address = 0x2000;
  uint32_t words[256];
  {
    // CB flush, L2 invalidate, end of pipe and PFP sync on the graphics ring.
    AmdPolarisCommandWriter w(ArrayView<uint32_t>(words, 256));
    CHECK(pm4_barrier(w, Pm4Ring::Graphics, barrier::kFlushCbData | barrier::kInvL2 | barrier::kWaitEndOfPipe | barrier::kPfpSyncMe, state));
    const std::vector<Packet> p = decode(w.written());
    CHECK_EQ(p.size(), 7);
    // Step 1: FLUSH_AND_INV_CB_DATA_TS, no data.
    CHECK_EQ(p[0].opcode, pm4::kOpEventWriteEop);
    CHECK_EQ(p[0].body[0], 45u | 5u << 8);
    CHECK_EQ(p[0].body[2] >> 29, 0);
    // Step 3: the VS flush the target flush brings (index 4).
    CHECK_EQ(p[1].opcode, pm4::kOpEventWrite);
    CHECK_EQ(p[1].body[0], 15u | 4u << 8);
    // Step 4: the dummy event, the counter write with the L2 actions, the wait.
    CHECK_EQ(p[2].body[0], 40u | 5u << 8);
    CHECK_EQ(p[2].body[1], 0x2000);
    CHECK_EQ(p[2].body[3], 0);
    CHECK_EQ(p[3].body[0], 40u | 5u << 8 | pm4::kBitEopTcActionEn | pm4::kBitEopTcWbActionEn);
    CHECK_EQ(p[3].body[1], 0x1000);
    CHECK_EQ(p[3].body[2] >> 29, 1);
    CHECK_EQ(p[3].body[3], 1);
    CHECK_EQ(p[4].opcode, pm4::kOpWaitRegMem);
    CHECK_EQ(p[4].body[0] & 0x17, 3u | 1u << 4);   // equal, memory
    CHECK_EQ(p[4].body[3], 1);
    CHECK_EQ(p[4].body[5], 4);
    // Step 6: SURFACE_SYNC with the CB bits and L1 (L2 went into the event), ME.
    CHECK_EQ(p[5].opcode, pm4::kOpSurfaceSync);
    CHECK_EQ(p[5].body[0], pm4::kBitCbActionEna | 0xFFu << 6 | pm4::kBitTcl1ActionEna | kCoherEngineMe);
    CHECK_EQ(p[5].body[1], 0xFFFFFFFF);
    CHECK_EQ(p[5].body[3], 0xA);
    CHECK_EQ(p[6].opcode, pm4::kOpPfpSyncMe);
    CHECK_EQ(state.counter, 1);
  }
  {
    // L2 invalidation without an end-of-pipe wait stays in CP_COHER_CNTL; a write-back only is TC_WB | TC_NC.
    CHECK_EQ(barrier_coher_cntl(barrier::kInvL2, false), pm4::kBitTcActionEna | pm4::kBitTcl1ActionEna | pm4::kBitTcWbActionEna);
    CHECK_EQ(barrier_coher_cntl(barrier::kWbL2, false), pm4::kBitTcWbActionEna | kCoherTcNcActionEna);
    CHECK_EQ(barrier_coher_cntl(barrier::kFlushDbData | barrier::kInvIcache | barrier::kInvKcache, false),
             pm4::kBitDbActionEna | pm4::kBitDbDestBaseEna | pm4::kBitShIcacheActionEna | pm4::kBitShKcacheActionEna);
    // DB metadata and PS wait: FLUSH_AND_INV_DB_META, PS_PARTIAL_FLUSH (no VS flush then).
    AmdPolarisCommandWriter w(ArrayView<uint32_t>(words, 256));
    CHECK(pm4_barrier(w, Pm4Ring::Graphics, barrier::kFlushDbMeta | barrier::kWaitPs | barrier::kStreamoutSync | barrier::kVgtFlush, state));
    const std::vector<Packet> p = decode(w.written());
    CHECK_EQ(p.size(), 4);
    CHECK_EQ(p[0].body[0], 44);
    CHECK_EQ(p[1].body[0], 16u | 4u << 8);
    CHECK_EQ(p[2].body[0], 8);
    CHECK_EQ(p[3].body[0], 36);
    CHECK_EQ(state.counter, 1);   // no end-of-pipe wait
  }
  {
    // Compute: CS wait and the L1 invalidation through ACQUIRE_MEM; the metadata L2 invalidation through RELEASE_MEM and a wait.
    AmdPolarisCommandWriter w(ArrayView<uint32_t>(words, 256));
    CHECK(pm4_barrier(w, Pm4Ring::Compute, barrier::kWaitCs | barrier::kInvL1 | barrier::kInvL2Metadata, state));
    const std::vector<Packet> p = decode(w.written());
    CHECK_EQ(p.size(), 4);
    CHECK_EQ(p[0].body[0], 7u | 4u << 8);
    CHECK_EQ(p[1].opcode, pm4::kOpReleaseMem);
    CHECK_EQ(p[1].body[0], 40u | 5u << 8 | pm4::kBitEopTcActionEn | pm4::kBitEopTcWbActionEn);
    CHECK_EQ(p[1].body[1] >> 29, 1);
    CHECK_EQ(p[1].body[2], 0x1000);
    CHECK_EQ(p[1].body[4], 2);
    CHECK_EQ(p[2].opcode, pm4::kOpWaitRegMem);
    CHECK_EQ(p[3].opcode, pm4::kOpAcquireMem);
    CHECK_EQ(p[3].body.size(), 6);
    CHECK_EQ(p[3].body[0], pm4::kBitTcl1ActionEna | kCoherEngineMe);
    CHECK_EQ(p[3].body[2], 0xFF);
    CHECK_EQ(state.counter, 2);
  }
  {
    // Refusals leave the writer untouched; nothing to do writes nothing.
    AmdPolarisCommandWriter w(ArrayView<uint32_t>(words, 256));
    CHECK(!pm4_barrier(w, Pm4Ring::Compute, barrier::kFlushCbData, state));
    CHECK(!pm4_barrier(w, Pm4Ring::Compute, barrier::kPfpSyncMe, state));
    CHECK(!pm4_barrier(w, Pm4Ring::Kiq, barrier::kWaitCs, state));
    CHECK(!pm4_barrier(w, Pm4Ring::Graphics, 1u << 20, state));
    BarrierState bad = state;
    bad.counter_address = 0x1002;
    CHECK(!pm4_barrier(w, Pm4Ring::Graphics, barrier::kWaitEndOfPipe, bad));
    CHECK_EQ(w.size(), 0);
    CHECK(pm4_barrier(w, Pm4Ring::Graphics, 0, state));
    CHECK_EQ(w.size(), 0);
    // No room at every size: nothing left, the counter unchanged.
    const uint32_t flags = barrier::kFlushCbData | barrier::kFlushCbMeta | barrier::kWaitEndOfPipe | barrier::kInvL2 | barrier::kPfpSyncMe;
    AmdPolarisCommandWriter full(ArrayView<uint32_t>(words, 256));
    BarrierState copy = state;
    CHECK(pm4_barrier(full, Pm4Ring::Graphics, flags, copy));
    for (uint64_t size = 0; size < full.size(); ++size) {
      AmdPolarisCommandWriter small(ArrayView<uint32_t>(words, size));
      BarrierState s = state;
      CHECK(!pm4_barrier(small, Pm4Ring::Graphics, flags, s));
      CHECK_EQ(small.size(), 0);
      CHECK_EQ(s.counter, state.counter);
    }
  }
  {
    // End-of-shader events.
    AmdPolarisCommandWriter w(ArrayView<uint32_t>(words, 256));
    CHECK(pm4_end_of_shader(w, kEventCsDone, 0x123456780ull, 2, 7));
    CHECK(!pm4_end_of_shader(w, kEventBottomOfPipeTs, 0x1000, 2, 7));
    CHECK(!pm4_end_of_shader(w, kEventPsDone, 0x1002, 2, 7));
    const std::vector<Packet> p = decode(w.written());
    CHECK_EQ(p.size(), 1);
    CHECK_EQ(p[0].opcode, pm4::kOpEventWriteEos);
    CHECK_EQ(p[0].body[0], 47u | 6u << 8);
    CHECK_EQ(p[0].body[1], 0x23456780);
    CHECK_EQ(p[0].body[2], 1u | 2u << 29);
    CHECK_EQ(p[0].body[3], 7);
    CHECK(!pm4_end_of_pipe(w, kEventBottomOfPipeTs, 0, 0x1004, 2, 0));   // 64-bit data needs 8-byte alignment
    CHECK(!pm4_release_mem(w, kEventBottomOfPipeTs, 0, 0x1000, 3, 0));
  }
}

// The barrier runs on the CP model: the wait finds the value the event wrote.
void test_barrier_on_ring() {
  Board b;
  CHECK(b.start());
  AmdPolarisGartBuffer memory;
  CHECK(memory.allocate(b.arena, *b.engines.gart(), 4096) == VmResult::Done);
  BarrierState state;
  state.counter_address = memory.gpu_address(0);
  state.eop_bug_address = memory.gpu_address(64);
  const uint32_t waits = b.cp.failed_waits();
  for (uint32_t i = 0; i < 3; ++i) {
    uint32_t sequence = 0;
    const CpStatus sent = b.engines.cp().graphics().submit(
        [&](AmdPolarisCommandWriter& w, uint64_t) { return pm4_barrier(w, Pm4Ring::Graphics, barrier::kWaitEndOfPipe | barrier::kInvL2, state); },
        true, &sequence);
    CHECK(sent == CpStatus::Done);
    CHECK(b.engines.cp().graphics().wait_fence(sequence));
  }
  CHECK_EQ(state.counter, 3);
  CHECK_EQ(load_shared_dword(memory.view(), 0), 3);
  CHECK_EQ(b.cp.failed_waits(), waits);
  CHECK_EQ(b.cp.unknown_packets(), 0);
  // On a compute ring.
  const CpStatus sent = b.engines.cp().compute(0).submit(
      [&](AmdPolarisCommandWriter& w, uint64_t) { return pm4_barrier(w, Pm4Ring::Compute, barrier::kWaitEndOfPipe | barrier::kWaitCs, state); });
  CHECK(sent == CpStatus::Done);
  CHECK_EQ(load_shared_dword(memory.view(), 0), 4);
  CHECK_EQ(b.cp.failed_waits(), waits);
  memory.release();
}

// ------------------------------------------------------------------------------------------------------------------- wave dumps

void test_wave_dump() {
  Board b;
  const GfxConfig& config = b.config.gfx;
  WaveLocation where{1, 0, 3, 2, 5};
  WaveDump dump;
  CHECK(read_wave(b.access, config, where, &dump) == DebugStatus::Ok);
  for (uint32_t i = 0; i < kWaveDumpWords; ++i) CHECK_EQ(dump.words[i], sq_value(1, 0, 3, 2, 5, kWaveDumpIndex[i]));
  CHECK_EQ(dump.get(WaveField::Mode), sq_value(1, 0, 3, 2, 5, 0x11));
  CHECK_EQ(dump.pc(), uint64_t{sq_value(1, 0, 3, 2, 5, 0x19)} << 32 | sq_value(1, 0, 3, 2, 5, 0x18));
  CHECK_EQ(dump.exec(), uint64_t{sq_value(1, 0, 3, 2, 5, 0x27F)} << 32 | sq_value(1, 0, 3, 2, 5, 0x27E));
  CHECK_EQ(b.gpu.peek(reg::kGrbmGfxIndex), kGrbmBroadcast);   // step 4
  // Every SQ_IND_INDEX write had FORCE_READ, the wave and SIMD, no auto-increment.
  for (const uint32_t word : b.gpu.writes_to(reg::kSqIndIndex)) {
    CHECK((word & (1u << 13)) != 0);
    CHECK_EQ(word & 0xF, 5);
    CHECK_EQ((word >> 4) & 3, 2);
    CHECK((word & (1u << 12)) == 0);
  }
  // SGPRs 10..17 with AUTO_INCR from 0x200 + 10.
  uint32_t sgprs[8];
  CHECK(read_wave_sgprs(b.access, config, where, 10, ArrayView<uint32_t>(sgprs, 8)) == DebugStatus::Ok);
  for (uint32_t i = 0; i < 8; ++i) CHECK_EQ(sgprs[i], sq_value(1, 0, 3, 2, 5, 0x200 + 10 + i));
  CHECK((b.gpu.writes_to(reg::kSqIndIndex).back() & (1u << 12)) != 0);
  CHECK_EQ(b.gpu.peek(reg::kGrbmGfxIndex), kGrbmBroadcast);
  // Refusals.
  CHECK(read_wave(b.access, config, WaveLocation{4, 0, 0, 0, 0}, &dump) == DebugStatus::BadLocation);
  CHECK(read_wave(b.access, config, WaveLocation{0, 1, 0, 0, 0}, &dump) == DebugStatus::BadLocation);
  CHECK(read_wave(b.access, config, WaveLocation{0, 0, 9, 0, 0}, &dump) == DebugStatus::BadLocation);
  CHECK(read_wave(b.access, config, WaveLocation{0, 0, 0, 4, 0}, &dump) == DebugStatus::BadLocation);
  CHECK(read_wave(b.access, config, WaveLocation{0, 0, 0, 0, chip_info(Chip::Polaris10).waves_per_simd}, &dump) == DebugStatus::BadLocation);
  CHECK(read_wave(b.access, config, where, nullptr) == DebugStatus::BadLocation);
  CHECK(read_wave_sgprs(b.access, config, where, 0, ArrayView<uint32_t>()) == DebugStatus::BadRange);
  CHECK(read_wave_sgprs(b.access, config, where, 0x1F9, ArrayView<uint32_t>(sgprs, 8)) == DebugStatus::BadRange);
  CHECK(read_wave_sgprs(b.access, config, where, 0x200, ArrayView<uint32_t>(sgprs, 1)) == DebugStatus::BadRange);
  CHECK(read_wave_sgprs(b.access, config, where, 0x1F8, ArrayView<uint32_t>(sgprs, 8)) == DebugStatus::Ok);
  CHECK(read_wave_sgprs(b.access, config, WaveLocation{0, 0, 0, 0, 15}, 0, ArrayView<uint32_t>(sgprs, 1)) == DebugStatus::BadLocation);
  CHECK(strcmp(debug_status_name(DebugStatus::BadRange), "?") != 0);
  // Four threads dumping different waves while the GRBM selection is shared.
  std::vector<std::thread> threads;
  std::atomic<int> wrong{0};
  for (uint32_t t = 0; t < 4; ++t) {
    threads.emplace_back([&, t] {
      for (uint32_t i = 0; i < 200; ++i) {
        WaveDump d;
        const WaveLocation at{t, 0, i % 9, i % 4, i % 8};
        if (read_wave(b.access, config, at, &d) != DebugStatus::Ok) ++wrong;
        for (uint32_t k = 0; k < kWaveDumpWords; ++k) wrong += d.words[k] != sq_value(at.se, 0, at.cu, at.simd, at.wave, kWaveDumpIndex[k]);
      }
    });
  }
  for (std::thread& t : threads) t.join();
  CHECK_EQ(wrong.load(), 0);
}

// ------------------------------------------------------------------------------------------------------------------- counters

void test_perf_checks() {
  const ChipInfo& info = chip_info(Chip::Polaris10);
  const GfxConfig config = small_config();
  using PS = PerfStatus;
  auto check = [&](PerfCounterSelect s) { return perf_check(info, config, s); };
  CHECK(check({PerfBlockId::Cb, 3, 1, 1, 1}) == PS::Ok);
  CHECK(check({PerfBlockId::Count, 0, 1}) == PS::BadBlock);
  CHECK(check({PerfBlockId::Cb, 4, 1}) == PS::BadCounter);
  CHECK(check({PerfBlockId::Sq, 8, 1}) == PS::BadCounter);
  CHECK(check({PerfBlockId::GrbmSe, 1, 1}) == PS::Ok);
  CHECK(check({PerfBlockId::GrbmSe, 2, 1}) == PS::BadCounter);   // two SEs
  CHECK(check({PerfBlockId::Cb, 0, 0x18C}) == PS::BadEvent);
  CHECK(check({PerfBlockId::Cpg, 0, 1, 0}) == PS::BadShaderEngine);   // a global block
  CHECK(check({PerfBlockId::Spi, 0, 1, 2}) == PS::BadShaderEngine);
  CHECK(check({PerfBlockId::Cb, 0, 1, 0, 2}) == PS::BadInstance);   // two backends
  CHECK(check({PerfBlockId::Spi, 0, 1, 0, 0}) == PS::BadInstance);  // no instances
  CHECK(check({PerfBlockId::Tca, 0, 1, AmdPolarisAccess::kAll, 1}) == PS::Ok);
  CHECK(check({PerfBlockId::Tca, 0, 1, AmdPolarisAccess::kAll, 2}) == PS::BadInstance);
  CHECK(check({PerfBlockId::Tcc, 0, 1, AmdPolarisAccess::kAll, 7}) == PS::Ok);
  CHECK(check({PerfBlockId::Tcp, 0, 1, 0, 7}) == PS::Ok);
  CHECK(check({PerfBlockId::Tcp, 0, 1, 0, 8}) == PS::BadInstance);
  PerfCounterSelect many[kMaxPerfCounters + 1];
  for (uint32_t i = 0; i <= kMaxPerfCounters; ++i) many[i] = {PerfBlockId::Sq, static_cast<uint8_t>(i % 8), 1, i / 8 % 2};
  PerfSession session;
  CHECK(perf_check_session(info, config, session) == PS::Empty);
  session.counters = ArrayView<const PerfCounterSelect>(many, kMaxPerfCounters + 1);
  CHECK(perf_check_session(info, config, session) == PS::TooMany);
  session.counters = ArrayView<const PerfCounterSelect>(many, 16);
  CHECK(perf_check_session(info, config, session) == PS::Ok);
  session.counters = ArrayView<const PerfCounterSelect>(many, 17);   // the 17th repeats counter 0 of SE 0
  CHECK(perf_check_session(info, config, session) == PS::DuplicateCounter);
  session.counters = ArrayView<const PerfCounterSelect>(many, 2);
  session.marker_address = 2;
  CHECK(perf_check_session(info, config, session) == PS::BadAddress);
  session.marker_address = 4;
  session.results_address = 4;
  CHECK(perf_check_session(info, config, session) == PS::BadAddress);
  session.results_address = 8;
  session.sq_stages = 0x80;
  CHECK(perf_check_session(info, config, session) == PS::BadStageMask);
}

void test_perf_words() {
  const PerfCounterSelect counters[] = {
      {PerfBlockId::Cpg, 0, 5},
      {PerfBlockId::Sq, 1, 4, 1},
      {PerfBlockId::Cb, 0, 2, 0, 1},
  };
  PerfSession session;
  session.counters = ArrayView<const PerfCounterSelect>(counters, 3);
  session.sq_stages = 0x41;
  session.marker_address = 0x10000;
  session.results_address = 0x10008;
  CHECK(perf_check_session(chip_info(Chip::Polaris10), small_config(), session) == PerfStatus::Ok);
  uint32_t words[512];
  AmdPolarisCommandWriter w(ArrayView<uint32_t>(words, 512));
  CHECK(pm4_perf_begin(w, session));
  std::vector<Packet> p = decode(w.written());
  const auto writes = uconfig_writes(p);
  const uint32_t sq_select1 = 0x36704 / 4;
  const std::vector<std::pair<uint32_t, uint32_t>> expected = {
      {kCpPerfmonCntl, 0},
      {reg::kSqPerfcounterCtrl, 0x41},
      {reg::kSqPerfcounterMask, 0xFFFFFFFF},
      {reg::kRlcPerfmonClkCntl, 1},
      {reg::kGrbmGfxIndex, kGrbmBroadcast},
      {0x36008 / 4, 5},
      {0x36004 / 4, 0},   // CPG counter 0's SELECT1
      {reg::kGrbmGfxIndex, AmdPolarisAccess::grbm_index_value(1, AmdPolarisAccess::kAll, AmdPolarisAccess::kAll)},
      {sq_select1, 4u | kSqPerfSelMasks},
      {reg::kGrbmGfxIndex, AmdPolarisAccess::grbm_index_value(0, AmdPolarisAccess::kAll, 1)},
      {0x37004 / 4, 2},
      {0x37008 / 4, 0},
      {reg::kGrbmGfxIndex, kGrbmBroadcast},
      {kCpPerfmonCntl, 1},
  };
  CHECK(writes == expected);
  if (writes != expected) for (const auto& [r, v] : writes) printf("  write 0x%x = 0x%x\n", r, v);
  // The marker and the start event between the broadcast and the start.
  bool marker = false, start_event = false;
  for (const Packet& packet : p) {
    if (packet.opcode == pm4::kOpWriteData && packet.body[1] == 0x10000 && packet.body[3] == 1) marker = true;
    if (packet.opcode == pm4::kOpEventWrite && packet.body[0] == 23) start_event = true;
  }
  CHECK(marker && start_event);
  // The end.
  w.reset();
  CHECK(pm4_perf_end(w, session));
  p = decode(w.written());
  CHECK_EQ(p[0].opcode, pm4::kOpEventWriteEop);
  CHECK_EQ(p[1].opcode, pm4::kOpEventWriteEop);
  CHECK_EQ(p[1].body[0], 40u | 5u << 8);
  CHECK_EQ(p[1].body[3], 0);
  CHECK_EQ(p[2].opcode, pm4::kOpWaitRegMem);
  CHECK_EQ(p[3].body[0], 27);
  CHECK_EQ(p[4].body[0], 24);
  std::vector<Packet> copies;
  for (const Packet& packet : p) if (packet.opcode == pm4::kOpCopyData) copies.push_back(packet);
  CHECK_EQ(copies.size(), 3);
  CHECK_EQ(copies[0].body[0], 4u | 5u << 8 | 1u << 16 | 1u << 20);
  CHECK_EQ(copies[0].body[1], 0x34008 / 4);
  CHECK_EQ(copies[0].body[3], 0x10008);
  CHECK_EQ(copies[1].body[1], 0x34708 / 4);
  CHECK_EQ(copies[1].body[3], 0x10010);
  CHECK_EQ(copies[2].body[1], 0x35018 / 4);
  CHECK_EQ(copies[2].body[3], 0x10018);
  const auto end_writes = uconfig_writes(p);
  CHECK(end_writes.front() == std::make_pair(kCpPerfmonCntl, kPerfmonStateStop | kPerfmonSampleEnable));
  CHECK(end_writes.back() == std::make_pair(reg::kRlcPerfmonClkCntl, 0u));
  // No room at any size: nothing written.
  w.reset();
  CHECK(pm4_perf_begin(w, session));
  const uint64_t begin_size = w.size();
  for (uint64_t size = 0; size < begin_size; ++size) {
    AmdPolarisCommandWriter small(ArrayView<uint32_t>(words, size));
    CHECK(!pm4_perf_begin(small, session));
    CHECK_EQ(small.size(), 0);
  }
  w.reset();
  CHECK(pm4_perf_end(w, session));
  const uint64_t end_size = w.size();
  for (uint64_t size = 0; size < end_size; ++size) {
    AmdPolarisCommandWriter small(ArrayView<uint32_t>(words, size));
    CHECK(!pm4_perf_end(small, session));
    CHECK_EQ(small.size(), 0);
  }
}

void test_perf_monitor() {
  Board b;
  CHECK(b.start());
  AmdPolarisCpRing& ring = b.engines.cp().graphics();
  // Counter values: CPG counter 0 global, SQ counter 1 per SE (banked), the SQ value of SE 1.
  b.gpu.poke(0x34008 / 4, 0x11111111);
  b.gpu.poke(0x34008 / 4 + 1, 0x2);
  b.gpu.bank_grbm(0x34708 / 4);
  b.gpu.bank_grbm(0x34708 / 4 + 1);
  b.gpu.poke_grbm(0x34708 / 4, 1, 0, 0xABCD);
  b.gpu.poke_grbm(0x34708 / 4 + 1, 1, 0, 0x7);
  b.gpu.poke_grbm(0x34708 / 4, 0, 0, 0x5555);
  const PerfCounterSelect counters[] = {{PerfBlockId::Cpg, 0, 5}, {PerfBlockId::Sq, 1, 4, 1}};
  AmdPolarisPerfMonitor monitor(b.arena, *b.engines.gart(), ring, chip_info(Chip::Polaris10), b.config.gfx);
  uint64_t out[2] = {};
  CHECK(monitor.end(ArrayView<uint64_t>(out, 2)) == PerfStatus::Empty);
  b.cp.clear_logs();
  CHECK(monitor.begin(ArrayView<const PerfCounterSelect>(counters, 2), 0x7F) == PerfStatus::Ok);
  CHECK(monitor.active());
  CHECK(monitor.begin(ArrayView<const PerfCounterSelect>(counters, 2)) == PerfStatus::Busy);
  CHECK(monitor.end(ArrayView<uint64_t>(out, 1)) == PerfStatus::TooMany);
  CHECK(monitor.end(ArrayView<uint64_t>(out, 2)) == PerfStatus::Ok);
  CHECK_EQ(out[0], 0x211111111ull);
  CHECK_EQ(out[1], 0x70000ABCDull);
  // The SQ select went to SE 1.
  bool sq_selected = false;
  for (const auto& write : b.cp.register_log()) {
    if (write.index == 0x36704 / 4) {
      sq_selected = true;
      CHECK_EQ(write.value, 4u | kSqPerfSelMasks);
      CHECK_EQ(write.grbm, AmdPolarisAccess::grbm_index_value(1, AmdPolarisAccess::kAll, AmdPolarisAccess::kAll));
    }
  }
  CHECK(sq_selected);
  const std::vector<uint32_t> events = b.cp.events();
  CHECK(events.size() >= 3);
  CHECK(std::find(events.begin(), events.end(), 23u) < std::find(events.begin(), events.end(), 27u));
  CHECK(std::find(events.begin(), events.end(), 27u) < std::find(events.begin(), events.end(), 24u));
  CHECK_EQ(b.gpu.peek(reg::kGrbmGfxIndex), kGrbmBroadcast);
  CHECK_EQ(b.gpu.peek(reg::kRlcPerfmonClkCntl), 0);
  CHECK_EQ(b.gpu.peek(kCpPerfmonCntl), kPerfmonStateStop | kPerfmonSampleEnable);
  CHECK_EQ(b.cp.unknown_packets(), 0);
  // Refused counters, then a lost end-of-pipe event (fences dropped): a timeout.
  const PerfCounterSelect bad[] = {{PerfBlockId::Cb, 9, 1}};
  CHECK(monitor.begin(ArrayView<const PerfCounterSelect>(bad, 1)) == PerfStatus::BadCounter);
  CHECK(monitor.begin(ArrayView<const PerfCounterSelect>(counters, 2)) == PerfStatus::Ok);
  b.cp.drop_fences = true;
  CHECK(monitor.end(ArrayView<uint64_t>(out, 2), 1000) == PerfStatus::Timeout);
  b.cp.drop_fences = false;
  CHECK(!monitor.active());
  monitor.release();
  // Out of memory at the only allocation, nothing kept.
  const uint64_t live = b.arena.live_device_allocations();
  b.arena.fail_after(0);
  CHECK(monitor.begin(ArrayView<const PerfCounterSelect>(counters, 2)) == PerfStatus::OutOfMemory);
  b.arena.clear_failures();
  CHECK_EQ(b.arena.live_device_allocations(), live);
  CHECK(!monitor.active());
  // A stopped ring.
  b.engines.stop();
  CHECK(monitor.begin(ArrayView<const PerfCounterSelect>(counters, 2)) == PerfStatus::NotRunning);
  monitor.release();
}

// ------------------------------------------------------------------------------------------------------------------- thread trace

void test_thread_trace_words() {
  ThreadTraceLayout layout;
  CHECK(!thread_trace_layout(0, 4096, &layout));
  CHECK(!thread_trace_layout(5, 4096, &layout));
  CHECK(!thread_trace_layout(2, 4097, &layout));
  CHECK(!thread_trace_layout(2, 0, &layout));
  CHECK(!thread_trace_layout(2, kThreadTraceMaxBytes + 4096, &layout));
  CHECK(thread_trace_layout(2, 8192, &layout));
  CHECK_EQ(layout.total, 4096 + 2 * 8192);
  CHECK_EQ(layout.info_offset(1), 12);
  CHECK_EQ(layout.buffer_offset(1), 4096 + 8192);
  CHECK_EQ(thread_trace_cu_select(0), 0);
  CHECK_EQ(thread_trace_cu_select(0xC), 3);
  CHECK_EQ(thread_trace_mask_value(0xC), 3u | 1u << 7 | 0xFu << 8 | 1u << 14 | 1u << 15 | 0xFFFFu << 16);
  CHECK_EQ(thread_trace_mode_value(), 0x49249u | 1u << 21 | 1u << 25);
  ThreadTraceSetup setup;
  setup.layout = layout;
  setup.address = 0x123456789000ull;
  setup.se_cu_mask[0] = 0;
  setup.se_cu_mask[1] = 0x6;
  BarrierState state;
  uint32_t words[1024];
  AmdPolarisCommandWriter w(ArrayView<uint32_t>(words, 1024));
  CHECK(pm4_thread_trace_start(w, setup, state));
  const std::vector<Packet> p = decode(w.written());
  const auto writes = uconfig_writes(p);
  // Only SE 1 (SE 0 has no CU): base registers in the documented order.
  const uint64_t se1 = setup.address + layout.buffer_offset(1);
  const std::vector<std::pair<uint32_t, uint32_t>> expected = {
      {reg::kRlcPerfmonClkCntl, 1},
      {reg::kGrbmGfxIndex, AmdPolarisAccess::grbm_index_value(1, 0, AmdPolarisAccess::kAll)},
      {reg::kSqThreadTraceBase2, static_cast<uint32_t>(se1 >> 44)},
      {reg::kSqThreadTraceBase, static_cast<uint32_t>(se1 >> 12)},
      {reg::kSqThreadTraceSize, 2},
      {reg::kSqThreadTraceCtrl, 1u << 31},
      {reg::kSqThreadTraceMask, thread_trace_mask_value(0x6)},
      {reg::kSqThreadTraceTokenMask, 0xBFFF | 0xFF << 16},
      {reg::kSqThreadTracePerfMask, 0xFFFFFFFF},
      {reg::kSqThreadTraceTokenMask2, 0xFFFFFFFF},
      {reg::kSqThreadTraceHiwater, 4},
      {reg::kSqThreadTraceMode, thread_trace_mode_value()},
      {reg::kGrbmGfxIndex, kGrbmBroadcast},
  };
  CHECK(writes == expected);
  if (writes != expected) for (const auto& [r, v] : writes) printf("  write 0x%x = 0x%x\n", r, v);
  // The privileged SPI_CONFIG_CNTL write and the start event.
  bool spi = false;
  for (const Packet& packet : p) {
    if (packet.opcode == pm4::kOpCopyData && packet.body[0] == (5u | 4u << 8) && packet.body[3] == kSpiConfigCntl) spi = packet.body[1] == kSpiConfigSqgEvents;
  }
  CHECK(spi);
  CHECK_EQ(p.back().opcode, pm4::kOpEventWrite);
  CHECK_EQ(p.back().body[0], 51);
  // Refusals.
  ThreadTraceSetup bad = setup;
  bad.address += 0x800;
  CHECK(!pm4_thread_trace_start(w, bad, state));
  bad = setup;
  bad.ring = Pm4Ring::Kiq;
  CHECK(!pm4_thread_trace_stop(w, bad, state));
  bad = setup;
  bad.address = (uint64_t{1} << 48) - 4096;
  CHECK(!pm4_thread_trace_start(w, bad, state));
  // No room at every size.
  w.reset();
  CHECK(pm4_thread_trace_stop(w, setup, state));
  const uint64_t stop_size = w.size();
  for (uint64_t size = 0; size < stop_size; ++size) {
    AmdPolarisCommandWriter small(ArrayView<uint32_t>(words, size));
    CHECK(!pm4_thread_trace_stop(small, setup, state));
    CHECK_EQ(small.size(), 0);
  }
}

void test_thread_trace_run(bool compute) {
  Board b;
  CHECK(b.start());
  AmdPolarisCpRing& ring = compute ? b.engines.cp().compute(0) : b.engines.cp().graphics();
  AmdPolarisThreadTrace trace(b.arena, *b.engines.gart(), ring);
  const uint32_t masks[] = {0x3, 0, 0x1FF, 0x10};
  CHECK(trace.stop() == PerfStatus::Empty);
  CHECK(trace.start(5, ArrayView<const uint32_t>(masks, 4), 4096) == PerfStatus::BadShaderEngine);
  CHECK(trace.start(4, ArrayView<const uint32_t>(masks, 3), 4096) == PerfStatus::BadShaderEngine);
  const uint32_t none[] = {0, 0};
  CHECK(trace.start(2, ArrayView<const uint32_t>(none, 2), 4096) == PerfStatus::Empty);
  b.cp.clear_logs();
  CHECK(trace.start(4, ArrayView<const uint32_t>(masks, 4), 8192) == PerfStatus::Ok);
  CHECK(trace.start(4, ArrayView<const uint32_t>(masks, 4), 8192) == PerfStatus::Busy);
  CHECK(compute ? b.cp.context_register(reg::kComputeThreadTraceEnable) == 1 : true);
  // The hardware's state at the end of the trace (the registers the stop copies).
  b.gpu.poke(reg::kSqThreadTraceWptr, 0x40);
  b.gpu.poke(reg::kSqThreadTraceStatus, 1u << 29);
  b.gpu.poke(reg::kSqThreadTraceCntr, 0x40);
  CHECK(trace.stop() == PerfStatus::Ok);
  CHECK(!trace.active());
  if (compute) CHECK_EQ(b.cp.context_register(reg::kComputeThreadTraceEnable), 0);
  for (uint32_t se : {0u, 2u, 3u}) {
    const ThreadTraceInfo info = trace.info(se);
    CHECK_EQ(info.write_pointer, 0x40);
    CHECK_EQ(info.status, 1u << 29);
    CHECK(info.complete());
    CHECK(!info.full());
  }
  CHECK_EQ(trace.info(1).counter, 0);   // SE 1 had no CU: not traced, not copied
  CHECK_EQ(trace.info(7).counter, 0);
  CHECK_EQ(trace.data(2).size(), 8192);
  CHECK_EQ(trace.data(9).size(), 0);
  CHECK_EQ(trace.layout().shader_engines, 4);
  // What the CP saw: per-SE writes with the SE selected, the privileged write on and off, the events, the mode switched off.
  uint32_t bases = 0, modes_off = 0;
  std::vector<uint32_t> spi;
  for (const auto& write : b.cp.register_log()) {
    if (write.index == reg::kSqThreadTraceBase) {
      ++bases;
      CHECK(write.grbm != kGrbmBroadcast);
      CHECK(((write.grbm >> 16) & 0xFF) != 1);
    }
    if (write.index == reg::kSqThreadTraceMode && write.value == 0) ++modes_off;
    if (write.index == kSpiConfigCntl) spi.push_back(write.value);
  }
  CHECK_EQ(bases, 3);
  CHECK_EQ(modes_off, 3);
  CHECK(spi == std::vector<uint32_t>({kSpiConfigSqgEvents, 0}));
  const std::vector<uint32_t> events = b.cp.events();
  if (!compute) {
    CHECK(std::find(events.begin(), events.end(), 51u) != events.end());
    CHECK(std::find(events.begin(), events.end(), 52u) != events.end());
  }
  CHECK(std::find(events.begin(), events.end(), 55u) != events.end());
  CHECK_EQ(b.cp.dma_syncs(), 1);
  CHECK_EQ(b.cp.unknown_packets(), 0);
  CHECK_EQ(b.gpu.peek(reg::kGrbmGfxIndex), kGrbmBroadcast);
  // A truncated trace.
  b.gpu.poke(reg::kSqThreadTraceCntr, 0x80);
  b.gpu.poke(reg::kSqThreadTraceStatus, 1u << 31);
  CHECK(trace.start(4, ArrayView<const uint32_t>(masks, 4), 8192) == PerfStatus::Ok);
  CHECK(trace.stop() == PerfStatus::Ok);
  CHECK(!trace.info(0).complete());
  CHECK(trace.info(0).full());
  trace.release();
  // Allocation failure: nothing kept.
  const uint64_t live = b.arena.live_device_allocations();
  b.arena.fail_after(0);
  CHECK(trace.start(4, ArrayView<const uint32_t>(masks, 4), 8192) == PerfStatus::OutOfMemory);
  b.arena.clear_failures();
  CHECK_EQ(b.arena.live_device_allocations(), live);
  // A fence that never comes.
  CHECK(trace.start(4, ArrayView<const uint32_t>(masks, 4), 8192) == PerfStatus::Ok);
  b.cp.drop_fences = true;
  CHECK(trace.stop(1000) == PerfStatus::Timeout);
  b.cp.drop_fences = false;
  trace.release();
  b.engines.stop();
  CHECK(trace.start(4, ArrayView<const uint32_t>(masks, 4), 8192) == PerfStatus::NotRunning);
}

}  // namespace

int main() {
  test_tables();
  test_barriers();
  test_barrier_on_ring();
  test_wave_dump();
  test_perf_checks();
  test_perf_words();
  test_perf_monitor();
  test_thread_trace_words();
  test_thread_trace_run(false);
  test_thread_trace_run(true);
  if (g_failed) {
    printf("AmdPolarisDebugTest: %d failed\n", g_failed.load());
    return 1;
  }
  printf("AmdPolarisDebugTest: all passed\n");
  return 0;
}
