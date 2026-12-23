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

// VF control and FLR on the PF (GuCHuC/IntelUcPfControl, docs/Hardware/Intel/GuCHuC.SrIov.md 6) against the CT GuC model: the exact
// PF2GUC_VF_CONTROL messages, the state machine (every command from every state), the notifications and their time-outs (0.5 s for
// "pause done" and "FLR done", 5 s for the clean-up and for the whole FLR), the clean-up order (FLR start, owner, VF_SW_FLAG registers
// in the VF's window, FLR finish) on Tiger Lake, Lunar Lake and a media GT, Mismatch and its recovery by FLR, VF_STATE_NOTIFY routing,
// and four threads controlling different VFs while an interrupt thread drains the G2H ring.
#include <stdint.h>
#include <stdio.h>
#include <atomic>
#include <functional>
#include <thread>
#include <utility>
#include <vector>
#include "FakeDriverTime.hpp"
#include "FakeIntelUcCtGuc.hpp"
#include "FakeIntelUcGgtt.hpp"
#include "FakeIntelUcGuc.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcPfControl.hpp"

using namespace hardware::intel_uc;
using namespace drivertest;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

namespace {

using Message = FakeIntelUcCtGuc::Message;

UcPlatform platform(UcPlatformId id, uint16_t graphics, bool media_gt = false) {
  UcPlatform p;
  p.platform = id;
  p.graphics_ip = graphics;
  p.media_ip = media_gt ? 1300 : graphics;
  p.media_gt = media_gt;
  return p;
}

struct Owner final : IUcPfControlOwner {
  std::atomic<int> flr_asked{0}, enabled{0}, fixups{0}, cleanups{0};
  std::atomic<uint32_t> last_vf{0};
  std::function<bool(uint32_t)> cleanup;
  void flr_requested(uint32_t vfid) override {
    ++flr_asked;
    last_vf = vfid;
  }
  void vfs_enabled() override { ++enabled; }
  void fixup_done(uint32_t vfid) override {
    ++fixups;
    last_vf = vfid;
  }
  bool flr_cleanup(uint32_t vfid) override {
    ++cleanups;
    return cleanup ? cleanup(vfid) : true;
  }
};

struct Listener final : IUcCtListener {
  UcPfVfControl* control = nullptr;
  std::atomic<int> other{0};
  void on_event(uint16_t action, uint32_t data0, ArrayView<const uint32_t> payload) override {
    if (!control || !control->on_event(action, data0, payload)) ++other;
  }
  void on_fast_request_failed(uint16_t, uint16_t, uint16_t, uint16_t) override {}
  void on_broken(UcCtBreak) override {}
};

struct Rig {
  FakeDriverTime time;
  FakeIntelUcGuc guc;
  FakeIntelUcGgtt ggtt;
  FakeIntelUcCtGuc model;
  UcPlatform p;
  UcMmioTransport mmio;
  UcCtChannel ct;
  Owner owner;
  Listener listener;
  UcPfVfControl control;
  std::mutex log_mutex;
  std::vector<std::pair<uint32_t, uint32_t>> commands;   // (vfid, command)
  std::vector<std::string> order;                       // commands, clean-ups and register writes as they happened
  // How the GuC answers a command: by default success, then the notification the command causes.
  std::function<std::vector<Message>(const Message&, uint32_t vfid, uint32_t command)> answer;

  explicit Rig(UcPlatform platform_, uint32_t vfs = 8)
      : guc(time, false, platform_.media_gt), model(guc, ggtt), p(platform_), mmio(guc.gt, time, p), ct(mmio, ggtt, time, p, 0x200000, 0xFEE00000),
        control(ct, time, guc.gt, owner, p, vfs) {
    listener.control = &control;
    ct.set_listener(&listener);
    answer = [](const Message& m, uint32_t vfid, uint32_t command) {
      std::vector<Message> out = {FakeIntelUcCtGuc::reply_success(m.fence, 0)};
      if (command == 1) out.push_back(FakeIntelUcCtGuc::event(0x5106, {vfid, 3}));   // pause done
      if (command == 4) out.push_back(FakeIntelUcCtGuc::event(0x5106, {vfid, 2}));   // FLR done
      return out;
    };
    model.on_message = [this](const Message& m) -> std::vector<Message> {
      if ((m.hxg[0] & 0xFFFF) == 0x5506 && m.hxg.size() == 3) {
        {
          std::lock_guard<std::mutex> guard(log_mutex);
          commands.push_back({m.hxg[1], m.hxg[2]});
          order.push_back("cmd " + std::to_string(m.hxg[1]) + ":" + std::to_string(m.hxg[2]));
        }
        return answer(m, m.hxg[1], m.hxg[2]);
      }
      return {FakeIntelUcCtGuc::reply_success(m.fence, 0)};
    };
    owner.cleanup = [this](uint32_t vfid) {
      std::lock_guard<std::mutex> guard(log_mutex);
      order.push_back("cleanup " + std::to_string(vfid));
      return true;
    };
    CHECK(ct.enable() == UcCtStatus::Ok);
  }
  std::vector<std::pair<uint32_t, uint32_t>> take_commands() {
    std::lock_guard<std::mutex> guard(log_mutex);
    std::vector<std::pair<uint32_t, uint32_t>> out = commands;
    commands.clear();
    return out;
  }
};

using Commands = std::vector<std::pair<uint32_t, uint32_t>>;

void test_helpers() {
  CHECK(uc_vf_ggtt_pte(0) == 1 && uc_vf_ggtt_pte(1) == 5 && uc_vf_ggtt_pte(63) == (1 | 63 << 2) && uc_vf_ggtt_pte(0x3FF) == 0xFFD);
  CHECK(uc_vf_register_stride(platform(UcPlatformId::TigerLake, 1200)) == 0x1000);
  CHECK(uc_vf_register_stride(platform(UcPlatformId::Dg2, 1255)) == 0x400 && uc_vf_register_stride(platform(UcPlatformId::LunarLake, 2004)) == 0x400);
}

void test_pause_resume_stop() {
  Rig rig(platform(UcPlatformId::LunarLake, 2004));
  CHECK(rig.control.state(2) == UcVfState::Ready);
  CHECK(rig.control.pause(2) == UcVfControlStatus::Ok);
  CHECK(rig.control.state(2) == UcVfState::Paused);
  CHECK(rig.control.resume(2) == UcVfControlStatus::Ok);
  CHECK(rig.control.state(2) == UcVfState::Ready);
  CHECK(rig.control.stop(2) == UcVfControlStatus::Ok);
  CHECK(rig.control.state(2) == UcVfState::Stopped);
  CHECK(rig.take_commands() == Commands({{2, 1}, {2, 2}, {2, 3}}));
  const std::vector<Message> got = rig.model.received();
  CHECK(got.size() == 3 && got[0].hxg == std::vector<uint32_t>({0x00005506, 2, 1}));
  // Commands that do not apply.
  CHECK(rig.control.pause(2) == UcVfControlStatus::WrongState);
  CHECK(rig.control.resume(2) == UcVfControlStatus::WrongState);
  CHECK(rig.control.stop(2) == UcVfControlStatus::WrongState);
  CHECK(rig.control.resume(3) == UcVfControlStatus::WrongState);   // Ready
  CHECK(rig.control.pause(3) == UcVfControlStatus::Ok);
  CHECK(rig.control.pause(3) == UcVfControlStatus::WrongState);
  CHECK(rig.control.stop(3) == UcVfControlStatus::Ok);             // from Paused
  CHECK(rig.take_commands() == Commands({{3, 1}, {3, 3}}));
  // VF numbers.
  CHECK(rig.control.pause(0) == UcVfControlStatus::BadVf && rig.control.pause(9) == UcVfControlStatus::BadVf);
  CHECK(rig.control.flr(0) == UcVfControlStatus::BadVf && rig.control.flr(64) == UcVfControlStatus::BadVf);
  CHECK(rig.take_commands().empty());
  CHECK(rig.model.violations().empty());
}

void test_pause_timing() {
  {
    // "Pause done" before the answer to the command: still seen.
    Rig rig(platform(UcPlatformId::LunarLake, 2004));
    rig.answer = [](const Message& m, uint32_t vfid, uint32_t) {
      return std::vector<Message>{FakeIntelUcCtGuc::event(0x5106, {vfid, 3}), FakeIntelUcCtGuc::reply_success(m.fence, 0)};
    };
    CHECK(rig.control.pause(1) == UcVfControlStatus::Ok);
  }
  {
    // Late but in time (0.4 s), and too late (0.6 s).
    Rig rig(platform(UcPlatformId::LunarLake, 2004));
    uint64_t delay = 400'000;
    rig.answer = [&rig, &delay](const Message& m, uint32_t vfid, uint32_t) {
      rig.model.post_later(delay, FakeIntelUcCtGuc::event(0x5106, {vfid, 3}));
      return std::vector<Message>{FakeIntelUcCtGuc::reply_success(m.fence, 0)};
    };
    CHECK(rig.control.pause(1) == UcVfControlStatus::Ok);
    delay = 600'000;
    const uint64_t before = rig.time.now_us();
    CHECK(rig.control.pause(2) == UcVfControlStatus::Timeout);
    CHECK(rig.time.now_us() - before >= kVfPauseDoneTimeoutUs);
    CHECK(rig.control.state(2) == UcVfState::Mismatch);
    // The late notification arrives; an FLR brings the VF back.
    rig.time.advance(1'000'000);
    rig.ct.receive();
    rig.answer = [](const Message& m, uint32_t vfid, uint32_t command) {
      std::vector<Message> out = {FakeIntelUcCtGuc::reply_success(m.fence, 0)};
      if (command == 4) out.push_back(FakeIntelUcCtGuc::event(0x5106, {vfid, 2}));
      return out;
    };
    CHECK(rig.control.flr(2) == UcVfControlStatus::Ok && rig.control.state(2) == UcVfState::Ready);
    // A "pause done" left over from the earlier pause does not count for the next one.
    CHECK(rig.control.pause(2) == UcVfControlStatus::Timeout);
  }
}

void test_rejections() {
  Rig rig(platform(UcPlatformId::LunarLake, 2004));
  rig.answer = [](const Message& m, uint32_t, uint32_t) { return std::vector<Message>{FakeIntelUcCtGuc::reply_failure(m.fence, 0xC, 0)}; };
  CHECK(rig.control.pause(1) == UcVfControlStatus::Rejected && rig.control.state(1) == UcVfState::Mismatch);
  CHECK(rig.control.pause(1) == UcVfControlStatus::WrongState && rig.control.resume(1) == UcVfControlStatus::WrongState);
  CHECK(rig.control.stop(1) == UcVfControlStatus::WrongState);
  CHECK(rig.control.stop(2) == UcVfControlStatus::Rejected && rig.control.state(2) == UcVfState::Mismatch);
  CHECK(rig.control.flr(1) == UcVfControlStatus::Rejected && rig.control.state(1) == UcVfState::Mismatch);
  // Only an FLR recovers.
  Rig ok(platform(UcPlatformId::LunarLake, 2004));
  ok.answer = [](const Message& m, uint32_t, uint32_t) { return std::vector<Message>{FakeIntelUcCtGuc::reply_failure(m.fence, 0xC, 0)}; };
  CHECK(ok.control.pause(4) == UcVfControlStatus::Rejected);
  ok.answer = [](const Message& m, uint32_t vfid, uint32_t command) {
    std::vector<Message> out = {FakeIntelUcCtGuc::reply_success(m.fence, 0)};
    if (command == 4) out.push_back(FakeIntelUcCtGuc::event(0x5106, {vfid, 2}));
    return out;
  };
  CHECK(ok.control.flr(4) == UcVfControlStatus::Ok && ok.control.state(4) == UcVfState::Ready && ok.control.flrs(4) == 1);
  // Resume refused: Mismatch; resume with CT down: back to Paused.
  Rig r(platform(UcPlatformId::LunarLake, 2004));
  CHECK(r.control.pause(5) == UcVfControlStatus::Ok);
  CHECK(r.ct.disable(true) == UcCtStatus::Ok);
  CHECK(r.control.resume(5) == UcVfControlStatus::Transport && r.control.state(5) == UcVfState::Paused);
  CHECK(r.control.ct_status() == UcCtStatus::NotEnabled);
  CHECK(r.control.stop(5) == UcVfControlStatus::Transport && r.control.state(5) == UcVfState::Paused);
  CHECK(r.control.pause(6) == UcVfControlStatus::Transport && r.control.state(6) == UcVfState::Ready);
  CHECK(r.control.flr(6) == UcVfControlStatus::Transport && r.control.state(6) == UcVfState::Mismatch);
  CHECK(r.ct.enable() == UcCtStatus::Ok);
  r.answer = [](const Message& m, uint32_t, uint32_t) { return std::vector<Message>{FakeIntelUcCtGuc::reply_failure(m.fence, 0xC, 0)}; };
  CHECK(r.control.resume(5) == UcVfControlStatus::Rejected && r.control.state(5) == UcVfState::Mismatch);
}

void test_flr(UcPlatform p, uint32_t vfid, uint32_t first_register) {
  Rig rig(p);
  rig.guc.gt.clear_log();
  CHECK(rig.control.pause(vfid) == UcVfControlStatus::Ok);
  // The GuC reports the PCI FLR; the owner runs flr().
  CHECK(rig.model.post(FakeIntelUcCtGuc::event(0x5106, {vfid, 1})));
  rig.ct.receive();
  CHECK(rig.owner.flr_asked == 1 && rig.owner.last_vf == vfid);
  // The register writes come after the clean-up.
  rig.owner.cleanup = [&rig, first_register](uint32_t v) {
    std::lock_guard<std::mutex> guard(rig.log_mutex);
    rig.order.push_back("cleanup " + std::to_string(v) + " writes " + std::to_string(rig.guc.gt.writes_to(first_register).size()));
    return true;
  };
  const uint64_t writes_before = rig.guc.gt.write_count();
  CHECK(rig.control.flr(vfid) == UcVfControlStatus::Ok);
  CHECK(rig.control.state(vfid) == UcVfState::Ready && rig.control.flrs(vfid) == 1);
  const std::string id = std::to_string(vfid);
  CHECK(rig.order == std::vector<std::string>({"cmd " + id + ":1", "cmd " + id + ":4", "cleanup " + id + " writes 0", "cmd " + id + ":5"}));
  // The four VF_SW_FLAG registers in the VF's window, zeroed.
  std::vector<uint64_t> zeroed;
  for (const RegisterModel::Write& w : rig.guc.gt.writes()) {
    if (w.offset >= first_register && w.offset < first_register + 16 && w.value == 0) zeroed.push_back(w.offset);
  }
  CHECK(zeroed == std::vector<uint64_t>({first_register, first_register + 4, first_register + 8, first_register + 12}));
  CHECK(rig.guc.gt.write_count() > writes_before);
  CHECK(rig.model.violations().empty());
}

void test_flr_failures() {
  {
    // No "FLR done": 0.5 s, Mismatch, no clean-up.
    Rig rig(platform(UcPlatformId::LunarLake, 2004));
    rig.answer = [](const Message& m, uint32_t, uint32_t) { return std::vector<Message>{FakeIntelUcCtGuc::reply_success(m.fence, 0)}; };
    const uint64_t before = rig.time.now_us();
    CHECK(rig.control.flr(1) == UcVfControlStatus::Timeout);
    CHECK(rig.time.now_us() - before >= kVfFlrDoneTimeoutUs && rig.time.now_us() - before < kVfFlrDoneTimeoutUs + 100'000);
    CHECK(rig.control.state(1) == UcVfState::Mismatch && rig.owner.cleanups == 0);
    CHECK(rig.take_commands() == Commands({{1, 4}}));
  }
  {
    Rig rig(platform(UcPlatformId::LunarLake, 2004));
    rig.owner.cleanup = [](uint32_t) { return false; };
    CHECK(rig.control.flr(1) == UcVfControlStatus::CleanupFailed && rig.control.state(1) == UcVfState::Mismatch);
    CHECK(rig.take_commands() == Commands({{1, 4}}));   // no FLR finish
    CHECK(rig.guc.gt.writes_to(0x190240 + 0x400).empty());
  }
  {
    // The clean-up takes longer than 5 s.
    Rig rig(platform(UcPlatformId::LunarLake, 2004));
    rig.owner.cleanup = [&rig](uint32_t) {
      rig.time.advance(5'000'001);
      return true;
    };
    CHECK(rig.control.flr(1) == UcVfControlStatus::Timeout && rig.control.state(1) == UcVfState::Mismatch);
    CHECK(rig.take_commands() == Commands({{1, 4}}));
  }
  {
    // Each part in time, the whole FLR not: FLR done after 0.4 s, clean-up 4.7 s.
    Rig rig(platform(UcPlatformId::LunarLake, 2004));
    rig.answer = [&rig](const Message& m, uint32_t vfid, uint32_t command) {
      if (command == 4) rig.model.post_later(400'000, FakeIntelUcCtGuc::event(0x5106, {vfid, 2}));
      return std::vector<Message>{FakeIntelUcCtGuc::reply_success(m.fence, 0)};
    };
    rig.owner.cleanup = [&rig](uint32_t) {
      rig.time.advance(4'700'000);
      return true;
    };
    CHECK(rig.control.flr(1) == UcVfControlStatus::Timeout && rig.control.state(1) == UcVfState::Mismatch);
    CHECK(rig.take_commands() == Commands({{1, 4}}));
    // 4.5 s is in time.
    rig.owner.cleanup = [&rig](uint32_t) {
      rig.time.advance(4'500'000);
      return true;
    };
    CHECK(rig.control.flr(1) == UcVfControlStatus::Ok && rig.control.state(1) == UcVfState::Ready);
  }
  {
    // FLR finish refused.
    Rig rig(platform(UcPlatformId::LunarLake, 2004));
    rig.answer = [](const Message& m, uint32_t vfid, uint32_t command) {
      if (command == 5) return std::vector<Message>{FakeIntelUcCtGuc::reply_failure(m.fence, 0xC, 0)};
      std::vector<Message> out = {FakeIntelUcCtGuc::reply_success(m.fence, 0)};
      if (command == 4) out.push_back(FakeIntelUcCtGuc::event(0x5106, {vfid, 2}));
      return out;
    };
    CHECK(rig.control.flr(1) == UcVfControlStatus::Rejected && rig.control.state(1) == UcVfState::Mismatch && rig.control.flrs(1) == 0);
    CHECK(rig.control.flr_finish(2) == UcVfControlStatus::WrongState);   // not in an FLR
  }
  {
    // Several GTs: start on each, clean up once, finish on each.
    Rig a(platform(UcPlatformId::Pvc, 1260)), b(platform(UcPlatformId::Pvc, 1260));
    CHECK(a.control.flr_start(3) == UcVfControlStatus::Ok && b.control.flr_start(3) == UcVfControlStatus::Ok);
    CHECK(a.control.state(3) == UcVfState::Flr);
    a.control.flr_clear_registers(3);
    b.control.flr_clear_registers(3);
    CHECK(a.control.flr_finish(3) == UcVfControlStatus::Ok && b.control.flr_finish(3) == UcVfControlStatus::Ok);
    CHECK(a.control.state(3) == UcVfState::Ready && b.control.flrs(3) == 1);
    CHECK(a.guc.gt.writes_to(0x190240 + 3 * 0x400) == std::vector<uint64_t>({0}));
  }
}

void test_events() {
  Rig rig(platform(UcPlatformId::LunarLake, 2004), 4);
  CHECK(rig.model.post(FakeIntelUcCtGuc::event(0x5106, {0, 1})));   // VFs enabled
  CHECK(rig.model.post(FakeIntelUcCtGuc::event(0x5106, {2, 4})));   // fix-up done
  CHECK(rig.model.post(FakeIntelUcCtGuc::event(0x5106, {5, 1})));   // not an enabled VF: ignored
  CHECK(rig.model.post(FakeIntelUcCtGuc::event(0x5106, {2, 9})));   // an unknown event
  CHECK(rig.model.post(FakeIntelUcCtGuc::event(0x5106, {2})));      // short
  CHECK(rig.model.post(FakeIntelUcCtGuc::event(0x5104, {2, 0x8A05})));   // not ours
  rig.ct.receive();
  CHECK(rig.owner.enabled == 1 && rig.owner.fixups == 1 && rig.owner.last_vf == 2 && rig.owner.flr_asked == 0);
  CHECK(rig.listener.other == 1);
}

void test_threads() {
  Rig rig(platform(UcPlatformId::LunarLake, 2004), 8);
  std::atomic<int> good{0};
  std::atomic<bool> stop{false};
  std::thread interrupts([&] {
    while (!stop) rig.ct.receive();
  });
  std::vector<std::thread> threads;
  for (uint32_t t = 1; t <= 4; ++t) {
    threads.emplace_back([&, t] {
      for (int i = 0; i < 30; ++i) {
        const bool paused = rig.control.pause(t) == UcVfControlStatus::Ok;
        const bool resumed = rig.control.resume(t) == UcVfControlStatus::Ok;
        const bool flr = i % 10 == 0 ? rig.control.flr(t) == UcVfControlStatus::Ok : true;
        if (paused && resumed && flr) ++good;
      }
    });
  }
  for (std::thread& thread : threads) thread.join();
  stop = true;
  interrupts.join();
  CHECK(good == 120);
  for (uint32_t t = 1; t <= 4; ++t) CHECK(rig.control.state(t) == UcVfState::Ready && rig.control.flrs(t) == 3);
  CHECK(rig.model.violations().empty());
}

}  // namespace

int main() {
  test_helpers();
  test_pause_resume_stop();
  test_pause_timing();
  test_rejections();
  test_flr(platform(UcPlatformId::LunarLake, 2004), 2, 0x190240 + 2 * 0x400);
  test_flr(platform(UcPlatformId::TigerLake, 1200), 2, 0x190240 + 2 * 0x1000);
  test_flr(platform(UcPlatformId::LunarLake, 2004, true), 7, 0x190310 + 7 * 0x400);
  test_flr_failures();
  test_events();
  test_threads();
  if (g_failed) {
    printf("IntelUcPfControlTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelUcPfControlTest: all passed\n");
  return 0;
}
