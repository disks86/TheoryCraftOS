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

// The GuC paths of docs/Hardware/Intel/Gen12XeLP.md section 8 (checklist F1) on the whole-GPU model with a GuC joined to it
// (FakeIntelXeLpGuc.hpp): DG1 with GuC submission comes up with the GuC and HuC loaded, the default image of every class recorded inside
// the load (GuCHuC.md 7.1 step 6.5: one context per class through run_once, checked against 10.2, copied into the ADS), every engine
// started with start_engine_guc (step 12: no execlist mode), RC6 handed to the GuC and SLPC in place of the host's RPS (step 15). A full
// reset (15.4) reloads the GuC with the kept images and runs nothing again; suspend-to-idle and S3 (15.5); a kernel batch (13.3) runs
// through the GuC. Failures: a context that never writes its breadcrumb, a GuC that never confirms the enable, a banned context, a HuC
// the GuC does not authenticate, SLPC that does not start; Alder Lake S loads the GuC only for the HuC and stays on execlists.
#include <stdio.h>
#include <string>
#include <vector>
#include "FakeIntelUcImages.hpp"
#include "FakeIntelXeLpGuc.hpp"
#include "FakeIntelXeLpMachine.hpp"
#include "Hardware/Driver/FirmwareSource.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcFirmware.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen12XeLP/IntelXeLpGt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen12XeLP/IntelXeLpGtHardware.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen12XeLP/IntelXeLpPlatform.hpp"

using namespace hardware;
using namespace hardware::intel_xelp;
using drivertest::FakeIntelXeLpGuc;
using drivertest::FakeIntelXeLpMachine;
using hardware::driver::MemoryFirmwareSource;
using hardware::intel_mem::EngineClass;
using hardware::intel_mem::MemStatus;
using hardware::intel_mem::Platform;

static int g_failed = 0;
#define CHECK(...)                                                                    \
  do {                                                                                \
    if (!(__VA_ARGS__)) {                                                             \
      fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #__VA_ARGS__); \
      ++g_failed;                                                                     \
    }                                                                                 \
  } while (0)

namespace {

constexpr uint16_t kDg1 = 0x4905, kAdlS = 0x4680;
const EngineClass kClasses[] = {EngineClass::Render, EngineClass::Copy, EngineClass::Video, EngineClass::VideoEnhance};

XeLpIdentity id_of(uint16_t device) {
  XeLpIdentity id;
  CHECK(identify(kIntelVendor, device, 0, &id));
  return id;
}

const char* name(MemStatus st) { return hardware::intel_mem::mem_status_name(st); }
void report(const char* what, IntelXeLpGt& gt, MemStatus st) {
  if (st != MemStatus::Ok)
    fprintf(stderr, "  %s: %s at %s (%s)\n", what, name(st), xelp_gt_step_name(gt.failed_step()), name(gt.failed_status()));
}

// The GuC and HuC files section 8 names for a part, made by the GuC/HuC unit's image builder (valid CSS images the shim's boot ROM
// accepts).
struct Files {
  std::vector<std::string> names;
  std::vector<std::vector<uint8_t>> data;
  std::vector<MemoryFirmwareSource::Image> images;
  MemoryFirmwareSource source{ArrayView<const MemoryFirmwareSource::Image>()};

  void add(const char* file, std::vector<uint8_t> bytes) {
    names.emplace_back(file);
    data.push_back(std::move(bytes));
    images.clear();
    for (size_t i = 0; i < data.size(); ++i) images.push_back({StringView(names[i].c_str()), ConstByteView(data[i].data(), data[i].size())});
    source = MemoryFirmwareSource(ArrayView<const MemoryFirmwareSource::Image>(images.data(), images.size()));
  }
  void add_for(allocators::IAllocator& allocator, uint16_t device, bool with_huc = true) {
    const intel_uc::UcPlatform p = uc_platform(id_of(device));
    intel_uc::UcFirmware guc(allocator, intel_uc::UcFirmwareKind::Guc);
    guc.select(p, false);
    CHECK(guc.name() != nullptr);
    if (guc.name()) add(guc.name(), drivertest::make_css());
    if (!with_huc) return;
    intel_uc::UcFirmware huc(allocator, intel_uc::UcFirmwareKind::Huc);
    huc.select(p, false);
    CHECK(huc.name() != nullptr);
    if (huc.name()) {
      drivertest::CssSpec spec;
      spec.release = (7u << 16) | (9u << 8) | 3;
      add(huc.name(), huc.candidates().huc_css_inside_cpd ? drivertest::make_huc_cpd(false, spec) : drivertest::make_css(spec));
    }
  }
};

// One machine with its GuC, the files and the GT over them.
struct Rig {
  FakeIntelXeLpMachine m;
  FakeIntelXeLpGuc guc{m};
  Files files;
  uint16_t device;

  explicit Rig(Platform platform, uint16_t dev, bool with_files = true, bool with_huc = true) : m(platform), device(dev) {
    if (platform == Platform::AlderLake) m.gt.set_fuses(0x0, 0x00, 0x1, 0x03, 0x000A);   // 0x4680 is a GT1: two DSS (7.2)
    if (with_files) files.add_for(m.arena, dev, with_huc);
  }
  XeLpGtHardwareConfig config() {
    XeLpGtHardwareConfig c;
    c.identity = id_of(device);
    c.registers = &guc.registers;
    c.gtt = &m.gtt;
    c.config = &m.config;
    c.bar2_bytes = m.dg1 ? m.bar2_bytes : 256 * FakeIntelXeLpMachine::kMiB;
    c.time = &m.gt.rig.time;
    c.allocator = &m.arena;
    c.firmware = &files.source;
    c.uc_ggtt = &guc.ggtt;
    return c;
  }
  bool clean() {
    bool ok = true;
    for (const std::string& v : guc.violations()) fprintf(stderr, "  guc model: %s\n", v.c_str()), ok = false;
    for (const std::string& v : m.regs.violations()) fprintf(stderr, "  registers: %s\n", v.c_str()), ok = false;
    for (const std::string& v : m.gtt.violations()) fprintf(stderr, "  gtt: %s\n", v.c_str()), ok = false;
    return ok;
  }
};

// Everything a GT running under GuC submission shows. `runs` is the number of contexts the GuC has run so far.
void check_guc_running(Rig& r, IntelXeLpGtHardware& hw, uint32_t runs) {
  CHECK(hw.firmware_in_use() && hw.guc_submission() && hw.uc_load_state() == XeLpUcState::Running);
  IntelXeLpUc* uc = hw.uc();
  CHECK(uc != nullptr && uc->state() == XeLpUcState::Running && uc->submission());
  CHECK(hw.engine_count() == 5);
  for (uint32_t i = 0; i < hw.engine_count(); ++i) {
    // Step 12 under GuC submission: the host's part of 7.3 (status page, interrupts, workarounds); the execlist mode is the GuC's.
    const uint32_t base = hw.engine(i).base;
    CHECK(hw.engine_started(i));
    CHECK(r.m.regs.peek(base + 0x80) == hw.status_page_ggtt(i) && hw.status_page_ggtt(i) != 0);
    CHECK((r.m.gt.masked_value(base + 0x29c) & 0x8u) == 0);
  }
  // Step 11 / GuCHuC 7.1 step 6.5: one context per class went through the GuC, none through the execlist port.
  CHECK(r.guc.context_runs() == runs);
  const auto machine_runs = r.m.runs();
  CHECK(machine_runs.size() == runs);
  for (const auto& run : machine_runs) CHECK(run.in_device_memory && run.tail != 0 && run.tail % 8 == 0);
  CHECK(r.guc.registered() == 0);   // every context of run_once was deregistered
  intel_uc::UcGuc* g = uc ? uc->guc() : nullptr;
  CHECK(g != nullptr);
  for (EngineClass c : kClasses) {
    const XeLpDefaultContextReport& rep = hw.default_context_report(xelp_class_index(c));
    CHECK(rep.recorded && rep.status == MemStatus::Ok && rep.check.result == XeLpImageCheck::Ok);
    const ConstByteView image = hw.default_image(c);
    CHECK(image.size() != 0 && image.size() % 4096 == 0);
    if (!g) continue;
    // The ADS holds the start of the kept image, byte for byte.
    const ByteView golden = g->ads().golden_context(xelp_guc_class(c));
    const intel_uc::UcAdsGolden size = xelp_golden_size(hw.identity(), c);
    CHECK(golden.size() == size.context_bytes && golden.size() != 0 && golden.size() <= image.size());
    bool same = golden.size() <= image.size();
    for (uint64_t b = 0; same && b < golden.size(); ++b) same = golden[b] == image[b];
    CHECK(same);
  }
  // The HuC authenticated by the GuC (section 8: DG1 runs the HuC).
  CHECK(uc && uc->huc_authenticated() && uc->huc_state() == intel_uc::UcFirmwareState::Running);
  // Step 15: the GuC's RC (RC_CONTROL bit 18 only) and SLPC in place of the host's RPS.
  CHECK(uc && uc->guc_controls_rc6() && uc->slpc_running());
  CHECK((r.m.regs.peek(0xa090) & (1u << 18)) != 0);
  CHECK(hw.rps_by_slpc() && hw.rps() == nullptr);
  CHECK(!hw.held());
}

// DG1 under GuC submission: bring-up, a full reset, suspend-to-idle, S3 and a kernel batch.
void test_dg1_guc() {
  Rig r(Platform::Dg1, kDg1);
  {
    IntelXeLpGtHardware hw(r.config());
    CHECK(hw.guc_policy() == GucPolicy::GucSubmission);
    CHECK(hw.prepare() == MemStatus::Ok);
    IntelXeLpGt gt(hw);
    const MemStatus st = gt.initialize();
    report("dg1 guc", gt, st);
    CHECK(st == MemStatus::Ok && gt.running());
    check_guc_running(r, hw, 4);
    // Every class once, in engine order: render, copy, video decode, video enhancement (GuC classes 0, 3, 1, 2).
    const std::vector<uint32_t> classes = r.guc.classes_run();
    CHECK(classes.size() == 4 && classes[0] == 0 && classes[1] == 3 && classes[2] == 1 && classes[3] == 2);
    // GuCHuC.md 10.3: four registrations, an enable and a disable each, four deregistrations.
    CHECK(r.guc.count(FakeIntelXeLpGuc::kRegister) == 4 && r.guc.count(FakeIntelXeLpGuc::kModeSet) == 8 &&
          r.guc.count(FakeIntelXeLpGuc::kDeregister) == 4);
    CHECK(r.guc.guc_copies() == 2 && r.guc.huc_copies() == 1);   // the minimal load, then the full one with the HuC first
    // The first image is restore-inhibited (10.2).
    for (const auto& run : r.m.runs()) CHECK(run.restore_inhibit);

    // A kernel batch (13.3) through GuC submission: a context from the video decode default image, no restore inhibit.
    std::vector<uint32_t> batch = {0, 0, 0, 0};
    std::vector<std::vector<uint32_t>> seen;
    r.m.on_batch = [&seen](uint32_t base, const std::vector<uint32_t>& dwords) {
      if (base == FakeIntelXeLpMachine::kVcs0) seen.push_back(dwords);
    };
    const MemStatus kb = gt.run_kernel_batch(EngineClass::Video, ArrayView<const uint32_t>(batch.data(), batch.size()), 500'000);
    CHECK(kb == MemStatus::Ok);
    CHECK(r.guc.context_runs() == 5 && r.guc.registered() == 0);
    CHECK(seen.size() == 1 && seen[0].size() == 5 && seen[0][4] == 0x05000000u);
    CHECK(!r.m.runs().back().restore_inhibit && r.m.runs().back().engine == FakeIntelXeLpMachine::kVcs0);
    r.m.on_batch = nullptr;

    // 15.4: a full reset resets the GuC with the GT; it is reloaded with the kept images (nothing runs again).
    const uint32_t copies = r.guc.guc_copies();
    const MemStatus rec = gt.recover(false);
    report("dg1 recover", gt, rec);
    CHECK(rec == MemStatus::Ok && gt.running());
    CHECK(r.guc.guc_copies() > copies);
    check_guc_running(r, hw, 5);

    // 15.5 suspend-to-idle: the GuC is soft-reset over MMIO, then resumed.
    const size_t soft = r.guc.mmio_count(FakeIntelXeLpGuc::kSoftReset);
    CHECK(gt.suspend(false) == MemStatus::Ok && gt.suspended());
    CHECK(r.guc.mmio_count(FakeIntelXeLpGuc::kSoftReset) == soft + 1);
    const MemStatus resumed = gt.resume();
    report("dg1 resume", gt, resumed);
    CHECK(resumed == MemStatus::Ok && gt.running());
    check_guc_running(r, hw, 5);

    // S3: the GuC is unloaded and loaded again.
    const uint32_t before_s3 = r.guc.guc_copies();
    CHECK(gt.suspend(true) == MemStatus::Ok);
    const MemStatus s3 = gt.resume();
    report("dg1 s3", gt, s3);
    CHECK(s3 == MemStatus::Ok && gt.running() && r.guc.guc_copies() > before_s3);
    check_guc_running(r, hw, 5);

    CHECK(gt.stop() == MemStatus::Ok && !gt.running());
    CHECK(hw.uc() == nullptr || hw.uc()->state() == XeLpUcState::Off);
    CHECK(r.clean());
  }
  CHECK(r.m.arena.live_device_allocations() == 0);
  CHECK(r.guc.ggtt.live() == 0);
}

// A golden context that fails inside the GuC load: the load fails (step 11), nothing is left enabled and no memory is kept.
void test_golden_failures() {
  for (int mode = 0; mode < 4; ++mode) {
    Rig r(Platform::Dg1, kDg1);
    if (mode == 0) r.m.hang = true;              // the context never writes its breadcrumb
    if (mode == 1) r.guc.hold_mode_done = true;  // the enable is never confirmed
    if (mode == 2) r.guc.ban_on_enable = true;   // the GuC resets the context instead of running it
    if (mode == 3) r.guc.hold_dereg = true;      // the deregistration never completes
    {
      IntelXeLpGtHardware hw(r.config());
      CHECK(hw.prepare() == MemStatus::Ok);
      IntelXeLpGt gt(hw);
      const MemStatus st = gt.initialize();
      CHECK(st != MemStatus::Ok && !gt.running());
      CHECK(gt.failed_step() == XeLpGtStep::Firmware);
      CHECK(!hw.firmware_in_use() && !hw.guc_submission());
      for (uint32_t i = 0; i < hw.engine_count(); ++i) CHECK(!hw.engine_started(i));
      CHECK(!hw.held());
      CHECK(r.guc.ggtt.live() == 0);
      if (mode == 0) CHECK(r.guc.context_runs() == 1);   // the render context ran and hung; nothing after it
    }
    CHECK(r.m.arena.live_device_allocations() == 0);
    CHECK(r.guc.ggtt.live() == 0);
  }
}

// Section 8's degraded loads on DG1: without the HuC file the GuC still submits; SLPC that does not start leaves the host's RPS.
void test_degraded() {
  {
    Rig r(Platform::Dg1, kDg1, true, false);
    IntelXeLpGtHardware hw(r.config());
    CHECK(hw.prepare() == MemStatus::Ok);
    IntelXeLpGt gt(hw);
    const MemStatus st = gt.initialize();
    report("dg1 without huc", gt, st);
    CHECK(st == MemStatus::Ok && gt.running() && hw.guc_submission());
    CHECK(hw.uc() && !hw.uc()->huc_authenticated() && r.guc.huc_copies() == 0);
    CHECK(gt.stop() == MemStatus::Ok);
  }
  {
    Rig r(Platform::Dg1, kDg1);
    r.guc.slpc_runs = false;
    IntelXeLpGtHardware hw(r.config());
    CHECK(hw.prepare() == MemStatus::Ok);
    IntelXeLpGt gt(hw);
    const MemStatus st = gt.initialize();
    report("dg1 without slpc", gt, st);
    CHECK(st == MemStatus::Ok && gt.running() && hw.guc_submission());
    CHECK(hw.uc() && !hw.uc()->slpc_running() && !hw.rps_by_slpc() && hw.rps() != nullptr);
    CHECK(gt.stop() == MemStatus::Ok);
  }
  {
    Rig r(Platform::Dg1, kDg1);
    r.guc.huc_auth_fails = true;
    IntelXeLpGtHardware hw(r.config());
    CHECK(hw.prepare() == MemStatus::Ok);
    IntelXeLpGt gt(hw);
    const MemStatus st = gt.initialize();
    report("dg1 huc not authenticated", gt, st);
    CHECK(st == MemStatus::Ok && gt.running() && hw.guc_submission());
    CHECK(hw.uc() && !hw.uc()->huc_authenticated());
    CHECK(gt.stop() == MemStatus::Ok);
  }
}

// Alder Lake S: the GuC is loaded for the HuC only; the engines stay on execlists, the images are recorded on the CSB, the host runs RC6
// and RPS, and the GuC runs no context.
void test_alder_lake_s_huc() {
  Rig r(Platform::AlderLake, kAdlS);
  {
    IntelXeLpGtHardware hw(r.config());
    CHECK(hw.guc_policy() == GucPolicy::HucAuthOnly);
    CHECK(hw.prepare() == MemStatus::Ok);
    IntelXeLpGt gt(hw);
    const MemStatus st = gt.initialize();
    report("alder lake s", gt, st);
    CHECK(st == MemStatus::Ok && gt.running());
    CHECK(hw.firmware_in_use() && !hw.guc_submission() && hw.uc() && hw.uc()->huc_authenticated());
    CHECK(!hw.uc()->slpc_running() && !hw.rps_by_slpc() && hw.rps() != nullptr);
    CHECK(r.guc.context_runs() == 0 && r.guc.count(FakeIntelXeLpGuc::kRegister) == 0 && r.m.runs().size() == 4);
    for (uint32_t i = 0; i < hw.engine_count(); ++i) CHECK((r.m.gt.masked_value(hw.engine(i).base + 0x29c) & 0x8u) != 0);
    // The ADS carries no golden image (the GuC schedules nothing).
    if (intel_uc::UcGuc* g = hw.uc()->guc())
      for (EngineClass c : kClasses) CHECK(g->ads().golden_context(xelp_guc_class(c)).size() == 0);
    CHECK(gt.stop() == MemStatus::Ok);
    CHECK(r.clean());
  }
  CHECK(r.m.arena.live_device_allocations() == 0);
}

}  // namespace

int main() {
  test_dg1_guc();
  test_golden_failures();
  test_degraded();
  test_alder_lake_s_huc();
  if (g_failed) {
    printf("IntelXeLpGucTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelXeLpGucTest: all passed\n");
  return 0;
}
