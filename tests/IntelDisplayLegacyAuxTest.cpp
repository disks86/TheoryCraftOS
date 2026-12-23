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

// The DisplayPort AUX channel (DisplayLegacy.md section 12.7) against FakeAuxSink: the channel registers and dividers of every
// platform, the control value, the data packing, the retries of the transaction (timeouts, receive errors with their wait, the second
// Lynx Point H divider, a channel that never finishes, a forbidden reply size, a dead device), native DPCD reads and writes in 16-byte
// requests with DEFER and NACK replies, I2C over AUX (the EDID through i2c_edid, short reads, a missing device, a partial write and
// the write status update, the closing request without MOT after a failure), the eDP VDD force, and argument checks.
#include <stdint.h>
#include <stdio.h>
#include <vector>
#include "FakeIntelDisplayLegacyAux.hpp"
#include "FakeIntelDisplayLegacyGmbus.hpp"
#include "FakeIntelDisplayLegacyRig.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyAux.hpp"

using namespace hardware;
using namespace hardware::intel_display_legacy;
using namespace drivertest;
using namespace intel_display_legacy_test;

static int g_failed = 0;
#define CHECK(...)                                            \
  do {                                                        \
    if (!(__VA_ARGS__)) {                                     \
      printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); \
      ++g_failed;                                             \
    }                                                         \
  } while (0)

namespace {

std::vector<uint8_t> make_edid() {
  std::vector<uint8_t> e(256, 0);
  const uint8_t header[8] = {0x00, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x00};
  for (int i = 0; i < 8; ++i) e[i] = header[i];
  for (int i = 8; i < 126; ++i) e[i] = static_cast<uint8_t>(i * 7);
  e[126] = 1;
  e[128] = 0x02;
  e[129] = 0x03;
  for (int i = 130; i < 255; ++i) e[i] = static_cast<uint8_t>(i);
  for (int block = 0; block < 2; ++block) {
    uint8_t sum = 0;
    for (int i = 0; i < 127; ++i) sum = static_cast<uint8_t>(sum + e[block * 128 + i]);
    e[block * 128 + 127] = static_cast<uint8_t>(0x100 - sum);
  }
  return e;
}

}  // namespace

static void test_channels() {
  {
    Rig rig(Platform::GM45, Pch::None, true);
    IntelDisplayLegacyAux a(rig.io, 0, 200000, 320000), b(rig.io, 1, 200000, 320000), d(rig.io, 3, 200000, 320000), e(rig.io, 4, 200000, 0);
    CHECK(!a.exists() && b.exists() && d.exists() && !e.exists());
    CHECK(b.control_address() == 0x64110 && d.control_address() == 0x64310);
    CHECK(b.divider_count() == 1 && b.divider(0) == 100 && b.divider(1) == 0);
    CHECK(b.control_value(5, 100) == (0x80000000u | 0x40000000u | 0x10000000u | 0x02000000u | 5u << 20 | 3u << 16 | 100u));
  }
  {
    Rig rig(Platform::IvyBridge, Pch::CougarPoint, true);
    IntelDisplayLegacyAux a(rig.io, 0, 125000, 450000), c(rig.io, 2, 125000, 450000);
    CHECK(a.control_address() == 0x64010 && a.divider(0) == 225);
    CHECK(c.control_address() == 0xE4210 && c.divider(0) == 63);
  }
  {
    Rig rig(Platform::Haswell, Pch::LynxPointH);
    IntelDisplayLegacyAux a(rig.io, 0, 125000, 540000), b(rig.io, 1, 125000, 540000);
    CHECK(a.control_address() == 0x64010 && a.divider(0) == 270 && a.divider_count() == 1);
    CHECK(b.control_address() == 0x64110 && b.divider_count() == 2 && b.divider(0) == 63 && b.divider(1) == 72);
    CHECK((b.control_value(4, 63) & 0x0C000000u) == 0);   // 400 us
  }
  {
    Rig rig(Platform::Haswell, Pch::LynxPointLp, true, true);
    IntelDisplayLegacyAux b(rig.io, 1, 24000, 450000);
    CHECK(b.divider_count() == 1 && b.divider(0) == 12);
  }
  {
    Rig rig(Platform::Broadwell, Pch::LynxPointLp, true, true);
    IntelDisplayLegacyAux b(rig.io, 1, 24000, 450000);
    CHECK((b.control_value(4, 12) & 0x0C000000u) == 0x04000000u);   // 600 us
  }
  {
    Rig rig(Platform::Valleyview);
    IntelDisplayLegacyAux b(rig.io, 1, 200000, 0), d(rig.io, 3, 200000, 0), a(rig.io, 0, 200000, 0);
    CHECK(b.exists() && !d.exists() && !a.exists() && b.control_address() == 0x1E4110 && b.divider(0) == 100);
    Rig chv(Platform::Cherryview);
    IntelDisplayLegacyAux cd(chv.io, 3, 200000, 0);
    CHECK(cd.exists() && cd.control_address() == 0x1E4310);
  }
  {
    Rig rig(Platform::I945G);
    IntelDisplayLegacyAux b(rig.io, 1, 200000, 0);
    CHECK(!b.exists() && b.control_address() == 0);
    uint8_t buf[2];
    CHECK(b.dpcd_read_status(0, ByteView(buf, 2)) == AuxStatus::InvalidArgument);
  }
  {
    Rig rig(Platform::G45);
    IntelDisplayLegacyAux b(rig.io, 1, 0, 0);   // no clock
    CHECK(!b.exists());
  }
}

static void test_transaction() {
  Rig rig(Platform::G45);
  FakeAuxSink sink(rig.mmio, 0x64110);
  IntelDisplayLegacyAux aux(rig.io, 1, 200000, 0);
  sink.set_dpcd(0, {0x12, 0x0A, 0x84, 0x01, 0x00, 0x01});

  // A raw native read of 6 bytes: header 90 00 00 05, reply 00 + data.
  const uint8_t tx[4] = {0x90, 0x00, 0x00, 0x05};
  uint8_t rx[7] = {};
  uint32_t got = 0;
  CHECK(aux.transact(ConstByteView(tx, 4), ByteView(rx, 7), &got) == AuxStatus::Ok);
  CHECK(got == 7 && rx[0] == 0 && rx[1] == 0x12 && rx[2] == 0x0A && rx[6] == 0x01);
  CHECK(rig.mmio.writes_to(0x64114).size() >= 1 && rig.mmio.writes_to(0x64114)[0] == 0x90000005u);
  CHECK(sink.requests().back().control == aux.control_value(4, 100));
  // The status write-back clears DONE.
  CHECK((rig.mmio.peek(0x64110) & 0x40000000u) == 0);

  // A smaller receive buffer: only that much is copied, the reported size is the hardware's.
  uint8_t small[3] = {};
  CHECK(aux.transact(ConstByteView(tx, 4), ByteView(small, 3), &got) == AuxStatus::Ok && got == 7 && small[2] == 0x0A);

  // Timeouts: four retried, the fifth attempt succeeds.
  sink.queue(FakeAuxSink::Fault::Timeout, 4);
  sink.clear_requests();
  const uint32_t before = sink.transactions();
  CHECK(aux.transact(ConstByteView(tx, 4), ByteView(rx, 7), &got) == AuxStatus::Ok);
  CHECK(sink.transactions() - before == 5);
  // Five: Timeout.
  sink.queue(FakeAuxSink::Fault::Timeout, 5);
  CHECK(aux.transact(ConstByteView(tx, 4), ByteView(rx, 7), &got) == AuxStatus::Timeout && got == 0);
  // A receive error waits 400 to 500 us before the next attempt.
  sink.queue(FakeAuxSink::Fault::ReceiveError, 1);
  uint64_t t0 = rig.time.now_us();
  CHECK(aux.transact(ConstByteView(tx, 4), ByteView(rx, 7), &got) == AuxStatus::Ok);
  CHECK(rig.time.now_us() - t0 >= 400);
  sink.queue(FakeAuxSink::Fault::ReceiveError, 5);
  CHECK(aux.transact(ConstByteView(tx, 4), ByteView(rx, 7), &got) == AuxStatus::ReceiveError);
  // A reply size of 0.
  sink.queue(FakeAuxSink::Fault::ZeroSize, 1);
  CHECK(aux.transact(ConstByteView(tx, 4), ByteView(rx, 7), &got) == AuxStatus::Protocol);
  // A channel that never finishes: 10 ms per attempt, then Busy; the next call finds it busy (three reads 1 ms apart).
  sink.queue(FakeAuxSink::Fault::NeverDone, 1);
  t0 = rig.time.now_us();
  CHECK(aux.transact(ConstByteView(tx, 4), ByteView(rx, 7), &got) == AuxStatus::Busy);
  CHECK(rig.time.now_us() - t0 >= 5 * 10000);
  t0 = rig.time.now_us();
  const size_t ctl_writes = rig.mmio.writes_to(0x64110).size();
  CHECK(aux.transact(ConstByteView(tx, 4), ByteView(rx, 7), &got) == AuxStatus::Busy);
  CHECK(rig.mmio.writes_to(0x64110).size() == ctl_writes && rig.time.now_us() - t0 >= 3000);
  sink.release_busy();
  CHECK(aux.transact(ConstByteView(tx, 4), ByteView(rx, 7), &got) == AuxStatus::Ok);
  // Bad sizes.
  const uint8_t big[21] = {};
  CHECK(aux.transact(ConstByteView(big, 21), ByteView(rx, 7), &got) == AuxStatus::InvalidArgument);
  CHECK(aux.transact(ConstByteView(), ByteView(rx, 7), &got) == AuxStatus::InvalidArgument);
  // A device that went away.
  rig.mmio.set_dead(true);
  CHECK(aux.transact(ConstByteView(tx, 4), ByteView(rx, 7), &got) == AuxStatus::DeviceGone);
  rig.mmio.set_dead(false);
}

static void test_second_divider() {
  Rig rig(Platform::Haswell, Pch::LynxPointH);
  FakeAuxSink sink(rig.mmio, 0x64210);
  IntelDisplayLegacyAux aux(rig.io, 2, 125000, 540000);
  sink.queue(FakeAuxSink::Fault::Timeout, 5);
  uint8_t out[1] = {};
  const uint8_t tx[4] = {0x90, 0x00, 0x00, 0x00};
  uint8_t rx[2] = {};
  uint32_t got = 0;
  CHECK(aux.transact(ConstByteView(tx, 4), ByteView(rx, 2), &got) == AuxStatus::Ok);
  const auto& r = sink.requests();
  CHECK(!r.empty() && (r.back().control & 0x7FFu) == 72);
  (void)out;
}

static void test_dpcd() {
  Rig rig(Platform::IvyBridge, Pch::CougarPoint);
  FakeAuxSink sink(rig.mmio, 0xE4110);
  IntelDisplayLegacyAux aux(rig.io, 1, 125000, 400000);
  for (uint32_t i = 0; i < 40; ++i) sink.set_dpcd(0x100 + i, {static_cast<uint8_t>(i + 1)});

  uint8_t buf[20] = {};
  CHECK(aux.dpcd_read_status(0x100, ByteView(buf, 20)) == AuxStatus::Ok);
  CHECK(buf[0] == 1 && buf[15] == 16 && buf[16] == 17 && buf[19] == 20);
  CHECK(sink.requests().size() == 2 && sink.requests()[0].length == 16 && sink.requests()[1].address == 0x110 &&
        sink.requests()[1].length == 4 && sink.requests()[0].request == 0x9);

  // Write: 18 bytes in two requests.
  uint8_t data[18];
  for (uint32_t i = 0; i < 18; ++i) data[i] = static_cast<uint8_t>(0xA0 + i);
  sink.clear_requests();
  CHECK(aux.dpcd_write(0x200, ConstByteView(data, 18)));
  CHECK(sink.dpcd(0x200) == 0xA0 && sink.dpcd(0x211) == 0xB1 && sink.requests().size() == 2 && sink.requests()[0].request == 0x8 &&
        sink.requests()[0].data.size() == 16 && sink.requests()[1].data.size() == 2);

  // DEFER three times, then the answer; 500 us between.
  sink.queue(FakeAuxSink::Fault::NativeDefer, 3);
  const uint64_t t0 = rig.time.now_us();
  CHECK(aux.dpcd_read(0x100, ByteView(buf, 1)) && buf[0] == 1);
  CHECK(rig.time.now_us() - t0 >= 1500);
  // Always DEFER: Defer after 32 tries.
  sink.queue(FakeAuxSink::Fault::NativeDefer, 40);
  sink.clear_requests();
  CHECK(aux.dpcd_read_status(0x100, ByteView(buf, 1)) == AuxStatus::Defer && sink.requests().size() == 32);
  sink.clear_faults();
  // NACK: at once.
  sink.queue(FakeAuxSink::Fault::NativeNack, 1);
  sink.clear_requests();
  CHECK(aux.dpcd_read_status(0x100, ByteView(buf, 1)) == AuxStatus::Nack && sink.requests().size() == 1);
  // A transport failure of a whole transaction is retried at this level too.
  sink.queue(FakeAuxSink::Fault::Timeout, 5);
  CHECK(aux.dpcd_read_status(0x101, ByteView(buf, 1)) == AuxStatus::Ok && buf[0] == 2);
  // Message checks.
  uint8_t reply = 0;
  uint32_t count = 0;
  uint8_t too_long[17] = {};
  CHECK(aux.message(aux::kNativeRead, 0, ConstByteView(), ByteView(too_long, 17), &reply, &count) == AuxStatus::InvalidArgument);
  CHECK(aux.message(aux::kNativeRead, 0x100000, ConstByteView(), ByteView(buf, 1), &reply, &count) == AuxStatus::InvalidArgument);
  CHECK(aux.dpcd_read_status(0xFFFFF, ByteView(buf, 2)) == AuxStatus::InvalidArgument);
  CHECK(aux.dpcd_read_status(0x100, ByteView()) == AuxStatus::InvalidArgument);
  CHECK(aux.message(aux::kNativeRead, 0x10F, ConstByteView(), ByteView(buf, 2), &reply, &count) == AuxStatus::Ok && count == 2 &&
        buf[0] == 16 && buf[1] == 17 && reply == 0);
  // Address bits 19:16 go in the low nibble of byte 0.
  sink.clear_requests();
  CHECK(aux.dpcd_read(0x70000, ByteView(buf, 1)));
  CHECK(sink.requests()[0].address == 0x70000);
  CHECK(rig.mmio.writes_to(0xE4114).back() == 0x97000000u);
}

static void test_i2c() {
  Rig rig(Platform::Cherryview);
  FakeAuxSink sink(rig.mmio, 0x1E4210);
  IntelDisplayLegacyAux aux(rig.io, 2, 200000, 0);
  const std::vector<uint8_t> edid = make_edid();
  sink.add_i2c(0x50, edid);

  HostAllocator heap;
  ByteBuffer out(heap);
  CHECK(aux.read_edid(&out));
  CHECK(out.size() == 256 && out.view().equals(ConstByteView(edid.data(), 256)));
  CHECK(!sink.i2c_open());
  // Every data request had MOT, the last request was a bare address without it.
  const auto& r = sink.requests();
  CHECK(!r.empty() && (r.back().request & 0x4) == 0 && r.back().length == 0);
  bool data_with_mot = true;
  for (const auto& q : r) {
    if (q.length != 0) data_with_mot = data_with_mot && (q.request & 0x4) != 0;
  }
  CHECK(data_with_mot);

  // Short reads: still the whole EDID.
  sink.set_short_reads(5);
  out.clear();
  CHECK(aux.read_edid(&out) && out.size() == 256);
  sink.set_short_reads(16);

  // I2C DEFER retried.
  sink.queue(FakeAuxSink::Fault::None, 1);   // the opening bare address
  sink.queue(FakeAuxSink::Fault::I2cDefer, 2);
  uint8_t offset = 0;
  uint8_t block[4] = {};
  II2cBus::Message msgs[2];
  msgs[0].address = 0x50;
  msgs[0].data = ByteView(&offset, 1);
  msgs[1].address = 0x50;
  msgs[1].read = true;
  msgs[1].data = ByteView(block, 4);
  CHECK(aux.i2c_transfer(ArrayView<II2cBus::Message>(msgs, 2)) == AuxStatus::Ok);
  CHECK(block[0] == 0x00 && block[1] == 0xFF);

  // Nobody at the address: NACK, and the transaction is still closed.
  msgs[0].address = 0x37;
  sink.clear_requests();
  CHECK(aux.i2c_transfer(ArrayView<II2cBus::Message>(msgs, 1)) == AuxStatus::Nack);
  CHECK(!sink.i2c_open() && (sink.requests().back().request & 0x4) == 0);

  // A partial write: the write status update follows until every byte is taken.
  sink.add_i2c(0x37, {0x6E});
  uint8_t ddc_ci[3] = {0x51, 0x81, 0xB1};
  msgs[0].data = ByteView(ddc_ci, 3);
  sink.clear_requests();
  sink.queue(FakeAuxSink::Fault::None, 1);
  sink.queue(FakeAuxSink::Fault::PartialWrite, 1);
  CHECK(aux.transfer(ArrayView<II2cBus::Message>(msgs, 1)));
  bool status_update = false;
  for (const auto& q : sink.requests()) status_update = status_update || (q.request & 0x3) == 0x2;
  CHECK(status_update);

  // Native NACK during I2C: fails at once.
  sink.queue(FakeAuxSink::Fault::NativeNack, 1);
  CHECK(aux.i2c_transfer(ArrayView<II2cBus::Message>(msgs, 1)) == AuxStatus::Nack);
  // Bad arguments.
  CHECK(aux.i2c_transfer(ArrayView<II2cBus::Message>()) == AuxStatus::InvalidArgument);
  msgs[0].address = 0x80;
  CHECK(aux.i2c_transfer(ArrayView<II2cBus::Message>(msgs, 1)) == AuxStatus::InvalidArgument);
}

static void test_edp_vdd() {
  Rig rig(Platform::IvyBridge, Pch::CougarPoint, true);
  FakeAuxSink sink(rig.mmio, 0x64010);
  IntelDisplayLegacyPps pps(rig.io, 0);
  IntelDisplayLegacyAux aux(rig.io, 0, 125000, 400000, &pps);
  uint8_t b[1] = {};
  CHECK(aux.dpcd_read(0, ByteView(b, 1)));
  CHECK((rig.mmio.peek(0xC7204) & 0x8u) != 0);
  // VDD forced before the first AUX write.
  const auto w = rig.mmio.writes();
  size_t vdd = w.size(), first_aux = w.size();
  for (size_t i = 0; i < w.size(); ++i) {
    if (w[i].offset == 0xC7204 && vdd == w.size()) vdd = i;
    if (w[i].offset == 0x64010 && first_aux == w.size()) first_aux = i;
  }
  CHECK(vdd < first_aux);
  // Once on, not forced again.
  const size_t pp_writes = rig.mmio.writes_to(0xC7204).size();
  CHECK(aux.dpcd_read(0, ByteView(b, 1)));
  CHECK(rig.mmio.writes_to(0xC7204).size() == pp_writes);
}

int main() {
  test_channels();
  test_transaction();
  test_second_divider();
  test_dpcd();
  test_i2c();
  test_edp_vdd();
  if (g_failed != 0) {
    printf("IntelDisplayLegacyAuxTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelDisplayLegacyAuxTest: all passed\n");
  return 0;
}
