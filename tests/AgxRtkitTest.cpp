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

// The RTKit layer (Agx.md 6.2, 7.2 step 13, 15.3) over the real mailbox code, against the coprocessor model tests/FakeAgxAsc.hpp: the boot
// handshake and its version negotiation, every wait running out, wrong power acknowledgements, the system endpoints' buffers, syslog and
// I/O-report echoes, crashes, refused buffers, allocation failure at every index, and the stop sequence.
#include <stdio.h>
#include <string.h>
#include <map>
#include <string>
#include <vector>
#include "DmaArena.hpp"
#include "FakeAgxAsc.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/Apple/Agx/AgxRtkit.hpp"

using namespace hardware;
using namespace hardware::agx;
using namespace drivertest;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

namespace {

constexpr uint64_t kRtkitBase = 0xFFFFFFAE00000000ull;   // the firmware's RTKit buffer range (9.1.5)

// The device side the RTKit layer is lent: buffers from the arena at made-up firmware addresses, and records of what it was told.
struct Host final : IAgxRtkitHost {
  explicit Host(DmaArena& arena) : arena(arena) {}
  DmaArena& arena;
  uint64_t next = kRtkitBase;
  std::map<uint64_t, std::pair<uint8_t*, uint64_t>> mapped;   // iova -> memory, bytes
  std::vector<std::pair<std::string, std::string>> lines;
  std::vector<std::pair<uint8_t, uint64_t>> application;
  std::vector<std::string> crashes;
  int crash_calls = 0, frees = 0;

  Status allocate_buffer(uint8_t, uint64_t bytes, RtkitBuffer* out) override {
    driver::DmaBuffer probe;
    void* memory = arena.allocate_device(bytes, 16384);
    if (!memory) return Status::OutOfMemory;
    __builtin_memset(memory, 0, bytes);
    out->cpu = ByteView(static_cast<uint8_t*>(memory), bytes);
    out->iova = next;
    mapped[next] = {static_cast<uint8_t*>(memory), bytes};
    next += (bytes + 0x3FFF) & ~uint64_t{0x3FFF};
    return Status::Ok;
  }
  void free_buffer(uint8_t, const RtkitBuffer& buffer) override {
    mapped.erase(buffer.iova);
    arena.deallocate(buffer.cpu.data());
    ++frees;
  }
  void application_message(uint8_t endpoint, uint64_t payload) override { application.emplace_back(endpoint, payload); }
  void syslog_line(StringView context, StringView text) override {
    lines.emplace_back(std::string(context.data(), context.size()), std::string(text.data(), text.size()));
  }
  void crashed(ConstByteView log) override {
    ++crash_calls;
    crashes.emplace_back(reinterpret_cast<const char*>(log.data()), log.size() ? strnlen(reinterpret_cast<const char*>(log.data()), log.size()) : 0);
  }
  // The coprocessor sees a buffer through the address field of the reply: the low 44 bits (36 + 12 for the OS log) of the firmware
  // address, the upper-half prefix implied.
  uint8_t* resolve(uint64_t iova, uint64_t bytes) {
    for (auto& [base, region] : mapped) {
      const uint64_t offset = (iova - base) & ((uint64_t{1} << 44) - 1);
      if (offset <= region.second && bytes <= region.second - offset) return region.first + offset;
    }
    return nullptr;
  }
};

struct Rig {
  explicit Rig(FakeAgxAsc::Options options = {}) : asc(options), mailbox(asc, time), host(arena), rtkit(mailbox, time, host) {
    asc.resolve = [this](uint64_t iova, uint64_t bytes) { return host.resolve(iova, bytes); };
    mailbox.start_coprocessor();
  }
  DmaArena arena;
  FakeAgxAsc asc;
  FakeDriverTime time;
  AgxMailbox mailbox;
  Host host;
  AgxRtkit rtkit;
};

bool sent(const FakeAgxAsc& asc, uint8_t endpoint, uint64_t payload) {
  for (const auto& m : asc.received()) if (m.endpoint == endpoint && m.payload == payload) return true;
  return false;
}

void test_boot() {
  Rig rig;
  CHECK(rig.asc.running_bit());
  CHECK(rig.rtkit.send(0x20, 1) == Status::NoDevice);   // not running yet
  CHECK(rig.rtkit.boot() == Status::Ok);
  CHECK(rig.rtkit.running() && rig.rtkit.version() == 12 && rig.asc.version() == 12);
  CHECK(rig.rtkit.iop_power_state() == rtkit::kPowerOn && rig.rtkit.ap_power_state() == rtkit::kPowerOn);
  for (uint8_t e : {0, 1, 2, 3, 4, 8, 0x20, 0x21}) CHECK(rig.rtkit.has_endpoint(e));
  CHECK(!rig.rtkit.has_endpoint(5) && !rig.rtkit.has_endpoint(0x22));
  // Every system endpoint but management started, no application endpoint.
  for (uint8_t e : {1, 2, 3, 4, 8}) CHECK(rig.asc.started(e) && rig.rtkit.endpoint_started(e));
  CHECK(!rig.asc.started(0) && !rig.asc.started(0x20) && !rig.asc.started(0x21));
  // The exact first messages of the handshake.
  const auto received = rig.asc.received();
  CHECK(received.size() >= 4);
  if (received.size() < 4) return;
  CHECK(received[0].endpoint == 0 && received[0].payload == rtkit::hello_reply(12));
  CHECK(received[1].endpoint == 0 && received[1].payload == rtkit::epmap_reply(0, false));
  CHECK(received[2].endpoint == 0 && received[2].payload == rtkit::epmap_reply(1, true));
  CHECK(received[2].payload == ((uint64_t{8} << 52) | (uint64_t{1} << 51) | (uint64_t{1} << 32)) && received[1].payload == ((uint64_t{8} << 52) | 1));
  CHECK(sent(rig.asc, 0, rtkit::start_endpoint(1)) && rtkit::start_endpoint(1) == ((uint64_t{5} << 52) | (uint64_t{1} << 32) | 2));
  CHECK(received.back().endpoint == 0 && received.back().payload == rtkit::set_ap_power_state(rtkit::kPowerOn));
  // Buffers: allocated at the sizes asked for, answered with their addresses.
  CHECK(rig.asc.buffer_bytes(1) == 4 * 4096 && rig.asc.buffer_iova(1) != 0);
  CHECK(rig.asc.buffer_bytes(2) == 2 * 4096 && rig.asc.buffer_bytes(4) == 4096);
  CHECK(rig.asc.buffer_bytes(8) == 0x3000 && rig.asc.buffer_iova(8) == (rig.rtkit.buffer(8)->iova & ((uint64_t{1} << 48) - 1)));
  CHECK(rig.rtkit.buffer(1) && rig.rtkit.buffer(1)->cpu.size() == 4 * 4096 && rig.rtkit.buffer(3) == nullptr);
  CHECK(rig.rtkit.refused_buffers() == 0 && rig.rtkit.unknown_messages() == 0);

  // Application endpoints.
  CHECK(rig.rtkit.send(0x20, 1) == Status::Invalid);          // not started
  CHECK(rig.rtkit.start_endpoint(0x22) == Status::NotFound);  // not announced
  CHECK(rig.rtkit.start_endpoint(0x05) == Status::Invalid);   // a system endpoint
  CHECK(rig.rtkit.start_endpoint(0x20) == Status::Ok && rig.rtkit.start_endpoint(0x21) == Status::Ok);
  CHECK(rig.rtkit.send(0x20, 0x0081000000001234ull) == Status::Ok);
  CHECK(rig.asc.application_messages().size() == 1 && rig.asc.application_messages()[0].payload == 0x0081000000001234ull);
  CHECK(rig.rtkit.send(0x10, 1) == Status::Invalid);
  rig.asc.emit(0x20, 0x0042000000000000ull);
  CHECK(rig.rtkit.poll());
  CHECK(rig.host.application.size() == 1 && rig.host.application[0].first == 0x20 && rig.host.application[0].second == 0x0042000000000000ull);
  CHECK(rig.asc.violations().empty());
}

void test_versions() {
  struct Case {
    uint32_t min, max;
    Status status;
    uint32_t version;
  };
  const Case kCases[] = {{11, 11, Status::Ok, 11}, {11, 15, Status::Ok, 12}, {12, 12, Status::Ok, 12}, {9, 12, Status::Ok, 12},
                         {13, 15, Status::NoDevice, 0}, {9, 10, Status::NoDevice, 0}};
  for (const Case& c : kCases) {
    FakeAgxAsc::Options options;
    options.min_version = c.min;
    options.max_version = c.max;
    Rig rig(options);
    CHECK(rig.rtkit.boot() == c.status);
    CHECK(rig.rtkit.version() == c.version);
    if (c.status != Status::Ok) CHECK(rig.asc.received().empty());   // no reply to a HELLO it cannot speak
  }
}

void test_timeouts() {
  {
    FakeAgxAsc::Options options;
    options.hello_on_run = false;
    Rig rig(options);
    CHECK(rig.rtkit.boot() == Status::TimedOut);
    CHECK(rig.time.total_delay_us() >= AgxRtkit::kWaitTimeoutUs && rig.time.total_delay_us() <= AgxRtkit::kWaitTimeoutUs + 200);
  }
  {
    FakeAgxAsc::Options options;
    options.never_iop_ack = true;
    Rig rig(options);
    CHECK(rig.rtkit.boot() == Status::TimedOut && !rig.rtkit.running());
  }
  {
    FakeAgxAsc::Options options;
    options.never_ap_ack = true;
    Rig rig(options);
    CHECK(rig.rtkit.boot() == Status::TimedOut && !rig.rtkit.running());
  }
  {
    // The IOP acknowledges with QUIESCED instead of ON: the request failed.
    FakeAgxAsc::Options options;
    options.iop_ack_state = 0x10;
    Rig rig(options);
    CHECK(rig.rtkit.boot() == Status::Io && !rig.rtkit.running());
  }
  {
    FakeAgxAsc::Options options;
    options.ap_ack_state = 0x10;
    Rig rig(options);
    CHECK(rig.rtkit.boot() == Status::Io && !rig.rtkit.running());
  }
  {
    // The send FIFO never drains: the HELLO reply cannot go out, and the mailbox's 500 ms send timeout ends the boot.
    FakeAgxAsc::Options options;
    options.a2i_capacity = 0;
    Rig rig(options);
    CHECK(rig.rtkit.boot() == Status::TimedOut);
    CHECK(rig.asc.received().empty() && rig.asc.violations().empty());
  }
}

void test_system_endpoints() {
  Rig rig;
  CHECK(rig.rtkit.boot() == Status::Ok);
  // Syslog entries: read from the buffer, then echoed.
  CHECK(rig.asc.emit_syslog(3, "gpu-fw", "power state 7"));
  CHECK(rig.asc.emit_syslog(7, std::string(30, 'c'), std::string(0x70, 't')));   // both fields full, no NUL inside
  CHECK(rig.asc.emit_syslog(8, "out", "of range"));                              // beyond the 8 entries of INIT
  CHECK(rig.rtkit.poll());
  CHECK(rig.host.lines.size() == 2);
  if (rig.host.lines.size() != 2) return;
  CHECK(rig.host.lines[0].first == "gpu-fw" && rig.host.lines[0].second == "power state 7");
  CHECK(rig.host.lines[1].first == std::string(24, 'c') && rig.host.lines[1].second == std::string(0x60, 't'));
  CHECK((rig.asc.syslog_acks() == std::vector<uint32_t>{3, 7, 8}));
  CHECK(rig.rtkit.unknown_messages() == 1);
  // I/O report: echoed unchanged.
  rig.asc.emit(4, (uint64_t{8} << 52) | 0x123456);
  rig.asc.emit(4, (uint64_t{0xC} << 52) | 0x42);
  rig.asc.emit(4, (uint64_t{3} << 52) | 0x42);   // not one to echo
  rig.asc.emit(3, 0x77);                         // debug: nothing defined
  rig.asc.emit(9, 0x77);                         // an endpoint without a protocol
  rig.asc.emit(0, uint64_t{0x3F} << 52);         // unknown management type
  CHECK(rig.rtkit.poll());
  CHECK((rig.asc.ioreport_echoes() == std::vector<uint64_t>{(uint64_t{8} << 52) | 0x123456, (uint64_t{0xC} << 52) | 0x42}));
  CHECK(rig.rtkit.unknown_messages() == 5);
  CHECK(rig.asc.violations().empty());
}

// Syslog geometry the buffer cannot hold (a truncated buffer): entries past its end are not read, only acknowledged. A flipped bit
// in the index lands outside the INIT count and is treated the same.
void test_syslog_truncated() {
  FakeAgxAsc::Options options;
  options.syslog_entries = 255;
  options.syslog_message_bytes = 0xFF;   // 0x11F-byte entries: 28 of them fit the 8 KiB buffer
  Rig rig(options);
  CHECK(rig.rtkit.boot() == Status::Ok);
  CHECK(rig.asc.emit_syslog(27, "ctx", "last that fits"));
  rig.asc.emit(2, (uint64_t{5} << 52) | 28);    // would end past the buffer
  rig.asc.emit(2, (uint64_t{5} << 52) | 254);
  rig.asc.emit(2, (uint64_t{5} << 52) | (27 ^ 0x80));
  CHECK(rig.rtkit.poll());
  CHECK(rig.host.lines.size() == 1 && rig.rtkit.unknown_messages() == 3);
  CHECK((rig.asc.syslog_acks() == std::vector<uint32_t>{27, 28, 254, 27 ^ 0x80}));
  CHECK(rig.asc.violations().empty());
}

void test_crash() {
  Rig rig;
  CHECK(rig.rtkit.boot() == Status::Ok);
  CHECK(rig.rtkit.start_endpoint(0x20) == Status::Ok);
  const size_t before = rig.asc.received().size();
  rig.asc.crash("panic: GPU fault at 0xdead");
  rig.asc.emit(2, (uint64_t{5} << 52) | 1);   // a syslog message after the crash: not answered
  CHECK(rig.rtkit.poll());
  CHECK(rig.rtkit.crashed() && !rig.rtkit.running() && rig.host.crash_calls == 1 && rig.host.crashes[0] == "panic: GPU fault at 0xdead");
  CHECK(rig.rtkit.send(0x20, 5) == Status::NoDevice && rig.rtkit.start_endpoint(0x21) == Status::NoDevice && rig.rtkit.shutdown() == Status::NoDevice);
  CHECK(rig.asc.received().size() == before);   // nothing sent after the crash

  // A crash during the handshake.
  FakeAgxAsc::Options options;
  options.never_iop_ack = true;
  Rig early(options);
  early.asc.emit(1, (uint64_t{1} << 52) | (uint64_t{4} << 44));   // the buffer request ...
  early.asc.emit(1, (uint64_t{1} << 52) | (uint64_t{4} << 44));   // ... and at once the crash
  CHECK(early.rtkit.boot() == Status::NoDevice && early.host.crash_calls == 1);
}

void test_refused_buffers() {
  FakeAgxAsc::Options options;
  options.iova_for[2] = 0x8000;   // the syslog names memory of its own
  Rig rig(options);
  CHECK(rig.rtkit.boot() == Status::Ok);
  CHECK(rig.rtkit.refused_buffers() == 1 && rig.rtkit.buffer(2) == nullptr && rig.asc.buffer_iova(2) == 0);
  CHECK(rig.asc.emit_syslog(0, "a", "b") == false);   // no buffer: the model cannot write an entry
  rig.asc.emit(2, (uint64_t{5} << 52) | 0);
  CHECK(rig.rtkit.poll() && rig.host.lines.empty() && rig.asc.syslog_acks().size() == 1);   // still acknowledged

  // A second request on an endpoint that has its buffer: answered with the same buffer when it fits, refused when it is larger.
  rig.asc.emit(4, (uint64_t{1} << 52) | (uint64_t{1} << 44));
  rig.asc.emit(4, (uint64_t{1} << 52) | (uint64_t{2} << 44));
  CHECK(rig.rtkit.poll() && rig.rtkit.refused_buffers() == 2 && rig.rtkit.buffer(4)->cpu.size() == 4096);

  // Memory running out at every allocation of the handshake: the boot still completes, the buffers that failed are refused, and
  // nothing is left allocated when the layer goes away.
  for (uint32_t n = 0; n < 8; ++n) {
    DmaArena* arena = nullptr;
    uint64_t live_before = 0;
    {
      Rig failing;
      arena = &failing.arena;
      live_before = failing.arena.live_device_allocations();
      failing.arena.fail_after(n, true);
      CHECK(failing.rtkit.boot() == Status::Ok);
      const uint32_t expected_refused = n < 4 ? 4 - n : 0;
      CHECK(failing.rtkit.refused_buffers() == expected_refused);
      failing.arena.clear_failures();
      failing.rtkit.~AgxRtkit();
      new (&failing.rtkit) AgxRtkit(failing.mailbox, failing.time, failing.host);
      CHECK(failing.arena.live_device_allocations() == live_before);
    }
    (void)arena;
  }
}

void test_shutdown() {
  Rig rig;
  CHECK(rig.rtkit.boot() == Status::Ok);
  CHECK(rig.rtkit.start_endpoint(0x20) == Status::Ok && rig.rtkit.start_endpoint(0x21) == Status::Ok);
  const size_t before = rig.asc.received().size();
  CHECK(rig.rtkit.shutdown() == Status::Ok);
  const auto received = rig.asc.received();
  CHECK(received.size() == before + 4);
  CHECK(received[before].payload == rtkit::start_endpoint(0x20, 1) && received[before + 1].payload == rtkit::start_endpoint(0x21, 1));
  CHECK(received[before + 2].payload == rtkit::set_ap_power_state(rtkit::kPowerQuiesced));
  CHECK(received[before + 3].payload == rtkit::set_iop_power_state(rtkit::kPowerQuiesced));
  CHECK(rig.asc.stopped(0x20) && rig.asc.stopped(0x21) && rig.asc.ap_state() == 0x10 && rig.asc.iop_state() == 0x10);
  CHECK(!rig.rtkit.running() && rig.rtkit.send(0x20, 1) == Status::NoDevice);
  CHECK(rig.asc.violations().empty());

  FakeAgxAsc::Options options;
  options.iop_ack_state_later = 0x20;   // the IOP refuses to quiesce
  Rig stubborn(options);
  CHECK(stubborn.rtkit.boot() == Status::Ok && stubborn.rtkit.shutdown() == Status::Io);
}

}  // namespace

int main() {
  setvbuf(stdout, nullptr, _IONBF, 0);
  test_boot();
  test_versions();
  test_timeouts();
  test_system_endpoints();
  test_syslog_truncated();
  test_crash();
  test_refused_buffers();
  test_shutdown();
  if (g_failed) {
    printf("AgxRtkitTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AgxRtkitTest: all passed\n");
  return 0;
}
