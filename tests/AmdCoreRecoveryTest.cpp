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

// Host test of the amdgpu core's hang recovery (AmdgpuCore.md 15.2, 15.4): the ladder a job time-out walks (soft recovery within 10 ms,
// queue reset, IP soft reset, full reset), the direct full reset of the other triggers, the exact order of the full reset's steps with
// the blocks' suspend and resume, the VRAM-lost check against the reset magic (kept with MODE2, lost with MODE1 or a changed GART), the
// new magic after a loss, and a failure at every step.
#include <stdio.h>
#include <string>
#include <vector>
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreRecovery.hpp"

using namespace hardware::amd_core;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

using Log = std::vector<std::string>;

struct Block final : IAmdBlock {
  Block(Log& log, const char* name, BlockGroup g) : log(log), name(name), g(g) {}
  BlockGroup group() const override { return g; }
  bool step(const char* what) {
    log.push_back(std::string(what) + ":" + name);
    return fail != what;
  }
  bool sw_init() override { return step("sw"); }
  bool hw_init() override { return step("hw"); }
  bool late_init() override { return step("late"); }
  void set_clock_gating(bool on) override { step(on ? "cg" : "nocg"); }
  void set_power_gating(bool on) override { step(on ? "pg" : "nopg"); }
  bool suspend() override { return step("suspend"); }
  bool resume() override { return step("resume"); }
  void hw_fini() override { step("hwfini"); }
  void sw_fini() override { step("swfini"); }
  Log& log;
  const char* name;
  BlockGroup g;
  std::string fail;
};

struct Platform final : IBringUpPlatform, IRecoveryPlatform {
  Platform(Log& log, drivertest::FakeDriverTime& time) : log(log), time(time), gart(256, 0x5A) {}
  bool step(const char* what) {
    log.push_back(what);
    return fail != what;
  }
  // IBringUpPlatform
  bool allocate_mc_scratch_page() override { return step("scratch"); }
  bool after_gmc_hw_init() override { return step("after-gmc"); }
  bool create_ib_pools() override { return step("ib-pools"); }
  bool allocate_firmware_buffer() override { return step("fw-buffer"); }
  bool load_smu_firmware() override { return step("smu-fw"); }
  bool finish_init() override { return step("finish"); }
  bool record_reset_magic() override { return step("magic"); }
  bool restore_partition_mode() override { return step("partition"); }
  void undo_gmc_steps() override { step("undo-gmc"); }
  // IRecoveryPlatform
  bool soft_recovery_possible() override { return soft_possible; }
  void kill_guilty_waves() override {
    ++kills;
    log.push_back("kill");
  }
  bool guilty_fence_signaled() override { return signal_after_kills != 0 && kills >= signal_after_kills; }
  bool reset_queue() override { return step("queue-reset") && queue_reset_ok; }
  bool soft_reset_ip() override { return step("ip-reset") && ip_reset_ok; }
  void stop_schedulers() override { step("stop"); }
  void mark_guilty_job() override { step("guilty"); }
  bool skip_coredump() override { return skip_dump; }
  void dump_ip_state() override { step("dump"); }
  bool reset(ResetMethod m) override {
    last_method = m;
    if (clobber_gart) gart[3] ^= 0xFF;
    return step("reset");
  }
  bool post() override { return step("post"); }
  ConstByteView gart_table() override { return ConstByteView(gart.data(), gart.size()); }
  void vram_lost() override {
    ++vram_lost_count;
    step("vram-lost");
  }
  void restore_user_queues() override { step("user-queues"); }
  void resume_ras() override { step("ras"); }
  bool run_ib_tests() override { return step("ib-tests"); }
  void restart_schedulers(bool resubmit) override { step(resubmit ? "restart+resubmit" : "restart"); }

  Log& log;
  drivertest::FakeDriverTime& time;
  std::vector<uint8_t> gart;
  std::string fail;
  bool soft_possible = true, queue_reset_ok = false, ip_reset_ok = false, skip_dump = false, clobber_gart = false;
  uint32_t kills = 0, signal_after_kills = 0, vram_lost_count = 0;
  ResetMethod last_method = ResetMethod::kLegacy;
};

struct Rig {
  Rig()
      : common(log, "common", BlockGroup::kCommon),
        gmc(log, "gmc", BlockGroup::kGmc),
        ih(log, "ih", BlockGroup::kIh),
        psp(log, "psp", BlockGroup::kPsp),
        dm(log, "dm", BlockGroup::kDisplay),
        gfx(log, "gfx", BlockGroup::kGc),
        platform(log, time),
        list{&common, &gmc, &ih, &psp, &dm, &gfx},
        bringup(ArrayView<IAmdBlock* const>(list, 6), platform, true, false),
        recovery(platform, bringup, magic, time) {
    bool ok = bringup.init().ok && bringup.late_init().ok && magic.record(platform.gart_table());
    CHECK(ok);
    log.clear();
  }
  Log log;
  drivertest::FakeDriverTime time;
  Block common, gmc, ih, psp, dm, gfx;
  Platform platform;
  IAmdBlock* list[6];
  AmdCoreBringUp bringup;
  ResetMagic magic;
  AmdCoreRecovery recovery;
};

size_t index_of(const Log& log, const std::string& s) {
  for (size_t i = 0; i < log.size(); ++i) {
    if (log[i] == s) return i;
  }
  return SIZE_MAX;
}

void test_ladder() {
  {
    // Soft recovery: the third kill makes the fence signal.
    Rig r;
    r.platform.signal_after_kills = 3;
    const RecoveryResult res = r.recovery.recover(RecoveryTrigger::kJobTimeout, ResetMethod::kMode1);
    CHECK(res.recovered && res.level == RecoveryLevel::kSoftRecovery);
    CHECK(r.platform.kills == 3 && r.time.total_delay_us() == 200);
    CHECK(index_of(r.log, "queue-reset") == SIZE_MAX);
  }
  {
    // The fence never signals: 10 ms of kills, then the queue reset works.
    Rig r;
    r.platform.queue_reset_ok = true;
    const RecoveryResult res = r.recovery.recover(RecoveryTrigger::kJobTimeout, ResetMethod::kMode1);
    CHECK(res.recovered && res.level == RecoveryLevel::kQueueReset);
    CHECK(r.time.total_delay_us() >= AmdCoreRecovery::kSoftRecoveryUs && r.time.total_delay_us() <= AmdCoreRecovery::kSoftRecoveryUs + 100);
    CHECK(r.platform.kills == 101);
  }
  {
    // No soft recovery on this ring (a VF, or an SDMA ring); queue reset fails; IP soft reset works.
    Rig r;
    r.platform.soft_possible = false;
    r.platform.ip_reset_ok = true;
    const RecoveryResult res = r.recovery.recover(RecoveryTrigger::kJobTimeout, ResetMethod::kMode1);
    CHECK(res.recovered && res.level == RecoveryLevel::kIpSoftReset && r.platform.kills == 0);
    CHECK(r.log == Log({"queue-reset", "ip-reset"}));
  }
  {
    // Nothing smaller works: the full reset.
    Rig r;
    r.platform.soft_possible = false;
    const RecoveryResult res = r.recovery.recover(RecoveryTrigger::kJobTimeout, ResetMethod::kMode2);
    CHECK(res.recovered && res.level == RecoveryLevel::kFullReset && !res.vram_lost);
    CHECK(r.log[0] == "queue-reset" && r.log[1] == "ip-reset" && r.log[2] == "stop");
  }
  // Other triggers skip the ladder.
  for (RecoveryTrigger t : {RecoveryTrigger::kRasFatal, RecoveryTrigger::kUserRequest, RecoveryTrigger::kUserQueueHang}) {
    Rig r;
    r.platform.signal_after_kills = 1;
    const RecoveryResult res = r.recovery.recover(t, ResetMethod::kMode2);
    CHECK(res.recovered && res.level == RecoveryLevel::kFullReset && r.platform.kills == 0 && r.log[0] == "stop");
  }
}

void test_full_reset_order() {
  Rig r;
  const RecoveryResult res = r.recovery.full_reset(ResetMethod::kMode2);
  CHECK(res.recovered && !res.vram_lost && r.platform.last_method == ResetMethod::kMode2);
  // 1-2: stop, guilty, dump, suspend (gating off, display first); 3-4: reset, POST; 5: phase 1; 6: firmware, partition, rest, display;
  // 8: late init and gating, user queues, RAS; 9: IB tests, restart with resubmission.
  const Log head = {"stop", "guilty", "dump"};
  CHECK(Log(r.log.begin(), r.log.begin() + 3) == head);
  const size_t suspend_dm = index_of(r.log, "suspend:dm"), suspend_gfx = index_of(r.log, "suspend:gfx"), reset = index_of(r.log, "reset");
  CHECK(suspend_dm < suspend_gfx && suspend_gfx < reset);
  const Log middle = {"reset", "post", "resume:common", "resume:gmc", "resume:ih", "resume:psp", "smu-fw", "partition", "resume:gfx",
                      "resume:dm", "late:common"};
  CHECK(Log(r.log.begin() + reset, r.log.begin() + reset + middle.size()) == middle);
  const Log tail = {"user-queues", "ras", "ib-tests", "restart+resubmit"};
  CHECK(Log(r.log.end() - tail.size(), r.log.end()) == tail);
  CHECK(index_of(r.log, "magic") == SIZE_MAX);   // VRAM kept: no new magic
  // Gating comes back once, from the late init (not also from the resume).
  uint32_t cg = 0;
  for (const std::string& s : r.log) cg += s == "cg:gfx";
  CHECK(cg == 1);
  // No coredump when it is skipped.
  Rig q;
  q.platform.skip_dump = true;
  CHECK(q.recovery.full_reset(ResetMethod::kMode2).recovered && index_of(q.log, "dump") == SIZE_MAX);
}

void test_vram_lost() {
  {
    // MODE1 always loses VRAM: counter, and a new magic of the (now different) GART table.
    Rig r;
    r.platform.clobber_gart = true;
    const RecoveryResult res = r.recovery.full_reset(ResetMethod::kMode1);
    CHECK(res.recovered && res.vram_lost && r.platform.vram_lost_count == 1);
    CHECK(index_of(r.log, "vram-lost") > index_of(r.log, "resume:ih") && index_of(r.log, "vram-lost") < index_of(r.log, "smu-fw"));
    CHECK(r.magic.matches(r.platform.gart_table()));   // re-recorded
  }
  {
    // MODE2 with a GART table that changed: lost by the magic test.
    Rig r;
    r.platform.clobber_gart = true;
    const RecoveryResult res = r.recovery.full_reset(ResetMethod::kMode2);
    CHECK(res.vram_lost && r.platform.vram_lost_count == 1 && r.magic.matches(r.platform.gart_table()));
  }
  {
    // BACO always loses it, even with an unchanged table.
    Rig r;
    CHECK(r.recovery.full_reset(ResetMethod::kBaco).vram_lost);
  }
}

void test_failures() {
  struct Case {
    const char* platform_fail;
    const char* block;
    const char* block_fail;
    RecoveryStep step;
  };
  const Case cases[] = {
      {"reset", nullptr, nullptr, RecoveryStep::kReset},
      {"post", nullptr, nullptr, RecoveryStep::kPost},
      {nullptr, "gmc", "resume", RecoveryStep::kResumePhase1},
      {"smu-fw", nullptr, nullptr, RecoveryStep::kResumeRest},
      {"partition", nullptr, nullptr, RecoveryStep::kResumeRest},
      {nullptr, "gfx", "resume", RecoveryStep::kResumeRest},
      {nullptr, "dm", "late", RecoveryStep::kLateInit},
      {"ib-tests", nullptr, nullptr, RecoveryStep::kIbTests},
  };
  for (const Case& c : cases) {
    Rig r;
    if (c.platform_fail) r.platform.fail = c.platform_fail;
    if (c.block) {
      for (Block* b : {&r.common, &r.gmc, &r.ih, &r.psp, &r.dm, &r.gfx}) {
        if (std::string(b->name) == c.block) b->fail = c.block_fail;
      }
    }
    const RecoveryResult res = r.recovery.full_reset(ResetMethod::kMode2);
    CHECK(!res.recovered && res.failed_step == c.step);
    CHECK(index_of(r.log, "restart+resubmit") == SIZE_MAX);   // schedulers stay stopped on a failed recovery
  }
  {
    // A block that fails to suspend does not stop the reset.
    Rig r;
    r.gfx.fail = "suspend";
    CHECK(r.recovery.full_reset(ResetMethod::kMode2).recovered);
  }
  {
    // The new magic cannot be taken (the GART view is too short).
    Rig r;
    r.platform.gart.resize(16);
    const RecoveryResult res = r.recovery.full_reset(ResetMethod::kMode1);
    CHECK(!res.recovered && res.failed_step == RecoveryStep::kResetMagic);
  }
}

}  // namespace

int main() {
  test_ladder();
  test_full_reset_order();
  test_vram_lost();
  test_failures();
  if (g_failed) {
    printf("AmdCoreRecoveryTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdCoreRecoveryTest: all passed\n");
  return 0;
}
