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

// Host-side tests for serial ports: the byte queue, and the 16550 UART driver against a fake chip (detection, framing and divisor, FIFO and
// non-FIFO transmit, receive with line errors, flow control, modem lines, a chip that vanishes) and the system list.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <deque>
#include <vector>
#include "Hardware/SerialPort/SerialRing.hpp"
#include "Hardware/SerialPort/SystemSerialPorts.hpp"
#include "Hardware/SerialPort/Uart16550.hpp"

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

// --- A fake 16550 -----------------------------------------------------------------------------------

struct FakeUart final : ISerialPortIo {
  explicit FakeUart(uint16_t b) : base(b) {}
  uint16_t base;
  bool present = true, fifo = true, scratch_ok = true, gone = false;
  uint8_t ier = 0, lcr = 0, mcr = 0, scratch = 0, fcr = 0, dll = 0, dlm = 0, msr_inputs = 0;
  uint8_t pending_lsr_errors = 0;
  uint8_t msr_deltas = 0;    // the modem status register's delta bits, cleared when it is read
  std::deque<uint8_t> rx;
  Bytes wire;               // what was transmitted
  size_t tx_fifo = 0;       // bytes waiting to leave
  bool thr_busy = false;    // an empty non-FIFO chip is "busy" until drained()

  void drained() { tx_fifo = 0; thr_busy = false; }   // the line caught up
  uint16_t divisor() const { return static_cast<uint16_t>(dll | (dlm << 8)); }
  size_t capacity() const { return fifo ? 16 : 1; }

  uint8_t read8(uint16_t port) override {
    if (!present || gone) return 0xFF;
    const uint16_t off = port - base;
    const bool dlab = lcr & 0x80;
    switch (off) {
      case 0: if (dlab) return dll; else { if (rx.empty()) return 0; uint8_t v = rx.front(); rx.pop_front(); return v; }
      case 1: return dlab ? dlm : ier;
      case 2: return fifo && (fcr & 1) ? 0xC1 : 0x01;
      case 3: return lcr;
      case 4: return mcr;
      case 5: {
        uint8_t v = pending_lsr_errors;
        pending_lsr_errors = 0;
        if (!rx.empty()) v |= 0x01;
        if (tx_fifo < capacity()) v |= 0x20;
        if (tx_fifo == 0) v |= 0x40;
        return v;
      }
      case 6: {
        if (mcr & 0x10) return static_cast<uint8_t>(((mcr & 2) ? 0x10 : 0) | ((mcr & 1) ? 0x20 : 0));   // loopback: RTS->CTS, DTR->DSR
        const uint8_t v = static_cast<uint8_t>(msr_inputs | msr_deltas);
        msr_deltas = 0;
        return v;
      }
      case 7: return scratch_ok ? scratch : 0xFF;
    }
    return 0xFF;
  }
  void write8(uint16_t port, uint8_t value) override {
    if (!present || gone) return;
    const uint16_t off = port - base;
    const bool dlab = lcr & 0x80;
    switch (off) {
      case 0: if (dlab) dll = value; else { wire.push_back(value); ++tx_fifo; } break;
      case 1: if (dlab) dlm = value; else ier = value; break;
      case 2: fcr = value; if ((value & 2) && !rx.empty()) rx.clear(); break;
      case 3: lcr = value; break;
      case 4: mcr = value; break;
      case 7: scratch = value; break;
    }
  }
};

// --- The byte queue ---------------------------------------------------------------------------------

static void test_ring() {
  TestAllocator a;
  {
    SerialRing ring;
    CHECK(ring.allocate(a, 8) && ring.capacity() == 8 && ring.size() == 0 && ring.space() == 8);
    const uint8_t in[] = {1, 2, 3, 4, 5, 6};
    CHECK(ring.push(ConstByteView(in, 6)) == 6);
    uint8_t out[4];
    CHECK(ring.pop(ByteView(out, 4)) == 4 && out[0] == 1 && out[3] == 4);
    // Wraps: 2 left, 6 more fit exactly across the end.
    const uint8_t more[] = {7, 8, 9, 10, 11, 12, 13};
    CHECK(ring.push(ConstByteView(more, 7)) == 6 && ring.size() == 8 && ring.space() == 0);
    CHECK(ring.push(0xEE) == false);
    uint8_t first;
    CHECK(ring.peek(&first) && first == 5);
    uint8_t all[16];
    CHECK(ring.pop(ByteView(all, 16)) == 8);
    const uint8_t expected[] = {5, 6, 7, 8, 9, 10, 11, 12};
    CHECK(memcmp(all, expected, 8) == 0 && ring.size() == 0 && !ring.peek(&first));
    CHECK(ring.pop(ByteView(all, 16)) == 0 && ring.push(ConstByteView()) == 0);
    ring.release(a);
    CHECK(ring.capacity() == 0 && ring.push(1) == false);
  }
  {
    SerialRing ring;
    a.fail = true;
    CHECK(!ring.allocate(a, 8));
    a.fail = false;
  }
  CHECK(a.live == 0);
}

// --- The UART ---------------------------------------------------------------------------------------

static void test_detection() {
  TestAllocator a;
  {
    FakeUart none(Uart16550::kCom1);
    none.present = false;
    Uart16550 u(a, none, Uart16550::kCom1);
    CHECK(!u.initialize() && none.wire.empty() && u.state() == SerialState::Closed);
    CHECK(!u.open(SerialConfig()));
  }
  {
    FakeUart stuck(Uart16550::kCom1);
    stuck.scratch_ok = false;
    Uart16550 u(a, stuck, Uart16550::kCom1);
    CHECK(!u.initialize());
  }
  {
    FakeUart f(Uart16550::kCom1);
    Uart16550 u(a, f, Uart16550::kCom1);
    CHECK(u.initialize() && u.has_fifo() && u.base() == 0x3F8 && u.state() == SerialState::Closed);
    CHECK(u.write(text_bytes("x")) == 0 && f.wire.empty());   // closed: nothing moves
  }
  {
    FakeUart old(Uart16550::kCom2);
    old.fifo = false;
    Uart16550 u(a, old, Uart16550::kCom2);
    CHECK(u.initialize() && !u.has_fifo());
  }
  {
    FakeUart f(Uart16550::kCom1);
    a.fail = true;
    Uart16550 u(a, f, Uart16550::kCom1);
    CHECK(!u.initialize());
    a.fail = false;
  }
  CHECK(a.live == 0);
}

static void test_open() {
  TestAllocator a;
  FakeUart f(Uart16550::kCom1);
  Uart16550 u(a, f, Uart16550::kCom1);
  CHECK(u.initialize());
  SerialConfig c;
  c.baud = 9600;
  c.data_bits = 7;
  c.parity = SerialParity::Even;
  c.stop_bits = SerialStopBits::Two;
  CHECK(u.open(c) && u.state() == SerialState::Open);
  CHECK(f.divisor() == 12 && f.lcr == (0x02 | 0x04 | 0x18) && f.ier == 0);   // 115200 / 9600
  CHECK((f.mcr & 3) == 3);   // DTR and RTS raised
  c = SerialConfig();
  CHECK(u.open(c) && f.divisor() == 1 && f.lcr == 0x03);
  SerialConfig bad;
  bad.baud = 0;
  CHECK(!u.open(bad));
  bad = SerialConfig();
  bad.data_bits = 9;
  CHECK(!u.open(bad));
  bad = SerialConfig();
  bad.baud = 230400;   // faster than the chip's divisor allows
  CHECK(!u.open(bad));
  CHECK(u.state() == SerialState::Open && u.config().baud == 115200);   // a refused open leaves the port as it was
  c.parity = SerialParity::Odd;
  CHECK(u.open(c) && (f.lcr & 0x38) == 0x08);
  c.parity = SerialParity::Mark;
  CHECK(u.open(c) && (f.lcr & 0x38) == 0x28);
  c.parity = SerialParity::Space;
  CHECK(u.open(c) && (f.lcr & 0x38) == 0x38);
  u.close();
  CHECK(u.state() == SerialState::Closed && (f.mcr & 3) == 0);
}

static void test_transmit() {
  TestAllocator a;
  {
    FakeUart f(Uart16550::kCom1);
    Uart16550 u(a, f, Uart16550::kCom1);
    CHECK(u.initialize() && u.open(SerialConfig()));
    Bytes data;
    for (int i = 0; i < 40; ++i) data.push_back(static_cast<uint8_t>(i));
    CHECK(u.write(ConstByteView(data.data(), data.size())) == 40);
    CHECK(f.wire.size() == 16 && u.transmit_pending());   // one FIFO's worth went at once
    f.drained();
    u.poll();
    CHECK(f.wire.size() == 32);
    f.drained();
    u.poll();
    CHECK(f.wire.size() == 40 && memcmp(f.wire.data(), data.data(), 40) == 0);
    f.drained();
    u.poll();
    CHECK(!u.transmit_pending() && u.statistics().bytes_sent == 40);
  }
  {
    // Without a FIFO: one byte per empty holding register.
    FakeUart f(Uart16550::kCom1);
    f.fifo = false;
    Uart16550 u(a, f, Uart16550::kCom1);
    CHECK(u.initialize() && u.open(SerialConfig()));
    CHECK(u.write(text_bytes("abc")) == 3 && f.wire.size() == 1);
    u.poll();
    CHECK(f.wire.size() == 1);   // still busy
    f.drained();
    u.poll();
    CHECK(f.wire.size() == 2);
  }
  {
    // A full send queue takes what fits and says so.
    FakeUart f(Uart16550::kCom1);
    Uart16550 u(a, f, Uart16550::kCom1);
    CHECK(u.initialize() && u.open(SerialConfig()));
    Bytes big(Uart16550::kQueueBytes + 100, 0x55);
    const uint32_t taken = u.write(ConstByteView(big.data(), big.size()));
    CHECK(taken == Uart16550::kQueueBytes && f.wire.size() == 16);   // (the first FIFO's worth has left already)
    CHECK(u.bytes_writable() == 16 && u.write(ConstByteView(big.data(), big.size())) == 16);
  }
  {
    // RTS/CTS: nothing leaves while the other end holds CTS low.
    FakeUart f(Uart16550::kCom1);
    Uart16550 u(a, f, Uart16550::kCom1);
    SerialConfig c;
    c.flow_control = SerialFlowControl::RtsCts;
    CHECK(u.initialize() && u.open(c));
    CHECK(u.write(text_bytes("hold")) == 4 && f.wire.empty());
    f.msr_inputs = 0x10;   // CTS
    u.poll();
    CHECK(f.wire.size() == 4);
  }
  CHECK(a.live == 0);
}

static void test_receive() {
  TestAllocator a;
  FakeUart f(Uart16550::kCom1);
  Uart16550 u(a, f, Uart16550::kCom1);
  CHECK(u.initialize() && u.open(SerialConfig()));
  for (uint8_t b : {1, 2, 3, 4, 5}) f.rx.push_back(b);
  u.poll();
  CHECK(u.bytes_readable() == 5 && u.statistics().bytes_received == 5);
  uint8_t out[3];
  CHECK(u.read(ByteView(out, 3)) == 3 && out[0] == 1 && out[2] == 3);
  uint8_t rest[8];
  CHECK(u.read(ByteView(rest, 8)) == 2 && rest[0] == 4 && rest[1] == 5);   // (read polls for what has come meanwhile)
  f.rx.push_back(9);
  CHECK(u.read(ByteView(rest, 8)) == 1 && rest[0] == 9);
  f.rx.push_back(7);
  u.poll();
  u.discard_input();
  CHECK(u.bytes_readable() == 0);

  // Line errors are counted.
  f.pending_lsr_errors = 0x02;
  u.poll();
  f.pending_lsr_errors = 0x04;
  u.poll();
  f.pending_lsr_errors = 0x08;
  u.poll();
  f.pending_lsr_errors = 0x10;
  u.poll();
  const SerialStatistics s = u.statistics();
  CHECK(s.overruns == 1 && s.parity_errors == 1 && s.framing_errors == 1 && s.breaks == 1);

  // Our queue full: the surplus is counted, the poll still ends.
  for (uint32_t i = 0; i < Uart16550::kQueueBytes; i += 128) {
    for (int j = 0; j < 128; ++j) f.rx.push_back(0x11);
    u.poll();
    u.poll();
  }
  const uint32_t before = u.bytes_readable();
  for (int j = 0; j < 50; ++j) f.rx.push_back(0x22);
  u.poll();
  CHECK(before == Uart16550::kQueueBytes && u.bytes_readable() == Uart16550::kQueueBytes && u.statistics().overruns >= 51);
}

static void test_lines_and_vanish() {
  TestAllocator a;
  FakeUart f(Uart16550::kCom1);
  Uart16550 u(a, f, Uart16550::kCom1);
  CHECK(u.initialize() && u.open(SerialConfig()));
  f.msr_inputs = 0x10 | 0x80;
  const uint8_t l = u.lines();
  CHECK((l & SerialLines::kCts) && (l & SerialLines::kCarrier) && !(l & SerialLines::kDsr) && (l & SerialLines::kDtr) && (l & SerialLines::kRts));
  u.set_lines(SerialLines::kDtr);
  CHECK((f.mcr & 3) == 1 && !(u.lines() & SerialLines::kRts));
  u.set_break(true);
  CHECK(f.lcr & 0x40);
  u.set_break(false);
  CHECK(!(f.lcr & 0x40));

  f.gone = true;   // the card was pulled out: the bus reads all ones
  u.poll();
  CHECK(u.state() == SerialState::Error);
  u.shutdown();
  CHECK(a.live == 0);
}

// --- The system list --------------------------------------------------------------------------------

struct FakeBus final : ISerialPortIo {
  FakeUart com1{Uart16550::kCom1}, com3{Uart16550::kCom3};
  uint8_t read8(uint16_t port) override {
    if (port >= 0x3F8 && port < 0x400) return com1.read8(port);
    if (port >= 0x3E8 && port < 0x3F0) return com3.read8(port);
    return 0xFF;   // nothing decodes the other addresses
  }
  void write8(uint16_t port, uint8_t value) override {
    if (port >= 0x3F8 && port < 0x400) com1.write8(port, value);
    else if (port >= 0x3E8 && port < 0x3F0) com3.write8(port, value);
  }
};

static void test_system() {
  TestAllocator a;
  {
    FakeBus bus;
    SystemSerialPorts ports(bus, a);
    ports.initialize();
    CHECK(ports.count() == 2 && ports.at(2) == nullptr && !ports.share(5));
    CHECK(ports.at(0) && ports.at(0)->name()[3] == '1' && ports.at(1)->name()[3] == '3');
    SharedPointer<ISerialPort> p = ports.share(1);
    CHECK(p->open(SerialConfig()) && p->write(text_bytes("hi")) == 2);
    bus.com3.rx.push_back('!');
    ports.poll();
    CHECK(p->bytes_readable() == 1);
    CHECK(!ports.add(SharedPointer<ISerialPort>()));
    ports.shutdown();
    CHECK(ports.count() == 0 && p->state() == SerialState::Closed);
  }
  CHECK(a.live == 0);
}

// What serial.sys does beyond the framing: flow control, the special characters, events, errors, the immediate character, the registers.
static void test_options() {
  TestAllocator a;
  {
    // XON / XOFF received stop and start the sending, and are not put in the queue.
    FakeUart f(Uart16550::kCom1);
    Uart16550 u(a, f, Uart16550::kCom1);
    CHECK(u.initialize() && u.open(SerialConfig()));
    SerialOptions o;
    o.xon_xoff_transmit = true;
    CHECK(u.set_options(o));
    f.rx.push_back(0x13);
    u.poll();
    CHECK(u.bytes_readable() == 0 && (u.hold_reasons() & SerialHold::kXon));
    CHECK(u.write(text_bytes("ab")) == 2 && f.wire.empty());
    f.rx.push_back(0x11);
    u.poll();
    CHECK(f.wire.size() == 2 && !(u.hold_reasons() & SerialHold::kXon) && u.bytes_readable() == 0);
    // SET_XOFF / SET_XON do the same by hand.
    u.set_transmit_hold(true);
    f.drained();
    CHECK(u.write(text_bytes("c")) == 1 && f.wire.size() == 2 && u.bytes_queued_for_send() == 1);
    // The immediate character goes even so, ahead of the queue; a second waits for the first.
    CHECK(u.write_immediate('!') && f.wire.size() == 3 && f.wire[2] == '!');
    u.set_transmit_hold(false);
    CHECK(f.wire.size() == 4 && f.wire[3] == 'c');
    // Equal XON and XOFF characters cannot be.
    o.xoff_char = o.xon_char;
    CHECK(!u.set_options(o));
  }
  {
    // Receive flow control: XOFF when fewer than xoff_limit bytes are free, XON when no more than xon_limit are held; RTS handshake too.
    FakeUart f(Uart16550::kCom1);
    Uart16550 u(a, f, Uart16550::kCom1);
    CHECK(u.initialize() && u.open(SerialConfig()));
    SerialOptions o;
    o.xon_xoff_receive = true;
    o.rts = SerialLineControl::Handshake;
    o.xoff_limit = 100;
    o.xon_limit = 10;
    CHECK(u.set_options(o) && (f.mcr & 2));
    for (uint32_t i = 0; i < Uart16550::kQueueBytes - 99; ++i) f.rx.push_back('x');
    for (int i = 0; i < 20; ++i) u.poll();
    CHECK(u.bytes_readable() == Uart16550::kQueueBytes - 99 && !f.wire.empty() && f.wire.back() == 0x13 && !(f.mcr & 2));
    CHECK(u.hold_reasons() & SerialHold::kXoffSent);
    f.drained();
    CHECK(u.write(text_bytes("z")) == 1 && f.wire.back() == 0x13);   // (held: this end sent XOFF and xoff_continue is off)
    Bytes sink(Uart16550::kQueueBytes);
    CHECK(u.read(ByteView(sink.data(), Uart16550::kQueueBytes - 99 - 10)) == Uart16550::kQueueBytes - 99 - 10);
    u.poll();
    CHECK((f.mcr & 2) && !(u.hold_reasons() & SerialHold::kXoffSent));
    CHECK(f.wire.size() >= 3 && f.wire[f.wire.size() - 2] == 0x11 && f.wire.back() == 'z');
    // A limit larger than the queue is refused.
    o.xoff_limit = Uart16550::kQueueBytes + 1;
    CHECK(!u.set_options(o));
    // A larger queue keeps what it holds.
    CHECK(u.set_receive_queue_size(8192) && u.receive_queue_size() == 8192 && u.bytes_readable() == 10);
    CHECK(!u.set_receive_queue_size(Uart16550::kMaxQueueBytes + 1));
  }
  {
    // Output handshakes and DSR sensitivity.
    FakeUart f(Uart16550::kCom1);
    Uart16550 u(a, f, Uart16550::kCom1);
    CHECK(u.initialize() && u.open(SerialConfig()));
    SerialOptions o;
    o.dsr_handshake = true;
    o.carrier_handshake = true;
    o.dsr_sensitivity = true;
    CHECK(u.set_options(o));
    f.rx.push_back('q');
    CHECK(u.write(text_bytes("w")) == 1 && f.wire.empty());
    CHECK((u.hold_reasons() & (SerialHold::kDsr | SerialHold::kCarrier | SerialHold::kDsrForReceive)) ==
          (SerialHold::kDsr | SerialHold::kCarrier | SerialHold::kDsrForReceive));
    CHECK(u.bytes_readable() == 0);   // (DSR low: dropped)
    f.msr_inputs = 0x20 | 0x80;
    f.rx.push_back('r');
    u.poll();
    CHECK(f.wire.size() == 1 && u.bytes_readable() == 1 && u.hold_reasons() == 0);
    // DTR off, RTS toggled while sending.
    o = SerialOptions();
    o.dtr = SerialLineControl::Off;
    o.rts = SerialLineControl::Toggle;
    f.drained();
    u.poll();
    CHECK(u.set_options(o) && !(f.mcr & 1) && !(f.mcr & 2));
    CHECK(u.write(text_bytes("t")) == 1 && (f.mcr & 2));
    f.drained();
    u.poll();
    CHECK(!(f.mcr & 2));
  }
  {
    // The receive path's characters: null stripping, the error and break characters, the event character, the data bits mask.
    FakeUart f(Uart16550::kCom1);
    Uart16550 u(a, f, Uart16550::kCom1);
    SerialConfig c;
    c.data_bits = 7;
    CHECK(u.initialize() && u.open(c));
    SerialOptions o;
    o.null_stripping = true;
    o.error_char_enabled = true;
    o.error_char = '?';
    o.break_char_enabled = true;
    o.break_char = '#';
    o.event_char = '\n';
    CHECK(u.set_options(o));
    f.rx.push_back(0);
    f.rx.push_back(0xC1);   // 'A' with the eighth bit set
    u.poll();
    uint8_t out[16];
    CHECK(u.read(ByteView(out, 16)) == 1 && out[0] == 'A');
    CHECK(u.take_events() == SerialEvent::kRxChar);
    f.rx.push_back('p');
    f.pending_lsr_errors = 0x04;   // a parity error with the byte
    u.poll();
    f.pending_lsr_errors = 0x10;   // a break
    u.poll();
    f.rx.push_back('\n');
    u.poll();
    CHECK(u.read(ByteView(out, 16)) == 3 && out[0] == '?' && out[1] == '#' && out[2] == '\n');
    const uint32_t events = u.take_events();
    CHECK(events == (SerialEvent::kRxChar | SerialEvent::kRxFlag | SerialEvent::kError | SerialEvent::kBreak) && u.take_events() == 0);
    CHECK(u.take_errors() == (SerialError::kParity | SerialError::kBreak) && u.take_errors() == 0);
    // The status inserted with an escape: the escape itself, a line status with its byte, one without, and a modem status change.
    o = SerialOptions();
    o.status_escape = 0xFF & 0x7F;
    CHECK(u.set_options(o));
    f.rx.push_back(0x7F);
    u.poll();
    f.rx.push_back('d');
    f.pending_lsr_errors = 0x08;
    u.poll();
    f.pending_lsr_errors = 0x02;
    u.poll();
    f.msr_inputs = 0x10;
    f.msr_deltas = 0x01;
    u.poll();
    const uint8_t expected[] = {0x7F, 0, 0x7F, 1, 0x08 | 0x01 | 0x20 | 0x40, 'd', 0x7F, 2, 0x02 | 0x20 | 0x40, 0x7F, 3, 0x11};
    uint8_t got[32];
    const uint32_t n = u.read(ByteView(got, 32));
    CHECK(n == sizeof expected && memcmp(got, expected, sizeof expected) == 0);
    CHECK((u.take_events() & SerialEvent::kCts) && u.take_errors() == (SerialError::kFraming | SerialError::kOverrun));
  }
  {
    // Events of the modem lines (the delta bits), the transmitter going empty, the queue 80 % full; the registers; the counters.
    FakeUart f(Uart16550::kCom1);
    Uart16550 u(a, f, Uart16550::kCom1);
    CHECK(u.initialize() && u.open(SerialConfig()) && u.reports_events());
    f.msr_deltas = 0x02 | 0x04 | 0x08;
    CHECK(u.take_events() == (SerialEvent::kDsr | SerialEvent::kRing | SerialEvent::kCarrier));
    f.msr_deltas = 0x01;
    (void)u.lines();   // (reading the register in between keeps the delta)
    CHECK(u.take_events() == SerialEvent::kCts);
    CHECK(u.write(text_bytes("e")) == 1 && u.take_events() == 0);
    f.drained();
    CHECK(u.take_events() == SerialEvent::kTxEmpty);
    for (uint32_t i = 0; i < Uart16550::kQueueBytes / 10 * 8; ++i) f.rx.push_back('y');
    for (int i = 0; i < 20; ++i) u.poll();
    CHECK(u.take_events() == (SerialEvent::kRxChar | SerialEvent::kRx80Full));
    uint8_t mcr = 0;
    CHECK(u.modem_control(&mcr) && mcr == (0x08 | 0x02 | 0x01));
    CHECK(u.set_modem_control(0x01) && f.mcr == 0x01 && (u.lines() & SerialLines::kDtr) && !(u.lines() & SerialLines::kRts));
    CHECK(u.set_fifo_control(0x87) && f.fcr == 0x87);
    CHECK(u.statistics().bytes_received != 0);
    u.clear_statistics();
    CHECK(u.statistics().bytes_received == 0 && u.statistics().bytes_sent == 0);
    // A new framing keeps the queues.
    SerialConfig c;
    c.baud = 9600;
    CHECK(u.configure(c) && f.divisor() == 12 && u.bytes_readable() == Uart16550::kQueueBytes / 10 * 8);
    c.baud = 0;
    CHECK(!u.configure(c));
    // Purging the output: the queue and the FIFO.
    u.set_transmit_hold(true);
    CHECK(u.write(text_bytes("purge")) == 5 && u.bytes_queued_for_send() == 5);
    u.discard_output();
    CHECK(u.bytes_queued_for_send() == 0 && (f.fcr & 0x04));
    // A queue that is full: the queue overrun is counted apart.
    u.discard_input();
    for (uint32_t i = 0; i < Uart16550::kQueueBytes + 3; ++i) f.rx.push_back('o');
    for (int i = 0; i < 40; ++i) u.poll();
    CHECK(u.statistics().queue_overruns == 3 && (u.take_errors() & SerialError::kQueueOverrun));
    u.close();
    CHECK(!u.write_immediate('x') && !u.configure(SerialConfig()));
  }
  {
    // A driver without the extras takes only plain options.
    struct Plain final : ISerialPort {
      SerialConfig c;
      const char* name() const override { return "plain"; }
      bool initialize() override { return true; }
      void shutdown() override {}
      bool open(const SerialConfig& config) override { c = config; return true; }
      void close() override {}
      SerialState state() const override { return SerialState::Open; }
      const SerialConfig& config() const override { return c; }
      uint32_t write(ConstByteView d) override { return static_cast<uint32_t>(d.size()); }
      uint32_t read(ByteView) override { return 0; }
      uint32_t bytes_readable() const override { return 0; }
      uint32_t bytes_writable() const override { return 1; }
      bool transmit_pending() const override { return false; }
      void discard_input() override {}
      void poll() override {}
      SerialStatistics statistics() const override { return SerialStatistics(); }
    } plain;
    SerialOptions o;
    CHECK(plain.set_options(o) && !plain.reports_events());
    o.xon_xoff_transmit = true;
    CHECK(!plain.set_options(o) && !plain.write_immediate(1));
  }
  CHECK(a.live == 0);
}

int main() {
  test_ring();
  test_detection();
  test_open();
  test_transmit();
  test_receive();
  test_lines_and_vanish();
  test_options();
  test_system();
  if (g_failed) {
    printf("%d check(s) failed\n", g_failed);
    return 1;
  }
  printf("SerialTest: all passed\n");
  return 0;
}
