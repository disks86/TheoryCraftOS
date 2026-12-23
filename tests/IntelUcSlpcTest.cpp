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

// SLPC and GuC RC (GuCHuC/IntelUcSlpc, docs/Hardware/Intel/GuCHuC.md 15.1, 15.2) against an SLPC model on the CT GuC model: the model keeps
// the shared buffer's global state and task state the way 15.1 describes (running after the reset event, the freq word on a query) and
// records every parameter. The test checks the exact messages and their order for the start sequence on each platform rule (Meteor Lake,
// Panther Lake, Battlemage with its 1200 MHz minimum and Wa_22019338487's caps), slow and failed starts, minimum and maximum with the
// efficient-frequency rule and range checks, the L2-flush cap, shutdown, GuC RC, and the failure paths.
#include <stdint.h>
#include <stdio.h>
#include <map>
#include <vector>
#include "FakeDriverTime.hpp"
#include "FakeIntelUcCtGuc.hpp"
#include "FakeIntelUcGgtt.hpp"
#include "FakeIntelUcGuc.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcSlpc.hpp"

using namespace hardware::intel_uc;
using namespace drivertest;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

using Message = FakeIntelUcCtGuc::Message;
using Dwords = std::vector<uint32_t>;
constexpr uint64_t kFloor = 0x200000, kTop = 0xFEE00000;

UcPlatform platform(UcPlatformId id, uint16_t graphics, uint16_t media, bool media_gt = false) {
  UcPlatform p;
  p.platform = id;
  p.graphics_ip = graphics;
  p.media_ip = media;
  p.media_gt = media_gt;
  return p;
}

struct Rig {
  FakeDriverTime time;
  FakeIntelUcGuc guc;
  FakeIntelUcGgtt ggtt;
  FakeIntelUcCtGuc model;
  UcPlatform p;
  UcMmioTransport mmio;
  UcCtChannel ct;
  UcSlpc slpc;
  // SLPC model.
  std::vector<Dwords> sent;           // SLPC and GUCRC messages, HXG header first
  uint64_t shared = 0;
  int64_t running_after_us = 0;       // < 0: never runs
  bool stop_on_shutdown = true;
  uint32_t freq_word = 0;             // what a query writes
  bool params_while_not_running = false;

  Rig(UcPlatform platform_, UcVersion release = UcVersion{70, 50, 0, 0})
      : guc(time, false, platform_.media_gt), model(guc, ggtt), p(platform_), mmio(guc.gt, time, p), ct(mmio, ggtt, time, p, kFloor, kTop),
        slpc(ct, ggtt, time, p, release, kFloor, kTop) {
    model.on_message = [this](const Message& m) { return handle(m); };
    CHECK(ct.enable() == UcCtStatus::Ok);
  }
  uint32_t* word(uint32_t offset) { return reinterpret_cast<uint32_t*>(ggtt.at(shared + offset, 4)); }
  void set_state(uint32_t state) {
    if (uint32_t* w = word(4)) __atomic_store_n(w, state, __ATOMIC_RELEASE);
  }
  uint32_t state() {
    uint32_t* w = word(4);
    return w ? __atomic_load_n(w, __ATOMIC_ACQUIRE) : 0xDEAD;
  }
  std::vector<Message> handle(const Message& m) {
    const uint32_t action = m.hxg[0] & 0xFFFF;
    if (action != 0x3003 && action != 0x3004) return {};
    sent.push_back(m.hxg);
    std::vector<Message> out;
    if (action == 0x3003) {
      const uint32_t event = m.hxg[1] >> 8, argc = m.hxg[1] & 0xFF;
      if (argc + 2 != m.hxg.size()) printf("  (argc %u does not match)\n", argc), ++g_failed;
      if (event == 0) {
        shared = m.hxg[2];
        if (!word(0) || *word(0) != 8192) printf("  (shared size not 8192)\n"), ++g_failed;
        set_state(1);
        if (running_after_us == 0) set_state(3);
        else if (running_after_us > 0) time.at(running_after_us, [this] { set_state(3); });
      } else if (event == 1) {
        if (stop_on_shutdown) set_state(0);
      } else if (event == 5) {
        if (m.hxg[2] != shared) printf("  (query of another buffer)\n"), ++g_failed;
        if (uint32_t* w = word(132)) *w = freq_word;
        if (uint32_t* w = word(128)) *w = 1;
        out.push_back(FakeIntelUcCtGuc::reply_success(m.fence, 0));
      } else if (event == 6 || event == 7) {
        if (state() != 3) params_while_not_running = true;
      }
    }
    return out;
  }
  // Parameter sets in order, as (id, value).
  std::vector<std::pair<uint32_t, uint32_t>> params() const {
    std::vector<std::pair<uint32_t, uint32_t>> out;
    for (const Dwords& m : sent)
      if ((m[0] & 0xFFFF) == 0x3003 && (m[1] >> 8) == 6) out.push_back({m[2], m[3]});
    return out;
  }
};

using Params = std::vector<std::pair<uint32_t, uint32_t>>;
constexpr uint32_t ratio(uint32_t mhz) { return (mhz * 3 + 25) / 50; }

UcFusedFrequencies fused(uint32_t rp0, uint32_t rpn, uint32_t rpe) {
  UcFusedFrequencies f;
  f.rp0_mhz = rp0;
  f.rpn_mhz = rpn;
  f.rpe_mhz = rpe;
  return f;
}

void test_meteor_lake() {
  Rig rig(platform(UcPlatformId::MeteorLake, 1270, 1300));
  rig.freq_word = 0xFF | ratio(300) << 8;   // max 4250 MHz (above RP0), min 300 MHz
  CHECK(rig.slpc.start(fused(2250, 100, 600), UcSlpcOptions{}) == UcSlpcStatus::Ok);
  CHECK(rig.slpc.running() && !rig.slpc.slow_start());
  CHECK(rig.sent.size() == 5);
  CHECK(rig.sent[0] == Dwords({0x20003003, 0x0002, static_cast<uint32_t>(rig.slpc.ggtt()), 0}));
  CHECK(rig.sent[1] == Dwords({0x00003003, 0x0502, static_cast<uint32_t>(rig.slpc.ggtt()), 0}));
  CHECK(rig.params() == Params({{7, 2250}, {26, 1}, {27, 0}}));
  CHECK(rig.slpc.max_mhz() == 2250 && rig.slpc.min_mhz() == 300);
  CHECK(!rig.params_while_not_running);
  // Minimum below and above RPe, out of range, maximum.
  rig.sent.clear();
  CHECK(rig.slpc.set_min(500) == UcSlpcStatus::Ok);
  CHECK(rig.slpc.set_min(700) == UcSlpcStatus::Ok);
  CHECK(rig.slpc.set_min(99) == UcSlpcStatus::OutOfRange && rig.slpc.set_min(2251) == UcSlpcStatus::OutOfRange);
  CHECK(rig.slpc.set_max(2000) == UcSlpcStatus::Ok && rig.slpc.set_max(3000) == UcSlpcStatus::OutOfRange);
  CHECK(rig.params() == Params({{28, 1}, {6, 500}, {28, 0}, {6, 700}, {7, 2000}}));
  CHECK(rig.slpc.min_mhz() == 700 && rig.slpc.max_mhz() == 2000);
  CHECK(rig.slpc.unset_parameter(27) == UcSlpcStatus::Ok && rig.sent.back() == Dwords({0x20003003, 0x0701, 27}));
  CHECK(rig.slpc.set_rc_mode(3) == UcSlpcStatus::Ok && rig.sent.back() == Dwords({0x20003003, 0x0602, 21, 3}));
  // Query decodes all four fields.
  rig.freq_word = ratio(2000) | ratio(700) << 8 | ratio(1500) << 16 | ratio(300) << 24;
  UcSlpcLimits limits;
  uint32_t task = 0;
  CHECK(rig.slpc.query(&limits, &task) == UcSlpcStatus::Ok && task == 1);
  CHECK(limits.max_unslice_mhz == 2000 && limits.min_unslice_mhz == 700 && limits.max_slice_mhz == 1500 && limits.min_slice_mhz == 300);
  // No L2-flush cap on Meteor Lake.
  CHECK(rig.slpc.l2_flush_begin(rig.guc.gt) == UcSlpcStatus::Ok && rig.slpc.l2_flush_end() == UcSlpcStatus::Ok);
  CHECK(rig.slpc.finish_load() == UcSlpcStatus::Ok);
  // GuC RC to the firmware and back.
  rig.sent.clear();
  CHECK(rig.slpc.setup_gucrc(true) == UcSlpcStatus::Ok && rig.slpc.setup_gucrc(false) == UcSlpcStatus::Ok);
  CHECK(rig.sent == std::vector<Dwords>({Dwords({0x20003004, 1}), Dwords({0x20003004, 0})}));
  // Shutdown, then nothing may be set.
  CHECK(rig.slpc.shutdown() == UcSlpcStatus::Ok && !rig.slpc.running());
  CHECK(rig.sent.back() == Dwords({0x20003003, 0x0102, static_cast<uint32_t>(rig.slpc.ggtt()), 0}));
  CHECK(rig.slpc.set_max(2000) == UcSlpcStatus::NotRunning && rig.slpc.query(&limits) == UcSlpcStatus::NotRunning);
  CHECK(rig.slpc.setup_gucrc(true) == UcSlpcStatus::NotRunning);
  // A restart reuses the buffer and re-applies the user's limits (maximum first).
  rig.sent.clear();
  rig.freq_word = ratio(1800) | ratio(300) << 8;
  UcSlpcOptions user;
  user.user_min_mhz = 400;
  user.user_max_mhz = 1600;
  user.power_profile = kSlpcPowerProfileSaving;
  const uint64_t ggtt = rig.slpc.ggtt();
  CHECK(rig.slpc.start(fused(2250, 100, 600), user) == UcSlpcStatus::Ok && rig.slpc.ggtt() == ggtt);
  CHECK(rig.params() == Params({{7, 1600}, {28, 1}, {6, 400}, {26, 1}, {27, 1}}));
  CHECK(rig.model.violations().empty() && rig.ggtt.violations().empty());
}

void test_start_timing() {
  {
    Rig rig(platform(UcPlatformId::MeteorLake, 1270, 1300));
    rig.running_after_us = 100'000;
    CHECK(rig.slpc.start(fused(2250, 100, 600), UcSlpcOptions{}) == UcSlpcStatus::Ok && rig.slpc.slow_start());
  }
  {
    Rig rig(platform(UcPlatformId::MeteorLake, 1270, 1300));
    rig.running_after_us = -1;
    const uint64_t before = rig.time.now_us();
    CHECK(rig.slpc.start(fused(2250, 100, 600), UcSlpcOptions{}) == UcSlpcStatus::StartTimeout);
    CHECK(rig.time.now_us() - before >= 1'005'000 && rig.time.now_us() - before < 1'010'000);
    CHECK(rig.sent.size() == 1);   // nothing after the reset event
    CHECK(rig.slpc.set_min(500) == UcSlpcStatus::NotRunning);
  }
  {
    Rig rig(platform(UcPlatformId::MeteorLake, 1270, 1300));
    rig.stop_on_shutdown = false;
    CHECK(rig.slpc.shutdown() == UcSlpcStatus::NotRunning);   // never started
    CHECK(rig.slpc.start(fused(2250, 100, 600), UcSlpcOptions{}) == UcSlpcStatus::Ok);
    const uint64_t before = rig.time.now_us();
    CHECK(rig.slpc.shutdown() == UcSlpcStatus::ShutdownTimeout);
    CHECK(rig.time.now_us() - before >= 5'000 && rig.time.now_us() - before < 20'000);
  }
  {
    // Bad fused values or user limits; no GGTT memory; the CT down.
    Rig rig(platform(UcPlatformId::MeteorLake, 1270, 1300));
    CHECK(rig.slpc.start(fused(0, 0, 0), UcSlpcOptions{}) == UcSlpcStatus::OutOfRange);
    CHECK(rig.slpc.start(fused(100, 200, 150), UcSlpcOptions{}) == UcSlpcStatus::OutOfRange);
    UcSlpcOptions bad;
    bad.user_max_mhz = 9999;
    CHECK(rig.slpc.start(fused(2250, 100, 600), bad) == UcSlpcStatus::OutOfRange);
    rig.ggtt.fail_after(0);
    CHECK(rig.slpc.start(fused(2250, 100, 600), UcSlpcOptions{}) == UcSlpcStatus::OutOfMemory);
    rig.ggtt.fail_after(-1);
    CHECK(rig.ct.disable(true) == UcCtStatus::Ok);
    CHECK(rig.slpc.start(fused(2250, 100, 600), UcSlpcOptions{}) == UcSlpcStatus::Transport);
    rig.slpc.release();
    CHECK(rig.ggtt.live() == 2);   // only the CT rings are left
  }
}

void test_panther_lake() {
  {
    Rig rig(platform(UcPlatformId::PantherLake, 3000, 3000), UcVersion{70, 48, 0, 0});
    rig.freq_word = ratio(2000) | ratio(400) << 8;
    CHECK(rig.slpc.start(fused(2500, 100, 600), UcSlpcOptions{}) == UcSlpcStatus::Ok);
    CHECK(rig.params() == Params({{4, 0}, {5, 1}, {29, 3}, {26, 1}, {27, 0}}));
  }
  {
    Rig rig(platform(UcPlatformId::PantherLake, 3000, 3000), UcVersion{70, 47, 0, 0});
    rig.freq_word = ratio(2000) | ratio(400) << 8;
    CHECK(rig.slpc.start(fused(2500, 100, 600), UcSlpcOptions{}) == UcSlpcStatus::Ok);
    CHECK(rig.params() == Params({{4, 0}, {5, 1}, {26, 1}, {27, 0}}));
  }
  {
    // The media GT (media 30.00 at an unknown stepping: Wa_22019338487 needs A0..B0) gets no IBC version.
    Rig rig(platform(UcPlatformId::PantherLake, 3000, 3000, true), UcVersion{70, 50, 0, 0});
    rig.freq_word = ratio(1000) | ratio(400) << 8;
    CHECK(rig.slpc.start(fused(1300, 100, 600), UcSlpcOptions{}) == UcSlpcStatus::Ok);
    CHECK(rig.params() == Params({{4, 0}, {5, 1}, {26, 1}, {27, 0}}));
  }
}

struct FrequencyGt final : hardware::driver::IRegisterSpace {
  uint32_t ratio_now = 0;
  uint32_t reads = 0, drop_after = 0;
  uint64_t read(uint64_t offset, uint8_t) override {
    if (offset != 0xC60) return 0;
    if (++reads > drop_after) ratio_now = ratio(2600);
    return ratio_now;
  }
  void write(uint64_t, uint8_t, uint64_t) override {}
  uint64_t length() const override { return 0x400000; }
};

void test_battlemage() {
  // Battlemage primary GT (graphics 20.01): the 1200 MHz minimum, then Wa_22019338487's caps (2133 MHz) until finish_load().
  Rig rig(platform(UcPlatformId::Battlemage, 2001, 1301));
  rig.freq_word = ratio(2850) | ratio(400) << 8;
  CHECK(rig.slpc.start(fused(2850, 400, 1500), UcSlpcOptions{}) == UcSlpcStatus::Ok);
  CHECK(rig.params() == Params({{28, 1}, {6, 1200}, {7, 2133}, {28, 0}, {6, 1500}, {26, 1}, {27, 0}}));
  CHECK(rig.slpc.min_mhz() == 1500 && rig.slpc.max_mhz() == 2133);
  rig.sent.clear();
  CHECK(rig.slpc.finish_load() == UcSlpcStatus::Ok);
  CHECK(rig.params() == Params({{7, 2850}, {28, 1}, {6, 1200}}));
  CHECK(rig.slpc.finish_load() == UcSlpcStatus::Ok && rig.params().size() == 3);   // once only
  // The L2-flush cap: 2600 MHz while the flush runs; the actual frequency drops after a few polls.
  rig.sent.clear();
  FrequencyGt gt;
  gt.ratio_now = ratio(2850);
  gt.drop_after = 5;
  CHECK(rig.slpc.l2_flush_begin(gt) == UcSlpcStatus::Ok);
  CHECK(rig.params() == Params({{7, 2600}}) && gt.reads == 6);
  CHECK(rig.slpc.l2_flush_end() == UcSlpcStatus::Ok);
  CHECK(rig.params() == Params({{7, 2600}, {7, 2850}}));
  // A frequency that never drops: 100 ms, then the caller is told.
  gt.reads = 0;
  gt.drop_after = 1'000'000;
  gt.ratio_now = ratio(2850);
  CHECK(rig.slpc.l2_flush_begin(gt) == UcSlpcStatus::FrequencyTimeout);
  CHECK(rig.slpc.l2_flush_end() == UcSlpcStatus::Ok);
  // Battlemage G21's media GT: the minimum too.
  UcPlatform g21 = platform(UcPlatformId::Battlemage, 2001, 1301, true);
  g21.bmg_g21 = true;
  Rig media(g21);
  media.freq_word = ratio(1000) | ratio(400) << 8;
  CHECK(media.slpc.start(fused(1300, 400, 600), UcSlpcOptions{}) == UcSlpcStatus::Ok);
  CHECK(media.params() == Params({{28, 0}, {6, 1200}, {26, 1}, {27, 0}}));
  // PVC: no GuC RC message.
  Rig pvc(platform(UcPlatformId::Pvc, 1260, 1260));
  CHECK(pvc.slpc.setup_gucrc(true) == UcSlpcStatus::NotSupported && pvc.sent.empty());
}

void test_decode() {
  const UcSlpcLimits l = uc_slpc_decode_freq(0x12345678);
  CHECK(l.max_unslice_mhz == (0x78 * 50 + 1) / 3 && l.min_unslice_mhz == (0x56 * 50 + 1) / 3 && l.max_slice_mhz == (0x34 * 50 + 1) / 3 &&
        l.min_slice_mhz == (0x12 * 50 + 1) / 3);
  CHECK(uc_slpc_status_name(UcSlpcStatus::FrequencyTimeout)[0] != '?');
}

}  // namespace

int main() {
  test_meteor_lake();
  test_start_timing();
  test_panther_lake();
  test_battlemage();
  test_decode();
  if (g_failed) {
    printf("IntelUcSlpcTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelUcSlpcTest: all passed\n");
  return 0;
}
