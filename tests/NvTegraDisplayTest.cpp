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

// Host test of the platform display built by the host1x instance from the devicetree (D15; Tegra.md 1.2, 4.2, 6.4, 7.2, 7.3, 12.11, 12.12): through the
// driver registry, a board's DC, hub, SOR, DPAUX and HDMI nodes become heads with vsync syncpoints (CONT_SYNCPT_VSYNC programmed at the CRTC enable), the
// HW01/02 vblank syncpoints 26 and 27 are given back after the DC reset, a SOR whose `nvidia,dpaux` names a DPAUX block becomes a DisplayPort connector
// whose monitor's EDID is read as I2C over AUX and shown through the SOR, the head and window A; a SOR without one and the HDMI block become HDMI
// connectors that find no monitor (no DDC service); the instance offers the display, names it in its status, takes it through suspend and resume and
// stops it (syncpoints freed). Also: the nvdisplay hub (Tegra186), the Tegra234 display that goes through the DCE, a DPAUX block that does not start,
// a dangling `nvidia,dpaux` phandle. Every block runs on its model (tests/FakeNvTegraDisplay.hpp, FakeNvTegraSor.hpp, FakeNvTegraDpaux.hpp,
// FakeNvTegraHdmi.hpp). No threads (tests/KernelStubs.cpp).
//
// Run: tests/run_host_tests.sh NvTegraDisplayTest
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <string>
#include <vector>
#include "FakeNvTegraDisplay.hpp"
#include "FakeNvTegraDisplayOutput.hpp"
#include "FakeNvTegraDpaux.hpp"
#include "FakeNvTegraHdmi.hpp"
#include "FakeNvTegraHost1x.hpp"
#include "FakeNvTegraSor.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraDisplay.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraRegistration.hpp"

using namespace hardware;
using namespace hardware::nv_tegra;
using namespace drivertest;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

using RefKind = driver::PlatformReferenceKind;
constexpr uint64_t kDcBase = 0x54200000, kDcStride = 0x40000, kSorBase = 0x54540000, kSor1Base = 0x54580000, kDpauxBase = 0x545c0000, kHdmiBase = 0x54280000;
constexpr uint32_t kDpauxPhandle = 0x40;
constexpr uint32_t kContSyncptVsync = 0x028;

std::vector<uint8_t> be32(uint32_t v) { return {uint8_t(v >> 24), uint8_t(v >> 16), uint8_t(v >> 8), uint8_t(v)}; }

bool contains(const std::string& text, const std::string& part) { return text.find(part) != std::string::npos; }

driver::PlatformDevice dc_node(const char* compatible, uint32_t pipe, bool domain) {
  static const char* kNames[3] = {"dc@54200000", "dc@54240000", "dc@54280000"};
  driver::PlatformDevice d = FakePlatformBus::make(kNames[pipe], compatible);
  FakePlatformBus::add_range(d, "", kDcBase + kDcStride * pipe, kDcStride);
  FakePlatformBus::add_interrupt(d, "", 105 + pipe);
  FakePlatformBus::add_reference(d, RefKind::Clock, "dc", 1, {27 + pipe});
  FakePlatformBus::add_reference(d, RefKind::Clock, "parent", 1, {70});
  FakePlatformBus::add_reference(d, RefKind::Reset, "dc", 1, {27 + pipe});
  if (domain) FakePlatformBus::add_reference(d, RefKind::PowerDomain, pipe == 0 ? "dis" : "disb", 3, {pipe});
  return d;
}

driver::PlatformDevice sor_node(const char* name, const char* compatible, uint64_t base, const char* pad) {
  driver::PlatformDevice d = FakePlatformBus::make(name, compatible);
  FakePlatformBus::add_range(d, "", base, 0x1000);
  FakePlatformBus::add_interrupt(d, "", 108);
  for (const char* clock : {"sor", "out", "parent", "dp", "safe", "pad"}) FakePlatformBus::add_reference(d, RefKind::Clock, clock, 1, {60});
  FakePlatformBus::add_reference(d, RefKind::Reset, "sor", 1, {60});
  for (const char* supply : {"avdd-io-hdmi-dp", "vdd-hdmi-dp-pll", "hdmi"}) FakePlatformBus::add_reference(d, RefKind::Supply, supply, 2, {1});
  FakePlatformBus::add_reference(d, RefKind::PowerDomain, pad, 3, {1});
  return d;
}

driver::PlatformDevice dpaux_node(const char* compatible) {
  driver::PlatformDevice d = FakePlatformBus::make("dpaux@545c0000", compatible);
  FakePlatformBus::add_range(d, "", kDpauxBase, 0x200);
  FakePlatformBus::add_interrupt(d, "", 191);
  FakePlatformBus::add_reference(d, RefKind::Clock, "dpaux", 1, {181});
  FakePlatformBus::add_reference(d, RefKind::Clock, "parent", 1, {182});
  FakePlatformBus::add_reference(d, RefKind::Reset, "dpaux", 2, {181});
  d.phandle = kDpauxPhandle;
  return d;
}

// A DisplayPort monitor behind the DPAUX model: DPCD 1.2, HBR, 4 lanes, and a lane status that reports every lane trained; an EDID of 1080p and 720p.
void plug_monitor(FakeNvTegraDpaux& aux) {
  aux.dpcd[0x000] = 0x12;
  aux.dpcd[0x001] = 0x0a;
  aux.dpcd[0x002] = 0x84;
  aux.dpcd[0x003] = 0x01;
  aux.dpcd[0x006] = 0x01;
  aux.dpcd[0x202] = 0x77;
  aux.dpcd[0x203] = 0x77;
  aux.dpcd[0x204] = 0x01;
  EdidSpec s;
  s.base = {timing_1080p(), timing_720p()};
  const std::vector<uint8_t> edid = make_edid(s);
  for (uint32_t i = 0; i < 128; ++i) aux.edid[i] = edid[i];
}

void test_tegra210() {
  FakeNvTegraBoard board(NvTegraSoc::Tegra210);
  FakeNvTegraDisplay display(false, &board.log);
  display.allow_unpowered = true;
  FakeNvTegraSor sor(&board.log, 0x18, 0x5c), sor1(&board.log, 0x18, 0x5c);
  sor.set_power(true, true);
  sor1.set_power(true, true);
  FakeNvTegraDpaux aux(&board.log);
  aux.set_power(true, true);
  aux.on_done = [&board] { board.lines.raise(191); };   // AUX_DONE on the block's line
  plug_monitor(aux);
  board.extra_spaces[kDcBase] = &display.head(0);
  board.extra_spaces[kDcBase + kDcStride] = &display.head(1);
  board.extra_spaces[kSorBase] = &sor;
  board.extra_spaces[kSor1Base] = &sor1;
  board.extra_spaces[kDpauxBase] = &aux;

  FakePlatformBus bus;
  (void)bus.add(board.device);
  (void)bus.add(dc_node("nvidia,tegra210-dc", 0, true));
  (void)bus.add(dc_node("nvidia,tegra210-dc", 1, true));
  (void)bus.add(dpaux_node("nvidia,tegra210-dpaux"));
  const uint32_t sor_index = bus.add(sor_node("sor@54540000", "nvidia,tegra210-sor", kSorBase, "lvds"));
  bus.set_property(sor_index, "nvidia,dpaux", be32(kDpauxPhandle));
  (void)bus.add(sor_node("sor@54580000", "nvidia,tegra210-sor1", kSor1Base, "hdmi"));

  driver::DriverRegistry registry;
  register_nv_tegra(registry);
  driver::DriverHost host(registry, board.services());
  CHECK(host.start_platform_devices(bus).started == 1);
  driver::IDriverInstance* instance = host.instance(0);
  CHECK(instance != nullptr);
  if (!instance) return;
  const std::string status = instance->status();
  CHECK(contains(status, "; display: 2 heads, connectors: DP-1 HDMI-1, showing DP-1"));
  if (!contains(status, "showing DP-1")) printf("  status: %s\n", status.c_str());
  NvTegraDisplay* platform = nv_tegra_display(*instance);
  CHECK(platform && platform->running() && platform->head_count() == 2 && platform->sor_count() == 2 && platform->dpaux(0) && !platform->hdmi());
  IGraphicsProcessingUnit* gpu = instance->display();
  CHECK(gpu != nullptr && gpu == platform->display());
  if (!gpu || !platform) return;
  CHECK(gpu->width() == 1920 && gpu->height() == 1080 && gpu->mode_count() == 3);
  // The head's vsync syncpoint (7.2 step 3): enable bit 8 with the id, an id no other user has.
  const Optional<uint32_t> sp0 = platform->head_syncpoint(0), sp1 = platform->head_syncpoint(1);
  CHECK(sp0.has_value() && sp1.has_value() && sp0.value() != sp1.value() && platform->syncpoints()->allocated(sp0.value()));
  if (sp0.has_value()) CHECK(display.active(0, kContSyncptVsync) == (0x100u | sp0.value()));
  // DP-1 is shown through the SOR on head 0, window A over the framebuffer.
  NvTegraDc* head = platform->head(0);
  CHECK(head && head->enabled() && head->window_enabled(0) && platform->sor(0)->enabled() && !platform->sor(0)->hdmi());
  NvTegraDisplayDevice* device = platform->device();
  CHECK(device && display.win_active(0, 0x800) == static_cast<uint32_t>(device->framebuffer_address()));
  CHECK(platform->dpaux(0)->pad_mode() == NvTegraDpauxPadMode::Aux);
  // IMonitorSource: the DP monitor's EDID; the HDMI connector finds nothing (no DDC bus).
  IMonitorSource* monitors = gpu->monitor_source();
  ConnectorInfo info;
  CHECK(monitors && monitors->connector_count() == 2 && monitors->connector_info(0, &info) && info.connected && info.type == ConnectorType::DisplayPort);
  CHECK(monitors->connector_info(1, &info) && !info.connected && info.type == ConnectorType::Hdmi && strcmp(info.name, "HDMI-1") == 0);
  uint8_t edid[128];
  CHECK(monitors->read_edid(0, ByteView(edid, 128)) == 128 && edid[54] == aux.edid[54]);
  // A mode change goes through the SOR again.
  CHECK(gpu->set_mode(1) && gpu->width() == 1280 && platform->sor(0)->enabled());
  // Suspend and resume of the instance: the SOR and the head go down and come back with the same mode.
  CHECK(instance->suspend());
  CHECK(!head->enabled() && !platform->sor(0)->enabled());
  CHECK(instance->resume());
  CHECK(head->enabled() && platform->sor(0)->enabled() && gpu->width() == 1280);
  // Stop: everything down, the syncpoints given back.
  NvTegraSyncpoints* syncpoints = platform->syncpoints();
  const uint32_t id = sp0.has_value() ? sp0.value() : 0;
  instance->stop();
  CHECK(!platform->running() && instance->display() == nullptr && !syncpoints->allocated(id));
  CHECK(display.clean() && aux.violations.empty() && sor.violation_count() == 0 && sor1.violation_count() == 0);
}

void test_tegra20_reservation() {
  FakeNvTegraBoard board(NvTegraSoc::Tegra20);
  FakeNvTegraDisplay display(false, &board.log);
  display.allow_unpowered = true;
  FakeNvTegraHdmi hdmi(&board.log);
  hdmi.set_power(true, true);
  board.extra_spaces[kDcBase] = &display.head(0);
  board.extra_spaces[kDcBase + kDcStride] = &display.head(1);
  board.extra_spaces[kHdmiBase] = &hdmi;
  FakePlatformBus bus;
  (void)bus.add(board.device);
  (void)bus.add(dc_node("nvidia,tegra20-dc", 0, false));
  (void)bus.add(dc_node("nvidia,tegra20-dc", 1, false));
  driver::PlatformDevice h = FakePlatformBus::make("hdmi@54280000", "nvidia,tegra20-hdmi");
  FakePlatformBus::add_range(h, "", kHdmiBase, 0x40000);
  FakePlatformBus::add_reference(h, RefKind::Clock, "hdmi", 1, {51});
  FakePlatformBus::add_reference(h, RefKind::Reset, "hdmi", 1, {51});
  (void)bus.add(h);
  driver::DriverRegistry registry;
  register_nv_tegra(registry);
  driver::DriverHost host(registry, board.services());
  CHECK(host.start_platform_devices(bus).started == 1);
  driver::IDriverInstance* instance = host.instance(0);
  if (!instance) return;
  NvTegraDisplay* platform = nv_tegra_display(*instance);
  CHECK(platform && platform->running() && platform->hdmi() && contains(instance->status(), "; display: 2 heads, connectors: HDMI-1, no monitor"));
  if (!platform) return;
  // 6.4: the boot loader's vblank syncpoints are the allocator's again; the heads took others first.
  NvTegraSyncpoints* syncpoints = platform->syncpoints();
  CHECK(!syncpoints->reserved(26) && !syncpoints->reserved(27));
  CHECK(platform->head(0)->reset_done() && platform->head(1)->reset_done());
  const Optional<uint32_t> sp0 = platform->head_syncpoint(0);
  CHECK(sp0.has_value() && sp0.value() != 26 && sp0.value() != 27);
  CHECK(instance->display() != nullptr && instance->display()->monitor_source()->connector_count() == 1);
  CHECK(display.clean());
}

void test_tegra186_hub() {
  FakeNvTegraBoard board(NvTegraSoc::Tegra186);
  FakeNvTegraDisplay display(true, &board.log);
  display.allow_unpowered = true;
  FakeNvTegraSor sor(&board.log, 0x164, 0x168);
  sor.set_power(true, true);
  FakeNvTegraDpaux aux(&board.log);
  aux.set_power(true, true);
  aux.on_done = [&board] { board.lines.raise(191); };
  plug_monitor(aux);
  for (uint32_t i = 0; i < 3; ++i) board.extra_spaces[kDcBase + kDcStride * i] = &display.head(i);
  board.extra_spaces[kSorBase] = &sor;
  board.extra_spaces[kDpauxBase] = &aux;
  FakePlatformBus bus;
  (void)bus.add(board.device);
  driver::PlatformDevice hub = FakePlatformBus::make("display-hub@15200000", "nvidia,tegra186-display");
  for (const char* clock : {"disp", "dsc", "hub"}) FakePlatformBus::add_reference(hub, RefKind::Clock, clock, 1, {1});
  for (const char* reset : {"misc", "wgrp0", "wgrp1", "wgrp2", "wgrp3", "wgrp4", "wgrp5"}) FakePlatformBus::add_reference(hub, RefKind::Reset, reset, 1, {1});
  (void)bus.add(hub);
  for (uint32_t i = 0; i < 3; ++i) {
    const uint32_t index = bus.add(dc_node("nvidia,tegra186-dc", i, false));
    bus.set_property(index, "nvidia,head", be32(i));
  }
  (void)bus.add(dpaux_node("nvidia,tegra186-dpaux"));
  const uint32_t sor_index = bus.add(sor_node("sor@54540000", "nvidia,tegra186-sor", kSorBase, "hdmi-dp0"));
  bus.set_property(sor_index, "nvidia,dpaux", be32(kDpauxPhandle));
  bus.set_property(sor_index, "nvidia,interface", be32(0));
  driver::DriverRegistry registry;
  register_nv_tegra(registry);
  driver::DriverHost host(registry, board.services());
  CHECK(host.start_platform_devices(bus).started == 1);
  driver::IDriverInstance* instance = host.instance(0);
  if (!instance) return;
  NvTegraDisplay* platform = nv_tegra_display(*instance);
  CHECK(platform && platform->running() && platform->head_count() == 3);
  if (!platform || !platform->running()) {
    printf("  status: %s\n", instance->status());
    return;
  }
  CHECK(contains(instance->status(), "3 heads, connectors: DP-1, showing DP-1"));
  NvTegraDisplayDevice* device = platform->device();
  CHECK(device && device->lut_address() != 0 && display.owner(0) == 0 && platform->sor(0)->enabled());
  const Optional<uint32_t> sp0 = platform->head_syncpoint(0);
  if (sp0.has_value()) CHECK(display.active(0, kContSyncptVsync) == (0x80000000u | sp0.value()));
  instance->stop();
  CHECK(display.owner(0) == 0xF && display.clean() && aux.violations.empty() && sor.violation_count() == 0);
}

void test_left_out() {
  // Tegra234: the display node is there, but it goes through the DCE.
  {
    FakeNvTegraBoard board(NvTegraSoc::Tegra234);
    FakePlatformBus bus;
    (void)bus.add(board.device);
    (void)bus.add(FakePlatformBus::make("display@13800000", "nvidia,tegra234-display"));
    driver::DriverRegistry registry;
    register_nv_tegra(registry);
    driver::DriverHost host(registry, board.services());
    CHECK(host.start_platform_devices(bus).started == 1);
    driver::IDriverInstance* instance = host.instance(0);
    CHECK(instance && instance->display() == nullptr && contains(instance->status(), "; no display: the Tegra234/264 display goes through the DCE"));
  }
  // A DPAUX block whose clock is refused, and a SOR whose nvidia,dpaux names no node: both SORs are left out; the HDMI one stays.
  {
    FakeNvTegraBoard board(NvTegraSoc::Tegra210);
    FakeNvTegraDisplay display(false, &board.log);
    display.allow_unpowered = true;
    FakeNvTegraSor sor(&board.log, 0x18, 0x5c), sor1(&board.log, 0x18, 0x5c), sor2(&board.log, 0x18, 0x5c);
    sor.set_power(true, true);
    sor1.set_power(true, true);
    sor2.set_power(true, true);
    FakeNvTegraDpaux aux(&board.log);
    aux.set_power(true, true);
    board.extra_spaces[kDcBase] = &display.head(0);
    board.extra_spaces[kSorBase] = &sor;
    board.extra_spaces[kSor1Base] = &sor1;
    board.extra_spaces[0x545a0000] = &sor2;
    board.extra_spaces[kDpauxBase] = &aux;
    board.resources.fail("clock_enable", "dpaux", driver::ResourceStatus::Failed, false);
    FakePlatformBus bus;
    (void)bus.add(board.device);
    (void)bus.add(dc_node("nvidia,tegra210-dc", 0, true));
    (void)bus.add(dpaux_node("nvidia,tegra210-dpaux"));
    const uint32_t a = bus.add(sor_node("sor@54540000", "nvidia,tegra210-sor", kSorBase, "lvds"));
    bus.set_property(a, "nvidia,dpaux", be32(kDpauxPhandle));
    const uint32_t b = bus.add(sor_node("sor@545a0000", "nvidia,tegra210-sor", 0x545a0000, "lvds"));
    bus.set_property(b, "nvidia,dpaux", be32(0x77));
    (void)bus.add(sor_node("sor@54580000", "nvidia,tegra210-sor1", kSor1Base, "hdmi"));
    driver::DriverRegistry registry;
    register_nv_tegra(registry);
    driver::DriverHost host(registry, board.services());
    CHECK(host.start_platform_devices(bus).started == 1);
    driver::IDriverInstance* instance = host.instance(0);
    if (!instance) return;
    const std::string status = instance->status();
    CHECK(contains(status, "; display: 1 head, connectors: HDMI-1, no monitor (a SOR whose DPAUX block could not be started left out; a SOR whose"));
    if (!contains(status, "connectors: HDMI-1")) printf("  status: %s\n", status.c_str());
    NvTegraDisplay* platform = nv_tegra_display(*instance);
    CHECK(platform && platform->sor_count() == 1 && !platform->dpaux(0));
  }
  // Display nodes, but no connector this unit drives: the display is not offered, and the status says why.
  {
    FakeNvTegraBoard board(NvTegraSoc::Tegra124);
    FakeNvTegraDisplay display(false, &board.log);
    display.allow_unpowered = true;
    board.extra_spaces[kDcBase] = &display.head(0);
    FakePlatformBus bus;
    (void)bus.add(board.device);
    (void)bus.add(dc_node("nvidia,tegra124-dc", 0, true));
    driver::PlatformDevice off = dc_node("nvidia,tegra124-dc", 1, true);
    off.enabled = false;
    (void)bus.add(off);
    driver::DriverRegistry registry;
    register_nv_tegra(registry);
    driver::DriverHost host(registry, board.services());
    CHECK(host.start_platform_devices(bus).started == 1);
    driver::IDriverInstance* instance = host.instance(0);
    if (!instance) return;
    CHECK(instance->display() == nullptr && contains(instance->status(), "; no display: no connector this unit can drive"));
    NvTegraDisplay* platform = nv_tegra_display(*instance);
    CHECK(platform && !platform->running() && platform->head_count() == 0 && !platform->head_syncpoint(0).has_value());
    CHECK(display.clean());
  }
}

}  // namespace

int main() {
  test_tegra210();
  test_tegra20_reservation();
  test_tegra186_hub();
  test_left_out();
  if (g_failed) {
    printf("NvTegraDisplayTest: %d checks failed\n", g_failed);
    return 1;
  }
  printf("NvTegraDisplayTest: all checks passed\n");
  return 0;
}
