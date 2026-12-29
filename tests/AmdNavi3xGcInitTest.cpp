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

// Host test of the GC init sequence of Navi3x.md 7.3 (D10): the step plan per load type, the sequencer's undo on a failure at every step,
// suspend and resume, the GC block inside AmdCore's bring-up sequencer, and the register work of the steps (AmdNavi3xGcSteps) end to end
// for a PSP load with RS64 firmware on a register model of the GC block, with the failure of each later step undoing the earlier ones.
#include <stdio.h>
#include <string>
#include <vector>
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xGcSteps.hpp"
#include "RegisterModel.hpp"

using namespace hardware;
using namespace hardware::amd_navi3x;
using drivertest::FakeDriverTime;
using drivertest::RegisterModel;
namespace gc = hardware::amd_navi3x::reg::gc;
namespace hub = hardware::amd_navi3x::reg::hub;
using amd_core::FirmwareLoadMethod;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

std::vector<GcStep> steps_of(const GcStepPlan& plan) { return std::vector<GcStep>(plan.steps, plan.steps + plan.count); }

void test_plans() {
  GcStepPlan plan;
  // PSP load, RS64, a discrete chip on NBIO 4.3 (Navi 31): every step of 7.3 that applies, in order.
  GcInitOptions psp;
  psp.load = FirmwareLoadMethod::kPsp;
  psp.cp = CpArchitecture::kRs64;
  psp.nbio = NbioModel::kNbio43;
  CHECK(plan_gc_init(psp, &plan));
  CHECK(steps_of(plan) == (std::vector<GcStep>{GcStep::kBootloadWait, GcStep::kAddrConfig, GcStep::kRs64Start, GcStep::kGfxHub,
                                                GcStep::kGolden, GcStep::kConstants, GcStep::kCpDoorbellRouting, GcStep::kRlcResume,
                                                GcStep::kGuiIdleOff, GcStep::kCpDoorbellRanges, GcStep::kCpUnhalt, GcStep::kKiq,
                                                GcStep::kMapQueues, GcStep::kRingTests, GcStep::kImuVersion, GcStep::kInterrupts}));
  // The same with the IMU version known and F32: no step 5, no step 15.
  psp.cp = CpArchitecture::kF32;
  psp.imu_version_known = true;
  CHECK(plan_gc_init(psp, &plan));
  CHECK(!plan.contains(GcStep::kRs64Start) && !plan.contains(GcStep::kImuVersion) && plan.contains(GcStep::kBootloadWait));
  // Backdoor auto-load on an APU (NBIO 7.7): the auto-load, the caches, the SMU firmware with power management, step 10 for RS64, no S2A
  // routing and no GUI-idle step (APU).
  GcInitOptions backdoor;
  backdoor.load = FirmwareLoadMethod::kRlcBackdoorAuto;
  backdoor.apu = true;
  backdoor.nbio = NbioModel::kNbio77;
  CHECK(plan_gc_init(backdoor, &plan));
  CHECK(steps_of(plan) == (std::vector<GcStep>{GcStep::kBackdoorAutoload, GcStep::kCpCaches, GcStep::kAddrConfig, GcStep::kGfxHub,
                                                GcStep::kGolden, GcStep::kSmuFirmware, GcStep::kConstants, GcStep::kCpArchitecture,
                                                GcStep::kRlcResume, GcStep::kCpDoorbellRanges, GcStep::kCpUnhalt, GcStep::kKiq,
                                                GcStep::kMapQueues, GcStep::kRingTests, GcStep::kImuVersion, GcStep::kInterrupts}));
  backdoor.power_management = false;
  CHECK(plan_gc_init(backdoor, &plan) && !plan.contains(GcStep::kSmuFirmware));
  // Direct load: the IMU through registers only with power management; the CP images in step 14.2; no boot-load wait.
  GcInitOptions direct;
  direct.load = FirmwareLoadMethod::kDirect;
  direct.cp = CpArchitecture::kF32;
  CHECK(plan_gc_init(direct, &plan));
  CHECK(plan.contains(GcStep::kImuDirect) && plan.contains(GcStep::kCpDirectLoad) && plan.contains(GcStep::kSmuFirmware));
  CHECK(!plan.contains(GcStep::kBootloadWait) && !plan.contains(GcStep::kCpArchitecture) && !plan.contains(GcStep::kRs64Start));
  direct.power_management = false;
  CHECK(plan_gc_init(direct, &plan) && !plan.contains(GcStep::kImuDirect) && plan.contains(GcStep::kSmuFirmware));
  // The SMU load method is no GC 11 load type.
  GcInitOptions smu;
  smu.load = FirmwareLoadMethod::kSmu;
  CHECK(!plan_gc_init(smu, &plan) && plan.count == 0);
  CHECK(!plan_gc_init(psp, nullptr));
  CHECK(std::string(gc_step_name(GcStep::kRlcResume)) == "rlc-resume" && std::string(gc_step_name(GcStep::kCount)) == "none");
}

// Records every run and undo; fails the step `fail_at` (by plan index, counted over all runs) once.
struct RecordingSteps final : IGcInitSteps {
  std::vector<std::string> log;
  int fail_at = -1;
  int runs = 0;
  bool run(GcStep step) override {
    log.push_back(std::string("run ") + gc_step_name(step));
    return runs++ != fail_at;
  }
  void undo(GcStep step) override { log.push_back(std::string("undo ") + gc_step_name(step)); }
};

GcStepPlan psp_plan() {
  GcInitOptions o;
  o.nbio = NbioModel::kNbio43;
  GcStepPlan plan;
  (void)plan_gc_init(o, &plan);
  return plan;
}

void test_sequencer_failure_at_every_step() {
  const GcStepPlan plan = psp_plan();
  for (uint32_t fail = 0; fail < plan.count; ++fail) {
    RecordingSteps steps;
    steps.fail_at = static_cast<int>(fail);
    AmdNavi3xGcInit init(plan, steps);
    const GcInitResult r = init.init();
    CHECK(!r.ok && r.failed == plan.steps[fail]);
    CHECK(init.steps_done() == 0 && !init.initialised());
    // Runs 0..fail, then the undos of 0..fail-1 in reverse.
    std::vector<std::string> want;
    for (uint32_t i = 0; i <= fail; ++i) want.push_back(std::string("run ") + gc_step_name(plan.steps[i]));
    for (uint32_t i = fail; i > 0; --i) want.push_back(std::string("undo ") + gc_step_name(plan.steps[i - 1]));
    CHECK(steps.log == want);
    // A second attempt starts from the beginning and succeeds.
    steps.log.clear();
    CHECK(init.init().ok && init.initialised() && steps.log.size() == plan.count);
  }
}

void test_sequencer_lifecycle() {
  const GcStepPlan plan = psp_plan();
  RecordingSteps steps;
  AmdNavi3xGcInit init(plan, steps);
  CHECK(!init.suspend());                       // nothing to suspend
  CHECK(!init.resume().ok);                     // nor to resume
  CHECK(init.init().ok && init.initialised());
  CHECK(!init.init().ok);                       // already up: refused, nothing run
  CHECK(steps.log.size() == plan.count);
  // Suspend undoes the whole list in reverse; resume runs it again.
  steps.log.clear();
  CHECK(init.suspend() && init.suspended() && !init.initialised());
  CHECK(steps.log.size() == plan.count && steps.log.front() == std::string("undo ") + gc_step_name(plan.steps[plan.count - 1]));
  CHECK(!init.suspend());
  steps.log.clear();
  CHECK(init.resume().ok && !init.suspended() && init.initialised());
  CHECK(steps.log.size() == plan.count && steps.log.front() == std::string("run ") + gc_step_name(plan.steps[0]));
  // A resume that fails part-way undoes what it got to and stays suspended (a later resume may try again).
  CHECK(init.suspend());
  steps.log.clear();
  steps.runs = 0;
  steps.fail_at = 3;
  const GcInitResult r = init.resume();
  CHECK(!r.ok && r.failed == plan.steps[3] && init.suspended() && init.steps_done() == 0);
  CHECK(steps.log.size() == 4 + 3);
  steps.fail_at = -1;
  CHECK(init.resume().ok && init.initialised());
  // fini undoes everything once; a second fini does nothing.
  steps.log.clear();
  init.fini();
  CHECK(steps.log.size() == plan.count && init.steps_done() == 0);
  steps.log.clear();
  init.fini();
  CHECK(steps.log.empty());
  // An empty plan is refused.
  GcStepPlan empty;
  AmdNavi3xGcInit none(empty, steps);
  CHECK(!none.init().ok);
}

// --- the GC block inside AmdCore's bring-up sequencer ----------------------------------------------------------------------------------

struct Events {
  std::vector<std::string> lines;
  void add(const std::string& s) { lines.push_back(s); }
  bool has(const std::string& s) const {
    for (const std::string& l : lines) {
      if (l == s) return true;
    }
    return false;
  }
};

struct FakeBlock final : amd_core::IAmdBlock {
  amd_core::BlockGroup g;
  const char* name;
  Events& events;
  bool fail_resume = false;
  FakeBlock(amd_core::BlockGroup group, const char* n, Events& e) : g(group), name(n), events(e) {}
  amd_core::BlockGroup group() const override { return g; }
  bool sw_init() override { return true; }
  bool hw_init() override {
    events.add(std::string(name) + " hw_init");
    return true;
  }
  bool late_init() override { return true; }
  void set_clock_gating(bool) override {}
  void set_power_gating(bool) override {}
  bool suspend() override {
    events.add(std::string(name) + " suspend");
    return true;
  }
  bool resume() override {
    events.add(std::string(name) + " resume");
    return !fail_resume;
  }
  void hw_fini() override { events.add(std::string(name) + " hw_fini"); }
  void sw_fini() override {}
};

struct Platform final : amd_core::IBringUpPlatform {
  bool allocate_mc_scratch_page() override { return true; }
  bool after_gmc_hw_init() override { return true; }
  bool create_ib_pools() override { return true; }
  bool allocate_firmware_buffer() override { return true; }
  bool load_smu_firmware() override { return true; }
  bool finish_init() override { return true; }
  bool record_reset_magic() override { return true; }
  bool restore_partition_mode() override { return true; }
  void undo_gmc_steps() override {}
};

struct BlockServices final : IGcBlockServices {
  Events& events;
  explicit BlockServices(Events& e) : events(e) {}
  bool sw_init() override {
    events.add("gc sw_init");
    return true;
  }
  void sw_fini() override { events.add("gc sw_fini"); }
  bool late_init() override { return true; }
  void set_clock_gating(bool enable) override { events.add(enable ? "gc cg on" : "gc cg off"); }
  void set_power_gating(bool enable) override { events.add(enable ? "gc pg on" : "gc pg off"); }
};

void test_in_core_bring_up() {
  Events events;
  FakeBlock common(amd_core::BlockGroup::kCommon, "common", events), gmc(amd_core::BlockGroup::kGmc, "gmc", events),
      ih(amd_core::BlockGroup::kIh, "ih", events), psp(amd_core::BlockGroup::kPsp, "psp", events),
      sdma(amd_core::BlockGroup::kSdma, "sdma", events);
  const GcStepPlan plan = psp_plan();
  RecordingSteps steps;
  AmdNavi3xGcInit init(plan, steps);
  BlockServices services(events);
  AmdNavi3xGfxBlock gfx(init, services);
  CHECK(gfx.group() == amd_core::BlockGroup::kGc);
  amd_core::IAmdBlock* const blocks[] = {&common, &gmc, &ih, &psp, &gfx, &sdma};
  Platform platform;
  amd_core::AmdCoreBringUp bring_up(ArrayView<amd_core::IAmdBlock* const>(blocks, 6), platform, true, false);
  CHECK(bring_up.init().ok);
  CHECK(init.initialised() && bring_up.hw_done(4));
  CHECK(bring_up.late_init().ok && events.has("gc cg on") && events.has("gc pg on"));
  // Suspend: gating off, then the GC list undone; resume runs it again after the firmware.
  steps.log.clear();
  CHECK(bring_up.suspend().ok && init.suspended());
  CHECK(events.has("gc pg off") && events.has("gc cg off"));
  CHECK(steps.log.size() == plan.count && steps.log.front().rfind("undo ", 0) == 0);
  steps.log.clear();
  CHECK(bring_up.resume().ok && init.initialised() && steps.log.size() == plan.count);
  bring_up.fini();
  CHECK(init.steps_done() == 0 && events.has("gc sw_fini"));

  // A GC step failing in phase 2: the sequencer names the GC block, the GC list is undone, SDMA never started.
  Events e2;
  FakeBlock c2(amd_core::BlockGroup::kCommon, "common", e2), s2(amd_core::BlockGroup::kSdma, "sdma", e2);
  RecordingSteps failing;
  failing.fail_at = 5;
  AmdNavi3xGcInit init2(plan, failing);
  BlockServices services2(e2);
  AmdNavi3xGfxBlock gfx2(init2, services2);
  amd_core::IAmdBlock* const blocks2[] = {&c2, &gfx2, &s2};
  amd_core::AmdCoreBringUp bring_up2(ArrayView<amd_core::IAmdBlock* const>(blocks2, 3), platform, true, false);
  const amd_core::BringUpResult r = bring_up2.init();
  CHECK(!r.ok && r.stage == amd_core::BringUpStage::kHwInitPhase2 && r.block == 1);
  CHECK(init2.steps_done() == 0 && !e2.has("sdma hw_init"));
  CHECK(failing.log.size() == 6 + 5);
  bring_up2.fini();
  CHECK(e2.has("common hw_fini") && !e2.has("sdma hw_fini"));
}

// --- the register work, PSP load with RS64 on Navi 31 ----------------------------------------------------------------------------------

constexpr uint64_t kBarBytes = 0x100000;
uint64_t at(reg::Reg r) { return reg::gc_byte(r); }

struct Hdp final : IHdpFlush {
  int calls = 0;
  bool flush_hdp() override {
    ++calls;
    return true;
  }
};

struct Host final : IGcInitHost {
  std::vector<std::string> log;
  bool smu = true, kiq = true, map = true, rings = true;
  bool load_smu_firmware() override {
    log.push_back("smu");
    return smu;
  }
  bool start_kiq() override {
    log.push_back("kiq");
    return kiq;
  }
  void stop_kiq() override { log.push_back("stop kiq"); }
  bool map_kernel_queues() override {
    log.push_back("map");
    return map;
  }
  void unmap_kernel_queues() override { log.push_back("unmap"); }
  bool test_rings() override {
    log.push_back("rings");
    return rings;
  }
};

HubEnableConfig hub_config() {
  HubEnableConfig c;
  c.fb_start = 0x0000008000000000ull;
  c.fb_end = 0x00000083FFFFFFFFull;
  c.gart_pde = 0x0000008000100001ull;
  c.gart_start = 0x00007FFF00000000ull;
  c.gart_end = 0x00007FFF1FFFFFFFull;
  c.scratch_page = 0x0000000123456000ull;
  c.dummy_page_bus = 0x00000ABCDEF01000ull;
  c.geometry.levels = 4;
  c.geometry.page_table_depth = 3;
  c.geometry.max_pfn = uint64_t{1} << 36;
  return c;
}

struct Rig {
  RegisterModel mmio{"gc", kBarBytes};
  FakeDriverTime time;
  Hdp hdp;
  Host host;
  const ChipInfo* chip = chip_info(IpVersion{11, 0, 0});
  AmdNavi3xGc g{mmio, reg::GcHeader::Gc1100};
  AmdNavi3xHub gfxhub{mmio, gfxhub_table(reg::GcHeader::Gc1100), HubKind::kGfx, ArrayView<const uint32_t>(reg::kGcSegmentBase, 2)};
  HubEnableConfig hub = hub_config();
  GcStepInputs in;
  Rig() {
    in.chip = chip;
    in.gc = IpVersion{11, 0, 0};
    in.load = FirmwareLoadMethod::kPsp;
    in.cp = CpArchitecture::kRs64;
    in.limits = GcLimits{6, 2, 4, 10};
    in.gfx_pipes = 1;
    in.pfp_start = 0x10000;
    in.me_start = 0x20000;
    in.mec_start = 0x30000;
    in.gfxhub = &gfxhub;
    in.hub_config = &hub;
    in.hdp = &hdp;
    in.rlc.load = FirmwareLoadMethod::kPsp;
    in.rlc.csb_gpu = 0x0000008000200000ull;
    in.rlc.csb_bytes = 0x1000;
    in.interrupts.gfx_pipes = 1;
    in.interrupts.sdma_instances = 2;
    // The GC is powered and the PSP loaded the firmware: CP_STAT idle, BOOTLOAD_COMPLETE set; GB_ADDR_CONFIG as the firmware left it.
    mmio.poke(at(gc::RlcRlcsBootloadStatus::at(reg::GcHeader::Gc1100)), 0x80000000);
    mmio.poke(at(gc::GbAddrConfig::at(reg::GcHeader::Gc1100)), 0x00000544);
    // Every invalidation engine acknowledges and every semaphore is free.
    const hub::HubTable& t = gfxhub_table(reg::GcHeader::Gc1100);
    for (uint32_t e = 0; e < kInvalidationEngines; ++e) {
      mmio.poke(hub_at(t.eng0_ack, e * gfxhub.engine_stride()), 0xFFFF);
      if (t.eng0_sem.present) mmio.poke(hub_at(t.eng0_sem, e * gfxhub.engine_stride()), 1);
    }
  }
  uint64_t hub_at(hub::HubReg r, uint32_t extra = 0) const { return (uint64_t{reg::kGcSegmentBase[r.segment]} + r.index + extra) * 4; }
};

void test_psp_rs64_end_to_end() {
  Rig rig;
  AmdNavi3xGcSteps steps(rig.g, rig.time, rig.in, rig.host);
  const GcInitOptions options = steps.options(true, true, false);
  CHECK(options.load == FirmwareLoadMethod::kPsp && !options.apu && options.nbio == NbioModel::kUnknown);
  GcStepPlan plan;
  CHECK(plan_gc_init(options, &plan));
  CHECK(!plan.contains(GcStep::kCpDoorbellRouting));   // no NBIO object given: the S2A step is not planned
  AmdNavi3xGcInit init(plan, steps);
  const GcInitResult r = init.init();
  CHECK(r.ok);
  CHECK(rig.host.log == (std::vector<std::string>{"kiq", "map", "rings"}));
  CHECK(!rig.g.faulted() && rig.mmio.violations().empty());
  // Step 4.
  CHECK(steps.facts().addr_config.raw == 0x00000544 && steps.facts().fixed.sc_hiz_tile_fifo_size == 0);
  // Step 5: the program counters (start >> 2).
  CHECK(rig.mmio.writes_to(at(gc::CpPfpPrgrmCntrStart::at(reg::GcHeader::Gc1100))).size() >= 1);
  // Step 6: the GFXHUB enabled with context 0 on, and the HDP flushed.
  const hub::HubTable& t = gfxhub_table(reg::GcHeader::Gc1100);
  CHECK(rig.mmio.peek(rig.hub_at(t.context0_cntl)) & 1);
  CHECK(rig.hdp.calls >= 1);
  // Step 12 (PSP): the CSB published.
  CHECK(rig.mmio.peek(at(gc::RlcCsibAddrLo::at(reg::GcHeader::Gc1100))) == 0x00200000);
  CHECK(rig.mmio.peek(at(gc::RlcCsibAddrHi::at(reg::GcHeader::Gc1100))) == 0x80);
  CHECK(rig.mmio.peek(at(gc::RlcCsibLength::at(reg::GcHeader::Gc1100))) == 0x1000);
  // Step 14.3: the doorbell ranges of 4.1.
  CHECK(rig.mmio.peek(at(gc::CpRbDoorbellRangeLower::at(reg::GcHeader::Gc1100))) == (0x08Bu * 2) << 2);
  CHECK(rig.mmio.peek(at(gc::CpRbDoorbellRangeUpper::at(reg::GcHeader::Gc1100))) == (0x0FFu * 2) << 2);
  CHECK(rig.mmio.peek(at(gc::CpMecDoorbellRangeLower::at(reg::GcHeader::Gc1100))) == 0);
  CHECK(rig.mmio.peek(at(gc::CpMecDoorbellRangeUpper::at(reg::GcHeader::Gc1100))) == (0x08Au * 2) << 2);
  // The ranges come after the RLC resume and before the interrupts (7.3 order).
  CHECK(rig.mmio.wrote_in_order({{at(gc::RlcCsibLength::at(reg::GcHeader::Gc1100)), 0x1000},
                                 {at(gc::CpRbDoorbellRangeLower::at(reg::GcHeader::Gc1100)), (0x08Bu * 2) << 2}}));
  // Step 16: the privileged-register interrupt of ring 0 on.
  CHECK(gc::CpIntCntlRing0::kPrivRegIntEnable.take(rig.mmio.peek(at(gc::CpIntCntlRing0::at(reg::GcHeader::Gc1100)))) == 1);

  // Suspend undoes the hub, the queues, the KIQ and the interrupts; resume brings everything back.
  rig.host.log.clear();
  CHECK(init.suspend());
  CHECK(rig.host.log == (std::vector<std::string>{"unmap", "stop kiq"}));
  CHECK((rig.mmio.peek(rig.hub_at(t.context0_cntl)) & 1) == 0);
  CHECK(gc::CpIntCntlRing0::kPrivRegIntEnable.take(rig.mmio.peek(at(gc::CpIntCntlRing0::at(reg::GcHeader::Gc1100)))) == 0);
  rig.host.log.clear();
  CHECK(init.resume().ok);
  CHECK(rig.host.log == (std::vector<std::string>{"kiq", "map", "rings"}));
  CHECK(rig.mmio.peek(rig.hub_at(t.context0_cntl)) & 1);
  init.fini();
}

// The ring test failing: the queues unmapped, the KIQ stopped, the engines halted again, the hub disabled; the interrupts never enabled.
void test_late_failure_undoes() {
  Rig rig;
  rig.host.rings = false;
  AmdNavi3xGcSteps steps(rig.g, rig.time, rig.in, rig.host);
  GcStepPlan plan;
  CHECK(plan_gc_init(steps.options(true, true, false), &plan));
  AmdNavi3xGcInit init(plan, steps);
  const GcInitResult r = init.init();
  CHECK(!r.ok && r.failed == GcStep::kRingTests);
  CHECK(rig.host.log == (std::vector<std::string>{"kiq", "map", "rings", "unmap", "stop kiq"}));
  const hub::HubTable& t = gfxhub_table(reg::GcHeader::Gc1100);
  CHECK((rig.mmio.peek(rig.hub_at(t.context0_cntl)) & 1) == 0);
  CHECK(gc::CpIntCntlRing0::kPrivRegIntEnable.take(rig.mmio.peek(at(gc::CpIntCntlRing0::at(reg::GcHeader::Gc1100)))) == 0);
  // The MEC halted again (RS64: MEC_HALT set).
  CHECK(gc::CpMecRs64Cntl::kMecHalt.take(rig.mmio.peek(at(gc::CpMecRs64Cntl::at(reg::GcHeader::Gc1100)))) == 1);
}

// Early failures: the boot-load never completes (time-out), the GC answers all-ones, an input is missing.
void test_early_failures() {
  {
    Rig rig;
    rig.mmio.poke(at(gc::RlcRlcsBootloadStatus::at(reg::GcHeader::Gc1100)), 0);
    AmdNavi3xGcSteps steps(rig.g, rig.time, rig.in, rig.host);
    GcStepPlan plan;
    CHECK(plan_gc_init(steps.options(true, true, false), &plan));
    AmdNavi3xGcInit init(plan, steps);
    const GcInitResult r = init.init();
    CHECK(!r.ok && r.failed == GcStep::kBootloadWait && steps.facts().load_error == LoadError::Timeout);
    CHECK(rig.time.total_delay_us() >= kUsecTimeoutUs && rig.host.log.empty());
  }
  {
    Rig rig;
    rig.mmio.poke(at(gc::GbAddrConfig::at(reg::GcHeader::Gc1100)), 0xFFFFFFFF);
    AmdNavi3xGcSteps steps(rig.g, rig.time, rig.in, rig.host);
    GcStepPlan plan;
    CHECK(plan_gc_init(steps.options(true, true, false), &plan));
    AmdNavi3xGcInit init(plan, steps);
    CHECK(init.init().failed == GcStep::kAddrConfig);
  }
  {
    Rig rig;
    rig.in.hub_config = nullptr;
    AmdNavi3xGcSteps steps(rig.g, rig.time, rig.in, rig.host);
    GcStepPlan plan;
    CHECK(plan_gc_init(steps.options(true, true, false), &plan));
    AmdNavi3xGcInit init(plan, steps);
    CHECK(init.init().failed == GcStep::kGfxHub && steps.facts().hub_status == HubStatus::kBadConfig);
  }
  {
    // The S2A routing step planned (NBIO 4.3) without an NBIO object: refused at that step.
    Rig rig;
    AmdNavi3xGcSteps steps(rig.g, rig.time, rig.in, rig.host);
    GcInitOptions o = steps.options(true, true, false);
    o.nbio = NbioModel::kNbio43;
    GcStepPlan plan;
    CHECK(plan_gc_init(o, &plan));
    AmdNavi3xGcInit init(plan, steps);
    const GcInitResult r = init.init();
    CHECK(!r.ok && r.failed == GcStep::kCpDoorbellRouting);
    const hub::HubTable& t = gfxhub_table(reg::GcHeader::Gc1100);
    CHECK((rig.mmio.peek(rig.hub_at(t.context0_cntl)) & 1) == 0);   // the hub enabled in step 6 is disabled again
  }
  {
    // Backdoor and direct steps without their images refuse with NotApplicable.
    Rig rig;
    AmdNavi3xGcSteps steps(rig.g, rig.time, rig.in, rig.host);
    CHECK(!steps.run(GcStep::kBackdoorAutoload) && steps.facts().load_error == LoadError::NotApplicable);
    CHECK(!steps.run(GcStep::kImuDirect) && !steps.run(GcStep::kCpCaches) && !steps.run(GcStep::kCpDirectLoad));
    CHECK(!steps.run(GcStep::kCount));
    rig.host.smu = false;
    CHECK(!steps.run(GcStep::kSmuFirmware));
  }
}

}  // namespace

int main() {
  test_plans();
  test_sequencer_failure_at_every_step();
  test_sequencer_lifecycle();
  test_in_core_bring_up();
  test_psp_rs64_end_to_end();
  test_late_failure_undoes();
  test_early_failures();
  if (g_failed) {
    printf("AmdNavi3xGcInitTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdNavi3xGcInitTest: all passed\n");
  return 0;
}
