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

// The DDC buses (DisplayLegacy.md section 12.15) against tests/FakeIntelDisplayLegacyGmbus.hpp: whole EDID reads through the shared
// reader over GMBUS (index cycles, the segment pointer, reads past 256 bytes, two-byte indexes, long writes), NAK recovery and its one
// retry, the GMBUS timeout and the fall-back to bit-banging, bit-banged EDID reads on i830 with the pull-up bits kept, NAKs and clock
// stretching on the lines, the pin table, and the refused transfers.
#include <stdint.h>
#include <stdio.h>
#include <vector>
#include "FakeIntelDisplayLegacyGmbus.hpp"
#include "Utility/ByteBuffer.hpp"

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

using Message = II2cBus::Message;

static bool same_bytes(const ByteBuffer& got, const std::vector<uint8_t>& want, uint32_t length) {
  if (got.size() != length || want.size() < length) return false;
  for (uint32_t i = 0; i < length; ++i) {
    if (got.view()[i] != want[i]) return false;
  }
  return true;
}

static ArrayView<Message> messages(Message* list, uint64_t count) { return ArrayView<Message>(list, count); }

static void test_pins() {
  const Chip g45 = make_chip(Platform::G45);
  const Chip lpt_lp = make_chip(Platform::Haswell, Pch::LynxPointLp, true, true);
  const Chip ivb = make_chip(Platform::IvyBridge, Pch::CougarPoint);
  const Chip hsw = make_chip(Platform::Haswell, Pch::LynxPointH);
  CHECK(gmbus_pin_present(g45, GmbusPin::Ssc) && gmbus_pin_present(g45, GmbusPin::Panel) && gmbus_pin_present(g45, GmbusPin::Vga));
  CHECK(gmbus_pin_present(ivb, GmbusPin::Panel) && !gmbus_pin_present(hsw, GmbusPin::Panel) && !gmbus_pin_present(hsw, GmbusPin::Ssc));
  CHECK(!gmbus_pin_present(lpt_lp, GmbusPin::Vga) && !gmbus_pin_present(lpt_lp, GmbusPin::DpD) && gmbus_pin_present(lpt_lp, GmbusPin::DpB));
  CHECK(gmbus_pin_present(hsw, GmbusPin::DpD) && gmbus_pin_present(hsw, GmbusPin::Vga));
  CHECK(gmbus_pin_gpio(GmbusPin::Vga) == 0 && gmbus_pin_gpio(GmbusPin::Ssc) == 1 && gmbus_pin_gpio(GmbusPin::Panel) == 2);
  CHECK(gmbus_pin_gpio(GmbusPin::DpC) == 3 && gmbus_pin_gpio(GmbusPin::DpB) == 4 && gmbus_pin_gpio(GmbusPin::DpD) == 5);
}

static void test_gmbus_edid() {
  HostAllocator heap;
  {  // Ivy Bridge, DP B pin: block 0 and one extension. Each block: GMBUS0 = pin 5, one index cycle command, stop, GMBUS0 = 0.
    Rig rig(Platform::IvyBridge, Pch::CougarPoint);
    FakeDdcDevices ddc;
    ddc.edid = make_edid(1);
    FakeGmbus gmbus(rig, ddc);
    IntelDisplayLegacyGmbus bus(rig.io, GmbusPin::DpB);
    ByteBuffer out(heap);
    CHECK(i2c_edid::read(bus, &out) && same_bytes(out, ddc.edid, 256));
    CHECK(gmbus.pins.size() == 4 && gmbus.pins[0] == 5 && gmbus.pins[1] == 0 && gmbus.pins[2] == 5 && gmbus.pins[3] == 0);
    // CYCLE_INDEX | index 0 | CYCLE_WAIT | 128 bytes | 0x50 read | SW_RDY, then CYCLE_STOP | SW_RDY.
    CHECK(gmbus.commands.size() == 4 && gmbus.commands[0] == 0x468000A1 && gmbus.commands[1] == 0x48000000);
    CHECK(gmbus.commands[2] == 0x46808000u + 0xA1 && gmbus.index_cycles == 2 && ddc.stops == 2);   // block 1: index 0x80
    CHECK(!bus.bit_banging() && rig.time.total_delay_us() == 0);
  }
  {  // Three extensions: blocks 2 and 3 write segment 1 to 0x30 first (a plain one-byte write), then the index cycle to 0x50.
    Rig rig(Platform::G45);
    FakeDdcDevices ddc;
    ddc.edid = make_edid(3);
    FakeGmbus gmbus(rig, ddc);
    IntelDisplayLegacyGmbus bus(rig.io, GmbusPin::Vga);
    ByteBuffer out(heap);
    CHECK(i2c_edid::read(bus, &out) && same_bytes(out, ddc.edid, 512));
    CHECK(ddc.segments_written.size() == 2 && ddc.segments_written[0] == 1 && ddc.segments_written[1] == 1);
    CHECK(rig.mmio.writes_to(0x510C).size() >= 2 && gmbus.pins[0] == 2);
  }
  {  // A read longer than one command: 300 bytes in a 256-byte and a 44-byte command, the index only on the first.
    Rig rig(Platform::SandyBridge, Pch::CougarPoint);
    FakeDdcDevices ddc;
    ddc.edid = make_edid(3);
    FakeGmbus gmbus(rig, ddc);
    IntelDisplayLegacyGmbus bus(rig.io, GmbusPin::Panel);
    uint8_t index = 0;
    std::vector<uint8_t> data(300);
    Message list[2] = {{0x50, false, ByteView(&index, 1)}, {0x50, true, ByteView(data.data(), data.size())}};
    CHECK(bus.transfer_result(messages(list, 2)) == I2cResult::Ok);
    bool same = true;
    for (uint32_t i = 0; i < 300; ++i) same = same && data[i] == ddc.edid[i % 256];   // the EEPROM's 8-bit pointer wraps in its segment
    CHECK(same && gmbus.commands.size() == 3 && gmbus.commands[0] == 0x470000A1 && gmbus.commands[1] == 0x422C00A1);
    CHECK(rig.mmio.peek(0xC5100) == 0);   // PCH GMBUS block
  }
  {  // A two-byte index in GMBUS5 (2BYTE_INDEX_EN | index), cleared afterwards.
    Rig rig(Platform::Haswell, Pch::LynxPointH);
    FakeDdcDevices ddc;
    ddc.edid = make_edid(1);
    FakeGmbus gmbus(rig, ddc);
    IntelDisplayLegacyGmbus bus(rig.io, GmbusPin::DpC);
    uint8_t index[2] = {0x00, 0x10};
    uint8_t data[4] = {};
    Message list[2] = {{0x50, false, ByteView(index, 2)}, {0x50, true, ByteView(data, 4)}};
    CHECK(bus.transfer(messages(list, 2)));
    CHECK(gmbus.two_byte_indexes == 1 && data[0] == ddc.edid[0x10] && data[3] == ddc.edid[0x13]);
    const std::vector<uint64_t> g5 = rig.mmio.writes_to(0xC5120);
    CHECK(g5.size() == 2 && g5[0] == 0x80000010 && g5[1] == 0);
    CHECK(gmbus.commands[0] == 0x460400A1);   // CYCLE_INDEX without a GMBUS1 index byte
  }
  {  // A six-byte write alone (two GMBUS3 words), then a read in a second transfer from where the pointer was left.
    Rig rig(Platform::G45);
    FakeDdcDevices ddc;
    ddc.edid = make_edid(1);
    FakeGmbus gmbus(rig, ddc);
    IntelDisplayLegacyGmbus bus(rig.io, GmbusPin::Panel);
    uint8_t bytes[6] = {1, 2, 3, 4, 5, 0x20};
    Message write{0x50, false, ByteView(bytes, 6)};
    CHECK(bus.transfer(messages(&write, 1)));
    const std::vector<uint64_t> g3 = rig.mmio.writes_to(0x510C);
    CHECK(g3.size() == 2 && g3[0] == 0x04030201 && g3[1] == 0x2005 && gmbus.commands[0] == 0x420600A0);
    uint8_t data[3] = {};
    Message read{0x50, true, ByteView(data, 3)};
    CHECK(bus.transfer(messages(&read, 1)) && data[0] == ddc.edid[0x20] && data[2] == ddc.edid[0x22]);
  }
}

static void test_gmbus_failures() {
  HostAllocator heap;
  {  // No monitor: SATOER; the bus is recovered (SW_CLR_INT, 0, GMBUS0 0) and the first message retried once.
    Rig rig(Platform::IvyBridge, Pch::CougarPoint);
    FakeDdcDevices ddc;
    ddc.present = false;
    FakeGmbus gmbus(rig, ddc);
    IntelDisplayLegacyGmbus bus(rig.io, GmbusPin::DpB);
    uint8_t index = 0, data[8] = {};
    Message list[2] = {{0x50, false, ByteView(&index, 1)}, {0x50, true, ByteView(data, 8)}};
    CHECK(bus.transfer_result(messages(list, 2)) == I2cResult::NoDevice);
    uint32_t clears = 0;
    for (uint32_t c : gmbus.commands) clears += c == 0x80000000u;
    CHECK(clears == 2 && gmbus.pins.size() == 4 && gmbus.pins.back() == 0 && !bus.bit_banging());
    ByteBuffer out(heap);
    CHECK(!i2c_edid::read(bus, &out));
  }
  {  // A device busy for one address: the retry reads it.
    Rig rig(Platform::G45);
    FakeDdcDevices ddc;
    ddc.edid = make_edid(0);
    ddc.nak_address_times = 1;
    FakeGmbus gmbus(rig, ddc);
    IntelDisplayLegacyGmbus bus(rig.io, GmbusPin::Vga);
    ByteBuffer out(heap);
    CHECK(i2c_edid::read(bus, &out) && same_bytes(out, ddc.edid, 128));
    CHECK(gmbus.pins.size() == 4);   // attempt, recovery, retry, release
  }
  {  // A NAK on a later message (the segment pointer missing for block 2) is not retried.
    Rig rig(Platform::G45);
    FakeDdcDevices ddc;
    ddc.edid = make_edid(0);
    ddc.has_segment = false;
    FakeGmbus gmbus(rig, ddc);
    IntelDisplayLegacyGmbus bus(rig.io, GmbusPin::Vga);
    uint8_t segment = 1, index = 0, data[4] = {};
    Message list[3] = {{0x30, false, ByteView(&segment, 1)}, {0x50, false, ByteView(&index, 1)}, {0x50, true, ByteView(data, 4)}};
    CHECK(bus.transfer_result(messages(list, 3)) == I2cResult::NoDevice);
    // A NAK on the very first message: two attempts. (The segment write is message 0.)
    CHECK(gmbus.pins.size() == 4);
  }
  {  // The engine never answers: Timeout, GMBUS0 released, and the same transfer bit-banged on GPIO_4 (DP B), from now on.
    Rig rig(Platform::IvyBridge, Pch::CougarPoint);
    FakeDdcDevices ddc;
    ddc.edid = make_edid(1);
    FakeGmbus gmbus(rig, ddc);
    gmbus.hang = true;
    FakeDdcLines lines(rig, ddc, 4);
    IntelDisplayLegacyGmbus bus(rig.io, GmbusPin::DpB);
    ByteBuffer out(heap);
    CHECK(i2c_edid::read(bus, &out) && same_bytes(out, ddc.edid, 256));
    CHECK(bus.bit_banging() && gmbus.pins.size() == 2 && gmbus.pins[1] == 0 && lines.starts == 4 && lines.stops == 2);
    CHECK(rig.time.now_us() >= IntelDisplayLegacyGmbus::kWaitUs);
  }
  {  // The stop never goes idle: Timeout reported, not repeated by bit-banging.
    Rig rig(Platform::G45);
    FakeDdcDevices ddc;
    ddc.edid = make_edid(0);
    FakeGmbus gmbus(rig, ddc);
    gmbus.stuck_active = true;
    IntelDisplayLegacyGmbus bus(rig.io, GmbusPin::Vga);
    uint8_t data[4] = {};
    Message read{0x50, true, ByteView(data, 4)};
    CHECK(bus.transfer_result(messages(&read, 1)) == I2cResult::Timeout && !bus.bit_banging() && gmbus.pins.back() == 0);
  }
  {  // Refused transfers.
    Rig rig(Platform::Haswell, Pch::LynxPointLp, true, true);
    IntelDisplayLegacyGmbus vga(rig.io, GmbusPin::Vga);
    uint8_t byte = 0;
    Message m{0x50, true, ByteView(&byte, 1)};
    CHECK(vga.transfer_result(messages(&m, 1)) == I2cResult::NoPin);
    IntelDisplayLegacyGmbus dp(rig.io, GmbusPin::DpB);
    CHECK(dp.transfer_result({}) == I2cResult::BadMessage);
    Message empty{0x50, true, ByteView()};
    CHECK(dp.transfer_result(messages(&empty, 1)) == I2cResult::BadMessage);
    Message wide{0x80, true, ByteView(&byte, 1)};
    CHECK(dp.transfer_result(messages(&wide, 1)) == I2cResult::BadMessage && !dp.transfer(messages(&wide, 1)));
    CHECK(display_writes(rig.mmio).empty());
  }
}

static void test_bit_banging() {
  HostAllocator heap;
  {  // i830 never uses GMBUS: an EDID with three extensions over GPIO_0 (VGA), keeping the pull-up disable bits.
    Rig rig(Platform::I830, Pch::None, true);
    FakeDdcDevices ddc;
    ddc.edid = make_edid(3);
    FakeDdcLines lines(rig, ddc, 0);
    lines.set_pullup_bits(0x2020);
    IntelDisplayLegacyGmbus bus(rig.io, GmbusPin::Vga);
    CHECK(bus.bit_banging());
    ByteBuffer out(heap);
    CHECK(i2c_edid::read(bus, &out) && same_bytes(out, ddc.edid, 512));
    CHECK(lines.preserved_lost == 0 && ddc.segments_written.size() == 2 && lines.stops == 4);
    CHECK(rig.mmio.writes_to(0x5100).empty() && rig.mmio.writes_to(0x5104).empty());
    CHECK(rig.time.total_delay_us() > 512u * 9u * 2u * IntelDisplayLegacyGmbus::kHalfPeriodUs);   // 100 kHz pacing
  }
  {  // No device: NoDevice, the bus stopped.
    Rig rig(Platform::I830, Pch::None, true);
    FakeDdcDevices ddc;
    ddc.present = false;
    FakeDdcLines lines(rig, ddc, 2);
    IntelDisplayLegacyGmbus bus(rig.io, GmbusPin::Panel);
    uint8_t data[2] = {};
    Message m{0x50, true, ByteView(data, 2)};
    CHECK(bus.transfer_result(messages(&m, 1)) == I2cResult::NoDevice && lines.stops == 1);
  }
  {  // A device holding the clock low: Timeout after 2.2 ms.
    Rig rig(Platform::I830, Pch::None, true);
    FakeDdcDevices ddc;
    ddc.edid = make_edid(0);
    FakeDdcLines lines(rig, ddc, 0);
    lines.stretch = true;
    IntelDisplayLegacyGmbus bus(rig.io, GmbusPin::Vga);
    uint8_t data[2] = {};
    Message m{0x50, true, ByteView(data, 2)};
    CHECK(bus.transfer_result(messages(&m, 1)) == I2cResult::Timeout && rig.time.now_us() >= IntelDisplayLegacyGmbus::kStretchUs);
  }
  {  // A write and read with a repeated start, as a 2-byte index.
    Rig rig(Platform::I830, Pch::None, true);
    FakeDdcDevices ddc;
    ddc.edid = make_edid(1);
    FakeDdcLines lines(rig, ddc, 0);
    IntelDisplayLegacyGmbus bus(rig.io, GmbusPin::Vga);
    uint8_t index = 0x81, data[3] = {};
    Message list[2] = {{0x50, false, ByteView(&index, 1)}, {0x50, true, ByteView(data, 3)}};
    CHECK(bus.transfer(messages(list, 2)) && data[0] == ddc.edid[0x81] && data[2] == ddc.edid[0x83] && lines.starts == 2 && lines.stops == 1);
  }
}

// The IVCH DVO chip (section 12.13.3) on the SSC pin of an i85x: probing forces bit-banging; its 16-bit registers are written with an
// ordinary 3-byte message and read with the address and read bit, the register byte, then the two bytes, with no start in between.
static void test_ivch_reads() {
  Rig rig(Platform::I85x, Pch::None, true);
  FakeDdcDevices ddc;
  ddc.present = false;
  ddc.ivch_present = true;
  ddc.ivch[0x00] = 0x0002;
  ddc.ivch[0x20] = 0x0400;
  FakeDdcLines lines(rig, ddc, 1);
  IntelDisplayLegacyGmbus bus(rig.io, GmbusPin::Ssc);
  CHECK(!bus.bit_banging());
  bus.set_bit_banging(true);
  CHECK(bus.bit_banging());
  uint8_t value[2] = {};
  CHECK(bus.read_after_register(0x02, 0x20, ByteView(value, 2)) == I2cResult::Ok && value[0] == 0x00 && value[1] == 0x04);
  CHECK(lines.starts == 1 && lines.stops == 1);   // one start: no repeated start between the register and the data
  uint8_t write[3] = {0x40, 0x34, 0x12};
  Message m{0x02, false, ByteView(write, 3)};
  CHECK(bus.transfer(messages(&m, 1)) && ddc.ivch[0x40] == 0x1234);
  CHECK(bus.read_after_register(0x02, 0x40, ByteView(value, 2)) == I2cResult::Ok && value[0] == 0x34 && value[1] == 0x12);
  CHECK(rig.mmio.writes_to(0x5100).empty() && rig.mmio.writes_to(0x5104).empty());   // GMBUS never used
  CHECK(bus.read_after_register(0x03, 0x00, ByteView(value, 2)) == I2cResult::NoDevice);
  CHECK(bus.read_after_register(0x02, 0x00, ByteView()) == I2cResult::BadMessage);
  CHECK(bus.read_after_register(0x80, 0x00, ByteView(value, 2)) == I2cResult::BadMessage);
  bus.set_bit_banging(false);
  CHECK(!bus.bit_banging());
  Rig old(Platform::I830, Pch::None, true);
  IntelDisplayLegacyGmbus gpio_only(old.io, GmbusPin::Ssc);
  gpio_only.set_bit_banging(false);
  CHECK(gpio_only.bit_banging());   // i830 has no GMBUS
  Rig hsw(Platform::Haswell, Pch::LynxPointH);
  IntelDisplayLegacyGmbus none(hsw.io, GmbusPin::Ssc);
  CHECK(none.read_after_register(0x02, 0x00, ByteView(value, 2)) == I2cResult::NoPin);
}

int main() {
  test_pins();
  test_gmbus_edid();
  test_gmbus_failures();
  test_bit_banging();
  test_ivch_reads();
  if (g_failed) {
    printf("IntelDisplayLegacyGmbusTest: %d FAILED\n", g_failed);
    return 1;
  }
  printf("IntelDisplayLegacyGmbusTest: all passed\n");
  return 0;
}
