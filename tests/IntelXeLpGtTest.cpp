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

// The orders of docs/Hardware/Intel/Gen12XeLP.md 7.1 (bring-up and the repeat of steps 8 to 13), 15.4 (full reset, step 5) and 15.5
// (suspend, resume) in IntelXeLpGt, against a recording implementation of its steps that also tracks what is enabled (wells held,
// firmware, engines, interrupts, RC6, RPS). The expected orders are written out from the document. Every step is made to fail in turn:
// afterwards nothing may be enabled.
#include <stdio.h>
#include <string>
#include <thread>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen12XeLP/IntelXeLpGt.hpp"

using namespace hardware::intel_xelp;
using hardware::intel_mem::MemStatus;

static int g_failed = 0;
#define CHECK(cond)                                                    \
  do {                                                                 \
    if (!(cond)) {                                                     \
      fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); \
      ++g_failed;                                                      \
    }                                                                  \
  } while (0)

namespace {

using Log = std::vector<std::string>;

struct RecordingSteps final : IXeLpGtSteps {
  bool is_dg1 = false;
  bool running_at_start = false;
  bool idle = true;
  bool guc = false;
  std::string fail_at;       // the step that fails (its name in the log)
  int fail_after = 0;        // fail the (n+1)th call of that step
  MemStatus fail_with = MemStatus::Timeout;
  Log log;
  // What is enabled.
  int wells = 0;
  bool firmware = false, engines = false, irq = false, rc6 = false, rps = false, wedged = false;

  MemStatus step(const char* name, MemStatus ok = MemStatus::Ok) {
    log.push_back(name);
    if (fail_at == name) {
      if (fail_after == 0) return fail_with;
      --fail_after;
    }
    return ok;
  }
  bool nothing_enabled() const { return wells == 0 && !firmware && !engines && !irq && !rc6 && !rps; }

  bool dg1() const override { return is_dg1; }
  MemStatus wait_pcode() override { return step("pcode"); }
  MemStatus probe_local_memory() override { return step("lmem"); }
  MemStatus forcewake_hold() override {
    ++wells;
    return step("hold");
  }
  void forcewake_release() override {
    log.push_back("release");
    if (wells > 0) --wells;
  }
  MemStatus read_fuses() override { return step("fuses"); }
  bool engines_running() override {
    log.push_back("running?");
    return running_at_start;
  }
  MemStatus disable_rc6() override {
    rc6 = false;
    return step("rc6 off");
  }
  MemStatus disable_interrupts() override {
    irq = false;
    return step("irq off");
  }
  MemStatus enable_interrupts() override {
    const MemStatus st = step("irq on");
    irq = st == MemStatus::Ok;
    return st;
  }
  MemStatus full_reset(bool after_hang) override { return step(after_hang ? "reset hang" : "reset"); }
  MemStatus sanitize() override {
    engines = false;
    return step("sanitize");
  }
  MemStatus setup_ggtt(bool restore) override { return step(restore ? "ggtt restore" : "ggtt"); }
  MemStatus program_pat() override { return step("pat"); }
  MemStatus apply_gt_workarounds() override { return step("gt wa"); }
  MemStatus program_mocs() override { return step("mocs"); }
  MemStatus restore_address_spaces() override { return step("ppgtt"); }
  MemStatus load_firmware(bool resume) override {
    firmware = true;   // partly loaded even when it fails
    return step(resume ? "fw reload" : "fw");
  }
  void unload_firmware() override {
    log.push_back("fw unload");
    firmware = false;
  }
  bool firmware_in_use() const override { return guc; }
  MemStatus suspend_firmware() override { return step("guc suspend"); }
  MemStatus resume_firmware() override { return step("guc resume"); }
  MemStatus start_engines() override {
    engines = true;
    return step("engines");
  }
  void stop_engines() override {
    log.push_back("engines stop");
    engines = false;
  }
  MemStatus record_default_contexts() override { return step("default contexts"); }
  MemStatus enable_rc6() override {
    const MemStatus st = step("rc6 on");
    rc6 = st == MemStatus::Ok;
    return st;
  }
  MemStatus enable_rps() override {
    const MemStatus st = step("rps on");
    rps = st == MemStatus::Ok;
    return st;
  }
  MemStatus disable_rps() override {
    rps = false;
    return step("rps off");
  }
  bool wait_idle(uint64_t timeout_us) override {
    log.push_back(timeout_us == 500'000 ? "idle 0.5s" : "idle ?");
    return idle;
  }
  void wedge() override {
    log.push_back("wedge");
    wedged = true;
  }
  MemStatus save_local_memory() override { return step("save lmem"); }
  uint32_t batch_dwords = 0;
  MemStatus run_kernel_batch(hardware::intel_mem::EngineClass engine_class, ArrayView<const uint32_t> batch, uint64_t timeout_us) override {
    batch_dwords = static_cast<uint32_t>(batch.size());
    const bool video = engine_class == hardware::intel_mem::EngineClass::Video && timeout_us == 500'000;
    return step(video ? "batch video" : "batch ?");
  }
};

void dump(const Log& log) {
  for (const std::string& s : log) fprintf(stderr, "  %s\n", s.c_str());
}

bool same(const Log& got, const Log& want) {
  if (got == want) return true;
  fprintf(stderr, "order differs; got:\n");
  dump(got);
  return false;
}

const Log kBringUp = {"hold",    "fuses",    "running?",  "irq off",          "ggtt",   "pat",    "gt wa",  "mocs",
                      "fw",      "engines",  "irq on",    "default contexts", "rc6 on", "rps on", "release"};

void test_bring_up_order() {
  RecordingSteps s;
  IntelXeLpGt gt(s);
  CHECK(gt.initialize() == MemStatus::Ok);
  CHECK(same(s.log, kBringUp));
  CHECK(gt.running() && !gt.reset_at_start());
  CHECK(s.wells == 0 && s.engines && s.irq && s.rc6 && s.rps);
  CHECK(gt.initialize() == MemStatus::Busy);

  // DG1 whose previous owner left engines running: PCODE and LMEM first, then RC6 and interrupts off and one full reset (7.1 step 5).
  RecordingSteps d;
  d.is_dg1 = true;
  d.running_at_start = true;
  IntelXeLpGt g2(d);
  CHECK(g2.initialize() == MemStatus::Ok);
  CHECK(same(d.log, Log{"pcode", "lmem", "hold", "fuses", "running?", "rc6 off", "irq off", "reset", "irq off", "ggtt", "pat", "gt wa",
                        "mocs", "fw", "engines", "irq on", "default contexts", "rc6 on", "rps on", "release"}));
  CHECK(g2.reset_at_start());
}

// Every step of the bring-up fails in turn: the status is passed up, the step named, nothing left enabled.
void test_bring_up_failures() {
  const char* steps[] = {"pcode", "lmem", "hold", "fuses", "rc6 off", "irq off", "reset", "ggtt", "pat", "gt wa", "mocs", "fw",
                         "engines", "irq on", "default contexts", "rc6 on", "rps on"};
  const XeLpGtStep expected[] = {XeLpGtStep::Pcode, XeLpGtStep::LocalMemory, XeLpGtStep::Forcewake, XeLpGtStep::Fuses, XeLpGtStep::Rc6,
                                 XeLpGtStep::InterruptsOff, XeLpGtStep::Reset, XeLpGtStep::Ggtt, XeLpGtStep::Pat, XeLpGtStep::GtWorkarounds,
                                 XeLpGtStep::Mocs, XeLpGtStep::Firmware, XeLpGtStep::Engines, XeLpGtStep::InterruptsOn,
                                 XeLpGtStep::DefaultContexts, XeLpGtStep::Rc6, XeLpGtStep::Rps};
  for (uint32_t i = 0; i < sizeof(steps) / sizeof(steps[0]); ++i) {
    RecordingSteps s;
    s.is_dg1 = true;
    s.running_at_start = true;
    s.fail_at = steps[i];
    s.fail_with = MemStatus::NoWake;
    IntelXeLpGt gt(s);
    CHECK(gt.initialize() == MemStatus::NoWake);
    CHECK(gt.failed_step() == expected[i]);
    CHECK(gt.failed_status() == MemStatus::NoWake);
    CHECK(!gt.running());
    if (!s.nothing_enabled()) {
      fprintf(stderr, "step %s left something enabled\n", steps[i]);
      dump(s.log);
      ++g_failed;
    }
    // After a failure the GT can be initialized again.
    s.fail_at.clear();
    CHECK(gt.initialize() == MemStatus::Ok);
  }
  // The undo order after the last step fails: the partly enabled RPS off, RC6 off, interrupts off, engines stopped, firmware unloaded,
  // the wells released.
  RecordingSteps s;
  s.fail_at = "rps on";
  IntelXeLpGt gt(s);
  CHECK(gt.initialize() == MemStatus::Timeout);
  const Log tail(s.log.end() - 7, s.log.end());
  CHECK(same(tail, Log{"rps on", "rps off", "rc6 off", "irq off", "engines stop", "fw unload", "release"}));
}

void test_reinitialize_and_recover() {
  RecordingSteps s;
  IntelXeLpGt gt(s);
  CHECK(gt.reinitialize() == MemStatus::NotReady);
  CHECK(gt.recover(false) == MemStatus::NotReady);
  CHECK(gt.initialize() == MemStatus::Ok);
  s.log.clear();
  // 7.1, last paragraph: steps 8 to 13.
  CHECK(gt.reinitialize() == MemStatus::Ok);
  CHECK(same(s.log, Log{"hold", "pat", "gt wa", "mocs", "fw reload", "engines", "irq on", "release"}));
  CHECK(gt.running() && s.wells == 0);
  // 15.4: the full reset with the retries after a hang, then step 5.
  s.log.clear();
  CHECK(gt.recover(true) == MemStatus::Ok);
  CHECK(same(s.log, Log{"hold", "reset hang", "release", "hold", "pat", "gt wa", "mocs", "fw reload", "engines", "irq on", "release"}));
  // A failure in the repeat stops the GT with nothing enabled.
  for (const char* step : {"hold", "pat", "gt wa", "mocs", "fw reload", "engines", "irq on"}) {
    RecordingSteps r;
    IntelXeLpGt g(r);
    CHECK(g.initialize() == MemStatus::Ok);
    r.fail_at = step;
    CHECK(g.reinitialize() == MemStatus::Timeout);
    CHECK(!g.running());
    CHECK(r.nothing_enabled());
  }
  // The full reset failing: stopped, nothing enabled.
  RecordingSteps r;
  IntelXeLpGt g(r);
  CHECK(g.initialize() == MemStatus::Ok);
  r.fail_at = "reset";
  CHECK(g.recover(false) == MemStatus::Timeout);
  CHECK(g.failed_step() == XeLpGtStep::Reset && !g.running() && r.nothing_enabled());
}

const Log kSuspend = {"hold", "idle 0.5s", "rps off", "rc6 off", "sanitize", "irq off", "engines stop", "fw unload", "release"};
const Log kResume = {"hold",   "sanitize", "rc6 off", "irq off", "ggtt restore", "pat",    "gt wa",  "ppgtt",
                     "fw reload", "mocs",  "rps on",  "engines", "irq on",       "rc6 on", "release"};

void test_suspend_resume() {
  RecordingSteps s;
  IntelXeLpGt gt(s);
  CHECK(gt.suspend(false) == MemStatus::NotReady);
  CHECK(gt.resume() == MemStatus::NotReady);
  CHECK(gt.initialize() == MemStatus::Ok);
  s.log.clear();
  CHECK(gt.suspend(false) == MemStatus::Ok);
  CHECK(same(s.log, kSuspend));
  CHECK(gt.suspended() && s.nothing_enabled() && !gt.wedged());
  s.log.clear();
  CHECK(gt.resume() == MemStatus::Ok);
  CHECK(same(s.log, kResume));
  CHECK(gt.running() && s.engines && s.irq && s.rc6 && s.rps && s.wells == 0);

  // With the GuC: suspended after the idle wait, resumed last.
  RecordingSteps g;
  g.guc = true;
  IntelXeLpGt ggt(g);
  CHECK(ggt.initialize() == MemStatus::Ok);
  g.log.clear();
  CHECK(ggt.suspend(false) == MemStatus::Ok);
  CHECK(same(g.log, Log{"hold", "idle 0.5s", "guc suspend", "rps off", "rc6 off", "sanitize", "irq off", "engines stop", "fw unload",
                        "release"}));
  g.log.clear();
  CHECK(ggt.resume() == MemStatus::Ok);
  CHECK(g.log.size() == kResume.size() + 1 && g.log[g.log.size() - 2] == "guc resume" && g.log.back() == "release");

  // Suspend-to-idle: the GT keeps its state; RPS and RC6 stay on.
  g.log.clear();
  CHECK(ggt.suspend(true) == MemStatus::Ok);
  CHECK(same(g.log, Log{"hold", "idle 0.5s", "guc suspend", "release"}));
  CHECK(g.rc6 && g.rps && g.engines);
  g.log.clear();
  CHECK(ggt.resume() == MemStatus::Ok);
  CHECK(same(g.log, Log{"hold", "guc resume", "release"}));

  // Engines that do not go idle: wedged, the suspend goes on.
  RecordingSteps w;
  w.idle = false;
  IntelXeLpGt wgt(w);
  CHECK(wgt.initialize() == MemStatus::Ok);
  CHECK(wgt.suspend(false) == MemStatus::Ok);
  CHECK(w.wedged && wgt.wedged() && wgt.suspended());

  // DG1: local memory saved before anything is quiesced; a failure fails the suspend with the GT still running.
  RecordingSteps d;
  d.is_dg1 = true;
  IntelXeLpGt dgt(d);
  CHECK(dgt.initialize() == MemStatus::Ok);
  d.log.clear();
  d.fail_at = "save lmem";
  d.fail_with = MemStatus::OutOfMemory;
  CHECK(dgt.suspend(false) == MemStatus::OutOfMemory);
  CHECK(dgt.running() && dgt.failed_step() == XeLpGtStep::SaveLocalMemory && d.wells == 0 && d.engines && d.rc6);
  d.fail_at.clear();
  d.log.clear();
  CHECK(dgt.suspend(false) == MemStatus::Ok);
  CHECK(d.log.size() == kSuspend.size() + 1 && d.log[2] == "save lmem");
  // Not on suspend-to-idle (local memory keeps its contents).
  CHECK(dgt.resume() == MemStatus::Ok);
  d.log.clear();
  CHECK(dgt.suspend(true) == MemStatus::Ok);
  CHECK(same(d.log, Log{"hold", "idle 0.5s", "release"}));
  CHECK(dgt.resume() == MemStatus::Ok);

  // Every resume step failing: stopped with nothing enabled, and the GT initializes again afterwards.
  for (const char* step : {"hold", "sanitize", "rc6 off", "irq off", "ggtt restore", "pat", "gt wa", "ppgtt", "fw reload", "mocs", "rps on",
                           "engines", "irq on", "rc6 on", "guc resume"}) {
    RecordingSteps r;
    r.guc = true;
    IntelXeLpGt rg(r);
    CHECK(rg.initialize() == MemStatus::Ok);
    CHECK(rg.suspend(false) == MemStatus::Ok);
    r.fail_at = step;
    CHECK(rg.resume() == MemStatus::Timeout);
    CHECK(!rg.running() && !rg.suspended());
    if (!r.nothing_enabled()) {
      fprintf(stderr, "resume step %s left something enabled\n", step);
      dump(r.log);
      ++g_failed;
    }
    r.fail_at.clear();
    CHECK(rg.initialize() == MemStatus::Ok);
  }
  // A sanitise that fails while suspending is recorded; the suspend completes.
  RecordingSteps f;
  IntelXeLpGt fg(f);
  CHECK(fg.initialize() == MemStatus::Ok);
  f.fail_at = "sanitize";
  CHECK(fg.suspend(false) == MemStatus::Ok);
  CHECK(fg.suspended() && fg.failed_step() == XeLpGtStep::Reset && f.nothing_enabled());
}

// A kernel batch (13.3's PXP termination) runs only while the GT runs and not wedged, with the wells held around it; the step's status
// is passed up and the hold is released whatever it was.
void test_kernel_batch() {
  using hardware::intel_mem::EngineClass;
  const uint32_t batch[4] = {0x68000300u, 0, 0x05000000u, 0};
  const ArrayView<const uint32_t> view(batch, 4);
  RecordingSteps s;
  IntelXeLpGt gt(s);
  CHECK(gt.run_kernel_batch(EngineClass::Video, view, 500'000) == MemStatus::NotReady);
  CHECK(s.log.empty());
  CHECK(gt.initialize() == MemStatus::Ok);
  s.log.clear();
  CHECK(gt.run_kernel_batch(EngineClass::Video, view, 500'000) == MemStatus::Ok);
  CHECK(same(s.log, Log{"hold", "batch video", "release"}) && s.wells == 0 && s.batch_dwords == 4);
  // The batch failing (a hang).
  s.log.clear();
  s.fail_at = "batch video";
  s.fail_with = MemStatus::Timeout;
  CHECK(gt.run_kernel_batch(EngineClass::Video, view, 500'000) == MemStatus::Timeout);
  CHECK(same(s.log, Log{"hold", "batch video", "release"}) && s.wells == 0);
  // The wells not coming up: nothing submitted, the partial hold released.
  s.log.clear();
  s.fail_at = "hold";
  s.fail_with = MemStatus::NoWake;
  CHECK(gt.run_kernel_batch(EngineClass::Video, view, 500'000) == MemStatus::NoWake);
  CHECK(same(s.log, Log{"hold", "release"}) && s.wells == 0);
  s.fail_at.clear();
  // Suspended: refused.
  CHECK(gt.suspend(false) == MemStatus::Ok);
  s.log.clear();
  CHECK(gt.run_kernel_batch(EngineClass::Video, view, 500'000) == MemStatus::NotReady && s.log.empty());
  CHECK(gt.resume() == MemStatus::Ok);
  // Wedged by a suspend whose engines did not go idle: refused after the resume too.
  s.idle = false;
  CHECK(gt.suspend(true) == MemStatus::Ok);
  CHECK(gt.resume() == MemStatus::Ok);
  if (gt.wedged()) {
    s.log.clear();
    CHECK(gt.run_kernel_batch(EngineClass::Video, view, 500'000) == MemStatus::NotReady && s.log.empty());
  }
  CHECK(gt.stop() == MemStatus::Ok);
  CHECK(gt.run_kernel_batch(EngineClass::Video, view, 500'000) == MemStatus::NotReady);
}

void test_stop() {
  RecordingSteps s;
  IntelXeLpGt gt(s);
  CHECK(gt.stop() == MemStatus::NotReady);
  CHECK(gt.initialize() == MemStatus::Ok);
  s.log.clear();
  CHECK(gt.stop() == MemStatus::Ok);
  CHECK(same(s.log, Log{"hold", "rps off", "rc6 off", "irq off", "engines stop", "fw unload", "release"}));
  CHECK(s.nothing_enabled() && !gt.running());
  CHECK(gt.initialize() == MemStatus::Ok);
  CHECK(gt.suspend(false) == MemStatus::Ok);
  s.log.clear();
  CHECK(gt.stop() == MemStatus::Ok);
  CHECK(same(s.log, Log{"hold", "release"}));
}

// The GT's mutex serializes its entry points: two threads re-initializing and recovering at once never interleave their steps (each
// sequence is whole in the log) and leave the wells released.
void test_threads() {
  RecordingSteps s;
  IntelXeLpGt gt(s);
  CHECK(gt.initialize() == MemStatus::Ok);
  s.log.clear();
  constexpr int kRounds = 200;
  std::thread a([&] {
    for (int i = 0; i < kRounds; ++i) CHECK(gt.reinitialize() == MemStatus::Ok);
  });
  std::thread b([&] {
    for (int i = 0; i < kRounds; ++i) CHECK(gt.recover(false) == MemStatus::Ok);
  });
  a.join();
  b.join();
  const Log reinit = {"hold", "pat", "gt wa", "mocs", "fw reload", "engines", "irq on", "release"};
  const Log recover = {"hold", "reset", "release", "hold", "pat", "gt wa", "mocs", "fw reload", "engines", "irq on", "release"};
  uint64_t at = 0;
  int reinits = 0, recovers = 0;
  while (at < s.log.size()) {
    const Log& want = s.log[at + 1] == "reset" ? recover : reinit;
    bool whole = at + want.size() <= s.log.size();
    for (uint64_t i = 0; whole && i < want.size(); ++i) whole = s.log[at + i] == want[i];
    CHECK(whole);
    if (!whole) break;
    (&want == &recover ? recovers : reinits) += 1;
    at += want.size();
  }
  CHECK(reinits == kRounds && recovers == kRounds);
  CHECK(s.wells == 0 && gt.running());
}

}  // namespace

int main() {
  test_threads();
  test_bring_up_order();
  test_bring_up_failures();
  test_reinitialize_and_recover();
  test_suspend_resume();
  test_kernel_batch();
  test_stop();
  if (g_failed) {
    fprintf(stderr, "IntelXeLpGtTest: %d failures\n", g_failed);
    return 1;
  }
  printf("IntelXeLpGtTest: all passed\n");
  return 0;
}
