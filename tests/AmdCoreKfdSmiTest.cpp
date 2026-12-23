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

// Host test of the KFD SMI events (AmdgpuCore.md 17.2.7): the exact line of every event (compared with snprintf of the UAPI's
// formats), cutting at 95 bytes, the names cut at 15 and 63 characters, the mask write (EFAULT under 8 bytes, replacement), who sees
// which event (no process, own process, others only privileged with ALL_PROCESS), partial reads, EAGAIN, the 8192-byte buffer
// (whole lines dropped, wrap-around), release, the reset counter, SMI_EVENTS (EINVAL, ENOMEM at every allocation, the client
// closed when no descriptor could be had), and posters and readers on several threads.
#include <inttypes.h>
#include <stdio.h>
#include <string.h>
#include <atomic>
#include <string>
#include <thread>
#include <vector>
#include "DmaArena.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreKfdSmi.hpp"

using namespace hardware::amd_core;
namespace kfd = hardware::amd_core::uapi::kfd;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

std::string str(const KfdSmiLine& l) { return std::string(l.text, l.length); }

// The reference's line: "%x " then the format, cut by scnprintf at 95 bytes.
template <class... A>
std::string ref(uint32_t event, const char* fmt, A... a) {
  char buf[96];
  int n = snprintf(buf, sizeof buf, "%x ", event);
  char rest[512];
  snprintf(rest, sizeof rest, fmt, a...);
  std::string s = std::string(buf, static_cast<size_t>(n)) + rest;
  return s.substr(0, 95);
}

void test_lines() {
  CHECK(str(kfd_smi_line_gpu_reset(false, 3, "GPU hang")) == ref(3, "%x %s\n", 3u, "GPU hang"));
  CHECK(str(kfd_smi_line_gpu_reset(true, 0x1f, "")) == "4 1f \n");
  CHECK(str(kfd_smi_line_thermal_throttle(0xdeadbeef00ull, 7)) == ref(2, "%llx:%llx\n", 0xdeadbeef00ull, 7ull));
  CHECK(str(kfd_smi_line_vm_fault(0x4d2, "hipApp")) == "1 4d2:hipApp\n");
  CHECK(str(kfd_smi_line_page_fault_start(123456789, 42, 0x7f0000001000ull, 2, true)) ==
        ref(7, "%lld -%d @%lx(%x) %c\n", 123456789ll, 42, 0x7f0000001000ul, 2u, 'W'));
  CHECK(str(kfd_smi_line_page_fault_start(5, 1, 0, 0, false)) == "7 5 -1 @0(0) R\n");
  CHECK(str(kfd_smi_line_page_fault_end(9, 3, 0x1000, 1, true)) == "8 9 -3 @1000(1) M\n");
  CHECK(str(kfd_smi_line_page_fault_end(9, 3, 0x1000, 1, false)) == "8 9 -3 @1000(1) U\n");
  CHECK(str(kfd_smi_line_migrate_start(100, 7, 0x10000, 0x30000, 0, 0x1a2b, 0x1a2b, 0, kfd::kfd_migrate_triggers::kKfdMigrateTriggerPagefaultGpu)) ==
        ref(5, "%lld -%d @%lx(%lx) %x->%x %x:%x %d\n", 100ll, 7, 0x10000ul, 0x20000ul, 0u, 0x1a2bu, 0x1a2bu, 0u, 1));
  CHECK(str(kfd_smi_line_migrate_end(100, 7, 0x10000, 0x30000, 0x1a2b, 0, 3, -12)) ==
        ref(6, "%lld -%d @%lx(%lx) %x->%x %d %d\n", 100ll, 7, 0x10000ul, 0x20000ul, 0x1a2bu, 0u, 3, -12));
  CHECK(str(kfd_smi_line_queue_eviction(1, 2, 3, kfd::kfd_queue_eviction_triggers::kKfdQueueEvictionTriggerSuspend)) == "9 1 -2 3 3\n");
  CHECK(str(kfd_smi_line_queue_restore(1, 2, 3, false)) == "a 1 -2 3 0\n");
  CHECK(str(kfd_smi_line_queue_restore(1, 2, 3, true)) == "a 1 -2 3 R\n");
  CHECK(str(kfd_smi_line_unmap_from_gpu(77, 8, 0x2000, 0x2fff, 1, 2)) ==
        ref(0xB, "%lld -%d @%lx(%lx) %x %d\n", 77ll, 8, 0x2000ul, 0x1000ul, 1u, 2));
  CHECK(str(kfd_smi_line_process(true, 0x10, "rocminfo")) == "c 10 rocminfo\n");
  CHECK(str(kfd_smi_line_process(false, 0x10, "rocminfo")) == "d 10 rocminfo\n");

  // Extremes: negative and minimum times, negative pids, the largest values, triggers printed signed.
  CHECK(str(kfd_smi_line_page_fault_start(INT64_MIN, INT32_MIN, UINT64_MAX, UINT32_MAX, true)) ==
        ref(7, "%lld -%d @%lx(%x) %c\n", static_cast<long long>(INT64_MIN), INT32_MIN, ~0ul, ~0u, 'W'));
  CHECK(str(kfd_smi_line_queue_eviction(-5, -1, 0, 0xFFFFFFFFu)) == "9 -5 --1 0 -1\n");
  CHECK(str(kfd_smi_line_thermal_throttle(UINT64_MAX, 0)) == "2 ffffffffffffffff:0\n");

  // Names: the task name at most 15 characters, the reset cause at most 63, both ending at a NUL.
  CHECK(str(kfd_smi_line_vm_fault(1, "abcdefghijklmnopqrstuvwxyz")) == "1 1:abcdefghijklmno\n");
  const char with_nul[] = {'a', 'b', '\0', 'c'};
  CHECK(str(kfd_smi_line_process(true, 1, StringView(with_nul, 4))) == "c 1 ab\n");
  const std::string long_cause(100, 'x');
  CHECK(str(kfd_smi_line_gpu_reset(false, 1, StringView(long_cause.data(), long_cause.size()))) ==
        "3 1 " + std::string(63, 'x') + "\n");

  // The line is cut at 95 bytes: the longest migration line.
  const KfdSmiLine longest = kfd_smi_line_migrate_start(INT64_MIN, INT32_MIN, 0, UINT64_MAX, UINT32_MAX, UINT32_MAX, UINT32_MAX,
                                                        UINT32_MAX, UINT32_MAX);
  CHECK(longest.length == 95);
  CHECK(str(longest) == ref(5, "%lld -%d @%lx(%lx) %x->%x %x:%x %d\n", static_cast<long long>(INT64_MIN), INT32_MIN, 0ul, ~0ul,
                            ~0u, ~0u, ~0u, ~0u, -1));

  CHECK(kfd_smi_event_mask(1) == 1);
  CHECK(kfd_smi_event_mask(kfd::kfd_smi_event::kKfdSmiEventAllProcess) == 1ull << 63);
  CHECK(kfd_smi_event_mask(0) == 0);
  CHECK(kfd_smi_event_mask(65) == 0);
}

int64_t set_mask(AmdCoreKfdSmi& smi, uint64_t client, uint64_t mask) {
  uint8_t b[8];
  for (int i = 0; i < 8; ++i) b[i] = static_cast<uint8_t>(mask >> (8 * i));
  return smi.write(client, ConstByteView(b, 8));
}

std::string read_all(AmdCoreKfdSmi& smi, uint64_t client) {
  uint8_t buf[kKfdSmiFifoBytes];
  const int64_t n = smi.read(client, ByteView(buf, sizeof buf));
  if (n < 0) return "";
  return std::string(reinterpret_cast<const char*>(buf), static_cast<size_t>(n));
}

void test_clients() {
  drivertest::DmaArena arena;
  AmdCoreKfdSmi smi(arena, 2);
  const Optional<uint64_t> a = smi.open(100, false);   // process 100
  const Optional<uint64_t> b = smi.open(200, false);   // process 200
  const Optional<uint64_t> root = smi.open(300, true); // privileged
  CHECK(a.has_value() && b.has_value() && root.has_value());
  CHECK(smi.client_count() == 3);
  CHECK(*smi.mask(*a) == 0);

  // The mask: fewer than 8 bytes is EFAULT and changes nothing; 8 or more takes the first 8.
  uint8_t short_write[7] = {1, 0, 0, 0, 0, 0, 0};
  CHECK(smi.write(*a, ConstByteView(short_write, 7)) == uapi_err::kEfault);
  CHECK(*smi.mask(*a) == 0);
  uint8_t long_write[12] = {0x80, 0x01, 0, 0, 0, 0, 0, 0, 0xFF, 0xFF, 0xFF, 0xFF};
  CHECK(smi.write(*a, ConstByteView(long_write, 12)) == 8);
  CHECK(*smi.mask(*a) == 0x180);
  CHECK(smi.write(999, ConstByteView(long_write, 12)) == uapi_err::kEbadf);

  // Nothing selected: nothing arrives; reads are EAGAIN.
  CHECK(set_mask(smi, *a, 0) == 8);
  smi.thermal_throttle(1, 2);
  CHECK(!smi.readable(*a));
  uint8_t buf[256];
  CHECK(smi.read(*a, ByteView(buf, sizeof buf)) == uapi_err::kEagain);

  const uint64_t all = ~0ull >> 1;   // every event but ALL_PROCESS
  CHECK(set_mask(smi, *a, all) == 8);
  CHECK(set_mask(smi, *b, kfd_smi_event_mask(kfd::kfd_smi_event::kKfdSmiEventVmfault)) == 8);
  CHECK(set_mask(smi, *root, all) == 8);

  // An event of no process reaches every client that selected it.
  smi.gpu_reset(false, "hang");
  smi.gpu_reset(true, "hang");
  CHECK(smi.reset_seq_num() == 1);
  CHECK(read_all(smi, *a) == "3 1 hang\n4 1 hang\n");
  CHECK(read_all(smi, *root) == "3 1 hang\n4 1 hang\n");
  CHECK(read_all(smi, *b).empty());   // b selected only VM faults

  // A process's events: its own clients; another process's privileged client only with ALL_PROCESS.
  smi.vm_fault({100, 0x64}, "app");
  CHECK(read_all(smi, *a) == "1 64:app\n");
  CHECK(read_all(smi, *b).empty());
  CHECK(read_all(smi, *root).empty());
  CHECK(set_mask(smi, *root, all | kfd_smi_event_mask(kfd::kfd_smi_event::kKfdSmiEventAllProcess)) == 8);
  CHECK(set_mask(smi, *b, kfd_smi_event_mask(kfd::kfd_smi_event::kKfdSmiEventVmfault) | kfd_smi_event_mask(kfd::kfd_smi_event::kKfdSmiEventAllProcess)) == 8);
  smi.vm_fault({100, 0x64}, "app");
  CHECK(read_all(smi, *root) == "1 64:app\n");
  CHECK(read_all(smi, *b).empty());   // not privileged: ALL_PROCESS does nothing
  CHECK(read_all(smi, *a) == "1 64:app\n");
  // A kernel retry fault (pid 0) is not reported.
  smi.vm_fault({100, 0}, "kworker");
  CHECK(!smi.readable(*a));

  // The node index in the events that print it.
  smi.page_fault_start({100, 5}, 1000, 0x4000, true);
  smi.page_fault_end({100, 5}, 2000, 0x4000, false);
  smi.migrate_start({100, 5}, 3, 0x1000, 0x3000, 0, 9, 9, 0, 1);
  smi.migrate_end({100, 5}, 4, 0x1000, 0x3000, 0, 9, 1, 0);
  smi.queue_eviction({100, 5}, 5, 0);
  smi.queue_restore({100, 5}, 6, true);
  smi.unmap_from_gpu({100, 5}, 7, 0x1000, 0x1fff, 2);
  smi.process({100, 5}, true, "app");
  smi.process({100, 5}, false, "app");
  CHECK(read_all(smi, *a) ==
        "7 1000 -5 @4000(2) W\n8 2000 -5 @4000(2) U\n5 3 -5 @1000(2000) 0->9 9:0 1\n6 4 -5 @1000(2000) 0->9 1 0\n"
        "9 5 -5 2 0\na 6 -5 2 R\nb 7 -5 @1000(1000) 2 2\nc 5 app\nd 5 app\n");

  // Partial reads take from the front; a zero-byte read is EAGAIN.
  smi.thermal_throttle(0xab, 0xcd);
  CHECK(smi.readable(*a));
  uint8_t three[3];
  CHECK(smi.read(*a, ByteView(three, 3)) == 3);
  CHECK(memcmp(three, "2 a", 3) == 0);
  CHECK(smi.read(*a, ByteView()) == uapi_err::kEagain);
  CHECK(read_all(smi, *a) == "b:cd\n");

  // Release: the client is gone.
  CHECK(smi.release(*b));
  CHECK(!smi.release(*b));
  CHECK(smi.read(*b, ByteView(buf, sizeof buf)) == uapi_err::kEbadf);
  CHECK(!smi.mask(*b).has_value());
  CHECK(smi.client_count() == 2);
  (void)read_all(smi, *root);
}

void test_buffer_limit() {
  drivertest::DmaArena arena;
  AmdCoreKfdSmi smi(arena, 0);
  const uint64_t c = *smi.open(1, false);
  CHECK(set_mask(smi, c, kfd_smi_event_mask(kfd::kfd_smi_event::kKfdSmiEventThermalThrottle)) == 8);
  // "2 0:0\n" is 6 bytes: 1365 lines fill 8190 bytes, the next one does not fit and is dropped whole.
  for (int i = 0; i < 1366; ++i) smi.thermal_throttle(0, 0);
  std::vector<uint8_t> big(10000);
  CHECK(smi.read(c, ByteView(big.data(), big.size())) == 8190);
  // Wrap-around: fill, drain part, fill again across the end, and read it back in order.
  for (int i = 0; i < 1000; ++i) smi.thermal_throttle(0, 0);   // 6000 bytes at 8190.., wrapping
  uint8_t part[600];
  CHECK(smi.read(c, ByteView(part, sizeof part)) == 600);
  for (int i = 0; i < 100; ++i) smi.thermal_throttle(0xF, static_cast<uint64_t>(i % 10));
  const int64_t n = smi.read(c, ByteView(big.data(), big.size()));
  CHECK(n == 5400 + 100 * 6);
  std::string expect;
  for (int i = 0; i < 900; ++i) expect += "2 0:0\n";
  for (int i = 0; i < 100; ++i) expect += "2 f:" + std::to_string(i % 10) + "\n";
  CHECK(n > 0 && std::string(reinterpret_cast<const char*>(big.data()), static_cast<size_t>(n)) == expect);
  // A read never returns more than 8192 bytes, whatever the caller's buffer.
  for (int i = 0; i < 2000; ++i) smi.thermal_throttle(0, 0);
  CHECK(smi.read(c, ByteView(big.data(), big.size())) == 8190);
}

struct Files final : IKfdSmiFiles {
  AmdCoreKfdSmi* the_node = nullptr;
  uint32_t gpu = 0x1234;
  int fd_result = 5;
  uint64_t installed = 0;
  AmdCoreKfdSmi* node(uint32_t gpu_id) override { return gpu_id == gpu ? the_node : nullptr; }
  int install(AmdCoreKfdSmi&, uint64_t client) override {
    installed = client;
    return fd_result;
  }
};

void test_ioctl() {
  drivertest::DmaArena arena;
  AmdCoreKfdSmi smi(arena, 1);
  Files files;
  files.the_node = &smi;
  uint8_t args[8] = {};
  namespace f = kfd::kfd_ioctl_smi_events_args;
  CHECK(kfd_ioctl_smi_events(ByteView(args, 7), files, 10, false) == uapi_err::kEinval);
  (void)uapi_put(ByteView(args, 8), f::gpuid, 0x9999);
  CHECK(kfd_ioctl_smi_events(ByteView(args, 8), files, 10, false) == uapi_err::kEinval);
  CHECK(smi.client_count() == 0);

  (void)uapi_put(ByteView(args, 8), f::gpuid, 0x1234);
  CHECK(kfd_ioctl_smi_events(ByteView(args, 8), files, 10, false) == 0);
  CHECK(*uapi_get(ConstByteView(args, 8), f::anon_fd) == 5);
  CHECK(smi.client_count() == 1);
  CHECK(smi.mask(files.installed).has_value());

  // No descriptor: the client is closed again and the errno returned; anon_fd untouched.
  files.fd_result = -24;   // EMFILE
  (void)uapi_put(ByteView(args, 8), f::anon_fd, 0);
  CHECK(kfd_ioctl_smi_events(ByteView(args, 8), files, 10, false) == -24);
  CHECK(smi.client_count() == 1);
  CHECK(*uapi_get(ConstByteView(args, 8), f::anon_fd) == 0);

  // Out of memory at each allocation of open (the Hive block, the buffer): ENOMEM and no client left behind.
  files.fd_result = 6;
  for (uint32_t i = 0; i < 2; ++i) {
    drivertest::DmaArena failing;
    AmdCoreKfdSmi s(failing, 0);
    files.the_node = &s;
    failing.fail_after(i);
    CHECK(kfd_ioctl_smi_events(ByteView(args, 8), files, 10, false) == uapi_err::kEnomem);
    CHECK(s.client_count() == 0);
    failing.clear_failures();
    CHECK(kfd_ioctl_smi_events(ByteView(args, 8), files, 10, false) == 0);
    CHECK(s.client_count() == 1);
  }

  // Every bit of the gpuid flipped: only the real one opens a client.
  for (uint32_t bit = 0; bit < 32; ++bit) {
    drivertest::DmaArena a2;
    AmdCoreKfdSmi s(a2, 0);
    files.the_node = &s;
    (void)uapi_put(ByteView(args, 8), f::gpuid, 0x1234u ^ (1u << bit));
    CHECK(kfd_ioctl_smi_events(ByteView(args, 8), files, 10, false) == uapi_err::kEinval);
    CHECK(s.client_count() == 0);
  }
}

void test_threads() {
  drivertest::DmaArena arena;
  AmdCoreKfdSmi smi(arena, 0);
  const uint64_t reader = *smi.open(1, false);
  CHECK(set_mask(smi, reader, kfd_smi_event_mask(kfd::kfd_smi_event::kKfdSmiEventQueueEviction)) == 8);
  std::atomic<bool> done{false};
  std::atomic<int> errors{0};
  std::string got;
  std::thread consumer([&]() {
    uint8_t buf[512];
    for (;;) {
      const int64_t n = smi.read(reader, ByteView(buf, sizeof buf));
      if (n > 0) {
        got.append(reinterpret_cast<const char*>(buf), static_cast<size_t>(n));
      } else if (n != uapi_err::kEagain) {
        ++errors;
      } else if (done.load()) {
        if (smi.read(reader, ByteView(buf, sizeof buf)) == uapi_err::kEagain) break;
      }
    }
  });
  std::vector<std::thread> posters;
  for (int t = 0; t < 4; ++t) {
    posters.emplace_back([&smi, &errors, t]() {
      for (int i = 0; i < 2000; ++i) {
        smi.queue_eviction({1, t}, i, 0);
        // Clients come and go meanwhile.
        const Optional<uint64_t> c = smi.open(2, true);
        if (!c.has_value() || !smi.release(*c)) ++errors;
      }
    });
  }
  for (std::thread& p : posters) p.join();
  done = true;
  consumer.join();
  CHECK(errors == 0);
  // Every line arrived whole (some may have been dropped if the buffer filled): each one parses.
  uint32_t lines = 0;
  size_t start = 0;
  bool whole = true;
  for (size_t i = 0; i < got.size(); ++i) {
    if (got[i] != '\n') continue;
    const std::string line = got.substr(start, i - start);
    whole &= line.rfind("9 ", 0) == 0 && line.size() >= 9;
    start = i + 1;
    ++lines;
  }
  CHECK(whole && start == got.size());
  CHECK(lines > 0 && lines <= 8000);
  CHECK(smi.client_count() == 1);
}

}  // namespace

int main() {
  test_lines();
  test_clients();
  test_buffer_limit();
  test_ioctl();
  test_threads();
  if (g_failed != 0) {
    printf("AmdCoreKfdSmiTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdCoreKfdSmiTest: all passed\n");
  return 0;
}
