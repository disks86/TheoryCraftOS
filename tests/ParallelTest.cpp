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

// Host-side tests for the parallel port driver against a fake printer on a fake SPP adapter: detection, compatibility mode output (order,
// strobe timing, Busy back-pressure, a peripheral that never answers), the reset pulse, auto feed, the status lines, and IEEE 1284
// negotiation with nibble mode reads and the Device ID (accepted, refused, and peripherals that stop answering halfway), and the system list.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <string>
#include <vector>
#include "Hardware/ParallelPort/PcParallelPort.hpp"
#include "Hardware/ParallelPort/SystemParallelPorts.hpp"

using namespace hardware;

struct TestAllocator final : allocators::IAllocator {
  int live = 0;
  bool fail = false;
  struct Header { uint64_t size; uint64_t pad; };
  void* allocate(uint64_t size) override {
    if (fail) return nullptr;
    Header* h = static_cast<Header*>(malloc(sizeof(Header) + size));
    if (!h) return nullptr;
    h->size = size;
    ++live;
    return h + 1;
  }
  void* allocate_aligned(uint64_t size, uint64_t) override { return allocate(size); }
  void deallocate(void* p) override {
    if (!p) return;
    --live;
    free(static_cast<Header*>(p) - 1);
  }
};

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

typedef std::vector<uint8_t> Bytes;


// --- A fake printer on a fake SPP adapter ------------------------------------------------------------
//
// Time passes only in delay_us() (and when a test moves `now` on). Control register bits: 1 strobe, 2 autofd, 4 nInit (not inverted),
// 8 selectin. Status register: line levels, Busy inverted in bit 7.

struct FakePrinter final : ISerialPortIo, IParallelPortTiming {
  explicit FakePrinter(uint16_t b) : base(b) {}
  uint16_t base;
  // The adapter.
  bool present = true, data_floats = false;
  uint8_t data = 0, control = 0xCC;
  uint64_t now = 0, data_written_at = 0;
  // The printer in compatibility mode.
  bool offline_busy = false;           // busy (not taking anything) for as long as this is set
  bool stuck_after_strobe = false;     // goes busy at the first byte and never comes back
  bool deaf = false;                   // shows nothing at all for a strobe
  bool paper_out = false, error = false, offline = false;
  uint64_t busy_us = 3, ack_us = 5;    // after a strobe: Busy for this long, then nAck low for this long
  bool strobing = false, strobed_once = false;
  uint64_t strobe_at = 0, done_at = 0;
  bool done_set = false;
  Bytes received;
  std::vector<uint8_t> control_at_strobe;
  uint64_t min_setup = ~0ull, min_strobe_width = ~0ull;
  int strobes_while_busy = 0;
  // Reset.
  uint64_t init_low_at = 0;
  std::vector<uint64_t> reset_pulses;
  bool selectin_during_reset = true;
  // IEEE 1284.
  bool ieee1284 = true, has_device_id = true, hang_event6 = false, hang_terminate = false;
  int stall_at = -1;                   // stops answering HostBusy at this byte of the reverse data
  Bytes reverse_data, device_id;
  enum class Phase { Compat, NegRequested, Reverse, Rejected, Hung, Terminating, TermAck } phase = Phase::Compat;
  uint8_t ext = 0;
  bool neg_strobed = false, presenting = false;
  int half = 0;
  size_t pos = 0;
  const Bytes* source = nullptr;
  bool l_busy = false, l_nack = true, l_perror = false, l_select = true, l_nfault = true;   // the lines outside compatibility mode
  int negotiations = 0, terminations = 0;

  void delay_us(uint32_t us) override { now += us; }

  bool compat_busy() const {
    if (offline_busy || (stuck_after_strobe && strobed_once)) return true;
    return strobing || (done_set && now < done_at);
  }
  bool compat_ack() const { return done_set && !strobing && now >= done_at && now < done_at + ack_us; }

  uint8_t status_register() const {
    bool busy, nack, perror, select, nfault;
    if (phase == Phase::Compat) {
      busy = compat_busy();
      nack = !compat_ack();
      perror = paper_out;
      select = !offline;
      nfault = !error;
    } else {
      busy = l_busy, nack = l_nack, perror = l_perror, select = l_select, nfault = l_nfault;
    }
    return static_cast<uint8_t>(0x07 | (nfault ? 0x08 : 0) | (select ? 0x10 : 0) | (perror ? 0x20 : 0) | (nack ? 0x40 : 0) | (busy ? 0 : 0x80));
  }

  uint8_t read8(uint16_t port) override {
    if (!present) return 0xFF;
    switch (port - base) {
      case 0: return data_floats ? 0xFF : data;
      case 1: return status_register();
      case 2: return static_cast<uint8_t>(control | 0xC0);
    }
    return 0xFF;
  }

  void set_data_available() {
    const bool more = source && pos < source->size();
    l_nfault = !more;   // nDataAvail: low while there is data
    l_perror = !more;   // AckDataReq follows it
    l_busy = false;
  }
  void put_nibble() {
    const uint8_t n = static_cast<uint8_t>(((*source)[pos] >> (4 * half)) & 0x0F);
    l_nfault = n & 1;
    l_select = n & 2;
    l_perror = n & 4;
    l_busy = n & 8;
    l_nack = false;
    presenting = true;
  }
  void start_termination() {
    ++terminations;
    phase = Phase::Terminating;
    l_busy = true;
    if (!hang_terminate) l_nack = false;   // Event 24
  }
  void back_to_compat() {
    phase = Phase::Compat;
    l_busy = false, l_nack = true, l_perror = false, l_select = true, l_nfault = true;
    done_set = false;
  }

  void write8(uint16_t port, uint8_t value) override {
    if (!present) return;
    const uint16_t off = port - base;
    if (off == 0) {
      data = value;
      data_written_at = now;
      return;
    }
    if (off != 2) return;
    const uint8_t old = control;
    control = value;
    const bool strobe = value & 1, autofd = value & 2, init = value & 4, selin = value & 8;
    const bool old_strobe = old & 1;
    if (!init && (old & 4)) init_low_at = now;
    if (!init) {
      selectin_during_reset &= selin;
      back_to_compat();
      strobing = false;
      return;
    }
    if (init && !(old & 4)) reset_pulses.push_back(now - init_low_at);
    switch (phase) {
      case Phase::Compat:
        if (!selin && autofd && !strobe) {   // Event 1: a negotiation request
          if (!ieee1284) return;
          ++negotiations;
          phase = Phase::NegRequested;
          ext = data;
          neg_strobed = false;
          l_nack = false, l_perror = true, l_select = true, l_nfault = true, l_busy = false;   // Event 2
          return;
        }
        if (!selin) return;
        if (strobe && !old_strobe) {
          if (deaf) return;
          if (compat_busy()) ++strobes_while_busy;
          received.push_back(data);
          control_at_strobe.push_back(value);
          const uint64_t setup = now - data_written_at;
          if (setup < min_setup) min_setup = setup;
          strobing = true;
          strobed_once = true;
          strobe_at = now;
          done_set = false;
        } else if (!strobe && old_strobe && strobing) {
          strobing = false;
          const uint64_t width = now - strobe_at;
          if (width < min_strobe_width) min_strobe_width = width;
          done_at = now + busy_us;
          done_set = true;
        }
        return;
      case Phase::NegRequested:
        if (selin) { start_termination(); return; }
        if (strobe) neg_strobed = true;
        if (neg_strobed && !strobe && !autofd) {   // Event 4
          if (hang_event6) { phase = Phase::Hung; return; }
          const bool accepted = ext == 0x00 || (ext == 0x04 && has_device_id);
          source = ext == 0x04 ? &device_id : &reverse_data;
          pos = 0;
          half = 0;
          presenting = false;
          l_select = ext != 0x00 && accepted;   // XFlag (low for nibble mode)
          if (accepted) {
            set_data_available();
            phase = Phase::Reverse;
          } else {
            l_nfault = true;
            phase = Phase::Rejected;
          }
          l_nack = true;   // Event 6
        }
        return;
      case Phase::Reverse:
        if (selin) { start_termination(); return; }
        if (autofd && !presenting) {
          if (pos >= source->size() || static_cast<int>(pos) == stall_at) return;   // (no answer)
          put_nibble();
        } else if (!autofd && presenting) {
          presenting = false;
          l_nack = true;
          if (half == 1) {
            half = 0;
            ++pos;
            set_data_available();
          } else {
            half = 1;
          }
        }
        return;
      case Phase::Rejected:
      case Phase::Hung:
        if (selin) start_termination();
        return;
      case Phase::Terminating:
        if (autofd && !hang_terminate) { l_nack = true; phase = Phase::TermAck; }   // Event 27
        return;
      case Phase::TermAck:
        if (!autofd) back_to_compat();
        return;
    }
  }
};

static std::string as_string(const Bytes& b) { return std::string(b.begin(), b.end()); }

// --- Detection ---------------------------------------------------------------------------------------

static void test_detection() {
  TestAllocator a;
  {
    FakePrinter none(PcParallelPort::kLpt1);
    none.present = false;
    PcParallelPort p(a, none, none, PcParallelPort::kLpt1, "LPT1");
    CHECK(!p.initialize() && !p.present() && !p.open() && p.status() == 0);
    uint32_t got = 7;
    uint8_t buf[4];
    CHECK(p.read(ByteView(buf), &got) == ParallelResult::NoDevice && got == 0);
    ByteBuffer id(a);
    CHECK(p.read_device_id(&id) == ParallelResult::NoDevice && id.size() == 0);
  }
  {
    FakePrinter floating(PcParallelPort::kLpt1);
    floating.data_floats = true;   // the control register answers, the data lines do not hold
    PcParallelPort p(a, floating, floating, PcParallelPort::kLpt1);
    CHECK(!p.initialize());
  }
  {
    FakePrinter f(PcParallelPort::kLpt2);
    PcParallelPort p(a, f, f, PcParallelPort::kLpt2, "LPT2");
    CHECK(p.initialize() && p.present() && p.base() == 0x278 && !p.is_open() && strcmp(p.name(), "LPT2") == 0);
    CHECK((f.control & 0x0F) == 0x0C && f.data == 0);   // left idle: nInit high, nSelectIn asserted, no strobe, no auto feed
    CHECK(p.write(text_bytes("x")) == 0 && p.bytes_writable() == 0 && f.received.empty());   // closed: nothing moves
    CHECK(p.open() && !p.open() && p.is_open() && p.bytes_writable() == PcParallelPort::kQueueBytes);
    p.close();
    CHECK(!p.is_open() && p.open());
  }
  {
    FakePrinter f(PcParallelPort::kLpt1);
    a.fail = true;
    PcParallelPort p(a, f, f, PcParallelPort::kLpt1);
    CHECK(!p.initialize() && !p.present());
    a.fail = false;
  }
  CHECK(a.live == 0);
}

// --- Compatibility mode output -----------------------------------------------------------------------

static void run_until_sent(PcParallelPort& p, FakePrinter& f, int rounds = 100000) {
  for (int i = 0; i < rounds && p.transmit_pending(); ++i) {
    p.poll();
    f.now += 10;
  }
}

static void test_output() {
  TestAllocator a;
  FakePrinter f(PcParallelPort::kLpt1);
  PcParallelPort p(a, f, f, PcParallelPort::kLpt1);
  CHECK(p.initialize() && p.open());
  CHECK(p.write(text_bytes("Hello, printer\r\n")) == 16);
  run_until_sent(p, f);
  CHECK(as_string(f.received) == "Hello, printer\r\n" && !p.transmit_pending());
  CHECK(f.min_setup >= 1 && f.min_strobe_width >= 1 && f.strobes_while_busy == 0);   // >= 0.5 us setup and strobe, never strobed while busy
  CHECK(p.statistics().bytes_sent == 16 && p.statistics().timeouts == 0);

  // Many bytes in order, through a full queue.
  Bytes big(6000);
  for (size_t i = 0; i < big.size(); ++i) big[i] = static_cast<uint8_t>(i * 7 + i / 256);
  f.received.clear();
  size_t offered = 0;
  for (int round = 0; round < 100000 && offered < big.size(); ++round) {
    offered += p.write(ConstByteView(big.data() + offered, big.size() - offered));
    p.poll();
    f.now += 10;
  }
  run_until_sent(p, f);
  CHECK(offered == big.size() && f.received == big && f.strobes_while_busy == 0);

  // A write takes only what fits.
  f.offline_busy = true;
  Bytes fill(PcParallelPort::kQueueBytes + 100, 'z');
  CHECK(p.write(ConstByteView(fill.data(), fill.size())) == PcParallelPort::kQueueBytes && p.bytes_writable() == 0);
  p.discard_output();
  CHECK(!p.transmit_pending() && p.bytes_writable() == PcParallelPort::kQueueBytes);
  f.offline_busy = false;
  p.shutdown();
  CHECK(a.live == 0 && !p.present() && !p.open());
}

static void test_busy_and_timeouts() {
  TestAllocator a;
  FakePrinter f(PcParallelPort::kLpt1);
  PcParallelPort p(a, f, f, PcParallelPort::kLpt1);
  CHECK(p.initialize() && p.open());

  // A busy printer gets nothing; the bytes wait and nothing counts as a timeout.
  f.offline_busy = true;
  CHECK(p.write(text_bytes("ABC")) == 3);
  for (int i = 0; i < 50; ++i) p.poll();
  CHECK(f.received.empty() && p.transmit_pending() && p.statistics().timeouts == 0);
  CHECK(p.status() & ParallelStatus::kBusy);
  f.offline_busy = false;
  run_until_sent(p, f);
  CHECK(as_string(f.received) == "ABC");

  // A slow printer (busy longer than a poll waits) takes one byte per round, the rest next time.
  f.received.clear();
  f.busy_us = 5000;
  CHECK(p.write(text_bytes("xyz")) == 3);
  CHECK(f.received.size() == 1 && p.transmit_pending());   // (write() started the first one)
  p.poll();
  CHECK(f.received.size() == 1);   // still busy
  f.now += 5000;
  p.poll();
  CHECK(f.received.size() == 2);
  f.now += 5000;
  p.poll();
  CHECK(as_string(f.received) == "xyz" && !p.transmit_pending() && p.statistics().timeouts == 0);
  f.busy_us = 3;
  f.now += 10000;

  // A printer that went busy for good: the byte it took is sent, the rest stay queued, no timeout.
  f.received.clear();
  f.strobed_once = false;
  f.stuck_after_strobe = true;
  CHECK(p.write(text_bytes("12")) == 2);
  for (int i = 0; i < 30; ++i) p.poll();
  CHECK(as_string(f.received) == "1" && p.transmit_pending() && p.statistics().timeouts == 0);
  p.discard_output();
  f.stuck_after_strobe = false;
  f.strobed_once = false;

  // Nothing answers a strobe: a timeout, then the port holds off for a number of polls before the next byte.
  f.received.clear();
  f.deaf = true;
  const uint64_t sent_before = p.statistics().bytes_sent;
  CHECK(p.write(text_bytes("qr")) == 2);
  CHECK(p.statistics().timeouts == 1 && p.statistics().bytes_sent == sent_before + 1);
  for (uint32_t i = 0; i < PcParallelPort::kTimeoutBackoffPolls; ++i) p.poll();
  CHECK(p.statistics().timeouts == 1 && p.transmit_pending());   // held off
  p.poll();
  CHECK(p.statistics().timeouts == 2 && !p.transmit_pending());
  f.deaf = false;
  p.shutdown();
  CHECK(a.live == 0);
}

static void test_reset_autofeed_status() {
  TestAllocator a;
  FakePrinter f(PcParallelPort::kLpt1);
  PcParallelPort p(a, f, f, PcParallelPort::kLpt1);
  CHECK(p.initialize() && p.open());

  // Reset: nInit low for at least 50 us with nSelectIn still asserted, then high; the queue is dropped.
  f.offline_busy = true;
  CHECK(p.write(text_bytes("lost")) == 4);
  p.reset_peripheral();
  CHECK(f.reset_pulses.size() == 1 && f.reset_pulses[0] >= 50 && f.selectin_during_reset && (f.control & 0x0F) == 0x0C);
  CHECK(!p.transmit_pending() && f.received.empty());
  f.offline_busy = false;

  // Auto feed: nAutoFd asserted while idle and during the strobes.
  CHECK(!p.auto_feed());
  p.set_auto_feed(true);
  CHECK(p.auto_feed() && (f.control & 0x0F) == 0x0E);
  CHECK(p.write(text_bytes("ab")) == 2);
  run_until_sent(p, f);
  CHECK(as_string(f.received) == "ab" && f.control_at_strobe.size() == 2 && (f.control_at_strobe[0] & 0x0F) == 0x0F);
  p.set_auto_feed(false);
  CHECK(!p.auto_feed() && (f.control & 0x0F) == 0x0C);

  // Status: the inverted lines turned around.
  f.now += 1000;
  CHECK(p.status() == ParallelStatus::kSelected);
  f.paper_out = true;
  f.error = true;
  f.offline = true;
  f.offline_busy = true;
  CHECK(p.status() == (ParallelStatus::kPaperOut | ParallelStatus::kError | ParallelStatus::kBusy));
  f.paper_out = f.error = f.offline = f.offline_busy = false;
  f.done_set = true;   // in the middle of an nAck pulse
  f.done_at = f.now;
  CHECK(p.status() == (ParallelStatus::kSelected | ParallelStatus::kAck));
  f.done_set = false;
  p.shutdown();
  CHECK(a.live == 0);
}

// --- IEEE 1284: nibble mode and the Device ID --------------------------------------------------------

static void test_nibble_read() {
  TestAllocator a;
  FakePrinter f(PcParallelPort::kLpt1);
  PcParallelPort p(a, f, f, PcParallelPort::kLpt1);
  CHECK(p.initialize() && p.open());
  const char* message = "Status: ready\x00\xFF\x5A";
  f.reverse_data.assign(message, message + 16);
  uint8_t buf[64];
  uint32_t got = 0;
  CHECK(p.read(ByteView(buf), &got) == ParallelResult::Ok && got == 16 && memcmp(buf, message, 16) == 0);
  CHECK(f.negotiations == 1 && f.ext == 0x00 && f.terminations == 1 && f.phase == FakePrinter::Phase::Compat);
  CHECK((f.control & 0x0F) == 0x0C && p.statistics().bytes_received == 16);

  // Less room than data: only what fits, and the peripheral is left in compatibility mode.
  f.reverse_data.assign(10, 0x3C);
  CHECK(p.read(ByteView(buf, 4), &got) == ParallelResult::Ok && got == 4 && buf[3] == 0x3C && f.phase == FakePrinter::Phase::Compat);
  // Nothing to say.
  f.reverse_data.clear();
  CHECK(p.read(ByteView(buf), &got) == ParallelResult::Ok && got == 0 && f.phase == FakePrinter::Phase::Compat);
  // An empty buffer does not negotiate.
  const int negotiations = f.negotiations;
  CHECK(p.read(ByteView(), &got) == ParallelResult::Ok && got == 0 && f.negotiations == negotiations);

  // Printing still works afterwards.
  f.received.clear();
  CHECK(p.write(text_bytes("ok")) == 2);
  run_until_sent(p, f);
  CHECK(as_string(f.received) == "ok");

  // The peripheral stops answering in the middle of the data: Timeout, with what came before it.
  f.reverse_data.assign(8, 0x11);
  f.stall_at = 3;
  const uint64_t timeouts = p.statistics().timeouts;
  CHECK(p.read(ByteView(buf), &got) == ParallelResult::Timeout && got == 3 && p.statistics().timeouts == timeouts + 1);
  CHECK(f.phase == FakePrinter::Phase::Compat);   // (terminated all the same)
  f.stall_at = -1;

  // It never finishes the negotiation (no Event 6).
  f.hang_event6 = true;
  CHECK(p.read(ByteView(buf), &got) == ParallelResult::Timeout && got == 0);
  f.hang_event6 = false;
  f.back_to_compat();
  // It does not leave the termination handshake.
  f.reverse_data.assign(2, 0x22);
  f.hang_terminate = true;
  CHECK(p.read(ByteView(buf), &got) == ParallelResult::Timeout && got == 2);
  CHECK((f.control & 0x0F) == 0x0C);   // the host side is idle again whatever the peripheral does
  f.hang_terminate = false;
  f.back_to_compat();

  // A printer without IEEE 1284 does not answer the request.
  f.ieee1284 = false;
  CHECK(p.read(ByteView(buf), &got) == ParallelResult::NotSupported && got == 0 && (f.control & 0x0F) == 0x0C);
  {
    ByteBuffer id(a);
    CHECK(p.read_device_id(&id) == ParallelResult::NotSupported && id.size() == 0);
  }
  f.ieee1284 = true;

  // A peripheral that is busy and stays so cannot be asked.
  f.offline_busy = true;
  CHECK(p.read(ByteView(buf), &got) == ParallelResult::Timeout);
  f.offline_busy = false;
  p.shutdown();
  CHECK(a.live == 0);
}

static void test_device_id() {
  TestAllocator a;
  FakePrinter f(PcParallelPort::kLpt1);
  PcParallelPort p(a, f, f, PcParallelPort::kLpt1);
  CHECK(p.initialize());   // (no need to open it)
  const std::string text = "MFG:Fake;MDL:LP 1;CMD:PCL;";
  {
    // The length counts its own two bytes (IEEE 1284).
    f.device_id = {0, static_cast<uint8_t>(text.size() + 2)};
    f.device_id.insert(f.device_id.end(), text.begin(), text.end());
    f.reverse_data.assign(5, 0x99);   // (the nibble channel's data is not the ID)
    ByteBuffer id(a);
    CHECK(p.read_device_id(&id) == ParallelResult::Ok && id.size() == text.size() + 2);
    CHECK(memcmp(id.view().data(), f.device_id.data(), id.size()) == 0 && f.ext == 0x04 && f.phase == FakePrinter::Phase::Compat);
  }
  {
    // A peripheral whose length leaves out the two bytes: the two more it sends are read too.
    f.device_id = {0, static_cast<uint8_t>(text.size())};
    f.device_id.insert(f.device_id.end(), text.begin(), text.end());
    ByteBuffer id(a);
    CHECK(p.read_device_id(&id) == ParallelResult::Ok && id.size() == text.size() + 2);
    CHECK(memcmp(id.view().data() + 2, text.data(), text.size()) == 0);
  }
  {
    // A longer ID, over the 255 mark.
    std::string longer;
    while (longer.size() < 700) longer += "DES:A very long description;";
    f.device_id = {static_cast<uint8_t>((longer.size() + 2) >> 8), static_cast<uint8_t>((longer.size() + 2) & 0xFF)};
    f.device_id.insert(f.device_id.end(), longer.begin(), longer.end());
    ByteBuffer id(a);
    CHECK(p.read_device_id(&id) == ParallelResult::Ok && id.size() == longer.size() + 2);
    CHECK(memcmp(id.view().data(), f.device_id.data(), id.size()) == 0);
  }
  {
    // The length says more than the peripheral sends.
    f.device_id = {0, 40, 'A', 'B', 'C'};
    ByteBuffer id(a);
    CHECK(p.read_device_id(&id) == ParallelResult::Ok && id.size() == 5);
  }
  {
    // IEEE 1284, but no Device ID: XFlag low refuses the request.
    f.has_device_id = false;
    ByteBuffer id(a);
    CHECK(p.read_device_id(&id) == ParallelResult::NotSupported && id.size() == 0 && f.phase == FakePrinter::Phase::Compat);
    f.has_device_id = true;
  }
  {
    // It takes the request but has nothing to send.
    f.device_id.clear();
    ByteBuffer id(a);
    CHECK(p.read_device_id(&id) == ParallelResult::NotSupported && id.size() == 0);
  }
  {
    // It stops in the middle of the ID.
    f.device_id = {0, 12, 'M', 'F', 'G', ':', 'X', ';', 'M', 'D', 'L', ':'};
    f.stall_at = 6;
    ByteBuffer id(a);
    CHECK(p.read_device_id(&id) == ParallelResult::Timeout && id.size() == 6);
    f.stall_at = -1;
  }
  {
    // No memory for it.
    f.device_id = {0, 5, 'a', 'b', 'c'};
    ByteBuffer id(a);
    a.fail = true;
    CHECK(p.read_device_id(&id) == ParallelResult::OutOfMemory && f.phase == FakePrinter::Phase::Compat);
    a.fail = false;
    CHECK(p.read_device_id(nullptr) == ParallelResult::OutOfMemory);
  }
  p.shutdown();
  CHECK(a.live == 0);
}

// --- The system list ---------------------------------------------------------------------------------

struct FakeBus final : ISerialPortIo, IParallelPortTiming {
  FakePrinter lpt_378{0x378}, lpt_3bc{0x3BC};
  FakePrinter* route(uint16_t port) {
    if (port >= 0x378 && port < 0x37B) return &lpt_378;
    if (port >= 0x3BC && port < 0x3BF) return &lpt_3bc;
    return nullptr;
  }
  uint8_t read8(uint16_t port) override {
    FakePrinter* f = route(port);
    return f ? f->read8(port) : 0xFF;   // nothing decodes the other addresses
  }
  void write8(uint16_t port, uint8_t value) override {
    if (FakePrinter* f = route(port)) f->write8(port, value);
  }
  void delay_us(uint32_t us) override {
    lpt_378.now += us;
    lpt_3bc.now += us;
  }
};

static void test_system() {
  TestAllocator a;
  {
    FakeBus bus;
    SystemParallelPorts ports(bus, bus, a);
    ports.initialize();
    CHECK(ports.count() == 2 && ports.at(2) == nullptr && !ports.share(5));
    CHECK(strcmp(ports.at(0)->name(), "LPT1") == 0 && strcmp(ports.at(1)->name(), "LPT2") == 0);
    SharedPointer<IParallelPort> p = ports.share(1);
    CHECK(p->open() && p->write(text_bytes("hi")) == 2);
    for (int i = 0; i < 100 && p->transmit_pending(); ++i) {
      ports.poll();
      bus.delay_us(10);
    }
    CHECK(as_string(bus.lpt_3bc.received) == "hi" && bus.lpt_378.received.empty());
    CHECK(!ports.add(SharedPointer<IParallelPort>()));
    ports.shutdown();
    CHECK(ports.count() == 0 && !p->is_open() && !p->present());
  }
  CHECK(a.live == 0);
}

int main() {
  test_detection();
  test_output();
  test_busy_and_timeouts();
  test_reset_autofeed_status();
  test_nibble_read();
  test_device_id();
  test_system();
  if (g_failed) {
    printf("%d check(s) failed\n", g_failed);
    return 1;
  }
  printf("ParallelTest: all passed\n");
  return 0;
}
