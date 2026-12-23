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

// Host test of the amdgpu core's bring-up sequencer (AmdgpuCore.md 7.3, 7.1 step 12): the exact order of software init, the COMMON and GMC
// exceptions, the platform steps, hardware-init phases 1 and 2 with the firmware step between them (bare metal, VF, and before Vega 10),
// late init with gating, suspend with display first, resume with display last, and a failure at every step followed by a teardown that
// undoes exactly what ran.
#include <stdio.h>
#include <string>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreBringUp.hpp"

using namespace hardware::amd_core;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

using Log = std::vector<std::string>;

struct FakeBlock final : IAmdBlock {
  FakeBlock(Log& log, const char* name, BlockGroup group) : log(log), name(name), g(group) {}
  BlockGroup group() const override { return g; }
  bool step(const char* what) {
    log.push_back(std::string(what) + ":" + name);
    return fail_at != what;
  }
  bool sw_init() override { return step("sw"); }
  bool hw_init() override { return step("hw"); }
  bool late_init() override { return step("late"); }
  void set_clock_gating(bool on) override { step(on ? "cg" : "ungate-cg"); }
  void set_power_gating(bool on) override { step(on ? "pg" : "ungate-pg"); }
  bool suspend() override { return step("suspend"); }
  bool resume() override { return step("resume"); }
  void hw_fini() override { step("hwfini"); }
  void sw_fini() override { step("swfini"); }
  Log& log;
  const char* name;
  BlockGroup g;
  std::string fail_at;
};

struct FakePlatform final : IBringUpPlatform {
  explicit FakePlatform(Log& log) : log(log) {}
  bool step(const char* what) {
    log.push_back(what);
    return fail_at != what;
  }
  bool allocate_mc_scratch_page() override { return step("scratch"); }
  bool after_gmc_hw_init() override { return step("after-gmc"); }
  bool create_ib_pools() override { return step("ib-pools"); }
  bool allocate_firmware_buffer() override { return step("fw-buffer"); }
  bool load_smu_firmware() override { return step("smu-fw"); }
  bool finish_init() override { return step("finish"); }
  bool record_reset_magic() override { return step("magic"); }
  bool restore_partition_mode() override { return step("partition"); }
  void undo_gmc_steps() override { step("undo-gmc"); }
  Log& log;
  std::string fail_at;
};

struct Device {
  Device()
      : common(log, "common", BlockGroup::kCommon),
        gmc(log, "gmc", BlockGroup::kGmc),
        ih(log, "ih", BlockGroup::kIh),
        psp(log, "psp", BlockGroup::kPsp),
        smu(log, "smu", BlockGroup::kSmu),
        dm(log, "dm", BlockGroup::kDisplay),
        gfx(log, "gfx", BlockGroup::kGc),
        sdma(log, "sdma", BlockGroup::kSdma),
        vcn(log, "vcn", BlockGroup::kMm),
        mes(log, "mes", BlockGroup::kMes),
        platform(log) {
    blocks = {&common, &gmc, &ih, &psp, &smu, &dm, &gfx, &sdma, &vcn, &mes};
  }
  ArrayView<IAmdBlock* const> view() const { return ArrayView<IAmdBlock* const>(blocks.data(), blocks.size()); }
  Log log;
  FakeBlock common, gmc, ih, psp, smu, dm, gfx, sdma, vcn, mes;
  FakePlatform platform;
  std::vector<IAmdBlock*> blocks;
};

void test_init_order() {
  Device d;
  AmdCoreBringUp up(d.view(), d.platform, true, false);
  const BringUpResult r = up.init();
  CHECK(r.ok);
  const Log want = {"sw:common", "hw:common", "sw:gmc", "scratch", "hw:gmc", "after-gmc", "sw:ih", "sw:psp", "sw:smu", "sw:dm", "sw:gfx",
                    "sw:sdma", "sw:vcn", "sw:mes", "ib-pools", "fw-buffer", "hw:ih", "hw:psp", "smu-fw", "hw:smu", "hw:dm", "hw:gfx",
                    "hw:sdma", "hw:vcn", "hw:mes", "finish"};
  CHECK(d.log == want);
  for (uint32_t i = 0; i < 10; ++i) CHECK(up.sw_done(i) && up.hw_done(i));
  // Late init.
  d.log.clear();
  CHECK(up.late_init().ok);
  CHECK(d.log.size() == 31 && d.log[0] == "late:common" && d.log[9] == "late:mes" && d.log[10] == "cg:common" && d.log[20] == "pg:common" &&
        d.log[30] == "magic");
  CHECK(up.gating_on());
  // Suspend: gating off in reverse, display first, then the rest backwards.
  d.log.clear();
  CHECK(up.suspend().ok);
  const Log sus = {"ungate-pg:mes", "ungate-pg:vcn", "ungate-pg:sdma", "ungate-pg:gfx", "ungate-pg:dm", "ungate-pg:smu", "ungate-pg:psp",
                   "ungate-pg:ih", "ungate-pg:gmc", "ungate-pg:common", "ungate-cg:mes", "ungate-cg:vcn", "ungate-cg:sdma",
                   "ungate-cg:gfx", "ungate-cg:dm", "ungate-cg:smu", "ungate-cg:psp", "ungate-cg:ih", "ungate-cg:gmc",
                   "ungate-cg:common", "suspend:dm", "suspend:mes", "suspend:vcn", "suspend:sdma", "suspend:gfx", "suspend:smu",
                   "suspend:psp", "suspend:ih", "suspend:gmc", "suspend:common"};
  CHECK(d.log == sus);
  CHECK(up.suspended() && !up.gating_on());
  // Resume: COMMON, GMC, IH; PSP and the SMU firmware; the rest; display last; gating back on.
  d.log.clear();
  CHECK(up.resume().ok);
  const Log res_head = {"resume:common", "resume:gmc", "resume:ih", "resume:psp", "smu-fw", "resume:smu", "resume:gfx", "resume:sdma",
                        "resume:vcn", "resume:mes", "resume:dm"};
  CHECK(d.log.size() == res_head.size() + 20);
  CHECK(Log(d.log.begin(), d.log.begin() + res_head.size()) == res_head);
  CHECK(!up.suspended() && up.gating_on());
  // Teardown.
  d.log.clear();
  up.fini();
  CHECK(d.log.size() == 20 + 10 + 1 + 10);
  CHECK(d.log[20] == "hwfini:mes" && d.log[29] == "hwfini:common" && d.log[30] == "undo-gmc" && d.log[31] == "swfini:mes" &&
        d.log[40] == "swfini:common");
  for (uint32_t i = 0; i < 10; ++i) CHECK(!up.sw_done(i) && !up.hw_done(i));
}

void test_vf_and_old_chips() {
  Device d;
  AmdCoreBringUp vf(d.view(), d.platform, true, true);
  CHECK(vf.init().ok);
  // On a VF the PSP is in phase 1, so it is hardware-initialised with IH, before the SMU firmware step.
  const auto pos = [&](const char* s) { for (size_t i = 0; i < d.log.size(); ++i) if (d.log[i] == s) return int(i); return -1; };
  CHECK(pos("hw:ih") < pos("hw:psp") && pos("hw:psp") < pos("smu-fw") && pos("fw-buffer") < pos("hw:ih"));
  // Before Vega 10: no firmware step; the PSP-less list is brought up in order in phase 2.
  Device o;
  o.blocks = {&o.common, &o.gmc, &o.ih, &o.smu, &o.dm, &o.gfx, &o.sdma};
  AmdCoreBringUp old(o.view(), o.platform, false, false);
  CHECK(old.init().ok);
  const Log tail = {"ib-pools", "fw-buffer", "hw:ih", "hw:smu", "hw:dm", "hw:gfx", "hw:sdma", "finish"};
  CHECK(Log(o.log.end() - tail.size(), o.log.end()) == tail);
  o.log.clear();
  CHECK(old.suspend().ok && old.resume().ok);
  const Log res = {"resume:common", "resume:gmc", "resume:ih", "resume:smu", "resume:gfx", "resume:sdma", "resume:dm"};
  CHECK(Log(o.log.end() - res.size(), o.log.end()) == res);
}

void test_failures() {
  // A failure at each block step: the result names the stage and the block; the teardown undoes exactly what ran.
  struct Case {
    const char* block;
    const char* step;
    BringUpStage stage;
    int32_t index;
  };
  const Case cases[] = {
      {"common", "sw", BringUpStage::kSwInit, 0}, {"common", "hw", BringUpStage::kSwInit, 0},  {"gmc", "hw", BringUpStage::kGmcSteps, 1},
      {"ih", "hw", BringUpStage::kHwInitPhase1, 2}, {"psp", "hw", BringUpStage::kFirmware, 3}, {"gfx", "hw", BringUpStage::kHwInitPhase2, 6},
      {"mes", "sw", BringUpStage::kSwInit, 9},
  };
  for (const Case& c : cases) {
    Device d;
    for (IAmdBlock* b : d.blocks) {
      FakeBlock* fb = static_cast<FakeBlock*>(b);
      if (std::string(fb->name) == c.block) fb->fail_at = c.step;
    }
    AmdCoreBringUp up(d.view(), d.platform, true, false);
    const BringUpResult r = up.init();
    CHECK(!r.ok && r.stage == c.stage && r.block == c.index);
    std::vector<bool> sw(10), hw(10);
    for (uint32_t i = 0; i < 10; ++i) sw[i] = up.sw_done(i), hw[i] = up.hw_done(i);
    d.log.clear();
    up.fini();
    uint32_t hw_finis = 0, sw_finis = 0;
    for (const std::string& s : d.log) {
      hw_finis += s.rfind("hwfini:", 0) == 0;
      sw_finis += s.rfind("swfini:", 0) == 0;
    }
    uint32_t hw_count = 0, sw_count = 0;
    for (uint32_t i = 0; i < 10; ++i) hw_count += hw[i], sw_count += sw[i];
    CHECK(hw_finis == hw_count && sw_finis == sw_count);
    CHECK(!hw[c.index]);   // the failing block's stage did not count
  }
  // Platform steps.
  for (const char* step : {"scratch", "after-gmc", "ib-pools", "fw-buffer", "smu-fw", "finish"}) {
    Device d;
    d.platform.fail_at = step;
    AmdCoreBringUp up(d.view(), d.platform, true, false);
    const BringUpResult r = up.init();
    CHECK(!r.ok && r.block == -1);
    d.log.clear();
    up.fini();
    bool undo = false;
    for (const std::string& s : d.log) undo |= s == "undo-gmc";
    CHECK(undo == (std::string(step) != "scratch"));
  }
  // Late init, magic, suspend and resume failures.
  {
    Device d;
    d.vcn.fail_at = "late";
    AmdCoreBringUp up(d.view(), d.platform, true, false);
    CHECK(up.init().ok);
    const BringUpResult r = up.late_init();
    CHECK(!r.ok && r.stage == BringUpStage::kLateInit && r.block == 8 && !up.gating_on());
  }
  {
    Device d;
    d.platform.fail_at = "magic";
    AmdCoreBringUp up(d.view(), d.platform, true, false);
    CHECK(up.init().ok);
    CHECK(up.late_init().stage == BringUpStage::kResetMagic);
  }
  {
    Device d;
    d.dm.fail_at = "suspend";
    AmdCoreBringUp up(d.view(), d.platform, true, false);
    CHECK(up.init().ok);
    const BringUpResult r = up.suspend();
    CHECK(!r.ok && r.stage == BringUpStage::kSuspend && r.block == 5 && !up.suspended());
  }
  {
    // Before Vega 10 there is no firmware step: a failing SMU firmware load is never reached.
    Device d;
    d.platform.fail_at = "smu-fw";
    AmdCoreBringUp up(d.view(), d.platform, false, false);
    CHECK(up.init().ok);
    // The PSP fails to resume: the firmware step of resume reports it.
    d.psp.fail_at = "resume";
    d.platform.fail_at = "";
    AmdCoreBringUp up2(d.view(), d.platform, true, false);
    CHECK(up2.init().ok && up2.suspend().ok);
    const BringUpResult r = up2.resume();
    CHECK(!r.ok && r.stage == BringUpStage::kResume && r.block == 3);
  }
  // Refused inputs.
  {
    Device d;
    std::vector<IAmdBlock*> with_null = {&d.common, nullptr};
    AmdCoreBringUp up(ArrayView<IAmdBlock* const>(with_null.data(), with_null.size()), d.platform, true, false);
    CHECK(!up.init().ok && d.log.empty());
    std::vector<IAmdBlock*> many(AmdCoreBringUp::kMaxBlocks + 1, &d.common);
    AmdCoreBringUp up2(ArrayView<IAmdBlock* const>(many.data(), many.size()), d.platform, true, false);
    CHECK(!up2.init().ok && d.log.empty());
    up2.fini();
    CHECK(d.log.empty());
  }
}

}  // namespace

int main() {
  test_init_order();
  test_vf_and_old_chips();
  test_failures();
  if (g_failed) {
    printf("AmdCoreBringUpTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdCoreBringUpTest: all passed\n");
  return 0;
}
