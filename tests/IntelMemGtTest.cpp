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

// The GT life cycle of the Intel memory-and-submission unit (MemoryAndSubmission.md 7 and 18 item 15): the initialization order with
// the unit's real parts on the register models (Ivy Bridge with the aliasing PPGTT and fences, Skylake with PAT, RC6 and RPS, a 965 with
// the legacy GTT enable and the kept firmware framebuffer), every step failing with everything undone, allocation failure at every
// index, suspend and resume (GGTT rewritten from the shadow, fences, PPGTT, reset, engines again, golden contexts not), and the state
// rules. The hooks stand for the family unit and record what they were asked and what the hardware looked like at that moment.
#include <stdio.h>
#include <memory>
#include <string>
#include <thread>
#include <vector>
#include "DmaArena.hpp"
#include "FakeIntelMemRig.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemGt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemPpgtt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemRc6.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemReset.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemRps.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemTlb.hpp"

using namespace hardware::intel_mem;
using drivertest::DmaArena;
using drivertest::FakeIntelMemGtt;
using drivertest::IntelMemRig;
using drivertest::RegisterModel;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

namespace {

constexpr uint64_t MiB = 1024 * 1024, KiB = 1024;
constexpr uint32_t kGdrst = IntelMemReset::kGdrst;
constexpr uint32_t kRcControl = IntelMemRc6::kRcControl;

// The family unit's side: records each call, what forcewake and the registers looked like then, and fails on request.
struct Hooks final : IIntelMemGtHooks {
  explicit Hooks(IntelMemRig& r) : rig(r) {}
  IntelMemRig& rig;
  std::vector<std::string> log;
  std::string fail_at;           // the call that fails
  MemStatus fail_with = MemStatus::Timeout;
  std::vector<uint32_t> wells_held;       // render-well users at each call
  std::vector<size_t> gdrst_writes;       // GDRST writes seen at each call
  std::vector<size_t> rc_control_writes;  // RC_CONTROL writes seen at each call

  MemStatus step(const std::string& name) {
    log.push_back(name);
    const bool has_wells = rig.fw.domains() != 0;
    wells_held.push_back(has_wells ? rig.fw.users(Domain::Render) + rig.fw.users(Domain::Gt) : 1u);
    gdrst_writes.push_back(rig.gt.regs.writes_to(kGdrst).size());
    rc_control_writes.push_back(rig.gt.regs.writes_to(kRcControl).size());
    return name == fail_at ? fail_with : MemStatus::Ok;
  }
  MemStatus load_firmware(bool resume) override { return step(resume ? "firmware(resume)" : "firmware"); }
  MemStatus start_engines(bool resume) override { return step(resume ? "engines(resume)" : "engines"); }
  MemStatus apply_workarounds(bool resume) override { return step(resume ? "workarounds(resume)" : "workarounds"); }
  MemStatus create_golden_contexts() override { return step("golden"); }
  void stop_engines() override { log.push_back("stop_engines"); }
  void unload_firmware() override { log.push_back("unload_firmware"); }
};

using Log = std::vector<std::string>;

// One GT with the unit's parts on the register models.
struct GtRig {
  explicit GtRig(Platform p, bool with_power = true)
      : rig(p), device(rig.device), dev("dev", 256), bridge("bridge", 256), window(entries_of(p), static_cast<uint8_t>(ggtt_entry_bytes(rig.device))),
        chipset(rig.uncore, rig.time), tlb(rig.uncore, nullptr, &chipset), ggtt(window, rig.uncore, tlb, arena), hooks(rig) {
    chipset.attach(flush_page);   // gen 3 to 5: the GGTT flush writes the chipset's flush page (6.6)
    const uint32_t v = device.graphics_version;
    ResetConfig reset_config;
    reset_config.device_config = &cfg_space;
    if (v >= 600) {
      rig.gt.regs.define(kGdrst).self_clearing(0xFFFFFFFF, 2);
      dev.define(0x50).width(2).reset_value(v >= 800 ? ((2u << 8) | (1u << 6)) : ((2u << 8) | (2u << 3)));
      dev.define(0x5c).reset_value(0x80000000);
      if (v < 800) {
        const uint64_t reserved = (0x80000000ull + 64 * MiB - 256 * KiB) | (1u << 5) | 1u;
        rig.gt.regs.poke(0x1082c0, static_cast<uint32_t>(reserved));
      }
      config.stolen.device = &dev;
    } else {
      bridge.define(0x52).width(2).reset_value(0x80);   // 128 MiB stolen
      dev.define(0x5c).reset_value(0x70000000);
      rig.gt.regs.poke(0x2020, (4u << 1) | 1);         // 965: a 2 MiB GTT
      config.stolen.bridge = &bridge;
      config.stolen.device = &dev;
      config.bridge = &bridge;
    }
    reset = std::make_unique<IntelMemReset>(rig.uncore, reset_config);
    config.ggtt.mappable_bytes = 256 * MiB;
    config.ggtt.scratch_bus = 0x5000;
    config.engines.render = 1;
    config.engines.copy = v >= 600 ? 1 : 0;
    InterruptConfig irq_config;
    irq_config.engines = config.engines;
    irq_config.execlists = v >= 800;
    interrupts = std::make_unique<IntelMemInterrupts>(rig.uncore, irq_config);
    parts.uncore = &rig.uncore;
    parts.ggtt = &ggtt;
    parts.reset = reset.get();
    parts.interrupts = interrupts.get();
    if (v >= 600 && v < 800) {
      aliasing = std::make_unique<IntelMemAliasingPpgtt>(ggtt, rig.uncore, arena);
      parts.aliasing = aliasing.get();
    }
    if (has_aperture(device)) {
      fences = std::make_unique<IntelMemFences>(rig.uncore);
      parts.fences = fences.get();
    }
    if (with_power && v >= 600) {
      Rc6Config rc6_config;
      rc6_config.engines = config.engines;
      rc6 = std::make_unique<IntelMemRc6>(rig.uncore, nullptr, rc6_config);
      parts.rc6 = rc6.get();
      RpsConfig rps_config;
      rps_config.clock.millihertz = 24'000'000'000;
      rps_config.guc_submission = true;
      rig.gt.regs.poke(IntelMemRps::kRpStateCap, 0x00040b1c);
      rps = std::make_unique<IntelMemRps>(rig.uncore, nullptr, nullptr, rps_config);
      parts.rps = rps.get();
    }
    gt = std::make_unique<IntelMemGt>(device, parts, hooks);
  }
  static uint64_t entries_of(Platform p) {
    const IntelMemDevice d = make_device(p);
    return 2 * MiB / ggtt_entry_bytes(d);
  }
  bool wells_released() { return rig.fw.users(Domain::Render) == 0 && rig.fw.users(Domain::Gt) == 0 && rig.fw.users(Domain::Media) == 0; }

  IntelMemRig rig;
  IntelMemDevice device;
  RegisterModel dev, bridge;
  RegisterModel cfg_space{"cfg", 256};
  FakeIntelMemGtt window;
  DmaArena arena{4 * MiB};
  RegisterModel flush_page{"flushpage", 4096};
  hardware::intel_mem::IntelMemChipsetFlush chipset;
  IntelMemTlb tlb;
  IntelMemGgtt ggtt;
  Hooks hooks;
  std::unique_ptr<IntelMemReset> reset;
  std::unique_ptr<IntelMemInterrupts> interrupts;
  std::unique_ptr<IntelMemAliasingPpgtt> aliasing;
  std::unique_ptr<IntelMemFences> fences;
  std::unique_ptr<IntelMemRc6> rc6;
  std::unique_ptr<IntelMemRps> rps;
  IntelMemGtParts parts;
  IntelMemGtConfig config;
  std::unique_ptr<IntelMemGt> gt;
};

const Log kFullInit = {"firmware", "engines", "workarounds", "golden"};

void test_ivybridge() {
  GtRig g(Platform::IvyBridge);
  CHECK(g.gt->initialize(g.config) == MemStatus::Ok);
  CHECK(g.gt->running() && g.gt->failed_step() == GtStep::None);
  CHECK(g.hooks.log == kFullInit);
  // Every hook ran with the wells held, after the reset (GDRST bit 0 twice, i915's gen 6 form) and before RC6.
  for (uint32_t held : g.hooks.wells_held) CHECK(held >= 1);
  for (size_t writes : g.hooks.gdrst_writes) CHECK(writes == 2);
  for (size_t writes : g.hooks.rc_control_writes) CHECK(writes == 0);
  CHECK(g.gt->reset_done());
  // Step 4 and 5: the stolen layout, every GGTT entry scratch.
  CHECK(g.gt->stolen().stolen_bytes == 64 * MiB && g.gt->stolen().ggtt_entries == 512 * KiB);
  CHECK(g.window.entry(0) == g.ggtt.scratch_entry() && g.window.entry(512 * KiB - 1) == g.ggtt.scratch_entry());
  // Step 7: PP_DIR_BASE of the render and blitter engines.
  CHECK(g.rig.gt.regs.writes_to(0x2228).size() == 1 && g.rig.gt.regs.writes_to(0x22228).size() == 1);
  CHECK(g.rig.gt.regs.writes_to(0x2228)[0] == g.aliasing->directory_base());
  // Step 13: RC6 and RPS on, then the wells released.
  CHECK(g.gt->rc6_enabled() && g.gt->rps_enabled());
  CHECK(g.rig.gt.regs.peek(kRcControl) != 0);
  CHECK(g.wells_released());
  CHECK(g.window.violations().empty());

  // The state rules.
  CHECK(g.gt->initialize(g.config) == MemStatus::Busy);
  CHECK(g.gt->resume() == MemStatus::NotReady);

  // A fence in use survives suspend; the GTT is wiped while asleep.
  FenceRegion region;
  region.start = 0;
  region.size = 1 * MiB;
  region.stride = 512 * 8;
  region.tiling = Tiling::X;
  uint32_t fence = 0;
  CHECK(g.fences->pin(1, region, nullptr, &fence) == MemStatus::Ok);
  const uint32_t fence_reg = fence_register(g.device, fence);
  const uint64_t fence_value = g.rig.gt.regs.peek(fence_reg);
  CHECK(fence_value != 0);
  const size_t gdrst_before = g.rig.gt.regs.writes_to(kGdrst).size();

  g.hooks.log.clear();
  CHECK(g.gt->suspend() == MemStatus::Ok);
  CHECK(g.gt->suspended() && !g.gt->running());
  CHECK((g.hooks.log == Log{"stop_engines", "unload_firmware"}));
  CHECK(g.rig.gt.regs.peek(kRcControl) == 0);
  CHECK(g.wells_released());
  CHECK(g.gt->suspend() == MemStatus::NotReady);

  g.window.wipe();
  g.rig.gt.regs.poke(fence_reg, 0);
  g.rig.gt.regs.poke(fence_reg + 4, 0);
  g.hooks.log.clear();
  CHECK(g.gt->resume() == MemStatus::Ok);
  CHECK(g.gt->running());
  CHECK((g.hooks.log == Log{"firmware(resume)", "engines(resume)", "workarounds(resume)"}));   // no golden contexts again
  CHECK(g.window.entry(0) == g.ggtt.scratch_entry() && g.window.entry(512 * KiB - 1) == g.ggtt.scratch_entry());
  CHECK(g.rig.gt.regs.peek(fence_reg) == static_cast<uint32_t>(fence_value));
  CHECK(g.rig.gt.regs.writes_to(0x2228).size() == 2);
  CHECK(g.rig.gt.regs.writes_to(kGdrst).size() == gdrst_before + 2);
  CHECK(g.gt->rc6_enabled() && g.rig.gt.regs.peek(kRcControl) != 0);
  CHECK(g.wells_released());

  g.hooks.log.clear();
  CHECK(g.gt->stop() == MemStatus::Ok);
  CHECK((g.hooks.log == Log{"stop_engines", "unload_firmware"}));
  CHECK(!g.gt->running() && g.rig.gt.regs.peek(kRcControl) == 0 && g.wells_released());
  CHECK(g.gt->stop() == MemStatus::NotReady);
}

void test_skylake() {
  GtRig g(Platform::Skylake);
  CHECK(g.gt->initialize(g.config) == MemStatus::Ok);
  CHECK(g.hooks.log == kFullInit);
  CHECK(g.gt->stolen().ggtt_entries == 256 * KiB && g.chipset.needed() == false);
  CHECK(g.window.entry(0) == g.ggtt.scratch_entry());
  // Step 6: the private PAT (gen 9: GEN8_PRIVATE_PAT_LO/HI) before the reset and the hooks.
  CHECK(!g.rig.gt.regs.writes_to(0x40e0).empty() && !g.rig.gt.regs.writes_to(0x40e4).empty());
  for (size_t writes : g.hooks.gdrst_writes) CHECK(writes >= 1);
  for (size_t writes : g.hooks.rc_control_writes) CHECK(writes == 0);
  CHECK(g.gt->rc6_enabled() && g.gt->rps_enabled() && g.wells_released());

  // Resume rewrites PAT.
  const size_t pat_writes = g.rig.gt.regs.writes_to(0x40e0).size();
  CHECK(g.gt->suspend() == MemStatus::Ok);
  g.window.wipe();
  g.rig.gt.regs.poke(0x40e0, 0);
  CHECK(g.gt->resume() == MemStatus::Ok);
  CHECK(g.rig.gt.regs.writes_to(0x40e0).size() == pat_writes + 1 && g.rig.gt.regs.peek(0x40e0) != 0);
  CHECK(g.window.entry(1000) == g.ggtt.scratch_entry());
}

void test_i965_keeps_firmware_image() {
  // Gen 4: no forcewake, the legacy GTT enable; with the firmware framebuffer kept, no reset.
  {
    GtRig g(Platform::I965G);
    g.config.keep_firmware_framebuffer = true;
    CHECK(g.gt->initialize(g.config) == MemStatus::Ok);
    CHECK(!g.gt->reset_done() && g.cfg_space.writes_to(0xc0).empty());
    CHECK((g.rig.gt.regs.peek(0x2020) & 1) == 1);
    CHECK(g.gt->stolen().ggtt_entries == 512 * KiB);
    CHECK(g.window.entry(7) == g.ggtt.scratch_entry());
    CHECK(g.hooks.log == kFullInit);
    CHECK(g.gt->suspend() == MemStatus::Ok && g.gt->resume() == MemStatus::Ok);
  }
  // Without it the reset runs; a reset that never completes fails the bring-up at step 8 and nothing is left.
  {
    GtRig g(Platform::I965G);
    CHECK(g.gt->initialize(g.config) == MemStatus::Timeout);
    CHECK(g.gt->failed_step() == GtStep::Reset && !g.gt->running());
    CHECK(!g.cfg_space.writes_to(0xc0).empty());
    CHECK(g.hooks.log.empty());
    CHECK(g.gt->initialize(g.config) == MemStatus::Timeout);   // stopped: may be tried again
  }
}

// Every hook failing in turn: the step is named, what came before is undone in reverse, the wells are released.
void test_hook_failures() {
  struct Case {
    const char* hook;
    GtStep step;
    Log expected;
  };
  const Case cases[] = {
      {"firmware", GtStep::Firmware, {"firmware", "unload_firmware"}},
      {"engines", GtStep::Engines, {"firmware", "engines", "stop_engines", "unload_firmware"}},
      {"workarounds", GtStep::Workarounds, {"firmware", "engines", "workarounds", "stop_engines", "unload_firmware"}},
      {"golden", GtStep::GoldenContexts, {"firmware", "engines", "workarounds", "golden", "stop_engines", "unload_firmware"}},
  };
  for (const Case& c : cases) {
    for (Platform p : {Platform::IvyBridge, Platform::Skylake}) {
      GtRig g(p);
      g.hooks.fail_at = c.hook;
      g.hooks.fail_with = MemStatus::Timeout;
      CHECK(g.gt->initialize(g.config) == MemStatus::Timeout);
      CHECK(g.gt->failed_step() == c.step && g.gt->failed_status() == MemStatus::Timeout);
      CHECK(g.hooks.log == c.expected);
      CHECK(!g.gt->running() && g.wells_released());
      CHECK(g.rig.gt.regs.writes_to(kRcControl).empty());
      // Fixed, it comes up.
      g.hooks.fail_at.clear();
      g.hooks.log.clear();
      CHECK(g.gt->initialize(g.config) == MemStatus::Ok && g.hooks.log == kFullInit);
    }
  }
  // Resume failing at a hook leaves the GT stopped.
  GtRig g(Platform::Skylake);
  CHECK(g.gt->initialize(g.config) == MemStatus::Ok);
  CHECK(g.gt->suspend() == MemStatus::Ok);
  g.hooks.fail_at = "engines(resume)";
  g.hooks.log.clear();
  CHECK(g.gt->resume() == MemStatus::Timeout);
  CHECK((g.hooks.log == Log{"firmware(resume)", "engines(resume)", "stop_engines", "unload_firmware"}));
  CHECK(!g.gt->running() && !g.gt->suspended() && g.gt->failed_step() == GtStep::Engines && g.wells_released());
  CHECK(g.gt->resume() == MemStatus::NotReady);
}

// The register-side failures of the steps.
void test_step_failures() {
  // No uncore or GGTT.
  {
    GtRig g(Platform::Skylake);
    IntelMemGtParts none;
    IntelMemGt gt(g.device, none, g.hooks);
    CHECK(gt.initialize(g.config) == MemStatus::BadArgument);
  }
  // Step 3: the device does not answer.
  {
    GtRig g(Platform::Skylake);
    g.rig.gt.regs.set_dead(true);
    CHECK(g.gt->initialize(g.config) == MemStatus::Dead && g.gt->failed_step() == GtStep::Forcewake);
    CHECK(g.hooks.log.empty());
  }
  // Step 3: a well that never acknowledges.
  {
    GtRig g(Platform::Skylake);
    ForcewakeRegisters r;
    CHECK(g.rig.fw.registers_of(Domain::Render, &r));
    g.rig.gt.well(r.request).mode = drivertest::FakeIntelMemGt::Mode::Never;
    CHECK(g.gt->initialize(g.config) == MemStatus::Timeout && g.gt->failed_step() == GtStep::Forcewake);
    CHECK(g.wells_released());
  }
  // Step 4: the configuration space does not answer.
  {
    GtRig g(Platform::Skylake);
    g.dev.set_dead(true);
    CHECK(g.gt->initialize(g.config) == MemStatus::Dead && g.gt->failed_step() == GtStep::Memory);
    CHECK(g.wells_released() && g.hooks.log.empty());
  }
  // Step 5: a GGTT configuration that does not fit the window.
  {
    GtRig g(Platform::Skylake);
    g.config.ggtt.entries = 4 * MiB;
    CHECK(g.gt->initialize(g.config) == MemStatus::BadArgument && g.gt->failed_step() == GtStep::Ggtt);
    CHECK(g.wells_released());
  }
  // Step 8: GDRST never clears.
  {
    GtRig g(Platform::IvyBridge);
    g.rig.gt.regs.define(kGdrst).self_clearing(0, 0);
    CHECK(g.gt->initialize(g.config) == MemStatus::Timeout && g.gt->failed_step() == GtStep::Reset);
    CHECK(g.wells_released() && g.hooks.log.empty());
  }
  // Step 13: RPS without a clock cannot compute its intervals: RC6 and the interrupts are taken back, the engines stopped.
  {
    GtRig g(Platform::Skylake);
    IntelMemRps noclock(g.rig.uncore, nullptr, nullptr, RpsConfig{});
    g.parts.rps = &noclock;
    IntelMemGt gt(g.device, g.parts, g.hooks);
    CHECK(gt.initialize(g.config) == MemStatus::BadArgument && gt.failed_step() == GtStep::Rps);
    CHECK((g.hooks.log == Log{"firmware", "engines", "workarounds", "golden", "stop_engines", "unload_firmware"}));
    CHECK(g.rig.gt.regs.peek(kRcControl) == 0 && !g.rig.gt.regs.writes_to(kRcControl).empty());
    CHECK(g.rig.gt.regs.peek(0x44200) == 0);   // gen 8 master interrupt enable off
    CHECK(g.wells_released());
  }
  // Optional parts absent: the GT runs without them.
  {
    GtRig g(Platform::Skylake, false);
    g.parts.reset = nullptr;
    g.parts.interrupts = nullptr;
    IntelMemGt gt(g.device, g.parts, g.hooks);
    CHECK(gt.initialize(g.config) == MemStatus::Ok);
    CHECK(!gt.reset_done() && !gt.rc6_enabled() && !gt.rps_enabled());
    CHECK(g.rig.gt.regs.writes_to(kGdrst).empty() && g.rig.gt.regs.writes_to(kRcControl).empty());
  }
}

// Step 2 on Meteor Lake: GMD_ID must name the device's versions.
void test_identify() {
  struct Case {
    uint32_t graphics, media;
    MemStatus expected;
  };
  const uint32_t gmd_1270 = (12u << 22) | (70u << 14);
  const uint32_t gmd_1300 = (13u << 22) | (0u << 14);
  const Case cases[] = {
      {0xFFFFFFFFu, gmd_1300, MemStatus::Dead},
      {0, gmd_1300, MemStatus::Invalid},
      {(12u << 22) | (71u << 14), gmd_1300, MemStatus::Invalid},
      {gmd_1270, 0xFFFFFFFFu, MemStatus::Dead},
      {gmd_1270, (13u << 22) | (1u << 14), MemStatus::Invalid},
  };
  for (const Case& c : cases) {
    IntelMemRig rig(Platform::MeteorLake);
    DmaArena arena(1 * MiB);
    FakeIntelMemGtt window(1024, 8);
    IntelMemTlb tlb(rig.uncore);
    IntelMemGgtt ggtt(window, rig.uncore, tlb, arena);
    Hooks hooks(rig);
    IntelMemGtParts parts;
    parts.uncore = &rig.uncore;
    parts.ggtt = &ggtt;
    IntelMemGt gt(rig.device, parts, hooks);
    rig.gt.regs.poke(kGmdIdGraphics, c.graphics);
    rig.gt.regs.poke(kGmdIdMedia, c.media);
    CHECK(gt.initialize(IntelMemGtConfig{}) == c.expected && gt.failed_step() == GtStep::Identify);
    CHECK(rig.fw.users(Domain::Render) == 0 && rig.gt.regs.writes_to(0xa278).empty());
  }
}

// Allocation failure at every index of the bring-up (the GGTT's shadow and regions, the aliasing PPGTT's tables): the step is named,
// nothing is enabled, and the bring-up succeeds once memory is there.
void test_allocation_failures() {
  for (uint32_t n = 0;; ++n) {
    GtRig g(Platform::IvyBridge);
    g.arena.fail_after(n);
    const MemStatus status = g.gt->initialize(g.config);
    if (status == MemStatus::Ok) {
      CHECK(n > 0);
      break;
    }
    CHECK(status == MemStatus::OutOfMemory);
    CHECK(g.gt->failed_step() == GtStep::Ggtt || g.gt->failed_step() == GtStep::AliasingPpgtt);
    CHECK(g.hooks.log.empty() && g.wells_released() && g.rig.gt.regs.writes_to(kGdrst).empty());
    if (n > 64) {
      CHECK(false);
      break;
    }
  }
}

// Suspend and resume against a GT in use by another thread through the wells (forcewake takes its own lock): the life cycle calls are
// serialized by the GT's mutex and the other thread's references are left alone.
void test_threads() {
  GtRig g(Platform::Skylake);
  CHECK(g.gt->initialize(g.config) == MemStatus::Ok);
  std::thread other([&g] {
    for (int i = 0; i < 200; ++i) {
      uint32_t value = 0;
      (void)g.rig.uncore.read32(0x2034, &value);
    }
  });
  std::thread second([&g] {
    for (int i = 0; i < 20; ++i) (void)g.gt->initialize(g.config);   // Busy while running, never a second bring-up in parallel
  });
  for (int i = 0; i < 5; ++i) {
    CHECK(g.gt->suspend() == MemStatus::Ok);
    CHECK(g.gt->resume() == MemStatus::Ok);
  }
  other.join();
  second.join();
  CHECK(g.gt->running());
  size_t golden = 0;
  for (const std::string& s : g.hooks.log) golden += s == "golden";
  CHECK(golden == 1);
}

}  // namespace

int main() {
  test_ivybridge();
  test_skylake();
  test_i965_keeps_firmware_image();
  test_hook_failures();
  test_step_failures();
  test_identify();
  test_allocation_failures();
  test_threads();
  if (g_failed) {
    printf("IntelMemGtTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelMemGtTest: all passed\n");
  return 0;
}
