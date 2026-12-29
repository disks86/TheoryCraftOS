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

// The hardware steps of the Xe-LP bring-up (docs/Hardware/Intel/Gen12XeLP.md 7.1, 15.4, 15.5) run by IntelXeLpGt on the whole-GPU model
// of FakeIntelXeLpMachine.hpp: Tiger Lake and DG1 come up with every engine started in execlist mode and one default context image per
// engine class recorded by the hardware (submitted with restore inhibit, completed on the CSB, checked against 10.2); a GT a previous
// owner left running is reset first; a DG1 whose PCODE never initialises is deferred; a default context that hangs or is preempted, an
// allocation that fails at any point and a device that stops answering each fail the bring-up with nothing left enabled and no memory
// kept; suspend and resume (15.5) and a full reset (15.4) bring the engines back.
#include <stdio.h>
#include "FakeIntelXeLpMachine.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen12XeLP/IntelXeLpGt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen12XeLP/IntelXeLpGtHardware.hpp"

using namespace hardware;
using namespace hardware::intel_xelp;
using drivertest::FakeIntelXeLpMachine;
using hardware::intel_mem::EngineClass;
using hardware::intel_mem::MemStatus;
using hardware::intel_mem::Platform;

static int g_failed = 0;
#define CHECK(...)                                                              \
  do {                                                                          \
    if (!(__VA_ARGS__)) {                                                       \
      fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #__VA_ARGS__); \
      ++g_failed;                                                               \
    }                                                                           \
  } while (0)

namespace {

XeLpIdentity id_of(uint16_t device) {
  XeLpIdentity id;
  CHECK(identify(kIntelVendor, device, 0, &id));
  return id;
}

XeLpGtHardwareConfig config_of(FakeIntelXeLpMachine& m, uint16_t device) {
  XeLpGtHardwareConfig c;
  c.identity = id_of(device);
  c.registers = &m.regs;
  c.gtt = &m.gtt;
  c.config = &m.config;
  c.bar2_bytes = m.dg1 ? m.bar2_bytes : 256 * FakeIntelXeLpMachine::kMiB;
  c.time = &m.gt.rig.time;
  c.allocator = &m.arena;
  return c;
}

const char* name(MemStatus st) { return hardware::intel_mem::mem_status_name(st); }

void report(const char* what, IntelXeLpGt& gt, MemStatus st) {
  if (st != MemStatus::Ok)
    fprintf(stderr, "  %s: %s at %s (%s)\n", what, name(st), xelp_gt_step_name(gt.failed_step()), name(gt.failed_status()));
}

const EngineClass kClasses[] = {EngineClass::Render, EngineClass::Copy, EngineClass::Video, EngineClass::VideoEnhance};

// Everything a running GT shows on the model.
void check_running(FakeIntelXeLpMachine& m, IntelXeLpGtHardware& hw, uint32_t runs_before) {
  CHECK(hw.engine_count() == 5);
  for (uint32_t i = 0; i < hw.engine_count(); ++i) {
    CHECK(hw.engine_started(i));
    // 7.3: execlist mode on, the status page in the GGTT and HWS_PGA pointing at it.
    const uint32_t base = hw.engine(i).base;
    CHECK((m.gt.masked_value(base + 0x29c) & 0x8u) != 0);
    CHECK(m.regs.peek(base + 0x80) == hw.status_page_ggtt(i) && hw.status_page_ggtt(i) != 0);
  }
  // 7.1 step 14: one default context per class, run with restore inhibit from device memory, recorded and checked.
  const auto runs = m.runs();
  CHECK(runs.size() == runs_before + 4);
  for (uint32_t i = runs_before; i < runs.size(); ++i) {
    CHECK(runs[i].restore_inhibit && runs[i].in_device_memory);
    CHECK(runs[i].tail != 0 && runs[i].tail % 8 == 0);   // the context workarounds (or two MI_NOOPs), qword aligned
  }
  for (EngineClass c : kClasses) {
    const XeLpDefaultContextReport& r = hw.default_context_report(xelp_class_index(c));
    CHECK(r.recorded && r.status == MemStatus::Ok && r.check.result == XeLpImageCheck::Ok);
    // The engine part of the image (10.4.4): whole pages, the render image several.
    const uint64_t bytes = hw.default_image(c).size();
    CHECK(bytes != 0 && bytes % 4096 == 0 && (c != EngineClass::Render || bytes > 4096));
  }
  // 7.1 step 15: RC6 enabled (RC_CONTROL bit 18), RPS running.
  CHECK((m.regs.peek(0xa090) & (1u << 18)) != 0);
  CHECK(hw.rps() != nullptr);
  CHECK(!hw.held());   // the bring-up's hold ends with it
}

void test_tiger_lake() {
  FakeIntelXeLpMachine m(Platform::TigerLake);
  {
    IntelXeLpGtHardware hw(config_of(m, 0x9a49));
    CHECK(hw.prepare() == MemStatus::Ok);
    IntelXeLpGt gt(hw);
    const MemStatus st = gt.initialize();
    report("tiger lake", gt, st);
    CHECK(st == MemStatus::Ok && gt.running() && !gt.reset_at_start());
    check_running(m, hw, 0);
    // The engines were idle: no reset at start (7.1 step 5), and the ring table programmed (15.3).
    CHECK(m.gdrst_writes() == 0);
    CHECK(!m.ring_table().empty());
    CHECK(!hw.engines_running());
    // A second bring-up after stop records the images again.
    CHECK(gt.stop() == MemStatus::Ok && !gt.running());
    for (uint32_t i = 0; i < hw.engine_count(); ++i) CHECK(!hw.engine_started(i));
    CHECK(!hw.held());
    const MemStatus again = gt.initialize();
    report("again", gt, again);
    CHECK(again == MemStatus::Ok);
    check_running(m, hw, 4);
    CHECK(gt.stop() == MemStatus::Ok);
  }
  CHECK(m.arena.live_device_allocations() == 0);
  CHECK(m.regs.violations().empty() && m.gtt.violations().empty());
}

// 7.1 step 5: an engine a previous owner left with work in its ring is reset before anything else is programmed.
void test_left_running() {
  FakeIntelXeLpMachine m(Platform::TigerLake);
  m.leave_running(FakeIntelXeLpMachine::kBlitter);
  {
    IntelXeLpGtHardware hw(config_of(m, 0x9a49));
    CHECK(hw.prepare() == MemStatus::Ok);
    CHECK(hw.forcewake_hold() == MemStatus::Ok && hw.read_fuses() == MemStatus::Ok);
    CHECK(hw.engines_running());
    hw.forcewake_release();
    IntelXeLpGt gt(hw);
    const MemStatus st = gt.initialize();
    report("left running", gt, st);
    CHECK(st == MemStatus::Ok && gt.reset_at_start());
    CHECK(m.gdrst_writes() >= 1);
    // Execlist status alone (a context active) also counts.
    CHECK(gt.stop() == MemStatus::Ok);
  }
  {
    FakeIntelXeLpMachine m2(Platform::TigerLake);
    m2.regs.poke(FakeIntelXeLpMachine::kVecs0 + 0x234, 1u << 7);
    IntelXeLpGtHardware hw(config_of(m2, 0x9a49));
    CHECK(hw.prepare() == MemStatus::Ok);
    CHECK(hw.engines_running());   // nothing read yet: assumed running
    CHECK(hw.forcewake_hold() == MemStatus::Ok && hw.read_fuses() == MemStatus::Ok);
    CHECK(hw.engines_running());
    m2.regs.poke(FakeIntelXeLpMachine::kVecs0 + 0x234, 0);
    CHECK(!hw.engines_running());
    // A ring valid but empty (head == tail) is idle.
    m2.regs.poke(FakeIntelXeLpMachine::kRender + 0x3c, 1);
    CHECK(!hw.engines_running());
    hw.forcewake_release();
  }
  CHECK(m.arena.live_device_allocations() == 0);
}

void test_dg1() {
  FakeIntelXeLpMachine m(Platform::Dg1);
  {
    // Section 8 runs DG1 with GuC submission; execlists_only (i915's enable_guc=0) runs it on execlists like Tiger Lake.
    XeLpGtHardwareConfig c = config_of(m, 0x4905);
    c.execlists_only = true;
    IntelXeLpGtHardware hw(c);
    CHECK(hw.guc_policy() == GucPolicy::None);
    CHECK(hw.prepare() == MemStatus::Ok && hw.dg1());
    IntelXeLpGt gt(hw);
    const MemStatus st = gt.initialize();
    report("dg1", gt, st);
    CHECK(st == MemStatus::Ok && !hw.pcode_retried());
    check_running(m, hw, 0);
    CHECK(hw.memory_probed() && hw.memory().has_local);
    CHECK(m.ring_table().empty());   // DG1 has no ring table (15.3)
    // 15.5 on DG1: local memory is saved (nothing of the driver's lives there), then everything comes back.
    CHECK(gt.suspend(false) == MemStatus::Ok && gt.suspended());
    const MemStatus resumed = gt.resume();
    report("dg1 resume", gt, resumed);
    CHECK(resumed == MemStatus::Ok && gt.running());
    CHECK(hw.uc() == nullptr && !hw.firmware_in_use());
    CHECK(gt.stop() == MemStatus::Ok);
  }
  CHECK(m.arena.live_device_allocations() == 0);
  // PCODE never initialises: deferred, nothing enabled, nothing kept.
  FakeIntelXeLpMachine d(Platform::Dg1);
  d.pcode_ready = false;
  {
    IntelXeLpGtHardware hw(config_of(d, 0x4905));
    CHECK(hw.prepare() == MemStatus::Ok);
    IntelXeLpGt gt(hw);
    CHECK(gt.initialize() == MemStatus::NotReady && gt.failed_step() == XeLpGtStep::Pcode && !gt.running());
    CHECK(d.runs().empty() && !hw.held());
  }
  CHECK(d.arena.live_device_allocations() == 0);
}

// The firmware files of section 8, by name; `junk` answers every name with bytes that are no GuC or HuC image.
class FakeFirmware final : public driver::IFirmwareSource {
 public:
  bool junk = false;
  uint32_t reads = 0;
  bool read(StringView, ByteBuffer& out) override {
    ++reads;
    if (!junk) return false;
    out.clear();
    if (!out.append_filled(256, [](ByteView bytes) {
          bytes.fill(0x5a);
          return true;
        })) return false;
    return true;
  }
};

// 7.1 step 11 and section 8 per policy, on the parts whose GuC load ends before a GuC runs.
void test_firmware_policy() {
  // DG1 (GuC submission) without a GuC file: the bring-up is deferred at step 11, nothing left enabled, every GuC block given back.
  for (int with_source = 0; with_source < 2; ++with_source) {
    FakeIntelXeLpMachine m(Platform::Dg1);
    FakeFirmware files;
    {
      XeLpGtHardwareConfig c = config_of(m, 0x4905);
      if (with_source) c.firmware = &files;
      IntelXeLpGtHardware hw(c);
      CHECK(hw.guc_policy() == GucPolicy::GucSubmission);
      CHECK(hw.prepare() == MemStatus::Ok);
      IntelXeLpGt gt(hw);
      CHECK(gt.initialize() == MemStatus::NotReady && gt.failed_step() == XeLpGtStep::Firmware && !gt.running());
      CHECK(hw.uc_load_state() == XeLpUcState::Missing && !hw.firmware_in_use() && !hw.guc_submission());
      CHECK(hw.uc() != nullptr && hw.uc()->state() == XeLpUcState::Off);   // the bring-up's undo stopped it
      CHECK(!with_source || files.reads > 0);
      for (uint32_t i = 0; i < hw.engine_count(); ++i) CHECK(!hw.engine_started(i));
      CHECK(m.runs().empty() && !hw.held());
    }
    CHECK(m.arena.live_device_allocations() == 0);
  }
  // DG1 with files that are not GuC images: the load fails (Invalid), and the GT is not started on execlists in its place.
  {
    FakeIntelXeLpMachine m(Platform::Dg1);
    FakeFirmware files;
    files.junk = true;
    {
      XeLpGtHardwareConfig c = config_of(m, 0x4905);
      c.firmware = &files;
      IntelXeLpGtHardware hw(c);
      CHECK(hw.prepare() == MemStatus::Ok);
      IntelXeLpGt gt(hw);
      const MemStatus st = gt.initialize();
      CHECK(st == MemStatus::Invalid && gt.failed_step() == XeLpGtStep::Firmware && !gt.running());
      CHECK(hw.uc_load_state() == XeLpUcState::Failed && !hw.firmware_in_use());
      CHECK(m.runs().empty() && !hw.held());
    }
    CHECK(m.arena.live_device_allocations() == 0);
  }
  // Alder Lake S loads the GuC only for the HuC: without the files (or with bad ones) the GT runs on execlists without the HuC, with the
  // host's RC6 and RPS.
  for (int junk = 0; junk < 2; ++junk) {
    FakeIntelXeLpMachine m(Platform::AlderLake);
    m.gt.set_fuses(0x0, 0x00, 0x1, 0x03, 0x000A);   // 0x4680 is a GT1: two DSS (7.2)
    FakeFirmware files;
    files.junk = junk == 1;
    {
      XeLpGtHardwareConfig c = config_of(m, 0x4680);
      c.firmware = &files;
      IntelXeLpGtHardware hw(c);
      CHECK(hw.guc_policy() == GucPolicy::HucAuthOnly);
      CHECK(hw.prepare() == MemStatus::Ok);
      IntelXeLpGt gt(hw);
      const MemStatus st = gt.initialize();
      report("alder lake s", gt, st);
      CHECK(st == MemStatus::Ok && gt.running());
      check_running(m, hw, 0);
      CHECK(hw.uc() != nullptr && hw.uc()->state() == XeLpUcState::Off && !hw.firmware_in_use() && !hw.guc_submission());
      CHECK(hw.uc_load_state() == (junk ? XeLpUcState::Failed : XeLpUcState::Missing));
      CHECK(!hw.rps_by_slpc() && files.reads > 0);
      // A suspend and resume load nothing new and leave the GT running the same way.
      CHECK(gt.suspend(false) == MemStatus::Ok);
      const MemStatus resumed = gt.resume();
      report("alder lake s resume", gt, resumed);
      CHECK(resumed == MemStatus::Ok && gt.running() && !hw.firmware_in_use());
      CHECK(gt.stop() == MemStatus::Ok);
    }
    CHECK(m.arena.live_device_allocations() == 0);
  }
  // Tiger Lake never makes the GuC object.
  {
    FakeIntelXeLpMachine m(Platform::TigerLake);
    FakeFirmware files;
    XeLpGtHardwareConfig c = config_of(m, 0x9a49);
    c.firmware = &files;
    IntelXeLpGtHardware hw(c);
    CHECK(hw.prepare() == MemStatus::Ok);
    IntelXeLpGt gt(hw);
    CHECK(gt.initialize() == MemStatus::Ok);
    CHECK(hw.uc() == nullptr && files.reads == 0 && hw.guc_policy() == GucPolicy::None);
    CHECK(hw.suspend_firmware() == MemStatus::NotReady && hw.resume_firmware() == MemStatus::NotReady);
    CHECK(gt.stop() == MemStatus::Ok);
  }
}

// 7.1 step 14 failures: a default context that never completes (stopped after the preemption timeout of 10.7) or that is switched out
// by something other than completion. The bring-up undoes everything: engines stopped, interrupts off, no image kept.
void test_default_context_failures() {
  for (int preempted = 0; preempted < 2; ++preempted) {
    FakeIntelXeLpMachine m(Platform::TigerLake);
    m.hang = preempted == 0;
    m.preempted = preempted == 1;
    {
      IntelXeLpGtHardware hw(config_of(m, 0x9a49));
      CHECK(hw.prepare() == MemStatus::Ok);
      IntelXeLpGt gt(hw);
      const uint64_t before = m.gt.rig.time.now_us();
      const MemStatus st = gt.initialize();
      CHECK(st == (preempted ? MemStatus::Invalid : MemStatus::Timeout));
      CHECK(gt.failed_step() == XeLpGtStep::DefaultContexts && !gt.running());
      if (!preempted) {
        // The render class waits its 7.5 s preemption timeout.
        CHECK(m.gt.rig.time.now_us() - before >= IntelXeLpGtHardware::default_context_timeout_us(EngineClass::Render));
        CHECK(hw.default_context_report(0).waited_us >= 7'500'000);
      }
      CHECK(hw.default_context_report(0).status == st && !hw.default_context_report(0).recorded);
      for (uint32_t i = 0; i < hw.engine_count(); ++i) CHECK(!hw.engine_started(i));
      for (EngineClass c : kClasses) CHECK(hw.default_image(c).size() == 0);
      // STOP_RING set on the engines on the way down (15.4).
      CHECK((m.gt.masked_value(FakeIntelXeLpMachine::kRender + 0x9c) & (1u << 8)) != 0);
      CHECK(m.regs.peek(0x190010) == 0 || (m.regs.peek(0x190010) & 0x80000000u) == 0);
      CHECK(!hw.held());
    }
    CHECK(m.arena.live_device_allocations() == 0);
  }
}

// Every allocation of the bring-up failing in turn: the bring-up fails with OutOfMemory (never anything else, never a crash), leaves
// nothing running and keeps no memory; with allocations working again the same object comes up.
void test_allocation_failures() {
  uint32_t failures = 0;
  for (uint32_t n = 0; n < 400; ++n) {
    FakeIntelXeLpMachine m(Platform::TigerLake);
    bool done = false;
    {
      IntelXeLpGtHardware hw(config_of(m, 0x9a49));
      CHECK(hw.prepare() == MemStatus::Ok);
      IntelXeLpGt gt(hw);
      m.arena.fail_after(n);
      const MemStatus st = gt.initialize();
      m.arena.clear_failures();
      if (st == MemStatus::Ok) {
        CHECK(gt.stop() == MemStatus::Ok);
        done = true;
      } else {
        ++failures;
        if (st != MemStatus::OutOfMemory) fprintf(stderr, "  allocation %u: %s at %s\n", n, name(st), xelp_gt_step_name(gt.failed_step()));
        CHECK(st == MemStatus::OutOfMemory && !gt.running() && !hw.held());
        for (uint32_t i = 0; i < hw.engine_count(); ++i) CHECK(!hw.engine_started(i));
        const MemStatus again = gt.initialize();
        report("after allocation failure", gt, again);
        CHECK(again == MemStatus::Ok);
        CHECK(gt.stop() == MemStatus::Ok);
      }
    }
    // What the object kept between bring-ups (the GGTT, its scratch page, the status pages) goes with it.
    CHECK(m.arena.live_device_allocations() == 0);
    if (done) break;
  }
  CHECK(failures > 10);   // the bring-up does allocate along the way
}

// A device that stops answering (all-ones) at the start, and a reset that never completes.
void test_dead_and_reset() {
  {
    FakeIntelXeLpMachine m(Platform::TigerLake);
    m.regs.set_dead(true);
    IntelXeLpGtHardware hw(config_of(m, 0x9a49));
    CHECK(hw.prepare() == MemStatus::Ok);
    IntelXeLpGt gt(hw);
    const MemStatus st = gt.initialize();
    CHECK(st != MemStatus::Ok && !gt.running() && !hw.held());
  }
  {
    FakeIntelXeLpMachine m(Platform::TigerLake);
    m.leave_running(FakeIntelXeLpMachine::kRender);
    m.reset_ready = false;
    IntelXeLpGtHardware hw(config_of(m, 0x9a49));
    CHECK(hw.prepare() == MemStatus::Ok);
    IntelXeLpGt gt(hw);
    const MemStatus st = gt.initialize();
    report("reset not ready (expected to fail)", gt, st);
    // RESET_CTL never reports ready: 15.4 goes on with GDRST anyway; the bring-up still completes.
    CHECK(gt.reset_at_start());
    if (st == MemStatus::Ok) CHECK(gt.stop() == MemStatus::Ok);
  }
  // A full reset of a running GT (15.4) and a suspend-resume (15.5) on Tiger Lake: the engines come back, the images are kept.
  {
    FakeIntelXeLpMachine m(Platform::TigerLake);
    IntelXeLpGtHardware hw(config_of(m, 0x9a49));
    CHECK(hw.prepare() == MemStatus::Ok);
    IntelXeLpGt gt(hw);
    CHECK(gt.initialize() == MemStatus::Ok);
    const ConstByteView render = hw.default_image(EngineClass::Render);
    const uint32_t gdrst = m.gdrst_writes();
    const MemStatus recovered = gt.recover(true);
    report("recover", gt, recovered);
    CHECK(recovered == MemStatus::Ok && gt.running() && m.gdrst_writes() > gdrst);
    for (uint32_t i = 0; i < hw.engine_count(); ++i) CHECK(hw.engine_started(i));
    CHECK(gt.suspend(false) == MemStatus::Ok);
    const MemStatus resumed = gt.resume();
    report("resume", gt, resumed);
    CHECK(resumed == MemStatus::Ok && gt.running());
    for (uint32_t i = 0; i < hw.engine_count(); ++i) CHECK(hw.engine_started(i));
    CHECK(hw.default_image(EngineClass::Render).size() == render.size() && hw.restore_address_spaces() == MemStatus::Ok);
    CHECK(gt.stop() == MemStatus::Ok);
  }
}

// Steps called out of order report NotReady instead of touching the device.
void test_order() {
  FakeIntelXeLpMachine m(Platform::TigerLake);
  IntelXeLpGtHardware hw(config_of(m, 0x9a49));
  CHECK(hw.forcewake_hold() == MemStatus::NotReady);   // before prepare()
  CHECK(hw.prepare() == MemStatus::Ok);
  CHECK(hw.setup_ggtt(false) == MemStatus::NotReady && hw.start_engines() == MemStatus::NotReady);
  CHECK(hw.record_default_contexts() == MemStatus::NotReady && hw.enable_rps() == MemStatus::NotReady);
  CHECK(hw.setup_ggtt(true) == MemStatus::NotReady && hw.disable_rps() == MemStatus::Ok);
  XeLpGtHardwareConfig bad = config_of(m, 0x9a49);
  bad.gtt = nullptr;
  IntelXeLpGtHardware no_gtt(bad);
  CHECK(no_gtt.prepare() == MemStatus::BadArgument);
  CHECK(xelp_class_index(EngineClass::Render) == 0 && xelp_class_index(EngineClass::VideoEnhance) == 3);
  CHECK(IntelXeLpGtHardware::default_context_timeout_us(EngineClass::Copy) == 640'000);
}

}  // namespace

int main() {
  test_tiger_lake();
  test_left_running();
  test_dg1();
  test_firmware_policy();
  test_default_context_failures();
  test_allocation_failures();
  test_dead_and_reset();
  test_order();
  if (g_failed) {
    fprintf(stderr, "IntelXeLpGtHardwareTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelXeLpGtHardwareTest: all passed\n");
  return 0;
}
