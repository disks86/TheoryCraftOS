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

// What the host tells the GuC after boot (GuCHuC/IntelUcFeatures, docs/Hardware/Intel/GuCHuC.md 8.8, 10.6, 8.4) over the CT channel to the
// GuC CT model: the opt-in KLV list for each version and platform condition, its GGTT buffer as the GuC reads it, no message for an empty
// list, the render/compute yield KLV, the guc_policies layout and GLOBAL_SCHED_POLICY_CHANGE, and the failure paths.
#include <stdint.h>
#include <stdio.h>
#include <vector>
#include "FakeDriverTime.hpp"
#include "FakeIntelUcCtGuc.hpp"
#include "FakeIntelUcGgtt.hpp"
#include "FakeIntelUcGuc.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcFeatures.hpp"

using namespace hardware::intel_uc;
using namespace drivertest;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

namespace {

using Message = FakeIntelUcCtGuc::Message;
constexpr uint64_t kFloor = 0x200000, kTop = 0xFEE00000;

UcPlatform platform(UcPlatformId id, uint16_t graphics, bool media_gt = false) {
  UcPlatform p;
  p.platform = id;
  p.graphics_ip = graphics;
  p.media_ip = media_gt ? 1300 : graphics;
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
  std::vector<uint32_t> opt_in_read;   // what the GuC found at the OPT_IN address
  explicit Rig(UcPlatform platform_)
      : guc(time), model(guc, ggtt), p(platform_), mmio(guc.gt, time, p), ct(mmio, ggtt, time, p, kFloor, kTop) {
    model.on_message = [this](const Message& m) -> std::vector<Message> {
      const uint32_t type = m.hxg[0] >> 28 & 7;
      if ((m.hxg[0] & 0xFFFF) == 0x550E && m.hxg.size() == 4) {
        const uint64_t address = m.hxg[1] | uint64_t{m.hxg[2]} << 32;
        const uint8_t* bytes = ggtt.at(address, uint64_t{m.hxg[3]} * 4);
        for (uint32_t i = 0; bytes && i < m.hxg[3]; ++i)
          opt_in_read.push_back(uint32_t{bytes[4 * i]} | uint32_t{bytes[4 * i + 1]} << 8 | uint32_t{bytes[4 * i + 2]} << 16 | uint32_t{bytes[4 * i + 3]} << 24);
      }
      if (type == 0) return {FakeIntelUcCtGuc::reply_success(m.fence, 0)};
      return {};
    };
  }
};

std::vector<uint32_t> opt_ins(const UcPlatform& p, uint16_t major, uint16_t minor, uint16_t patch, bool uncorrectable, uint8_t compute) {
  UcOptInInputs inputs;
  inputs.submission = UcVersion{major, minor, patch, 0};
  inputs.uncorrectable_error_supported = uncorrectable;
  inputs.exposed_compute_engines = compute;
  uint32_t out[kUcOptInMaxDwords] = {};
  const uint32_t n = uc_build_opt_in_klvs(p, inputs, ArrayView<uint32_t>(out, kUcOptInMaxDwords));
  return std::vector<uint32_t>(out, out + n);
}

void test_opt_in_list() {
  const UcPlatform mtl = platform(UcPlatformId::MeteorLake, 1270);
  CHECK(opt_ins(mtl, 1, 6, 0, true, 1).empty());
  CHECK(opt_ins(mtl, 1, 7, 0, false, 1) == std::vector<uint32_t>({0x40010000}));
  CHECK(opt_ins(mtl, 1, 18, 0, false, 1) == std::vector<uint32_t>({0x40010000}));
  CHECK(opt_ins(mtl, 1, 18, 0, true, 1) == std::vector<uint32_t>({0x40010000, 0x40040000}));
  CHECK(opt_ins(mtl, 1, 18, 4, true, 1) == std::vector<uint32_t>({0x40010000, 0x40040000}));   // not Xe2/PVC: no 0x4003
  const UcPlatform lnl = platform(UcPlatformId::LunarLake, 2004);
  CHECK(opt_ins(lnl, 1, 18, 4, true, 1) == std::vector<uint32_t>({0x40010000, 0x40040000, 0x40030000}));
  CHECK(opt_ins(lnl, 1, 18, 3, true, 1) == std::vector<uint32_t>({0x40010000, 0x40040000}));
  CHECK(opt_ins(lnl, 1, 18, 4, false, 2) == std::vector<uint32_t>({0x40010000}));   // two compute engines exposed
  CHECK(opt_ins(lnl, 1, 18, 4, false, 0) == std::vector<uint32_t>({0x40010000, 0x40030000}));
  CHECK(opt_ins(platform(UcPlatformId::LunarLake, 2004, true), 1, 18, 4, false, 0) == std::vector<uint32_t>({0x40010000}));   // media GT
  CHECK(opt_ins(platform(UcPlatformId::Pvc, 1260), 2, 0, 0, false, 1) == std::vector<uint32_t>({0x40010000, 0x40030000}));
  // A short buffer keeps what fits.
  UcOptInInputs inputs;
  inputs.submission = UcVersion{1, 18, 4, 0};
  inputs.uncorrectable_error_supported = true;
  uint32_t one[1] = {};
  CHECK(uc_build_opt_in_klvs(lnl, inputs, ArrayView<uint32_t>(one, 1)) == 1 && one[0] == 0x40010000);
}

void test_opt_in_send() {
  {
    Rig rig(platform(UcPlatformId::LunarLake, 2004));
    CHECK(rig.ct.enable() == UcCtStatus::Ok);
    UcOptInInputs inputs;
    inputs.submission = UcVersion{1, 20, 0, 0};
    inputs.uncorrectable_error_supported = true;
    inputs.exposed_compute_engines = 1;
    uint32_t sent = 99;
    const uint64_t live = rig.ggtt.live();
    CHECK(uc_send_opt_in_features(rig.ct, rig.ggtt, kFloor, kTop, rig.p, inputs, &sent) == UcCtStatus::Ok);
    CHECK(sent == 3);
    CHECK(rig.opt_in_read == std::vector<uint32_t>({0x40010000, 0x40040000, 0x40030000}));
    const std::vector<Message> got = rig.model.received();
    CHECK(got.size() == 1 && got[0].hxg.size() == 4 && got[0].hxg[0] == 0x0000550E && got[0].hxg[3] == 3);
    CHECK(rig.ggtt.live() == live);   // the list's memory is back
    CHECK(rig.model.violations().empty() && rig.ggtt.violations().empty());
  }
  {
    // Nothing to opt in to: no message, no memory.
    Rig rig(platform(UcPlatformId::MeteorLake, 1270));
    CHECK(rig.ct.enable() == UcCtStatus::Ok);
    UcOptInInputs inputs;
    inputs.submission = UcVersion{1, 5, 0, 0};
    uint32_t sent = 99;
    const uint64_t allocations = rig.ggtt.allocations();
    CHECK(uc_send_opt_in_features(rig.ct, rig.ggtt, kFloor, kTop, rig.p, inputs, &sent) == UcCtStatus::Ok);
    CHECK(sent == 0 && rig.model.received().empty() && rig.ggtt.allocations() == allocations);
  }
  {
    // Refused by the GuC, and no memory.
    Rig rig(platform(UcPlatformId::MeteorLake, 1270));
    CHECK(rig.ct.enable() == UcCtStatus::Ok);
    rig.model.on_message = [](const Message& m) { return std::vector<Message>{FakeIntelUcCtGuc::reply_failure(m.fence, 0x20, 0)}; };
    UcOptInInputs inputs;
    inputs.submission = UcVersion{1, 7, 0, 0};
    uint32_t sent = 99;
    const uint64_t live = rig.ggtt.live();
    CHECK(uc_send_opt_in_features(rig.ct, rig.ggtt, kFloor, kTop, rig.p, inputs, &sent) == UcCtStatus::Failure);
    CHECK(sent == 0 && rig.ggtt.live() == live);
    rig.ggtt.fail_after(0);
    CHECK(uc_send_opt_in_features(rig.ct, rig.ggtt, kFloor, kTop, rig.p, inputs, &sent) == UcCtStatus::OutOfMemory);
    CHECK(rig.ggtt.live() == live);
  }
}

void test_compute_yield() {
  UcPlatform with = platform(UcPlatformId::Dg2, 1255);
  with.compute_engines = 4;
  CHECK(uc_wants_compute_yield(with, UcVersion{1, 1, 0, 0}));
  CHECK(!uc_wants_compute_yield(with, UcVersion{1, 0, 9, 0}));
  CHECK(!uc_wants_compute_yield(platform(UcPlatformId::Dg2, 1255), UcVersion{1, 5, 0, 0}));
  {
    Rig rig(with);
    CHECK(rig.ct.enable() == UcCtStatus::Ok);
    bool sent = false;
    CHECK(uc_send_compute_yield(rig.ct, rig.p, UcVersion{1, 5, 0, 0}, &sent) == UcCtStatus::Ok);
    CHECK(sent);
    const std::vector<Message> got = rig.model.received();
    CHECK(got.size() == 1 && got[0].hxg == std::vector<uint32_t>({0x00000509, 0x10010002, 80, 20}));
  }
  {
    Rig rig(platform(UcPlatformId::Dg2, 1255));
    CHECK(rig.ct.enable() == UcCtStatus::Ok);
    bool sent = true;
    CHECK(uc_send_compute_yield(rig.ct, rig.p, UcVersion{1, 5, 0, 0}, &sent) == UcCtStatus::Ok);
    CHECK(!sent && rig.model.received().empty());
  }
  {
    Rig rig(with);
    bool sent = true;
    CHECK(uc_send_compute_yield(rig.ct, rig.p, UcVersion{1, 5, 0, 0}, &sent) == UcCtStatus::NotEnabled);   // CT not up
    CHECK(!sent);
  }
}

void test_policies() {
  uint8_t bytes[0x60];
  for (uint8_t& b : bytes) b = 0xEE;
  CHECK(uc_write_policies(ByteView(bytes, 0x60), false));
  auto dword = [&](uint32_t offset) { return uint32_t{bytes[offset]} | uint32_t{bytes[offset + 1]} << 8 | uint32_t{bytes[offset + 2]} << 16 | uint32_t{bytes[offset + 3]} << 24; };
  for (uint32_t o = 0; o < 0x40; o += 4) CHECK(dword(o) == 0);
  CHECK(dword(0x40) == 500000 && dword(0x44) == 1 && dword(0x48) == 15 && dword(0x4C) == 0);
  for (uint32_t o = 0x50; o < 0x60; o += 4) CHECK(dword(o) == 0);
  CHECK(uc_write_policies(ByteView(bytes, 0x60), true) && dword(0x4C) == 1);
  CHECK(!uc_write_policies(ByteView(bytes, 0x5C), false));

  Rig rig(platform(UcPlatformId::MeteorLake, 1270));
  CHECK(rig.ct.enable() == UcCtStatus::Ok);
  UcGlobalPolicies policies;
  CHECK(policies.change(rig.ct, rig.ggtt, kFloor, kTop, true) == UcCtStatus::Ok);
  CHECK(policies.allocated());
  const std::vector<Message> got = rig.model.received();
  CHECK(got.size() == 1 && got[0].hxg.size() == 2 && got[0].hxg[0] == 0x20000506 && got[0].hxg[1] == policies.ggtt());
  const uint8_t* in_ggtt = rig.ggtt.at(policies.ggtt(), 0x60);
  CHECK(in_ggtt && in_ggtt[0x4C] == 1 && in_ggtt[0x44] == 1 && in_ggtt[0x48] == 15);
  // A second change reuses the block.
  const uint64_t allocations = rig.ggtt.allocations();
  CHECK(policies.change(rig.ct, rig.ggtt, kFloor, kTop, false) == UcCtStatus::Ok);
  CHECK(rig.ggtt.allocations() == allocations && in_ggtt[0x4C] == 0);
  const uint64_t live = rig.ggtt.live();
  policies.release();
  CHECK(rig.ggtt.live() == live - 1);
  rig.ggtt.fail_after(0);
  CHECK(policies.change(rig.ct, rig.ggtt, kFloor, kTop, false) == UcCtStatus::OutOfMemory);
  CHECK(rig.model.violations().empty() && rig.ggtt.violations().empty());
}

}  // namespace

int main() {
  test_opt_in_list();
  test_opt_in_send();
  test_compute_yield();
  test_policies();
  if (g_failed) {
    printf("IntelUcFeaturesTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelUcFeaturesTest: all passed\n");
  return 0;
}
