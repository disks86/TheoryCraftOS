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

// Engine start in execlist mode (docs/Hardware/Intel/Gen9Skylake.md 7.2) and the Gen9 context image (7.3) on the GT model, through the
// memory-and-submission unit: the exact register writes of the start sequence for every engine, the status page's write-pointer copy,
// the ESR check, the engine workarounds and whitelist after it (with their failures), and the dword layout and initial values of a
// render and a video context image, checked against the document's table typed here.
#include <stdio.h>
#include <vector>
#include "FakeIntelSklGt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklContextBatches.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklEngines.hpp"

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

using namespace hardware::intel_skl;
using hardware::intel_mem::ContextSetup;
using hardware::intel_mem::ForcewakeStatus;
using hardware::intel_mem::IntelMemLogicalContext;
using hardware::intel_mem::MemStatus;
using drivertest::FakeIntelSklGt;
using drivertest::RegisterModel;
using drivertest::skl_identity;

namespace {

void declare_masked(FakeIntelSklGt& gt) {
  const uint32_t masked[] = {wa::kFfSliceCsChicken1, wa::kFfSliceCsChicken2, wa::kCsfeChicken1, wa::kCommonSliceChicken2, wa::kHalfSliceChicken7,
                             wa::kRowChicken, wa::kCacheMode1, wa::kHalfSliceChicken5, wa::kHdcChicken0, wa::kHalfSliceChicken3,
                             wa::kHalfSliceChicken2, wa::kCsChicken1, wa::kWmChicken3, wa::kGtMode, wa::kHalfSliceChicken1};
  for (uint32_t offset : masked) gt.masked(offset);
}

// The writes of 7.2 steps 1 to 6 for an engine at `base` with its status page at `page`.
std::vector<RegisterModel::Write> start_writes(uint32_t base, uint32_t page) {
  return {{base + kHwstam, 0xFFFFFFFFu}, {base + kRingMode, kRingModeExeclist}, {base + kMiMode, kMiModeRestart}, {base + kHwsPga, page},
          {base + kEmr, 0xFFFFFFFFu},    {base + kEir, 0xFFFFFFFFu},             {base + kEmr, kEmrInstructionErrorOnly},
          {base + kContextStatusPtr, kCsbPointerReset}};
}

bool written_to_engine(const RegisterModel& bar, uint32_t base, std::vector<RegisterModel::Write>* out) {
  out->clear();
  for (const auto& w : bar.writes())
    if (w.offset >= base && w.offset < base + 0x1000) out->push_back(w);
  return !out->empty();
}

void test_start_every_engine() {
  const IntelSklIdentity id = skl_identity(0x1926, 0x6);   // SKL GT3: all five engines
  for (Engine engine : {Engine::Rcs0, Engine::Bcs0, Engine::Vcs0, Engine::Vcs1, Engine::Vecs0}) {
    FakeIntelSklGt gt(id);
    declare_masked(gt);
    CHECK(gt.forcewake().reset() == ForcewakeStatus::Ok);
    std::vector<uint32_t> page(1024, 0xDEADBEEFu);
    IntelSklEngine e(gt.uncore(), id, engine, ArrayView<uint32_t>(page.data(), page.size()), 0x7000);
    gt.bar0().clear_log();
    CHECK(e.start() == MemStatus::Ok && e.started() && e.failed_step() == EngineStartStep::None);
    const uint32_t base = e.info().base;
    std::vector<RegisterModel::Write> engine_writes;
    CHECK(written_to_engine(gt.bar0(), base, &engine_writes));
    // The sequence of 7.2 first (the CSB pointer reset may be written once more after the page is set up), nothing else in between.
    const auto want = start_writes(base, 0x7000);
    bool prefix = engine_writes.size() >= want.size();
    for (size_t i = 0; prefix && i < want.size(); ++i) prefix = engine_writes[i].offset == want[i].offset && engine_writes[i].value == want[i].value;
    if (!prefix) gt.bar0().dump_writes();
    CHECK(prefix);
    CHECK(gt.bar0().read_count(base + kHwsPga) >= 1 && gt.bar0().read_count(base + kEsr) >= 1);
    // The software copy of the write pointer, and the six entries marked empty.
    CHECK(page[kCsbWritePointerDword] == 5);
    for (uint32_t d = 0x10; d < 0x1C; ++d) CHECK(page[d] == 0xFFFFFFFFu);
    CHECK(e.execlists().csb_entries() == 6);
    // The whitelist: twelve slots written and read back.
    for (uint32_t n = 0; n < kNonPrivSlots; ++n) CHECK(gt.bar0().writes_to(base + wa::kForceToNonPriv + 4 * n) == std::vector<uint64_t>{e.whitelist().slots[n]});
    // The engine workarounds came after the start sequence.
    for (uint32_t i = 0; i < e.workarounds().size(); ++i) CHECK(!gt.bar0().writes_to(e.workarounds()[i].reg).empty() || e.workarounds()[i].kind == WaKind::Masked);
    CHECK(gt.bar0().violations().empty());
  }
}

void test_start_failures() {
  const IntelSklIdentity id = skl_identity(0x1912, 0x6);
  std::vector<uint32_t> page(1024, 0);
  {
    // ESR still reports an error after the clear.
    FakeIntelSklGt gt(id);
    declare_masked(gt);
    gt.bar0().define(0x2000 + kEsr).reset_value(0x10).read_only();
    IntelSklEngine e(gt.uncore(), id, Engine::Rcs0, ArrayView<uint32_t>(page.data(), page.size()), 0x7000);
    CHECK(e.start() == MemStatus::Invalid && e.failed_step() == EngineStartStep::ErrorStatus && e.last_esr() == 0x10 && !e.started());
    CHECK(gt.bar0().writes_to(0x2000 + wa::kForceToNonPriv).empty());   // nothing after the failed step
  }
  {
    // A whitelist slot that does not stick.
    FakeIntelSklGt gt(id);
    declare_masked(gt);
    IntelSklEngine e(gt.uncore(), id, Engine::Rcs0, ArrayView<uint32_t>(page.data(), page.size()), 0x7000);
    const uint32_t slot = e.whitelist().slots[0];
    gt.stuck(0x2000 + wa::kForceToNonPriv, slot & (0u - slot));   // its lowest set bit reads 0
    CHECK(e.start() == MemStatus::Invalid && e.failed_step() == EngineStartStep::Whitelist);
  }
  {
    // An engine workaround that does not stick.
    FakeIntelSklGt gt(id);
    declare_masked(gt);
    IntelSklEngine probe(gt.uncore(), id, Engine::Rcs0, ArrayView<uint32_t>(page.data(), page.size()), 0x7000);
    if (probe.workarounds().size() != 0) {
      const WaEntry& first = probe.workarounds()[0];
      gt.stuck(first.reg, first.set ? first.set : 0x1);
      CHECK(probe.start() == MemStatus::Invalid && probe.failed_step() == EngineStartStep::Workarounds && probe.bad_register() == first.reg);
    }
  }
  {
    // A status page that is not page aligned, a well that does not wake, a dead device.
    FakeIntelSklGt gt(id);
    IntelSklEngine bad(gt.uncore(), id, Engine::Rcs0, ArrayView<uint32_t>(page.data(), page.size()), 0x7010);
    CHECK(bad.start() == MemStatus::BadArgument && bad.failed_step() == EngineStartStep::Execlists);
    IntelSklEngine short_page(gt.uncore(), id, Engine::Rcs0, ArrayView<uint32_t>(page.data(), 512), 0x7000);
    CHECK(short_page.start() == MemStatus::BadArgument);
    gt.refuse_wake(true);
    IntelSklEngine e(gt.uncore(), id, Engine::Rcs0, ArrayView<uint32_t>(page.data(), page.size()), 0x7000);
    CHECK(e.start() != MemStatus::Ok && e.failed_step() == EngineStartStep::Execlists);
    FakeIntelSklGt dead(id);
    dead.bar0().set_dead(true);
    IntelSklEngine d(dead.uncore(), id, Engine::Rcs0, ArrayView<uint32_t>(page.data(), page.size()), 0x7000);
    CHECK(d.start() != MemStatus::Ok && !d.started());
  }
  {
    // VCS1 does not exist on GT2: the engine start says so.
    FakeIntelSklGt gt(id);
    IntelSklEngine e(gt.uncore(), id, Engine::Vcs1, ArrayView<uint32_t>(page.data(), page.size()), 0x7000);
    gt.bar0().clear_log();
    CHECK(e.start() == MemStatus::Unsupported && e.failed_step() == EngineStartStep::Execlists);
    CHECK(gt.bar0().writes().empty());
  }
}

// 7.3: MI_LOAD_REGISTER_IMM header for n registers (opcode 0x22, length 2n - 1, bit 12 force-posted).
constexpr uint32_t lri(uint32_t n, bool posted) { return (0x22u << 23) | (posted ? 1u << 12 : 0u) | (2 * n - 1); }

void check_register_state_page(const uint32_t* state, uint32_t base, bool render) {
  CHECK(state[0x00] == 0);   // MI_NOOP
  CHECK(state[0x01] == lri(14, true));
  const uint32_t first_block[] = {0x244, 0x34, 0x30, 0x38, 0x3C, 0x168, 0x140, 0x110, 0x11C, 0x114, 0x118, 0x1C0, 0x1C4, 0x1C8};
  for (uint32_t i = 0; i < 14; ++i) {
    if (state[0x02 + 2 * i] != base + first_block[i]) printf("  dword %#x: %#x, want %#x\n", 0x02 + 2 * i, state[0x02 + 2 * i], base + first_block[i]);
    CHECK(state[0x02 + 2 * i] == base + first_block[i]);
  }
  CHECK(state[0x1E] == 0 && state[0x1F] == 0 && state[0x20] == 0);
  CHECK(state[0x21] == lri(9, true));
  const uint32_t second_block[] = {0x3A8, 0x28C, 0x288, 0x284, 0x280, 0x27C, 0x278, 0x274, 0x270};
  for (uint32_t i = 0; i < 9; ++i) CHECK(state[0x22 + 2 * i] == base + second_block[i]);
  // Gen9Skylake.md 7.3 does not say whether this header is force-posted; the shared ContextLayout companion has it posted for the
  // non-render engines and not for the render engine (see the status file's open gaps).
  CHECK(state[0x41] == lri(1, !render));
  CHECK(state[0x42] == base + (render ? 0xC8u : 0x200u));
  if (!render) return;
  CHECK(state[0x51] == lri(44, true));
  CHECK(state[0x52] == base + 0x28 && state[0x54] == base + 0x9C && state[0x56] == base + 0xC0);
  const uint32_t mid[] = {0x178, 0x17C, 0x358, 0x170, 0x150, 0x154};
  for (uint32_t i = 0; i < 6; ++i) CHECK(state[0x58 + 2 * i] == base + mid[i]);
  CHECK(state[0x64] == base + 0x158 && state[0x66] == base + 0x41C);
  for (uint32_t n = 0; n < 16; ++n) {
    CHECK(state[0x68 + 4 * n] == base + 0x600 + 8 * n);
    CHECK(state[0x6A + 4 * n] == base + 0x604 + 8 * n);
  }
  CHECK(state[0xA8] == base + 0x68);
  CHECK(state[0xAA] == 0x05000000u);   // MI_BATCH_BUFFER_END
}

void test_context_images() {
  const IntelSklIdentity id = skl_identity(0x1912, 0x6);
  IntelSklTopology topology;
  const uint32_t eu[3] = {0, 0, 0};
  CHECK(decode_topology(id, (1u << 25) | (0x8u << 20), eu, &topology) == MemStatus::Ok);
  CHECK(context_pages(id, Engine::Rcs0) == 23 && context_pages(id, Engine::Vcs0) == 3);
  // Render: 22 pages, the indirect-context batch and R_PWR_CLK_STATE.
  IntelSklContextConfig config;
  config.engine = Engine::Rcs0;
  config.image_ggtt = 0x100000;
  config.ring_ggtt = 0x200000;
  config.ring_size = 16 * 4096;
  config.pml4 = 0x12345000;
  config.indirect_batch_ggtt = 0x300000;
  config.indirect_batch_bytes = 128;
  ContextSetup setup;
  CHECK(gen9_context_setup(id, topology, config, &setup) == MemStatus::Ok);
  CHECK(setup.power_clock_state == topology.power_clock_state() && setup.levels == 4 && setup.root == 0x12345000);
  IntelMemLogicalContext context(id.mem_device());
  std::vector<uint32_t> image(23 * 1024, 0xDEADBEEFu);
  CHECK(context.create(setup, ArrayView<uint32_t>(image.data(), image.size())) == MemStatus::Ok);
  CHECK(context.layout().image_pages == 22 && context.layout().register_state == 4096);
  const uint32_t* state = image.data() + 1024;
  check_register_state_page(state, 0x2000, true);
  // Initial values (7.3 table).
  CHECK(state[0x03] == 0x000F0009u);                 // a fresh image: restore inhibit
  CHECK(state[0x05] == 0 && state[0x07] == 0);       // head, tail
  CHECK(state[0x09] == 0x200000u);                   // ring start
  CHECK(state[0x0B] == ((16u * 4096 - 4096) | 1u));  // ring control
  CHECK(state[0x11] == 0);                           // BBSTATE
  CHECK(state[0x1B] == (0x300000u | 2u));            // INDIRECT_CTX: address | size in 64-byte units
  CHECK(state[0x1D] == (0x26u << 6));                // INDIRECT_CTX_OFFSET
  CHECK(state[0x23] == 0);                           // CTX_TIMESTAMP
  CHECK(state[0x33] == 0x12345000u && state[0x31] == 0);   // PDP0 low and high: the PML4
  CHECK(state[0x2F] == 0 && state[0x27] == 0);       // the other PDPs
  CHECK(state[0x43] == topology.power_clock_state());
  CHECK(state[0x55] == 0x01000000u);                 // MI_MODE: restart
  // From a golden copy: restore inhibit clear (0x000F0008).
  std::vector<uint32_t> golden(image.begin() + 1024, image.begin() + 22 * 1024);
  std::vector<uint32_t> second(23 * 1024, 0);
  IntelMemLogicalContext from_golden(id.mem_device());
  const ConstByteView golden_bytes = words_as_bytes(ArrayView<const uint32_t>(golden.data(), golden.size()));
  CHECK(from_golden.create_from_golden(setup, ArrayView<uint32_t>(second.data(), second.size()), golden_bytes) == MemStatus::Ok);
  CHECK(second[1024 + 0x03] == 0x000F0008u && second[1024 + 0x55] == 0x01000000u);
  // Video: 2 pages, +0x200 at dword 0x42, no indirect batch.
  IntelSklContextConfig video = config;
  video.engine = Engine::Vcs0;
  video.indirect_batch_ggtt = 0;
  video.indirect_batch_bytes = 0;
  CHECK(gen9_context_setup(id, topology, video, &setup) == MemStatus::Ok && setup.power_clock_state == 0);
  IntelMemLogicalContext vcs(id.mem_device());
  std::vector<uint32_t> small(3 * 1024, 0);
  CHECK(vcs.create(setup, ArrayView<uint32_t>(small.data(), small.size())) == MemStatus::Ok);
  CHECK(vcs.layout().image_pages == 2);
  check_register_state_page(small.data() + 1024, 0x12000, false);
  CHECK(small[1024 + 0x1B] == 0 && small[1024 + 0x1D] == 0);
  // Refused setups.
  video.indirect_batch_ggtt = 0x300000;
  video.indirect_batch_bytes = 64;
  CHECK(gen9_context_setup(id, topology, video, &setup) == MemStatus::BadArgument);   // the indirect batch is the render engine's
  config.indirect_batch_ggtt = 0x300010;
  CHECK(gen9_context_setup(id, topology, config, &setup) == MemStatus::BadArgument);  // not 64-byte aligned
  config.indirect_batch_ggtt = 0x300000;
  config.indirect_batch_bytes = 64 * 64;
  CHECK(gen9_context_setup(id, topology, config, &setup) == MemStatus::BadArgument);  // over 63 cache lines
}

}  // namespace

int main() {
  test_start_every_engine();
  test_start_failures();
  test_context_images();
  for (EngineStartStep s : {EngineStartStep::None, EngineStartStep::Execlists, EngineStartStep::ErrorStatus, EngineStartStep::Workarounds,
                            EngineStartStep::Whitelist})
    CHECK(engine_start_step_name(s)[0] != '?');
  if (g_failed == 0) printf("IntelSklEnginesTest: all passed\n");
  return g_failed == 0 ? 0 : 1;
}
