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

// I2C and DDC (RadeonKmsCore/AmdRadeonI2c) against docs/Hardware/AMD/RadeonKmsCore.md 12.11 and the LegacyDisplay companion section 10:
// the line records, the per-family engine tables (capable lines, pin selects, prescales) and the method choice; the bit-banged transfer
// against a made-up device on the GPIO lines (pointer write, repeated-start read, data write, no device, clock stretching inside and
// past the limit) with its pre-transfer engine reset and DCE3 pad switch; the I2C_CNTL engine (probe, byte transactions, the
// start/control words, NACK, a hung engine, the busy flag and the clock lock, four threads sharing the engine); the DC_I2C engine
// (arbitration refused, 15-byte chunks, NACK, the saved registers); the DDC router; and the COMBIOS scripts' I2C.
#include <stdint.h>
#include <stdio.h>
#include <thread>
#include <vector>
#include "FakeAmdRadeonI2c.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonI2c.hpp"
#include "RegisterModel.hpp"

using namespace hardware;
using namespace hardware::amd_radeon;
using namespace drivertest;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

using Message = II2cBus::Message;

Message write_msg(uint8_t address, uint8_t* data, uint64_t size) {
  Message m;
  m.address = address, m.read = false, m.data = ByteView(data, size);
  return m;
}
Message read_msg(uint8_t address, uint8_t* data, uint64_t size) {
  Message m;
  m.address = address, m.read = true, m.data = ByteView(data, size);
  return m;
}

class CountingClock final : public IAmdRadeonI2cClock {
 public:
  uint32_t engine_clock() override { return sclk; }
  void lock_clocks() override { ++locks, ++held; }
  void unlock_clocks() override { --held; }
  uint32_t sclk = 20000;
  int locks = 0, held = 0;
};

struct Board {
  Board(Family family, uint32_t flags, bool atom)
      : mmio("mmio", 0x10000), access(mmio, AmdRadeonChip(family, flags, 0x1234), time), scratch(access, atom),
        device(access, &scratch, &clock) {}
  FakeDriverTime time;
  RegisterModel mmio;
  AmdRadeonRegisterAccess access;
  AmdRadeonBiosScratch scratch;
  CountingClock clock;
  AmdRadeonI2cDevice device;
};

void tables() {
  const AmdRadeonChip r100(Family::R100, flag::kPci, 1), r200(Family::R200, flag::kAgp, 1), rv250(Family::RV250, flag::kAgp, 1),
      r300(Family::R300, flag::kAgp, 1), rv380(Family::RV380, flag::kPcie, 1), r420(Family::R420, flag::kAgp, 1),
      r520(Family::R520, flag::kPcie, 1), rv515(Family::RV515, flag::kPcie, 1), rs690(Family::RS690, flag::kIgp, 1),
      rv610(Family::RV610, flag::kPcie, 1), rv620(Family::RV620, flag::kPcie, 1), cedar(Family::Cedar, flag::kPcie, 1);
  // Capable lines (the COMBIOS marking).
  CHECK(legacy_hw_capable(r100, 0x64) && !legacy_hw_capable(r100, 0x60));
  CHECK(legacy_hw_capable(r200, 0x68) && !legacy_hw_capable(r200, 0x60));
  CHECK(legacy_hw_capable(rv250, 0x6c) && legacy_hw_capable(rv250, 0x60) && !legacy_hw_capable(rv250, 0x68));
  CHECK(legacy_hw_capable(rv380, 0x60) && !legacy_hw_capable(rv380, 0x68) && !legacy_hw_capable(r420, 0x64));
  // Pin selects.
  uint32_t s = 99;
  CHECK(legacy_pin_select(r100, 0x64, &s) && s == 0 && !legacy_pin_select(r100, 0x60, &s));
  CHECK(legacy_pin_select(r200, 0x68, &s) && s == 2);
  CHECK(legacy_pin_select(rv250, 0x60, &s) && s == 1 && legacy_pin_select(rv250, 0x6c, &s) && s == 2);
  CHECK(legacy_pin_select(r300, 0x64, &s) && s == 2 && !legacy_pin_select(r300, 0x68, &s));
  CHECK(legacy_pin_select(r420, 0x64, &s) && s == 1 && legacy_pin_select(r420, 0x68, &s) && s == 2 && !legacy_pin_select(r420, 0x6c, &s));
  CHECK(!legacy_pin_select(rs690, 0x64, &s));
  // Prescales at a 200 MHz engine clock: nm = 833, loop 29 (833 / 29 = 28 < 29): n 28, m 27.
  CHECK(i2c_prescale(r300, 20000) == (27u | 28u << 8));
  CHECK(i2c_prescale(rv380, 20000) == ((3u + 1) << 8) + 128);
  CHECK(i2c_prescale(rv515, 20000) == ((3u + 1) << 8) + 128);
  CHECK(i2c_prescale(r520, 20000) == (127u << 8) + 7);
  CHECK(i2c_prescale(rs690, 20000) == 0);
  CHECK(i2c_prescale(r100, 0) == (0xffu | 0u << 8));   // no clock: the masked fields, never a wrap into other bits

  // Method choice.
  RadeonI2cLines capable;
  capable.valid = capable.hw_capable = true;
  RadeonI2cLines plain = capable;
  plain.hw_capable = false;
  RadeonI2cLines mm = capable;
  mm.mm_i2c = true;
  bool exists = false;
  CHECK(choose_i2c_method(r300, capable, false, &exists) == I2cMethod::BitBang && exists);
  CHECK(choose_i2c_method(r300, capable, true, &exists) == I2cMethod::I2cCntl);
  CHECK(choose_i2c_method(r300, plain, true, &exists) == I2cMethod::BitBang);
  CHECK(choose_i2c_method(rv515, capable, true, &exists) == I2cMethod::DcI2c);
  CHECK(choose_i2c_method(rv515, mm, true, &exists) == I2cMethod::I2cCntl && exists);
  CHECK(choose_i2c_method(rv515, mm, false, &exists) == I2cMethod::I2cCntl && !exists);
  CHECK(choose_i2c_method(rs690, capable, true, &exists) == I2cMethod::BitBang);
  CHECK(choose_i2c_method(rv610, capable, true, &exists) == I2cMethod::BitBang);
  CHECK(choose_i2c_method(rv620, capable, true, &exists) == I2cMethod::AtomTable);
  CHECK(choose_i2c_method(cedar, capable, true, &exists) == I2cMethod::AtomTable);

  // Line records.
  const CombiosI2cBus dvi = AmdRadeonCombios::ddc_bus_of(r300, DdcLine::Dvi);
  const RadeonI2cLines l = i2c_lines_of(dvi, true);
  CHECK(l.valid && l.hw_capable && !l.mm_i2c && l.a_clk_reg == 0x64 && l.y_data_reg == 0x64 && l.en_clk == dvi.en_clk);
  CHECK(i2c_lines_of(AmdRadeonCombios::mm_engine_bus(), false).mm_i2c);
  CHECK(!i2c_lines_of(CombiosI2cBus{}, false).valid);
  AtomI2c::Bus atom;
  atom.valid = true, atom.hw_capable = true, atom.id = 0x91;
  atom.mask_clk_reg = 0x1f90, atom.a_data_reg = 0x1f95, atom.y_clk_reg = 0x1f97, atom.mask_clk_mask = 0x100;
  const RadeonI2cLines la = i2c_lines_of(atom);
  CHECK(la.valid && la.hw_capable && la.id == 0x91 && la.mask_clk_reg == 0x7e40 && la.a_data_reg == 0x7e54 && la.y_clk_reg == 0x7e5c &&
        la.mask_clk == 0x100);
  CHECK(!i2c_lines_of(AtomI2c::Bus{}).valid);
}

void bit_bang() {
  Board b(Family::R300, flag::kAgp, false);
  const RadeonI2cLines lines = i2c_lines_of(AmdRadeonCombios::ddc_bus_of(b.access.chip(), DdcLine::Dvi), true);
  FakeI2cGpioSlave slave(b.mmio, b.time, lines, 0x50);
  AmdRadeonBitBangI2c bus(b.device, lines);

  // Pointer 0x10, repeated start, read 4 bytes.
  uint8_t offset[1] = {0x10};
  uint8_t in[4] = {};
  Message pair[2] = {write_msg(0x50, offset, 1), read_msg(0x50, in, 4)};
  CHECK(bus.transfer(ArrayView<Message>(pair, 2)));
  CHECK(in[0] == (0x10 ^ 0x5a) && in[3] == (0x13 ^ 0x5a));
  CHECK(slave.starts == 2 && slave.stops == 1 && slave.pointer == 0x14);
  // The engine sharing these pins was reset first with the other pair (R300: the line is DVI_DDC, so DDC1), and the pins are given back.
  CHECK(b.mmio.writes_to(0x02e0).size() == 1 && b.mmio.writes_to(0x02e0)[0] == 0x20);
  CHECK((b.mmio.peek(0x64) & (lines.mask_clk | lines.mask_data)) == 0);

  // A data write: pointer 0x80 then two bytes.
  uint8_t data[3] = {0x80, 0xab, 0xcd};
  Message w = write_msg(0x50, data, 3);
  CHECK(bus.transfer(ArrayView<Message>(&w, 1)));
  CHECK(slave.memory[0x80] == 0xab && slave.memory[0x81] == 0xcd && slave.written.size() == 2);
  // No device at the address: no acknowledge, still a stop.
  Message other = write_msg(0x37, data, 1);
  CHECK(!bus.transfer(ArrayView<Message>(&other, 1)));
  CHECK(slave.stops == 3);
  // No messages: nothing on the bus.
  CHECK(bus.transfer(ArrayView<Message>()));

  // Clock stretching of 100 us on every rise is waited out; one past 2200 us fails the transfer and is counted once.
  slave.stretch_us = 100;
  Message again[2] = {write_msg(0x50, offset, 1), read_msg(0x50, in, 1)};
  CHECK(bus.transfer(ArrayView<Message>(again, 2)) && in[0] == (0x10 ^ 0x5a));
  slave.stretch_us = 0;
  slave.stretch_forever = true;
  const uint64_t before = b.time.now_us();
  CHECK(!bus.transfer(ArrayView<Message>(again, 2)));
  CHECK(bus.stretch_timeouts() == 1 && b.time.now_us() - before >= 2200 && b.time.now_us() - before < 3 * 2200 + 1000);

  // The VGA line on R300: DDC3 selected for the engine reset; a line the engine does not share: no reset.
  Board v(Family::R300, flag::kAgp, false);
  const RadeonI2cLines vga = i2c_lines_of(AmdRadeonCombios::ddc_bus_of(v.access.chip(), DdcLine::Vga), true);
  FakeI2cGpioSlave vslave(v.mmio, v.time, vga, 0x50);
  AmdRadeonBitBangI2c vbus(v.device, vga);
  CHECK(vbus.transfer(ArrayView<Message>(pair, 2)) && v.mmio.writes_to(0x02e0)[0] == (0x20u | 2u << 3));
  Board r100(Family::R100, flag::kPci, false);
  const RadeonI2cLines r100_vga = i2c_lines_of(AmdRadeonCombios::ddc_bus_of(r100.access.chip(), DdcLine::Vga), false);
  FakeI2cGpioSlave r100_slave(r100.mmio, r100.time, r100_vga, 0x50);
  AmdRadeonBitBangI2c r100_bus(r100.device, r100_vga);
  CHECK(r100_bus.transfer(ArrayView<Message>(pair, 2)) && r100.mmio.writes_to(0x02e0).empty());
  // The MM line or an invalid record cannot be bit-banged.
  AmdRadeonBitBangI2c mm_bus(b.device, i2c_lines_of(AmdRadeonCombios::mm_engine_bus(), false));
  CHECK(!mm_bus.transfer(ArrayView<Message>(pair, 2)));
}

void bit_bang_dce3() {
  // DCE3 hardware-capable line: bit 16 of the clock mask register cleared first (separate registers, as an ATOM record gives them).
  Board b(Family::RV620, flag::kPcie, true);
  RadeonI2cLines lines;
  lines.valid = lines.hw_capable = true;
  lines.mask_clk_reg = 0x7e40, lines.mask_data_reg = 0x7e40, lines.a_clk_reg = 0x7e44, lines.a_data_reg = 0x7e44;
  lines.en_clk_reg = 0x7e48, lines.en_data_reg = 0x7e48, lines.y_clk_reg = 0x7e4c, lines.y_data_reg = 0x7e4c;
  lines.mask_clk = lines.a_clk = lines.en_clk = lines.y_clk = 0x1;
  lines.mask_data = lines.a_data = lines.en_data = lines.y_data = 0x100;
  b.mmio.poke(0x7e40, 0x10000);
  b.mmio.poke(0x7e44, 0x101);
  FakeI2cGpioSlave slave(b.mmio, b.time, lines, 0x50);
  AmdRadeonBitBangI2c bus(b.device, lines);
  uint8_t offset[1] = {0};
  uint8_t in[2] = {};
  Message pair[2] = {write_msg(0x50, offset, 1), read_msg(0x50, in, 2)};
  CHECK(bus.transfer(ArrayView<Message>(pair, 2)) && in[1] == (0x01 ^ 0x5a));
  CHECK(b.mmio.writes_to(0x7e40)[0] == 0 && b.mmio.writes_to(0x7e44)[0] == 0x100 && b.mmio.peek(0x7e40) == 0);
  CHECK(b.mmio.writes_to(0x02e0).empty());   // not a legacy chip: no I2C_CNTL engine reset
}

void i2c_cntl() {
  Board b(Family::R300, flag::kAgp, true);
  FakeI2cCntlEngine engine(b.mmio, 0x02e0, 0x02e8, 0x38);
  AmdRadeonI2cCntlEngine bus(b.device, false, 0x64);   // R300 DVI_DDC: pin select 2
  // Probe: one zero-length message.
  uint8_t none[1] = {};
  Message probe = write_msg(0x38, none, 0);
  CHECK(bus.transfer(ArrayView<Message>(&probe, 1)));
  const uint32_t start = (27u | 28u << 8) << 16 | 0x40 | 0x100 | 0x200 | 0x1000 | 2u << 3;
  CHECK(engine.start_words.size() == 1 && engine.start_words[0] == start && engine.probes == 1);
  CHECK(b.mmio.wrote_in_order({{0x02e0, 0x27}, {0x02e8, 0x70}, {0x02e8, 0}, {0x02e4, 0x30020011}, {0x02e0, start}, {0x02e0, 0},
                               {0x02e4, 0}, {0x02e0, 0x27}}));
  CHECK(b.time.total_delay_us() == 10);
  // The ATOM busy flag in BIOS_6 (0x28) set and cleared; the clock lock held only during the transfer.
  CHECK(b.mmio.writes_to(0x0028) == (std::vector<uint64_t>{0x200, 0}));
  CHECK(b.clock.locks == 1 && b.clock.held == 0);

  // Two data bytes: two write transactions; three reads: RECEIVE transactions with the read address.
  uint8_t out[2] = {0x08, 0x30};
  uint8_t in[3] = {};
  Message msgs[2] = {write_msg(0x38, out, 2), read_msg(0x38, in, 3)};
  CHECK(bus.transfer(ArrayView<Message>(msgs, 2)));
  CHECK(engine.written.size() == 3 && engine.written[1] == 0x08 && engine.written[2] == 0x30);
  CHECK(in[0] == 0x40 && in[2] == 0x42 && engine.transactions == 6 && (engine.start_words[3] & 0x400) != 0);
  CHECK(engine.interleaved == 0);
  // No device: NACK, the read value written back with ABORT, a failure.
  Message absent = write_msg(0x39, out, 1);
  CHECK(!bus.transfer(ArrayView<Message>(&absent, 1)));
  CHECK((b.mmio.writes_to(0x02e0)[b.mmio.writes_to(0x02e0).size() - 3] & 0x800) != 0);   // then 0 and the reset word
  // A hung engine: 32 polls, then a time-out.
  engine.hang = true;
  const uint64_t before = b.time.total_delay_us();
  CHECK(!bus.transfer(ArrayView<Message>(&probe, 1)) && bus.timeouts() == 1 && b.time.total_delay_us() - before == 320);
  engine.hang = false;
  // A line the engine cannot reach on this chip; a chip without the engine.
  AmdRadeonI2cCntlEngine monid(b.device, false, 0x68);
  CHECK(!monid.transfer(ArrayView<Message>(&probe, 1)));
  Board rs690(Family::RS690, flag::kIgp, true);
  AmdRadeonI2cCntlEngine none_engine(rs690.device, true, 0);
  CHECK(!none_engine.transfer(ArrayView<Message>(&probe, 1)));

  // The MM bus: registers at 0x90, no pin select; RV515 has it too.
  Board rv515(Family::RV515, flag::kPcie, true);
  FakeI2cCntlEngine mm_engine(rv515.mmio, 0x0090, 0x0098, 0x2c);
  AmdRadeonI2cCntlEngine mm(rv515.device, true, 0);
  Message mm_probe = write_msg(0x2c, none, 0);
  CHECK(mm.transfer(ArrayView<Message>(&mm_probe, 1)));
  CHECK(mm_engine.start_words[0] == ((((3u + 1) << 8) + 128) << 16 | 0x1340u));
}

void i2c_cntl_threads() {
  // Four connectors' buses share the DVI_I2C engine: every transaction's bytes stay together.
  Board b(Family::RV250, flag::kAgp, false);
  FakeI2cCntlEngine engine(b.mmio, 0x02e0, 0x02e8, 0x50);
  std::vector<std::thread> workers;
  const uint32_t regs[4] = {0x60, 0x64, 0x6c, 0x60};
  for (const uint32_t reg : regs) {
    workers.emplace_back([&b, reg]() {
      AmdRadeonI2cCntlEngine bus(b.device, false, reg);
      for (int i = 0; i < 100; ++i) {
        uint8_t data[2] = {static_cast<uint8_t>(i), static_cast<uint8_t>(reg)};
        uint8_t in[1] = {};
        Message msgs[2] = {write_msg(0x50, data, 2), read_msg(0x50, in, 1)};
        (void)bus.transfer(ArrayView<Message>(msgs, 2));
      }
    });
  }
  for (std::thread& worker : workers) worker.join();
  CHECK(engine.transactions == 4 * 100 * 3 && engine.interleaved == 0);
  CHECK(b.clock.held == 0 && b.clock.locks == 400);
}

RadeonI2cLines ddc1_lines() {
  RadeonI2cLines lines;
  lines.valid = lines.hw_capable = true;
  lines.mask_clk_reg = lines.mask_data_reg = 0x7e40;
  lines.a_clk_reg = lines.a_data_reg = 0x7e44;
  lines.en_clk_reg = lines.en_data_reg = 0x7e48;
  lines.y_clk_reg = lines.y_data_reg = 0x7e4c;
  lines.mask_clk = lines.a_clk = lines.en_clk = lines.y_clk = 0x1;
  lines.mask_data = lines.a_data = lines.en_data = lines.y_data = 0x100;
  return lines;
}

void dc_i2c() {
  Board b(Family::RV530, flag::kPcie, true);
  FakeDcI2cEngine engine(b.mmio, 0x50);
  b.mmio.poke(0x7e40, 0xffff);
  b.mmio.poke(0x7e44, 0x0101);
  b.mmio.poke(0x7e48, 0x0101);
  b.mmio.poke(0x7d38, 0xabc);
  b.mmio.poke(0x0494, 0x10);
  RadeonI2cLines lines = ddc1_lines();
  lines.mask_clk_reg = lines.mask_data_reg = 0x7e50;   // DDC2
  b.mmio.poke(0x7e50, 0xffff);
  AmdRadeonDcI2cEngine bus(b.device, lines);
  uint32_t pin = 0;
  CHECK(AmdRadeonDcI2cEngine::pin_of(lines, &pin) && pin == 1);

  // Pointer write then a 20-byte read: 1 + 2 chunks (15 + 5), each with START and STOP.
  uint8_t pointer[1] = {0x00};
  uint8_t in[20] = {};
  Message msgs[2] = {write_msg(0x50, pointer, 1), read_msg(0x50, in, 20)};
  CHECK(bus.transfer(ArrayView<Message>(msgs, 2)));
  CHECK(in[0] == 0x80 && in[14] == 0x8e && in[19] == 0x93);
  const uint32_t prescale = ((3u + 1) << 8) + 128;
  CHECK(engine.control2.size() == 3 && engine.control2[0] == (1u | 1u << 8 | prescale << 16) &&
        engine.control2[1] == (1u | 15u << 8 | prescale << 16) && engine.control2[2] == (1u | 5u << 8 | prescale << 16));
  CHECK(b.mmio.writes_to(0x7d38)[0] == (0x1u | 0x2 | 0x100 | 1u << 16) && b.mmio.writes_to(0x7d38)[1] == (0x1u | 0x2 | 0x100 | 1u << 16 | 0x4));
  // Pads: clock and data bits cleared in mask, A and enable; pad hand-over set then restored; CONTROL1 restored; arbitration done.
  CHECK(b.mmio.peek(0x7e50) == 0xfefe && b.mmio.peek(0x7e44) == 0 && b.mmio.peek(0x7e48) == 0);
  CHECK(b.mmio.writes_to(0x0494) == (std::vector<uint64_t>{0x11, 0x10}) && b.mmio.peek(0x7d38) == 0xabc);
  CHECK(b.mmio.writes_to(0x7d50) == (std::vector<uint64_t>{0x1, 0x100}));
  CHECK(b.mmio.writes_to(0x0028) == (std::vector<uint64_t>{0x200, 0}) && b.clock.held == 0);

  // A 16-byte write: 15 + 1.
  uint8_t data[16];
  for (uint8_t i = 0; i < 16; ++i) data[i] = static_cast<uint8_t>(0xa0 + i);
  Message w = write_msg(0x50, data, 16);
  engine.control2.clear();
  CHECK(bus.transfer(ArrayView<Message>(&w, 1)));
  CHECK(engine.written.size() == 1 + 16 && engine.written[16] == 0xaf && engine.control2.size() == 2 &&
        ((engine.control2[0] >> 8) & 0xff) == 15 && ((engine.control2[1] >> 8) & 0xff) == 1);
  // Probe of an absent device: NACK, ABORT written, failure.
  uint8_t none[1] = {};
  Message probe = write_msg(0x51, none, 0);
  CHECK(!bus.transfer(ArrayView<Message>(&probe, 1)));
  bool aborted = false;
  for (const uint64_t v : b.mmio.writes_to(0x7d34)) aborted |= v == 0x100;
  CHECK(aborted);
  // Arbitration refused: 50 polls 1 us apart, counted, the finish steps still run.
  engine.grant = false;
  b.mmio.poke(0x7d50, 0);
  const uint64_t before = b.time.total_delay_us();
  Message ok_probe = write_msg(0x50, none, 0);
  CHECK(!bus.transfer(ArrayView<Message>(&ok_probe, 1)) && bus.busy_refusals() == 1);
  CHECK(b.time.total_delay_us() - before == 50 + 1);   // the arbitration polls and the finish's soft reset
  CHECK(b.mmio.writes_to(0x7d50).back() == 0x100);
  // Not this engine's line or chip.
  AmdRadeonDcI2cEngine wrong(b.device, i2c_lines_of(AmdRadeonCombios::mm_engine_bus(), false));
  CHECK(!wrong.transfer(ArrayView<Message>(&ok_probe, 1)) && !AmdRadeonDcI2cEngine::pin_of(RadeonI2cLines{}, &pin));
  Board r600(Family::R600, flag::kPcie, true);
  AmdRadeonDcI2cEngine r600_bus(r600.device, ddc1_lines());
  CHECK(!r600_bus.transfer(ArrayView<Message>(&ok_probe, 1)) && r600.mmio.writes().empty());
}

// A bus that records messages and answers reads from a register file.
class FakeExpanderBus final : public II2cBus {
 public:
  bool transfer(ArrayView<Message> messages) override {
    if (fail) return false;
    uint8_t reg = 0;
    for (const Message& m : messages) {
      if (m.address != 0x20) return false;
      if (m.read) {
        for (uint64_t i = 0; i < m.data.size(); ++i) m.data[i] = regs[reg & 7];
      } else if (m.data.size() == 1) {
        reg = m.data[0];
      } else if (m.data.size() == 2) {
        regs[m.data[0] & 7] = m.data[1];
        writes.push_back({m.data[0], m.data[1]});
      }
    }
    return true;
  }
  uint8_t regs[8] = {0, 0xff, 0, 0xff, 0, 0, 0, 0};
  std::vector<std::pair<uint8_t, uint8_t>> writes;
  bool fail = false;
};

void router() {
  FakeExpanderBus bus;
  DdcRouter r;
  r.valid = r.ddc_valid = r.cd_valid = true;
  r.address = 0x20;
  r.ddc_mux_pins = 0x03, r.ddc_mux_state = 0x02;
  r.cd_mux_pins = 0x30, r.cd_mux_state = 0x10;
  CHECK(ddc_router_select(bus, r, false));
  CHECK(bus.writes.size() == 2 && bus.writes[0] == std::make_pair(uint8_t{3}, uint8_t{0xfc}) &&
        bus.writes[1] == std::make_pair(uint8_t{1}, uint8_t{0xfe}));
  CHECK(ddc_router_select(bus, r, true) && bus.regs[3] == 0xcc && bus.regs[1] == 0xde);
  r.cd_valid = false;
  CHECK(!ddc_router_select(bus, r, true));
  bus.fail = true;
  CHECK(!ddc_router_select(bus, r, false));
}

void combios_buses() {
  // A GPIO bus bit-banged with hardware I2C off; the MM bus has no bus then; with it on, the MM engine.
  Board b(Family::R300, flag::kAgp, false);
  const CombiosI2cBus dvi = AmdRadeonCombios::ddc_bus_of(b.access.chip(), DdcLine::Dvi);
  FakeI2cGpioSlave slave(b.mmio, b.time, i2c_lines_of(dvi, true), 0x38);
  AmdRadeonCombiosI2cBuses off(b.device, false);
  CHECK(off.write_register(dvi, 0x38, 0x08, 0x30) && slave.memory[0x08] == 0x30);
  CHECK(!off.write_register(AmdRadeonCombios::mm_engine_bus(), 0x38, 0x08, 0x30));
  CHECK(!off.write_register(CombiosI2cBus{}, 0x38, 0x08, 0x30));
  FakeI2cCntlEngine mm_engine(b.mmio, 0x0090, 0x0098, 0x38);
  AmdRadeonCombiosI2cBuses on(b.device, true);
  CHECK(on.write_register(AmdRadeonCombios::mm_engine_bus(), 0x38, 0x09, 0x00) && mm_engine.written.size() == 2);
  // With hardware I2C on, the capable DVI line goes through the DVI_I2C engine.
  FakeI2cCntlEngine dvi_engine(b.mmio, 0x02e0, 0x02e8, 0x38);
  CHECK(on.write_register(dvi, 0x38, 0x0a, 0x90) && dvi_engine.written.size() == 2 && dvi_engine.written[1] == 0x90);
}

}  // namespace

int main() {
  tables();
  bit_bang();
  bit_bang_dce3();
  i2c_cntl();
  i2c_cntl_threads();
  dc_i2c();
  router();
  combios_buses();
  if (g_failed != 0) {
    printf("AmdRadeonI2cTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdRadeonI2cTest: all passed\n");
  return 0;
}
