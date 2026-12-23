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

// Host test of the KFD PROFILER ioctl (AmdgpuCore.md 17.2.7): VERSION, unknown ops, the short buffer; PMC (EPERM without
// CAP_PERFMON, EINVAL for an unknown GPU, lock and unlock with EALREADY/EBUSY/EINVAL, the counters set after a successful lock or
// unlock only, perfcount_enable 1 against anything else, the counters forced on for new queues while locked); PTL (EOPNOTSUPP
// without it, the request counted once per process and GPU and over every requester, the PSP called on the first request and the
// last release only, a failed disable or re-enable undone, the ending process's release not retried, ENOMEM); the lock taking PTL
// with it; the end of a process; and several processes racing for the lock.
#include <stdio.h>
#include <atomic>
#include <thread>
#include <vector>
#include "DmaArena.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreKfdProfiler.hpp"

using namespace hardware::amd_core;
namespace kfd = hardware::amd_core::uapi::kfd;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

struct Device final : IKfdProfilerDevice {
  bool ptl = true;
  int control_result = 0;
  std::atomic<int> disables{0}, enables{0}, perf_on{0}, perf_off{0};
  bool ptl_on = true;   // the PSP's state
  bool ptl_supported() override { return ptl; }
  int ptl_control(bool enable) override {
    if (control_result != 0) return control_result;
    (enable ? enables : disables)++;
    ptl_on = enable;
    return 0;
  }
  void set_perfcount(bool enable) override { (enable ? perf_on : perf_off)++; }
};

struct Nodes final : IKfdProfilerNodes {
  AmdCoreKfdProfiler* profiler = nullptr;
  uint32_t gpu = 0x55;
  bool perfmon = true;
  AmdCoreKfdProfiler* device(uint32_t gpu_id) override { return gpu_id == gpu ? profiler : nullptr; }
  bool perfmon_capable() override { return perfmon; }
};

namespace f = kfd::kfd_ioctl_profiler_args;

int pmc(Nodes& nodes, uint64_t process, uint32_t gpu, uint32_t lock, uint32_t perf) {
  uint8_t a[16] = {};
  ByteView args(a, 16);
  (void)uapi_put(args, f::op, kfd::kfd_profiler_ops::kKfdIocProfilerPmc);
  (void)uapi_put(args, f::pmc_gpu_id, gpu);
  (void)uapi_put(args, f::pmc_lock, lock);
  (void)uapi_put(args, f::pmc_perfcount_enable, perf);
  return kfd_ioctl_profiler(args, nodes, process);
}

int ptl(Nodes& nodes, uint64_t process, uint32_t gpu, uint32_t enable) {
  uint8_t a[16] = {};
  ByteView args(a, 16);
  (void)uapi_put(args, f::op, kfd::kfd_profiler_ops::kKfdIocProfilerPtlControl);
  (void)uapi_put(args, f::ptl_gpu_id, gpu);
  (void)uapi_put(args, f::ptl_enable, enable);
  return kfd_ioctl_profiler(args, nodes, process);
}

void test_version_and_arguments() {
  drivertest::DmaArena arena;
  Device dev;
  AmdCoreKfdProfiler prof(arena, dev);
  Nodes nodes;
  nodes.profiler = &prof;
  uint8_t a[16] = {};
  ByteView args(a, 16);
  (void)uapi_put(args, f::op, kfd::kfd_profiler_ops::kKfdIocProfilerVersion);
  CHECK(kfd_ioctl_profiler(ByteView(a, 15), nodes, 1) == uapi_err::kEinval);
  CHECK(kfd_ioctl_profiler(args, nodes, 1) == 0);
  CHECK(*uapi_get(ConstByteView(a, 16), f::version) == 1);
  for (uint32_t op : {1u, 4u, 0xFFFFFFFFu}) {
    (void)uapi_put(args, f::op, op);
    CHECK(kfd_ioctl_profiler(args, nodes, 1) == uapi_err::kEinval);
  }
  // PMC: EPERM before anything else, EINVAL for a GPU the process does not have.
  nodes.perfmon = false;
  CHECK(pmc(nodes, 1, 0x55, 1, 1) == uapi_err::kEperm);
  CHECK(!prof.owner().has_value());
  nodes.perfmon = true;
  CHECK(pmc(nodes, 1, 0x56, 1, 1) == uapi_err::kEinval);
  CHECK(ptl(nodes, 1, 0x56, 0) == uapi_err::kEinval);
  for (uint32_t bit = 0; bit < 32; ++bit) CHECK(pmc(nodes, 1, 0x55u ^ (1u << bit), 1, 1) == uapi_err::kEinval);
  CHECK(!prof.owner().has_value() && dev.perf_on == 0 && dev.perf_off == 0);
}

void test_lock() {
  drivertest::DmaArena arena;
  Device dev;
  dev.ptl = false;
  AmdCoreKfdProfiler prof(arena, dev);
  Nodes nodes;
  nodes.profiler = &prof;

  CHECK(pmc(nodes, 1, 0x55, 0, 1) == uapi_err::kEinval);   // nothing to unlock
  CHECK(pmc(nodes, 1, 0x55, 2, 1) == uapi_err::kEinval);   // not an operation
  CHECK(dev.perf_on == 0);
  CHECK(!prof.perfcount_forced());

  CHECK(pmc(nodes, 1, 0x55, 1, 1) == 0);
  CHECK(prof.owner().has_value() && *prof.owner() == 1);
  CHECK(prof.perfcount_forced());
  CHECK(dev.perf_on == 1);
  CHECK(pmc(nodes, 1, 0x55, 1, 1) == uapi_err::kEalready);
  CHECK(pmc(nodes, 2, 0x55, 1, 1) == uapi_err::kEbusy);
  CHECK(pmc(nodes, 2, 0x55, 0, 0) == uapi_err::kEinval);   // not the holder
  CHECK(dev.perf_on == 1 && dev.perf_off == 0);             // no counter change on a refused call
  CHECK(pmc(nodes, 1, 0x55, 0, 2) == 0);                    // perfcount_enable 2: off
  CHECK(dev.perf_off == 1);
  CHECK(!prof.owner().has_value() && !prof.perfcount_forced());
  CHECK(pmc(nodes, 2, 0x55, 1, 0) == 0);   // locked with the counters off
  CHECK(dev.perf_off == 2 && *prof.owner() == 2);
  CHECK(pmc(nodes, 2, 0x55, 0, 1) == 0);   // unlocked with them on, as the reference
  CHECK(dev.perf_on == 2);

  // The end of the holding process turns the counters off and frees the device; another process's end changes nothing.
  CHECK(pmc(nodes, 3, 0x55, 1, 1) == 0);
  prof.process_release(4, 0x55);
  CHECK(*prof.owner() == 3);
  const int off = dev.perf_off;
  prof.process_release(3, 0x55);
  CHECK(!prof.owner().has_value() && dev.perf_off == off + 1);
  // PTL_CONTROL without PTL.
  CHECK(ptl(nodes, 3, 0x55, 0) == uapi_err::kEopnotsupp);
  CHECK(ptl(nodes, 3, 0x55, 1) == uapi_err::kEopnotsupp);
}

void test_ptl() {
  drivertest::DmaArena arena;
  Device dev;
  AmdCoreKfdProfiler prof(arena, dev);
  Nodes nodes;
  nodes.profiler = &prof;

  // Withdrawing what was never asked: nothing happens.
  CHECK(ptl(nodes, 1, 0x55, 1) == 0);
  CHECK(dev.enables == 0 && prof.ptl_disable_count() == 0);

  // The first request disables PTL; the same process again counts once; a second process adds a count only.
  CHECK(ptl(nodes, 1, 0x55, 0) == 0);
  CHECK(dev.disables == 1 && !dev.ptl_on && prof.ptl_disable_count() == 1 && prof.ptl_disabled_by_profiler());
  CHECK(ptl(nodes, 1, 0x55, 0) == 0);
  CHECK(prof.ptl_disable_count() == 1);
  CHECK(prof.ptl_disable_request(2, 0x55) == 0);
  CHECK(prof.ptl_disable_request(1, 0x66) == 0);   // the same process on another node of the device
  CHECK(dev.disables == 1 && prof.ptl_disable_count() == 3);

  // The last release enables it again.
  CHECK(prof.ptl_disable_release(2, 0x55, false) == 0);
  CHECK(prof.ptl_disable_release(1, 0x66, false) == 0);
  CHECK(dev.enables == 0 && prof.ptl_disable_count() == 1);
  // A failed re-enable is kept for a retry by a live process...
  dev.control_result = -5;
  CHECK(ptl(nodes, 1, 0x55, 7) == -5);   // any non-zero enable withdraws
  CHECK(prof.ptl_disable_count() == 1 && prof.ptl_disabled_by_profiler() && prof.has_ptl_request(1, 0x55));
  dev.control_result = 0;
  CHECK(ptl(nodes, 1, 0x55, 1) == 0);
  CHECK(dev.enables == 1 && dev.ptl_on && prof.ptl_disable_count() == 0 && !prof.ptl_disabled_by_profiler());
  CHECK(!prof.has_ptl_request(1, 0x55));

  // A failed disable leaves nothing counted.
  dev.control_result = -110;
  CHECK(ptl(nodes, 1, 0x55, 0) == -110);
  CHECK(prof.ptl_disable_count() == 0 && !prof.has_ptl_request(1, 0x55) && !prof.ptl_disabled_by_profiler());
  dev.control_result = 0;

  // An ending process gives the request up even when the re-enable fails.
  CHECK(ptl(nodes, 1, 0x55, 0) == 0);
  dev.control_result = -5;
  prof.process_release(1, 0x55);
  CHECK(prof.ptl_disable_count() == 0 && !prof.has_ptl_request(1, 0x55) && !prof.ptl_disabled_by_profiler());
  dev.control_result = 0;

  // Out of memory for the request record: ENOMEM, and the PSP not touched.
  {
    drivertest::DmaArena failing;
    Device d2;
    AmdCoreKfdProfiler p2(failing, d2);
    failing.fail_after(0);
    CHECK(p2.ptl_disable_request(1, 1) == uapi_err::kEnomem);
    CHECK(d2.disables == 0 && p2.ptl_disable_count() == 0);
    failing.clear_failures();
    CHECK(p2.ptl_disable_request(1, 1) == 0);
    CHECK(d2.disables == 1);
  }
}

void test_lock_with_ptl() {
  drivertest::DmaArena arena;
  Device dev;
  AmdCoreKfdProfiler prof(arena, dev);
  Nodes nodes;
  nodes.profiler = &prof;
  // Locking asks for PTL off; unlocking lets it go.
  CHECK(pmc(nodes, 1, 0x55, 1, 1) == 0);
  CHECK(dev.disables == 1 && prof.has_ptl_request(1, 0x55) && dev.perf_on == 1);
  CHECK(pmc(nodes, 1, 0x55, 0, 0) == 0);
  CHECK(dev.enables == 1 && !prof.has_ptl_request(1, 0x55) && dev.perf_off == 1);
  // The PTL request of a lock fails: the error comes back, the lock stays (as the reference), the counters are not set.
  dev.control_result = -16;
  CHECK(pmc(nodes, 2, 0x55, 1, 1) == -16);
  CHECK(prof.owner().has_value() && *prof.owner() == 2 && dev.perf_on == 1);
  dev.control_result = 0;
  // Unlocking with nothing requested: the lock goes, PTL untouched.
  CHECK(pmc(nodes, 2, 0x55, 0, 0) == 0);
  CHECK(!prof.owner().has_value() && dev.enables == 1);
  // The end of the holder releases both.
  CHECK(pmc(nodes, 3, 0x55, 1, 1) == 0);
  prof.process_release(3, 0x55);
  CHECK(!prof.owner().has_value() && prof.ptl_disable_count() == 0 && dev.ptl_on);
}

void test_threads() {
  drivertest::DmaArena arena;
  Device dev;
  AmdCoreKfdProfiler prof(arena, dev);
  Nodes nodes;
  nodes.profiler = &prof;
  std::atomic<int> errors{0}, locks{0};
  std::vector<std::thread> threads;
  for (int t = 1; t <= 4; ++t) {
    threads.emplace_back([&, t]() {
      const uint64_t process = static_cast<uint64_t>(t);
      for (int i = 0; i < 2000; ++i) {
        const int r = pmc(nodes, process, 0x55, 1, 1);
        if (r == 0) {
          ++locks;
          if (pmc(nodes, process, 0x55, 1, 1) != uapi_err::kEalready) ++errors;
          if (pmc(nodes, process, 0x55, 0, 0) != 0) ++errors;
        } else if (r != uapi_err::kEbusy) {
          ++errors;
        }
        if (ptl(nodes, process, 0x55, 0) != 0 || ptl(nodes, process, 0x55, 1) != 0) ++errors;
      }
    });
  }
  for (std::thread& th : threads) th.join();
  CHECK(errors == 0);
  CHECK(locks > 0);
  CHECK(!prof.owner().has_value());
  CHECK(prof.ptl_disable_count() == 0 && dev.ptl_on);
  CHECK(dev.disables == dev.enables);
}

}  // namespace

int main() {
  test_version_and_arguments();
  test_lock();
  test_ptl();
  test_lock_with_ptl();
  test_threads();
  if (g_failed != 0) {
    printf("AmdCoreKfdProfilerTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdCoreKfdProfilerTest: all passed\n");
  return 0;
}
