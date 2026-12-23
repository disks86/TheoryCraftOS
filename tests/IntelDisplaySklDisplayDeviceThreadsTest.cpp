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


// IntelDisplaySklDisplayDevice from four threads at once (docs/Hardware/Intel/DisplaySkylakeAndLater.md 14.1, 15.6, 12.16.3), on the
// Ice Lake model of FakeIntelDisplaySklDevice.hpp with real threads (tests/HostThreads.cpp):
//   - a commit thread switching the HDMI monitor between its two modes (each mode set replaces the FBC instance and re-arms the
//     pipe's underrun reporting);
//   - an interrupt thread raising FIFO underruns on pipe A, running the fast routine (the interrupt line) and the thread half
//     (service(), which hands the underrun to FBC);
//   - a monitor thread re-reading the connectors and the EDID;
//   - a present thread calling present() (the FBC nuke under the device lock while the commit thread replaces FBC and the
//     framebuffer).
// Nothing may crash or race (also run under ThreadSanitizer); afterwards the device is consistent: one CFB at most, FBC on, the
// underrun reporting of the last mode set open, and one more underrun reported exactly once.
#include <stdint.h>
#include <stdio.h>
#include <atomic>
#include <chrono>
#include <thread>
#include <vector>
#include "DmaArena.hpp"
#include "FakeDriverTime.hpp"
#include "FakeIntelDisplaySklDevice.hpp"
#include "FakeIntelDisplaySklVbt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklDisplayDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklRegisters.hpp"
#include "RegisterModel.hpp"

using namespace hardware::intel_display_skl;
using drivertest::DmaArena;
using drivertest::FakeDriverTime;
using drivertest::FakeIntelDisplaySklDevice;
using drivertest::FakeIntelDisplaySklHost;
using drivertest::FakeVbt;
using drivertest::FakeVbtChild;
using drivertest::RegisterModel;

static int g_failed = 0;
#define CHECK(...)                                                        \
  do {                                                                    \
    if (!(__VA_ARGS__)) {                                                 \
      printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__);             \
      __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED);                 \
    }                                                                     \
  } while (0)

namespace {

constexpr uint16_t kHdmiType = 0x60D2;
constexpr uint8_t kDvoHdmiB = 1;
constexpr uint8_t kPinB = 2;
constexpr uint32_t kEnable = 1u << 31, kUnderrun = 1u << 31;
constexpr uint32_t kMasterCtl = 0x44200, kGfxMstr = 0x190010;

DisplayInfo icl() {
  DisplayInfo info;
  const bool ok = base_capabilities(identify_pci(0x8A52), 11, 0, Stepping{}, &info);
  CHECK(ok);
  info.reference_khz = 38400;
  return info;
}

void test_commit_interrupts_and_detection() {
  FakeIntelDisplaySklDevice hw;
  RegisterModel& r = hw.r;
  FakeDriverTime time;
  FakeIntelDisplaySklHost host;
  DmaArena arena;
  FakeVbt fake_vbt;
  fake_vbt.children.push_back(FakeVbtChild().type(kHdmiType).dvo(kDvoHdmiB).ddc(2));
  const std::vector<uint8_t> vbt = fake_vbt.build();
  hw.plug(kPinB, drivertest::monitor_edid(true));
  // GEN11: DE pipe A's IIR (write one to clear) seen through GFX_MSTR_IRQ bit 16 and DISPLAY_INT_CTL bit 16.
  const uint32_t iir = reg::Gen8DePipeIir(kPipeA), imr = reg::Gen8DePipeImr(kPipeA);
  r.define(iir).write_one_to_clear();
  r.define(kMasterCtl).on_read([&r, iir](uint64_t v) -> uint64_t { return (v & 0x80000000u) | (r.peek(iir) ? 1u << 16 : 0u); });
  r.define(kGfxMstr).on_read([&r, iir](uint64_t v) -> uint64_t { return (v & 0x80000000u) | (r.peek(iir) ? 1u << 16 : 0u); });

  IntelDisplaySklDeviceConfig c;
  c.allocator = &arena;
  c.registers = &r;
  c.time = &time;
  c.info = icl();
  c.pch = PchType::Icp;
  c.host = &host;
  c.vbt = ConstByteView(vbt.data(), vbt.size());
  IntelDisplaySklDisplayDevice dev(c);
  CHECK(dev.initialize() && dev.fbc_enabled() && dev.mode_count() == 2);
  CHECK(host.routine != nullptr);

  std::atomic<bool> done{false};
  std::atomic<uint32_t> commits{0}, failures{0}, fired{0};
  std::thread commit([&] {
    for (uint32_t i = 0; i < 60; ++i) {
      if (!dev.set_mode(i & 1u)) failures.fetch_add(1);
      commits.fetch_add(1);
      // Give the interrupt thread a chance to hit the armed pipe (at most 20 ms of real time) before the next mode set masks it.
      const uint32_t seen = dev.underruns(kPipeA);
      for (uint32_t spin = 0; spin < 200 && dev.underruns(kPipeA) == seen; ++spin) std::this_thread::sleep_for(std::chrono::microseconds(100));
    }
    done.store(true);
  });
  std::thread interrupts([&] {
    while (!done.load()) {
      r.poke(iir, kUnderrun);
      if (host.fire()) fired.fetch_add(1);
      dev.service();
    }
  });
  std::thread monitor([&] {
    uint8_t edid[512];
    while (!done.load()) {
      (void)dev.refresh_connectors();
      CHECK(dev.read_edid(0, ByteView(edid, sizeof(edid))) == 256);
    }
  });
  std::atomic<uint32_t> presents{0};
  std::thread presenter([&] {
    while (!done.load()) {
      dev.present();
      presents.fetch_add(1);
    }
  });
  commit.join();
  interrupts.join();
  monitor.join();
  presenter.join();
  CHECK(presents.load() != 0);
  CHECK(commits.load() == 60 && failures.load() == 0);
  CHECK(fired.load() != 0);
  // Every underrun the device took was reported once per arming: never more reports than mode sets (plus the first light).
  CHECK(dev.underruns(kPipeA) >= 1 && dev.underruns(kPipeA) <= 61);
  // One CFB at most is held, and the stolen-memory count went back with every FBC instance that was replaced.
  CHECK(host.fbc.live <= 1);
  CHECK(dev.fbc_enabled() == (host.fbc.live == 1));

  // Quiet again: a mode set re-arms pipe A, FBC compresses, and the next underrun is reported exactly once and turns FBC off.
  r.poke(iir, 0);
  CHECK(dev.set_mode(0) && dev.width() == 1920);
  CHECK((r.peek(imr) & kUnderrun) == 0);
  CHECK(dev.fbc_enabled() && (r.peek(reg::IlkDpfcControl(0)) & kEnable) != 0);
  const uint32_t before = dev.underruns(kPipeA);
  r.poke(iir, kUnderrun);
  CHECK(host.fire());
  dev.service();
  CHECK(dev.underruns(kPipeA) == before + 1);
  CHECK((r.peek(imr) & kUnderrun) != 0);
  CHECK((r.peek(reg::IlkDpfcControl(0)) & kEnable) == 0);
  dev.shutdown();
}

}  // namespace

int main() {
  setvbuf(stdout, nullptr, _IONBF, 0);
  test_commit_interrupts_and_detection();
  if (g_failed == 0) printf("IntelDisplaySklDisplayDeviceThreadsTest: all passed\n");
  return g_failed == 0 ? 0 : 1;
}
