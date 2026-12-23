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

// Host test of the NNC control channel (QcomAicControl, docs/Hardware/Qualcomm/CloudAi100.md 7.8, 7.10, 10.2.2-10.2.7, 16.7) through the real MHI
// host controller against the MHI model and the control-channel model (tests/FakeQcomAicControl.hpp): the bring-up with and without CRC, every
// version and status refusal, the request flow and its buffers (64 KiB in 4 KiB elements, the receive buffer first), every way a response is
// dropped, timeouts and what they leave behind, a full transmit ring for 20 x 100 ms, the lost receive buffer of 16.7, orphaned deactivates,
// going offline while waiting, closing, and allocation failure at every index. Single-threaded: the waiter runs the event pass itself.
#include <stdio.h>
#include <string.h>
#include <string>
#include <vector>
#include "FakeQcomAicBench.hpp"
#include "FakeQcomAicControl.hpp"
#include "Hardware/NeuralProcessingUnit/Qualcomm/CloudAi100/QcomAicControl.hpp"

using namespace hardware::qcom_aic;
using drivertest::FakeQcomAicControl;
using drivertest::QcomAicBench;
using Bytes = std::vector<uint8_t>;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

struct Events final : IQcomAicControlEvents {
  std::vector<uint32_t> released;
  void on_orphan_deactivate(uint32_t dbc) override { released.push_back(dbc); }
};

struct Rig {
  QcomAicBench bench;
  FakeQcomAicControl device;
  Events events;
  QcomAicControl control;
  explicit Rig(uint64_t timeout_us = 1'000'000) : device(bench.model), control(bench.mhi, bench.time, bench.arena, &events, timeout_us) {
    bench.router.bind(10, &control);
  }
  bool up() { return bench.up({10}) && control.open() == ControlStatus::Ok; }
  bool online() { return up() && control.bring_up() == ControlStatus::Ok; }
  bool clean(int line) {
    bool ok = bench.clean(line);
    if (!device.violations.empty()) {
      printf("FAILED line %d: control model violations:\n", line);
      for (const std::string& v : device.violations) printf("  %s\n", v.c_str());
      ok = false;
    }
    return ok;
  }
  // A passthrough request of `payload` bytes (a multiple of 8).
  ControlStatus passthrough(uint32_t payload, ByteBuffer& response, uint8_t fill = 0x5a) {
    ByteBuffer message(bench.arena);
    control::MessageWriter w(message);
    Bytes p(payload, fill);
    if (!w.begin(1, control::kNoPartition) || !w.add_passthrough(ConstByteView(p.data(), p.size()))) return ControlStatus::TooLarge;
    return control.request(w, message, response);
  }
};

Bytes copy_of(const ByteBuffer& b) { return Bytes(b.view().data(), b.view().data() + b.size()); }

// --------------------------------------------------------------------------------------------------------------------------------------------------

void test_bring_up_with_crc() {
  Rig r;
  CHECK(r.control.state() == DeviceState::Offline);
  CHECK(r.up());
  CHECK(r.control.state() == DeviceState::Boot && r.control.crc_generated() && !r.control.crc_checked());
  ByteBuffer response(r.bench.arena);
  CHECK(r.passthrough(8, response) == ControlStatus::NoDevice);   // user requests wait for ONLINE (7.10)
  control::StatusResponse st{};
  CHECK(r.control.bring_up(&st) == ControlStatus::Ok);
  CHECK(st.major == 5 && st.minor == 0 && st.flags == 1);
  CHECK(r.control.state() == DeviceState::Online && r.control.crc_generated() && r.control.crc_checked());
  CHECK(r.device.requests.size() == 1);
  if (r.device.requests.size() == 1) {
    const Bytes& m = r.device.requests[0];
    // 7.8 step 2: STATUS with handle 0 and partition -1, CRC generated.
    CHECK(m.size() == 40 && FakeQcomAicControl::word(m, 20) == 0 && FakeQcomAicControl::word(m, 24) == 0xffffffffu);
    CHECK(FakeQcomAicControl::word(m, 0) == FakeQcomAicControl::crc(m) && FakeQcomAicControl::word(m, 32) == 15);
  }
  CHECK(r.control.bring_up() == ControlStatus::NoDevice);   // only once
  // Requests now: the response comes back, CRC checked.
  CHECK(r.passthrough(64, response) == ControlStatus::Ok);
  const Bytes resp = copy_of(response);
  CHECK(resp.size() == 32 + 72 && FakeQcomAicControl::word(resp, 32) == 3 && FakeQcomAicControl::word(resp, 36) == 72 && resp[40] == 0x5a);
  CHECK(FakeQcomAicControl::word(resp, 8) == r.device.last_sequence);
  CHECK(r.control.stats().requests == 2 && r.control.stats().responses == 2);
  // Every request was preceded by its receive buffer and nothing more stays posted.
  CHECK(r.control.posted_receive_buffers() == 0 && r.bench.model.channels[11].posted.empty() && r.control.slots_in_use() == 0);
  CHECK(r.clean(__LINE__));
}

void test_bring_up_without_crc() {
  Rig r;
  r.device.uses_crc = false;
  CHECK(r.online());
  CHECK(!r.control.crc_generated() && !r.control.crc_checked());
  ByteBuffer response(r.bench.arena);
  CHECK(r.passthrough(8, response) == ControlStatus::Ok);
  CHECK(r.device.requests.size() == 2 && FakeQcomAicControl::word(r.device.requests[1], 0) == 0);
  // With checking off a corrupt CRC field is not looked at.
  r.device.corrupt_crc = true;
  CHECK(r.passthrough(8, response) == ControlStatus::Ok);
  CHECK(r.clean(__LINE__));
}

void test_bring_up_refusals() {
  struct Case {
    uint16_t major, minor;
    uint32_t status;
    bool corrupt;
    ControlStatus expected;
  };
  for (const Case& c : {Case{4, 0, 0, false, ControlStatus::VersionMismatch}, Case{5, 1, 0, false, ControlStatus::VersionMismatch},
                        Case{6, 0, 0, false, ControlStatus::VersionMismatch}, Case{5, 0, 3, false, ControlStatus::DeviceStatus},
                        Case{5, 0, 0, true, ControlStatus::Pipe}}) {
    Rig r;
    r.device.major = c.major;
    r.device.minor = c.minor;
    r.device.status_value = c.status;
    r.device.corrupt_crc = c.corrupt;   // the status response says CRC, and fails it: checked anyway (10.2.3)
    CHECK(r.up());
    CHECK(r.control.bring_up() == c.expected);
    CHECK(r.control.state() == DeviceState::Offline);
  }
  {
    Rig r;   // a response without a STATUS transaction
    r.device.responder = [](const Bytes&) { return Bytes{}; };
    CHECK(r.up() && r.control.bring_up() == ControlStatus::BadResponse);
  }
  {
    Rig r;   // no answer
    r.device.silent = true;
    CHECK(r.up() && r.control.bring_up() == ControlStatus::Timeout && r.control.state() == DeviceState::Offline);
  }
}

void test_large_request() {
  Rig r;
  CHECK(r.online());
  ByteBuffer response(r.bench.arena);
  // 64 KiB exactly: 16 elements of 4 KiB in one chained transfer (answered with an empty response).
  r.device.responder = [](const Bytes&) { return Bytes{}; };
  CHECK(r.passthrough(65536 - 32 - 8, response) == ControlStatus::Ok);
  r.device.responder = nullptr;
  CHECK(r.device.requests.back().size() == 65536);
  CHECK(r.bench.model.channels[10].message_elements.back() == 16);
  // The echo is larger than 4 KiB: the response overflows its buffer and the request fails with "no space".
  CHECK(r.passthrough(8192, response) == ControlStatus::TooLarge);
  // One byte more than 64 KiB cannot be built.
  ByteBuffer message(r.bench.arena);
  control::MessageWriter w(message);
  Bytes p(65536 - 32, 0);
  CHECK(w.begin(1, -1) && !w.add_passthrough(ConstByteView(p.data(), p.size())));
  CHECK(r.control.slots_in_use() == 0);
}

void test_dropped_responses() {
  {
    Rig r;   // bad magic: dropped, the request times out after the response timeout
    CHECK(r.online());
    r.device.bad_magic = true;
    ByteBuffer response(r.bench.arena);
    const uint64_t before = r.bench.time.now_us();
    CHECK(r.passthrough(8, response) == ControlStatus::Timeout);
    CHECK(r.bench.time.now_us() - before >= 1'000'000 && r.bench.time.now_us() - before < 1'100'000);
    CHECK(r.control.stats().dropped_malformed == 1 && r.control.stats().timeouts == 1 && r.control.slots_in_use() == 0);
  }
  {
    Rig r;   // bad CRC once CRC is checked: dropped, the waiter fails with a pipe error
    CHECK(r.online());
    r.device.corrupt_crc = true;
    ByteBuffer response(r.bench.arena);
    CHECK(r.passthrough(8, response) == ControlStatus::Pipe && r.control.stats().dropped_crc == 1);
  }
  {
    Rig r;   // a response with another sequence number: an orphan; the request times out
    CHECK(r.online());
    r.device.sequence_skew = 5;
    ByteBuffer response(r.bench.arena);
    CHECK(r.passthrough(8, response) == ControlStatus::Timeout && r.control.stats().orphans == 1);
  }
  {
    Rig r;   // a failed receive transfer: dropped
    CHECK(r.online());
    r.device.silent = true;
    ByteBuffer response(r.bench.arena);
    r.bench.time.at(200'000, [&r] {
      auto& c = r.bench.model.channels[11];
      if (c.posted.empty()) return;
      const auto p = c.posted.front();
      c.posted.pop_front();
      r.bench.model.emit(p.element, 0x11, 0x22, 11, 0);
    });
    CHECK(r.passthrough(8, response) == ControlStatus::Timeout && r.control.stats().dropped_failed == 1);
    CHECK(r.control.posted_receive_buffers() == 0);
  }
  {
    Rig r;   // a response whose transactions do not fill it
    CHECK(r.online());
    r.device.responder = [](const Bytes&) {
      Bytes t;
      FakeQcomAicControl::put32(t, 3);
      FakeQcomAicControl::put32(t, 4);   // shorter than its own header
      return t;
    };
    ByteBuffer response(r.bench.arena);
    CHECK(r.passthrough(8, response) == ControlStatus::Timeout && r.control.stats().dropped_malformed == 1);
  }
}

void test_timeout_leaves_buffer_posted() {
  Rig r;
  CHECK(r.online());
  r.device.silent = true;
  ByteBuffer response(r.bench.arena);
  CHECK(r.passthrough(8, response) == ControlStatus::Timeout);
  // The receive buffer is still with the device; the next request does not post another (16.7), and its response lands there.
  CHECK(r.control.posted_receive_buffers() == 1 && r.bench.model.channels[11].posted.size() == 1);
  r.device.silent = false;
  const size_t posted_before = r.bench.model.regs.writes().size();
  (void)posted_before;
  CHECK(r.passthrough(16, response) == ControlStatus::Ok);
  CHECK(r.control.posted_receive_buffers() == 0 && r.bench.model.channels[11].posted.empty());
  CHECK(r.clean(__LINE__));
}

void test_full_ring() {
  Rig r;
  CHECK(r.online());
  r.bench.model.stalled[10] = true;   // the device stops taking requests
  ByteBuffer response(r.bench.arena);
  // Seven 64 KiB requests take 112 of the 127 usable elements; each times out and keeps its slot (the device still holds its buffer).
  for (int i = 0; i < 7; ++i) CHECK(r.passthrough(65536 - 40, response) == ControlStatus::Timeout);
  CHECK(r.control.slots_in_use() == 7);
  // The eighth does not fit: 20 retries 100 ms apart, then "no space"; its receive buffer stays posted and is remembered.
  const uint64_t before = r.bench.time.total_delay_us();
  CHECK(r.passthrough(65536 - 40, response) == ControlStatus::NoSpace);
  CHECK(r.bench.time.total_delay_us() - before == 20 * 100'000);
  CHECK(r.control.stats().lost_receive_buffers == 1 && r.control.slots_in_use() == 7);
  CHECK(r.control.posted_receive_buffers() == 1);   // one buffer serves them all: none was ever used
  // A small one still fits (15 free), and fills the last slot; then every slot is taken.
  CHECK(r.passthrough(8, response) == ControlStatus::Timeout);
  CHECK(r.control.slots_in_use() == 8);
  CHECK(r.passthrough(8, response) == ControlStatus::Busy);
  // The device takes the ring again: the transmit completions release every slot. The late responses match nothing.
  r.device.silent = true;
  r.bench.model.resume(10);
  r.bench.pump();
  CHECK(r.control.slots_in_use() == 0);
  r.device.silent = false;
  CHECK(r.passthrough(8, response) == ControlStatus::Ok);
  CHECK(r.clean(__LINE__));
}

void test_orphan_deactivate() {
  Rig r;
  CHECK(r.online());
  // A deactivate whose requester gave up (timed out): its buffer stays posted, and the late answer lands there.
  r.device.silent = true;
  ByteBuffer response(r.bench.arena);
  CHECK(r.passthrough(8, response) == ControlStatus::Timeout);
  const uint32_t late = r.device.last_sequence;
  // Status 0 releases the DBC; a nonzero status does not; DBC IDs above 15 are ignored.
  Bytes t = FakeQcomAicControl::deactivate(0, 3);
  const Bytes t2 = FakeQcomAicControl::deactivate(5, 4), t3 = FakeQcomAicControl::deactivate(0, 16), t4 = FakeQcomAicControl::deactivate(0, 9);
  for (const Bytes* x : {&t2, &t3, &t4}) t.insert(t.end(), x->begin(), x->end());
  r.device.send_unsolicited(late, t);
  r.bench.pump();
  CHECK((r.events.released == std::vector<uint32_t>{3, 9}) && r.control.stats().orphan_deactivates == 2 && r.control.stats().orphans == 1);
  CHECK(r.control.posted_receive_buffers() == 0);
  r.device.silent = false;
  CHECK(r.passthrough(8, response) == ControlStatus::Ok);
  CHECK(r.clean(__LINE__));
}

void test_offline_while_waiting() {
  Rig r;
  CHECK(r.online());
  r.device.silent = true;
  r.bench.time.at(300'000, [&r] { r.control.set_offline(); });
  ByteBuffer response(r.bench.arena);
  CHECK(r.passthrough(8, response) == ControlStatus::NoDevice);
  CHECK(r.control.state() == DeviceState::Offline);
  CHECK(r.passthrough(8, response) == ControlStatus::NoDevice);
}

void test_close() {
  Rig r;
  const uint64_t device = r.bench.arena.live_device_allocations(), heap = r.bench.arena.live_heap_allocations();
  CHECK(r.online());
  r.bench.model.stalled[10] = true;
  r.device.silent = true;
  ByteBuffer response(r.bench.arena);
  CHECK(r.passthrough(8, response) == ControlStatus::Timeout);   // leaves a slot and a posted buffer behind
  CHECK(r.control.slots_in_use() == 1 && r.control.posted_receive_buffers() == 1);
  CHECK(r.bench.mhi.reset_channel(10) == MhiStatus::Ok && r.bench.mhi.reset_channel(11) == MhiStatus::Ok);
  r.control.close();
  CHECK(r.control.slots_in_use() == 0 && r.control.posted_receive_buffers() == 0 && r.control.state() == DeviceState::Offline);
  r.bench.mhi.release();
  CHECK(r.bench.arena.live_device_allocations() == device);
  (void)heap;
  // Open again on a fresh start.
  CHECK(r.passthrough(8, response) == ControlStatus::NoDevice);
}

void test_allocation_failures() {
  for (uint32_t n = 0; n < 8; ++n) {
    Rig r;
    CHECK(r.online());
    ByteBuffer response(r.bench.arena);
    ByteBuffer message(r.bench.arena);
    control::MessageWriter w(message);
    CHECK(w.begin(1, -1) && w.add_status());
    const uint64_t device = r.bench.arena.live_device_allocations(), heap = r.bench.arena.live_heap_allocations();
    r.bench.arena.fail_after(n);
    const ControlStatus status = r.control.request(w, message, response);
    r.bench.arena.clear_failures();
    if (status == ControlStatus::Ok) break;
    CHECK(status == ControlStatus::NoMemory);
    CHECK(r.control.slots_in_use() == 0 && r.control.posted_receive_buffers() == 0);
    CHECK(r.bench.arena.live_device_allocations() == device && r.bench.arena.live_heap_allocations() == heap);
    // And the channel still works.
    CHECK(r.passthrough(8, response) == ControlStatus::Ok);
  }
  Rig r;
  CHECK(r.bench.up({10}));
  r.bench.arena.fail_after(0);
  CHECK(r.control.open() == ControlStatus::NoMemory && r.control.state() == DeviceState::Offline);
  r.bench.arena.clear_failures();
  CHECK(r.control.open() == ControlStatus::Ok && r.control.open() == ControlStatus::Busy);
}

}  // namespace

int main() {
  test_bring_up_with_crc();
  test_bring_up_without_crc();
  test_bring_up_refusals();
  test_large_request();
  test_dropped_responses();
  test_timeout_leaves_buffer_posted();
  test_full_ring();
  test_orphan_deactivate();
  test_offline_while_waiting();
  test_close();
  test_allocation_failures();
  if (g_failed) {
    printf("QcomAicControlTest: %d failed\n", g_failed);
    return 1;
  }
  printf("QcomAicControlTest: all passed\n");
  return 0;
}
