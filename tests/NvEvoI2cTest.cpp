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

// Bit-banged I2C of the NvEvo unit (DisplayEvo.md 12.10, VideoBios.md "I2C (CCB) table"): CCB entries to ports on every implementation,
// the four register forms driving a pin-level I2C slave model (tests/FakeNvEvoI2c.hpp), a whole EDID read through the shared EDID reader
// (block 0 and extensions with the segment pointer), NACKs, clock stretching and its timeout, a stuck bus and its reset, the shared pad
// switched to I2C mode, and the timing of 12.10.1.
#include <stdio.h>
#include <vector>
#include "FakeNvEvoBios.hpp"
#include "FakeNvEvoI2c.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoI2c.hpp"
#include "RegisterModel.hpp"
#include "Utility/ByteBuffer.hpp"

using namespace hardware::nv_evo;
using drivertest::FakeDriverTime;
using drivertest::RegisterModel;
using hardware::II2cBus;
using namespace nvevotest;

static int g_failed;
#define CHECK(cond)                                                    \
  do {                                                                 \
    if (!(cond)) {                                                     \
      printf("FAILED line %d: %s\n", __LINE__, #cond);                 \
      ++g_failed;                                                      \
    }                                                                  \
  } while (0)

namespace {

NvEvoChip chip(uint32_t chipset) { return *nv_evo_identify_chipset(chipset); }

NvEvoCcbEntry ccb(NvEvoCcbType type, uint8_t i2c = NvEvoCcbEntry::kNone, uint8_t aux = NvEvoCcbEntry::kNone, bool shared = false, uint8_t drive = 0,
                  uint8_t sense = 0) {
  NvEvoCcbEntry e;
  e.type = type;
  e.i2c_port = i2c;
  e.aux_port = aux;
  e.shared = shared;
  e.drive = drive;
  e.sense = sense;
  return e;
}

// An EDID of `extensions` extension blocks with valid checksums.
std::vector<uint8_t> make_edid(uint32_t extensions) {
  std::vector<uint8_t> data(128 * (1 + extensions), 0);
  const uint8_t header[8] = {0x00, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0x00};
  for (int i = 0; i < 8; ++i) data[i] = header[i];
  for (size_t i = 8; i < data.size(); ++i) data[i] = static_cast<uint8_t>(i * 7 + 3);
  data[126] = static_cast<uint8_t>(extensions);
  for (uint32_t b = 0; b <= extensions; ++b) {
    uint8_t sum = 0;
    for (uint32_t i = 0; i < 127; ++i) sum = static_cast<uint8_t>(sum + data[b * 128 + i]);
    data[b * 128 + 127] = static_cast<uint8_t>(0 - sum);
  }
  return data;
}

void ports() {
  NvEvoI2cPort p;
  // NV04: CRTC indexes.
  CHECK(nv_evo_i2c_port(chip(0x20), false, ccb(NvEvoCcbType::Nv04BitBang, 0x1f, 0x1f, false, 0x3f, 0x3e), p) == NvEvoStatus::Ok);
  CHECK(p.pins == NvEvoI2cPins::Nv04Crtc && p.drive == 0x3f && p.sense == 0x3e && p.aux == NvEvoI2cPort::kNone);
  CHECK(nv_evo_i2c_port(chip(0x20), false, ccb(NvEvoCcbType::Nv4eBitBang, 0x1f, 0x1f, false, 0x50), p) == NvEvoStatus::Unsupported);
  CHECK(nv_evo_i2c_port(chip(0x20), false, ccb(NvEvoCcbType::NvioBitBang, 0), p) == NvEvoStatus::Unsupported);
  // NV4E: 0x600800 + offset; NV04 entries also on C51.
  CHECK(nv_evo_i2c_port(chip(0x4e), false, ccb(NvEvoCcbType::Nv4eBitBang, 0x1f, 0x1f, false, 0x50), p) == NvEvoStatus::Ok);
  CHECK(p.pins == NvEvoI2cPins::Nv4e && p.drive == 0x600850 && p.sense == 0x600850);
  CHECK(nv_evo_i2c_port(chip(0x4e), false, ccb(NvEvoCcbType::Nv04BitBang, 0x1f, 0x1f, false, 0x37, 0x36), p) == NvEvoStatus::Ok);
  // NV50: the ten port registers; no AUX, so a shared flag is meaningless and dropped.
  CHECK(nv_evo_i2c_port(chip(0x50), false, ccb(NvEvoCcbType::NvioBitBang, 9, 1, true), p) == NvEvoStatus::Ok);
  CHECK(p.pins == NvEvoI2cPins::Nv50 && p.drive == 0xe7b8 && !p.shared);
  CHECK(nv_evo_i2c_port(chip(0x50), false, ccb(NvEvoCcbType::NvioBitBang, 10), p) == NvEvoStatus::BadArgument);
  CHECK(nv_evo_i2c_port(chip(0x50), false, ccb(NvEvoCcbType::NvioAux, 0x1f, 0), p) == NvEvoStatus::Unsupported);
  CHECK(nv_evo_i2c_port(chip(0x50), false, ccb(NvEvoCcbType::Nv04BitBang), p) == NvEvoStatus::Unsupported);
  // G94: shared bit-bang pad and AUX entries.
  CHECK(nv_evo_i2c_port(chip(0x94), false, ccb(NvEvoCcbType::NvioBitBang, 4, 2, true), p) == NvEvoStatus::Ok);
  CHECK(p.pins == NvEvoI2cPins::Nv50 && p.drive == 0xe254 && p.shared && p.aux == 2);
  CHECK(nv_evo_i2c_port(chip(0x94), false, ccb(NvEvoCcbType::NvioBitBang, 4, 4, true), p) == NvEvoStatus::BadArgument);
  CHECK(nv_evo_i2c_port(chip(0x94), false, ccb(NvEvoCcbType::NvioAux, 0x1f, 3, true), p) == NvEvoStatus::Ok);
  CHECK(p.pins == NvEvoI2cPins::None && p.aux == 3 && p.shared);
  CHECK(nv_evo_i2c_port(chip(0x94), false, ccb(NvEvoCcbType::Pmgr, 1, 1), p) == NvEvoStatus::Unsupported);
  // GF119: 0xd014 + port * 0x20; PMGR entries.
  CHECK(nv_evo_i2c_port(chip(0xd9), false, ccb(NvEvoCcbType::NvioBitBang, 3), p) == NvEvoStatus::Ok);
  CHECK(p.pins == NvEvoI2cPins::Gf119 && p.drive == 0xd074 && p.sense == 0xd074);
  CHECK(nv_evo_i2c_port(chip(0x120), false, ccb(NvEvoCcbType::Pmgr, 5, 6), p) == NvEvoStatus::Ok);
  CHECK(p.pins == NvEvoI2cPins::Gf119 && p.drive == 0xd0b4 && p.aux == 6 && p.shared);
  CHECK(nv_evo_i2c_port(chip(0x120), false, ccb(NvEvoCcbType::Pmgr, 0x1f, 7), p) == NvEvoStatus::Ok);
  CHECK(p.pins == NvEvoI2cPins::None && p.aux == 7 && !p.shared);
  CHECK(nv_evo_i2c_port(chip(0x120), false, ccb(NvEvoCcbType::Pmgr, 2, 0x1f), p) == NvEvoStatus::Ok && p.pins == NvEvoI2cPins::Gf119 && !p.shared);
  CHECK(nv_evo_i2c_port(chip(0x120), false, ccb(NvEvoCcbType::Pmgr), p) == NvEvoStatus::NotFound);
  CHECK(nv_evo_i2c_port(chip(0x120), false, ccb(NvEvoCcbType::Pmgr, 16), p) == NvEvoStatus::BadArgument);
  CHECK(nv_evo_i2c_port(chip(0x120), false, ccb(NvEvoCcbType::Pmgr, 0, 8), p) == NvEvoStatus::BadArgument);
  CHECK(nv_evo_i2c_port(chip(0x120), false, ccb(NvEvoCcbType::Unused), p) == NvEvoStatus::NotFound);
  // GF117: no AUX, no shared pads.
  CHECK(nv_evo_i2c_port(chip(0xd7), false, ccb(NvEvoCcbType::NvioBitBang, 1, 1, true), p) == NvEvoStatus::Ok && !p.shared);
  CHECK(nv_evo_i2c_port(chip(0xd7), false, ccb(NvEvoCcbType::NvioAux, 0x1f, 0), p) == NvEvoStatus::Unsupported);
  CHECK(nv_evo_i2c_port(chip(0xd7), false, ccb(NvEvoCcbType::Pmgr, 0x1f, 0), p) == NvEvoStatus::Unsupported);
  // GSP-RM and chips without I2C.
  CHECK(nv_evo_i2c_port(chip(0x162), true, ccb(NvEvoCcbType::Pmgr, 1, 1), p) == NvEvoStatus::GspOwned);
  CHECK(nv_evo_i2c_port(chip(0x162), false, ccb(NvEvoCcbType::Pmgr, 1, 1), p) == NvEvoStatus::Ok);
  CHECK(nv_evo_i2c_port(chip(0x192), false, ccb(NvEvoCcbType::Pmgr, 1, 1), p) == NvEvoStatus::Unsupported);
  // Through the VBIOS.
  FakeNvEvoBios bios;
  bios.ccb_.push_back(ccb(NvEvoCcbType::NvioBitBang, 2));
  CHECK(nv_evo_i2c_lookup(chip(0xe4), false, bios, 0, p) == NvEvoStatus::Ok && p.drive == 0xd054);
  CHECK(nv_evo_i2c_lookup(chip(0xe4), false, bios, 1, p) == NvEvoStatus::NotFound);
}

// One EDID read through the shared reader, on a bus built from `port`.
bool read_edid(RegisterModel& bar, FakeDriverTime& time, const NvEvoChip& c, const NvEvoI2cPort& port, ByteBuffer& out) {
  NvEvoI2cBus bus(bar, time, c, port);
  if (bus.init() != NvEvoStatus::Ok) return false;
  return hardware::i2c_edid::read(bus, &out);
}

void gf119_edid() {
  RegisterModel bar("bar0", 0x1000000);
  FakeDriverTime time;
  FakeNvEvoI2cDevices devices;
  const std::vector<uint8_t> data = make_edid(3);
  FakeNvEvoEdid edid(data);
  FakeNvEvoSegment segment(edid);
  devices.add(0x50, &edid);
  devices.add(0x30, &segment);
  FakeNvEvoI2cWire wire(devices);
  attach_gf119(bar, 0xd054, wire);
  NvEvoI2cPort port;
  CHECK(nv_evo_i2c_port(chip(0xd9), false, ccb(NvEvoCcbType::NvioBitBang, 2), port) == NvEvoStatus::Ok);
  HostAllocator heap;
  ByteBuffer out(heap);
  CHECK(read_edid(bar, time, chip(0xd9), port, out));
  CHECK(out.size() == data.size());
  CHECK(out.view().equals(ConstByteView(data.data(), data.size())));
  CHECK(bar.writes_to(0xd054).front() == 7);   // the initial value: lines released, bit-bang mode
  for (uint64_t v : bar.writes_to(0xd054)) CHECK((v & 4) != 0);   // bit 2 stays set
  // Every transfer ended with a stop, and blocks 2 and 3 went through the segment pointer.
  CHECK(wire.stops_ == 4 && wire.starts_ == 4 * 2 + 2);
  uint32_t segment_writes = 0;
  for (uint8_t a : wire.addresses_) segment_writes += a == 0x60;
  CHECK(segment_writes == 2);
  // Timing: each bit has its 1 us rise and 5 us hold; nothing waited for the 2.2 ms stretch.
  CHECK(time.total_delay_us() > 4 * 130 * 9 * 7 && time.total_delay_us() < 1000000);
}

void nack_and_errors() {
  RegisterModel bar("bar0", 0x1000000);
  FakeDriverTime time;
  FakeNvEvoI2cDevices devices;
  struct Picky final : FakeNvEvoI2cDevice {
    bool write(uint8_t byte) override { return byte != 0xee; }
    uint8_t read() override { return 0x5a; }
  } picky;
  devices.add(0x22, &picky);
  FakeNvEvoI2cWire wire(devices);
  attach_gf119(bar, 0xd014, wire);
  NvEvoI2cPort port;
  CHECK(nv_evo_i2c_port(chip(0xe4), false, ccb(NvEvoCcbType::NvioBitBang, 0), port) == NvEvoStatus::Ok);
  NvEvoI2cBus bus(bar, time, chip(0xe4), port);
  CHECK(bus.init() == NvEvoStatus::Ok);
  uint8_t buffer[3] = {1, 0xee, 3};
  II2cBus::Message m{0x23, false, ByteView(buffer, 3)};
  CHECK(bus.xfer(ArrayView<const II2cBus::Message>(&m, 1)) == NvEvoStatus::NoDevice);
  CHECK(wire.stops_ == 1);
  m.address = 0x22;
  CHECK(bus.xfer(ArrayView<const II2cBus::Message>(&m, 1)) == NvEvoStatus::Nack);
  CHECK(wire.stops_ == 2);
  m.address = 0x80;
  CHECK(bus.xfer(ArrayView<const II2cBus::Message>(&m, 1)) == NvEvoStatus::BadArgument);
  CHECK(wire.stops_ == 2);
  // A read, and a probe (no data).
  m.address = 0x22;
  m.read = true;
  CHECK(bus.xfer(ArrayView<const II2cBus::Message>(&m, 1)) == NvEvoStatus::Ok);
  CHECK(buffer[0] == 0x5a && buffer[1] == 0x5a && buffer[2] == 0x5a);
  II2cBus::Message probe{0x22, false, ByteView()};
  CHECK(bus.xfer(ArrayView<const II2cBus::Message>(&probe, 1)) == NvEvoStatus::Ok);
  CHECK(bus.xfer(ArrayView<const II2cBus::Message>()) == NvEvoStatus::Ok);
  CHECK(bus.transfer(ArrayView<II2cBus::Message>(&probe, 1)));

  // Clock stretching: a slave holding SCL for a few reads is waited for; one that never lets go times out after 2.2 ms.
  wire.stretch_reads_ = 3;
  CHECK(bus.xfer(ArrayView<const II2cBus::Message>(&m, 1)) == NvEvoStatus::Ok && buffer[0] == 0x5a);
  wire.stretch_reads_ = 0;
  wire.hold_scl_forever_ = true;
  const uint64_t before = time.total_delay_us();
  CHECK(bus.xfer(ArrayView<const II2cBus::Message>(&m, 1)) == NvEvoStatus::Timeout);
  CHECK(time.total_delay_us() - before >= NvEvoI2cBus::kStretchUs);
  wire.hold_scl_forever_ = false;

  // A slave stuck in the middle of a byte holds SDA: the start sees it and reports a bus error; the 9-pulse reset frees it.
  wire.jam(0x22);
  CHECK(bus.xfer(ArrayView<const II2cBus::Message>(&m, 1)) == NvEvoStatus::BusError);
  wire.jam(0x22);
  CHECK(bus.reset_bus() == NvEvoStatus::Ok);
  CHECK(bus.xfer(ArrayView<const II2cBus::Message>(&m, 1)) == NvEvoStatus::Ok);

  // A port without pins.
  NvEvoI2cPort none;
  NvEvoI2cBus nobus(bar, time, chip(0xe4), none);
  CHECK(nobus.init() == NvEvoStatus::Unsupported && nobus.xfer(ArrayView<const II2cBus::Message>(&m, 1)) == NvEvoStatus::Unsupported &&
        nobus.reset_bus() == NvEvoStatus::Unsupported);
}

void nv50_and_shared_pad() {
  RegisterModel bar("bar0", 0x1000000);
  FakeDriverTime time;
  FakeNvEvoI2cDevices devices;
  const std::vector<uint8_t> data = make_edid(0);
  FakeNvEvoEdid edid(data);
  devices.add(0x50, &edid);
  FakeNvEvoI2cWire wire(devices);
  attach_nv50(bar, 0xe168, wire);
  NvEvoI2cPort port;
  CHECK(nv_evo_i2c_port(chip(0x94), false, ccb(NvEvoCcbType::NvioBitBang, 2, 1, true), port) == NvEvoStatus::Ok);
  bar.poke(0xe4c0 + 0x50 + 0x40, 0xffffu);
  bar.poke(0xe4c0 + 0x50 + 0x4c, 0x1u);
  HostAllocator heap;
  ByteBuffer out(heap);
  CHECK(read_edid(bar, time, chip(0x94), port, out));
  CHECK(out.size() == 128 && out.view().equals(ConstByteView(data.data(), data.size())));
  // The pad of AUX channel 1 (0xe550 / 0xe55c) was put into I2C mode before the lines moved.
  CHECK(bar.peek(0xe550) == 0xfffdu && bar.peek(0xe55c) == 0);
  CHECK(bar.wrote_in_order({{0xe550, 0xfffdu}, {0xe55c, 0}, {0xe168, 7}}));
  // NV50 writes both lines in each word (the shadow), always with bit 2.
  for (uint64_t v : bar.writes_to(0xe168)) CHECK((v & ~3u) == 4u);
}

void nv04_and_nv4e() {
  // NV04: head 0's CRTC ports, drive CR3F and sense CR3E (VBIOS port 0 defaults).
  {
    RegisterModel bar("bar0", 0x1000000);
    FakeDriverTime time;
    FakeNvEvoI2cDevices devices;
    const std::vector<uint8_t> data = make_edid(1);
    FakeNvEvoEdid edid(data);
    devices.add(0x50, &edid);
    FakeNvEvoI2cWire wire(devices);
    FakeNvEvoCrtc crtc(bar, wire, 0x3f, 0x3e);
    crtc.cr_[0x3f] = 0xc0;   // other bits of the drive register survive
    NvEvoI2cPort port;
    CHECK(nv_evo_i2c_port(chip(0x20), false, ccb(NvEvoCcbType::Nv04BitBang, 0x1f, 0x1f, false, 0x3f, 0x3e), port) == NvEvoStatus::Ok);
    HostAllocator heap;
  ByteBuffer out(heap);
    CHECK(read_edid(bar, time, chip(0x20), port, out));
    CHECK(out.size() == 256 && out.view().equals(ConstByteView(data.data(), data.size())));
    CHECK(crtc.drive_writes_ > 100 && crtc.bit0_always_);
    CHECK((crtc.cr_[0x3f] & 0xc0) == 0xc0);
  }
  // NV4E: 0x600800 + offset, SCL bit 5 (0x21 / 0x01 under mask 0x2f), SDA bit 4, sense bits 18 and 19.
  {
    RegisterModel bar("bar0", 0x1000000);
    FakeDriverTime time;
    FakeNvEvoI2cDevices devices;
    const std::vector<uint8_t> data = make_edid(0);
    FakeNvEvoEdid edid(data);
    devices.add(0x50, &edid);
    FakeNvEvoI2cWire wire(devices);
    attach_nv4e(bar, 0x600850, wire);
    bar.poke(0x600850, 0xc0000000u | 0x30u);
    NvEvoI2cPort port;
    CHECK(nv_evo_i2c_port(chip(0x4e), false, ccb(NvEvoCcbType::Nv4eBitBang, 0x1f, 0x1f, false, 0x50), port) == NvEvoStatus::Ok);
    HostAllocator heap;
  ByteBuffer out(heap);
    CHECK(read_edid(bar, time, chip(0x4e), port, out));
    CHECK(out.size() == 128 && out.view().equals(ConstByteView(data.data(), data.size())));
    for (uint64_t v : bar.writes_to(0x600850)) CHECK((v & 0xc0000001u) == 0xc0000001u);   // bit 0 always, bits outside the masks kept
  }
}

void no_monitor() {
  RegisterModel bar("bar0", 0x1000000);
  FakeDriverTime time;
  FakeNvEvoI2cDevices devices;
  FakeNvEvoI2cWire wire(devices);
  attach_gf119(bar, 0xd014, wire);
  NvEvoI2cPort port;
  CHECK(nv_evo_i2c_port(chip(0x172), false, ccb(NvEvoCcbType::Pmgr, 0, 0x1f), port) == NvEvoStatus::Ok);
  HostAllocator heap;
  ByteBuffer out(heap);
  CHECK(!read_edid(bar, time, chip(0x172), port, out));
  CHECK(wire.stops_ == hardware::i2c_edid::kTries);   // every try ended with a stop
}

}  // namespace

int main() {
  ports();
  gf119_edid();
  nack_and_errors();
  nv50_and_shared_pad();
  nv04_and_nv4e();
  no_monitor();
  if (g_failed) {
    printf("NvEvoI2cTest: %d failed\n", g_failed);
    return 1;
  }
  printf("NvEvoI2cTest: all passed\n");
  return 0;
}
