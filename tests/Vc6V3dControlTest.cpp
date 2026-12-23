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

// The non-job register sequences of docs/Hardware/Broadcom/VideoCoreVIandVII.md: invariant state (7.2), interrupt sources (7.4, 14.2), cache
// invalidation and cleaning with GFXH-1897 (10.5), the SMS (15.2), the bridge reset (15.4), the GMP and GCA idling (15.3), with every timeout.
#include <stdio.h>
#include <string.h>
#include <thread>
#include <vector>
#include "FakeDriverTime.hpp"
#include "FakeVc6V3dHardware.hpp"
#include "Hardware/GraphicsProcessingUnit/Broadcom/VideoCoreVIandVII/Vc6V3dControl.hpp"

using namespace hardware::vc6_v3d;
using drivertest::FakeVc6V3dHardware;
using H = drivertest::FakeVc6V3dHardware;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

namespace {

void test_invariant_state() {
  {
    FakeVc6V3dHardware hw(33);
    write_invariant_state(hw.core, 33);
    CHECK(hw.core.wrote_exactly({{H::kMiscCfg, 1}, {H::kL2tflsta, 0}, {H::kL2tflend, 0xFFFFFFFF}}));
  }
  for (const uint32_t v : {41u, 42u, 71u}) {
    FakeVc6V3dHardware hw(v);
    write_invariant_state(hw.core, v);
    CHECK(hw.core.wrote_exactly({{H::kL2tflsta, 0}, {H::kL2tflend, 0xFFFFFFFF}}));
  }
}

void test_interrupts() {
  // Section 14.2: core OUTOMEM 2, FLDONE 1, FRDONE 0, CSDDONE 7 (6 on 7.1), GMPV 5 below 7.1; hub WRV 5, PTI 4, CAP 3, TFUC 1, GMPV 6 on 7.1.
  CHECK(core_interrupt_sources(42) == ((1u << 2) | (1u << 1) | 1u | (1u << 7) | (1u << 5)));
  CHECK(core_interrupt_sources(71) == ((1u << 2) | (1u << 1) | 1u | (1u << 6)));
  CHECK(hub_interrupt_sources(42) == ((1u << 5) | (1u << 4) | (1u << 3) | (1u << 1)));
  CHECK(hub_interrupt_sources(71) == ((1u << 5) | (1u << 4) | (1u << 3) | (1u << 1) | (1u << 6)));
  for (const uint32_t v : {42u, 71u}) {
    FakeVc6V3dHardware hw(v);
    hw.raise_core(0xFFFF);
    hw.raise_hub(0x7F);
    enable_interrupts(hw.hub, hw.core, v);
    const uint32_t cs = core_interrupt_sources(v), hs = hub_interrupt_sources(v);
    CHECK(hw.core.wrote_exactly({{H::kCoreIntClr, 0xFFFFFFFF}, {H::kCoreIntMskSet, ~cs}, {H::kCoreIntMskClr, cs}}));
    CHECK(hw.hub.wrote_exactly({{H::kHubIntClr, 0xFFFFFFFF}, {H::kHubIntMskSet, ~hs}, {H::kHubIntMskClr, hs}}));
    CHECK(hw.core.peek(H::kCoreIntSts) == 0 && hw.hub.peek(H::kHubIntSts) == 0);
    CHECK(hw.core.peek(H::kCoreIntMskSts) == ~cs && hw.hub.peek(H::kHubIntMskSts) == ~hs);
    mask_interrupts(hw.hub, hw.core);
    CHECK(hw.core.peek(H::kCoreIntMskSts) == 0xFFFFFFFF && hw.hub.peek(H::kHubIntMskSts) == 0xFFFFFFFF);
  }
}

void test_caches() {
  // Invalidate: GCA L3 below 4.1, then L2T flush (mode 0), then the slice caches.
  {
    FakeVc6V3dHardware hw(33);
    drivertest::FakeDriverTime time;
    Vc6V3dCaches caches(hw.core, &hw.gca, time, 33);
    caches.invalidate();
    CHECK(hw.gca.writes_to(H::kGcaCacheCtrl) == std::vector<uint64_t>{1});
    CHECK(hw.core.wrote_exactly({{H::kL2tcactl, 1}, {H::kSlcactl, 0x0F0F0F0F}}));
    CHECK(time.total_delay_us() == 0);   // no wait (section 10.5 step 3)
  }
  for (const uint32_t v : {42u, 71u}) {
    FakeVc6V3dHardware hw(v);
    drivertest::FakeDriverTime time;
    Vc6V3dCaches caches(hw.core, nullptr, time, v);
    caches.invalidate();
    CHECK(hw.core.wrote_exactly({{H::kL2tcactl, 1}, {H::kSlcactl, 0x0F0F0F0F}}));
    // Clean right after: below 7.1 the flush in flight is waited for before L2TCACTL is written again (GFXH-1897).
    hw.core.clear_log();
    CHECK(caches.clean() == CacheStatus::Ok);
    CHECK(hw.core.wrote_exactly({{H::kL2tcactl, 0x100}, {H::kL2tcactl, 1 | (2u << 1)}}));
    if (v < 71) CHECK(hw.gfxh1897_violations == 0);
    CHECK(hw.wcf_flushes == 1 && hw.l2t_flushes == 2);
    CHECK((hw.core.peek(H::kL2tcactl) & 0x101) == 0);
  }
  // On 7.1 the first wait is not made: a flush still in flight is not waited for before TMUWCF.
  {
    FakeVc6V3dHardware hw(71);
    drivertest::FakeDriverTime time;
    Vc6V3dCaches caches(hw.core, nullptr, time, 71);
    hw.busy_reads = 0;
    caches.invalidate();
    hw.core.clear_log();
    CHECK(caches.clean() == CacheStatus::Ok);
    const std::vector<drivertest::RegisterModel::Access> a = hw.core.accesses();
    CHECK(!a.empty() && a.front().write && a.front().offset == H::kL2tcactl && a.front().value == 0x100);
  }
  // Each wait running out.
  {
    FakeVc6V3dHardware hw(42);
    drivertest::FakeDriverTime time;
    Vc6V3dCaches caches(hw.core, nullptr, time, 42);
    hw.l2t_stuck = true;
    caches.invalidate();
    const uint64_t start = time.now_us();
    CHECK(caches.clean() == CacheStatus::FlushBusyTimeout && time.now_us() - start >= kSequenceTimeoutUs);
    CHECK(hw.core.writes_to(H::kL2tcactl).size() == 1);   // nothing written over the busy flush
  }
  {
    FakeVc6V3dHardware hw(42);
    drivertest::FakeDriverTime time;
    Vc6V3dCaches caches(hw.core, nullptr, time, 42);
    hw.wcf_stuck = true;
    CHECK(caches.clean() == CacheStatus::WriteCombinerTimeout);
    CHECK(hw.core.writes_to(H::kL2tcactl) == std::vector<uint64_t>{0x100});
  }
  {
    FakeVc6V3dHardware hw(71);
    drivertest::FakeDriverTime time;
    Vc6V3dCaches caches(hw.core, nullptr, time, 71);
    hw.l2t_stuck = true;
    CHECK(caches.clean() == CacheStatus::CleanTimeout);
  }
  for (int s = 0; s <= static_cast<int>(CacheStatus::GcaTimeout); ++s) CHECK(strcmp(cache_status_name(static_cast<CacheStatus>(s)), "?") != 0);
  // Threads: invalidates and cleans interleave without ever writing over a running flush (GFXH-1897 counted by the model).
  {
    FakeVc6V3dHardware hw(42);
    drivertest::FakeDriverTime time;
    Vc6V3dCaches caches(hw.core, nullptr, time, 42);
    std::vector<std::thread> threads;
    int failures = 0;
    for (int t = 0; t < 4; ++t) {
      threads.emplace_back([&, t] {
        for (int i = 0; i < 50; ++i) {
          if ((i + t) & 1) caches.invalidate();
          else if (caches.clean() != CacheStatus::Ok) __atomic_fetch_add(&failures, 1, __ATOMIC_RELAXED);
        }
      });
    }
    for (std::thread& t : threads) t.join();
    CHECK(failures == 0);
  }
}

void test_sms() {
  FakeVc6V3dHardware hw(71);
  drivertest::FakeDriverTime time;
  // Power on: TEE_CS = CLEAR_POWER_OFF (bit 29) until idle, then REE_CS = 4 until neither 0xa nor 0xb.
  CHECK(sms_power_on(hw.sms, time) == SmsStatus::Ok);
  CHECK(hw.sms.wrote_exactly({{H::kSmsTeeCs, 1u << 29}, {H::kSmsReeCs, 4}}));
  CHECK(hw.sms_resets == 1 && (hw.sms.read(H::kSmsReeCs, 4) & 0xF) == 0);
  hw.sms.clear_log();
  CHECK(sms_power_off(hw.sms, time) == SmsStatus::Ok);
  CHECK(hw.sms.wrote_exactly({{H::kSmsTeeCs, 1u << 30}}) && (hw.sms.read(H::kSmsTeeCs, 4) & 0xF) == 0xd);
  // Timeouts.
  hw.sms_stuck = true;
  uint64_t before = time.now_us();
  CHECK(sms_power_on(hw.sms, time) == SmsStatus::PowerOnTimeout && time.now_us() - before >= kSequenceTimeoutUs);
  hw.sms_stuck = false;
  CHECK(sms_power_on(hw.sms, time) == SmsStatus::Ok);
  hw.sms_stuck = true;
  before = time.now_us();
  CHECK(sms_reset(hw.sms, time) == SmsStatus::ResetTimeout && time.now_us() - before >= kSequenceTimeoutUs);
  hw.sms_stuck = false;
  CHECK(sms_reset(hw.sms, time) == SmsStatus::Ok);
  hw.sms_stuck = true;
  CHECK(sms_power_off(hw.sms, time) == SmsStatus::PowerOffTimeout);
  for (int s = 0; s <= static_cast<int>(SmsStatus::PowerOffTimeout); ++s) CHECK(strcmp(sms_status_name(static_cast<SmsStatus>(s)), "?") != 0);
}

void test_bridge() {
  {
    FakeVc6V3dHardware hw(33);   // bridge major revision 2
    CHECK(bridge_reset(hw.bridge, hw.hub) == BridgeStatus::Ok);
    CHECK(hw.bridge.wrote_exactly({{H::kBridgeSwInit0, 1}, {H::kBridgeSwInit0, 0}}));
    CHECK(hw.hub.wrote_exactly({{H::kHubAxicfg, 0xF}}));   // GFXH-1383
  }
  {
    FakeVc6V3dHardware hw(41);   // major revision 7
    CHECK(bridge_reset(hw.bridge, hw.hub) == BridgeStatus::Ok);
    CHECK(hw.bridge.wrote_exactly({{H::kBridgeSwInit1, 1}, {H::kBridgeSwInit1, 0}}) && hw.hub.writes().empty());
  }
  {
    FakeVc6V3dHardware hw(41);
    hw.bridge.define(H::kBridgeRevision).reset_value(0x0305);
    hw.bridge.reset();
    CHECK(bridge_reset(hw.bridge, hw.hub) == BridgeStatus::UnknownRevision && hw.bridge.writes().empty());
  }
}

void test_gmp_gca() {
  for (const uint32_t v : {42u, 71u}) {
    FakeVc6V3dHardware hw(v);
    drivertest::FakeDriverTime time;
    CHECK(gmp_stop(hw.hub, hw.core, time, v));
    drivertest::RegisterModel& right = v >= 71 ? hw.hub : hw.core;
    drivertest::RegisterModel& wrong = v >= 71 ? hw.core : hw.hub;
    CHECK(right.writes_to(hw.gmp_cfg()) == std::vector<uint64_t>{2} && wrong.writes().empty());
    gmp_release(hw.hub, hw.core, v);
    CHECK(right.writes_to(hw.gmp_cfg()).back() == 0 && wrong.writes().empty());
    hw.gmp_stuck = true;
    const uint64_t before = time.now_us();
    CHECK(!gmp_stop(hw.hub, hw.core, time, v) && time.now_us() - before >= kSequenceTimeoutUs);
  }
  FakeVc6V3dHardware hw(33);
  drivertest::FakeDriverTime time;
  CHECK(gca_safe_shutdown(hw.gca, time));
  CHECK(hw.gca.writes_to(H::kGcaSafeShutdown) == std::vector<uint64_t>{1});
  FakeVc6V3dHardware stuck(33);
  stuck.gca_stuck = true;
  CHECK(!gca_safe_shutdown(stuck.gca, time));
}

}  // namespace

int main() {
  test_invariant_state();
  test_interrupts();
  test_caches();
  test_sms();
  test_bridge();
  test_gmp_gca();
  if (g_failed) {
    printf("Vc6V3dControlTest: %d failed\n", g_failed);
    return 1;
  }
  printf("Vc6V3dControlTest: all passed\n");
  return 0;
}
