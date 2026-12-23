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

// Reset (docs/Hardware/Intel/Gen9Skylake.md 15.6) on the GT model's reset registers: the engine reset's writes in order (STOP_RING,
// the RESET_CTL request, GDRST with the engine's domain bit twice, the release) for every engine, the 100 ms stop timeout, an engine
// that never gets ready (nothing reset, the request released), the catastrophic-error path, the ready-already path, a GDRST that never
// clears, the full GT reset with its skipped first attempt, the engine restart of step 5, and the context fix-ups of step 6 on real
// Gen9 context images (replay; the guilty context from the golden image keeping its ring, PDPs and status page).
#include <stdio.h>
#include <vector>
#include "FakeIntelSklGt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklReset.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklTopology.hpp"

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

constexpr EngineMask kAllEngines = 0x1F;
constexpr EngineMask kGt2Engines = static_cast<EngineMask>(0x1F & ~(1u << 3));
constexpr uint32_t kGdrst = 0x941C;

void prepare(FakeIntelSklGt& gt) {
  gt.reset_model();
  CHECK(gt.forcewake().reset() == ForcewakeStatus::Ok);
}

bool engine_or_gdrst(uint64_t offset) {
  if (offset == kGdrst) return true;
  const uint32_t low = static_cast<uint32_t>(offset & 0xFFF);
  return (low == 0x9C || low == 0xD0) && offset >= 0x2000 && offset < 0x30000;
}

std::vector<RegisterModel::Write> reset_writes(const RegisterModel& bar) {
  std::vector<RegisterModel::Write> out;
  for (const auto& w : bar.writes())
    if (engine_or_gdrst(w.offset)) out.push_back(w);
  return out;
}

bool same(const std::vector<RegisterModel::Write>& got, const std::vector<RegisterModel::Write>& want) {
  bool ok = got.size() == want.size();
  for (size_t i = 0; ok && i < want.size(); ++i) ok = got[i].offset == want[i].offset && got[i].value == want[i].value;
  if (!ok) {
    for (const auto& w : got) printf("  got 0x%llx = 0x%llx\n", (unsigned long long)w.offset, (unsigned long long)w.value);
  }
  return ok;
}

void test_domain_bits() {
  FakeIntelSklGt gt(skl_identity(0x1926, 0x6));
  IntelSklReset reset(gt.uncore(), kAllEngines);
  // Section 3.1: render 1, blitter 3, VCS0 2, VCS1 7, VECS 4.
  CHECK(reset.domain_bit(Engine::Rcs0) == 1u << 1 && reset.domain_bit(Engine::Bcs0) == 1u << 3 && reset.domain_bit(Engine::Vcs0) == 1u << 2);
  CHECK(reset.domain_bit(Engine::Vcs1) == 1u << 7 && reset.domain_bit(Engine::Vecs0) == 1u << 4);
}

void test_engine_reset() {
  for (uint32_t e = 0; e < kEngineCount; ++e) {
    const Engine engine = static_cast<Engine>(e);
    FakeIntelSklGt gt(skl_identity(0x1926, 0x6));
    prepare(gt);
    IntelSklReset reset(gt.uncore(), kAllEngines);
    const uint32_t base = engine_info(engine).base, bit = engine_info(engine).reset_bit;
    gt.bar0().clear_log();
    const uint64_t before = gt.time().total_delay_us();
    CHECK(reset.reset_engine(engine) == MemStatus::Ok);
    // Step 1 (this unit's, then the shared code's own stop of an engine already idle), 2 (request), 3 (GDRST twice), 4 (release).
    CHECK(same(reset_writes(gt.bar0()), {{base + 0x9C, 0x01000100u},
                                         {base + 0x9C, 0x01000100u},
                                         {base + 0xD0, 0x00010001u},
                                         {kGdrst, bit},
                                         {kGdrst, bit},
                                         {base + 0xD0, 0x00010000u}}));
    CHECK(gt.time().total_delay_us() - before >= 50);   // the settle delay after the last acknowledge
    CHECK(reset.report().stopped == engine_bit(engine) && reset.report().stop_timeouts == 0);
    CHECK(reset.report().core.gdrst_value == bit && reset.report().core.not_ready == 0);
    CHECK(gt.bar0().violations().empty());
  }
  {
    FakeIntelSklGt gt(skl_identity(0x1912, 0x6));
    prepare(gt);
    IntelSklReset reset(gt.uncore(), kGt2Engines);
    gt.bar0().clear_log();
    CHECK(reset.reset_engine(Engine::Vcs1) == MemStatus::BadArgument);   // a GT2 has no VCS1
    CHECK(gt.bar0().writes().empty());
  }
}

void test_engine_reset_paths() {
  {
    // A streamer that never idles: 1 ms busy and the 100 ms stop timeout, then the reset goes on.
    FakeIntelSklGt gt(skl_identity(0x1912, 0x6));
    prepare(gt);
    gt.never_idle(0x2000);
    IntelSklReset reset(gt.uncore(), kGt2Engines);
    const uint64_t before = gt.time().total_delay_us();
    gt.bar0().clear_log();
    CHECK(reset.reset_engine(Engine::Rcs0) == MemStatus::Ok);
    CHECK(gt.time().total_delay_us() - before >= reset::kStopBusyUs + reset::kStopTimeoutUs);
    CHECK(reset.report().stop_timeouts == engine_bit(Engine::Rcs0) && reset.report().stopped == 0);
    CHECK(gt.bar0().writes_to(kGdrst) == std::vector<uint64_t>{2u, 2u});
  }
  {
    // Never ready within 700 us: no GDRST write, the request released, Timeout (the caller resets the GT).
    FakeIntelSklGt gt(skl_identity(0x1912, 0x6));
    prepare(gt);
    gt.never_ready(0x12000);
    IntelSklReset reset(gt.uncore(), kGt2Engines);
    gt.bar0().clear_log();
    const uint64_t before = gt.time().total_delay_us();
    CHECK(reset.reset_engine(Engine::Vcs0) == MemStatus::Timeout);
    CHECK(gt.time().total_delay_us() - before >= 700);
    CHECK(gt.bar0().writes_to(kGdrst).empty());
    CHECK(gt.bar0().writes_to(0x12000 + 0xD0) == (std::vector<uint64_t>{0x00010001u, 0x00010000u}));
    CHECK(reset.report().core.not_ready == (1u << 2));
  }
  {
    // A catastrophic error: cleared by writing it, no ready handshake, no release.
    FakeIntelSklGt gt(skl_identity(0x1912, 0x6));
    prepare(gt);
    gt.catastrophic(0x22000);
    IntelSklReset reset(gt.uncore(), kGt2Engines);
    gt.bar0().clear_log();
    CHECK(reset.reset_engine(Engine::Bcs0) == MemStatus::Ok);
    CHECK(gt.bar0().writes_to(0x22000 + 0xD0) == std::vector<uint64_t>{0x00040004u});
    CHECK((gt.bar0().peek(0x22000 + 0xD0) & 4u) == 0);
    CHECK(gt.bar0().writes_to(kGdrst) == (std::vector<uint64_t>{8u, 8u}));
  }
  {
    // Ready already: no request.
    FakeIntelSklGt gt(skl_identity(0x1912, 0x6));
    prepare(gt);
    IntelSklReset reset(gt.uncore(), kGt2Engines);
    CHECK(gt.uncore().write32(0x1A000 + 0xD0, 0x00010001u));   // (requested earlier: ready stays set)
    gt.bar0().clear_log();
    CHECK(reset.reset_engine(Engine::Vecs0) == MemStatus::Ok);
    CHECK(gt.bar0().writes_to(0x1A000 + 0xD0).empty());
    CHECK(gt.bar0().writes_to(kGdrst) == (std::vector<uint64_t>{16u, 16u}));
  }
  {
    // GDRST never clears: one write, 2 ms, Timeout; the request is still released.
    FakeIntelSklGt gt(skl_identity(0x1912, 0x6));
    prepare(gt);
    gt.gdrst_stuck(true);
    IntelSklReset reset(gt.uncore(), kGt2Engines);
    gt.bar0().clear_log();
    CHECK(reset.reset_engine(Engine::Rcs0) == MemStatus::Timeout);
    CHECK(gt.bar0().writes_to(kGdrst) == std::vector<uint64_t>{2u});
    CHECK(gt.bar0().writes_to(0x2000 + 0xD0).back() == 0x00010000u);
  }
  {
    FakeIntelSklGt gt(skl_identity(0x1912, 0x6));
    prepare(gt);
    IntelSklReset reset(gt.uncore(), kGt2Engines);
    gt.refuse_wake(true);
    gt.bar0().clear_log();
    CHECK(reset.reset_engine(Engine::Rcs0) == MemStatus::NoWake);
    CHECK(reset_writes(gt.bar0()).empty());
    gt.refuse_wake(false);
    gt.bar0().set_dead(true);
    CHECK(reset.reset_engine(Engine::Rcs0) != MemStatus::Ok);
    CHECK(reset.reset_gt() != MemStatus::Ok);
  }
}

void test_full_reset() {
  {
    FakeIntelSklGt gt(skl_identity(0x1926, 0x6));
    prepare(gt);
    IntelSklReset reset(gt.uncore(), kAllEngines);
    gt.bar0().clear_log();
    CHECK(reset.reset_gt() == MemStatus::Ok);
    CHECK(gt.bar0().writes_to(kGdrst) == (std::vector<uint64_t>{1u, 1u}));
    CHECK(reset.report().stopped == kAllEngines && reset.report().core.attempts == 1);
    for (uint32_t e = 0; e < kEngineCount; ++e) {
      const uint32_t base = engine_info(static_cast<Engine>(e)).base;
      const auto ctl = gt.bar0().writes_to(base + 0xD0);
      CHECK(ctl.size() == 2 && ctl.front() == 0x00010001u && ctl.back() == 0x00010000u);
      CHECK(!gt.bar0().writes_to(base + 0x9C).empty() && gt.bar0().writes_to(base + 0x9C).front() == 0x01000100u);
    }
    // Every RESET_CTL request is made before GDRST, and every release after it.
    const auto w = reset_writes(gt.bar0());
    size_t first_gdrst = w.size(), last_gdrst = 0;
    for (size_t i = 0; i < w.size(); ++i)
      if (w[i].offset == kGdrst) first_gdrst = first_gdrst < i ? first_gdrst : i, last_gdrst = i;
    for (size_t i = 0; i < w.size(); ++i) {
      if ((w[i].offset & 0xFFF) != 0xD0) continue;
      CHECK(w[i].value == 0x00010001u ? i < first_gdrst : i > last_gdrst);
    }
  }
  {
    // One engine never ready: the first attempt is skipped, the second resets anyway.
    FakeIntelSklGt gt(skl_identity(0x1912, 0x6));
    prepare(gt);
    gt.never_ready(0x2000);
    IntelSklReset reset(gt.uncore(), kGt2Engines);
    gt.bar0().clear_log();
    CHECK(reset.reset_gt() == MemStatus::Ok);
    CHECK(gt.bar0().writes_to(kGdrst) == (std::vector<uint64_t>{1u, 1u}));
    CHECK(reset.report().core.attempts == 1 && reset.report().core.not_ready == 2u);
    CHECK(gt.bar0().writes_to(0x2000 + 0xD0).size() == 4);   // request and release, twice
  }
  {
    FakeIntelSklGt gt(skl_identity(0x1912, 0x6));
    prepare(gt);
    gt.gdrst_stuck(true);
    IntelSklReset reset(gt.uncore(), kGt2Engines);
    CHECK(reset.reset_gt() == MemStatus::Timeout);
    CHECK(reset.report().core.attempts == 3);
  }
}

void test_restart() {
  const IntelSklIdentity id = skl_identity(0x1912, 0x6);
  FakeIntelSklGt gt(id);
  prepare(gt);
  const uint32_t masked[] = {wa::kFfSliceCsChicken1, wa::kFfSliceCsChicken2, wa::kCsfeChicken1, wa::kCommonSliceChicken2, wa::kHalfSliceChicken7,
                             wa::kRowChicken, wa::kCacheMode1, wa::kHalfSliceChicken5, wa::kHdcChicken0, wa::kHalfSliceChicken3,
                             wa::kHalfSliceChicken2, wa::kCsChicken1, wa::kWmChicken3, wa::kGtMode, wa::kHalfSliceChicken1};
  for (uint32_t offset : masked) gt.masked(offset);
  std::vector<uint32_t> page(1024, 0);
  IntelSklEngine engine(gt.uncore(), id, Engine::Vcs0, ArrayView<uint32_t>(page.data(), page.size()), 0x7000);
  CHECK(engine.start() == MemStatus::Ok);
  IntelSklReset reset(gt.uncore(), kGt2Engines);
  CHECK(reset.reset_engine(Engine::Vcs0) == MemStatus::Ok);
  gt.bar0().clear_log();
  CHECK(reset.restart_engine(engine) == MemStatus::Ok && engine.started());
  CHECK(gt.bar0().writes_to(0x12000 + kRingMode) == std::vector<uint64_t>{kRingModeExeclist});
  CHECK((gt.bar0().peek(0x12000 + 0x9C) & (1u << 8)) == 0);   // STOP_RING cleared again by the start sequence
  IntelSklReset other(gt.uncore(), static_cast<EngineMask>(engine_bit(Engine::Rcs0)));
  CHECK(other.restart_engine(engine) == MemStatus::BadArgument);
}

void test_context_fixups() {
  const IntelSklIdentity id = skl_identity(0x1912, 0x6);
  IntelSklTopology topology;
  const uint32_t eu[3] = {0, 0, 0};
  CHECK(decode_topology(id, (1u << 25) | (0x8u << 20), eu, &topology) == MemStatus::Ok);
  IntelSklContextConfig config;
  config.engine = Engine::Rcs0;
  config.image_ggtt = 0x100000;
  config.ring_ggtt = 0x200000;
  config.ring_size = 16 * 4096;
  config.pml4 = 0x12345000;
  ContextSetup setup;
  CHECK(gen9_context_setup(id, topology, config, &setup) == MemStatus::Ok);
  // The golden image: a context the hardware saved, with recognisable values beyond the driver's slots.
  std::vector<uint32_t> golden_image(23 * 1024, 0);
  IntelMemLogicalContext golden_context(id.mem_device());
  CHECK(golden_context.create(setup, ArrayView<uint32_t>(golden_image.data(), golden_image.size())) == MemStatus::Ok);
  for (uint32_t i = 0x200; i < 21 * 1024; ++i) golden_image[1024 + i] = 0xA0000000u + i;
  std::vector<uint32_t> golden(golden_image.begin() + 1024, golden_image.begin() + 22 * 1024);
  const ConstByteView golden_bytes = words_as_bytes(ArrayView<const uint32_t>(golden.data(), golden.size()));
  // The running context, after a hang: the hardware saved a batch in flight and its own state.
  ContextSetup mine = setup;
  mine.image_ggtt = 0x400000;
  mine.ring_ggtt = 0x500000;
  mine.root = 0x6789A000;
  std::vector<uint32_t> image(23 * 1024, 0);
  const ArrayView<uint32_t> image_view(image.data(), image.size());
  IntelMemLogicalContext context(id.mem_device());
  CHECK(replay_context(context, 0x100) == MemStatus::NotReady);
  CHECK(context.create(mine, image_view) == MemStatus::Ok);
  uint32_t* state = image.data() + 1024;
  state[0x0D] = 0x1;            // BB_ADDR_UDW
  state[0x0F] = 0x00ABC001u;    // BB_ADDR, valid
  state[0x11] = 0x20;           // BBSTATE: in the PPGTT
  state[0x300] = 0x55555555u;   // hardware-saved state
  image[0x30] = 1234;           // the per-process status page: software's dword
  // Replay: HEAD = TAIL = the first incomplete request, the batch slots cleared, the rest kept.
  CHECK(replay_context(context, 0x2000) == MemStatus::Ok);
  CHECK(state[0x05] == 0x2000 && state[0x07] == 0x2000);
  CHECK(state[0x0D] == 0 && state[0x0F] == 0 && state[0x11] == 0);
  CHECK(state[0x300] == 0x55555555u && image[0x30] == 1234);
  CHECK(state[0x55] == 0x01000000u);   // MI_MODE restart
  bool force = false;
  CHECK(context.set_tail(0x2040, &force) == MemStatus::Ok && force);   // the next submission forces a restore
  CHECK(replay_context(context, 0x2004) == MemStatus::BadArgument);    // not qword aligned
  CHECK(replay_context(context, 16 * 4096) == MemStatus::BadArgument);
  // Guilty: the register state from the golden image, this context's ring and PML4, the status page kept, past the request.
  state[0x0F] = 0x00ABC001u;
  std::vector<uint32_t> scratch(1024, 0);
  const ArrayView<uint32_t> scratch_view(scratch.data(), scratch.size());
  CHECK(skip_guilty_context(context, mine, image_view, golden_bytes, 0x3000, scratch_view) == MemStatus::Ok);
  CHECK(state[0x300] == 0xA0000300u);                      // the default state
  CHECK(state[0x09] == 0x500000u && state[0x33] == 0x6789A000u);   // ring start and PDP0 are this context's
  CHECK(state[0x05] == 0x3000 && state[0x07] == 0x3000);
  CHECK(state[0x0F] == 0 && state[0x11] == 0);
  CHECK(state[0x03] == 0x000F0008u);                      // a restore, not an inhibited one
  CHECK(image[0x30] == 1234);
  // Refusals.
  CHECK(skip_guilty_context(context, mine, image_view, golden_bytes, 0x3000, scratch_view.first(100)) == MemStatus::BadArgument);
  CHECK(skip_guilty_context(context, mine, image_view, golden_bytes, 0x3004, scratch_view) == MemStatus::BadArgument);
  CHECK(skip_guilty_context(context, mine, image_view, golden_bytes.first(4096), 0x3000, scratch_view) == MemStatus::BadArgument);
  CHECK(image[0x30] == 1234 && state[0x300] == 0xA0000300u);   // a refused fix-up leaves the image as it was
}

}  // namespace

int main() {
  test_domain_bits();
  test_engine_reset();
  test_engine_reset_paths();
  test_full_reset();
  test_restart();
  test_context_fixups();
  if (g_failed == 0) printf("IntelSklResetTest: all passed\n");
  return g_failed == 0 ? 0 : 1;
}
