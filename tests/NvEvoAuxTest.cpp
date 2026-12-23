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

// The DP AUX channel of the NvEvo unit (DisplayEvo.md 12.11, 14.5) against the AUX channel model of tests/FakeNvEvoAux.hpp: the exact
// register sequence of one transaction on the G94 and GM200 blocks (acquire, sink check, auto-DPCD, data, control, address, reset, start,
// status, release), DPCD reads and writes in 16-byte chunks with short replies, DEFER and error retries up to 32 times, every timeout,
// no sink, a dead device, I2C over AUX with MOT and the address-only stop, an EDID read through the shared reader, the pad modes and the
// AUX interrupts.
#include <stdio.h>
#include <vector>
#include "FakeDriverTime.hpp"
#include "FakeNvEvoAux.hpp"
#include "FakeNvEvoI2c.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoAux.hpp"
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

std::vector<uint8_t> make_edid(uint32_t extensions) {
  std::vector<uint8_t> data(128 * (1 + extensions), 0);
  const uint8_t header[8] = {0x00, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0x00};
  for (int i = 0; i < 8; ++i) data[i] = header[i];
  for (size_t i = 8; i < data.size(); ++i) data[i] = static_cast<uint8_t>(i * 13 + 1);
  data[126] = static_cast<uint8_t>(extensions);
  for (uint32_t b = 0; b <= extensions; ++b) {
    uint8_t sum = 0;
    for (uint32_t i = 0; i < 127; ++i) sum = static_cast<uint8_t>(sum + data[b * 128 + i]);
    data[b * 128 + 127] = static_cast<uint8_t>(0 - sum);
  }
  return data;
}

void layout() {
  CHECK(nv_evo_aux_channels(chip(0x50)) == 0 && nv_evo_aux_channels(chip(0xa0)) == 0 && nv_evo_aux_channels(chip(0xd7)) == 0);
  CHECK(nv_evo_aux_channels(chip(0x94)) == 4 && nv_evo_aux_channels(chip(0xe4)) == 4 && nv_evo_aux_channels(chip(0x120)) == 8);
  CHECK(nv_evo_aux_channels(chip(0x192)) == 0);
  CHECK(nv_evo_aux_base(chip(0x94), 1) == 0xe510 && nv_evo_aux_base(chip(0xd9), 0) == 0xe4c0 && nv_evo_aux_base(chip(0x120), 2) == 0xd9d0);

  RegisterModel bar("bar0", 0x1000000);
  // Pad modes (12.11.3), G94 form at 0xe500 / 0xe50c + pad * 0x50.
  bar.poke(0xe550, 0xffffu);
  CHECK(nv_evo_pad_mode(bar, chip(0x94), 1, NvEvoPadMode::I2c) == NvEvoStatus::Ok);
  CHECK(bar.peek(0xe550) == 0xfffdu && bar.wrote_in_order({{0xe550, 0xfffdu}, {0xe55c, 0}}));
  CHECK(nv_evo_pad_mode(bar, chip(0x94), 1, NvEvoPadMode::Aux) == NvEvoStatus::Ok && bar.peek(0xe550) == 0x3ffeu);
  CHECK(nv_evo_pad_mode(bar, chip(0x94), 1, NvEvoPadMode::Off) == NvEvoStatus::Ok && bar.peek(0xe55c) == 1 && bar.peek(0xe550) == 0x3ffeu);
  // GM200 form at 0xd970 / 0xd97c.
  CHECK(nv_evo_pad_mode(bar, chip(0x124), 7, NvEvoPadMode::I2c) == NvEvoStatus::Ok && bar.peek(0xd970 + 7 * 0x50) == 0xc001u);
  CHECK(nv_evo_pad_mode(bar, chip(0x124), 8, NvEvoPadMode::I2c) == NvEvoStatus::BadArgument);
  CHECK(nv_evo_pad_mode(bar, chip(0xd7), 0, NvEvoPadMode::I2c) == NvEvoStatus::Unsupported);
}

void native_sequence() {
  RegisterModel bar("bar0", 0x1000000);
  FakeDriverTime time;
  FakeNvEvoAux model(bar, 0xd930, true);
  for (uint32_t i = 0; i < 0x40; ++i) model.dpcd_[i] = static_cast<uint8_t>(0x80 + i);
  bar.poke(0xd968, 0x10000u);   // auto-DPCD on
  NvEvoAux aux(bar, time, chip(0x120), 0);
  uint8_t buffer[4] = {};
  NvEvoAuxResult r;
  bar.clear_log();
  CHECK(aux.transaction(aux_request::kNativeRead, 0x10, ConstByteView(), ByteView(buffer, 4), false, r) == NvEvoStatus::Ok);
  CHECK(r.reply == aux_reply::kAck && r.bytes == 4 && r.attempts == 1);
  CHECK(buffer[0] == 0x90 && buffer[3] == 0x93);
  // The register writes, in order: request (1 in 22:20), auto-DPCD off, address, control with reset, control, control with start,
  // release (request and grant cleared), auto-DPCD on again.
  const uint32_t ctrl = 0x01000000u | 0x00100000u | 0x9000u | 3u;   // granted, requested, native read, 4 bytes
  CHECK(bar.wrote_exactly({{0xd954, 0x00100000u},
                           {0xd968, 0},
                           {0xd950, 0x10},
                           {0xd954, ctrl | 0x80000000u},
                           {0xd954, ctrl},
                           {0xd954, ctrl | 0x10000u},
                           {0xd954, 0x01009003u & ~0x00710000u},
                           {0xd968, 0x10000u}}));
  CHECK(bar.peek(0xd968) == 0x10000u);
  // DPCD reads in chunks of 16, writes too.
  uint8_t big[40] = {};
  CHECK(aux.read_dpcd(0x4, ByteView(big, 40)) == NvEvoStatus::Ok);
  for (uint32_t i = 0; i < 40; ++i) CHECK(big[i] == 0x84 + i);
  CHECK(model.log_.size() == 1 + 3 && model.log_[1].length == 16 && model.log_[3].length == 8 && model.log_[3].address == 0x24);
  uint8_t pattern[18];
  for (uint32_t i = 0; i < 18; ++i) pattern[i] = static_cast<uint8_t>(i * 3);
  CHECK(aux.write_dpcd(0x100, ConstByteView(pattern, 18)) == NvEvoStatus::Ok);
  for (uint32_t i = 0; i < 18; ++i) CHECK(model.dpcd_[0x100 + i] == i * 3);
  CHECK(model.log_.back().type == aux_request::kNativeWrite && model.log_.back().length == 2 && model.log_.back().address == 0x110);
  // A sink answering with fewer bytes: the rest is asked for again.
  model.short_reads_ = 5;
  uint8_t s[12] = {};
  const size_t before = model.log_.size();
  CHECK(aux.read_dpcd(0x0, ByteView(s, 12)) == NvEvoStatus::Ok);
  CHECK(model.log_.size() - before == 3 && s[11] == 0x8b && s[5] == 0x85);
  model.short_reads_ = 0;
  // Through IDpcdAux.
  hardware::IDpcdAux& dpcd = aux;
  uint8_t rev = 0;
  CHECK(dpcd.dpcd_read(0, ByteView(&rev, 1)) && rev == 0x80);
  CHECK(dpcd.dpcd_write(0x600, ConstByteView(&rev, 1)) && model.dpcd_[0x600] == 0x80);
  // Bad arguments.
  CHECK(aux.transaction(aux_request::kNativeRead, 0, ConstByteView(), ByteView(big, 17), false, r) == NvEvoStatus::BadArgument);
  CHECK(aux.transaction(aux_request::kNativeRead, 0x100000, ConstByteView(), ByteView(big, 1), false, r) == NvEvoStatus::BadArgument);
  CHECK(aux.transaction(aux_request::kNativeWrite, 0, ConstByteView(pattern, 1), ByteView(big, 1), false, r) == NvEvoStatus::BadArgument);
  // An address the sink does not have: NACKed (after the retries).
  CHECK(aux.read_dpcd(0x2000, ByteView(big, 1)) == NvEvoStatus::Nack);
}

void retries_and_failures() {
  RegisterModel bar("bar0", 0x1000000);
  FakeDriverTime time;
  FakeNvEvoAux model(bar, 0xe510, false);
  NvEvoAux aux(bar, time, chip(0x94), 1);
  uint8_t b[2] = {};
  NvEvoAuxResult r;
  // DEFER three times, then ACK: four attempts, 400 us apart, one acquire and one release.
  model.defers_ = 3;
  bar.clear_log();
  const uint64_t t0 = time.total_delay_us();
  CHECK(aux.transaction(aux_request::kNativeRead, 0, ConstByteView(), ByteView(b, 2), true, r) == NvEvoStatus::Ok);
  CHECK(r.reply == aux_reply::kAck && r.attempts == 4);
  CHECK(time.total_delay_us() - t0 >= 3 * NvEvoAux::kRetryDelayUs);
  uint32_t requests = 0;
  for (uint64_t v : bar.writes_to(0xe534)) requests += (v & 0x00300000u) == 0x00100000u && (v & 0x03000000u) == 0;
  CHECK(requests == 1);
  CHECK((bar.peek(0xe534) & 0x00310000u) == 0);   // released
  // Without retries a DEFER is returned as the reply.
  model.defers_ = 1;
  CHECK(aux.transaction(aux_request::kNativeRead, 0, ConstByteView(), ByteView(b, 2), false, r) == NvEvoStatus::Ok && r.reply == aux_reply::kDefer);
  // A DEFER that never ends: 32 attempts, then BusError from read_dpcd.
  model.defers_ = 100;
  CHECK(aux.read_dpcd(0, ByteView(b, 2)) == NvEvoStatus::BusError);
  CHECK(model.defers_ == 100 - NvEvoAux::kRetries);
  model.defers_ = 0;
  // Errors (status timeout bit) are retried too; a lasting one is a BusError.
  model.errors_ = 2;
  CHECK(aux.transaction(aux_request::kNativeRead, 0, ConstByteView(), ByteView(b, 2), true, r) == NvEvoStatus::Ok && r.attempts == 3);
  model.errors_ = 100;
  CHECK(aux.transaction(aux_request::kNativeRead, 0, ConstByteView(), ByteView(b, 2), true, r) == NvEvoStatus::BusError && r.attempts == 32);
  model.errors_ = 0;
  // A NACKed write.
  model.nack_writes_ = true;
  CHECK(aux.write_dpcd(0x100, ConstByteView(b, 2)) == NvEvoStatus::Nack);
  model.nack_writes_ = false;
  // No sink: refused after the acquire, released.
  model.set_sink(false);
  bar.clear_log();
  CHECK(aux.read_dpcd(0, ByteView(b, 2)) == NvEvoStatus::NoDevice);
  CHECK(model.log_.size() > 0 && (bar.peek(0xe534) & 0x00310000u) == 0);
  CHECK(bar.writes_to(0xe530).empty());   // no address written: no transaction was started
  model.set_sink(true);
  // The grant never comes: 1 ms, then the request is withdrawn.
  model.refuse_grant_ = true;
  const uint64_t t1 = time.total_delay_us();
  CHECK(aux.read_dpcd(0, ByteView(b, 2)) == NvEvoStatus::Timeout);
  CHECK(time.total_delay_us() - t1 >= NvEvoAux::kAcquireUs && (bar.peek(0xe534) & 0x00300000u) == 0);
  model.refuse_grant_ = false;
  // The channel stays busy (another transaction running): the acquire times out before requesting.
  model.stay_busy_ = true;
  bar.poke(0xe534, 0x10000u);
  bar.clear_log();
  CHECK(aux.read_dpcd(0, ByteView(b, 2)) == NvEvoStatus::Timeout);
  CHECK(bar.writes().empty());
  model.stay_busy_ = false;
  bar.poke(0xe534, 0);
  // The start bit never clears: 2 ms per attempt, a bus error after 32.
  model.busy_forever_ = true;
  CHECK(aux.transaction(aux_request::kNativeRead, 0, ConstByteView(), ByteView(b, 2), true, r) == NvEvoStatus::BusError && r.attempts == 32);
  model.busy_forever_ = false;
  bar.poke(0xe534, 0);
  // Address-only transactions do not exist on G94.
  CHECK(aux.transaction(aux_request::kI2cWrite, 0x50, ConstByteView(), ByteView(), false, r) == NvEvoStatus::Unsupported);
  // A channel past the block, chips without AUX, GSP-RM.
  NvEvoAux past(bar, time, chip(0x94), 4);
  CHECK(past.read_dpcd(0, ByteView(b, 2)) == NvEvoStatus::BadArgument);
  NvEvoAux none(bar, time, chip(0xd7), 0);
  CHECK(none.read_dpcd(0, ByteView(b, 2)) == NvEvoStatus::Unsupported);
  RegisterModel quiet("bar0", 0x1000000);
  NvEvoAux gsp(quiet, time, chip(0x162), 0, false, true);
  CHECK(gsp.read_dpcd(0, ByteView(b, 2)) == NvEvoStatus::GspOwned && quiet.writes().empty());
  // A dead device.
  RegisterModel dead("bar0", 0x1000000);
  NvEvoAux d(dead, time, chip(0x120), 0);
  dead.set_dead(true);
  CHECK(d.read_dpcd(0, ByteView(b, 2)) == NvEvoStatus::DeviceLost);
}

void auto_dpcd_and_shared_pad() {
  RegisterModel bar("bar0", 0x1000000);
  FakeDriverTime time;
  FakeNvEvoAux model(bar, 0xe4c0, false);
  // GK110: auto-DPCD at aux + 0x38; left off when it was off.
  NvEvoAux gk110(bar, time, chip(0xf0), 0, true);
  uint8_t b = 0;
  bar.poke(0xe500, 0xffffu);
  CHECK(gk110.read_dpcd(0, ByteView(&b, 1)) == NvEvoStatus::Ok);
  CHECK(bar.peek(0xe4f8) == 0 && bar.writes_to(0xe4f8).size() == 1);
  // The shared pad went to AUX mode before the channel was requested.
  CHECK(bar.peek(0xe500) == 0x3ffeu && bar.wrote_in_order({{0xe500, 0x3ffeu}, {0xe50c, 0}, {0xe4e4, 0x00100000u}}));
  // GK104: no auto-DPCD register access at all.
  bar.clear_log();
  NvEvoAux gk104(bar, time, chip(0xe4), 0);
  CHECK(gk104.read_dpcd(0, ByteView(&b, 1)) == NvEvoStatus::Ok);
  CHECK(bar.writes_to(0xe4f8).empty() && bar.read_count(0xe4f8) == 0 && bar.writes_to(0xe500).empty());
}

void i2c_over_aux() {
  RegisterModel bar("bar0", 0x1000000);
  FakeDriverTime time;
  FakeNvEvoI2cDevices devices;
  const std::vector<uint8_t> data = make_edid(3);
  FakeNvEvoEdid edid(data);
  FakeNvEvoSegment segment(edid);
  devices.add(0x50, &edid);
  devices.add(0x30, &segment);
  FakeNvEvoAux model(bar, 0xe4c0 + 2 * 0x50, false, &devices);
  NvEvoAux aux(bar, time, chip(0xd9), 2);
  HostAllocator heap;
  ByteBuffer out(heap);
  CHECK(hardware::i2c_edid::read(aux, &out));
  CHECK(out.size() == data.size() && out.view().equals(ConstByteView(data.data(), data.size())));
  // Block 0: the offset write with MOT, seven 16-byte reads with MOT, the last without.
  CHECK(model.log_.size() >= 9);
  CHECK(model.log_[0].type == (aux_request::kI2cWrite | aux_request::kMot) && model.log_[0].length == 1 && model.log_[0].address == 0x50);
  for (int i = 1; i < 8; ++i) CHECK(model.log_[i].type == (aux_request::kI2cRead | aux_request::kMot) && model.log_[i].length == 16);
  CHECK(model.log_[8].type == aux_request::kI2cRead && model.log_[8].length == 16);
  // Block 2 started with the segment pointer at 0x30.
  bool segment_seen = false;
  for (const auto& t : model.log_) segment_seen |= t.address == 0x30 && t.data.size() == 1 && t.data[0] == 1;
  CHECK(segment_seen);

  // Nobody at the address: an I2C NACK.
  uint8_t byte = 0;
  II2cBus::Message m{0x37, true, ByteView(&byte, 1)};
  CHECK(aux.i2c_xfer(ArrayView<const II2cBus::Message>(&m, 1)) == NvEvoStatus::Nack);
  // A probe: an address-only transaction without MOT (GF119+).
  II2cBus::Message probe{0x50, false, ByteView()};
  CHECK(aux.i2c_xfer(ArrayView<const II2cBus::Message>(&probe, 1)) == NvEvoStatus::Ok);
  CHECK(model.log_.back().length == 0 && model.log_.back().type == aux_request::kI2cWrite);
  // A failure after a MOT chunk: the sink's bus is released with an address-only stop.
  struct Picky final : FakeNvEvoI2cDevice {
    bool write(uint8_t v) override { return v != 0xee; }
    uint8_t read() override { return 0; }
  } picky;
  devices.add(0x22, &picky);
  uint8_t first = 1, second = 0xee;
  II2cBus::Message two[2] = {{0x22, false, ByteView(&first, 1)}, {0x22, false, ByteView(&second, 1)}};
  CHECK(aux.i2c_xfer(ArrayView<const II2cBus::Message>(two, 2)) == NvEvoStatus::Nack);
  CHECK(model.log_.back().length == 0 && (model.log_.back().type & aux_request::kMot) == 0 && model.log_.back().address == 0x22);
  // A long write is split into 16-byte chunks.
  uint8_t payload[20] = {};
  II2cBus::Message w{0x22, false, ByteView(payload, 20)};
  const size_t before = model.log_.size();
  CHECK(aux.i2c_xfer(ArrayView<const II2cBus::Message>(&w, 1)) == NvEvoStatus::Ok);
  CHECK(model.log_.size() - before == 2 && model.log_[before].length == 16 && (model.log_[before].type & aux_request::kMot) &&
        model.log_[before + 1].length == 4 && model.log_[before + 1].type == aux_request::kI2cWrite);
  // An I2C DEFER is retried.
  model.defers_ = 2;
  CHECK(aux.i2c_xfer(ArrayView<const II2cBus::Message>(&w, 1)) == NvEvoStatus::Ok);
  w.address = 0x90;
  CHECK(aux.i2c_xfer(ArrayView<const II2cBus::Message>(&w, 1)) == NvEvoStatus::BadArgument);
  // G94: no address-only transactions, so a probe cannot be sent.
  RegisterModel b2("bar0", 0x1000000);
  FakeNvEvoAux m2(b2, 0xe4c0, false, &devices);
  NvEvoAux g94(b2, time, chip(0x94), 0);
  CHECK(g94.i2c_xfer(ArrayView<const II2cBus::Message>(&probe, 1)) == NvEvoStatus::Unsupported && m2.log_.empty());
  CHECK(g94.transfer(ArrayView<II2cBus::Message>(&m, 1)) == false);
}

void interrupts() {
  // G94 to GF119: enable 0xe068, status 0xe06c.
  RegisterModel bar("bar0", 0x1000000);
  bar.define(0xe06c).write_one_to_clear();
  bar.poke(0xe06c, 0x1234u);
  NvEvoAuxInterrupts g94(bar, chip(0x94));
  CHECK(g94.init() == NvEvoStatus::Ok && bar.peek(0xe06c) == 0 && bar.writes_to(0xe068).back() == 0);
  CHECK(g94.set(1, aux_event::kPlug | aux_event::kUnplug | aux_event::kDone, true) == NvEvoStatus::Ok && bar.peek(0xe068) == 0xb0u);
  CHECK(g94.set(1, aux_event::kDone, false) == NvEvoStatus::Ok && bar.peek(0xe068) == 0x30u);
  CHECK(g94.set(4, aux_event::kPlug, true) == NvEvoStatus::BadArgument);
  CHECK(g94.set(0, 0x10, true) == NvEvoStatus::BadArgument);
  bar.poke(0xe06c, 0x00000074u);   // channel 1: IRQ (not enabled), unplug, plug... and channel 1 bit 2
  NvEvoAuxEvents ev;
  CHECK(g94.service(ev) == NvEvoStatus::Ok);
  CHECK(ev.of(1) == (aux_event::kPlug | aux_event::kUnplug) && ev.of(0) == 0 && bar.peek(0xe06c) == 0);
  CHECK(bar.writes_to(0xe06c).back() == 0x74u);
  // GK104+: enable 0xdc68, status 0xdc60, no done enable.
  RegisterModel b2("bar0", 0x1000000);
  b2.define(0xdc60).write_one_to_clear();
  NvEvoAuxInterrupts gm200(b2, chip(0x120));
  CHECK(gm200.init() == NvEvoStatus::Ok);
  CHECK(gm200.set(7, aux_event::kIrq, true) == NvEvoStatus::Ok && b2.peek(0xdc68) == 0x40000000u);
  CHECK(gm200.set(7, aux_event::kDone, true) == NvEvoStatus::Unsupported);
  b2.poke(0xdc60, 0xf0000000u);
  CHECK(gm200.service(ev) == NvEvoStatus::Ok && ev.of(7) == aux_event::kIrq && ev.any());
  // Nothing pending: nothing written.
  b2.clear_log();
  CHECK(gm200.service(ev) == NvEvoStatus::Ok && !ev.any() && b2.writes().empty());
  b2.set_dead(true);
  CHECK(gm200.service(ev) == NvEvoStatus::DeviceLost && b2.writes().empty());
  // No AUX, GSP-RM.
  NvEvoAuxInterrupts none(bar, chip(0xd7));
  CHECK(none.init() == NvEvoStatus::Unsupported);
  NvEvoAuxInterrupts gsp(bar, chip(0x162), true);
  CHECK(gsp.service(ev) == NvEvoStatus::GspOwned);
}

}  // namespace

int main() {
  layout();
  native_sequence();
  retries_and_failures();
  auto_dpcd_and_shared_pad();
  i2c_over_aux();
  interrupts();
  if (g_failed) {
    printf("NvEvoAuxTest: %d failed\n", g_failed);
    return 1;
  }
  printf("NvEvoAuxTest: all passed\n");
  return 0;
}
