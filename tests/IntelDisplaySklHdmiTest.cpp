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

// HDMI (12.5.6) and LSPCON (12.5.7): SCDC over a DDC model, the HDMI enable order on Skylake (entry 9, WA #1143) and Tiger Lake
// (combo levels, scrambling above 340 MHz), the failures undone (buffer stays idle, no SCDC, the sink never scrambles), the disable
// with the 100 ms quirk; the LSPCON probe (ID retries, mode wait and switch, MCA/Parade/unknown OUI), resume with hot-plug, HDR, and
// the AVI writes of both vendors with their read-back and time-outs.
#include <stdint.h>
#include <stdio.h>
#include <map>
#include <string>
#include <vector>
#include "FakeDriverTime.hpp"
#include "FakeIntelDisplaySklDpSink.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklHdmi.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklLspcon.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklPhyRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklRegisters.hpp"
#include "RegisterModel.hpp"

using namespace hardware::intel_display_skl;
using drivertest::FakeDriverTime;
using drivertest::FakeIntelDisplaySklDpSink;
using drivertest::RegisterModel;
using hardware::II2cBus;

static int g_failed = 0;
#define CHECK(...)                                                        \
  do {                                                                    \
    if (!(__VA_ARGS__)) {                                                 \
      printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__);             \
      __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED);                 \
    }                                                                     \
  } while (0)

namespace {

constexpr uint32_t kEnable = 1u << 31, kIdle = 1u << 7;

DisplayInfo info_for(uint16_t id, uint8_t version) {
  DisplayInfo info;
  const bool ok = base_capabilities(identify_pci(id), version, 0, Stepping{}, &info);
  CHECK(ok);
  return info;
}

// I2C devices with a one-byte index: a write sets the index (then stores), a read returns from it.
struct Bus final : II2cBus {
  std::map<uint8_t, std::vector<uint8_t>> devices;
  std::map<uint8_t, uint8_t> index;
  uint32_t fail_left = 0;
  bool scrambling_follows = true;
  std::vector<std::pair<uint8_t, uint8_t>> writes;   // (address, offset) of every data write
  std::function<void(uint8_t, uint8_t, uint8_t)> on_write;   // (address, offset, value)
  bool transfer(ArrayView<Message> messages) override {
    if (fail_left > 0) {
      --fail_left;
      return false;
    }
    for (Message& m : messages) {
      auto found = devices.find(m.address);
      if (found == devices.end()) return false;
      std::vector<uint8_t>& mem = found->second;
      uint8_t& at = index[m.address];
      if (m.read) {
        for (uint32_t i = 0; i < m.data.size(); ++i) m.data[i] = mem[(at + i) & 0xFFu];
        at = uint8_t(at + m.data.size());
      } else {
        at = m.data[0];
        for (uint32_t i = 1; i < m.data.size(); ++i) {
          mem[at] = m.data[i];
          writes.push_back({m.address, at});
          if (on_write) on_write(m.address, at, m.data[i]);
          at = uint8_t(at + 1);
        }
      }
    }
    return true;
  }
  void add(uint8_t address) { devices[address] = std::vector<uint8_t>(256, 0); }
};

struct Hooks final : IDdiHooks {
  std::vector<std::string> calls;
  std::string fail;
  bool step(const char* name) {
    calls.push_back(name);
    return fail != name;
  }
  bool panel_power(bool on) override { return step(on ? "panel+" : "panel-"); }
  bool route_clock(bool on) override { return step(on ? "clock+" : "clock-"); }
  bool io_power(bool on) override { return step(on ? "io+" : "io-"); }
  bool trans_clock(bool on) override { return step(on ? "tclk+" : "tclk-"); }
  bool lane_power_up() override { return step("lanes"); }
  bool mso_configure() override { return step("mso"); }
  bool sink_setup() override { return step("sink"); }
  bool alpm_configure() override { return step("alpm"); }
  bool sdp_lines() override { return step("sdp"); }
  bool dsc_pps() override { return step("pps"); }
  bool transcoder_enable(uint32_t) override { return step("trans+"); }
  void transcoder_disable() override { (void)step("trans-"); }
  bool vrr(bool on) override { return step(on ? "vrr+" : "vrr-"); }
  bool stream_extras(bool on) override { return step(on ? "extras+" : "extras-"); }
  size_t index(const char* name) const {
    for (size_t i = 0; i < calls.size(); ++i)
      if (calls[i] == name) return i;
    return 999;
  }
};

struct Machine {
  RegisterModel r{"display", 0x200000};
  FakeDriverTime time;
  bool buffer_stuck = false;
  void ddi(uint8_t port) {
    const uint32_t offset = reg::DdiBufCtl(port);
    r.define(offset).reset_value(kIdle).on_write([=, this](uint64_t v) {
      const bool idle = !(v & kEnable) || buffer_stuck;
      r.poke(offset, (v & ~uint64_t(kIdle)) | (idle ? kIdle : 0u));
    });
  }
};

void test_scdc() {
  Bus bus;
  bus.add(0x54);
  IntelDisplaySklScdc scdc(bus);
  bus.devices[0x54][0x20] = 0x80;   // a reserved bit stays
  CHECK(scdc.set_tmds(true, true) && bus.devices[0x54][0x20] == 0x83);
  CHECK(scdc.set_tmds(false, false) && bus.devices[0x54][0x20] == 0x80);
  bool live = true;
  CHECK(scdc.scrambling_live(&live) && !live);
  bus.fail_left = 1;
  CHECK(!scdc.scrambling_live(&live));
  CHECK(hdmi_needs_scrambling(594000) && !hdmi_needs_scrambling(340000));
}

void test_hdmi_skylake() {
  Machine m;
  m.ddi(kPortB);
  const DisplayInfo skl = info_for(0x1916, 9);
  IntelDisplaySklDdi ddi(m.r, m.time, skl, nullptr);
  IntelDisplaySklSignalLevels levels(m.r, skl, nullptr);
  IntelDisplaySklHdmi hdmi(ddi, levels, m.time, skl);
  HdmiPortConfig c;
  c.port = kPortB, c.transcoder = kTranscoderA, c.port_clock = 148500, c.level = 8;
  const BufTransView table = buf_trans_view(BufTransTable::SklTransHdmi);
  Hooks hooks;
  CHECK(hdmi.enable(c, table, hooks, nullptr, nullptr) == HdmiStatus::Ok);
  // Pre-enable, then the transcoder, then the buffer: entry 9, WA #1143 (transcoder A's CHICKEN_TRANS for port B), buffer enable.
  CHECK(hooks.index("clock+") < hooks.index("io+") && hooks.index("tclk+") < hooks.index("extras+") && hooks.index("extras+") < hooks.index("trans+"));
  CHECK(m.r.peek(reg::DdiBufTransLo(kPortB, 9)) == table.entry(8)->v[0]);
  CHECK(m.r.writes_to(0x420C0).size() == 2 && (m.r.peek(reg::DdiBufCtl(kPortB)) & kEnable) && !(m.r.peek(reg::DdiBufCtl(kPortB)) & kIdle));
  const uint32_t func = uint32_t(m.r.peek(0x60400));
  CHECK((func & kEnable) && ((func >> 28) & 7) == kPortB && ((func >> 24) & 7) == 0 && !(func & 1u));
  // Disable with the quirk delay.
  c.sink_needs_delay = true;
  const uint64_t before = m.time.total_delay_us();
  hooks.calls.clear();
  hdmi.disable(c, hooks, nullptr);
  CHECK(m.time.total_delay_us() - before >= IntelDisplaySklHdmi::kQuirkDelayUs && m.r.peek(0x60400) == 0);
  CHECK(hooks.index("trans-") < hooks.index("tclk-") && hooks.index("io-") < hooks.index("clock-") && !(m.r.peek(reg::DdiBufCtl(kPortB)) & kEnable));
  // 594 MHz without SCDC, FRL lanes below 14, a DVI sink is not scrambled.
  c.port_clock = 594000;
  CHECK(hdmi.enable(c, table, hooks, nullptr, nullptr) == HdmiStatus::NoScdc);
  c.port_clock = 148500, c.lanes = 4;
  CHECK(hdmi.enable(c, table, hooks, nullptr, nullptr) == HdmiStatus::BadConfig);
  c.lanes = 3, c.output = DdiOutput::Dp;
  CHECK(hdmi.enable(c, table, hooks, nullptr, nullptr) == HdmiStatus::BadConfig);
  c.output = DdiOutput::Hdmi;
  hooks.fail = "trans+";
  hooks.calls.clear();
  CHECK(hdmi.enable(c, table, hooks, nullptr, nullptr) == HdmiStatus::Transcoder && hooks.index("tclk-") != 999);
  CHECK(hdmi_status_name(HdmiStatus::ScramblingNotLive)[0] != '?');
}

void test_hdmi_scrambling() {
  Machine m;
  m.ddi(kPortA);
  const DisplayInfo tgl = info_for(0x9A49, 12);
  IntelDisplaySklDdi ddi(m.r, m.time, tgl, nullptr);
  IntelDisplaySklSignalLevels levels(m.r, tgl, nullptr);
  IntelDisplaySklHdmi hdmi(ddi, levels, m.time, tgl);
  Bus bus;
  bus.add(0x54);
  bus.on_write = [&](uint8_t address, uint8_t offset, uint8_t value) {
    if (address == 0x54 && offset == 0x20 && bus.scrambling_follows) bus.devices[0x54][0x21] = value & 1u;
  };
  IntelDisplaySklScdc scdc(bus);
  HdmiPortConfig c;
  c.port = kPortA, c.transcoder = kTranscoderB, c.port_clock = 594000, c.sink_scrambling = true, c.level = 5, c.bpc = 10;
  const BufTransView table = buf_trans_view(BufTransTable::IclComboPhyTransHdmi);
  Hooks hooks;
  CHECK(hdmi.enable(c, table, hooks, &scdc, nullptr) == HdmiStatus::Ok);
  CHECK(bus.devices[0x54][0x20] == 0x03);
  const uint32_t func = uint32_t(m.r.peek(0x61400));
  CHECK((func & 1u) && (func & (1u << 4)) && ((func >> 27) & 0xF) == kPortA + 1u && ((func >> 20) & 3) == 1);
  CHECK(hooks.index("lanes") != 999 && hooks.index("trans+") < hooks.index("lanes"));
  // Combo levels: every lane at HDMI level 5.
  const uint32_t swing = table.entry(5)->v[0];
  CHECK(((m.r.peek(phy::IclPortTxDw2Ln(3, port_to_phy(tgl, kPortA))) >> 11) & 7u) == (swing & 7u));
  hdmi.disable(c, hooks, &scdc);
  CHECK(bus.devices[0x54][0x20] == 0x00);
  // The sink never scrambles: enabled, but the status says so.
  bus.scrambling_follows = false;
  bus.devices[0x54][0x21] = 0;
  CHECK(hdmi.enable(c, table, hooks, &scdc, nullptr) == HdmiStatus::ScramblingNotLive && (m.r.peek(reg::DdiBufCtl(kPortA)) & kEnable));
  hdmi.disable(c, hooks, &scdc);
  // SCDC refuses the write.
  bus.fail_left = 1;
  hooks.calls.clear();
  CHECK(hdmi.enable(c, table, hooks, &scdc, nullptr) == HdmiStatus::Scdc && hooks.index("trans-") != 999);
  // The buffer stays idle (10 ms): everything done is undone.
  bus.scrambling_follows = true;
  m.buffer_stuck = true;
  hooks.calls.clear();
  CHECK(hdmi.enable(c, table, hooks, &scdc, nullptr) == HdmiStatus::Buffer);
  CHECK(hooks.index("trans-") != 999 && hooks.index("extras-") != 999 && hooks.index("clock-") != 999 && m.r.peek(0x61400) == 0);
  CHECK(bus.devices[0x54][0x20] == 0x00);
}

// ------------------------------------------------------------------ LSPCON

struct Live final : IHotplugLive {
  uint32_t after = 0, calls = 0;
  bool live() override { return ++calls > after; }
};

struct Lspcon {
  FakeIntelDisplaySklDpSink sink;
  Bus i2c;
  FakeDriverTime time;
  uint32_t mode_reads_until_pcon = 0;
  Lspcon(uint32_t oui, uint8_t adaptor = 0xA8) {
    sink.dp14();
    sink.dpcd[0x500] = uint8_t(oui >> 16), sink.dpcd[0x501] = uint8_t(oui >> 8), sink.dpcd[0x502] = uint8_t(oui);
    i2c.add(0x40);
    const char id[] = "DP-HDMI ADAPTOR\x04";
    for (uint32_t i = 0; i < 16; ++i) i2c.devices[0x40][i] = uint8_t(id[i]);
    i2c.devices[0x40][0x10] = adaptor;
    // The mode-change register takes effect on the current mode.
    i2c.on_write = [this](uint8_t address, uint8_t offset, uint8_t value) {
      if (address == 0x40 && offset == 0x40) i2c.devices[0x40][0x41] = value & 1u;
    };
  }
};

void test_lspcon() {
  CHECK(lspcon_status_name(LspconStatus::HotplugTimeout)[0] != '?');
  const uint8_t id[16] = {'D', 'P', '-', 'H', 'D', 'M', 'I', ' ', 'A', 'D', 'A', 'P', 'T', 'O', 'R', 0x04};
  CHECK(dual_mode_type(ConstByteView(id, 16), 0xA8) == DualModeType::Lspcon && dual_mode_type(ConstByteView(id, 16), 0xA0) == DualModeType::Type2);
  CHECK(dual_mode_type(ConstByteView(id, 16), 0x00) == DualModeType::Type1 && dual_mode_type(ConstByteView(id, 15), 0xA8) == DualModeType::None);
  // MCA: probed in LS mode, switched to PCON.
  {
    Lspcon l(0x0060AD);
    IntelDisplaySklLspcon lspcon(l.sink, l.i2c, l.time);
    CHECK(lspcon.probe() == LspconStatus::Ok && lspcon.vendor() == LspconVendor::Mca && l.i2c.devices[0x40][0x41] == 1);
    l.sink.dpcd[0x70003] = 1;
    bool hdr = false;
    CHECK(lspcon.hdr_capable(&hdr) == LspconStatus::Ok && hdr);
    const uint8_t frame[17] = {0x82, 0x02, 0x0D, 0x12, 0x40};
    l.sink.dpcd[0x5DF] = 0x02;
    CHECK(lspcon.write_avi(ConstByteView(frame, 17)) == LspconStatus::Ok);
    CHECK(l.sink.dpcd[0x5C0] == 0x82 && l.sink.dpcd[0x5C4] == 0x40 && l.sink.dpcd[0x5DF] == 0x01);
    bool on = false;
    CHECK(lspcon.avi_enabled(&on) == LspconStatus::Ok && on);
    // A write NAKed twice is retried (50 ms apart).
    l.sink.nak_address = 0x5C3, l.sink.nak_writes_left = 2;
    const uint64_t before = l.time.total_delay_us();
    CHECK(lspcon.write_avi(ConstByteView(frame, 17)) == LspconStatus::Ok && l.time.total_delay_us() - before == 100000);
    l.sink.nak_address = 0x5C3, l.sink.nak_writes_left = 5;
    CHECK(lspcon.write_avi(ConstByteView(frame, 17)) == LspconStatus::AuxError);
    const uint8_t big[32] = {};
    CHECK(lspcon.write_avi(ConstByteView(big, 32)) == LspconStatus::InfoframeLength);
    // Resume: hot-plug after a few polls; the chip came back in LS mode.
    l.i2c.devices[0x40][0x41] = 0;
    Live live;
    live.after = 3;
    CHECK(lspcon.resume(live) == LspconStatus::Ok && l.i2c.devices[0x40][0x41] == 1 && live.calls == 4);
    live.after = 1000, live.calls = 0;
    CHECK(lspcon.resume(live) == LspconStatus::HotplugTimeout);
  }
  // Parade: four 8-byte blocks with the busy bit.
  {
    Lspcon l(0x001CF8);
    l.i2c.devices[0x40][0x41] = 1;
    l.sink.busy_clears = 0x51E;
    IntelDisplaySklLspcon lspcon(l.sink, l.i2c, l.time);
    CHECK(lspcon.probe() == LspconStatus::Ok && lspcon.vendor() == LspconVendor::Parade);
    // Already in PCON mode: no mode-change write.
    bool changed = false;
    for (const auto& w : l.i2c.writes) changed |= w.second == 0x40;
    CHECK(!changed);
    const uint8_t frame[17] = {0x82, 0x02, 0x0D, 0x12, 0x40, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12};
    CHECK(lspcon.write_avi(ConstByteView(frame, 17)) == LspconStatus::Ok);
    CHECK(l.sink.writes_to(0x51E) == (std::vector<uint8_t>{0x80, 0x81, 0x82, 0x83}));
    CHECK(l.sink.writes_to(0x516).size() == 4 && l.sink.writes_to(0x516)[0] == 1 && l.sink.writes_to(0x517)[0] == 0x82);
    bool on = false;
    CHECK(lspcon.avi_enabled(&on) == LspconStatus::Ok && on);   // the last kick left bit 7 set
    // The firmware never clears busy.
    l.sink.busy_clears = 0xFFFFFFFF;
    l.sink.dpcd[0x51E] = 0x80;
    CHECK(lspcon.write_avi(ConstByteView(frame, 17)) == LspconStatus::InfoframeTimeout);
    l.sink.dpcd[0x511] = 0;
    bool hdr = true;
    CHECK(lspcon.hdr_capable(&hdr) == LspconStatus::Ok && !hdr);
  }
  // An unknown OUI, a plain type-2 adaptor, a dead bus, a chip that never changes mode.
  {
    Lspcon l(0x123456);
    IntelDisplaySklLspcon lspcon(l.sink, l.i2c, l.time);
    CHECK(lspcon.probe() == LspconStatus::UnknownVendor && !lspcon.probed());
    bool hdr = false;
    CHECK(lspcon.hdr_capable(&hdr) == LspconStatus::NotProbed && lspcon.write_avi(ConstByteView()) == LspconStatus::NotProbed);
  }
  {
    Lspcon l(0x0060AD, 0xA0);
    IntelDisplaySklLspcon lspcon(l.sink, l.i2c, l.time);
    CHECK(lspcon.probe() == LspconStatus::NotLspcon && l.time.total_delay_us() == 5 * IntelDisplaySklLspcon::kIdRetryUs);
  }
  {
    Lspcon l(0x0060AD);
    l.i2c.fail_left = 1000;
    IntelDisplaySklLspcon lspcon(l.sink, l.i2c, l.time);
    CHECK(lspcon.probe() == LspconStatus::I2cError);
  }
  {
    Lspcon l(0x0060AD);
    l.i2c.on_write = nullptr;
    IntelDisplaySklLspcon lspcon(l.sink, l.i2c, l.time);
    CHECK(lspcon.probe() == LspconStatus::ModeTimeout);
  }
}

}  // namespace

int main() {
  test_scdc();
  test_hdmi_skylake();
  test_hdmi_scrambling();
  test_lspcon();
  if (g_failed != 0) {
    printf("IntelDisplaySklHdmiTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelDisplaySklHdmiTest: all passed\n");
  return 0;
}
