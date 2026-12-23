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

// The AMD ACPI methods (RadeonKmsCore/AmdRadeonAcpi) against docs/Hardware/AMD/RadeonKmsCore.Platform.md 2: every ATIF, ATCS and ATPX
// function with its input bytes checked exactly and its output parsed, the size-field rule (a shorter structure: the field is absent),
// the ATIF start-up (the parameters asked for when only BIOS requests are advertised, the three notification modes), the video event
// with its backlight and discrete-GPU actions, the ATCS retry (complete, pending three times, refused, unknown, short), the ATPX
// vector correction including the MS hybrid rule, the switch sequence with missing steps, the 200 ms power-off wait, the lists with
// short entries and bad ids, ATRM over a 4 KiB-piece ROM, and every truncation and bit flip of each output.
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <map>
#include <vector>
#include "DmaArena.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonAcpi.hpp"

using namespace hardware;
using namespace hardware::amd_radeon;
using namespace drivertest;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

using Bytes = std::vector<uint8_t>;

// Little-endian structure builder.
struct B {
  Bytes b;
  B& u8(uint32_t v) { b.push_back(static_cast<uint8_t>(v)); return *this; }
  B& u16(uint32_t v) { return u8(v).u8(v >> 8); }
  B& u32(uint32_t v) { return u16(v).u16(v >> 16); }
  // With the size word in front.
  Bytes sized() const {
    Bytes out;
    const uint32_t size = static_cast<uint32_t>(b.size() + 2);
    out.push_back(static_cast<uint8_t>(size));
    out.push_back(static_cast<uint8_t>(size >> 8));
    out.insert(out.end(), b.begin(), b.end());
    return out;
  }
};

struct Call {
  AcpiMethod method;
  uint32_t function;
  Bytes in;
};

struct Acpi final : IAmdRadeonAcpi {
  std::map<std::pair<int, uint32_t>, std::vector<Bytes>> replies;   // in order; the last repeats
  std::vector<Call> calls;
  Bytes rom;
  uint32_t rom_fail_at = ~0u;   // ATRM fails from this offset
  bool set(AcpiMethod m, uint32_t f, Bytes reply) {
    replies[{static_cast<int>(m), f}] = {std::move(reply)};
    return true;
  }
  bool evaluate(AcpiMethod method, uint32_t function, ConstByteView in, ByteView out, uint64_t* returned) override {
    calls.push_back({method, function, Bytes(in.data(), in.data() + in.size())});
    auto it = replies.find({static_cast<int>(method), function});
    if (it == replies.end() || it->second.empty()) return false;
    const Bytes reply = it->second.front();
    if (it->second.size() > 1) it->second.erase(it->second.begin());
    const uint64_t n = reply.size() < out.size() ? reply.size() : out.size();
    if (n) memcpy(out.data(), reply.data(), n);
    *returned = reply.size();
    return true;
  }
  bool atrm(uint32_t offset, uint32_t length, ByteView out, uint64_t* returned) override {
    calls.push_back({AcpiMethod::Atif, 0xa7a7, B().u32(offset).u32(length).b});
    if (offset >= rom_fail_at) return false;
    const uint64_t left = offset < rom.size() ? rom.size() - offset : 0;
    const uint64_t n = left < length ? left : length;
    if (n) memcpy(out.data(), rom.data() + offset, n);
    *returned = n;
    return true;
  }
  std::vector<uint32_t> functions(AcpiMethod m) const {
    std::vector<uint32_t> out;
    for (const Call& c : calls) if (c.method == m && c.function != 0xa7a7) out.push_back(c.function);
    return out;
  }
};

Bytes atif_verify(uint32_t functions, uint32_t notifications = 0x1ff) { return B().u16(1).u32(notifications).u32(functions).sized(); }
Bytes atif_params(uint32_t valid, uint32_t flags, int code = -1) {
  B b;
  b.u32(valid).u32(flags);
  if (code >= 0) b.u8(code);
  return b.sized();
}

struct Actions final : IAmdRadeonAtifActions {
  std::vector<int> backlight;
  int dgpu_events = 0;
  void set_backlight(uint8_t level) override { backlight.push_back(level); }
  void dgpu_display_event() override { ++dgpu_events; }
};

void atif_init() {
  {
    Acpi acpi;
    acpi.set(AcpiMethod::Atif, 0, atif_verify(atif::kFnSystemParameters | atif::kFnSystemBiosRequests));
    acpi.set(AcpiMethod::Atif, 1, atif_params(0x7, 0x5));   // notify 81, lid not via int 10h
    AmdRadeonAtif a(acpi);
    CHECK(a.init(true, true) == AcpiStatus::Ok && a.ready() && a.version() == 1 && a.notifications() == 0x1ff);
    CHECK(a.notify_enabled() && a.notify_code() == 0x81 && a.lid_not_via_int10());
    CHECK(acpi.functions(AcpiMethod::Atif) == (std::vector<uint32_t>{0, 1}));
    CHECK(acpi.calls[0].in.empty());
  }
  {
    // Only BIOS requests advertised: parameters asked anyway; mode 2 with its code byte.
    Acpi acpi;
    acpi.set(AcpiMethod::Atif, 0, atif_verify(atif::kFnSystemBiosRequests));
    acpi.set(AcpiMethod::Atif, 1, atif_params(0x3, 0x2, 0xd3));
    AmdRadeonAtif a(acpi);
    CHECK(a.init(true, true) == AcpiStatus::Ok && a.notify_enabled() && a.notify_code() == 0xd3);
    CHECK((a.functions() & atif::kFnSystemParameters) != 0);
  }
  {
    // Mode 2 without the code byte (size 10): no notifications. Flags outside the valid mask ignored. Mode 3: none.
    for (const Bytes& params : {atif_params(0x3, 0x2), atif_params(0x1, 0x2, 0xd0), atif_params(0x3, 0x3, 0xd0), atif_params(0x3, 0x0, 0xd0)}) {
      Acpi acpi;
      acpi.set(AcpiMethod::Atif, 0, atif_verify(atif::kFnSystemParameters));
      acpi.set(AcpiMethod::Atif, 1, params);
      AmdRadeonAtif a(acpi);
      CHECK(a.init(true, true) == AcpiStatus::Ok && a.ready() && !a.notify_enabled());
    }
    // Size below 10, or the call failing: ATIF still usable, notifications off.
    Acpi acpi;
    acpi.set(AcpiMethod::Atif, 0, atif_verify(atif::kFnSystemParameters));
    acpi.set(AcpiMethod::Atif, 1, B().u32(3).u16(1).sized());
    AmdRadeonAtif a(acpi);
    CHECK(a.init(true, true) == AcpiStatus::Ok && !a.notify_enabled());
    Acpi none;
    none.set(AcpiMethod::Atif, 0, atif_verify(atif::kFnSystemParameters));
    AmdRadeonAtif n(none);
    CHECK(n.init(true, true) == AcpiStatus::Ok && n.ready() && !n.notify_enabled());
  }
  {
    // No parameters at all: not asked.
    Acpi acpi;
    acpi.set(AcpiMethod::Atif, 0, atif_verify(atif::kFnLidState));
    AmdRadeonAtif a(acpi);
    CHECK(a.init(true, true) == AcpiStatus::Ok && acpi.calls.size() == 1);
  }
  {
    // Not AVIVO, no BIOS, no method, a short VERIFY: not ready.
    Acpi acpi;
    AmdRadeonAtif a(acpi);
    CHECK(a.init(false, true) == AcpiStatus::Unsupported && acpi.calls.empty());
    CHECK(a.init(true, false) == AcpiStatus::Unsupported);
    CHECK(a.init(true, true) == AcpiStatus::NoMethod && !a.ready());
    acpi.set(AcpiMethod::Atif, 0, B().u16(1).u32(0).sized());
    CHECK(a.init(true, true) == AcpiStatus::Malformed && !a.ready());
    bool closed = false;
    CHECK(a.lid_state(&closed) == AcpiStatus::NotReady);
  }
}

AmdRadeonAtif ready_atif(Acpi& acpi, uint32_t functions) {
  acpi.set(AcpiMethod::Atif, 0, atif_verify(functions));
  acpi.set(AcpiMethod::Atif, 1, atif_params(0x3, 0x1));
  AmdRadeonAtif a(acpi);
  CHECK(a.init(true, true) == AcpiStatus::Ok);
  acpi.calls.clear();
  return a;
}

void atif_functions() {
  Acpi acpi;
  AmdRadeonAtif a = ready_atif(acpi, 0x1fffff);
  {
    acpi.set(AcpiMethod::Atif, 2, B().u32(0x81).u8(1).u8(2).u8(3).u8(4).u8(5).u8(1).u8(200).sized());
    AtifBiosRequests r;
    CHECK(a.bios_requests(&r) == AcpiStatus::Ok && r.pending == 0x81 && r.panel_expansion == 1 && r.thermal_gfx == 2 &&
          r.thermal_state == 3 && r.forced_power_gfx == 4 && r.forced_power_state == 5 && r.power_source == 1 && r.has_backlight &&
          r.backlight == 200);
    acpi.set(AcpiMethod::Atif, 2, B().u32(0x81).u8(1).sized());   // short: the backlight is absent
    CHECK(a.bios_requests(&r) == AcpiStatus::Ok && !r.has_backlight && r.thermal_gfx == 0);
    acpi.set(AcpiMethod::Atif, 2, B().u16(0x81).sized());
    CHECK(a.bios_requests(&r) == AcpiStatus::Malformed);
  }
  {
    acpi.calls.clear();
    acpi.set(AcpiMethod::Atif, 3, B().u16(atif::kLcd1 | atif::kDfp2).sized());
    uint16_t now = 0;
    CHECK(a.select_active_displays(atif::kLcd1 | atif::kDfp2, 0x1fff, &now) == AcpiStatus::Ok && now == 0x81);
    CHECK(acpi.calls[0].in == (Bytes{6, 0, 0x81, 0, 0xff, 0x1f}));
  }
  {
    bool closed = false;
    acpi.set(AcpiMethod::Atif, 4, B().u8(1).sized());
    CHECK(a.lid_state(&closed) == AcpiStatus::Ok && closed);
    acpi.set(AcpiMethod::Atif, 4, B().u8(0).sized());
    CHECK(a.lid_state(&closed) == AcpiStatus::Ok && !closed);
    acpi.set(AcpiMethod::Atif, 4, B().u8(2).sized());
    CHECK(a.lid_state(&closed) == AcpiStatus::Malformed);
    acpi.set(AcpiMethod::Atif, 4, B().sized());
    CHECK(a.lid_state(&closed) == AcpiStatus::Malformed);
  }
  {
    acpi.calls.clear();
    TvStandard tv = TvStandard::Ntsc;
    acpi.set(AcpiMethod::Atif, 5, B().u8(9).sized());
    CHECK(a.get_tv_standard(&tv) == AcpiStatus::Ok && tv == TvStandard::ScartRgb);
    acpi.set(AcpiMethod::Atif, 5, B().u8(7).sized());
    CHECK(a.get_tv_standard(&tv) == AcpiStatus::Malformed);
    acpi.set(AcpiMethod::Atif, 6, B().sized());
    CHECK(a.set_tv_standard(TvStandard::PalN) == AcpiStatus::Ok && acpi.calls.back().in == (Bytes{3, 0, 6}));
    CHECK(a.set_tv_standard(static_cast<TvStandard>(8)) == AcpiStatus::Malformed);
    PanelExpansion mode = PanelExpansion::Off;
    acpi.set(AcpiMethod::Atif, 7, B().u8(2).sized());
    CHECK(a.get_panel_expansion(&mode) == AcpiStatus::Ok && mode == PanelExpansion::Aspect);
    acpi.set(AcpiMethod::Atif, 8, B().sized());
    CHECK(a.set_panel_expansion(PanelExpansion::Full) == AcpiStatus::Ok && acpi.calls.back().in == (Bytes{3, 0, 1}));
    acpi.set(AcpiMethod::Atif, 0x0d, B().sized());
    CHECK(a.temperature_change(0x0100, 95) == AcpiStatus::Ok && acpi.calls.back().in == (Bytes{6, 0, 0, 1, 95, 0}));
  }
  {
    // Device lists: an entry size larger than the fields, a short one (absent fields), more entries than room.
    acpi.set(AcpiMethod::Atif, 0x0f, B().u16(2).u16(10).u32(atif::kXgp).u16(1).u16(0x10).u16(0xeeee).u32(atif::kVgaEnabled).u16(2).u16(0x20).u16(0).b);
    AtifGraphicsDevice devices[4];
    uint32_t count = 0;
    CHECK(a.graphics_device_types(ArrayView<AtifGraphicsDevice>(devices, 4), &count) == AcpiStatus::Ok && count == 2);
    CHECK(devices[0].flags == atif::kXgp && devices[0].bus == 1 && devices[0].device == 0x10 && devices[1].flags == atif::kVgaEnabled && devices[1].device == 0x20);
    acpi.set(AcpiMethod::Atif, 0x0f, B().u16(1).u16(5).u32(7).u8(3).b);
    CHECK(a.graphics_device_types(ArrayView<AtifGraphicsDevice>(devices, 4), &count) == AcpiStatus::Ok && count == 1);
    CHECK(devices[0].flags == 7 && devices[0].bus == 0 && devices[0].device == 0);
    acpi.set(AcpiMethod::Atif, 0x0f, B().u16(3).u16(8).u32(1).u32(2).b);   // entries past the end
    CHECK(a.graphics_device_types(ArrayView<AtifGraphicsDevice>(devices, 4), &count) == AcpiStatus::Malformed);
    acpi.set(AcpiMethod::Atif, 0x0f, B().u16(1).u16(0).b);
    CHECK(a.graphics_device_types(ArrayView<AtifGraphicsDevice>(devices, 4), &count) == AcpiStatus::Malformed);
    acpi.set(AcpiMethod::Atif, 0x15, B().u16(3).u16(4).u16(1).u16(5).u16(0).u16(6).u16(1).u16(7).b);
    AtifExternalGpu gpus[2];
    CHECK(a.external_gpus(ArrayView<AtifExternalGpu>(gpus, 2), &count) == AcpiStatus::Ok && count == 3);
    CHECK(gpus[0].flags == atif::kExternalPort && gpus[0].bus == 5 && gpus[1].flags == 0 && gpus[1].bus == 6);
  }
  {
    // A function the vector does not list.
    Acpi other;
    AmdRadeonAtif b = ready_atif(other, atif::kFnSystemParameters);
    bool closed = false;
    CHECK(b.lid_state(&closed) == AcpiStatus::Unsupported && other.calls.empty());
    AtifBiosRequests r;
    CHECK(b.bios_requests(&r) == AcpiStatus::Unsupported);
  }
}

void atif_event() {
  Acpi acpi;
  AmdRadeonAtif a = ready_atif(acpi, atif::kFnSystemParameters | atif::kFnSystemBiosRequests);
  Actions actions;
  acpi.set(AcpiMethod::Atif, 2, B().u32(atif::kPanelBrightness | atif::kDgpuDisplayEvent).u8(0).u8(0).u8(0).u8(0).u8(0).u8(0).u8(128).sized());
  CHECK(!a.handle_video_event(0x80, true, actions) && acpi.calls.empty());   // not our code
  CHECK(a.handle_video_event(0x81, false, actions));
  CHECK(actions.backlight == std::vector<int>{128} && actions.dgpu_events == 0);
  CHECK(a.handle_video_event(0x81, true, actions) && actions.dgpu_events == 1 && actions.backlight.size() == 2);
  acpi.set(AcpiMethod::Atif, 2, B().u32(0).sized());
  CHECK(!a.handle_video_event(0x81, true, actions));   // nothing pending: not consumed
  acpi.set(AcpiMethod::Atif, 2, B().u32(atif::kThermalState).sized());
  CHECK(a.handle_video_event(0x81, true, actions) && actions.backlight.size() == 2);
  // Without notifications nothing is ours.
  Acpi quiet;
  quiet.set(AcpiMethod::Atif, 0, atif_verify(atif::kFnSystemBiosRequests));
  quiet.set(AcpiMethod::Atif, 1, atif_params(0x3, 0x0));
  AmdRadeonAtif q(quiet);
  CHECK(q.init(true, true) == AcpiStatus::Ok && !q.handle_video_event(0x81, true, actions));
}

void atcs_methods() {
  FakeDriverTime time;
  Acpi acpi;
  AmdRadeonAtcs c(acpi, time);
  bool docked = false;
  CHECK(c.external_state(&docked) == AcpiStatus::NotReady);
  CHECK(c.init() == AcpiStatus::NoMethod);
  acpi.set(AcpiMethod::Atcs, 0, B().u16(1).u32(0xf).sized());
  CHECK(c.init() == AcpiStatus::Ok && c.version() == 1 && c.functions() == 0xf);
  acpi.set(AcpiMethod::Atcs, 1, B().u32(1).u32(1).sized());
  CHECK(c.external_state(&docked) == AcpiStatus::Ok && docked);
  acpi.set(AcpiMethod::Atcs, 1, B().u32(0).u32(1).sized());
  CHECK(c.external_state(&docked) == AcpiStatus::Ok && !docked);
  acpi.set(AcpiMethod::Atcs, 1, B().u32(1).sized());
  CHECK(c.external_state(&docked) == AcpiStatus::Malformed);
  CHECK(atcs_client_id(0x03, 0x1f, 0x7) == 0x03ff && atcs_client_id(1, 0, 0) == 0x100 && atcs_client_id(0, 1, 2) == 0x000a);
  {
    acpi.calls.clear();
    acpi.set(AcpiMethod::Atcs, 2, B().u8(2).sized());
    uint32_t calls = 0;
    CHECK(c.performance_request(0x0100, PciePerformance::Gen2, true, &calls) == AcpiStatus::Ok && calls == 1);
    CHECK(acpi.calls[0].in == (Bytes{10, 0, 0x00, 0x01, 0x03, 0x00, 0x03, 0x00, 1, 3}));
    CHECK(c.performance_request(0x0100, PciePerformance::Remove, false, &calls) == AcpiStatus::Ok);
    CHECK(acpi.calls[1].in == (Bytes{10, 0, 0x00, 0x01, 0x03, 0x00, 0x02, 0x00, 1, 0}));
  }
  {
    // Pending, pending, complete: three calls, two 10 us waits. Pending three times: success after three.
    acpi.replies[{static_cast<int>(AcpiMethod::Atcs), 2}] = {B().u8(3).sized(), B().u8(3).sized(), B().u8(2).sized()};
    uint32_t calls = 0;
    const uint64_t before = time.now_us();
    CHECK(c.performance_request(0, PciePerformance::Gen3, false, &calls) == AcpiStatus::Ok && calls == 3);
    CHECK(time.now_us() - before == 20);
    acpi.set(AcpiMethod::Atcs, 2, B().u8(3).sized());
    CHECK(c.performance_request(0, PciePerformance::Gen3, false, &calls) == AcpiStatus::Ok && calls == 3);
    acpi.set(AcpiMethod::Atcs, 2, B().u8(1).sized());
    CHECK(c.performance_request(0, PciePerformance::Gen3, false, &calls) == AcpiStatus::Refused && calls == 1);
    acpi.set(AcpiMethod::Atcs, 2, B().u8(7).sized());
    CHECK(c.performance_request(0, PciePerformance::Gen3, false, &calls) == AcpiStatus::Refused);
    acpi.set(AcpiMethod::Atcs, 2, B().sized());
    CHECK(c.performance_request(0, PciePerformance::Gen3, false, &calls) == AcpiStatus::Malformed);
    acpi.set(AcpiMethod::Atcs, 2, Bytes{2, 0, 2});   // size 2 below 3, even though the byte is there
    CHECK(c.performance_request(0, PciePerformance::Gen3, false, &calls) == AcpiStatus::Malformed);
  }
  {
    acpi.calls.clear();
    acpi.set(AcpiMethod::Atcs, 3, Bytes{});
    CHECK(c.device_ready() == AcpiStatus::Ok && acpi.calls[0].in.empty());
    acpi.set(AcpiMethod::Atcs, 4, B().u8(8).sized());
    uint8_t lanes = 0;
    CHECK(c.set_bus_width(0x0200, 16, &lanes) == AcpiStatus::Ok && lanes == 8);
    CHECK(acpi.calls.back().in == (Bytes{5, 0, 0x00, 0x02, 16}));
  }
  {
    Acpi limited;
    limited.set(AcpiMethod::Atcs, 0, B().u16(1).u32(atcs::kFnExternalState).sized());
    AmdRadeonAtcs d(limited, time);
    CHECK(d.init() == AcpiStatus::Ok);
    uint8_t lanes = 0;
    CHECK(d.performance_request(0, PciePerformance::Gen1, false) == AcpiStatus::Unsupported);
    CHECK(d.device_ready() == AcpiStatus::Unsupported && d.set_bus_width(0, 4, &lanes) == AcpiStatus::Unsupported);
  }
}

void atpx_methods() {
  FakeDriverTime time;
  {
    // Flags correct the vector: separate I2C mux -> both muxes, DFP muxed -> display mux, dynamic PX -> power control.
    Acpi acpi;
    acpi.set(AcpiMethod::Atpx, 0, B().u16(1).u32(atpx::kFnPxParameters | atpx::kFnSwitchStart | atpx::kFnSwitchEnd).sized());
    acpi.set(AcpiMethod::Atpx, 1, B().u32(0xffff).u32(atpx::kSeparateI2cMux | atpx::kDynamicPx | 0x10000).sized());
    AmdRadeonAtpx p(acpi, time);
    CHECK(p.init(false) == AcpiStatus::Ok && p.ready());
    CHECK(p.flags() == (atpx::kSeparateI2cMux | atpx::kDynamicPx));   // bit 16 is outside the valid mask
    CHECK(p.functions() == (atpx::kFnPxParameters | atpx::kFnSwitchStart | atpx::kFnSwitchEnd | atpx::kFnI2cMux | atpx::kFnDisplayMux |
                            atpx::kFnPowerControl));
    acpi.calls.clear();
    for (uint32_t f : {2u, 3u, 4u, 5u, 6u}) acpi.set(AcpiMethod::Atpx, f, Bytes{});
    CHECK(p.switch_to(PxGpu::Discrete) == AcpiStatus::Ok);
    CHECK(acpi.functions(AcpiMethod::Atpx) == (std::vector<uint32_t>{5, 3, 4, 6}));
    for (const Call& c : acpi.calls) CHECK(c.in == (Bytes{4, 0, 1, 0}));
    acpi.calls.clear();
    const uint64_t before = time.now_us();
    CHECK(p.set_power(PxGpu::Discrete, false) == AcpiStatus::Ok && acpi.calls[0].in == (Bytes{3, 0, 0}));
    CHECK(time.now_us() - before == 200'000);
    CHECK(p.set_power(PxGpu::Discrete, true) == AcpiStatus::Ok && acpi.calls[1].in == (Bytes{3, 0, 1}) && time.now_us() - before == 200'000);
    CHECK(p.set_power(PxGpu::Integrated, false) == AcpiStatus::Ok && acpi.calls.size() == 2);   // ignored
  }
  {
    // A muxed output alone: display mux only; the switch skips the absent steps. Dynamic power-off -> power control.
    Acpi acpi;
    acpi.set(AcpiMethod::Atpx, 0, B().u16(1).u32(atpx::kFnPxParameters).sized());
    acpi.set(AcpiMethod::Atpx, 1, B().u32(0xffff).u32(atpx::kTvMuxed | atpx::kDynamicDgpuPowerOff).sized());
    acpi.set(AcpiMethod::Atpx, 3, Bytes{});
    AmdRadeonAtpx p(acpi, time);
    CHECK(p.init(false) == AcpiStatus::Ok && p.functions() == (atpx::kFnPxParameters | atpx::kFnDisplayMux | atpx::kFnPowerControl));
    acpi.calls.clear();
    CHECK(p.switch_to(PxGpu::Integrated) == AcpiStatus::Ok && acpi.functions(AcpiMethod::Atpx) == std::vector<uint32_t>{3});
    CHECK(acpi.calls[0].in == (Bytes{4, 0, 0, 0}));
    CHECK(p.i2c_mux(PxGpu::Integrated) == AcpiStatus::Unsupported && p.switch_start(PxGpu::Integrated) == AcpiStatus::Unsupported);
    acpi.replies.erase({static_cast<int>(AcpiMethod::Atpx), 3});
    CHECK(p.display_mux(PxGpu::Discrete) == AcpiStatus::NoMethod && p.switch_to(PxGpu::Discrete) == AcpiStatus::NoMethod);
  }
  {
    // MS hybrid: power control only when the bridge cannot do D3 itself.
    for (const bool d3 : {false, true}) {
      Acpi acpi;
      acpi.set(AcpiMethod::Atpx, 0, B().u16(1).u32(atpx::kFnPxParameters | atpx::kFnPowerControl).sized());
      acpi.set(AcpiMethod::Atpx, 1, B().u32(0xffff).u32(atpx::kMsHybrid | atpx::kDynamicPx).sized());
      AmdRadeonAtpx p(acpi, time);
      CHECK(p.init(d3) == AcpiStatus::Ok && p.uses_power_control() == !d3);
      if (d3) CHECK(p.set_power(PxGpu::Discrete, false) == AcpiStatus::Unsupported);
    }
  }
  {
    // Parameters: size below 10 or absent method fail the init; no parameters function: no flags.
    Acpi acpi;
    acpi.set(AcpiMethod::Atpx, 0, B().u16(1).u32(atpx::kFnPxParameters).sized());
    acpi.set(AcpiMethod::Atpx, 1, B().u32(0xffff).u16(0).sized());
    AmdRadeonAtpx p(acpi, time);
    CHECK(p.init(false) == AcpiStatus::Malformed && !p.ready() && p.set_power(PxGpu::Discrete, true) == AcpiStatus::NotReady);
    acpi.replies.erase({static_cast<int>(AcpiMethod::Atpx), 1});
    CHECK(p.init(false) == AcpiStatus::NoMethod);
    acpi.set(AcpiMethod::Atpx, 0, B().u16(2).u32(atpx::kFnPowerControl).sized());
    CHECK(p.init(false) == AcpiStatus::Ok && p.flags() == 0 && p.version() == 2 && p.functions() == atpx::kFnPowerControl);
  }
  {
    // Lists.
    Acpi acpi;
    acpi.set(AcpiMethod::Atpx, 0, B().u16(1).u32(atpx::kFnConnectorsMapping | atpx::kFnDetectionPorts).sized());
    AmdRadeonAtpx p(acpi, time);
    CHECK(p.init(false) == AcpiStatus::Ok);
    acpi.set(AcpiMethod::Atpx, 8, B().u16(2).u16(5).u8(atpx::kMapOutput | atpx::kMapHpd).u8(3).u8(1).u16(0x0110)
                                       .u8(atpx::kMapI2cByAdapter).u8(7).u8(0).u16(0x0200).b);
    AtpxConnector conns[2];
    uint32_t count = 0;
    CHECK(p.connectors(ArrayView<AtpxConnector>(conns, 2), &count) == AcpiStatus::Ok && count == 2);
    CHECK(conns[0].flags == 3 && conns[0].display_bit == 3 && conns[0].adapter == 1 && conns[0].acpi_id == 0x110);
    CHECK(conns[1].flags == 4 && conns[1].display_bit == 7 && conns[1].acpi_id == 0x200);
    acpi.set(AcpiMethod::Atpx, 9, B().u16(2).u16(3).u8(3).u8(6).u8(8).u8(7).u8(0).u8(1).b);
    AtpxDetectionPort ports[1];
    CHECK(p.detection_ports(ArrayView<AtpxDetectionPort>(ports, 1), &count) == AcpiStatus::Ok && count == 2);
    CHECK(ports[0].display_bit == 3 && ports[0].hpd == 6 && ports[0].ddc == 8);
    acpi.set(AcpiMethod::Atpx, 9, B().u16(1).u16(3).u8(3).u8(7).u8(0).b);
    CHECK(p.detection_ports(ArrayView<AtpxDetectionPort>(ports, 1), &count) == AcpiStatus::Malformed);   // HPD 7
    acpi.set(AcpiMethod::Atpx, 9, B().u16(1).u16(3).u8(3).u8(0).u8(9).b);
    CHECK(p.detection_ports(ArrayView<AtpxDetectionPort>(ports, 1), &count) == AcpiStatus::Malformed);   // DDC 9
    CHECK(p.display_mux(PxGpu::Discrete) == AcpiStatus::Unsupported);
  }
}

void atrm_reads() {
  DmaArena arena(4ull << 20);
  {
    // A 10000-byte ROM: three calls (4096, 4096, 1808).
    Acpi acpi;
    acpi.rom.resize(10000);
    for (uint32_t i = 0; i < acpi.rom.size(); ++i) acpi.rom[i] = static_cast<uint8_t>(i * 13);
    acpi.rom[0] = 0x55, acpi.rom[1] = 0xaa;
    ByteBuffer out(arena);
    CHECK(atrm_read(acpi, out) && out.size() == 10000 && memcmp(out.view().data(), acpi.rom.data(), 10000) == 0);
    CHECK(acpi.calls.size() == 3 && acpi.calls[2].in == (B().u32(8192).u32(4096).b));
  }
  {
    // 256 KiB exactly: 64 calls, no 65th. Larger ROM: still 256 KiB.
    Acpi acpi;
    acpi.rom.assign(300 * 1024, 0x11);
    acpi.rom[0] = 0x55, acpi.rom[1] = 0xaa;
    ByteBuffer out(arena);
    CHECK(atrm_read(acpi, out) && out.size() == 256 * 1024 && acpi.calls.size() == 64);
  }
  {
    // A failing call after some pieces: what was read; at the start, or without the signature: nothing.
    Acpi acpi;
    acpi.rom.assign(20000, 0);
    acpi.rom[0] = 0x55, acpi.rom[1] = 0xaa;
    acpi.rom_fail_at = 8192;
    ByteBuffer out(arena);
    CHECK(atrm_read(acpi, out) && out.size() == 8192);
    acpi.rom_fail_at = 0;
    CHECK(!atrm_read(acpi, out) && out.size() == 0);
    acpi.rom_fail_at = ~0u;
    acpi.rom[1] = 0xab;
    CHECK(!atrm_read(acpi, out) && out.size() == 0);
    acpi.rom.assign(1, 0x55);
    CHECK(!atrm_read(acpi, out));
  }
  {
    struct Failing final : allocators::IAllocator {
      void* allocate(uint64_t) override { return nullptr; }
      void* allocate_aligned(uint64_t, uint64_t) override { return nullptr; }
      void deallocate(void*) override {}
    } failing;
    Acpi acpi;
    acpi.rom.assign(4096, 0x55);
    ByteBuffer out(failing);
    CHECK(!atrm_read(acpi, out) && acpi.calls.empty());
  }
}

// Every prefix and single-bit flip of each output: never a read past the bytes (ASan), and a prefix shorter than a required field is
// refused.
void truncation_and_flips() {
  FakeDriverTime time;
  const Bytes requests = B().u32(0x81).u8(1).u8(2).u8(3).u8(4).u8(5).u8(1).u8(200).sized();
  const Bytes devices = B().u16(2).u16(8).u32(1).u16(2).u16(3).u32(4).u16(5).u16(6).b;
  const Bytes ports = B().u16(2).u16(3).u8(3).u8(6).u8(8).u8(7).u8(0).u8(1).b;
  for (uint64_t length = 0; length <= requests.size(); ++length) {
    Acpi acpi;
    AmdRadeonAtif a = ready_atif(acpi, 0x1fffff);
    Bytes reply(requests.begin(), requests.begin() + length);
    acpi.set(AcpiMethod::Atif, 2, reply);
    AtifBiosRequests r;
    const AcpiStatus status = a.bios_requests(&r);
    CHECK((length >= 6) == (status == AcpiStatus::Ok));
    acpi.set(AcpiMethod::Atif, 0x0f, Bytes(devices.begin(), devices.begin() + (length < devices.size() ? length : devices.size())));
    AtifGraphicsDevice d[2];
    uint32_t count = 0;
    (void)a.graphics_device_types(ArrayView<AtifGraphicsDevice>(d, 2), &count);
  }
  for (uint64_t byte = 0; byte < devices.size(); ++byte) {
    for (uint32_t bit = 0; bit < 8; ++bit) {
      Acpi acpi;
      AmdRadeonAtif a = ready_atif(acpi, 0x1fffff);
      Bytes reply = devices;
      reply[byte] ^= static_cast<uint8_t>(1u << bit);
      acpi.set(AcpiMethod::Atif, 0x0f, reply);
      AtifGraphicsDevice d[2];
      uint32_t count = 0;
      const AcpiStatus status = a.graphics_device_types(ArrayView<AtifGraphicsDevice>(d, 2), &count);
      if (byte < 4 && status == AcpiStatus::Ok) CHECK(uint64_t{count} * (reply[2] | reply[3] << 8) <= reply.size() - 4);
      Bytes flipped_requests = requests;
      flipped_requests[byte % requests.size()] ^= static_cast<uint8_t>(1u << bit);
      acpi.set(AcpiMethod::Atif, 2, flipped_requests);
      AtifBiosRequests r;
      (void)a.bios_requests(&r);
      Acpi px;
      px.set(AcpiMethod::Atpx, 0, B().u16(1).u32(atpx::kFnDetectionPorts).sized());
      AmdRadeonAtpx p(px, time);
      CHECK(p.init(false) == AcpiStatus::Ok);
      Bytes port_reply = ports;
      port_reply[byte % ports.size()] ^= static_cast<uint8_t>(1u << bit);
      px.set(AcpiMethod::Atpx, 9, port_reply);
      AtpxDetectionPort out[4];
      (void)p.detection_ports(ArrayView<AtpxDetectionPort>(out, 4), &count);
    }
  }
  CHECK(acpi_status_name(AcpiStatus::Refused)[0] != '?');
}

}  // namespace

int main() {
  atif_init();
  atif_functions();
  atif_event();
  atcs_methods();
  atpx_methods();
  atrm_reads();
  truncation_and_flips();
  if (g_failed != 0) {
    printf("AmdRadeonAcpiTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdRadeonAcpiTest: all passed\n");
  return 0;
}
