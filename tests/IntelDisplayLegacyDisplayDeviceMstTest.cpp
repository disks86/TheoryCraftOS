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

// DisplayPort MST streams as connectors of the display device (DisplayLegacy.md section 12.24 with 12.4, 12.8 and 12.18) on Haswell, with
// the hub model of tests/FakeIntelDisplayLegacyMstBranch.hpp behind AUX B: the probe at detection (MSTM_CAP, MST mode, LINK_ADDRESS),
// one connector per branch output port ("DP-1-1" ...), the port's own connector disconnected, each monitor's EDID over REMOTE_I2C_READ
// (a port with a monitor but no EDID gets the DMT modes, an unplugged port and a port without a peer are disconnected), the first
// monitor lit as one stream (DP_TP_CTL in MST mode, TRANS_DDI_FUNC_CTL mode 3 with the VC payload, the sink's payload table and
// ALLOCATE_PAYLOAD), two monitors of the hub side by side through apply_layout, a monitor pulled out seen by polling (LINK_ADDRESS
// again while the streams run), back to one stream, a short pulse with the link lost that takes the port's streams down and up again;
// and the failures: a hub that refuses ALLOCATE_PAYLOAD for the second stream (the layout rolls back to the first stream alone), the
// hub unplugged while dark (its streams disconnected at the next poll), a sink without MSTM_CAP (driven as SST on the port's own
// connector).
//
// Register model on top of FakeIntelDisplayLegacyMachine.hpp (as in IntelDisplayLegacyMstTest): DP_TP_STATUS(B) reports IDLE_DONE, and
// ACT sent (write 1 to clear) when a TRANS_DDI_FUNC_CTL write changes DP_VC_PAYLOAD_ALLOC or DP_TP_CTL force-ACT is set, the hub then
// handling the ACT; DEIIR, SDEIIR and the PCH hotplug status are write-one-to-clear for the short-pulse case.
#include <stdint.h>
#include <stdio.h>
#include <memory>
#include <string>
#include "FakeIntelDisplayLegacyMachine.hpp"
#include "FakeIntelDisplayLegacyMstBranch.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyDisplayDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyRegisters.hpp"

using namespace hardware;
using namespace hardware::intel_display_legacy;
using namespace intel_display_legacy_test;

static int g_failed = 0;
#define CHECK(...)                                                     \
  do {                                                                 \
    if (!(__VA_ARGS__)) {                                              \
      printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__);          \
      __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED);              \
    }                                                                  \
  } while (0)

namespace {

intel_display_legacy::DisplayMode xga() {
  intel_display_legacy::DisplayMode m;
  m.clock_khz = 65000;
  m.hdisplay = 1024;
  m.hsync_start = 1048;
  m.hsync_end = 1184;
  m.htotal = 1344;
  m.vdisplay = 768;
  m.vsync_start = 771;
  m.vsync_end = 777;
  m.vtotal = 806;
  return m;
}

intel_display_legacy::DisplayMode hd() {
  intel_display_legacy::DisplayMode m;
  m.clock_khz = 148500;
  m.hdisplay = 1920;
  m.hsync_start = 2008;
  m.hsync_end = 2052;
  m.htotal = 2200;
  m.vdisplay = 1080;
  m.vsync_start = 1084;
  m.vsync_end = 1089;
  m.vtotal = 1125;
  m.hsync_positive = m.vsync_positive = true;
  return m;
}

int32_t connector_named(IntelDisplayLegacyDisplayDevice& d, const char* name) {
  for (uint32_t i = 0; i < d.connector_count(); ++i) {
    ConnectorInfo info;
    if (!d.connector_info(i, &info)) continue;
    if (std::string(info.name) == name) return static_cast<int32_t>(i);
  }
  return -1;
}

void dump(const char* what, IntelDisplayLegacyDisplayDevice& d) {
  printf("%s: %s engine %s mode set %s plan %s\n", what, legacy_display_error_name(d.last_error()), display_status_name(d.engine_status()),
         display_status_name(d.mode_set_status()), pipe_plan_check_name(d.plan_check()));
  for (uint32_t i = 0; i < d.connector_count(); ++i) {
    ConnectorInfo info;
    if (d.connector_info(i, &info)) printf("  connector %s connected %d preferred %ux%u\n", info.name, info.connected, info.preferred_width, info.preferred_height);
  }
}

// The machine with the hub behind AUX B (DDI B), and the ACT model of DP_TP_STATUS(B).
// A port without a sink: every native AUX access is refused.
class NoSink final : public IDpcdAux {
 public:
  bool dpcd_read(uint32_t, ByteView) override { return false; }
  bool dpcd_write(uint32_t, ConstByteView) override { return false; }
};

struct MstMachine {
  FakeDisplayMachine m{Platform::Haswell, Pch::LynxPointH};
  FakeMstBranch hub;
  NoSink nothing;
  FakeAuxSink* aux_b = nullptr;
  uint32_t status = reg::kDpTpStatusIdleDone;
  bool alloc[3] = {};

  explicit MstMachine(bool mst = true) {
    hub.not_mst = !mst;
    m.strap_ddi(true, false, false, false);
    FakeAuxSink& aux = m.attach_dp(1, 4, machine_edid(hd(), false));
    aux.set_forward(&hub);
    aux_b = &aux;
    hub.edids[1] = machine_edid(hd(), false);
    hub.edids[2] = machine_edid(xga(), false);
    // Port 8 has a monitor that gives no EDID; port 3 has no peer.
    Rig& rig = m.rig;
    rig.mmio.define(0x64144).on_read([this](uint64_t) -> uint64_t { return status; }).on_write([this](uint64_t v) {
      status &= ~(static_cast<uint32_t>(v) & reg::kDpTpStatusActSent);
    });
    rig.mmio.define(0x64140).on_write([this](uint64_t v) {
      if (v & reg::kDpTpCtlForceAct) act();
    });
    for (uint8_t t = 0; t < 3; ++t) {
      rig.mmio.define(0x60400u + 0x1000u * t).on_write([this, t](uint64_t v) {
        const bool on = (v & reg::kTransDdiDpVcPayloadAlloc) != 0;
        if (on != alloc[t]) act();
        alloc[t] = on;
      });
    }
    m.host.memory.resize(2944u * 4u * 1080u);
  }
  void act() {
    status |= reg::kDpTpStatusActSent;
    hub.act();
  }
  void unplug() { aux_b->set_forward(&nothing); }
};

bool lit(FakeDisplayMachine& m, uint8_t transcoder) { return (m.transconf(transcoder) & reg::kTransconfEnable) != 0; }

}  // namespace

static void test_streams() {
  MstMachine h;
  auto device = std::make_unique<IntelDisplayLegacyDisplayDevice>(h.m.config());
  const bool ok = device->initialize();
  if (!ok) dump("mst", *device);
  CHECK(ok);
  const int32_t port = connector_named(*device, "DP-1");
  const int32_t s1 = connector_named(*device, "DP-1-1"), s2 = connector_named(*device, "DP-1-2");
  const int32_t s3 = connector_named(*device, "DP-1-3"), s8 = connector_named(*device, "DP-1-8");
  CHECK(port >= 0 && s1 >= 0 && s2 >= 0 && s3 >= 0 && s8 >= 0);
  if (port < 0 || s1 < 0 || s2 < 0 || s3 < 0 || s8 < 0) {
    dump("mst connectors", *device);
    return;
  }
  // The hub in MST mode, its ports listed; the port's own connector shows nothing.
  CHECK((h.hub.mstm_ctrl() & mst::kMstEnable) != 0);
  CHECK(!device->connected(static_cast<uint32_t>(port)));
  CHECK(device->connected(static_cast<uint32_t>(s1)) && device->connected(static_cast<uint32_t>(s2)));
  CHECK(!device->connected(static_cast<uint32_t>(s3)));
  CHECK(device->connected(static_cast<uint32_t>(s8)) && device->mode_available(static_cast<uint32_t>(s8), 1024, 768));   // DMT modes
  ConnectorInfo info;
  CHECK(device->connector_info(static_cast<uint32_t>(s2), &info) && info.type == ConnectorType::DisplayPort && info.preferred_width == 1024);
  // The EDIDs came over REMOTE_I2C_READ through the hub's ports.
  uint8_t edid[256] = {};
  CHECK(device->read_edid(static_cast<uint32_t>(s1), ByteView(edid, sizeof edid)) == 128 && edid[54] == (148500 / 10 & 0xFF));
  CHECK(device->read_edid(static_cast<uint32_t>(s8), ByteView(edid, sizeof edid)) == 0);
  bool i2c_port1 = false;
  for (const std::string& l : h.hub.log) i2c_port1 |= l == "i2c 1 0 0 128";
  CHECK(i2c_port1);

  // The first connected monitor is lit as one stream on pipe A.
  CHECK(device->primary_connector() == static_cast<uint32_t>(s1) && device->width() == 1920);
  CHECK(lit(h.m, 0) && !lit(h.m, 1));
  CHECK((h.m.rig.mmio.peek(0x64140) & reg::kDpTpCtlModeMask) == reg::kDpTpCtlModeMst);
  const uint32_t func = static_cast<uint32_t>(h.m.rig.mmio.peek(0x60400));
  CHECK((func & reg::kTransDdiModeSelectMask.mask()) == reg::kTransDdiModeSelectDpMst && (func & reg::kTransDdiDpVcPayloadAlloc) != 0);
  CHECK(h.hub.table().size() == 1 && h.hub.allocations().size() == 1 && h.hub.bad_entries().empty());

  // Two monitors of the hub side by side: a second stream on pipe B, behind the first in the payload table.
  const ScanoutPlacement layout[2] = {{static_cast<uint32_t>(s1), 0, 0, 1920, 1080}, {static_cast<uint32_t>(s2), 1920, 0, 1024, 768}};
  const bool applied = device->apply_layout(layout, 2, 2944, 1080);
  if (!applied) dump("mst layout", *device);
  CHECK(applied);
  CHECK(lit(h.m, 0) && lit(h.m, 1) && device->displays_lit() == 2);
  CHECK(h.hub.table().size() == 2 && h.hub.allocations().size() == 2 && h.hub.bad_entries().empty());
  const uint32_t func_b = static_cast<uint32_t>(h.m.rig.mmio.peek(0x61400));
  CHECK((func_b & reg::kTransDdiModeSelectMask.mask()) == reg::kTransDdiModeSelectDpMst && (func_b & reg::kTransDdiDpVcPayloadAlloc) != 0);
  CHECK(h.m.rig.mmio.peek(0x711A4) == 1920u);

  // Polling: the monitor of port 8 pulled out (LINK_ADDRESS again with the streams running); the lit ones are not probed.
  for (FakeMstBranch::Port& p : h.hub.ports) {
    if (p.number == 8) p.plugged = false;
  }
  CHECK(device->refresh_connectors());
  CHECK(!device->connected(static_cast<uint32_t>(s8)) && device->connected(static_cast<uint32_t>(s1)));
  CHECK(h.hub.allocations().size() == 2);
  // A LINK_ADDRESS reply that does not check out while the streams run: the lit streams stay connected and lit.
  h.hub.corrupt_reply = true;
  (void)device->refresh_connectors();
  h.hub.corrupt_reply = false;
  CHECK(device->connected(static_cast<uint32_t>(s1)) && device->connected(static_cast<uint32_t>(s2)));
  CHECK(!device->connected(static_cast<uint32_t>(s8)) && lit(h.m, 0) && lit(h.m, 1));
  CHECK(h.hub.allocations().size() == 2);

  // A short pulse with the link lost: the port's two streams go down and come up again on the same pipes.
  Rig& rig = h.m.rig;
  rig.mmio.define(0x44008).write_one_to_clear();
  rig.mmio.define(0xC4008).write_one_to_clear();
  rig.mmio.define(0xC4030).write_one_to_clear(0x00030303u);
  const size_t acts = static_cast<size_t>(h.hub.acts());
  // The lane status reads "no lock" (the link model's status follows only the training pattern while one is set).
  uint8_t lost[3] = {0, 0, 0};
  CHECK(h.hub.link.dpcd_write(0x202, ConstByteView(lost, 3)));
  rig.mmio.poke(0xC4030, rig.mmio.peek(0xC4030) | 0x1u);   // port B short pulse
  rig.mmio.poke(0xC4008, 1u << 21);
  rig.mmio.poke(0x44008, 1u << 28);
  CHECK(device->handle_interrupt());
  (void)device->service();
  CHECK(lit(h.m, 0) && lit(h.m, 1) && device->displays_lit() == 2);
  CHECK(static_cast<size_t>(h.hub.acts()) > acts + 2);   // two streams removed and added again
  CHECK(h.hub.table().size() == 2 && h.hub.allocations().size() == 2 && h.hub.bad_entries().empty());

  // Back to one stream: the second is removed from the hub, the first stays.
  CHECK(device->set_display_mode(static_cast<uint32_t>(s1), 1920, 1080));
  CHECK(lit(h.m, 0) && !lit(h.m, 1) && h.hub.table().size() == 1 && h.hub.allocations().size() == 1);
  CHECK(rig.mmio.violations().empty());
}

static void test_allocate_refused() {
  MstMachine h;
  auto device = std::make_unique<IntelDisplayLegacyDisplayDevice>(h.m.config());
  CHECK(device->initialize());
  const int32_t s1 = connector_named(*device, "DP-1-1"), s2 = connector_named(*device, "DP-1-2");
  CHECK(s1 >= 0 && s2 >= 0);
  if (s1 < 0 || s2 < 0) return;
  h.hub.nak_allocate = true;   // the hub refuses every new payload
  const ScanoutPlacement layout[2] = {{static_cast<uint32_t>(s2), 0, 0, 1024, 768}, {static_cast<uint32_t>(s1), 1024, 0, 1920, 1080}};
  CHECK(!device->apply_layout(layout, 2, 2944, 1080));
  CHECK(device->last_error() == LegacyDisplayError::ModeSet);
  // The failed layout rolled back; the stream lit before cannot be lit again either while the hub refuses (best effort): nothing
  // half-allocated is left in the hub.
  h.hub.nak_allocate = false;
  CHECK(h.hub.bad_entries().empty());
  CHECK(device->set_display_mode(static_cast<uint32_t>(s1), 1920, 1080));
  CHECK(lit(h.m, 0) && h.hub.table().size() == 1 && h.hub.allocations().size() == 1);
}

// The hub goes away while nothing is shown on it: the stream connectors report disconnected at the next poll.
static void test_hub_unplugged() {
  MstMachine h;
  h.m.strap_ddi(true, true, false, false);
  h.m.attach_dp(2, 4, machine_edid(xga(), false));
  auto device = std::make_unique<IntelDisplayLegacyDisplayDevice>(h.m.config());
  CHECK(device->initialize());
  const int32_t s1 = connector_named(*device, "DP-1-1"), other = connector_named(*device, "DP-2");
  CHECK(s1 >= 0 && other >= 0 && device->connected(static_cast<uint32_t>(s1)));
  if (s1 < 0 || other < 0) return;
  CHECK(device->set_display_mode(static_cast<uint32_t>(other), 1024, 768));
  CHECK(h.hub.allocations().empty());
  // Every native AUX access of port B is now refused (no sink).
  h.unplug();
  CHECK(device->refresh_connectors());
  CHECK(!device->connected(static_cast<uint32_t>(s1)) && !device->connected(static_cast<uint32_t>(connector_named(*device, "DP-1"))));
}

static void test_sst_sink() {
  MstMachine h(false);
  auto device = std::make_unique<IntelDisplayLegacyDisplayDevice>(h.m.config());
  const bool ok = device->initialize();
  if (!ok) dump("sst", *device);
  CHECK(ok);
  const int32_t port = connector_named(*device, "DP-1");
  CHECK(port >= 0 && connector_named(*device, "DP-1-1") < 0);
  CHECK(port >= 0 && device->connected(static_cast<uint32_t>(port)) && device->primary_connector() == static_cast<uint32_t>(port));
  CHECK((h.m.rig.mmio.peek(0x64140) & reg::kDpTpCtlModeMask) == reg::kDpTpCtlModeSst);
  CHECK((h.m.rig.mmio.peek(0x60400) & reg::kTransDdiModeSelectMask.mask()) == reg::kTransDdiModeSelectDpSst);
  CHECK(h.hub.mstm_ctrl() == 0);
}

int main() {
  test_streams();
  test_allocate_refused();
  test_hub_unplugged();
  test_sst_sink();
  if (g_failed) {
    printf("IntelDisplayLegacyDisplayDeviceMstTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelDisplayLegacyDisplayDeviceMstTest: all passed\n");
  return 0;
}
