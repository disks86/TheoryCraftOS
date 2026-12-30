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

// Host test of the CPU side of the Display Controller Engine (NvTegraDce; docs/Hardware/Nvidia/Tegra.Display234.md 5, 6) against the firmware model
// of FakeNvTegraDce.hpp: the exact bootstrap (the boot commands, their parameters and the queue layout they give, the admin sequence, the logging
// arguments), on Tegra234 and Tegra264 register layouts, polled and with the interrupt line; every failure of the bootstrap (no boot, an abort, a
// refused boot command, a mailbox never taken, a refused or unanswered admin command, each allocation and each IOMMU mapping) leaving nothing behind;
// the RM RPCs with their parameter layouts, refused results, timeouts, stray replies and a channel reset by the firmware; and the events of the notify
// channel, with every truncation of their parameters and a corrupt queue.
//
// Run: tests/run_host_tests.sh NvTegraDceTest
#include <stdint.h>
#include <stdio.h>
#include <cstring>
#include <string>
#include <vector>
#include "DmaArena.hpp"
#include "FakeDriverTime.hpp"
#include "FakeInterruptLines.hpp"
#include "FakeNvTegraDce.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraDce.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraGpuMemory.hpp"

using namespace hardware::nv_tegra;
using drivertest::DmaArena;
using drivertest::FakeDriverTime;
using drivertest::FakeInterruptLines;
using drivertest::FakeNvTegraDce;
using Error = NvTegraDce::Error;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

struct Sink final : INvTegraDceEvents {
  struct Post {
    NvTegraDcePostEvent event;
    std::vector<uint8_t> data;
  };
  std::vector<Post> posts;
  std::vector<std::pair<uint32_t, uint32_t>> lines;
  std::vector<std::vector<uint32_t>> modesets;
  void post_event(const NvTegraDcePostEvent& event, ConstByteView data) override { posts.push_back({event, std::vector<uint8_t>(data.data(), data.data() + data.size())}); }
  void rg_line_interrupt(uint32_t head, uint32_t rg) override { lines.push_back({head, rg}); }
  void display_modeset(bool start, uint32_t iso, uint32_t floor) override { modesets.push_back({start ? 1u : 0u, iso, floor}); }
};

struct Iommu final : INvTegraGpuIommu {
  uint32_t page_bytes() const override { return 4096; }
  bool map(uint64_t iova, uint64_t physical, uint64_t bytes) override {
    if (fail_in == 0) return false;
    --fail_in;
    if (iova != physical) ++not_identity;
    mapped.push_back({iova, bytes});
    return true;
  }
  void unmap(uint64_t iova, uint64_t bytes) override {
    for (size_t i = 0; i < mapped.size(); ++i)
      if (mapped[i].first == iova && mapped[i].second == bytes) {
        mapped.erase(mapped.begin() + static_cast<long>(i));
        return;
      }
    ++bad_unmaps;
  }
  uint32_t fail_in = 0xFFFFFFFF, not_identity = 0, bad_unmaps = 0;
  std::vector<std::pair<uint64_t, uint64_t>> mapped;
};

struct Bench {
  explicit Bench(bool tegra264 = false) : fw(tegra264) {
    config.registers = &fw;
    config.soc = tegra264 ? NvTegraDceSoc::Tegra264 : NvTegraDceSoc::Tegra234;
    config.time = &time;
    config.allocator = &arena;
    config.stream_id = 0x08;
    config.events = &sink;
  }
  void use_line() {
    fw.lines = &lines;
    fw.line = 77;
    config.interrupts = &lines;
    config.has_line = true;
    config.line = 77;
  }
  // Nothing left: buffers, mappings, the line, the HSP enables.
  bool clean() {
    return arena.live_device_allocations() == 0 && iommu.mapped.empty() && iommu.bad_unmaps == 0 && lines.total_attached() == 0 &&
           (fw.ie1() & 0x9500) == 0 && fw.full_ie(0) == 0 && fw.full_ie(2) == 0 && fw.full_ie(4) == 0 && fw.full_ie(7) == 0;
  }
  DmaArena arena;
  FakeDriverTime time;
  FakeInterruptLines lines;
  FakeNvTegraDce fw;
  Sink sink;
  Iommu iommu;
  NvTegraDce::Config config;
  NvTegraDce dce;
};

uint32_t cmd(uint32_t word) { return (word >> 27) & 0xF; }
uint32_t param(uint32_t word) { return word & 0xFFFFF; }
bool high(uint32_t word) { return word & (1u << 25); }
bool rdwr(uint32_t word) { return word & (1u << 24); }

void put32(std::vector<uint8_t>& b, size_t at, uint32_t v) {
  if (b.size() < at + 4) b.resize(at + 4, 0);
  std::memcpy(b.data() + at, &v, 4);
}
uint32_t get32(const std::vector<uint8_t>& b, size_t at) {
  uint32_t v = 0;
  if (at + 4 <= b.size()) std::memcpy(&v, b.data() + at, 4);
  return v;
}

void test_bootstrap(bool tegra264, bool with_line) {
  Bench b(tegra264);
  if (with_line) b.use_line();
  b.config.iommu = &b.iommu;
  CHECK(b.dce.start(b.config) == Error::None);
  CHECK(b.dce.running() && b.dce.failed_step() == nullptr);
  CHECK(b.dce.boot_interface_version() == 2 && b.dce.admin_interface_version() == 4 && b.dce.firmware_frame_bytes() == 2048);
  // The receive side: full interrupts of mailboxes 0, 2, 4, 7 and their bits (8 + i) in IE(1).
  CHECK(b.fw.full_ie(0) == 1 && b.fw.full_ie(2) == 1 && b.fw.full_ie(4) == 1 && b.fw.full_ie(7) == 1 && b.fw.full_ie(1) == 0);
  CHECK((b.fw.ie1() & 0x9500) == 0x9500);
  CHECK(b.lines.attached(77) == (with_line ? 1u : 0u));
  // The boot commands of 5.5 step 3, in order, each with GO.
  const std::vector<uint32_t>& c = b.fw.boot_commands;
  CHECK(c.size() == 15);
  if (c.size() == 15) {
    for (uint32_t w : c) CHECK(w & (1u << 31));
    const uint64_t iova = b.dce.queue_iova();
    CHECK(cmd(c[0]) == 0);
    CHECK(cmd(c[1]) == 1 && param(c[1]) == 0x08);
    CHECK(cmd(c[2]) == 8 && high(c[2]) && cmd(c[3]) == 8 && !high(c[3]));
    CHECK(cmd(c[4]) == 9 && high(c[4]) && param(c[4]) == ((iova >> 20) & 0xFFFFF) && cmd(c[5]) == 9 && param(c[5]) == (iova & 0xFFFFF));
    CHECK(cmd(c[6]) == 3 && high(c[6]) && !rdwr(c[6]) && cmd(c[7]) == 3 && !high(c[7]) && !rdwr(c[7]));
    CHECK(cmd(c[8]) == 3 && high(c[8]) && rdwr(c[8]) && cmd(c[9]) == 3 && !high(c[9]) && rdwr(c[9]));
    CHECK(cmd(c[10]) == 4);
    CHECK(cmd(c[11]) == 5 && param(c[11]) == 4);
    CHECK(cmd(c[12]) == 0xA && param(c[12]) == 2048);
    CHECK(cmd(c[13]) == 2);
    CHECK(cmd(c[14]) == 7);
    // What they told the firmware: one 64 KiB region, the admin channel at its start (CPU receive queue first, transmit queue after it).
    CHECK(b.fw.stream_id == 0x08 && b.fw.ast_length == 65536 && b.fw.ast_iova == iova);
    CHECK(b.fw.write_queue == iova && b.fw.read_queue == iova + 128 + 4 * 2048);
    CHECK(b.fw.nframes == 4 && b.fw.fsize == 2048 && b.fw.channel_init && b.fw.locked);
    CHECK(iova % 4096 == 0);
  }
  // The admin sequence of step 5 and the channels it opened.
  const std::vector<uint32_t> admin = {0x00, 0x07, 0x07, 0x0A, 0x15};
  CHECK(b.fw.admin_commands == admin);
  CHECK(b.fw.established(0) && b.fw.established(1) && b.fw.established(2) && b.fw.rm_bootstrapped);
  CHECK(b.fw.log_flags == 6 && b.fw.log_size == 512u * 1024 && b.fw.log_level == 0xFFFFFFFF && b.fw.log_sid == 0x08 && b.fw.log_iova != 0);
  // Both buffers mapped 1:1 in the DCE's domain.
  CHECK(b.iommu.mapped.size() == 2 && b.iommu.not_identity == 0);
  CHECK(b.dce.start(b.config) == Error::None);   // (already running: nothing again)
  CHECK(b.fw.boot_commands.size() == 15);
  b.dce.stop();
  CHECK(!b.dce.running() && b.clean());
  // The firmware stays locked: a second bootstrap is refused until it restarts.
  CHECK(b.dce.start(b.config) == Error::BootCommand && b.dce.boot_error() == 6 && b.clean());
  b.fw.reboot();
  CHECK(b.dce.start(b.config) == Error::None);
  b.dce.stop();
  CHECK(b.clean());
}

void test_boot_wait() {
  {
    // Not booted yet: the CPU asks for the interrupt (SS0 bit 31) and waits for READY.
    Bench b;
    b.fw.booted = false;
    CHECK(b.dce.start(b.config) == Error::None);
    b.dce.stop();
  }
  {
    Bench b;
    b.fw.booted = false;
    b.fw.boot_on_request = false;
    const uint64_t before = b.time.now_us();
    CHECK(b.dce.start(b.config) == Error::BootTimeout && std::string(b.dce.failed_step()) == "DCE boot");
    CHECK(b.time.now_us() - before >= 10'000'000 && b.time.now_us() - before < 10'100'000);   // the 10 s limit
    CHECK(b.clean() && b.fw.boot_commands.empty());
  }
  {
    Bench b;
    b.use_line();
    b.fw.booted = false;
    b.fw.abort_on_request = true;
    CHECK(b.dce.start(b.config) == Error::Aborted && b.dce.aborted() && b.clean());
  }
}

void test_bootstrap_failures() {
  // Each boot command refused in turn.
  for (uint32_t command : {0u, 1u, 8u, 9u, 3u, 4u, 5u, 0xAu, 2u, 7u}) {
    Bench b;
    b.fw.refuse_boot_command = command;
    CHECK(b.dce.start(b.config) == Error::BootCommand && b.dce.boot_error() == 1 && std::string(b.dce.failed_step()) == "DCE boot commands");
    CHECK(b.clean());
  }
  {
    Bench b;
    // The firmware never takes the boot mailbox: the first command goes unanswered (the second could not even be sent).
    b.fw.never_take_mailbox = true;
    CHECK(b.dce.start(b.config) == Error::Timeout && std::string(b.dce.failed_step()) == "DCE boot commands" && b.clean());
  }
  // Each admin command refused, and the admin channel silent.
  const char* steps[] = {"DCE admin version", "DCE IPC_CREATE", "DCE SET_LOGGING", "DCE RM_BOOTSTRAP"};
  const uint32_t commands[] = {0x00, 0x07, 0x0A, 0x15};
  for (uint32_t i = 0; i < 4; ++i) {
    Bench b;
    b.fw.fail_admin_command = commands[i];
    CHECK(b.dce.start(b.config) == Error::Admin && b.dce.admin_error() == 0x10 && std::string(b.dce.failed_step()) == steps[i]);
    CHECK(b.clean());
    b.fw.reboot();
  }
  {
    Bench b;
    b.fw.never_answer_admin = true;
    CHECK(b.dce.start(b.config) == Error::Timeout && std::string(b.dce.failed_step()) == "DCE admin version" && b.clean());
  }
  // Each device allocation, then each mapping.
  for (uint32_t n = 0; n < 2; ++n) {
    Bench b;
    b.config.iommu = &b.iommu;
    b.arena.fail_after(n, true);
    CHECK(b.dce.start(b.config) == Error::NoMemory && std::string(b.dce.failed_step()) == (n == 0 ? "DCE queue buffer" : "DCE log buffer"));
    CHECK(b.clean());
  }
  for (uint32_t n = 0; n < 2; ++n) {
    Bench b;
    b.config.iommu = &b.iommu;
    b.iommu.fail_in = n;
    CHECK(b.dce.start(b.config) == Error::NoMemory && std::string(b.dce.failed_step()) == (n == 0 ? "DCE queue mapping" : "DCE log mapping"));
    CHECK(b.clean());
  }
  // A bad configuration touches nothing.
  {
    Bench b;
    NvTegraDce::Config none = b.config;
    none.registers = nullptr;
    CHECK(b.dce.start(none) == Error::BadConfig);
    none = b.config;
    none.allocator = nullptr;
    CHECK(b.dce.start(none) == Error::BadConfig);
    CHECK(b.fw.boot_commands.empty() && b.clean());
  }
}

void test_rpcs() {
  Bench b;
  uint32_t status = 0, client = 0;
  // Before start.
  CHECK(b.dce.rm_free(1, 2, 3, &status) == Error::NotRunning);
  CHECK(b.dce.start(b.config) == Error::None);
  NvTegraDceClockLimits limits{1000000, 2000000, 3000000};
  CHECK(b.dce.rm_init(true, false, limits, &client) == Error::None && client == 0xC1E00000);
  CHECK(b.fw.rpcs.size() == 1);
  if (b.fw.rpcs.size() == 1) {
    const auto& r = b.fw.rpcs[0];
    CHECK(r.function == 168 && r.payload.size() == 24 && r.payload[0] == 1 && get32(r.payload, 8) == 1000000 && get32(r.payload, 12) == 2000000 &&
          get32(r.payload, 16) == 3000000 && r.payload[20] == 0);
  }
  // Resume: no limits, bFromResume.
  CHECK(b.dce.rm_init(false, true, limits, &client) == Error::None);
  CHECK(b.fw.rpcs.back().payload[0] == 0 && get32(b.fw.rpcs.back().payload, 8) == 0 && b.fw.rpcs.back().payload[20] == 1);
  // GSP_RM_ALLOC header and parameters; the status inside the reply.
  uint8_t params[56] = {};
  params[4] = 0x5A;
  CHECK(b.dce.rm_alloc(0xC1, 0xC1, 0xDE, 0x80, ByteView(params), &status) == Error::None && status == 0);
  {
    const auto& r = b.fw.rpcs.back();
    CHECK(r.function == 103 && r.payload.size() == 32 + 56 && get32(r.payload, 0) == 0xC1 && get32(r.payload, 4) == 0xC1 && get32(r.payload, 8) == 0xDE &&
          get32(r.payload, 12) == 0x80 && get32(r.payload, 20) == 56 && r.payload[32 + 4] == 0x5A);
  }
  b.fw.fail_alloc_class = 0x80;
  CHECK(b.dce.rm_alloc(0xC1, 0xC1, 0xDE, 0x80, ByteView(params), &status) == Error::None && status == 0x1F);
  // GSP_RM_CONTROL: the build string comes back in the parameters.
  std::vector<uint8_t> build(1032, 0);
  CHECK(b.dce.rm_control(0xC1E00000, 0xC1E00000, 0x13E, ByteView(build.data(), build.size()), &status) == Error::None && status == 0);
  CHECK(std::string(reinterpret_cast<const char*>(build.data())) == "620.85.02");
  {
    const auto& r = b.fw.rpcs.back();
    CHECK(r.function == 76 && r.payload.size() == 24 + 1032 && get32(r.payload, 8) == 0x13E && get32(r.payload, 16) == 1032);
  }
  b.fw.fail_control = 0x20800AE9;
  uint8_t lp[8] = {1};
  CHECK(b.dce.rm_control(1, 2, 0x20800AE9, ByteView(lp), &status) == Error::None && status == 0x1F);
  // FREE.
  CHECK(b.dce.rm_free(0xC1, 0xC1, 0xDE, &status) == Error::None && b.fw.rpcs.back().function == 10 && b.fw.rpcs.back().payload.size() == 16);
  // Sequence numbers rise.
  CHECK(b.fw.rpcs.size() >= 2 && b.fw.rpcs[b.fw.rpcs.size() - 1].sequence == b.fw.rpcs[b.fw.rpcs.size() - 2].sequence + 1);
  // rpc_result refused.
  b.fw.rpc_result = 5;
  CHECK(b.dce.rm_free(1, 1, 1, &status) == Error::Rpc && b.dce.rpc_result() == 5);
  b.fw.rpc_result = 0;
  // A stray reply first: skipped and counted.
  b.fw.wrong_sequence_once = true;
  CHECK(b.dce.rm_free(1, 1, 1, &status) == Error::None && b.dce.stray_replies() == 1);
  // Too large for one frame.
  std::vector<uint8_t> huge(4092, 0);
  CHECK(b.dce.rm_control(1, 1, 1, ByteView(huge.data(), huge.size()), &status) == Error::TooLarge);
  CHECK(b.dce.rm_alloc(1, 1, 1, 1, ByteView(huge.data(), 4092 - 32 - 32 + 1), &status) == Error::TooLarge);
  CHECK(b.dce.rm_alloc(1, 1, 1, 1, ByteView(huge.data(), 4092 - 32 - 32), &status) == Error::None);
  // No answer: the 10 s limit.
  b.fw.never_answer_rm = true;
  const uint64_t before = b.time.now_us();
  CHECK(b.dce.rm_free(1, 1, 1, &status) == Error::Timeout && b.time.now_us() - before >= 10'000'000);
  b.fw.never_answer_rm = false;
  // The firmware resets the RM channel: the call in flight may be lost, the next one works after the handshake.
  b.fw.reset_channel(1);
  const Error first = b.dce.rm_free(1, 1, 1, &status);
  CHECK(first == Error::None || first == Error::Channel);
  CHECK(b.dce.rm_free(1, 1, 1, &status) == Error::None);
  CHECK(b.fw.established(1));
  b.dce.stop();
  CHECK(b.dce.rm_free(1, 1, 1, &status) == Error::NotRunning && b.clean());
}

std::vector<uint8_t> post_event(uint32_t data_bytes) {
  std::vector<uint8_t> p(0x1D + data_bytes, 0);
  put32(p, 0, 0xC1);
  put32(p, 4, 0xEE);
  put32(p, 8, 3);
  put32(p, 0xC, 0x1234);
  p[0x10] = 0x34;
  p[0x11] = 0x12;
  put32(p, 0x14, 0x55);
  put32(p, 0x18, data_bytes);
  p.resize(0x1D + data_bytes);
  p[0x1C] = 1;
  for (uint32_t i = 0; i < data_bytes; ++i) p[0x1D + i] = static_cast<uint8_t>(0xA0 + i);
  return p;
}

void test_events(bool with_line) {
  Bench b;
  if (with_line) b.use_line();
  CHECK(b.dce.start(b.config) == Error::None);
  CHECK(b.fw.send_event(0x1003, post_event(3)));
  if (with_line) CHECK(b.lines.raised(77) >= 1 && (b.fw.ie1() & 0x9500) != 0x9500);   // the routine disarmed it for the work
  b.dce.poll();
  CHECK((b.fw.ie1() & 0x9500) == 0x9500);
  CHECK(b.sink.posts.size() == 1);
  if (b.sink.posts.size() == 1) {
    const auto& e = b.sink.posts[0].event;
    CHECK(e.client == 0xC1 && e.event == 0xEE && e.notify_index == 3 && e.data == 0x1234 && e.info16 == 0x1234 && e.status == 0x55 && e.notify_list);
    CHECK((b.sink.posts[0].data == std::vector<uint8_t>{0xA0, 0xA1, 0xA2}));
  }
  std::vector<uint8_t> line(8, 0);
  put32(line, 0, 1);
  put32(line, 4, 2);
  CHECK(b.fw.send_event(0x1007, line));
  std::vector<uint8_t> modeset(12, 0);
  modeset[0] = 1;
  put32(modeset, 4, 900000);
  put32(modeset, 8, 300000);
  CHECK(b.fw.send_event(0x1011, modeset));
  b.dce.poll();
  CHECK(b.sink.lines.size() == 1 && b.sink.lines[0].first == 1 && b.sink.lines[0].second == 2);
  CHECK(b.sink.modesets.size() == 1 && b.sink.modesets[0] == (std::vector<uint32_t>{1, 900000, 300000}));
  // Unknown functions and every truncation of each event's parameters: counted, never delivered short.
  CHECK(b.fw.send_event(0x1234, {}));
  b.dce.poll();
  uint32_t expected = 1;
  CHECK(b.dce.unknown_events() == expected);
  for (uint32_t length = 0; length < 0x1D + 3; ++length) {
    std::vector<uint8_t> p = post_event(3);
    p.resize(length);
    CHECK(b.fw.send_event(0x1003, p));
    b.dce.poll();
    ++expected;
  }
  for (uint32_t length = 0; length < 8; ++length) {
    CHECK(b.fw.send_event(0x1007, std::vector<uint8_t>(line.begin(), line.begin() + length)));
    b.dce.poll();
    ++expected;
  }
  for (uint32_t length = 0; length < 12; ++length) {
    CHECK(b.fw.send_event(0x1011, std::vector<uint8_t>(modeset.begin(), modeset.begin() + length)));
    b.dce.poll();
    ++expected;
  }
  CHECK(b.dce.unknown_events() == expected && b.sink.posts.size() == 1 && b.sink.lines.size() == 1 && b.sink.modesets.size() == 1);
  // Four events in flight (the notify ring is full) are all delivered by one poll.
  for (int i = 0; i < 4; ++i) CHECK(b.fw.send_event(0x1007, line));
  CHECK(!b.fw.send_event(0x1007, line));
  b.dce.poll();
  CHECK(b.sink.lines.size() == 5);
  // A corrupt notify queue: the CPU starts the handshake again, and events flow once it is done.
  uint8_t* q = b.fw.cpu_receive_queue(2);
  uint32_t bogus = 77;
  std::memcpy(q, &bogus, 4);
  b.dce.poll();
  for (int i = 0; i < 4 && !b.fw.established(2); ++i) b.dce.poll();
  CHECK(b.fw.established(2));
  CHECK(b.fw.send_event(0x1007, line));
  b.dce.poll();
  CHECK(b.sink.lines.size() == 6);
  // Interrupt words: a log overflow is counted, SC7 noted, a crash marks the DCE aborted and its calls fail at once.
  b.fw.send_interrupt(1u << 22);
  b.dce.poll();
  CHECK(b.dce.log_overflows() == 1 && !b.dce.sc7_entered() && !b.dce.aborted());
  b.fw.send_interrupt(1u << 18);
  b.dce.poll();
  CHECK(b.dce.sc7_entered());
  b.fw.send_interrupt(1u << 20);
  b.dce.poll();
  CHECK(b.dce.aborted());
  b.fw.never_answer_rm = true;
  uint32_t status = 0;
  const uint64_t before = b.time.now_us();
  CHECK(b.dce.rm_free(1, 1, 1, &status) == Error::Aborted && b.time.now_us() - before < 1000);
  b.dce.stop();
  CHECK(b.clean());
}

}  // namespace

int main() {
  test_bootstrap(false, false);
  test_bootstrap(false, true);
  test_bootstrap(true, false);
  test_bootstrap(true, true);
  test_boot_wait();
  test_bootstrap_failures();
  test_rpcs();
  test_events(false);
  test_events(true);
  if (g_failed) {
    printf("NvTegraDceTest: %d check(s) failed\n", g_failed);
    return 1;
  }
  printf("NvTegraDceTest: all passed\n");
  return 0;
}
