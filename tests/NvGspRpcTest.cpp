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

// The RPC engine (GspRm.md 6, 10.4, 10.5, 14.2), the boot RPCs (7.1 step 5, 7.6) and the common preparation (7.1, 7.2 step 1) on one thread,
// against the GSP-side models of tests/FakeNvGspQueue.hpp and tests/FakeNvGspRm.hpp: the four wait policies, sequence numbers, events
// dispatched in order while waiting (also from a sink that itself waits for a reply), RM and transport status mapping, malformed replies,
// timeouts and late replies, a corrupt queue, memory running out at every allocation; GspSystemInfo of both versions and the registry
// table byte by byte; the flush registers of every family, the GFW wait and the WPR2 check.
#include <stdio.h>
#include <string.h>
#include <string>
#include <vector>
#include "DmaArena.hpp"
#include "FakeDriverTime.hpp"
#include "FakeNvGspQueue.hpp"
#include "FakeNvGspRm.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/GspRm/NvGspBootRpc.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/GspRm/NvGspPrepare.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/GspRm/NvGspRpc.hpp"
#include "RegisterModel.hpp"

using namespace hardware::nv_gsp;
using drivertest::DmaArena;
using drivertest::FakeDriverTime;
using drivertest::FakeNvGspQueue;
using drivertest::FakeNvGspRm;
using drivertest::RegisterModel;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

using S = NvGspRpcStatus;
constexpr uint32_t kDoorbell = 0x110c00;

uint32_t get32v(const std::vector<uint8_t>& v, uint64_t at) { return FakeNvGspRm::get32(v, at); }
uint32_t get32b(ConstByteView v, uint64_t at) {
  uint32_t value = 0;
  for (uint32_t i = 0; i < 4; ++i) value |= uint32_t{v[at + i]} << (8 * i);
  return value;
}
uint64_t get64b(ConstByteView v, uint64_t at) { return get32b(v, at) | uint64_t{get32b(v, at + 4)} << 32; }

struct Recorder final : INvGspEventSink {
  struct Seen {
    uint32_t number;
    bool known;
    std::vector<uint8_t> payload;
  };
  NvGspVersion version = NvGspVersion::R535;
  std::vector<Seen> seen;
  std::function<void(Event, ConstByteView)> hook;
  void on_event(Event event, ConstByteView payload) override {
    seen.push_back({nv_gsp_event_number(version, event), true, std::vector<uint8_t>(payload.begin(), payload.end())});
    if (hook) hook(event, payload);
  }
  void on_unknown_event(uint32_t number, ConstByteView payload) override {
    seen.push_back({number, false, std::vector<uint8_t>(payload.begin(), payload.end())});
  }
};

struct Rig {
  DmaArena arena;
  FakeDriverTime time;
  RegisterModel bar0{"bar0", 16u << 20};
  NvGspVersion version;
  NvGspQueue queue{arena};
  FakeNvGspQueue gsp_queue{nullptr, 0};
  FakeNvGspRm* gsp = nullptr;
  FakeNvGspRm gsp_storage{gsp_queue};
  NvGspRpc rpc;
  Recorder sink;
  bool responding = false;

  explicit Rig(NvGspVersion v = NvGspVersion::R535) : version(v), rpc(arena, queue, v, bar0, time) {
    sink.version = v;
    rpc.set_event_sink(&sink);
  }
  bool up() {
    if (!queue.allocate(nv_gsp_rpc_number(version, Rpc::ContinuationRecord))) return false;
    gsp_queue = FakeNvGspQueue(queue.shared().data(), queue.geometry().shared_address);
    gsp_queue.check_setup();
    gsp_queue.init_status_queue();
    gsp = &gsp_storage;
    return true;
  }
  // GSP services the command queue every 50 us of driver waiting.
  void respond() {
    responding = true;
    arm();
  }
  void arm() {
    time.at(50, [this] {
      if (!responding) return;
      gsp->service();
      arm();
    });
  }
};

std::vector<uint8_t> bytes_of(ConstByteView v) { return std::vector<uint8_t>(v.begin(), v.end()); }

void test_control_reply() {
  Rig rig;
  CHECK(rig.up());
  rig.respond();
  rig.gsp->hook = [](const FakeNvGspRm::Command& command, std::vector<uint8_t>& reply, uint32_t&) {
    for (uint64_t i = 24; i < reply.size(); ++i) reply[i] = static_cast<uint8_t>(reply[i] + 1);   // RM writes output parameters
    (void)command;
    return true;
  };
  uint8_t params[12] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12};
  const NvGspRmResult result = nv_gsp_rm_control(rig.rpc, 0xc1d00001, 0xbeef0002, 0x20800a5c, ByteView(params, sizeof(params)));
  CHECK(result.ok());
  CHECK_EQ(result.rm_status, 0);
  for (uint32_t i = 0; i < 12; ++i) CHECK_EQ(params[i], i + 2);
  CHECK_EQ(rig.gsp->log.size(), 1);
  const FakeNvGspRm::Command& sent = rig.gsp->log[0];
  CHECK_EQ(sent.function, 76);
  CHECK_EQ(sent.sequence, 1);
  CHECK_EQ(sent.payload.size(), 24 + 12);
  CHECK_EQ(get32v(sent.payload, 0x00), 0xc1d00001);
  CHECK_EQ(get32v(sent.payload, 0x04), 0xbeef0002);
  CHECK_EQ(get32v(sent.payload, 0x08), 0x20800a5c);
  CHECK_EQ(get32v(sent.payload, 0x0c), 0);
  CHECK_EQ(get32v(sent.payload, 0x10), 12);
  CHECK_EQ(get32v(sent.payload, 0x14), 0);
  CHECK(rig.bar0.writes_to(kDoorbell).size() == 1);
  CHECK(rig.gsp_queue.violations.empty());

  // The next RPC has the next sequence number.
  CHECK(nv_gsp_rm_control(rig.rpc, 1, 2, 3, ByteView(params, 4)).ok());
  CHECK_EQ(rig.gsp->log[1].sequence, 2);
}

void test_alloc_and_free() {
  for (const NvGspVersion version : {NvGspVersion::R535, NvGspVersion::R570}) {
    Rig rig(version);
    CHECK(rig.up());
    rig.respond();
    rig.gsp->hook = [](const FakeNvGspRm::Command& command, std::vector<uint8_t>& reply, uint32_t&) {
      if (command.function == FakeNvGspRm::kAlloc) FakeNvGspRm::put32(reply, 0x20, 0x5a5a5a5a);   // RM fills a parameter
      return true;
    };
    const uint8_t params[8] = {0xaa, 0xbb, 0xcc, 0xdd, 0, 0, 0, 0};
    ByteBuffer out(rig.arena);
    const NvGspRmResult alloc = nv_gsp_rm_alloc(rig.rpc, 0xc1d00000, 0xde000000, 0xde000001, 0x2080, ConstByteView(params, 8), &out);
    CHECK(alloc.ok());
    CHECK_EQ(out.size(), 8);
    CHECK_EQ(get32b(out.view(), 0), 0x5a5a5a5a);
    const FakeNvGspRm::Command& sent = rig.gsp->log[0];
    CHECK_EQ(sent.function, nv_gsp_rpc_number(version, Rpc::GspRmAlloc));
    CHECK_EQ(sent.function, 103);
    CHECK_EQ(sent.payload.size(), 32 + 8);
    CHECK_EQ(get32v(sent.payload, 0x00), 0xc1d00000);
    CHECK_EQ(get32v(sent.payload, 0x04), 0xde000000);
    CHECK_EQ(get32v(sent.payload, 0x08), 0xde000001);
    CHECK_EQ(get32v(sent.payload, 0x0c), 0x2080);
    CHECK_EQ(get32v(sent.payload, 0x14), 8);
    CHECK_EQ(get32v(sent.payload, 0x20), 0xddccbbaa);

    const NvGspRmResult freed = nv_gsp_rm_free(rig.rpc, 0xc1d00000, 0xde000001);
    CHECK(freed.ok());
    const FakeNvGspRm::Command& free_command = rig.gsp->log[1];
    CHECK_EQ(free_command.function, 10);
    CHECK_EQ(free_command.payload.size(), 16);
    CHECK_EQ(get32v(free_command.payload, 0x0), 0xc1d00000);
    CHECK_EQ(get32v(free_command.payload, 0x4), 0);
    CHECK_EQ(get32v(free_command.payload, 0x8), 0xde000001);
  }
}

void test_rm_status_mapping() {
  CHECK(nv_gsp_rm_status(0) == S::Ok);
  CHECK(nv_gsp_rm_status(0x55) == S::Busy);
  CHECK(nv_gsp_rm_status(0x66) == S::Busy);
  CHECK(nv_gsp_rm_status(0x51) == S::RmNoMemory);
  CHECK(nv_gsp_rm_status(0x1f) == S::RmInvalid);
  CHECK(nv_gsp_rm_status(0x56) == S::RmInvalid);
  const struct {
    uint32_t status;
    S expected;
  } cases[] = {{0x55, S::Busy}, {0x66, S::Busy}, {0x51, S::RmNoMemory}, {0x1f, S::RmInvalid}};
  for (const auto& c : cases) {
    Rig rig;
    CHECK(rig.up());
    rig.respond();
    rig.gsp->rm_status = c.status;
    uint8_t params[4] = {};
    const NvGspRmResult control = nv_gsp_rm_control(rig.rpc, 1, 2, 3, ByteView(params, 4));
    CHECK(control.status == c.expected);
    CHECK_EQ(control.rm_status, c.status);
    ByteBuffer out(rig.arena);
    const NvGspRmResult alloc = nv_gsp_rm_alloc(rig.rpc, 1, 2, 3, 4, ConstByteView(params, 4), &out);
    CHECK(alloc.status == c.expected);
    CHECK_EQ(alloc.rm_status, c.status);
    CHECK_EQ(out.size(), 0);   // no parameters handed out on an RM error
    const NvGspRmResult freed = nv_gsp_rm_free(rig.rpc, 1, 3);
    CHECK(freed.status == c.expected);
  }
}

void test_transport_and_bad_replies() {
  // rpc_result non-zero: transport failure, whatever the payload says.
  {
    Rig rig;
    CHECK(rig.up());
    rig.respond();
    rig.gsp->hook = [](const FakeNvGspRm::Command&, std::vector<uint8_t>&, uint32_t& result) {
      result = 0x1f;
      return true;
    };
    uint8_t params[4] = {};
    CHECK(nv_gsp_rm_control(rig.rpc, 1, 2, 3, ByteView(params, 4)).status == S::Transport);
  }
  // Replies that do not answer the request.
  const std::function<void(std::vector<uint8_t>&)> breakers[] = {
      [](std::vector<uint8_t>& r) { r.resize(10); },                     // shorter than the header
      [](std::vector<uint8_t>& r) { FakeNvGspRm::put32(r, 0x0, 99); },   // another client
      [](std::vector<uint8_t>& r) { FakeNvGspRm::put32(r, 0x4, 99); },   // another object
      [](std::vector<uint8_t>& r) { FakeNvGspRm::put32(r, 0x8, 99); },   // another command
      [](std::vector<uint8_t>& r) { FakeNvGspRm::put32(r, 0x10, 5); },   // other parameter size
      [](std::vector<uint8_t>& r) { r.resize(24 + 2); },                 // parameters cut short
  };
  for (const auto& breaker : breakers) {
    Rig rig;
    CHECK(rig.up());
    rig.respond();
    rig.gsp->hook = [&](const FakeNvGspRm::Command&, std::vector<uint8_t>& reply, uint32_t&) {
      breaker(reply);
      return true;
    };
    uint8_t params[4] = {9, 9, 9, 9};
    CHECK(nv_gsp_rm_control(rig.rpc, 1, 2, 3, ByteView(params, 4)).status == S::BadReply);
    CHECK_EQ(params[0], 9);   // nothing copied from a reply that does not answer
  }
  // An alloc reply naming another object, and a free reply naming another client.
  {
    Rig rig;
    CHECK(rig.up());
    rig.respond();
    rig.gsp->hook = [](const FakeNvGspRm::Command& command, std::vector<uint8_t>& reply, uint32_t&) {
      if (command.function == FakeNvGspRm::kAlloc) FakeNvGspRm::put32(reply, 0x8, 7);
      if (command.function == FakeNvGspRm::kFree) FakeNvGspRm::put32(reply, 0x0, 7);
      return true;
    };
    CHECK(nv_gsp_rm_alloc(rig.rpc, 1, 2, 3, 4, ConstByteView(), nullptr).status == S::BadReply);
    CHECK(nv_gsp_rm_free(rig.rpc, 1, 3).status == S::BadReply);
  }
}

void test_events_while_waiting() {
  Rig rig;
  CHECK(rig.up());
  rig.respond();
  const uint32_t post_event = nv_gsp_event_number(rig.version, Event::PostEvent);
  const uint32_t os_error = nv_gsp_event_number(rig.version, Event::OsErrorLog);
  rig.gsp->hook = [&](const FakeNvGspRm::Command&, std::vector<uint8_t>&, uint32_t&) {
    // Before the reply: two events, one unknown event and one with a transport error (dropped).
    rig.gsp_queue.post(post_event, 0, {1, 2, 3});
    rig.gsp_queue.post(0x1fff, 0, {4});
    rig.gsp_queue.post(os_error, 0, {5}, 0x1f);
    rig.gsp_queue.post(os_error, 0, {6, 7});
    return true;
  };
  uint8_t params[4] = {};
  CHECK(nv_gsp_rm_control(rig.rpc, 1, 2, 3, ByteView(params, 4)).ok());
  CHECK_EQ(rig.sink.seen.size(), 3);
  if (rig.sink.seen.size() == 3) {
    CHECK_EQ(rig.sink.seen[0].number, post_event);
    CHECK(rig.sink.seen[0].known);
    CHECK(rig.sink.seen[0].payload == std::vector<uint8_t>({1, 2, 3}));
    CHECK_EQ(rig.sink.seen[1].number, 0x1fff);
    CHECK(!rig.sink.seen[1].known);
    CHECK_EQ(rig.sink.seen[2].number, os_error);
    CHECK(rig.sink.seen[2].payload == std::vector<uint8_t>({6, 7}));
  }
  CHECK_EQ(rig.rpc.dropped_events(), 1);
  CHECK_EQ(rig.rpc.events_dispatched(), 3);
}

void test_poll_reply_defers_events() {
  Rig rig;
  CHECK(rig.up());
  rig.respond();
  const uint32_t event = nv_gsp_event_number(rig.version, Event::GspRunCpuSequencer);
  rig.gsp->hook = [&](const FakeNvGspRm::Command&, std::vector<uint8_t>&, uint32_t&) {
    rig.gsp_queue.post(event, 0, {0xee});
    return true;
  };
  uint8_t request[8] = {1, 2, 3, 4, 5, 6, 7, 8};
  ByteBuffer reply(rig.arena);
  CHECK(rig.rpc.call(Rpc::GetGspStaticInfo, ConstByteView(request, 8), NvGspWait::PollReply, &reply) == S::Ok);
  CHECK(bytes_of(reply.view()) == std::vector<uint8_t>({1, 2, 3, 4, 5, 6, 7, 8}));
  CHECK(rig.sink.seen.empty());   // not dispatched by a polling caller
  CHECK(rig.rpc.drain() == S::Ok);
  CHECK_EQ(rig.sink.seen.size(), 1);
  if (!rig.sink.seen.empty()) CHECK_EQ(rig.sink.seen[0].number, event);
}

void test_no_reply_and_no_sequence() {
  Rig rig;
  CHECK(rig.up());
  uint8_t payload[3] = {7, 8, 9};
  CHECK(rig.rpc.call(Rpc::GspRmControl, ConstByteView(payload, 3), NvGspWait::NoReply, nullptr) == S::Ok);
  CHECK(rig.rpc.call(Rpc::GspSetSystemInfo, ConstByteView(payload, 3), NvGspWait::NoSequence, nullptr) == S::Ok);
  CHECK(rig.rpc.call(Rpc::GspRmControl, ConstByteView(payload, 3), NvGspWait::NoReply, nullptr) == S::Ok);
  CHECK_EQ(rig.time.delay_count(), 0);   // nobody waited
  rig.gsp->service();
  CHECK_EQ(rig.gsp->log.size(), 3);
  if (rig.gsp->log.size() == 3) {
    CHECK_EQ(rig.gsp->log[0].sequence, 1);
    CHECK_EQ(rig.gsp->log[1].sequence, 0);
    CHECK_EQ(rig.gsp->log[1].function, 72);
    CHECK_EQ(rig.gsp->log[2].sequence, 2);   // sequence 0 consumed no number
  }
  // The two replies arrive later: nobody waits, they are counted and dropped.
  CHECK(rig.rpc.drain() == S::Ok);
  CHECK_EQ(rig.rpc.unexpected_replies(), 2);
}

void test_reply_matching() {
  // A reply with sequence 0 goes to the oldest waiter of its function; one with another waiter's sequence is not taken by this one.
  Rig rig;
  CHECK(rig.up());
  rig.respond();
  rig.gsp->hook = [&](const FakeNvGspRm::Command& command, std::vector<uint8_t>& reply, uint32_t&) {
    // First a stray reply of the same function with a foreign sequence, then the real one without a sequence.
    std::vector<uint8_t> stray = reply;
    FakeNvGspRm::put32(stray, 0x0c, 0x1f);
    rig.gsp_queue.post(command.function, command.sequence + 100, stray);
    rig.gsp_queue.post(command.function, 0, reply);
    return false;
  };
  uint8_t params[4] = {};
  const NvGspRmResult result = nv_gsp_rm_control(rig.rpc, 1, 2, 3, ByteView(params, 4));
  CHECK(result.ok());
  CHECK_EQ(rig.rpc.unexpected_replies(), 1);
}

void test_timeout_and_late_reply() {
  Rig rig;
  CHECK(rig.up());
  rig.respond();
  rig.gsp->silent = true;
  uint8_t params[4] = {};
  const uint64_t before = rig.time.now_us();
  CHECK(nv_gsp_rm_control(rig.rpc, 1, 2, 3, ByteView(params, 4)).status == S::Timeout);
  CHECK(rig.time.now_us() - before >= NvGspRpc::kReplyTimeoutUs);
  CHECK(rig.time.now_us() - before < NvGspRpc::kReplyTimeoutUs + 1000);
  // The late reply finds no waiter; the next RPC still gets its own reply.
  rig.gsp->silent = false;
  std::vector<uint8_t> late(24 + 4, 0);
  FakeNvGspRm::put32(late, 0, 1);
  rig.gsp_queue.post(76, 1, late);
  CHECK(nv_gsp_rm_control(rig.rpc, 1, 2, 3, ByteView(params, 4)).ok());
  CHECK_EQ(rig.rpc.unexpected_replies(), 1);
}

void test_reentrant_sink() {
  // A sink that sends an RPC and waits for its reply while it handles an event.
  Rig rig;
  CHECK(rig.up());
  rig.respond();
  const uint32_t post_event = nv_gsp_event_number(rig.version, Event::PostEvent);
  bool first = true;
  rig.gsp->hook = [&](const FakeNvGspRm::Command& command, std::vector<uint8_t>&, uint32_t&) {
    if (first && command.function == FakeNvGspRm::kControl) {
      first = false;
      rig.gsp_queue.post(post_event, 0, {1});
      rig.gsp_queue.post(post_event, 0, {2});
    }
    return true;
  };
  std::vector<int> order;
  rig.sink.hook = [&](Event, ConstByteView payload) {
    order.push_back(payload[0]);
    if (payload[0] == 1) {
      uint8_t inner[4] = {};
      CHECK(nv_gsp_rm_control(rig.rpc, 5, 6, 7, ByteView(inner, 4)).ok());
      order.push_back(100);
    }
  };
  uint8_t params[4] = {};
  CHECK(nv_gsp_rm_control(rig.rpc, 1, 2, 3, ByteView(params, 4)).ok());
  CHECK(order == std::vector<int>({1, 100, 2}));   // event 2 waited for the sink of event 1 to finish
}

void test_corrupt_queue() {
  Rig rig;
  CHECK(rig.up());
  rig.gsp_queue.set_status_write_pointer(70);   // out of range
  CHECK(rig.rpc.drain() == S::Corrupt);
  CHECK(rig.rpc.broken());
  uint8_t params[4] = {};
  CHECK(nv_gsp_rm_control(rig.rpc, 1, 2, 3, ByteView(params, 4)).status == S::Corrupt);
}

void test_not_in_version() {
  Rig rig;
  CHECK(rig.up());
  uint16_t missing = 0xffff;
  for (uint16_t i = 0; i < static_cast<uint16_t>(Rpc::Count); ++i) {
    if (nv_gsp_rpc_number(NvGspVersion::R535, static_cast<Rpc>(i)) == kNoNumber) {
      missing = i;
      break;
    }
  }
  CHECK(missing != 0xffff);
  CHECK(rig.rpc.call(static_cast<Rpc>(missing), ConstByteView(), NvGspWait::Reply, nullptr) == S::NotInVersion);
  CHECK(rig.bar0.writes_to(kDoorbell).empty());
}

void test_out_of_memory() {
  // Every heap allocation of a control call fails once in turn; the call fails cleanly and leaves nothing behind.
  bool succeeded = false;
  for (uint32_t n = 0; n < 64 && !succeeded; ++n) {
    Rig rig;
    CHECK(rig.up());
    rig.respond();
    const uint64_t heap = rig.arena.live_heap_allocations(), device = rig.arena.live_device_allocations();
    rig.arena.fail_after(n);
    uint8_t params[4] = {1, 2, 3, 4};
    const NvGspRmResult result = nv_gsp_rm_control(rig.rpc, 1, 2, 3, ByteView(params, 4));
    rig.arena.clear_failures();
    if (result.ok()) {
      succeeded = true;
    } else {
      CHECK(result.status == S::OutOfMemory);
    }
    CHECK(rig.arena.live_device_allocations() == device);
    CHECK(rig.arena.live_heap_allocations() <= heap + 3);   // the engine's own buffers (message, backlog, dispatch) may have grown
    // The engine keeps working afterwards.
    CHECK(nv_gsp_rm_control(rig.rpc, 1, 2, 3, ByteView(params, 4)).ok());
  }
  CHECK(succeeded);
}

// --- boot RPCs (7.6)

NvGspSystemInfoInput sample_system() {
  NvGspSystemInfoInput in;
  in.bar0 = 0xf6000000;
  in.bar1 = 0x38000000000;
  in.instance_bar = 0x3a000000000;
  in.pci_domain = 0x0002;
  in.pci_bus = 0x41;
  in.pci_device = 3;
  in.pci_function = 1;
  in.vendor_id = 0x10de;
  in.device_id = 0x2684;
  in.subsystem_vendor_id = 0x1043;
  in.subsystem_id = 0x88e2;
  in.revision = 0xa1;
  in.max_user_va = 0x7ffffffff000;
  in.primary = true;
  in.acpi.dod.status = 0;
  in.acpi.dod.count = 2;
  in.acpi.dod.ids[0] = 0x80000100;
  in.acpi.dod.ids[1] = 0x80000200;
  in.acpi.jt.status = 0;
  in.acpi.jt.caps = 0x12345;
  in.acpi.jt.revision = 0x200;
  in.acpi.jt.sbios_caps = true;
  in.acpi.mux.count = 1;
  in.acpi.mux.entries[0] = {0x80000100, 3, 0, 4, 0};
  in.acpi.caps.status = 0;
  in.acpi.caps.optimus_caps = 0xabcd;
  return in;
}

void test_system_info() {
  DmaArena arena;
  CHECK_EQ(nv_gsp_domain_bus_device(2, 0x41, 3), 0x0000000200004103ull);
  const NvGspSystemInfoInput in = sample_system();
  ByteBuffer out(arena);
  // 535.113.01 layout (GspRm.R535Structures.md): 0x298 bytes.
  CHECK(nv_gsp_build_system_info(NvGspVersion::R535, in, out));
  CHECK_EQ(out.size(), 0x298);
  ConstByteView v = out.view();
  CHECK_EQ(get64b(v, 0x000), 0xf6000000);
  CHECK_EQ(get64b(v, 0x008), 0x38000000000);
  CHECK_EQ(get64b(v, 0x010), 0x3a000000000);
  CHECK_EQ(get64b(v, 0x018), 0x0000000200004103ull);
  CHECK_EQ(get64b(v, 0x020), 0);
  CHECK_EQ(get64b(v, 0x038), 0x7ffffffff000);
  CHECK_EQ(get32b(v, 0x040), 0x088000);
  CHECK_EQ(get32b(v, 0x044), 0x1000);
  const uint32_t acpi = 0x078;
  CHECK_EQ(v[acpi + 0], 1);                          // bValid
  CHECK_EQ(get32b(v, acpi + 0x04), 0);               // _DOD status
  CHECK_EQ(get32b(v, acpi + 0x08), 8);               // list length in bytes
  CHECK_EQ(get32b(v, acpi + 0x0c), 0x80000100);
  CHECK_EQ(get32b(v, acpi + 0x10), 0x80000200);
  CHECK_EQ(get32b(v, acpi + 0x4c), 0);               // JT status
  CHECK_EQ(get32b(v, acpi + 0x50), 0x12345);
  CHECK_EQ(v[acpi + 0x54] | v[acpi + 0x55] << 8, 0x200);
  CHECK_EQ(v[acpi + 0x56], 1);
  CHECK_EQ(get32b(v, acpi + 0x58), 1);               // mux tableLen
  CHECK_EQ(get32b(v, acpi + 0x5c), 0x80000100);      // mode table[0]
  CHECK_EQ(get32b(v, acpi + 0x60), 3);
  CHECK_EQ(get32b(v, acpi + 0x11c + 4), 4);          // part table[0].mode
  CHECK_EQ(get32b(v, acpi + 0x1dc), 0);              // caps status
  CHECK_EQ(get32b(v, acpi + 0x1e0), 0xabcd);
  for (uint32_t i = 0x25c; i < 0x298; ++i) CHECK_EQ(v[i], 0);   // hypervisor, VF info: 0

  // 570.144 layout: 0x3a0 bytes, the PCI identification and bIsPrimary; no mux data.
  CHECK(nv_gsp_build_system_info(NvGspVersion::R570, in, out));
  CHECK_EQ(out.size(), 0x3a0);
  v = out.view();
  CHECK_EQ(get64b(v, 0x018), 0);                     // gpuPhysIoAddr
  CHECK_EQ(get64b(v, 0x020), 0x0000000200004103ull);
  CHECK_EQ(get64b(v, 0x048), 0x7ffffffff000);
  CHECK_EQ(get32b(v, 0x050), 0x088000);
  CHECK_EQ(get32b(v, 0x054), 0x1000);
  CHECK_EQ(get32b(v, 0x058), 0x268410de);
  CHECK_EQ(get32b(v, 0x05c), 0x88e21043);
  CHECK_EQ(get32b(v, 0x060), 0xa1);
  CHECK_EQ(v[0x380], 1);
  CHECK_EQ(v[0x38c], 0);
  const uint32_t acpi7 = 0x0a0;
  CHECK_EQ(get32b(v, acpi7 + 0x08), 8);
  CHECK_EQ(get32b(v, acpi7 + 0x58), 0);              // mux left empty
  CHECK_EQ(get32b(v, acpi7 + 0x29c), 0);             // caps status at its 570 offset
  CHECK_EQ(get32b(v, acpi7 + 0x2a0), 0xabcd);

  // Absent methods keep NV_ERR_NOT_SUPPORTED.
  NvGspSystemInfoInput bare;
  CHECK(nv_gsp_build_system_info(NvGspVersion::R535, bare, out));
  CHECK_EQ(get32b(out.view(), acpi + 0x04), 0x56);
  CHECK_EQ(get32b(out.view(), acpi + 0x4c), 0x56);
  CHECK_EQ(get32b(out.view(), acpi + 0x1dc), 0x56);

  // Inputs that cannot be encoded.
  NvGspSystemInfoInput bad = in;
  bad.pci_device = 32;
  CHECK(!nv_gsp_build_system_info(NvGspVersion::R535, bad, out));
  bad = in;
  bad.acpi.dod.count = 17;
  CHECK(!nv_gsp_build_system_info(NvGspVersion::R570, bad, out));
  bad = in;
  bad.acpi.mux.count = 17;
  CHECK(!nv_gsp_system_info_valid(bad));
}

void test_registry() {
  DmaArena arena;
  NvGspRegistry registry(arena);
  CHECK(registry.add_defaults());
  CHECK_EQ(registry.count(), 3);
  ByteBuffer out(arena);
  CHECK(registry.build(out));
  // 8 + 3 x 16 entries, then "RMSecBusResetEnable\0RMForcePcieConfigSave\0RMDevidCheckIgnore\0".
  const char names[] = "RMSecBusResetEnable\0RMForcePcieConfigSave\0RMDevidCheckIgnore";
  const uint32_t names_bytes = sizeof(names);
  CHECK_EQ(out.size(), 8 + 48 + names_bytes);
  ConstByteView v = out.view();
  CHECK_EQ(get32b(v, 0), out.size());
  CHECK_EQ(get32b(v, 4), 3);
  const uint32_t offsets[3] = {56, 56 + 20, 56 + 20 + 22};
  for (uint32_t i = 0; i < 3; ++i) {
    const uint32_t e = 8 + 16 * i;
    CHECK_EQ(get32b(v, e + 0), offsets[i]);
    CHECK_EQ(v[e + 4], 1);
    CHECK_EQ(get32b(v, e + 8), 1);
    CHECK_EQ(get32b(v, e + 12), 4);
  }
  CHECK(memcmp(v.data() + 56, names, names_bytes) == 0);

  // User DWORD keys: new and replaced, hex and decimal, blanks and empty items; all or nothing.
  CHECK(registry.set_user_dwords(" RMDevidCheckIgnore = 0 ; ;RmFoo=0x1F;RmBar=42"));
  CHECK_EQ(registry.count(), 5);
  CHECK(registry.build(out));
  v = out.view();
  CHECK_EQ(get32b(v, 8 + 16 * 2 + 8), 0);
  CHECK_EQ(get32b(v, 8 + 16 * 3 + 8), 0x1f);
  CHECK_EQ(get32b(v, 8 + 16 * 4 + 8), 42);
  for (const char* bad : {"RmX", "=1", "RmX=", "RmX=0x", "RmX=12a", "RmX=4294967296", "RmY=1;RmX=-1", "RmX=0xg"}) {
    CHECK(!registry.set_user_dwords(bad));
  }
  CHECK_EQ(registry.count(), 5);   // nothing from the rejected strings
  CHECK(registry.set_user_dwords(""));
  CHECK(registry.set_user_dwords("RmMax=4294967295"));

  // BINARY and STRING values follow the names.
  NvGspRegistry other(arena);
  const uint8_t blob[3] = {0xde, 0xad, 0xbe};
  CHECK(other.set_binary("Blob", ConstByteView(blob, 3)));
  CHECK(other.set_string("Text", "hi"));
  CHECK(other.build(out));
  v = out.view();
  const uint32_t names_end = 8 + 32 + 5 + 5;
  CHECK_EQ(get32b(v, 0), names_end + 3 + 3);
  CHECK_EQ(v[8 + 4], 2);
  CHECK_EQ(get32b(v, 8 + 8), names_end);
  CHECK_EQ(get32b(v, 8 + 12), 3);
  CHECK_EQ(v[24 + 4], 3);
  CHECK_EQ(get32b(v, 24 + 8), names_end + 3);
  CHECK_EQ(get32b(v, 24 + 12), 3);
  CHECK(memcmp(v.data() + names_end, "\xde\xad\xbehi", 6) == 0);
  CHECK_EQ(v[names_end + 5], 0);

  // Bad names and the key limit.
  CHECK(!other.set_dword("", 1));
  CHECK(!other.set_dword("a=b", 1));
  CHECK(!other.set_dword(StringView("a\0b", 3), 1));
  CHECK(!other.set_dword("0123456789012345678901234567890123456789012345678901234567890123456789", 1));
  NvGspRegistry full(arena);
  char name[8];
  for (uint32_t i = 0; i < NvGspRegistry::kMaxKeys; ++i) {
    snprintf(name, sizeof(name), "K%u", i);
    CHECK(full.set_dword(name, i));
  }
  CHECK(!full.set_dword("Extra", 1));
  CHECK(full.set_dword("K3", 9));   // replacing still works
}

void test_send_boot_rpcs() {
  for (const NvGspVersion version : {NvGspVersion::R535, NvGspVersion::R570}) {
    Rig rig(version);
    CHECK(rig.up());
    NvGspRegistry registry(rig.arena);
    CHECK(registry.add_defaults());
    CHECK(nv_gsp_send_boot_rpcs(rig.rpc, sample_system(), registry) == S::Ok);
    CHECK_EQ(rig.time.delay_count(), 0);   // queued, nobody waits
    rig.gsp->service();
    CHECK_EQ(rig.gsp->log.size(), 2);
    if (rig.gsp->log.size() != 2) continue;
    CHECK_EQ(rig.gsp->log[0].function, 72);
    CHECK_EQ(rig.gsp->log[0].sequence, 0);
    CHECK_EQ(rig.gsp->log[0].payload.size(), version == NvGspVersion::R535 ? 0x298u : 0x3a0u);
    CHECK_EQ(rig.gsp->log[1].function, 73);
    CHECK_EQ(rig.gsp->log[1].sequence, 0);
    ByteBuffer table(rig.arena);
    CHECK(registry.build(table));
    CHECK(rig.gsp->log[1].payload == bytes_of(table.view()));
    CHECK(rig.gsp_queue.violations.empty());
  }
  Rig rig;
  CHECK(rig.up());
  NvGspRegistry registry(rig.arena);
  NvGspSystemInfoInput bad = sample_system();
  bad.pci_device = 40;
  CHECK(nv_gsp_send_boot_rpcs(rig.rpc, bad, registry) == S::InvalidArgument);
  CHECK(rig.bar0.writes_to(kDoorbell).empty());
}

// --- common preparation (7.1)

const NvGspChip& chip(uint16_t id) { return *nv_gsp_chip_by_id(id); }

void test_flush_page() {
  struct Case {
    uint16_t chip;
    std::vector<RegisterModel::Write> writes;
  };
  const uint64_t a = 0x0000123456789a00ull;
  const Case cases[] = {
      {0x164, {{0x100c10, 0x3456789au}}},                                   // TU104: bits 39:8 only
      {0x170, {{0x100c40, 0x12}, {0x100c10, 0x3456789au}}},                 // GA100
      {0x194, {{0x100c40, 0x12}, {0x100c10, 0x3456789au}}},                 // AD104
      {0x180, {{0x100a38, 0x1234}, {0x100a34, 0x56789a00u}}},               // GH100: high first, low triggers
      {0x1a0, {{0x870e54, 0x1234}, {0x870e50, 0x56789a00u}, {0x8706c4, 0x1234}, {0x8706c0, 0x56789a00u}}},   // GB100: both pairs
      {0x1b2, {{0x8a1d5c, 0x1234}, {0x8a1d58, 0x56789a00u}}},               // GB202
  };
  for (const Case& c : cases) {
    RegisterModel bar0("bar0", 16u << 20);
    const uint64_t address = c.chip == 0x164 ? 0x3456789a00ull : a;   // (Turing: below 2^40)
    CHECK(nv_gsp_program_flush_page(chip(c.chip), bar0, address) == NvGspPrepareStatus::Ok);
    CHECK(bar0.wrote_exactly(c.writes));
  }
  RegisterModel bar0("bar0", 16u << 20);
  CHECK(nv_gsp_program_flush_page(chip(0x162), bar0, 1ull << 40) == NvGspPrepareStatus::AddressTooHigh);
  CHECK(bar0.writes().empty());

  // The page itself: allocated, programmed, released; allocation failure leaves nothing.
  DmaArena arena;
  NvGspFlushPage page;
  CHECK(page.setup(arena, chip(0x172), bar0) == NvGspPrepareStatus::Ok);
  CHECK(page.valid());
  CHECK_EQ(bar0.writes_to(0x100c10).back(), static_cast<uint32_t>(page.address() >> 8));
  CHECK(page.program(chip(0x172), bar0) == NvGspPrepareStatus::Ok);
  CHECK_EQ(bar0.writes_to(0x100c10).size(), 2);
  page.release();
  CHECK_EQ(arena.live_device_allocations(), 0);
  arena.fail_after(0);
  CHECK(page.setup(arena, chip(0x162), bar0) == NvGspPrepareStatus::OutOfMemory);
  CHECK(!page.valid());
  CHECK(page.program(chip(0x162), bar0) == NvGspPrepareStatus::OutOfMemory);
  arena.clear_failures();
  CHECK_EQ(arena.live_device_allocations(), 0);
}

void test_gfw_wait() {
  // The mask opens after 3 reads; the progress register is read only then, and completes on its second read.
  {
    RegisterModel bar0("bar0", 16u << 20);
    FakeDriverTime time;
    bar0.define(0x118128).script({0, 0, 0}).reset_value(1);
    bar0.define(0x118234).script({0x7f}).reset_value(0xff);
    CHECK(nv_gsp_wait_gfw_boot(chip(0x172), bar0, time) == NvGspPrepareStatus::Ok);
    CHECK_EQ(bar0.read_count(0x118234), 2);
    CHECK_EQ(bar0.read_count(0x118128), 5);
    CHECK_EQ(time.total_delay_us(), 4 * kGfwBootPollUs);
  }
  // Never completes: 4 s, then Timeout.
  {
    RegisterModel bar0("bar0", 16u << 20);
    FakeDriverTime time;
    bar0.define(0x118128).reset_value(1);
    bar0.define(0x118234).reset_value(0x10);
    CHECK(nv_gsp_wait_gfw_boot(chip(0x162), bar0, time) == NvGspPrepareStatus::Timeout);
    CHECK(time.total_delay_us() >= kGfwBootTimeoutUs);
    CHECK(time.total_delay_us() < kGfwBootTimeoutUs + 2 * kGfwBootPollUs);
  }
  // The mask never opens: the progress register is never read.
  {
    RegisterModel bar0("bar0", 16u << 20);
    FakeDriverTime time;
    bar0.define(0x118234).reset_value(0xff);
    CHECK(nv_gsp_wait_gfw_boot(chip(0x194), bar0, time) == NvGspPrepareStatus::Timeout);
    CHECK_EQ(bar0.read_count(0x118234), 0);
  }
  // A dead device; and FSP chips do not wait.
  {
    RegisterModel bar0("bar0", 16u << 20);
    FakeDriverTime time;
    bar0.set_dead(true);
    CHECK(nv_gsp_wait_gfw_boot(chip(0x174), bar0, time) == NvGspPrepareStatus::DeviceDead);
    CHECK(nv_gsp_wait_gfw_boot(chip(0x180), bar0, time) == NvGspPrepareStatus::Ok);
    CHECK(nv_gsp_wait_gfw_boot(chip(0x1b2), bar0, time) == NvGspPrepareStatus::Ok);
  }
}

void test_wpr2_check() {
  RegisterModel bar0("bar0", 16u << 20);
  CHECK(nv_gsp_check_wpr2_clear(bar0) == NvGspPrepareStatus::Ok);
  bar0.poke(0x1fa828, 0x00ff0000);
  CHECK(nv_gsp_check_wpr2_clear(bar0) == NvGspPrepareStatus::Wpr2Set);
  bar0.set_dead(true);
  CHECK(nv_gsp_check_wpr2_clear(bar0) == NvGspPrepareStatus::DeviceDead);
  for (const NvGspPrepareStatus status : {NvGspPrepareStatus::Ok, NvGspPrepareStatus::Timeout, NvGspPrepareStatus::Wpr2Set,
                                          NvGspPrepareStatus::DeviceDead, NvGspPrepareStatus::OutOfMemory, NvGspPrepareStatus::AddressTooHigh}) {
    CHECK(strcmp(nv_gsp_prepare_status_name(status), "unknown") != 0);
  }
  for (uint32_t s = 0; s <= static_cast<uint32_t>(S::InvalidArgument); ++s) CHECK(strcmp(nv_gsp_rpc_status_name(static_cast<S>(s)), "unknown") != 0);
}

}  // namespace

int main() {
  test_control_reply();
  test_alloc_and_free();
  test_rm_status_mapping();
  test_transport_and_bad_replies();
  test_events_while_waiting();
  test_poll_reply_defers_events();
  test_no_reply_and_no_sequence();
  test_reply_matching();
  test_timeout_and_late_reply();
  test_reentrant_sink();
  test_corrupt_queue();
  test_not_in_version();
  test_out_of_memory();
  test_system_info();
  test_registry();
  test_send_boot_rpcs();
  test_flush_page();
  test_gfw_wait();
  test_wpr2_check();
  if (g_failed) {
    printf("NvGspRpcTest: %d failed\n", g_failed);
    return 1;
  }
  printf("NvGspRpcTest: all passed\n");
  return 0;
}
