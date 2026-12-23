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

// Host test: the performance counters (docs/Hardware/Arm/MaliMidgard.md 15.4 and the Counters companion): the generated name tables (golden
// rows by hand from the companion), the dump layouts of v4 and v5 (dense, sparse and two core groups), reading counters and enable masks
// out of a dump (short dumps refused), and the register sequences of enable / sample / disable against FakeMaliMidgardGpu, which writes the
// dump through the MMU only after the CLEAN_CACHES the driver must issue: erratum 8186, both timeouts, a bad address, polling and the
// interrupt path.
#include <stdio.h>
#include <string.h>
#include <string>
#include <vector>
#include "DmaArena.hpp"
#include "FakeMaliMidgardGpu.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliMidgard/MaliMidgardCounters.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliMidgard/MaliMidgardIdentity.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliMidgard/MaliMidgardMmu.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliMidgard/MaliMidgardRegisters.hpp"

using namespace hardware::mali_midgard;
using namespace hardware::mali_midgard::counters;
using drivertest::DmaArena;
using drivertest::FakeDriverTime;
using drivertest::FakeMaliMidgardGpu;
namespace r = hardware::mali_midgard::reg;

static int g_failed = 0;
#define CHECK(condition)                                              \
  do {                                                                \
    if (!(condition)) {                                               \
      printf("FAILED line %d: %s\n", __LINE__, #condition);           \
      ++g_failed;                                                     \
    }                                                                 \
  } while (0)

static bool no_violations(const FakeMaliMidgardGpu& gpu) {
  const std::vector<std::string> v = gpu.violations();
  for (const std::string& s : v) printf("  violation: %s\n", s.c_str());
  return v.empty();
}

static Identity identity_of(uint32_t gpu_id) {
  Identity id;
  CHECK(identify(gpu_id, &id));
  return id;
}

static Features features_of(uint64_t shader_present, uint64_t l2_present, uint32_t mem_features) {
  FeatureRegisters registers;
  registers.shader_present = shader_present;
  registers.l2_present = l2_present;
  registers.tiler_present = 1;
  registers.mem_features = mem_features;
  return decode_features(registers);
}

static void test_tables() {
  CHECK(model_index(identity_of(0x08602000)) == 6);
  CHECK(model_index(identity_of(0x69560001)) == 0);
  CHECK(model_index(Identity{}) == kModelCount);
  // T600 job manager index 6: GPU_ACTIVE; index 11 is a hole.
  const CounterInfo* active = find_counter(0, CounterBlock::kJobManager, 6);
  CHECK(active && strcmp(active->name, "GPU_ACTIVE") == 0 && !active->in_mesa);
  CHECK(find_counter(0, CounterBlock::kJobManager, 11) == nullptr);
  // T860 shader core index 11: FRAG_CYCLES_EZS_ACTIVE (kbase) / FRAG_FPK_ACTIVE (Mesa); index 4 FRAG_ACTIVE, same name.
  const CounterInfo* ezs = find_counter(6, CounterBlock::kShaderCore, 11);
  CHECK(ezs && strcmp(ezs->name, "FRAG_CYCLES_EZS_ACTIVE") == 0 && ezs->mesa_name && strcmp(ezs->mesa_name, "FRAG_FPK_ACTIVE") == 0);
  const CounterInfo* frag = find_counter(6, CounterBlock::kShaderCore, 4);
  CHECK(frag && strcmp(frag->name, "FRAG_ACTIVE") == 0 && frag->mesa_name == nullptr && frag->in_mesa);
  CHECK(find_counter_by_name(6, CounterBlock::kShaderCore, "FRAG_FPK_ACTIVE", 15) == ezs);
  CHECK(find_counter_by_name(6, CounterBlock::kShaderCore, "FRAG_ACTIVE", 11) == frag);
  CHECK(find_counter_by_name(6, CounterBlock::kTiler, "FRAG_ACTIVE", 11) == nullptr);
  CHECK(find_counter_by_name(6, CounterBlock::kShaderCore, nullptr, 0) == nullptr);
  // The tiler's index 3 is named (TI_JOBS_PROCESSED) on every product, though it lies in the header.
  for (uint32_t m = 0; m < kModelCount; ++m) {
    const CounterInfo* jobs = find_counter(m, CounterBlock::kTiler, 3);
    CHECK(jobs && strcmp(jobs->name, "TI_JOBS_PROCESSED") == 0);
  }
  for (const CounterInfo& info : kCounters) CHECK(info.model < kModelCount && info.index < kCountersPerBlock && info.name[0] != '\0');
}

static void test_layouts() {
  DumpLayout layout;
  // T860, four cores, one slice: JM, tiler, memory, 4 cores = 7 blocks.
  CHECK(build_dump_layout(identity_of(0x08602000), features_of(0xF, 1, 0x1), &layout));
  CHECK(layout.block_count == 7 && layout.bytes() == 7 * 256);
  CHECK(layout.blocks[0].type == CounterBlock::kJobManager && layout.blocks[1].type == CounterBlock::kTiler);
  CHECK(layout.blocks[2].type == CounterBlock::kMemory && layout.blocks[3].type == CounterBlock::kShaderCore && layout.blocks[3].instance == 0);
  CHECK(layout.find(CounterBlock::kShaderCore, 3) == 6 && layout.find(CounterBlock::kShaderCore, 4) == kMaxDumpBlocks);
  // Sparse cores (0b1011) and two slices: the absent position 2 is a reserved block.
  CHECK(build_dump_layout(identity_of(0x08602000), features_of(0xB, 1, 0x101), &layout));
  CHECK(layout.block_count == 2 + 2 + 4);
  CHECK(layout.blocks[3].type == CounterBlock::kMemory && layout.blocks[3].instance == 1);
  CHECK(layout.blocks[6].type == CounterBlock::kShaderCore && layout.blocks[6].reserved && !layout.blocks[7].reserved);
  // T620 with two core groups (L2_PRESENT 0x11, eight cores): 16 blocks, the job manager only in group 0.
  CHECK(build_dump_layout(identity_of(0x06200010), features_of(0xFF, 0x11, 0), &layout));
  CHECK(layout.block_count == 16 && layout.bytes() == 16 * 256);
  CHECK(layout.blocks[0].type == CounterBlock::kShaderCore && layout.blocks[0].instance == 0 && layout.blocks[3].instance == 3);
  CHECK(layout.blocks[4].type == CounterBlock::kTiler && layout.blocks[5].type == CounterBlock::kMemory && layout.blocks[6].reserved);
  CHECK(layout.blocks[7].type == CounterBlock::kJobManager && !layout.blocks[7].reserved);
  CHECK(layout.blocks[8].instance == 4 && layout.blocks[15].reserved);
  CHECK(layout.find(CounterBlock::kJobManager, 0) == 7);
  // T720 with two cores and one group: positions 2 and 3 reserved.
  CHECK(build_dump_layout(identity_of(0x07200000), features_of(0x3, 1, 0), &layout));
  CHECK(layout.block_count == 8 && layout.blocks[2].reserved && layout.blocks[3].reserved && !layout.blocks[1].reserved);
  // No cores / not a Midgard identity.
  CHECK(!build_dump_layout(identity_of(0x08602000), features_of(0, 1, 0), &layout));
  CHECK(!build_dump_layout(Identity{}, features_of(0xF, 1, 0), &layout));
  CHECK(!build_dump_layout(identity_of(0x07200000), features_of(0xF, 0, 0), &layout));
  CHECK(!build_dump_layout(identity_of(0x07200000), features_of(0xF, 1, 0), nullptr));
}

static void test_read_counter() {
  DumpLayout layout;
  CHECK(build_dump_layout(identity_of(0x08602000), features_of(0x1, 1, 0), &layout));   // 4 blocks
  std::vector<uint8_t> dump(layout.bytes(), 0);
  dump[3 * 256 + 4 * 10] = 0x78;
  dump[3 * 256 + 4 * 10 + 3] = 0x12;
  dump[2 * 256 + 8] = 0xFF;
  uint32_t value = 0;
  CHECK(read_counter(ConstByteView(dump.data(), dump.size()), layout, 3, 10, &value) && value == 0x12000078);
  CHECK(read_enable_mask(ConstByteView(dump.data(), dump.size()), layout, 2, &value) && value == 0xFF);
  CHECK(!read_counter(ConstByteView(dump.data(), dump.size()), layout, 3, 3, &value));    // the header is not a counter
  CHECK(!read_counter(ConstByteView(dump.data(), dump.size()), layout, 3, 64, &value));
  CHECK(!read_counter(ConstByteView(dump.data(), dump.size()), layout, 4, 10, &value));
  CHECK(!read_counter(ConstByteView(dump.data(), dump.size()), layout, 3, 10, nullptr));
  // Every truncated dump is refused.
  for (size_t n = 0; n < dump.size(); n += 13) CHECK(!read_counter(ConstByteView(dump.data(), n), layout, 0, 4, &value));
  CHECK(!read_enable_mask(ConstByteView(dump.data(), dump.size() - 1), layout, 0, &value));
}

struct Board {
  FakeDriverTime time;
  DmaArena memory;
  FakeMaliMidgardGpu gpu;
  MaliMidgardMmuHardware mmu;
  MaliMidgardAddressSpace space;
  hardware::driver::DmaBuffer dump;
  uint64_t dump_va = 0;
  explicit Board(FakeMaliMidgardGpu::Config config = {}) : gpu(time, &memory, nullptr, config), mmu(gpu.regs, time), space(memory) {
    CHECK(space.initialize(false, 40));
    CHECK(mmu.enable(3, space.transtab()) == AsStatus::kOk);
    CHECK(dump.allocate(memory, 16 * 256, 4096, hardware::driver::DmaZone::Below4G));
    CHECK(space.map(dump.bus(), dump.size(), {}, &dump_va) == MapStatus::kOk);
  }
};

static void test_sample_t860() {
  Board board;
  const Identity identity = identity_of(0x08602000);
  const Features features = features_of(0xF, 1, 0x1);
  MaliMidgardPerfCounters perf(board.gpu.regs, board.time);
  CHECK(perf.sample(board.dump_va) == PerfStatus::kNotEnabled);
  const size_t from = board.gpu.regs.writes().size();
  perf.enable(identity, 3);
  CHECK(perf.enabled() && perf.address_space() == 3);
  CHECK(board.gpu.regs.wrote_exactly({{r::kGpuIrqClear, r::kGpuIrqPrfcntSampleCompleted},
                                      {r::kGpuCommand, r::kGpuCommandPrfcntClear},
                                      {r::kPrfcntJmEn, 0xFFFFFFFF},
                                      {r::kPrfcntShaderEn, 0xFFFFFFFF},
                                      {r::kPrfcntTilerEn, 0xFFFFFFFF},
                                      {r::kPrfcntMmuL2En, 0xFFFFFFFF},
                                      {r::kPrfcntConfig, (3u << 4) | 1}},
                                     from));
  CHECK(perf.sample(0) == PerfStatus::kBadAddress);
  CHECK(perf.sample(board.dump_va + 0x10) == PerfStatus::kBadAddress);
  const size_t before = board.gpu.regs.writes().size();
  CHECK(perf.sample(board.dump_va) == PerfStatus::kOk);
  CHECK(board.gpu.regs.wrote_exactly({{r::kPrfcntBaseLo, board.dump_va & 0xFFFFFFFF},
                                      {r::kPrfcntBaseHi, board.dump_va >> 32},
                                      {r::kGpuIrqClear, r::kGpuIrqPrfcntSampleCompleted | r::kGpuIrqCleanCachesCompleted},
                                      {r::kGpuCommand, r::kGpuCommandPrfcntSample},
                                      {r::kGpuIrqClear, r::kGpuIrqPrfcntSampleCompleted},
                                      {r::kGpuCommand, r::kGpuCommandCleanCaches},
                                      {r::kGpuIrqClear, r::kGpuIrqCleanCachesCompleted}},
                                     before));
  CHECK(board.gpu.dumps_written() == 1);
  board.dump.invalidate();
  DumpLayout layout;
  CHECK(build_dump_layout(identity, features, &layout));
  uint32_t value = 0, mask = 0;
  const uint32_t core2 = layout.find(CounterBlock::kShaderCore, 2);
  CHECK(read_counter(board.dump.view(), layout, core2, 11, &value) && value == ((core2 << 8) | 11));
  CHECK(read_enable_mask(board.dump.view(), layout, core2, &mask) && mask == 0xFFFF);
  CHECK(read_counter(board.dump.view(), layout, 0, 63, &value) && value == 63);
  perf.disable();
  CHECK(!perf.enabled());
  CHECK(board.gpu.regs.writes_to(r::kPrfcntConfig).back() == 0 && board.gpu.regs.writes_to(r::kPrfcntTilerEn).back() == 0);
  CHECK(perf.sample(board.dump_va) == PerfStatus::kNotEnabled);
  CHECK(no_violations(board.gpu));
}

static void test_erratum_8186() {
  FakeMaliMidgardGpu::Config config;
  config.gpu_id = 0x69560001;   // T600 r0p0_15dev0
  config.pwron_during_pwroff = false;
  Board board(config);
  const Identity identity = identity_of(config.gpu_id);
  CHECK(identity.has(Issue::kI8186));
  MaliMidgardPerfCounters perf(board.gpu.regs, board.time);
  const size_t from = board.gpu.regs.writes().size();
  perf.enable(identity, 3);
  CHECK(board.gpu.regs.wrote_exactly({{r::kGpuIrqClear, r::kGpuIrqPrfcntSampleCompleted},
                                      {r::kGpuCommand, r::kGpuCommandPrfcntClear},
                                      {r::kPrfcntJmEn, 0xFFFFFFFF},
                                      {r::kPrfcntShaderEn, 0xFFFFFFFF},
                                      {r::kPrfcntTilerEn, 0},
                                      {r::kPrfcntMmuL2En, 0xFFFFFFFF},
                                      {r::kPrfcntConfig, (3u << 4) | 1},
                                      {r::kPrfcntTilerEn, 0xFFFFFFFF}},
                                     from));
  CHECK(perf.sample(board.dump_va) == PerfStatus::kOk);
  CHECK(no_violations(board.gpu));
}

static void test_timeouts() {
  {
    Board board;
    board.gpu.prfcnt_sample_works = false;
    MaliMidgardPerfCounters perf(board.gpu.regs, board.time);
    perf.enable(identity_of(0x08602000), 3);
    const uint64_t start = board.time.now_us();
    CHECK(perf.sample(board.dump_va) == PerfStatus::kTimeout);
    CHECK(board.time.now_us() - start >= MaliMidgardPerfCounters::kSampleLimitUs);
    CHECK(board.gpu.cleans() == 0 && board.gpu.dumps_written() == 0);
    // The session is still usable afterwards.
    board.gpu.prfcnt_sample_works = true;
    CHECK(perf.sample(board.dump_va) == PerfStatus::kOk);
  }
  {
    Board board;
    board.gpu.clean_works = false;
    MaliMidgardPerfCounters perf(board.gpu.regs, board.time);
    perf.enable(identity_of(0x08602000), 3);
    CHECK(perf.sample(board.dump_va) == PerfStatus::kTimeout);
    CHECK(board.gpu.cleans() == 1);
  }
}

struct PumpState {
  FakeMaliMidgardGpu* gpu;
  MaliMidgardPerfCounters* perf;
  uint32_t runs = 0, taken = 0;
};

// What the GPU interrupt's bottom half would do: take STATUS, clear it, hand the bits to the counters.
static void pump_like_bottom_half(void* context) {
  PumpState* s = static_cast<PumpState*>(context);
  ++s->runs;
  const uint32_t status = static_cast<uint32_t>(s->gpu->regs.read32(r::kGpuIrqStatus));
  if (status == 0) return;
  s->gpu->regs.write32(r::kGpuIrqClear, status);
  s->taken += s->perf->handle_gpu_interrupt(status);
}

static void test_interrupt_path() {
  Board board;
  board.gpu.regs.write32(r::kGpuIrqMask, r::kGpuIrqPrfcntSampleCompleted | r::kGpuIrqCleanCachesCompleted);
  MaliMidgardPerfCounters perf(board.gpu.regs, board.time);
  perf.enable(identity_of(0x08602000), 3);
  CHECK(!perf.handle_gpu_interrupt(r::kGpuIrqPrfcntSampleCompleted));   // no sample running: not the counters' bits
  PumpState state{&board.gpu, &perf};
  CHECK(perf.sample(board.dump_va, &pump_like_bottom_half, &state) == PerfStatus::kOk);
  CHECK(state.taken >= 1 && board.gpu.dumps_written() == 1 && board.gpu.cleans() == 1);
  // Full ACE coherency (never on Midgard) would take the dump as complete without the clean.
  perf.enable(identity_of(0x08602000), 3, true);
  CHECK(perf.sample(board.dump_va) == PerfStatus::kOk);
  CHECK(board.gpu.cleans() == 1);
  // A reset during a session marks it interrupted.
  perf.mark_interrupted();
  CHECK(perf.interrupted() && !perf.enabled());
  CHECK(perf.sample(board.dump_va) == PerfStatus::kNotEnabled);
  CHECK(strcmp(perf_status_name(PerfStatus::kTimeout), "unknown") != 0);
}

int main() {
  test_tables();
  test_layouts();
  test_read_counter();
  test_sample_t860();
  test_erratum_8186();
  test_timeouts();
  test_interrupt_path();
  if (g_failed) {
    printf("MaliMidgardCountersTest: %d failed\n", g_failed);
    return 1;
  }
  printf("MaliMidgardCountersTest: all passed\n");
  return 0;
}
