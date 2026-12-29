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

// AmdPolarisDdc (VolcanicIslandsPolaris.md 12 through AtomBios.md 12.6 / 12.7 and DisplayCore.md 12.14 / 12.15): the EDID over the
// hardware I2C table and over I2C-over-AUX, the transaction pattern on the wire (MOT, the stop, chunk sizes), every retry rule of 12.14
// with its waits, a partly taken I2C write and its status polls, short reads, native DPCD reads and writes, table failures, every bit flip
// and truncation of the EDID, and four threads on separate channels. The sink is tests/FakeAmdPolarisSink.hpp.
#include <stdint.h>
#include <stdio.h>
#include <atomic>
#include <thread>
#include <vector>
#include "FakeAmdPolarisSink.hpp"
#include "FakeAmdPolarisGpu.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisDdc.hpp"

using namespace hardware;
using namespace hardware::amd_polaris;
using fakepolaris::FakeAmdPolarisSink;
using fakepolaris::make_edid;
using Reply = FakeAmdPolarisSink::Reply;

static std::atomic<int> g_failed{0};
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

constexpr uint8_t kLine = 0x91;
constexpr uint8_t kChannel = 0x90;
constexpr uint8_t kHpd = 2;

// The EDID reader keeps the blocks that checked and makes the base block's extension count (byte 126) and checksum (127) true: `bytes`
// of `want` with those two bytes as the reader rewrites them.
bool same(const ByteBuffer& got, const std::vector<uint8_t>& want, size_t bytes) {
  if (got.size() != bytes || want.size() < bytes || bytes < 128) return false;
  for (size_t i = 0; i < bytes; ++i) {
    if (i != 126 && i != 127 && got.view()[i] != want[i]) return false;
  }
  if (got.view()[126] != bytes / 128 - 1) return false;
  uint8_t sum = 0;
  for (size_t i = 0; i < 128; ++i) sum = static_cast<uint8_t>(sum + got.view()[i]);
  return sum == 0;
}

bool starts_with(const ByteBuffer& got, const std::vector<uint8_t>& want, size_t bytes) {
  if (got.size() < bytes || want.size() < bytes) return false;
  for (size_t i = 0; i < bytes; ++i) {
    if (i != 126 && i != 127 && got.view()[i] != want[i]) return false;
  }
  return true;
}

struct AuxRig {
  drivertest::FakeDriverTime time;
  fakepolaris::TestAllocator allocator;
  FakeAmdPolarisSink sink;
  AmdPolarisAuxChannel aux{sink, time, kChannel, kHpd};
  ByteBuffer out{allocator};
};

// One message as an EDID reader would pass it.
II2cBus::Message message(uint8_t address, bool read, ByteView data) {
  II2cBus::Message m;
  m.address = address;
  m.read = read;
  m.data = data;
  return m;
}

// --- DDC

void test_ddc() {
  {
    drivertest::FakeDriverTime time;
    fakepolaris::TestAllocator allocator;
    FakeAmdPolarisSink sink;
    sink.edid = make_edid(1);
    AmdPolarisDdcBus ddc(sink, kLine);
    ByteBuffer out(allocator);
    CHECK(i2c_edid::read(ddc, &out));
    CHECK(same(out, sink.edid, 256));
    // Block 0 and block 1: the offset write (1 byte) and the 128-byte read, both on the connector's line.
    const std::vector<FakeAmdPolarisSink::I2cMessage> log = sink.i2c_log();
    CHECK_EQ(log.size(), 4);
    for (const auto& m : log) CHECK_EQ(m.line, kLine);
    CHECK(!log[0].read && log[0].address == 0x50 && log[0].size == 1);
    CHECK(log[1].read && log[1].address == 0x50 && log[1].size == 128);
    CHECK(log[3].read && log[3].size == 128);
  }
  {
    // Three extensions: blocks 2 and 3 need the segment pointer, which the table's STOP would lose: refused, so only blocks 0 and 1.
    fakepolaris::TestAllocator allocator;
    FakeAmdPolarisSink sink;
    sink.edid = make_edid(3);
    AmdPolarisDdcBus ddc(sink, kLine);
    ByteBuffer out(allocator);
    CHECK(i2c_edid::read(ddc, &out));
    CHECK(same(out, sink.edid, 256));
    for (const auto& m : sink.i2c_log()) CHECK(m.address != 0x30);
    CHECK(ddc.last_error() == amd_atom::AtomError::BadArgument);
    // A segment 0 write is harmless and passes.
    uint8_t zero = 0;
    II2cBus::Message m = message(0x30, false, ByteView(&zero, 1));
    CHECK(ddc.transfer(ArrayView<II2cBus::Message>(&m, 1)));
  }
  {
    // A failing table: no EDID, the error kept.
    fakepolaris::TestAllocator allocator;
    FakeAmdPolarisSink sink;
    sink.i2c_error = amd_atom::AtomError::I2cFailed;
    AmdPolarisDdcBus ddc(sink, kLine);
    ByteBuffer out(allocator);
    CHECK(!i2c_edid::read(ddc, &out));
    CHECK(ddc.last_error() == amd_atom::AtomError::I2cFailed);
    // More messages than the bus takes.
    uint8_t b = 0;
    std::vector<II2cBus::Message> many(kChannelMaxMessages + 1, message(0x50, false, ByteView(&b, 1)));
    sink.i2c_error = amd_atom::AtomError::None;
    CHECK(!ddc.transfer(ArrayView<II2cBus::Message>(many.data(), many.size())));
    CHECK(ddc.last_error() == amd_atom::AtomError::BadArgument);
  }
}

// --- AUX: the EDID and the wire pattern

void test_aux_edid() {
  AuxRig r;
  r.sink.edid = make_edid(3, 9);
  CHECK(i2c_edid::read(r.aux, &r.out));
  CHECK(same(r.out, r.sink.edid, 512));
  CHECK(r.aux.last_failure() == AuxFailure::None);
  const std::vector<FakeAmdPolarisSink::Tx> log = r.sink.log();
  for (const auto& t : log) {
    CHECK_EQ(t.channel, kChannel);
    CHECK_EQ(t.hpd, kHpd);
    CHECK(t.size <= 16);
    CHECK(t.request < 0x8);   // I2C requests only
  }
  // Block 0: write start (MOT, no data), the offset, read start, 8 reads of 16, the stop (read, no MOT, no data).
  CHECK(log.size() >= 12);
  CHECK(log[0].request == 0x4 && log[0].address == 0x50 && log[0].size == 0);
  CHECK(log[1].request == 0x4 && log[1].size == 1 && log[1].write);
  CHECK(log[2].request == 0x5 && log[2].size == 0);
  for (uint32_t i = 3; i < 11; ++i) CHECK(log[i].request == 0x5 && log[i].size == 16);
  CHECK(log[11].request == 0x1 && log[11].address == 0x50 && log[11].size == 0);
  // Blocks 2 and 3 start with the segment pointer at 0x30.
  bool segment = false;
  for (const auto& t : log) segment |= t.address == 0x30 && t.size == 1;
  CHECK(segment);
  CHECK_EQ(r.aux.transactions(), log.size());
}

// --- AUX: the 12.14 retry rules

void test_aux_retries() {
  uint8_t byte = 0;
  {
    // 7 DEFERs, then the answer: no failure, 400 us between the attempts.
    AuxRig r;
    r.sink.script(kChannel, Reply::Defer, 7);
    CHECK(r.aux.dpcd_read(0x000, ByteView(&byte, 1)));
    CHECK_EQ(r.aux.transactions(), 8);
    CHECK_EQ(r.time.total_delay_us(), 7 * kAuxRetryWaitUs);
  }
  {
    // DEFER for ever: more than 7 retries and until 50 ms have gone.
    AuxRig r;
    r.sink.always(kChannel, Reply::Defer);
    CHECK(!r.aux.dpcd_read(0x000, ByteView(&byte, 1)));
    CHECK(r.aux.last_failure() == AuxFailure::DeferExhausted);
    CHECK(r.time.now_us() >= kAuxDeferBudgetUs);
    CHECK(r.aux.transactions() > kAuxMinDeferRetries + 1);
  }
  {
    // I2C DEFER: 7 retries pass, the 8th fails; the stop is still sent.
    AuxRig r;
    r.sink.script(kChannel, Reply::I2cDefer, 7);
    CHECK(i2c_edid::read(r.aux, &r.out));
    AuxRig f;
    f.sink.script(kChannel, Reply::I2cDefer, 8);
    II2cBus::Message m = message(0x50, false, ByteView(&byte, 1));
    CHECK(!f.aux.transfer(ArrayView<II2cBus::Message>(&m, 1)));
    CHECK(f.aux.last_failure() == AuxFailure::I2cDeferExhausted);
    const auto log = f.sink.log();
    CHECK(log.back().request == 0x0 && log.back().size == 0);   // the stop: write, no MOT
  }
  {
    // Timeouts: 3 retried (no wait: the timeout is the wait), the 4th fails.
    AuxRig r;
    r.sink.script(kChannel, Reply::Timeout, 3);
    CHECK(r.aux.dpcd_read(0x000, ByteView(&byte, 1)));
    CHECK_EQ(r.time.total_delay_us(), 0);
    AuxRig f;
    f.sink.script(kChannel, Reply::Timeout, 4);
    CHECK(!f.aux.dpcd_read(0x000, ByteView(&byte, 1)));
    CHECK(f.aux.last_failure() == AuxFailure::Timeout);
    CHECK_EQ(f.aux.transactions(), 4);
  }
  {
    // Invalid replies (both error statuses and a reserved reply code): 2 retried with 400 us waits, the 3rd fails.
    AuxRig r;
    r.sink.script(kChannel, Reply::Error, 1);
    r.sink.script(kChannel, Reply::FlagsNotZero, 1);
    CHECK(r.aux.dpcd_read(0x000, ByteView(&byte, 1)));
    CHECK_EQ(r.time.total_delay_us(), 2 * kAuxRetryWaitUs);
    AuxRig f;
    f.sink.script(kChannel, Reply::Error, 2);
    f.sink.script(kChannel, Reply::Reserved, 1);
    CHECK(!f.aux.dpcd_read(0x000, ByteView(&byte, 1)));
    CHECK(f.aux.last_failure() == AuxFailure::Invalid);
    CHECK_EQ(f.aux.transactions(), 3);
  }
  {
    // NACKs end at once; an I2C NACK inside a transfer still sends the stop, and the NACK is what is reported.
    AuxRig r;
    r.sink.script(kChannel, Reply::Nack, 1);
    CHECK(!r.aux.dpcd_read(0x000, ByteView(&byte, 1)));
    CHECK(r.aux.last_failure() == AuxFailure::Nack);
    CHECK_EQ(r.aux.transactions(), 1);
    AuxRig f;
    f.sink.script(kChannel, Reply::I2cNack, 1);
    CHECK(i2c_edid::read(f.aux, &f.out));   // one NACK: the reader's next try of block 0 gets it
    AuxRig g;
    g.sink.script(kChannel, Reply::I2cNack, 1);
    II2cBus::Message m = message(0x50, false, ByteView(&byte, 1));
    CHECK(!g.aux.transfer(ArrayView<II2cBus::Message>(&m, 1)));
    CHECK(g.aux.last_failure() == AuxFailure::I2cNack);
    const auto log = g.sink.log();
    CHECK_EQ(log.size(), 2);
    CHECK(log[1].request == 0x0 && log[1].size == 0);
    // No device at the address: the sink's I2C NACK.
    AuxRig h;
    II2cBus::Message absent = message(0x37, true, ByteView(&byte, 1));
    CHECK(!h.aux.transfer(ArrayView<II2cBus::Message>(&absent, 1)));
    CHECK(h.aux.last_failure() == AuxFailure::I2cNack);
  }
  {
    // A table that fails, and arguments the table refuses.
    AuxRig r;
    r.sink.table_error = amd_atom::AtomError::ScratchTooSmall;
    CHECK(!r.aux.dpcd_read(0x000, ByteView(&byte, 1)));
    CHECK(r.aux.last_failure() == AuxFailure::Table);
    AuxRig b;
    uint8_t two[2] = {};
    CHECK(!b.aux.dpcd_read(0xFFFFF, ByteView(two, 2)));
    CHECK(b.aux.last_failure() == AuxFailure::BadArgument);
    CHECK(!b.aux.dpcd_write(0x100000, ConstByteView(two, 1)));
    CHECK(b.aux.last_failure() == AuxFailure::BadArgument);
    II2cBus::Message wide = message(0x80, false, ByteView(two, 1));
    CHECK(!b.aux.transfer(ArrayView<II2cBus::Message>(&wide, 1)));
    CHECK(b.aux.last_failure() == AuxFailure::BadArgument);
    CHECK(!b.aux.transfer(ArrayView<II2cBus::Message>()));
  }
}

// --- AUX: partial writes and short reads

void test_aux_partial() {
  uint8_t data[3] = {0x00, 0x11, 0x22};
  {
    // Partial write with the exact sequence: the start gets a DEFER (retried), the data a Partial(1), the first status a Partial(1),
    // the second status the plain ACK that completes the write.
    AuxRig r;
    r.sink.script(kChannel, Reply::Defer, 1);
    r.sink.script(kChannel, Reply::ShortRead, 1, 0);   // the start's retry: answered normally (ShortRead has no effect on writes)
    r.sink.script(kChannel, Reply::Partial, 1, 1);
    r.sink.script(kChannel, Reply::Partial, 1, 1);
    II2cBus::Message m = message(0x50, false, ByteView(data, 3));
    CHECK(r.aux.transfer(ArrayView<II2cBus::Message>(&m, 1)));
    const auto log = r.sink.log();
    // start, start retry, data, status, status, stop
    CHECK_EQ(log.size(), 6);
    CHECK(log[2].request == 0x4 && log[2].size == 3);
    CHECK(log[3].request == 0x6 && log[3].size == 0);
    CHECK(log[4].request == 0x6 && log[4].size == 0);
    CHECK(log[5].request == 0x0 && log[5].size == 0);
    CHECK_EQ(r.time.total_delay_us(), kAuxRetryWaitUs + 2 * kAuxWriteStatusWaitUs);
  }
  {
    // A write the sink never finishes: the polls end with ShortReply.
    AuxRig r;
    r.sink.script(kChannel, Reply::ShortRead, 1, 0);   // the start, normal
    r.sink.script(kChannel, Reply::Partial, 1 + kAuxWriteStatusPolls, 0);
    II2cBus::Message m = message(0x50, false, ByteView(data, 3));
    CHECK(!r.aux.transfer(ArrayView<II2cBus::Message>(&m, 1)));
    CHECK(r.aux.last_failure() == AuxFailure::ShortReply);
  }
  {
    // A short I2C read is continued where it stopped; the EDID still reads whole.
    AuxRig r;
    r.sink.edid = make_edid(0, 3);
    // Transactions of block 0: start, offset, read start, then the first data read comes back with 5 bytes.
    r.sink.script(kChannel, Reply::ShortRead, 3, 16);
    r.sink.script(kChannel, Reply::ShortRead, 1, 5);
    CHECK(i2c_edid::read(r.aux, &r.out));
    CHECK(same(r.out, r.sink.edid, 128));
    // An I2C read that returns nothing: ShortReply.
    AuxRig f;
    f.sink.script(kChannel, Reply::ShortRead, 3, 16);
    f.sink.script(kChannel, Reply::ShortRead, 1, 0);
    uint8_t offset = 0, block[128];
    II2cBus::Message ms[2] = {message(0x50, false, ByteView(&offset, 1)), message(0x50, true, ByteView(block, 128))};
    CHECK(!f.aux.transfer(ArrayView<II2cBus::Message>(ms, 2)));
    CHECK(f.aux.last_failure() == AuxFailure::ShortReply);
  }
}

// --- AUX: native DPCD

void test_dpcd() {
  AuxRig r;
  for (uint32_t i = 0; i < r.sink.dpcd.size(); ++i) r.sink.dpcd[i] = static_cast<uint8_t>(i ^ (i >> 8));
  uint8_t caps[16] = {};
  CHECK(r.aux.dpcd_read(0x000, ByteView(caps, 16)));
  for (uint32_t i = 0; i < 16; ++i) CHECK_EQ(caps[i], r.sink.dpcd[i]);
  CHECK_EQ(r.aux.transactions(), 1);
  CHECK(r.aux.dpcd_read(0x2200, ByteView(caps, 16)));
  CHECK_EQ(caps[3], r.sink.dpcd[0x2203]);
  uint8_t big[40] = {};
  r.sink.reset_logs();
  CHECK(r.aux.dpcd_read(0x200, ByteView(big, 40)));
  auto log = r.sink.log();
  CHECK_EQ(log.size(), 3);
  CHECK(log[0].request == 0x9 && log[0].address == 0x200 && log[0].size == 16);
  CHECK(log[2].address == 0x220 && log[2].size == 8);
  for (uint32_t i = 0; i < 40; ++i) CHECK_EQ(big[i], r.sink.dpcd[0x200 + i]);
  // A 20-byte write: 11 + 9 (the transmit-size nibble), in order.
  uint8_t data[20];
  for (uint32_t i = 0; i < 20; ++i) data[i] = static_cast<uint8_t>(0xA0 + i);
  r.sink.reset_logs();
  CHECK(r.aux.dpcd_write(0x100, ConstByteView(data, 20)));
  log = r.sink.log();
  CHECK_EQ(log.size(), 2);
  CHECK(log[0].request == 0x8 && log[0].address == 0x100 && log[0].size == 11 && log[0].write);
  CHECK(log[1].address == 0x10B && log[1].size == 9);
  for (uint32_t i = 0; i < 20; ++i) CHECK_EQ(r.sink.dpcd[0x100 + i], data[i]);
  // A short native read fails.
  r.sink.script(kChannel, Reply::ShortRead, 1, 3);
  CHECK(!r.aux.dpcd_read(0x000, ByteView(caps, 16)));
  CHECK(r.aux.last_failure() == AuxFailure::ShortReply);
  // A NACK past the sink's DPCD.
  CHECK(!r.aux.dpcd_read(0x5000, ByteView(caps, 1)));
  CHECK(r.aux.last_failure() == AuxFailure::Nack);
  // Without HPD (the V1 layout byte).
  FakeAmdPolarisSink sink;
  drivertest::FakeDriverTime time;
  AmdPolarisAuxChannel no_hpd(sink, time, 0x93, amd_atom::kAuxNoHpdId);
  CHECK(no_hpd.dpcd_read(0x000, ByteView(caps, 1)));
  CHECK_EQ(sink.log()[0].hpd, amd_atom::kAuxNoHpdId);
  CHECK_EQ(sink.log()[0].channel, 0x93);
}

// --- every bit flip and truncation of the EDID

void test_edid_damage() {
  const std::vector<uint8_t> good = make_edid(1, 5);
  for (uint32_t bit = 0; bit < good.size() * 8; ++bit) {
    for (int path = 0; path < 2; ++path) {
      drivertest::FakeDriverTime time;
      fakepolaris::TestAllocator allocator;
      FakeAmdPolarisSink sink;
      sink.edid = good;
      sink.edid[bit / 8] = static_cast<uint8_t>(sink.edid[bit / 8] ^ (1u << (bit % 8)));
      AmdPolarisAuxChannel aux(sink, time, kChannel, kHpd);
      AmdPolarisDdcBus ddc(sink, kLine);
      ByteBuffer out(allocator);
      const bool ok = path == 0 ? i2c_edid::read(aux, &out) : i2c_edid::read(ddc, &out);
      if (bit < 128 * 8) {
        // Block 0 never checks; except a flip of the extension count, which still fails the checksum.
        CHECK(!ok);
      } else {
        // The extension is left out; block 0 is kept whole.
        CHECK(ok);
        CHECK(same(out, good, 128));
      }
    }
  }
  for (uint32_t bytes = 0; bytes < good.size(); bytes += 7) {
    drivertest::FakeDriverTime time;
    fakepolaris::TestAllocator allocator;
    FakeAmdPolarisSink sink;
    sink.edid.assign(good.begin(), good.begin() + bytes);   // the rest reads 0xFF
    AmdPolarisAuxChannel aux(sink, time, kChannel, kHpd);
    ByteBuffer out(allocator);
    const bool ok = i2c_edid::read(aux, &out);
    CHECK(ok == (bytes >= 128));
    if (ok) CHECK(starts_with(out, good, 128));
  }
}

// --- four threads, each on its own channel

void test_threads() {
  drivertest::FakeDriverTime time;
  FakeAmdPolarisSink sink;
  sink.edid = make_edid(3, 11);
  std::atomic<int> failures{0};
  std::vector<std::thread> threads;
  for (uint8_t n = 0; n < 4; ++n) {
    threads.emplace_back([&, n] {
      fakepolaris::TestAllocator allocator;
      AmdPolarisAuxChannel aux(sink, time, static_cast<uint8_t>(0x90 + n), n);
      AmdPolarisDdcBus ddc(sink, static_cast<uint8_t>(0x98 + n));
      for (uint32_t i = 0; i < 20; ++i) {
        ByteBuffer out(allocator);
        if (n & 1) {
          failures += !i2c_edid::read(ddc, &out) || !same(out, sink.edid, 256);
        } else {
          failures += !i2c_edid::read(aux, &out) || !same(out, sink.edid, 512);
        }
      }
    });
  }
  for (std::thread& t : threads) t.join();
  CHECK_EQ(failures.load(), 0);
}

}  // namespace

int main() {
  test_ddc();
  test_aux_edid();
  test_aux_retries();
  test_aux_partial();
  test_dpcd();
  test_edid_damage();
  test_threads();
  CHECK(aux_failure_name(AuxFailure::DeferExhausted) != nullptr);
  if (g_failed != 0) {
    printf("AmdPolarisDdcTest: %d failed\n", g_failed.load());
    return 1;
  }
  printf("AmdPolarisDdcTest: all passed\n");
  return 0;
}
