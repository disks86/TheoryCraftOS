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

// Engine activity (GuCHuC/IntelUcActivity, docs/Hardware/Intel/GuCHuC.md 15.4): the registration messages (device and per function), the
// buffers written the way the GuC writes them (offsets typed in from 15.4), the change-number cache, a running engine's open interval with
// 32-bit wrap, quanta-ratio totals, tick conversion, the GPM timestamp, and the failure paths.
#include <stdint.h>
#include <stdio.h>
#include <cstring>
#include <vector>
#include "FakeDriverTime.hpp"
#include "FakeIntelUcCtGuc.hpp"
#include "FakeIntelUcGgtt.hpp"
#include "FakeIntelUcGuc.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcActivity.hpp"

using namespace hardware::intel_uc;
using namespace drivertest;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

using Message = FakeIntelUcCtGuc::Message;
using Dwords = std::vector<uint32_t>;
constexpr uint64_t kFloor = 0x200000, kTop = 0xFEE00000;

struct Rig {
  FakeDriverTime time;
  FakeIntelUcGuc guc;
  FakeIntelUcGgtt ggtt;
  FakeIntelUcCtGuc model;
  UcPlatform p;
  UcMmioTransport mmio;
  UcCtChannel ct;
  UcEngineActivity activity;
  std::vector<Dwords> sent;
  bool refuse = false;
  Rig() : guc(time), model(guc, ggtt), mmio(guc.gt, time, p), ct(mmio, ggtt, time, p, kFloor, kTop), activity(ct, ggtt, kFloor, kTop) {
    p.platform = UcPlatformId::LunarLake;
    p.graphics_ip = 2004;
    p.media_ip = 2000;
    model.on_message = [this](const Message& m) {
      sent.push_back(m.hxg);
      return std::vector<Message>{refuse ? FakeIntelUcCtGuc::reply_failure(m.fence, 0x30, 0) : FakeIntelUcCtGuc::reply_success(m.fence, 0)};
    };
    CHECK(ct.enable() == UcCtStatus::Ok);
  }
  void put32(uint64_t ggtt_address, uint32_t v) {
    uint8_t* b = ggtt.at(ggtt_address, 4);
    if (b) std::memcpy(b, &v, 4); else ++g_failed;
  }
  void put64(uint64_t ggtt_address, uint64_t v) {
    put32(ggtt_address, static_cast<uint32_t>(v));
    put32(ggtt_address + 4, static_cast<uint32_t>(v >> 32));
  }
  // The GuC's writes: metadata of `function`, and one entry.
  void meta(uint32_t function, uint32_t hz, uint32_t global) {
    put32(activity.metadata_ggtt() + function * 16, hz);
    put32(activity.metadata_ggtt() + function * 16 + 8, global);
  }
  void entry(uint32_t function, uint32_t cls, uint32_t inst, uint16_t change, uint16_t ratio, uint32_t last, uint64_t active) {
    const uint64_t at = activity.activity_ggtt() + function * 8192ull + (cls * 32 + inst) * 16;
    put32(at, change | uint32_t{ratio} << 16);
    put32(at + 4, last);
    put64(at + 8, active);
  }
};

struct Regs final : hardware::driver::IRegisterSpace {
  uint32_t low = 0, high = 0, rpm = 0;
  uint64_t read(uint64_t offset, uint8_t) override { return offset == 0xA500 ? low : offset == 0xA504 ? high : offset == 0xD00 ? rpm : 0; }
  void write(uint64_t, uint8_t, uint64_t) override {}
  uint64_t length() const override { return 0x400000; }
};

void test_device() {
  Rig rig;
  UcActivitySample s;
  CHECK(rig.activity.sample(0, 0, 0, 0, &s) == UcActivityStatus::NotEnabled);
  CHECK(rig.activity.enable() == UcActivityStatus::Ok);
  const uint32_t meta = static_cast<uint32_t>(rig.activity.metadata_ggtt()), act = static_cast<uint32_t>(rig.activity.activity_ggtt());
  CHECK(act == meta + 4096);
  CHECK(rig.sent.size() == 1 && rig.sent[0] == Dwords({0x0000550C, meta, 0, act, 0}));
  rig.meta(0, 19'200'000, 5);
  rig.entry(0, 0, 0, 1, 0x8000, 1000, 50000);
  rig.entry(0, 3, 2, 1, 0x4000, 0, 777);
  CHECK(rig.activity.sample(0, 0, 0, 0x100001500ull, &s) == UcActivityStatus::Ok);
  CHECK(s.running && s.active_ticks == 50000 + (0x1500 - 1000) && s.quanta_ratio == 0x8000);
  CHECK(rig.activity.sample(0, 3, 2, 0x100001500ull, &s) == UcActivityStatus::Ok && !s.running && s.active_ticks == 777);
  // The GuC rewrites the entry but the global change number stays: the cached copy is used.
  rig.entry(0, 0, 0, 2, 0x8000, 0, 99999);
  CHECK(rig.activity.sample(0, 0, 0, 0x2000, &s) == UcActivityStatus::Ok && s.running && s.active_ticks == 50000 + (0x2000 - 1000));
  rig.meta(0, 19'200'000, 0);   // 0: nothing changed either
  CHECK(rig.activity.sample(0, 0, 0, 0x2000, &s) == UcActivityStatus::Ok && s.running);
  rig.meta(0, 19'200'000, 6);
  CHECK(rig.activity.sample(0, 0, 0, 0x2000, &s) == UcActivityStatus::Ok && !s.running && s.active_ticks == 99999);
  // The open interval across a 32-bit wrap of the timestamp.
  rig.entry(0, 1, 0, 3, 0x8000, 0xFFFFFF00u, 10);
  rig.meta(0, 19'200'000, 7);
  CHECK(rig.activity.sample(0, 1, 0, 0x500000100ull, &s) == UcActivityStatus::Ok && s.active_ticks == 10 + 0x200);
  // Totals and conversion.
  uint64_t ticks = 0;
  CHECK(rig.activity.total_ticks(0, 3, 2, 1'000'000'000, &ticks) == UcActivityStatus::Ok && ticks == 9'600'000);
  CHECK(rig.activity.total_ticks(0, 0, 0, 1'000'000'000, &ticks) == UcActivityStatus::Ok && ticks == 19'200'000);   // the whole engine
  CHECK(rig.activity.ticks_to_ns(0, 19'200'000) == 1'000'000'000 && rig.activity.tsc_frequency_hz(0) == 19'200'000);
  // Out of range.
  CHECK(rig.activity.sample(0, 16, 0, 0, &s) == UcActivityStatus::BadArgument && rig.activity.sample(0, 0, 32, 0, &s) == UcActivityStatus::BadArgument &&
        rig.activity.sample(1, 0, 0, 0, &s) == UcActivityStatus::BadArgument);
  CHECK(rig.ggtt.violations().empty() && rig.model.violations().empty());
}

void test_functions_and_failures() {
  Rig rig;
  CHECK(rig.activity.enable(65) == UcActivityStatus::BadArgument);
  CHECK(rig.activity.enable(3) == UcActivityStatus::Ok);
  const uint32_t meta = static_cast<uint32_t>(rig.activity.metadata_ggtt()), act = static_cast<uint32_t>(rig.activity.activity_ggtt());
  CHECK(act == meta + 4096 && rig.sent.back() == Dwords({0x0000550D, 3, meta, 0, act, 0}));
  rig.meta(2, 38'400'000, 1);
  rig.entry(2, 4, 1, 1, 0x2000, 0, 1234);
  UcActivitySample s;
  CHECK(rig.activity.sample(2, 4, 1, 0, &s) == UcActivityStatus::Ok && s.active_ticks == 1234 && s.quanta_ratio == 0x2000);
  uint64_t ticks = 0;
  CHECK(rig.activity.total_ticks(2, 4, 1, 1'000'000'000, &ticks) == UcActivityStatus::Ok && ticks == 9'600'000);
  CHECK(rig.activity.sample(3, 0, 0, 0, &s) == UcActivityStatus::BadArgument);
  // Back to the device-wide buffer: reallocated, registered again.
  const uint64_t live = rig.ggtt.live();
  CHECK(rig.activity.enable() == UcActivityStatus::Ok && rig.ggtt.live() == live && rig.sent.back()[0] == 0x0000550C);
  // Refused by the GuC: not enabled.
  rig.refuse = true;
  CHECK(rig.activity.enable() == UcActivityStatus::Transport);
  CHECK(rig.activity.sample(0, 0, 0, 0, &s) == UcActivityStatus::NotEnabled && rig.activity.ticks_to_ns(0, 5) == 0);
  rig.activity.release();
  rig.refuse = false;
  rig.ggtt.fail_after(0);
  CHECK(rig.activity.enable() == UcActivityStatus::OutOfMemory);
}

void test_gpm() {
  Regs r;
  r.low = 0x80;
  r.high = 1;
  r.rpm = 2 << 1;   // CTC shift 2: >> 1
  CHECK(uc_gpm_timestamp(r) == (0x100000080ull >> 1));
  r.rpm = 0;
  CHECK(uc_gpm_timestamp(r) == (0x100000080ull >> 3));
  r.rpm = 3 << 1 | 1 | 8;   // other bits ignored
  CHECK(uc_gpm_timestamp(r) == 0x100000080ull);
}

}  // namespace

int main() {
  test_device();
  test_functions_and_failures();
  test_gpm();
  if (g_failed) {
    printf("IntelUcActivityTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelUcActivityTest: all passed\n");
  return 0;
}
