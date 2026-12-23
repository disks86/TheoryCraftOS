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

// Host test of the DPAUX block (Tegra.md 12.12, 15.1): the probe sequence and pad values per SoC, native and I2C-over-AUX transfers against a model
// sink (exact AUXCTL words, little-endian data packing, address-only messages, reply decoding), DEFER and short-read retries through IDpcdAux, NACKs,
// AUXSTAT errors, the 250 ms timeout, refused messages, interrupt-driven and polled completion, hot-plug events, resource failures, suspend and resume.
//
// Run: tests/run_host_tests.sh NvTegraDpauxTest
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <string>
#include "DriverEventLog.hpp"
#include "FakeDriverTime.hpp"
#include "FakeInterruptLines.hpp"
#include "FakeNvTegraDpaux.hpp"
#include "FakePlatformBus.hpp"
#include "FakeResourceControl.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraDpaux.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraUapi.hpp"

using namespace hardware;
using namespace hardware::nv_tegra;
using namespace drivertest;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

namespace E = uapi_err;
using Soc = NvTegraSoc;
using RS = driver::ResourceStatus;
using Kind = driver::PlatformReferenceKind;

constexpr uint32_t kLine = 191;

struct DpauxBoard {
  EventLog log;
  FakeDriverTime time{&log};
  FakeResourceControl resources{log};
  FakeInterruptLines lines{&log};
  FakeNvTegraDpaux model{&log};
  driver::PlatformDevice node;
  NvTegraDpaux aux;
  NvTegraDpaux::Config config;
  bool clock = false, reset_released = false;

  explicit DpauxBoard(Soc soc, bool interrupt = true, bool vdd = true) {
    node = FakePlatformBus::make("dpaux@545c0000", "nvidia,tegra210-dpaux");
    FakePlatformBus::add_range(node, "", 0x545c0000, 0x200);
    FakePlatformBus::add_interrupt(node, "", kLine);
    FakePlatformBus::add_reference(node, Kind::Clock, "dpaux", 1, {181});
    FakePlatformBus::add_reference(node, Kind::Clock, "parent", 1, {182});
    FakePlatformBus::add_reference(node, Kind::Reset, "dpaux", 2, {181});
    if (vdd) FakePlatformBus::add_reference(node, Kind::Supply, "vdd", 3);
    resources.observer = [this](const char* call, const driver::PlatformDevice&, const std::string& name) {
      if (name == "dpaux" && !strcmp(call, "clock_enable")) clock = true;
      if (name == "dpaux" && !strcmp(call, "clock_disable")) clock = false;
      if (name == "dpaux" && !strcmp(call, "reset_release")) reset_released = true;
      if (name == "dpaux" && !strcmp(call, "reset_assert")) reset_released = false;
      model.set_power(clock, reset_released);
    };
    model.on_done = [this] { lines.raise(kLine); };
    config.device = &node;
    config.soc = soc_info(soc);
    config.registers = &model;
    config.resources = &resources;
    config.time = &time;
    config.interrupts = &lines;
    config.interrupt_number = kLine;
    config.has_interrupt = interrupt;
  }
};

void test_pad_values() {
  CHECK(dpaux_drvi(Soc::Tegra124) == 0x18 && dpaux_drvi(Soc::Tegra132) == 0x18 && dpaux_drvi(Soc::Tegra210) == 0x30 && dpaux_drvi(Soc::Tegra186) == 0x30 &&
        dpaux_drvi(Soc::Tegra194) == 0x2c && dpaux_drvi(Soc::Tegra30) == 0 && dpaux_drvi(Soc::Tegra234) == 0);
  // AUX: CMH 2 (bits 13:12), DRVZ 4 (10:8), DRVI (7:2), AUX_INPUT_RCV, mode 0.
  CHECK(dpaux_padctl(Soc::Tegra210, NvTegraDpauxPadMode::Aux) == (2u << 12 | 4u << 8 | 0x30u << 2 | 0x2u));
  CHECK(dpaux_padctl(Soc::Tegra124, NvTegraDpauxPadMode::Aux) == (2u << 12 | 4u << 8 | 0x18u << 2 | 0x2u));
  // I2C: the two I2C receivers, the same drive, mode 1, no AUX_INPUT_RCV.
  CHECK(dpaux_padctl(Soc::Tegra194, NvTegraDpauxPadMode::I2c) == (0xC000u | 2u << 12 | 4u << 8 | 0x2cu << 2 | 0x1u));
}

void test_start_and_native() {
  DpauxBoard b(Soc::Tegra210);
  CHECK(b.aux.initialize(b.config) && !b.aux.initialize(b.config));
  NvTegraAuxMessage early;
  early.size = 1;
  CHECK(b.aux.transfer(early) == E::kEnodev);
  CHECK(b.aux.start() == 0 && b.aux.started() && b.aux.interrupt_driven() && b.aux.start() == E::kEbusy);
  CHECK(b.log.in_order({"clock_enable dpaux@545c0000 parent", "clock_enable dpaux@545c0000 dpaux", "delay 1000", "reset_release dpaux@545c0000 dpaux",
                        "delay 1000", "clock_set_rate dpaux@545c0000 parent 270000000", "supply_enable dpaux@545c0000 vdd", "x 0x49 0xe4c1",
                        "x 0x4d 0x0", "irq attach 191 tegra-dpaux", "x 0x1 0xf", "x 0x5 0xf"}));
  CHECK(b.model.reg(0x049) == dpaux_padctl(Soc::Tegra210, NvTegraDpauxPadMode::I2c) && b.aux.pad_mode() == NvTegraDpauxPadMode::I2c && b.aux.pad_powered());
  CHECK(b.aux.set_pad_mode(NvTegraDpauxPadMode::Aux) == 0 && b.model.reg(0x049) == dpaux_padctl(Soc::Tegra210, NvTegraDpauxPadMode::Aux));
  CHECK(b.aux.power_down_pad() == 0 && (b.model.reg(0x04d) & 1) && !b.aux.pad_powered());
  CHECK(b.aux.set_pad_mode(NvTegraDpauxPadMode::Aux) == 0 && (b.model.reg(0x04d) & 1) == 0);

  // Native read of 16 bytes: AUXCTL = AUX_RD | CMDLEN 15, then TRANSACTREQ.
  for (uint32_t i = 0; i < 32; ++i) b.model.dpcd[0x100 + i] = static_cast<uint8_t>(0xA0 + i);
  NvTegraAuxMessage m;
  m.request = kAuxNativeRead;
  m.address = 0x100;
  m.size = 16;
  b.log.clear();
  CHECK(b.aux.transfer(m) == 16 && m.reply == NvTegraAuxReply::Ack);
  CHECK(b.log.in_order({"x 0x29 0x100", "x 0x2d 0x900f", "x 0x2d 0x1900f", "x 0x31 0xf00"}));
  bool same = true;
  for (uint32_t i = 0; i < 16; ++i) same &= m.buffer[i] == 0xA0 + i;
  CHECK(same);
  CHECK(!b.log.contains("x 0x9 0x0"));   // a read writes no data words
  // Native write of 5 bytes: two data words, little-endian, the second partial.
  NvTegraAuxMessage w;
  w.request = kAuxNativeWrite;
  w.address = 0x600;
  w.size = 5;
  const uint8_t bytes[5] = {0x11, 0x22, 0x33, 0x44, 0x55};
  memcpy(w.buffer, bytes, 5);
  b.log.clear();
  CHECK(b.aux.transfer(w) == 5 && w.reply == NvTegraAuxReply::Ack);
  CHECK(b.log.in_order({"x 0x29 0x600", "x 0x2d 0x8004", "x 0x9 0x44332211", "x 0xd 0x55", "x 0x2d 0x18004"}));
  CHECK(b.model.dpcd[0x600] == 0x11 && b.model.dpcd[0x604] == 0x55);
  // Odd-sized read: the bytes beyond the size are not touched.
  NvTegraAuxMessage r3;
  r3.request = kAuxNativeRead;
  r3.address = 0x101;
  r3.size = 3;
  r3.buffer[3] = 0xEE;
  CHECK(b.aux.transfer(r3) == 3 && r3.buffer[0] == 0xA1 && r3.buffer[2] == 0xA3 && r3.buffer[3] == 0xEE);
  CHECK(b.model.violations.empty());
}

void test_i2c() {
  DpauxBoard b(Soc::Tegra124);
  CHECK(b.aux.initialize(b.config) && b.aux.start() == 0);
  // EDID read the way a DDC helper does it: an address-only MOT write, the offset, then MOT reads, then a stop.
  NvTegraAuxMessage start;
  start.request = kAuxI2cWrite | kAuxI2cMot;
  start.address = 0x50;
  start.size = 0;
  b.log.clear();
  CHECK(b.aux.transfer(start) == 0 && start.reply == NvTegraAuxReply::Ack);
  CHECK(b.log.contains("x 0x2d 0x4100") && b.log.contains("x 0x2d 0x14100"));
  NvTegraAuxMessage offset;
  offset.request = kAuxI2cWrite | kAuxI2cMot;
  offset.address = 0x50;
  offset.size = 1;
  offset.buffer[0] = 0x80;
  CHECK(b.aux.transfer(offset) == 1 && b.model.edid_offset == 0x80);
  NvTegraAuxMessage read;
  read.request = kAuxI2cRead | kAuxI2cMot;
  read.address = 0x50;
  read.size = 16;
  b.log.clear();
  CHECK(b.aux.transfer(read) == 16 && read.buffer[0] == b.model.edid[0x80] && read.buffer[15] == b.model.edid[0x8f]);
  CHECK(b.log.contains("x 0x2d 0x500f"));
  NvTegraAuxMessage stop;
  stop.request = kAuxI2cRead;
  stop.address = 0x50;
  stop.size = 0;
  CHECK(b.aux.transfer(stop) == 0 && b.model.transactions.back().command == 0x1 && b.model.transactions.back().address_only);
  NvTegraAuxMessage status;
  status.request = kAuxI2cWriteStatusUpdate;
  status.address = 0x50;
  status.size = 0;
  CHECK(b.aux.transfer(status) == 0 && b.model.transactions.back().command == 0x2);
  status.request = kAuxI2cWriteStatusUpdate | kAuxI2cMot;
  CHECK(b.aux.transfer(status) == 0 && b.model.transactions.back().command == 0x6);
  // No device at 0x37: I2C NACK.
  NvTegraAuxMessage none;
  none.request = kAuxI2cRead;
  none.address = 0x37;
  none.size = 1;
  CHECK(b.aux.transfer(none) == 0 && none.reply == NvTegraAuxReply::I2cNack);
  // I2C defer.
  b.model.defers = 1;
  CHECK(b.aux.transfer(read) == 0 && read.reply == NvTegraAuxReply::I2cDefer);
  CHECK(b.model.violations.empty());
}

void test_refused_and_errors() {
  DpauxBoard b(Soc::Tegra186);
  CHECK(b.aux.initialize(b.config) && b.aux.start() == 0);
  NvTegraAuxMessage m;
  m.request = kAuxNativeRead;
  m.size = 17;
  CHECK(b.aux.transfer(m) == E::kEinval);
  m.size = 0;
  CHECK(b.aux.transfer(m) == E::kEinval);   // zero-byte native message
  m.size = 1;
  m.request = kAuxNativeRead | kAuxI2cMot;
  CHECK(b.aux.transfer(m) == E::kEinval);
  m.request = 0x3;
  CHECK(b.aux.transfer(m) == E::kEinval);
  m.request = 0xA;
  CHECK(b.aux.transfer(m) == E::kEinval);
  CHECK(b.model.transactions.empty());
  m.request = kAuxNativeRead;
  m.address = 0x10;
  // Each AUXSTAT error, cleared afterwards.
  b.model.error_bits = 0x100;
  CHECK(b.aux.transfer(m) == E::kEtimedout && (b.model.reg(0x031) & 0xF00) == 0);
  b.model.error_bits = 0x200;
  CHECK(b.aux.transfer(m) == E::kEio);
  b.model.error_bits = 0x400;
  CHECK(b.aux.transfer(m) == E::kEio);
  b.model.error_bits = 0x800;
  CHECK(b.aux.transfer(m) == E::kEio);
  // An unknown reply type.
  b.model.error_bits = 3u << 16;
  CHECK(b.aux.transfer(m) == E::kEio);
  // Native NACK, DEFER, short read.
  b.model.nacks = 1;
  CHECK(b.aux.transfer(m) == 0 && m.reply == NvTegraAuxReply::Nack);
  b.model.defers = 1;
  CHECK(b.aux.transfer(m) == 0 && m.reply == NvTegraAuxReply::Defer);
  m.size = 4;
  b.model.short_reads = 1;
  CHECK(b.aux.transfer(m) == E::kEbusy);
  // No AUX_DONE: 250 ms.
  b.model.silent = true;
  const uint64_t before = b.time.now_us();
  CHECK(b.aux.transfer(m) == E::kEtimedout && b.time.now_us() - before >= 250'000);
  b.model.silent = false;
  CHECK(b.aux.transfer(m) == 4);
  CHECK(b.model.violations.empty());
}

void test_dpcd_interface() {
  DpauxBoard b(Soc::Tegra194, false);   // no interrupt: AUX_DONE polled
  CHECK(b.aux.initialize(b.config) && b.aux.start() == 0 && !b.aux.interrupt_driven() && b.lines.total_attached() == 0);
  for (uint32_t i = 0; i < 40; ++i) b.model.dpcd[i] = static_cast<uint8_t>(0x10 + i);
  IDpcdAux& dpcd = b.aux;
  uint8_t out[40] = {};
  b.model.defers = 2;
  b.model.short_reads = 1;
  CHECK(dpcd.dpcd_read(0, ByteView(out)));
  bool same = true;
  for (uint32_t i = 0; i < 40; ++i) same &= out[i] == 0x10 + i;
  CHECK(same);
  // 16 + 16 + 8 bytes, plus two defers and one short read retried.
  CHECK(b.model.transactions.size() == 6 && b.model.transactions.back().length == 8 && b.model.transactions.back().address == 32);
  const uint8_t power[1] = {1};
  CHECK(dpcd.dpcd_write(0x600, ConstByteView(power)) && b.model.dpcd[0x600] == 1);
  b.model.nacks = 1;
  CHECK(!dpcd.dpcd_write(0x600, ConstByteView(power)));
  b.model.defers = 100;
  CHECK(!dpcd.dpcd_read(0, ByteView(out).first(1)));
  b.model.defers = 0;
  uint8_t big[1];
  CHECK(!dpcd.dpcd_read((1u << 20) - 0, ByteView(big)));   // past the sink's DPCD: NACK
  CHECK(b.model.violations.empty());
}

void test_hot_plug() {
  DpauxBoard b(Soc::Tegra210);
  CHECK(b.aux.initialize(b.config) && b.aux.start() == 0);
  CHECK(b.aux.hot_plug_detected());
  b.model.hpd = false;
  CHECK(!b.aux.hot_plug_detected());
  b.model.raise(0x1);
  CHECK(b.lines.raise(kLine) && b.aux.plug_events() == 1 && b.model.reg(0x005) == 0);
  b.model.raise(0x2 | 0x4);
  CHECK(b.lines.raise(kLine) && b.aux.unplug_events() == 1 && b.aux.irq_events() == 1);
  CHECK(!b.lines.raise(kLine));   // nothing pending: not ours
  b.aux.stop();
  CHECK(!b.aux.started() && b.lines.total_attached() == 0 && !b.lines.raise(kLine) && b.model.reg(0x001) == 0);
  CHECK(b.log.in_order({"x 0x1 0x0", "irq detach 191", "supply_disable dpaux@545c0000 vdd", "reset_assert dpaux@545c0000 dpaux", "delay 1000",
                        "clock_disable dpaux@545c0000 dpaux", "clock_disable dpaux@545c0000 parent"}));
  CHECK(!b.aux.hot_plug_detected());
  b.model.violations.clear();
  // Polled.
  DpauxBoard p(Soc::Tegra210, true);
  p.lines.refuse_attach = true;
  CHECK(p.aux.initialize(p.config) && p.aux.start() == 0 && !p.aux.interrupt_driven());
  p.model.raise(0x1);
  p.aux.poll();
  CHECK(p.aux.plug_events() == 1);
  CHECK(b.model.violations.empty() && p.model.violations.empty());
}

void test_resource_failures() {
  {
    DpauxBoard b(Soc::Tegra210);
    CHECK(b.aux.initialize(b.config));
    b.resources.fail("clock_enable", "dpaux", RS::Failed);
    CHECK(b.aux.start() == E::kEio && std::string(b.aux.status()) == "dpaux: clock dpaux: failed" && !b.aux.started());
    CHECK(b.resources.enable_count(b.node, "parent") == 0);
    b.resources.fail("reset_release", "dpaux", RS::Timeout);
    CHECK(b.aux.start() == E::kEtimedout && b.resources.enable_count(b.node, "dpaux") == 0 && b.resources.enable_count(b.node, "parent") == 0);
    b.resources.fail("clock_set_rate", "parent", RS::Failed);
    CHECK(b.aux.start() == E::kEio && std::string(b.aux.status()) == "dpaux: clock rate parent: failed" && b.resources.enable_count(b.node, "parent") == 0);
    b.resources.fail("supply_enable", "vdd", RS::Failed);
    CHECK(b.aux.start() == E::kEio && b.resources.enable_count(b.node, "dpaux") == 0);
    CHECK(b.aux.start() == 0);
    CHECK(b.model.violations.empty());
  }
  {
    DpauxBoard b(Soc::Tegra210, true, false);   // no vdd: optional
    CHECK(b.aux.initialize(b.config) && b.aux.start() == 0 && b.resources.supply_count(b.node, "vdd") == 0);
    b.aux.stop();
    CHECK(!b.log.contains("supply_disable dpaux@545c0000 vdd"));
  }
  {
    DpauxBoard b(Soc::Tegra30);
    CHECK(!b.aux.initialize(b.config));   // no DPAUX on Tegra30
  }
}

void test_suspend_resume() {
  DpauxBoard b(Soc::Tegra210);
  CHECK(b.aux.initialize(b.config) && b.aux.start() == 0 && b.aux.set_pad_mode(NvTegraDpauxPadMode::Aux) == 0);
  b.aux.suspend();
  CHECK(!b.aux.started() && b.resources.enable_count(b.node, "dpaux") == 0 && b.lines.total_attached() == 0);
  CHECK(b.aux.start() == E::kEbusy);   // asleep
  b.aux.suspend();
  CHECK(b.aux.resume() == 0 && b.aux.started() && b.aux.pad_mode() == NvTegraDpauxPadMode::Aux);
  CHECK(b.model.reg(0x049) == dpaux_padctl(Soc::Tegra210, NvTegraDpauxPadMode::Aux) && b.lines.total_attached() == 1);
  CHECK(b.aux.resume() == 0);
  NvTegraAuxMessage m;
  m.size = 2;
  CHECK(b.aux.transfer(m) == 2);
  // Asleep while stopped: resume leaves it stopped.
  b.aux.stop();
  b.aux.suspend();
  CHECK(b.aux.resume() == 0 && !b.aux.started());
  CHECK(b.model.violations.empty());
}

}  // namespace

int main() {
  test_pad_values();
  test_start_and_native();
  test_i2c();
  test_refused_and_errors();
  test_dpcd_interface();
  test_hot_plug();
  test_resource_failures();
  test_suspend_resume();
  if (g_failed) {
    printf("NvTegraDpauxTest: %d failed\n", g_failed);
    return 1;
  }
  printf("NvTegraDpauxTest: all passed\n");
  return 0;
}
