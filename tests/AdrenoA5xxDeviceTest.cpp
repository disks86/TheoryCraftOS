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

// Host test of the A5xx device (docs/Hardware/Qualcomm/AdrenoA5xx.md 7, 10, 14, 15): start (firmware, rings, interrupt, power on, init) and
// stop with nothing left on or mapped, submit and wait through the interrupt and polled, a missing firmware file and a failing power-on undone,
// runtime suspend after the idle delay and the full init on the next submit, the hang check and recovery (blame, power cycle, init, resubmit),
// system suspend refused while work is stuck and accepted when drained, the debugfs reset reading the firmware again, and config checks.
#include <stdio.h>
#include <string>
#include <vector>
#include "DmaArena.hpp"
#include "DriverEventLog.hpp"
#include "FakeAdrenoA5xxGpuMap.hpp"
#include "FakeAdrenoA5xxRingCp.hpp"
#include "FakeDriverTime.hpp"
#include "FakeInterruptLines.hpp"
#include "FakePlatformBus.hpp"
#include "FakeResourceControl.hpp"
#include "RegisterModel.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA5xx/AdrenoA5xxDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA5xx/AdrenoA5xxRegisters.hpp"

using namespace hardware;
using namespace hardware::adreno_a5xx;
using drivertest::DmaArena;
using drivertest::EventLog;
using drivertest::FakeAdrenoA5xxGpuMap;
using drivertest::FakeAdrenoA5xxRingCp;
using drivertest::FakeDriverTime;
using drivertest::FakeInterruptLines;
using drivertest::FakePlatformBus;
using drivertest::FakeResourceControl;
using drivertest::RegisterModel;
using Kind = driver::PlatformReferenceKind;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

constexpr uint64_t kSpace = 0x40000;
constexpr uint32_t kIrq = 332;

const ChipInfo& chip(ChipKind kind) {
  for (const ChipInfo& c : kChips)
    if (c.kind == kind) return c;
  return kChips[0];
}

std::vector<uint8_t> bytes_of_words(const std::vector<uint32_t>& words) {
  std::vector<uint8_t> out;
  for (uint32_t v : words)
    for (uint32_t b = 0; b < 4; ++b) out.push_back(static_cast<uint8_t>(v >> (b * 8)));
  return out;
}

// A CP file (section 8): a header dword, then the microcode; PFP dwords 0 and 2 say CP_WHERE_AM_I is there.
std::vector<uint8_t> cp_file(uint32_t tag, uint32_t dwords, bool where_am_i) {
  std::vector<uint32_t> w{0x00000001};
  for (uint32_t i = 0; i < dwords; ++i) w.push_back(tag | i);
  w[1] = where_am_i ? 0x0000000a : 0x00000005;
  w[3] = where_am_i ? 0x00000001 : 0x00000000;
  return bytes_of_words(w);
}

struct Rig {
  EventLog log;
  DmaArena arena;
  FakeAdrenoA5xxGpuMap map;
  RegisterModel gpu{"gpu", kSpace};
  FakeDriverTime time;
  FakeAdrenoA5xxRingCp model{gpu, map};
  FakeResourceControl resources{log};
  FakeInterruptLines lines;
  driver::PlatformDevice node;
  std::vector<std::string> names{"qcom/a530_pm4.fw", "qcom/a530_pfp.fw"};
  std::vector<std::vector<uint8_t>> data{cp_file(0x4D000000, 300, false), cp_file(0x50000000, 200, true)};
  std::vector<driver::MemoryFirmwareSource::Image> images;
  driver::MemoryFirmwareSource firmware{ArrayView<const driver::MemoryFirmwareSource::Image>()};
  A5xxDeviceConfig config;
  UniquePointer<AdrenoA5xxDevice> device;

  explicit Rig(bool polled = false, bool with_firmware = true) {
    node = FakePlatformBus::make("gpu@b00000", "qcom,adreno-512.0");
    FakePlatformBus::add_range(node, "kgsl_3d0_reg_memory", 0xb00000, 0x3f000);
    FakePlatformBus::add_interrupt(node, "", kIrq);
    for (const char* c : {"core", "iface", "rbbmtimer", "mem", "mem_iface"}) FakePlatformBus::add_reference(node, Kind::Clock, c, 10, {1});
    FakePlatformBus::add_reference(node, Kind::PowerDomain, "", 11, {0});
    FakePlatformBus::add_reference(node, Kind::Interconnect, "gfx-mem", 12, {0, 1});
    // The GPU loses its state with its power domain: the CP model starts again from an empty ring.
    resources.observer = [this](const char* call, const driver::PlatformDevice&, const std::string&) {
      if (std::string(call) == "power_off") {
        model.power_cycle();
        ++power_cycles;
      }
    };
    gpu.define(reg::byte(reg::kVbifXinHaltCtrl1)).reset_value(0xF);   // the halt is acknowledged
    lines.refuse_attach = polled;
    if (with_firmware)
      for (size_t i = 0; i < names.size(); ++i)
        images.push_back({StringView(names[i].data(), names[i].size()), ConstByteView(data[i].data(), data[i].size())});
    firmware = driver::MemoryFirmwareSource(ArrayView<const driver::MemoryFirmwareSource::Image>(images.data(), images.size()));
    config.chip = &chip(ChipKind::A512);
    config.highest_bank_bit = 15;
    config.fast.hz = 850'000'000;
    config.fast.microvolt = 0;
    config.fast.peak_kbps = 6'400'000;
    config.gpu = &gpu;
    config.resources = &resources;
    config.device = &node;
    config.firmware = &firmware;
    config.time = &time;
    config.allocator = &arena;
    config.map = &map;
    config.interrupts = &lines;
    config.interrupt = kIrq;
    device = AdrenoA5xxDevice::create(config);
    CHECK(device.get() != nullptr);
  }
  ~Rig() {
    device.reset();
    CHECK(resources.all_off());
    CHECK_EQ(map.live(), 0);
    CHECK_EQ(lines.total_attached(), 0);
  }
  // Runs the interrupt the CP raised (fence or CP_SW), as the platform would.
  void deliver() {
    if (gpu.peek(reg::byte(reg::kRbbmInt0Status)) != 0) (void)lines.raise(kIrq);
  }
  uint32_t power_cycles = 0;
};

A5xxSubmission on(uint32_t ring, const std::vector<A5xxCommand>& cmds, uint32_t context = 1) {
  A5xxSubmission s;
  s.ring = ring;
  s.context = context;
  s.commands = ArrayView<const A5xxCommand>(cmds.data(), cmds.size());
  return s;
}

// Delivers the interrupts the CP raises until the fence is decided (a switch to another ring takes a CP_SW first).
driver::FenceStatus finish(Rig& rig, uint32_t ring, uint64_t fence) {
  for (int i = 0; i < 8; ++i) {
    rig.deliver();
    const driver::FenceStatus s = rig.device->wait(ring, fence, 0);
    if (s != driver::FenceStatus::TimedOut) return s;
  }
  return driver::FenceStatus::TimedOut;
}

std::vector<A5xxCommand> one_ib(uint64_t address) {
  A5xxCommand c;
  c.address = address;
  c.dwords = 16;
  c.type = adreno_cs::CmdType::Buffer;
  return {c};
}

void test_start_submit_stop() {
  Rig rig;
  CHECK(rig.device->start() == DeviceStatus::Ok);
  CHECK(rig.device->running() && rig.device->powered() && rig.device->interrupt_attached());
  CHECK_EQ(rig.device->ring_count(), 4);
  CHECK(rig.resources.powered(rig.node));
  CHECK_EQ(rig.lines.attached(kIrq), 1);
  CHECK(rig.device->start() == DeviceStatus::Ok);   // already started: nothing again
  CHECK_EQ(rig.lines.attached(kIrq), 1);
  // A submit completes through the fence interrupt and the deferred work.
  const std::vector<A5xxCommand> cmds = one_ib(0x2000'0000);
  uint64_t fence = 0;
  CHECK(rig.device->submit(on(0, cmds), &fence) == SubmitStatus::Ok);
  CHECK(fence != 0);
  rig.deliver();
  CHECK(rig.device->wait(0, fence, 0) == driver::FenceStatus::Done);
  CHECK_EQ(rig.device->recoveries(), 0);
  rig.device->stop();
  CHECK(!rig.device->running() && !rig.device->powered());
  CHECK(rig.resources.all_off());
  CHECK_EQ(rig.map.live(), 0);
  CHECK_EQ(rig.lines.attached(kIrq), 0);
  // Stopped: refused.
  CHECK(rig.device->submit(on(0, cmds), &fence) == SubmitStatus::NotRunning);
  // And it starts again.
  CHECK(rig.device->start() == DeviceStatus::Ok);
  CHECK(rig.device->submit(on(1, cmds), &fence) == SubmitStatus::Ok);
  CHECK(finish(rig, 1, fence) == driver::FenceStatus::Done);   // a switch to ring 1 (CP_SW), then its fence
}

void test_hang_without_progress() {
  // Nothing moves at all: the first period decides.
  Rig rig;
  CHECK(rig.device->start() == DeviceStatus::Ok);
  const std::vector<A5xxCommand> a = one_ib(0x2000'0000);
  uint64_t f1 = 0;
  rig.model.stuck = true;
  CHECK(rig.device->submit(on(0, a), &f1) == SubmitStatus::Ok);
  rig.model.stuck = false;
  rig.time.advance(500'000);
  rig.device->poll();
  CHECK_EQ(rig.device->recoveries(), 1);
  CHECK(rig.device->wait(0, f1, 0) == driver::FenceStatus::Failed);
  // Idle afterwards: no further recovery however long it waits.
  rig.time.advance(2'000'000);
  rig.device->poll();
  CHECK_EQ(rig.device->recoveries(), 1);
}

void test_polled() {
  // No interrupt line: poll() runs the fast routine itself.
  Rig rig(true);
  CHECK(rig.device->start() == DeviceStatus::Ok);
  CHECK(!rig.device->interrupt_attached());
  const std::vector<A5xxCommand> cmds = one_ib(0x2000'0000);
  uint64_t fence = 0;
  CHECK(rig.device->submit(on(0, cmds), &fence) == SubmitStatus::Ok);
  CHECK(rig.device->wait(0, fence, 10'000) == driver::FenceStatus::Done);
  CHECK_EQ(rig.lines.raised(kIrq), 0);
}

void test_missing_firmware() {
  Rig rig(false, false);
  CHECK(rig.device->start() == DeviceStatus::Firmware);
  CHECK(!rig.device->running() && !rig.device->powered());
  CHECK(rig.device->firmware().missing() != nullptr);
  CHECK(rig.resources.all_off());
  CHECK_EQ(rig.map.live(), 0);
  CHECK_EQ(rig.lines.total_attached(), 0);
}

void test_power_failure_undone() {
  for (const char* call : {"clock_enable", "power_on"}) {
    Rig rig;
    rig.resources.fail(call, call[0] == 'c' ? "core" : "", driver::ResourceStatus::Failed);
    CHECK(rig.device->start() == DeviceStatus::Power);
    CHECK(!rig.device->running() && !rig.device->powered());
    CHECK(rig.resources.all_off());
    CHECK_EQ(rig.map.live(), 0);
    CHECK_EQ(rig.lines.total_attached(), 0);
    // The failure was once: a second start works.
    CHECK(rig.device->start() == DeviceStatus::Ok);
  }
}

void test_init_refused() {
  Rig rig;
  rig.config.highest_bank_bit = 9;   // not 13..16: static init refuses it
  rig.device = AdrenoA5xxDevice::create(rig.config);
  CHECK(rig.device->start() == DeviceStatus::Init);
  CHECK(rig.resources.all_off());
  CHECK_EQ(rig.map.live(), 0);
}

void test_runtime_suspend() {
  Rig rig;
  CHECK(rig.device->start() == DeviceStatus::Ok);
  const std::vector<A5xxCommand> cmds = one_ib(0x2000'0000);
  uint64_t fence = 0;
  CHECK(rig.device->submit(on(0, cmds), &fence) == SubmitStatus::Ok);
  rig.deliver();
  CHECK(rig.device->wait(0, fence, 0) == driver::FenceStatus::Done);
  // Idle less than 250 ms: still on.
  rig.time.advance(200'000);
  rig.device->poll();
  CHECK(rig.device->powered());
  rig.time.advance(60'000);
  rig.device->poll();
  CHECK(!rig.device->powered());
  CHECK_EQ(rig.device->runtime_suspends(), 1);
  CHECK(rig.resources.all_off());
  // The next submit powers up with a full init (the microcode addresses are written again) and completes.
  const size_t inits = rig.gpu.writes_to(reg::byte(reg::kCpMeInstrBaseLo)).size();
  CHECK(rig.device->submit(on(0, cmds), &fence) == SubmitStatus::Ok);
  CHECK(rig.device->powered());
  CHECK_EQ(rig.gpu.writes_to(reg::byte(reg::kCpMeInstrBaseLo)).size(), inits + 1);
  rig.deliver();
  CHECK(rig.device->wait(0, fence, 0) == driver::FenceStatus::Done);
}

void test_hang_recovery() {
  Rig rig;
  CHECK(rig.device->start() == DeviceStatus::Ok);
  const std::vector<A5xxCommand> a = one_ib(0x2000'0000), b = one_ib(0x2100'0000);
  uint64_t f1 = 0, f2 = 0;
  rig.model.stuck = true;   // the CP fetches nothing
  CHECK(rig.device->submit(on(0, a), &f1) == SubmitStatus::Ok);
  CHECK(rig.device->submit(on(0, b), &f2) == SubmitStatus::Ok);
  rig.model.stuck = false;  // runs again once it is reset
  const uint32_t cycles = rig.power_cycles;
  // The shader counter moves: three extra periods are granted, then the fence must have moved.
  for (uint32_t i = 0; i < 3; ++i) {
    rig.gpu.poke(reg::byte(reg::kRbbmPerfctrSp0Lo), 100 * (i + 1));
    rig.time.advance(500'000);
    rig.device->poll();
    CHECK_EQ(rig.device->recoveries(), 0);
  }
  rig.gpu.poke(reg::byte(reg::kRbbmPerfctrSp0Lo), 1000);
  rig.time.advance(499'000);
  rig.device->poll();
  CHECK_EQ(rig.device->recoveries(), 0);   // not due
  rig.time.advance(1'000);
  rig.device->poll();
  CHECK_EQ(rig.device->recoveries(), 1);
  CHECK(rig.power_cycles == cycles + 1);
  CHECK(rig.device->running() && rig.device->powered());
  // The first submit is blamed; the second is resubmitted and completes.
  CHECK(rig.device->wait(0, f1, 0) == driver::FenceStatus::Failed);
  rig.deliver();
  CHECK(rig.device->wait(0, f2, 10'000) == driver::FenceStatus::Done);
  // The soft reset was pulsed.
  const auto resets = rig.gpu.writes_to(reg::byte(reg::kRbbmSwResetCmd));
  CHECK(resets.size() >= 2 && resets[resets.size() - 2] == 1 && resets.back() == 0);
}

void test_system_suspend() {
  Rig rig;
  CHECK(rig.device->start() == DeviceStatus::Ok);
  const std::vector<A5xxCommand> cmds = one_ib(0x2000'0000);
  uint64_t fence = 0;
  CHECK(rig.device->submit(on(0, cmds), &fence) == SubmitStatus::Ok);
  rig.deliver();
  CHECK(rig.device->suspend() == DeviceStatus::Ok);
  CHECK(!rig.device->powered());
  CHECK(rig.resources.all_off());
  CHECK(rig.device->submit(on(0, cmds), &fence) == SubmitStatus::NotRunning);   // suspended
  CHECK(rig.device->resume() == DeviceStatus::Ok);
  CHECK(rig.device->powered());
  CHECK(rig.device->submit(on(0, cmds), &fence) == SubmitStatus::Ok);
  rig.deliver();
  CHECK(rig.device->wait(0, fence, 0) == driver::FenceStatus::Done);
}

void test_debug_reset() {
  Rig rig;
  CHECK(rig.device->start() == DeviceStatus::Ok);
  const size_t before = rig.gpu.writes_to(reg::byte(reg::kCpMeInstrBaseLo)).size();
  CHECK(rig.device->debug_reset() == DeviceStatus::Ok);
  CHECK_EQ(rig.device->recoveries(), 1);
  CHECK(rig.device->running());
  CHECK_EQ(rig.gpu.writes_to(reg::byte(reg::kCpMeInstrBaseLo)).size(), before + 1);
  // Firmware gone at the reset: the device reports it.
  rig.images.clear();
  rig.firmware = driver::MemoryFirmwareSource(ArrayView<const driver::MemoryFirmwareSource::Image>());
  CHECK(rig.device->debug_reset() == DeviceStatus::Firmware);
  uint64_t fence = 0;
  const std::vector<A5xxCommand> cmds = one_ib(0x2000'0000);
  CHECK(rig.device->submit(on(0, cmds), &fence) == SubmitStatus::NotRunning);
  rig.device->stop();
}

void test_config() {
  A5xxDeviceConfig c;
  CHECK(!AdrenoA5xxDevice::config_valid(c));
  CHECK(AdrenoA5xxDevice::create(c).get() == nullptr);
  DmaArena arena;
  c.allocator = &arena;
  CHECK(AdrenoA5xxDevice::create(c).get() == nullptr);
  CHECK(device_status_name(DeviceStatus::Lost) != nullptr);
}

}  // namespace

int main() {
  test_start_submit_stop();
  test_polled();
  test_missing_firmware();
  test_power_failure_undone();
  test_init_refused();
  test_runtime_suspend();
  test_hang_recovery();
  test_hang_without_progress();
  test_system_suspend();
  test_debug_reset();
  test_config();
  if (g_failed == 0) printf("AdrenoA5xxDeviceTest: all passed\n");
  else printf("AdrenoA5xxDeviceTest: %d failed\n", g_failed);
  return g_failed == 0 ? 0 : 1;
}
