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

// Host test of the Tegra234/Tegra264 display through the DCE (NvTegraDceDisplay; docs/Hardware/Nvidia/Tegra.Display234.md 3, 6-9, 12) against the
// DCE firmware model of FakeNvTegraDce.hpp, a register model of the CPU's "nvdisplay" interrupt registers and the fake platform: the chip table, the
// start order (power, boot bandwidth, DCE bootstrap, DCE_RM_INIT, the build check, the instance's own RM objects) and its exact RPCs, a failure at
// every step undone, stop, suspend and resume (with the firmware kept running, and after it lost its state), the bandwidth policy (raise at once,
// lower 30 s after the last flip, the RM's own requests), the CPU's display interrupts (W1C acknowledgement of only its own bits), the resets, the
// refresh-limit request, and registration through the driver host from a device tree description.
//
// Run: tests/run_host_tests.sh NvTegraDceDisplayTest
#include <stdint.h>
#include <stdio.h>
#include <cstring>
#include <string>
#include <vector>
#include "DmaArena.hpp"
#include "DriverEventLog.hpp"
#include "FakeDriverTime.hpp"
#include "FakeInterruptLines.hpp"
#include "FakeNvTegraDce.hpp"
#include "FakePlatformBus.hpp"
#include "FakeResourceControl.hpp"
#include "Hardware/Driver/DriverRegistry.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraDceDisplay.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraRegistration.hpp"
#include "RegisterModel.hpp"

using namespace hardware::nv_tegra;
using drivertest::DmaArena;
using drivertest::EventLog;
using drivertest::FakeDriverTime;
using drivertest::FakeInterruptLines;
using drivertest::FakeNvTegraDce;
using drivertest::FakePlatformBus;
using drivertest::FakeResourceControl;
using drivertest::RegisterModel;
using Error = NvTegraDceDisplay::Error;
using Kind = hardware::driver::PlatformReferenceKind;
using Status = hardware::driver::ResourceStatus;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint32_t kDisplayLine = 90, kDceLine = 77;
// The nvdisplay registers in the Tegra aperture (discrete offset - 0x610000).
constexpr uint32_t kDispatch = 0x1EC0, kCtrl = 0x1C30, kSemWin = 0x1868;
constexpr uint32_t stat(uint32_t head) { return 0x1C00 + 4 * head; }
constexpr uint32_t evt(uint32_t head) { return 0x1800 + 4 * head; }

bool starts_with(const char* text, const char* prefix) { return std::strncmp(text, prefix, std::strlen(prefix)) == 0; }
uint32_t get32(const std::vector<uint8_t>& b, size_t at) {
  uint32_t v = 0;
  if (at + 4 <= b.size()) std::memcpy(&v, b.data() + at, 4);
  return v;
}

struct Client final : INvTegraDceDisplayClient {
  std::vector<std::string> heard;
  void post_event(const NvTegraDcePostEvent& e, ConstByteView) override { heard.push_back("post " + std::to_string(e.event)); }
  void rg_line_interrupt(uint32_t head, uint32_t rg) override { heard.push_back("dce rg " + std::to_string(head) + " " + std::to_string(rg)); }
  void display_modeset(bool start, uint32_t iso, uint32_t floor) override {
    heard.push_back("modeset " + std::to_string(start) + " " + std::to_string(iso) + " " + std::to_string(floor));
  }
  void rg_line(uint32_t head, uint32_t line) override { heard.push_back("rg_line " + std::to_string(head) + " " + std::to_string(line)); }
  void rg_semaphore(uint32_t head, uint32_t index) override { heard.push_back("rg_sem " + std::to_string(head) + " " + std::to_string(index)); }
  void window_semaphore(uint32_t channel) override { heard.push_back("win_sem " + std::to_string(channel)); }
};

struct Bpmp final : INvTegraBpmp {
  int32_t answer = 0;
  std::vector<std::pair<uint32_t, std::vector<uint8_t>>> calls;
  int32_t transfer(uint32_t mrq, ConstByteView request, ByteView) override {
    calls.push_back({mrq, std::vector<uint8_t>(request.data(), request.data() + request.size())});
    return answer;
  }
};

// The display node with what the driver uses of it, its registers and the DCE.
struct Board {
  explicit Board(bool tegra264 = false) : resources(log), fw(tegra264), nvdisplay("nvdisplay", 0x20000) {
    node = FakePlatformBus::make(tegra264 ? "display@8800000" : "display@13800000", tegra264 ? "nvidia,tegra264-display" : "nvidia,tegra234-display");
    FakePlatformBus::add_reference(node, Kind::PowerDomain, "", 1, {6});
    FakePlatformBus::add_reference(node, Kind::Reset, "nvdisplay_reset", 2, {1});
    FakePlatformBus::add_reference(node, Kind::Reset, "dpaux0_reset", 2, {2});
    if (!tegra264) FakePlatformBus::add_reference(node, Kind::Reset, "dsi_core_reset", 2, {3});
    FakePlatformBus::add_reference(node, Kind::Reset, "mipi_cal_reset", 2, {4});
    FakePlatformBus::add_reference(node, Kind::Interconnect, "read-1", 3, {1});
    FakePlatformBus::add_range(node, "nvdisplay", 0x13800000, 0x20000);
    FakePlatformBus::add_interrupt(node, "nvdisplay", kDisplayLine);
    // The interrupt registers: EVT_STAT W1C, the RM_INTR_STAT and dispatch summaries follow from them.
    for (uint32_t head = 0; head < 8; ++head) {
      nvdisplay.define(evt(head)).write_one_to_clear();
      nvdisplay.define(stat(head)).on_read([this, head](uint64_t) { return nvdisplay.peek(evt(head)) | dce_owned[head]; });
    }
    nvdisplay.define(kSemWin).write_one_to_clear();
    nvdisplay.define(kCtrl).on_read([this](uint64_t) -> uint64_t { return nvdisplay.peek(kSemWin) ? 1u << 9 : 0; });
    nvdisplay.define(kDispatch).on_read([this](uint64_t) -> uint64_t {
      uint64_t d = 0;
      for (uint32_t head = 0; head < 8; ++head) d |= uint64_t((nvdisplay.peek(evt(head)) | dce_owned[head]) != 0) << head;
      return d | (nvdisplay.peek(kSemWin) ? 1u << 12 : 0);
    });
    fw.lines = &lines;
    fw.line = kDceLine;

    config.display = &node;
    config.resources = &resources;
    config.time = &time;
    config.interrupts = &lines;
    config.nvdisplay = &nvdisplay;
    config.has_nvdisplay_line = true;
    config.nvdisplay_line = kDisplayLine;
    config.chip_id = tegra264 ? 0x2650 : 0x2350;
    config.limits = NvTegraDceClockLimits{1000000, 1500000, 800000};
    config.boot_bandwidth = NvTegraDceBandwidth::Request{2000000, 1000000};
    config.has_bandwidth_path = true;
    config.client = &client;
    config.dce.registers = &fw;
    config.dce.soc = tegra264 ? NvTegraDceSoc::Tegra264 : NvTegraDceSoc::Tegra234;
    config.dce.allocator = &arena;
    config.dce.interrupts = &lines;
    config.dce.has_line = true;
    config.dce.line = kDceLine;
    config.dce.stream_id = 8;
  }
  // Everything given back.
  bool clean() { return resources.all_off() && resources.unbalanced == 0 && arena.live_device_allocations() == 0 && lines.total_attached() == 0; }
  std::vector<uint32_t> functions() const {
    std::vector<uint32_t> f;
    for (const auto& r : fw.rpcs) f.push_back(r.function);
    return f;
  }

  EventLog log;
  FakeResourceControl resources;
  FakeDriverTime time;
  FakeInterruptLines lines;
  DmaArena arena;
  FakeNvTegraDce fw;
  RegisterModel nvdisplay;
  uint32_t dce_owned[8] = {};   // RM_INTR_STAT bits the DCE services (not the CPU's)
  hardware::driver::PlatformDevice node;
  Client client;
  NvTegraDceDisplay::Config config;
  NvTegraDceDisplay display;
};

void test_chips() {
  const NvTegraDceChip* t234 = dce_chip(0x2350);
  CHECK(t234 && std::string(t234->rm_chip) == "T234D" && std::string(t234->ip) == "v04_02" && t234->soc == NvTegraDceSoc::Tegra234);
  CHECK(t234 && t234->display_class == 0xC670 && t234->core_class == 0xC67D && t234->window_class == 0xC67E && t234->any_channel_class);
  const NvTegraDceChip* t238 = dce_chip(0x23B0);
  CHECK(t238 && std::string(t238->rm_chip) == "T238D" && std::string(t238->ip) == "v04_03");
  const NvTegraDceChip* t264 = dce_chip(0x2650);
  CHECK(t264 && std::string(t264->rm_chip) == "T264D" && t264->soc == NvTegraDceSoc::Tegra264 && t264->display_class == 0xC970 &&
        t264->window_class == 0xC97E && !t264->any_channel_class);
  CHECK(dce_chip(0x2351) == t234);   // (bits 3:0 are not part of the id)
  CHECK(dce_chip(0x2340) == nullptr && dce_chip(0) == nullptr && dce_chip(0xFFFFFFFF) == nullptr);
  // The aperture translation.
  CHECK(nvdisplay_offset(0x611EC0, 0x20000).value_or(0) == 0x1EC0);
  CHECK(!nvdisplay_offset(0x600000, 0x20000).has_value() && !nvdisplay_offset(0x630000, 0x20000).has_value());
  CHECK(!nvdisplay_offset(0x62FFFE, 0x20000).has_value() && nvdisplay_offset(0x62FFFC, 0x20000).has_value());
}

void test_start_stop(bool tegra264) {
  Board b(tegra264);
  CHECK(b.display.start(b.config) == Error::None);
  CHECK(b.display.running() && !b.display.suspended());
  const std::string expected = std::string(tegra264 ? "T264D display v05_01" : "T234D display v04_02") + " through the DCE, RM build 620.85.02";
  CHECK(std::string(b.display.status()) == expected);
  if (std::string(b.display.status()) != expected) printf("  status: %s\n", b.display.status());
  CHECK(b.display.build_matches() && std::string(b.display.firmware_build()) == "620.85.02" && b.display.internal_client() == 0xC1E00000);
  // Power first, then the boot bandwidth (average = ISO, peak = floor), then the DCE.
  const std::string name = tegra264 ? "display@8800000" : "display@13800000";
  CHECK(b.log.in_order({"power_on " + name + " ", "set_bandwidth " + name + " read-1 2000000 1000000"}));
  CHECK(b.resources.powered(b.node));
  CHECK(b.fw.locked && b.fw.rm_bootstrapped);
  // The RPCs: DCE_RM_INIT, the build check on the internal client, then root, device and subdevice of the instance's own client.
  CHECK((b.functions() == std::vector<uint32_t>{168, 76, 103, 103, 103}));
  if (b.fw.rpcs.size() == 5) {
    const auto& init = b.fw.rpcs[0].payload;
    CHECK(init[0] == 1 && get32(init, 8) == 1000000 && get32(init, 12) == 1500000 && get32(init, 16) == 800000 && init[20] == 0);
    const auto& build = b.fw.rpcs[1].payload;
    CHECK(get32(build, 0) == 0xC1E00000 && get32(build, 4) == 0xC1E00000 && get32(build, 8) == 0x13E && get32(build, 16) == 1032);
    const auto& root = b.fw.rpcs[2].payload;
    CHECK(get32(root, 0) == NvTegraDceDisplay::kClient && get32(root, 8) == NvTegraDceDisplay::kClient && get32(root, 12) == 0 && get32(root, 20) == 120);
    CHECK(get32(root, 32) == NvTegraDceDisplay::kClient && get32(root, 36) == 0xFFFFFFFF);
    const auto& device = b.fw.rpcs[3].payload;
    CHECK(get32(device, 4) == NvTegraDceDisplay::kClient && get32(device, 8) == NvTegraDceDisplay::kDevice && get32(device, 12) == 0x80 &&
          get32(device, 20) == 56 && get32(device, 32 + 4) == NvTegraDceDisplay::kClient);
    const auto& sub = b.fw.rpcs[4].payload;
    CHECK(get32(sub, 4) == NvTegraDceDisplay::kDevice && get32(sub, 8) == NvTegraDceDisplay::kSubdevice && get32(sub, 12) == 0x2080 && get32(sub, 20) == 4);
  }
  CHECK(b.lines.attached(kDisplayLine) == 1 && b.lines.attached(kDceLine) == 1);
  CHECK(b.display.start(b.config) == Error::None && b.fw.rpcs.size() == 5);   // (already running)
  // Stop: the objects freed (subdevice, device, client), DCE_RM_INIT(shutdown), the bandwidth dropped, power off.
  b.log.clear();
  b.display.stop();
  CHECK((b.functions() == std::vector<uint32_t>{168, 76, 103, 103, 103, 10, 10, 10, 168}));
  if (b.fw.rpcs.size() == 9) {
    CHECK(get32(b.fw.rpcs[5].payload, 8) == NvTegraDceDisplay::kSubdevice && get32(b.fw.rpcs[7].payload, 8) == NvTegraDceDisplay::kClient);
    CHECK(b.fw.rpcs[8].payload[0] == 0 && b.fw.rpcs[8].payload[20] == 0);
  }
  CHECK(b.log.in_order({"set_bandwidth " + name + " read-1 0 0", "power_off " + name + " "}));
  CHECK(!b.display.running() && b.clean());
  b.display.stop();   // (twice: nothing)
  CHECK(b.clean());
}

void test_refusals() {
  {
    Board b;
    b.config.chip_id = 0x2340;
    CHECK(b.display.start(b.config) == Error::UnknownChip && b.log.size() == 0);
  }
  {
    Board b;
    b.config.chip_id = 0x2650;   // a Tegra264 chip id on a Tegra234 DCE
    CHECK(b.display.start(b.config) == Error::UnknownChip && b.log.size() == 0);
  }
  {
    Board b;
    b.config.has_bandwidth_path = false;
    CHECK(b.display.start(b.config) == Error::NoBandwidthPath && b.log.size() == 0);
  }
  {
    Board b;
    b.config.nvdisplay = nullptr;
    CHECK(b.display.start(b.config) == Error::BadConfig && b.log.size() == 0);
  }
}

void test_start_failures() {
  // Power refused.
  {
    Board b;
    b.resources.fail("power_on", "", Status::Failed);
    CHECK(b.display.start(b.config) == Error::Power && b.clean() && b.fw.boot_commands.empty());
  }
  // The boot bandwidth refused; and no bandwidth control at all (accepted).
  {
    Board b;
    b.resources.fail("set_bandwidth", "read-1", Status::Failed);
    CHECK(b.display.start(b.config) == Error::Bandwidth && b.clean() && b.fw.boot_commands.empty());
  }
  {
    Board b;
    b.resources.fail("set_bandwidth", "read-1", Status::Unsupported, false);
    CHECK(b.display.start(b.config) == Error::None);
    CHECK(std::string(b.display.status()).find(", no bandwidth control") != std::string::npos && !b.display.bandwidth().controlled());
    b.display.stop();
    CHECK(b.clean());
  }
  // The DCE does not boot.
  {
    Board b;
    b.fw.booted = false;
    b.fw.boot_on_request = false;
    CHECK(b.display.start(b.config) == Error::Dce && starts_with(b.display.status(), "DCE: DCE boot: boot timed out") && b.clean());
    if (!starts_with(b.display.status(), "DCE: DCE boot")) printf("  status: %s\n", b.display.status());
  }
  // DCE_RM_INIT refused; the build check refused.
  {
    Board b;
    b.fw.rpc_result = 3;
    CHECK(b.display.start(b.config) == Error::RmInit && starts_with(b.display.status(), "DCE_RM_INIT: RPC failed") && b.clean());
  }
  {
    Board b;
    b.fw.fail_control = 0x13E;
    CHECK(b.display.start(b.config) == Error::RmInit && b.clean());
    CHECK(b.fw.rpcs.back().function == 168 && b.fw.rpcs.back().payload[0] == 0);   // DCE_RM_INIT(shutdown) undoes the init
  }
  // Each RM object refused: those already made are freed.
  const uint32_t classes[] = {0x0, 0x80, 0x2080};
  for (uint32_t i = 0; i < 3; ++i) {
    Board b;
    b.fw.fail_alloc_class = classes[i];
    CHECK(b.display.start(b.config) == Error::RmObjects && b.clean());
    uint32_t frees = 0;
    for (const auto& r : b.fw.rpcs) frees += r.function == 10;
    CHECK(frees == i);
  }
  // Another build: a warning in the status, not a failure (OpenRM only warns).
  {
    Board b;
    b.fw.build = "999.1";
    CHECK(b.display.start(b.config) == Error::None && !b.display.build_matches());
    CHECK(std::string(b.display.status()).find("RM build 999.1 (not the build this driver follows)") != std::string::npos);
    b.display.stop();
    CHECK(b.clean());
  }
}

void test_bandwidth_policy() {
  EventLog log;
  FakeResourceControl resources(log);
  hardware::driver::PlatformDevice node = FakePlatformBus::make("display@13800000", "nvidia,tegra234-display");
  FakePlatformBus::add_reference(node, Kind::Interconnect, "read-1", 3, {1});
  NvTegraDceBandwidth bw;
  bw.initialize(&resources, &node, {100, 50});
  using R = NvTegraDceBandwidth::Request;
  auto applied = [&](uint32_t iso, uint32_t floor) { return bw.applied().iso_kbps == iso && bw.applied().floor_kbps == floor; };
  CHECK(bw.apply_boot() == Status::Ok && applied(100, 50));
  CHECK(bw.before_modeset(R{300, 80}) == Status::Ok && applied(300, 80));
  // A flip needing less: kept for 30 s after the flip, then lowered.
  CHECK(bw.after_flip(R{150, 40}, 1000) == Status::Ok && applied(300, 80));
  CHECK(bw.poll(1000 + 29'999'999) == Status::Ok && applied(300, 80));
  CHECK(bw.poll(1000 + 30'000'000) == Status::Ok && applied(150, 40));
  // Another lowering, then a flip needing more before it is due: raised at once, the lowering dropped.
  CHECK(bw.after_flip(R{10, 10}, 50'000'000) == Status::Ok && applied(150, 40));
  CHECK(bw.after_flip(R{400, 90}, 51'000'000) == Status::Ok && applied(400, 90));
  CHECK(bw.poll(100'000'000) == Status::Ok && applied(400, 90));
  // A partial raise: the larger part at once, the smaller one later.
  CHECK(bw.after_flip(R{500, 20}, 200'000'000) == Status::Ok && applied(500, 90));
  CHECK(bw.poll(230'000'000) == Status::Ok && applied(500, 20));
  // The RM's own request is a floor under the client's.
  CHECK(bw.rm_request(R{700, 10}) == Status::Ok && applied(700, 20));
  CHECK(bw.after_flip(R{100, 5}, 300'000'000) == Status::Ok && bw.poll(330'000'000) == Status::Ok && applied(700, 10));
  // No call for an unchanged value.
  const uint64_t calls = log.size();
  CHECK(bw.rm_request(R{700, 10}) == Status::Ok && log.size() == calls);
  // A refusal leaves the old value applied; Unsupported turns control off.
  resources.fail("set_bandwidth", "", Status::Failed);
  CHECK(bw.before_modeset(R{900, 900}) == Status::Failed && applied(700, 10));
  resources.fail("set_bandwidth", "", Status::Unsupported);
  CHECK(bw.before_modeset(R{1000, 900}) == Status::Unsupported && !bw.controlled());
  const uint64_t after = log.size();
  CHECK(bw.before_modeset(R{2000, 900}) == Status::Ok && log.size() == after);
  bw.release();
  CHECK(log.size() == after);
  // Release drops the vote.
  NvTegraDceBandwidth again;
  again.initialize(&resources, &node, {100, 50});
  CHECK(again.apply_boot() == Status::Ok);
  again.release();
  CHECK(log.contains("set_bandwidth display@13800000 read-1 0 0"));
}

void test_dce_events() {
  Board b;
  CHECK(b.display.start(b.config) == Error::None);
  // DISPLAY_MODESET: the RM's bandwidth applied, the client told.
  std::vector<uint8_t> modeset(12, 0);
  modeset[0] = 1;
  const uint32_t iso = 3000000, floor = 1200000;
  std::memcpy(modeset.data() + 4, &iso, 4);
  std::memcpy(modeset.data() + 8, &floor, 4);
  CHECK(b.fw.send_event(0x1011, modeset));
  b.display.poll();
  CHECK(b.display.bandwidth().applied().iso_kbps == 3000000 && b.display.bandwidth().applied().floor_kbps == 1200000);
  CHECK(b.log.contains("set_bandwidth display@13800000 read-1 3000000 1200000"));
  std::vector<uint8_t> line(8, 0);
  line[0] = 2;
  CHECK(b.fw.send_event(0x1007, line));
  b.display.poll();
  CHECK((b.client.heard == std::vector<std::string>{"modeset 1 3000000 1200000", "dce rg 2 0"}));
  b.display.stop();
  CHECK(b.clean());
}

void test_display_interrupts(bool with_line) {
  Board b;
  b.config.has_nvdisplay_line = with_line;
  CHECK(b.display.start(b.config) == Error::None);
  CHECK(b.lines.attached(kDisplayLine) == (with_line ? 1u : 0u));
  // Head 1: RG_LINE_A and RG semaphore 2; window channel 3.
  b.nvdisplay.poke(evt(1), (1u << 5) | (1u << 18));
  b.nvdisplay.poke(kSemWin, 1u << 3);
  if (with_line) CHECK(b.lines.raise(kDisplayLine));
  CHECK(b.client.heard.empty());   // (delivered from the work, not the routine)
  b.display.poll();
  CHECK(b.nvdisplay.peek(evt(1)) == 0 && b.nvdisplay.peek(kSemWin) == 0);
  CHECK((b.client.heard == std::vector<std::string>{"rg_line 1 0", "rg_sem 1 2", "win_sem 3"}));
  // Bits the DCE services: not acknowledged, not claimed.
  b.client.heard.clear();
  b.dce_owned[0] = 1u << 2;
  if (with_line) CHECK(!b.lines.raise(kDisplayLine));
  b.display.poll();
  CHECK(b.client.heard.empty() && b.display.unclaimed_interrupts() >= 1);
  b.dce_owned[0] = 0;
  // RG_LINE_B of head 7 among the DCE's bits: only the CPU's are cleared.
  b.nvdisplay.poke(evt(7), 1u << 6);
  b.dce_owned[7] = 1u << 1;
  if (with_line) CHECK(b.lines.raise(kDisplayLine));
  b.display.poll();
  CHECK((b.client.heard == std::vector<std::string>{"rg_line 7 1"}));
  b.dce_owned[7] = 0;
  // The partition off (all ones): nothing claimed or written.
  b.nvdisplay.set_dead(true);
  if (with_line) CHECK(!b.lines.raise(kDisplayLine));
  b.display.poll();
  b.nvdisplay.set_dead(false);
  b.display.stop();
  CHECK(b.clean());
}

void test_suspend_resume() {
  {
    Board b;
    CHECK(b.display.start(b.config) == Error::None);
    b.log.clear();
    CHECK(b.display.suspend(false) == Error::None && b.display.suspended() && std::string(b.display.status()) == "suspended");
    const auto& lp = b.fw.rpcs.back();
    CHECK(lp.function == 76 && get32(lp.payload, 0) == NvTegraDceDisplay::kClient && get32(lp.payload, 4) == NvTegraDceDisplay::kSubdevice &&
          get32(lp.payload, 8) == 0x20800AE9 && get32(lp.payload, 16) == 8 && lp.payload[24] == 1 && get32(lp.payload, 28) == 3);
    CHECK(!b.resources.powered(b.node) && b.lines.attached(kDisplayLine) == 0 && b.lines.attached(kDceLine) == 1);
    uint32_t status = 0;
    CHECK(b.display.rm_free(1, 1, 1, &status) == NvTegraDce::Error::NotRunning);   // the RM is not the caller's while suspended
    CHECK(b.display.suspend(false) == Error::None && b.fw.rpcs.size() == 6);       // (already)
    CHECK(b.display.resume() == Error::None && !b.display.suspended() && std::string(b.display.status()) == "running (resumed)");
    const auto& init = b.fw.rpcs.back();
    CHECK(init.function == 168 && init.payload[0] == 0 && init.payload[20] == 1);
    CHECK(b.resources.powered(b.node) && b.lines.attached(kDisplayLine) == 1);
    CHECK(b.display.rm_free(1, 1, 1, &status) == NvTegraDce::Error::None);
    // Hibernation: level 7.
    CHECK(b.display.suspend(true) == Error::None && get32(b.fw.rpcs.back().payload, 28) == 7);
    // The DCE lost its state while the system slept: the first DCE_RM_INIT goes unanswered, the DCE is bootstrapped again, then it works.
    b.fw.reboot();
    const size_t commands = b.fw.boot_commands.size();
    CHECK(b.display.resume() == Error::None && b.fw.boot_commands.size() == 2 * commands && b.fw.locked);
    CHECK(b.display.rm_free(1, 1, 1, &status) == NvTegraDce::Error::None);
    b.display.stop();
    CHECK(b.clean());
  }
  {
    // Low power refused: still running.
    Board b;
    CHECK(b.display.start(b.config) == Error::None);
    b.fw.fail_control = 0x20800AE9;
    CHECK(b.display.suspend(false) == Error::RmInit && !b.display.suspended() && b.resources.powered(b.node));
    b.fw.fail_control = 0;
    // Resume without power: stays suspended, can be tried again.
    CHECK(b.display.suspend(false) == Error::None);
    b.resources.fail("power_on", "", Status::Failed);
    CHECK(b.display.resume() == Error::Power && b.display.suspended());
    CHECK(b.display.resume() == Error::None);
    // Stop while suspended gives everything back too.
    CHECK(b.display.suspend(false) == Error::None);
    b.display.stop();
    CHECK(b.clean());
  }
}

void test_resets_and_refresh() {
  {
    Board b;
    CHECK(b.display.start(b.config) == Error::None);
    b.log.clear();
    CHECK(b.display.device_reset() == Error::None);
    const std::string n = "display@13800000 ";
    CHECK(b.log.in_order({"reset_assert " + n + "nvdisplay_reset", "reset_release " + n + "nvdisplay_reset", "reset_assert " + n + "dpaux0_reset",
                          "reset_release " + n + "dpaux0_reset", "reset_assert " + n + "dsi_core_reset", "reset_release " + n + "dsi_core_reset"}));
    CHECK(b.display.mipi_calibration_reset() == Error::None && b.log.contains("reset_release " + n + "mipi_cal_reset"));
    b.resources.fail("reset_release", "dpaux0_reset", Status::Failed);
    CHECK(b.display.device_reset() == Error::Reset);
    // Refresh limit: no BPMP given.
    CHECK(b.display.set_refresh_limit(true) == Error::NoBpmp);
    b.display.stop();
    CHECK(b.display.set_refresh_limit(true) == Error::NotRunning);
  }
  {
    // Tegra264 has no dsi_core_reset: skipped.
    Board b(true);
    CHECK(b.display.start(b.config) == Error::None);
    b.log.clear();
    CHECK(b.display.device_reset() == Error::None && !b.log.contains("reset_release display@8800000 dsi_core_reset"));
    CHECK(b.log.contains("reset_release display@8800000 dpaux0_reset"));
    b.display.stop();
  }
  {
    Board b;
    Bpmp bpmp;
    b.config.bpmp = &bpmp;
    b.config.skip_clocks_and_resets = true;
    CHECK(b.display.start(b.config) == Error::None);
    b.log.clear();
    CHECK(b.display.device_reset() == Error::None && b.display.mipi_calibration_reset() == Error::None && b.log.size() == 0);
    CHECK(b.display.set_refresh_limit(true) == Error::None && b.display.set_refresh_limit(false) == Error::None);
    CHECK(bpmp.calls.size() == 2 && bpmp.calls[0].first == 79 && (bpmp.calls[0].second == std::vector<uint8_t>{1, 0, 0, 0}) &&
          (bpmp.calls[1].second == std::vector<uint8_t>{0, 0, 0, 0}));
    bpmp.answer = -22;
    CHECK(b.display.set_refresh_limit(true) == Error::Bpmp);
    b.display.stop();
    CHECK(b.clean());
  }
}

// The registers the board lends the driver host, by physical address.
struct Spaces final : hardware::driver::IRegisterSpaceSource {
  hardware::driver::IRegisterSpace* nvdisplay = nullptr;
  hardware::driver::IRegisterSpace* dce = nullptr;
  hardware::driver::IRegisterSpace* open(uint64_t physical, uint64_t) override {
    if (physical == 0x13800000) return nvdisplay;
    if (physical == 0xD800000) return dce;
    return nullptr;
  }
};

std::vector<uint8_t> be(std::initializer_list<uint32_t> cells) {
  std::vector<uint8_t> out;
  for (uint32_t c : cells)
    for (int s = 24; s >= 0; s -= 8) out.push_back(static_cast<uint8_t>(c >> s));
  return out;
}

void test_registration() {
  Board b;
  FakePlatformBus bus;
  const uint32_t display = bus.add(b.node);
  bus.set_property(display, "nvidia,disp-sw-soc-chip-id", be({0x2350}));
  bus.set_property(display, "nvidia,max-disp-clk-rate-khz", be({1000000, 1500000}));
  bus.set_property(display, "nvidia,max-hub-clk-rate-khz", be({800000}));
  bus.set_property(display, "nvidia,iso-bandwidth-kbps", be({2000000}));
  bus.set_property(display, "nvidia,dram-floor-kbps", be({1000000}));
  hardware::driver::PlatformDevice dce = FakePlatformBus::make("dce@d800000", "nvidia,tegra234-dce");
  FakePlatformBus::add_range(dce, "", 0xD800000, 0x800000);
  FakePlatformBus::add_interrupt(dce, "dce-sm0", kDceLine);
  FakePlatformBus::add_reference(dce, Kind::Iommu, "", 9, {0x08});
  (void)bus.add(dce);
  Spaces spaces;
  spaces.nvdisplay = &b.nvdisplay;
  spaces.dce = &b.fw;
  hardware::driver::DriverServices services;
  services.allocator = &b.arena;
  services.register_spaces = &spaces;
  services.time = &b.time;
  services.interrupts = &b.lines;
  services.resources = &b.resources;
  services.platform = &bus;
  hardware::driver::DriverRegistry registry;
  register_nv_tegra(registry);
  CHECK(registry.by_name("nv-tegra-display") != nullptr);
  {
    hardware::driver::DriverHost host(registry, services);
    const hardware::driver::DriverHost::Started started = host.start_platform_devices(bus);
    CHECK(started.matched == 1 && started.started == 1);
    hardware::driver::IDriverInstance* instance = host.instance(0);
    CHECK(instance != nullptr);
    if (instance) {
      CHECK(std::string(instance->name()) == "NVIDIA Tegra display (DCE)");
      CHECK(starts_with(instance->status(), "T234D display v04_02 through the DCE"));
      if (!starts_with(instance->status(), "T234D")) printf("  status: %s\n", instance->status());
      CHECK(instance->display() == nullptr && instance->graphics_device() == nullptr);
      NvTegraDceDisplay* d = nv_tegra_dce_display(*instance);
      CHECK(d != nullptr && d->running() && b.fw.stream_id == 0x08);
      if (d && !b.fw.rpcs.empty()) {
        const auto& init = b.fw.rpcs[0].payload;
        CHECK(get32(init, 8) == 1000000 && get32(init, 12) == 1500000 && get32(init, 16) == 800000);
      }
      CHECK(b.log.contains("set_bandwidth display@13800000 read-1 2000000 1000000"));
      CHECK(host.suspend_all() && std::string(instance->status()) == "suspended");
      CHECK(host.resume_all() && std::string(instance->status()) == "running (resumed)");
    }
    host.stop_all();
  }
  CHECK(b.clean());
  // Without the chip id, or without the DCE node: not started, nothing touched.
  {
    FakePlatformBus lone;
    (void)lone.add(b.node);
    services.platform = &lone;
    hardware::driver::DriverHost host(registry, services);
    const hardware::driver::DriverHost::Started started = host.start_platform_devices(lone);
    CHECK(started.matched == 1 && started.started == 0);
  }
  CHECK(b.clean());
}

}  // namespace

int main() {
  test_chips();
  test_start_stop(false);
  test_start_stop(true);
  test_refusals();
  test_start_failures();
  test_bandwidth_policy();
  test_dce_events();
  test_display_interrupts(true);
  test_display_interrupts(false);
  test_suspend_resume();
  test_resets_and_refresh();
  test_registration();
  if (g_failed) {
    printf("NvTegraDceDisplayTest: %d check(s) failed\n", g_failed);
    return 1;
  }
  printf("NvTegraDceDisplayTest: all passed\n");
  return 0;
}
