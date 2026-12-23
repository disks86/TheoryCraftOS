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

// Host test of the KFD debugger interface (AmdgpuCore.md 17.2.7, AmdgpuCore.Kfd.md): the exception-code kinds and the version rules;
// the shared watch points of a GPU; RUNTIME_ENABLE (EBUSY, EEXIST, the MES first call, TTMP setup per generation, disable) and its
// wait for the debugger (released by SEND_RUNTIME_EVENT from another thread, a signal and the retry); DBG_TRAP's checks in the
// reference's order with the target reference always given back; ENABLE (EALREADY, ENODEV, EBUSY, EBADF, EFAULT with everything
// undone, the runtime information copy, deferred and immediate activation, activation failures with their unwind and runtime
// state); DISABLE; raising events (device, process, queue by queue ID or doorbell, subscription, the first fault's data); the
// interrupt path to the runtime (the context save area's error word and event) and to the VM-fault eviction; every other operation
// with its outputs and errors (override, launch mode with the 8-bit cut, suspend/resume with the INVALID and ERROR bits, HWS and
// MES, watch points, flags with the rewind, query event, exception info, queue and device snapshots); allocation failure; 4000
// bit-flipped DBG_TRAP requests against the invariants; interrupts and ioctls on several threads.
#include <stdio.h>
#include <string.h>
#include <atomic>
#include <chrono>
#include <mutex>
#include <new>
#include <random>
#include <string>
#include <thread>
#include <vector>
#include "DmaArena.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreKfdDebug.hpp"

using namespace hardware::amd_core;
namespace kfd = hardware::amd_core::uapi::kfd;
namespace ec = kfd::kfd_dbg_trap_exception_code;
namespace rs = kfd::kfd_dbg_runtime_state;
namespace ops = kfd::kfd_dbg_trap_operations;
using namespace hardware::amd_core::uapi_err;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr int kEnodata = -61;
constexpr uint32_t kGpuA = 0x1111, kGpuB = 0x2222, kGpuC = 0x3333;
constexpr uint64_t kUserBase = 0x100000;

void put(std::vector<uint8_t>& b, size_t at, uint64_t v, int bytes) {
  for (int i = 0; i < bytes; ++i) b[at + i] = static_cast<uint8_t>(v >> (8 * i));
}
uint64_t get(const std::vector<uint8_t>& b, size_t at, int bytes) {
  uint64_t v = 0;
  for (int i = 0; i < bytes; ++i) v |= uint64_t{b[at + i]} << (8 * i);
  return v;
}

struct Memory final : IKfdUserMemory {
  std::mutex m;
  std::vector<uint8_t> bytes = std::vector<uint8_t>(0x10000);
  bool in(uint64_t address, uint64_t size) const {
    return address >= kUserBase && size <= bytes.size() && address - kUserBase <= bytes.size() - size;
  }
  bool copy_from_user(uint64_t address, ByteView out) override {
    std::lock_guard<std::mutex> l(m);
    if (!in(address, out.size())) return false;
    for (uint64_t i = 0; i < out.size(); ++i) out[i] = bytes[address - kUserBase + i];
    return true;
  }
  bool copy_to_user(uint64_t address, ConstByteView in_bytes) override {
    std::lock_guard<std::mutex> l(m);
    if (!in(address, in_bytes.size())) return false;
    for (uint64_t i = 0; i < in_bytes.size(); ++i) bytes[address - kUserBase + i] = in_bytes[i];
    return true;
  }
  uint64_t read(uint64_t address, int n) { std::lock_guard<std::mutex> l(m); return get(bytes, address - kUserBase, n); }
  void write(uint64_t address, uint64_t v, int n) { std::lock_guard<std::mutex> l(m); put(bytes, address - kUserBase, v, n); }
};

struct Files final : IKfdDebugFiles {
  std::atomic<int> open{0};
  Optional<uint64_t> get_file(uint32_t fd) override {
    if (fd >= 100) return {};
    ++open;
    return uint64_t{fd} + 1000;
  }
};

struct Platform final : IKfdDebugPlatform {
  std::mutex m;
  Memory target;
  std::vector<std::string> log;
  std::atomic<int> files_put{0}, notifies{0}, deferred_notifies{0}, sessions{0}, waits{0};
  std::atomic<bool> interrupt_wait{false};
  bool trap_flag_kfd = false;
  uint32_t gws = 0;
  std::vector<uint32_t> events_set;
  std::vector<std::vector<uint8_t>> vm_faults;
  int gfx_off_balance = 0;
  // Results to inject (per GPU where it matters).
  uint32_t fail_refresh_gpu = 0, fail_mes_gpu = 0, fail_reserve_gpu = 0, fail_validate_gpu = 0, fail_lock_gpu = 0,
           fail_map_gpu = 0, fail_execute_gpu = 0, fail_info_gpu = 0;
  int reserve_error = kEbusy;
  uint32_t validate_supported = 0xFF;
  std::vector<uint32_t> fail_suspend_queues, busy_queues, fail_resume_queues, cu_masked_queues;
  std::vector<KfdShaderDebugger> shader_debugger;
  std::vector<std::pair<uint32_t, uint32_t>> watch_sets;   // (id, xcc)
  std::vector<uint32_t> wave_copies;

  void add(const std::string& s) { std::lock_guard<std::mutex> l(m); log.push_back(s); }
  bool logged(const std::string& s) { std::lock_guard<std::mutex> l(m); for (auto& e : log) if (e == s) return true; return false; }
  int count(const std::string& s) { std::lock_guard<std::mutex> l(m); int n = 0; for (auto& e : log) n += e == s; return n; }
  void clear() { std::lock_guard<std::mutex> l(m); log.clear(); }
  static std::string id(uint32_t g) { return std::to_string(g); }

  IKfdUserMemory& memory() override { return target; }
  void put_file(uint64_t) override { ++files_put; }
  void notify(uint64_t file, bool deferred) override { (deferred ? deferred_notifies : notifies)++; add("notify " + std::to_string(file)); }
  int wait_interruptible(kernel::Semaphore& semaphore) override {
    ++waits;
    if (interrupt_wait) return kKfdEintr;
    semaphore.acquire();
    return 0;
  }
  void session_started(uint64_t debugger) override { ++sessions; add("session+ " + std::to_string(debugger)); }
  void session_ended(uint64_t debugger) override { --sessions; add("session- " + std::to_string(debugger)); }
  uint32_t gws_held(uint32_t) override { return gws; }
  void set_debug_trap_enabled(bool enabled) override { trap_flag_kfd = enabled; }
  void set_event(uint32_t event_id) override { std::lock_guard<std::mutex> l(m); events_set.push_back(event_id); }
  void evict_and_signal_vm_fault(uint32_t gpu_id, ConstByteView data) override {
    std::lock_guard<std::mutex> l(m);
    vm_faults.emplace_back(data.begin(), data.end());
    log.push_back("evict " + id(gpu_id));
  }
  void drain_interrupts(uint32_t gpu_id) override { add("drain " + id(gpu_id)); }
  void gfx_off(uint32_t gpu_id, bool allow) override {
    std::lock_guard<std::mutex> l(m);
    gfx_off_balance += allow ? 1 : -1;
    log.push_back(std::string("gfxoff ") + id(gpu_id) + (allow ? " on" : " off"));
  }
  uint32_t enable_debug_trap(uint32_t gpu_id, bool restore, uint32_t vmid) override {
    add("enable " + id(gpu_id) + (restore ? " restore " : " ") + std::to_string(vmid));
    return 0x100 | gpu_id;
  }
  uint32_t disable_debug_trap(uint32_t gpu_id, bool keep, uint32_t vmid) override {
    add("disable " + id(gpu_id) + (keep ? " keep " : " ") + std::to_string(vmid));
    return 0;
  }
  int validate_trap_override(uint32_t gpu_id, uint32_t mode, uint32_t* supported) override {
    if (gpu_id == fail_validate_gpu) return kEinval;
    if (mode > 1) return kEinval;
    *supported &= validate_supported;
    return 0;
  }
  uint32_t set_trap_override(uint32_t gpu_id, uint32_t, uint32_t mode, uint32_t bits, uint32_t request, uint32_t* previous,
                             uint32_t spi) override {
    add("override " + id(gpu_id));
    *previous = 0x5A;
    return (spi & ~0xFFu) | ((mode == 1 ? (bits & request) : (bits | request)) & 0xFFu);
  }
  uint32_t set_wave_launch_mode(uint32_t gpu_id, uint32_t mode, uint32_t) override {
    add("launch " + id(gpu_id) + " " + std::to_string(mode));
    return mode << 16;
  }
  uint32_t set_address_watch(uint32_t gpu_id, uint64_t, uint32_t, uint32_t wid, uint32_t, uint32_t, uint32_t xcc) override {
    std::lock_guard<std::mutex> l(m);
    watch_sets.emplace_back(wid, xcc);
    log.push_back("watch " + id(gpu_id) + " " + std::to_string(wid));
    return 0xAA00 | wid;
  }
  uint32_t clear_address_watch(uint32_t gpu_id, uint32_t wid) override { add("unwatch " + id(gpu_id) + " " + std::to_string(wid)); return 0; }
  void set_trap_debug_flag(uint32_t gpu_id, bool enabled) override { add(std::string("tma ") + id(gpu_id) + (enabled ? " 1" : " 0")); }
  int refresh_runlist(uint32_t gpu_id) override { add("runlist " + id(gpu_id)); return gpu_id == fail_refresh_gpu ? kEio() : 0; }
  int lock_and_unmap(uint32_t gpu_id) override { add("lock " + id(gpu_id)); return gpu_id == fail_lock_gpu ? kEbusy : 0; }
  int map_and_unlock(uint32_t gpu_id) override { add("unlock " + id(gpu_id)); return gpu_id == fail_map_gpu ? kEio() : 0; }
  int reserve_debug_vmid(uint32_t gpu_id) override { add("reserve " + id(gpu_id)); return gpu_id == fail_reserve_gpu ? reserve_error : 0; }
  int release_debug_vmid(uint32_t gpu_id) override { add("release " + id(gpu_id)); return 0; }
  int set_shader_debugger(uint32_t gpu_id, const KfdShaderDebugger& state) override {
    std::lock_guard<std::mutex> l(m);
    shader_debugger.push_back(state);
    log.push_back("mes " + id(gpu_id) + (state.sq_trap_enable ? " sq" : " nosq"));
    return gpu_id == fail_mes_gpu ? kEio() : 0;
  }
  static bool has(const std::vector<uint32_t>& v, uint32_t x) { for (uint32_t e : v) if (e == x) return true; return false; }
  int suspend_queue(uint32_t, uint32_t queue_id) override {
    add("suspend " + std::to_string(queue_id));
    if (has(busy_queues, queue_id)) return kEbusy;
    return has(fail_suspend_queues, queue_id) ? kEio() : 0;
  }
  int resume_queue(uint32_t, uint32_t queue_id) override {
    add("resume " + std::to_string(queue_id));
    return has(fail_resume_queues, queue_id) ? kEio() : 0;
  }
  int execute_queues(uint32_t gpu_id, uint32_t grace) override {
    add("execute " + id(gpu_id) + " " + std::to_string(grace));
    return gpu_id == fail_execute_gpu ? kEio() : 0;
  }
  void wake_destroy_waiters(uint32_t gpu_id) override { add("wake " + id(gpu_id)); }
  void fence_after_mes_suspend(uint32_t gpu_id) override { add("fence " + id(gpu_id)); }
  void flush_hdp(uint32_t gpu_id) override { add("hdp " + id(gpu_id)); }
  void copy_wave_state(uint32_t, uint32_t queue_id) override { std::lock_guard<std::mutex> l(m); wave_copies.push_back(queue_id); }
  int set_queue_workaround(uint32_t, uint32_t queue_id, bool enable) override {
    add(std::string("wa ") + std::to_string(queue_id) + (enable ? " 1" : " 0"));
    return enable && has(cu_masked_queues, queue_id) ? kEbusy : 0;
  }
  bool queue_properties(uint32_t queue_id, KfdDebugQueueProperties* out) override {
    out->ring_base_address = 0x10000ull * queue_id;
    out->write_pointer_address = 0x20000ull + queue_id;
    out->read_pointer_address = 0x30000ull + queue_id;
    out->ctx_save_restore_address = kUserBase + 0x1000ull * queue_id;
    out->ring_size = 0x1000;
    out->queue_type = 2;
    out->ctx_save_restore_area_size = 0x9000;
    return true;
  }
  bool device_info(uint32_t gpu_id, KfdDebugDeviceInfo* out) override {
    if (gpu_id == fail_info_gpu) return false;
    out->lds_base = 0x1000000000000ull;
    out->lds_limit = 0x10000FFFFFFFFull;
    out->gpuvm_limit = 0x7FFFFFFFFFFFull;
    out->device_id = 0x744C;
    out->vendor_id = 0x1002;
    out->gfx_target_version = gpu_id == kGpuA ? 90402 : 110000;
    out->capability = 0x12345678;
    out->capability2 = 3;
    out->debug_prop = 0x55;
    return true;
  }
  static int kEio() { return -5; }
};

constexpr uint32_t kPreciseCaps = kfd::kHsaCapTrapDebugPreciseMemoryOperationsSupported |
                                  kfd::kHsaCapTrapDebugPreciseAluOperationsSupported;

KfdDebugGpuInfo gpu_info(uint32_t id, IpVersion gc, bool mes, AmdCoreKfdDebugDevice& device) {
  KfdDebugGpuInfo g;
  g.gpu_id = id;
  g.gc = gc;
  g.mes = mes;
  g.mec2_fw_version = 0x1000;
  g.last_vmid_kfd = 15;
  g.xcc_mask = id == kGpuA ? 0x5 : 0x1;
  g.capability = kPreciseCaps;
  g.capability2 = kfd::kHsaCap2TrapDebugLdsOutOfAddrRangeSupported;
  g.device = &device;
  return g;
}

struct Fixture {
  drivertest::DmaArena arena;
  Platform platform;
  AmdCoreKfdDebugDevice device_a, device_b, device_c;
  std::vector<KfdDebugGpuInfo> gpus;
  alignas(AmdCoreKfdDebug) unsigned char storage[sizeof(AmdCoreKfdDebug)];
  AmdCoreKfdDebug* debug = nullptr;

  // GPU A: GC 9.4.2 (HWS, per-VMID), GPU B: GC 11.0.0 (MES, CWSR workaround), GPU C: GC 9.0.1 (HWS, debug VMID).
  explicit Fixture(uint64_t process = 77, std::vector<KfdDebugGpuInfo> custom = {}) {
    if (custom.empty()) {
      gpus.push_back(gpu_info(kGpuA, IpVersion{9, 4, 2}, false, device_a));
      gpus.push_back(gpu_info(kGpuB, IpVersion{11, 0, 0}, true, device_b));
      gpus.push_back(gpu_info(kGpuC, IpVersion{9, 0, 1}, false, device_c));
    } else {
      gpus = custom;
    }
    debug = new (storage) AmdCoreKfdDebug(arena, platform, ArrayView<const KfdDebugGpuInfo>(gpus.data(), gpus.size()), process);
  }
  ~Fixture() { debug->~AmdCoreKfdDebug(); }
  AmdCoreKfdDebug& d() { return *debug; }
};

// The other side of DBG_TRAP: one caller (the debugger) and one target found by pid.
struct Targets final : IKfdDebugTargets {
  AmdCoreKfdDebug* debug = nullptr;
  uint32_t pid = 500;
  bool task_found = true, is_caller = false, ptraced = true, lead_ptraced = true, primary = true;
  int get_error = 0;
  bool last_create = false;
  std::atomic<int> held{0};
  bool find_task(uint32_t p, KfdDebugTask* out) override {
    if (!task_found || p != pid) return false;
    out->is_caller = is_caller;
    out->ptraced_by_caller = ptraced;
    return true;
  }
  int get_target(uint32_t, bool create, KfdDebugTarget* out) override {
    last_create = create;
    if (get_error != 0) return get_error;
    out->debug = debug;
    out->primary = primary;
    out->lead_ptraced_by_caller = lead_ptraced;
    ++held;
    return 0;
  }
  void put_target(const KfdDebugTarget&) override { --held; }
};

struct Debugger {
  Memory memory;
  Files files;
  Targets targets;
  KfdDebugCaller caller{900, true, false, memory, files};
  explicit Debugger(AmdCoreKfdDebug& d) { targets.debug = &d; }
};

namespace dbg = kfd::kfd_ioctl_dbg_trap_args;

std::vector<uint8_t> trap_args(uint32_t op, uint32_t pid = 500) {
  std::vector<uint8_t> a(dbg::kSize);
  put(a, 0, pid, 4);
  put(a, 4, op, 4);
  return a;
}
int trap(Debugger& g, std::vector<uint8_t>& a) { return kfd_ioctl_dbg_trap(ByteView(a.data(), a.size()), g.caller, g.targets); }

int enable(Debugger& g, uint64_t mask = ~0ull, uint32_t fd = 5, uint64_t rinfo = kUserBase, uint32_t rinfo_size = 16) {
  std::vector<uint8_t> a = trap_args(ops::kKfdIocDbgTrapEnable);
  put(a, 8, mask, 8);
  put(a, 16, rinfo, 8);
  put(a, 24, rinfo_size, 4);
  put(a, 28, fd, 4);
  return trap(g, a);
}

int runtime(AmdCoreKfdDebug& d, uint32_t mode, uint64_t r_debug = 0xDEB0) {
  std::vector<uint8_t> a(16);
  put(a, 0, r_debug, 8);
  put(a, 8, mode, 4);
  return d.ioctl_runtime_enable(ByteView(a.data(), a.size()));
}

int send_runtime_event(Debugger& g, uint64_t mask, uint32_t gpu = 0, uint32_t queue = 0) {
  std::vector<uint8_t> a = trap_args(ops::kKfdIocDbgTrapSendRuntimeEvent);
  put(a, 8, mask, 8);
  put(a, 16, gpu, 4);
  put(a, 20, queue, 4);
  return trap(g, a);
}

// Enables the runtime with the debugger attached: the runtime thread waits until the debugger answers EC_PROCESS_RUNTIME.
void runtime_with_debugger(Fixture& f, Debugger& g, uint32_t mode = 1) {
  std::atomic<int> result{1};
  std::thread runtime_thread([&] { result = runtime(f.d(), mode); });
  while (f.platform.waits.load() == 0) std::this_thread::yield();
  CHECK(send_runtime_event(g, kfd_ec_mask(ec::kEcProcessRuntime)) == 0);
  runtime_thread.join();
  CHECK(result == 0);
  f.platform.waits = 0;
}

// --- tests ----------------------------------------------------------------------------------------------------------------------------

void test_rules() {
  CHECK(kfd_ec_mask(1) == 1 && kfd_ec_mask(49) == 1ull << 48 && kfd_ec_mask(0) == 0 && kfd_ec_mask(65) == 0 && kfd_ec_mask(64) == 1ull << 63);
  CHECK(kfd_ec_is_queue(ec::kEcQueueWaveAbort) && kfd_ec_is_queue(ec::kEcQueueNew) && !kfd_ec_is_queue(7) && !kfd_ec_is_queue(0));
  CHECK(kfd_ec_is_device(ec::kEcDeviceMemoryViolation) && kfd_ec_is_device(ec::kEcDeviceNew) && !kfd_ec_is_device(ec::kEcQueueNew));
  CHECK(kfd_ec_is_process(ec::kEcProcessRuntime) && kfd_ec_is_process(ec::kEcProcessDeviceRemove) && !kfd_ec_is_process(ec::kEcMax));
  CHECK(!kfd_ec_is_process(64) && !kfd_ec_is_device(0xFFFFFFFF));
  CHECK(kfd_dbg_per_vmid_supported(IpVersion{9, 4, 2}) && kfd_dbg_per_vmid_supported(IpVersion{9, 5, 0}) &&
        kfd_dbg_per_vmid_supported(IpVersion{11, 0, 0}) && kfd_dbg_per_vmid_supported(IpVersion{12, 1, 0}));
  CHECK(!kfd_dbg_per_vmid_supported(IpVersion{9, 4, 1}) && !kfd_dbg_per_vmid_supported(IpVersion{10, 3, 0}) &&
        !kfd_dbg_per_vmid_supported(IpVersion{9, 0, 1}));
  CHECK(!kfd_dbg_rlc_restore_supported(IpVersion{10, 1, 1}) && !kfd_dbg_rlc_restore_supported(IpVersion{10, 1, 10}) &&
        kfd_dbg_rlc_restore_supported(IpVersion{10, 1, 2}));
  CHECK(kfd_dbg_cwsr_workaround(IpVersion{11, 0, 0}) && kfd_dbg_cwsr_workaround(IpVersion{11, 0, 3}) &&
        !kfd_dbg_cwsr_workaround(IpVersion{11, 0, 4}) && !kfd_dbg_cwsr_workaround(IpVersion{10, 3, 0}));
  CHECK(!kfd_dbg_gws_supported(IpVersion{9, 0, 1}, 0x81B5) && kfd_dbg_gws_supported(IpVersion{9, 0, 1}, 0x81B6));
  CHECK(!kfd_dbg_gws_supported(IpVersion{9, 2, 1}, 0x1B5) && kfd_dbg_gws_supported(IpVersion{9, 2, 1}, 0x1B6));
  CHECK(!kfd_dbg_gws_supported(IpVersion{9, 4, 0}, 0x1B5) && !kfd_dbg_gws_supported(IpVersion{9, 4, 1}, 0x2F) &&
        kfd_dbg_gws_supported(IpVersion{9, 4, 1}, 0x30));
  CHECK(!kfd_dbg_gws_supported(IpVersion{11, 0, 2}, 0xFFFF) && kfd_dbg_gws_supported(IpVersion{10, 3, 0}, 0));
}

void test_watch_device() {
  AmdCoreKfdDebugDevice device;
  uint32_t p1 = 0, p2 = 0;
  CHECK(*device.allocate(p1) == 0 && *device.allocate(p2) == 1 && *device.allocate(p1) == 2 && *device.allocate(p2) == 3);
  CHECK(!device.allocate(p1).has_value() && p1 == 0x5 && p2 == 0xA && device.allocated() == 0xF);
  CHECK(device.owns(1, p2) && !device.owns(1, p1) && !device.owns(7, 0xFF));
  device.release(1, p1);   // not p1's: nothing happens
  CHECK(device.allocated() == 0xF);
  device.release(1, p2);
  CHECK(device.allocated() == 0xD && p2 == 0x8 && *device.allocate(p1) == 1 && p1 == 0x7);
  device.release(9, p1);
  CHECK(device.allocated() == 0xF);
}

void test_runtime_enable_alone() {
  Fixture f;
  std::vector<uint8_t> short_args(15);
  CHECK(f.d().ioctl_runtime_enable(ByteView(short_args.data(), short_args.size())) == kEinval);
  // A queue on any GPU: EEXIST (after the MES of the GPUs before it).
  CHECK(f.d().queue_created(kGpuC, 4, 40, true));
  CHECK(runtime(f.d(), 1) == kEexist);
  CHECK(f.d().runtime_info().runtime_state == rs::kDebugRuntimeStateDisabled);
  CHECK(f.platform.logged("mes " + Platform::id(kGpuB) + " nosq"));   // GC 11.0.0 has the CWSR workaround: no SQ trap
  f.d().queue_destroyed(kGpuC, 4);
  f.platform.clear();
  f.platform.fail_mes_gpu = kGpuB;
  CHECK(runtime(f.d(), 1) == -5);
  CHECK(f.d().runtime_info().runtime_state == rs::kDebugRuntimeStateDisabled);
  f.platform.fail_mes_gpu = 0;
  f.platform.clear();
  CHECK(runtime(f.d(), 3, 0x1234) == 0);
  KfdRuntimeInfo info = f.d().runtime_info();
  CHECK(info.runtime_state == rs::kDebugRuntimeStateEnabled && info.r_debug == 0x1234 && info.ttmp_setup);
  // TTMP setup: per-VMID GPUs get the trap enabled at VMID 0; GC 9.0.1 keeps it for a session it does not have yet.
  CHECK(f.platform.logged("enable " + Platform::id(kGpuA) + " 0") && f.platform.logged("enable " + Platform::id(kGpuB) + " 0"));
  CHECK(!f.platform.logged("enable " + Platform::id(kGpuC) + " 0") && f.platform.waits == 0);
  CHECK(runtime(f.d(), 1) == kEbusy);
  f.platform.clear();
  CHECK(runtime(f.d(), 0) == 0);
  info = f.d().runtime_info();
  CHECK(info.runtime_state == rs::kDebugRuntimeStateDisabled && info.r_debug == 0 && !info.ttmp_setup);
  CHECK(f.platform.logged("disable " + Platform::id(kGpuA) + " 15") && f.platform.logged("runlist " + Platform::id(kGpuA)));
  CHECK(f.platform.logged("mes " + Platform::id(kGpuB) + " nosq") && !f.platform.logged("disable " + Platform::id(kGpuC) + " 15"));
  // A failing refresh is reported, the state is disabled anyway.
  CHECK(runtime(f.d(), 1) == 0);
  f.platform.fail_refresh_gpu = kGpuA;
  CHECK(runtime(f.d(), 0) == -5 && f.d().runtime_info().runtime_state == rs::kDebugRuntimeStateDisabled);
  f.platform.fail_refresh_gpu = 0;

  // GC 10.1.1 cannot restore the debug registers: TTMP setup keeps GFXOFF off and restores the trap registers, disable lets it go.
  AmdCoreKfdDebugDevice device;
  Fixture g(5, {gpu_info(kGpuA, IpVersion{10, 1, 1}, false, device)});
  CHECK(runtime(g.d(), 3) == 0);
  CHECK(g.platform.logged("gfxoff " + Platform::id(kGpuA) + " off") && g.platform.logged("enable " + Platform::id(kGpuA) + " restore 15"));
  CHECK(g.platform.gfx_off_balance == -1);
  CHECK(runtime(g.d(), 0) == 0 && g.platform.gfx_off_balance == 0);
}

void test_trap_checks() {
  Fixture f;
  Debugger g(f.d());
  std::vector<uint8_t> a = trap_args(ops::kKfdIocDbgTrapDisable);
  std::vector<uint8_t> short_args(31);
  CHECK(kfd_ioctl_dbg_trap(ByteView(short_args.data(), short_args.size()), g.caller, g.targets) == kEinval);
  g.caller.primary = false;
  CHECK(trap(g, a) == kEopnotsupp);
  g.caller.primary = true;
  g.caller.no_hws = true;
  CHECK(trap(g, a) == kEinval);
  g.caller.no_hws = false;
  std::vector<uint8_t> other = trap_args(ops::kKfdIocDbgTrapDisable, 501);
  CHECK(trap(g, other) == kEsrch);
  g.targets.get_error = kEnomem;
  CHECK(trap(g, a) == kEnomem && g.targets.held == 0);
  g.targets.get_error = 0;
  // ENABLE creates the KFD process only for a ptrace child that is not the caller.
  CHECK(enable(g, 0, 200) == kEbadf && g.targets.last_create);
  g.targets.is_caller = true;
  CHECK(enable(g, 0, 200) == kEbadf && !g.targets.last_create);
  g.targets.is_caller = false;
  g.targets.ptraced = false;
  CHECK(enable(g, 0, 200) == kEbadf && !g.targets.last_create);
  CHECK(trap(g, a) == kEinval && !g.targets.last_create);
  g.targets.primary = false;
  CHECK(trap(g, a) == kEopnotsupp && g.targets.held == 0);
  g.targets.primary = true;
  // Another process that is neither the lead thread's tracer nor the session's debugger: EPERM.
  g.targets.lead_ptraced = false;
  CHECK(trap(g, a) == kEperm);
  // The process itself needs no attachment.
  g.caller.process_id = 77;
  CHECK(trap(g, a) == kEinval);   // not enabled
  g.caller.process_id = 900;
  g.targets.lead_ptraced = true;
  CHECK(trap(g, a) == kEinval);
  CHECK(g.targets.held == 0);
  // Session open, runtime not enabled: the runtime operations are EPERM, the others run.
  CHECK(enable(g) == 0 && f.d().debug_trap_enabled());
  for (uint32_t op : {ops::kKfdIocDbgTrapSetWaveLaunchOverride, ops::kKfdIocDbgTrapSetWaveLaunchMode, ops::kKfdIocDbgTrapSuspendQueues,
                      ops::kKfdIocDbgTrapResumeQueues, ops::kKfdIocDbgTrapSetNodeAddressWatch,
                      ops::kKfdIocDbgTrapClearNodeAddressWatch, ops::kKfdIocDbgTrapSetFlags}) {
    std::vector<uint8_t> b = trap_args(op);
    CHECK(trap(g, b) == kEperm);
  }
  std::vector<uint8_t> unknown = trap_args(15);
  CHECK(trap(g, unknown) == kEinval);
  std::vector<uint8_t> query = trap_args(ops::kKfdIocDbgTrapQueryDebugEvent);
  CHECK(trap(g, query) == kEagain);
  // The session's debugger keeps its right after the tracer link goes.
  g.targets.lead_ptraced = false;
  CHECK(trap(g, query) == kEagain);
  Debugger stranger(f.d());
  stranger.caller.process_id = 901;
  stranger.targets.lead_ptraced = false;
  CHECK(trap(stranger, query) == kEperm);
  g.targets.lead_ptraced = true;
  // Address watch ops need a GPU of the process (after the runtime check).
  runtime_with_debugger(f, g);
  std::vector<uint8_t> watch = trap_args(ops::kKfdIocDbgTrapSetNodeAddressWatch);
  put(watch, 24, 0x9999, 4);
  CHECK(trap(g, watch) == kEnodev);
  std::vector<uint8_t> unwatch = trap_args(ops::kKfdIocDbgTrapClearNodeAddressWatch);
  CHECK(trap(g, unwatch) == kEnodev);   // gpu_id 0
  CHECK(g.targets.held == 0);
  std::vector<uint8_t> off = trap_args(ops::kKfdIocDbgTrapDisable);
  CHECK(trap(g, off) == 0 && trap(g, off) == kEinval);
}

void test_enable_disable() {
  Fixture f;
  Debugger g(f.d());
  // GWS held on GPU B (CWSR workaround): EBUSY; on GC 8: ENODEV.
  f.platform.gws = 2;
  CHECK(enable(g) == kEbusy && f.d().debugger() == 0);
  f.platform.gws = 0;
  {
    AmdCoreKfdDebugDevice device;
    Fixture old(5, {gpu_info(kGpuA, IpVersion{8, 0, 3}, false, device)});
    Debugger h(old.d());
    CHECK(enable(h) == kEnodev && !old.d().debug_trap_enabled());
  }
  // The runtime information is copied in at most the caller's room; the size returned is 16.
  g.memory.write(kUserBase, 0xEEEEEEEEEEEEEEEEull, 8);
  g.memory.write(kUserBase + 8, 0xEEEEEEEEEEEEEEEEull, 8);
  std::vector<uint8_t> a = trap_args(ops::kKfdIocDbgTrapEnable);
  put(a, 8, 0x30, 8);
  put(a, 16, kUserBase, 8);
  put(a, 24, 4, 4);
  put(a, 28, 7, 4);
  CHECK(trap(g, a) == 0 && get(a, 24, 4) == 16);
  CHECK(g.memory.read(kUserBase, 4) == 0 && g.memory.read(kUserBase + 4, 4) == 0xEEEEEEEE);
  CHECK(f.d().debug_trap_enabled() && f.d().debugger() == 900 && f.d().exception_enable_mask() == 0x30);
  CHECK(f.platform.sessions == 1 && f.platform.trap_flag_kfd);
  // Activation is deferred to the runtime: no trap enabled yet.
  CHECK(!f.platform.logged("tma " + Platform::id(kGpuA) + " 1"));
  CHECK(trap(g, a) == kEalready && get(a, 24, 4) == 16 && f.d().debugger() == 900);
  // DISABLE: the file and the session go, the statuses are cleaned, the runtime is left alone.
  f.d().raise(kfd_ec_mask(ec::kEcProcessRuntime), 0, 0, false);
  CHECK(f.d().process_exception_status() != 0);
  std::vector<uint8_t> off = trap_args(ops::kKfdIocDbgTrapDisable);
  CHECK(trap(g, off) == 0);
  CHECK(!f.d().debug_trap_enabled() && f.d().debugger() == 0 && f.platform.files_put == 1 && f.platform.sessions == 0);
  CHECK(f.d().process_exception_status() == 0 && f.platform.logged("drain " + Platform::id(kGpuB)) && !f.platform.trap_flag_kfd);

  // EFAULT on the runtime information: everything undone, the size still 16, no debugger left.
  put(a, 16, 0x10, 8);
  put(a, 24, 16, 4);
  CHECK(trap(g, a) == kEfault && get(a, 24, 4) == 16);
  CHECK(!f.d().debug_trap_enabled() && f.d().debugger() == 0 && f.platform.files_put == 2 && f.platform.sessions == 0);
  // A zero-size room copies nothing, whatever the pointer.
  put(a, 24, 0, 4);
  CHECK(trap(g, a) == 0 && get(a, 24, 4) == 16);
  CHECK(trap(g, off) == 0);

  // With the runtime enabled first, ENABLE activates at once.
  CHECK(runtime(f.d(), 1) == 0);
  f.platform.clear();
  CHECK(enable(g) == 0);
  CHECK(f.platform.logged("tma " + Platform::id(kGpuA) + " 1") && f.platform.logged("reserve " + Platform::id(kGpuC)));
  CHECK(!f.platform.logged("reserve " + Platform::id(kGpuA)) && f.platform.logged("mes " + Platform::id(kGpuB) + " sq"));
  CHECK(!f.platform.logged("enable " + Platform::id(kGpuC) + " restore 15"));   // the RLC restores the registers on GC 9.0.1
  CHECK(f.platform.logged("wa 0 1") == false);   // no queues
  f.platform.clear();
  CHECK(trap(g, off) == 0);
  CHECK(f.platform.logged("tma " + Platform::id(kGpuA) + " 0") && f.platform.logged("release " + Platform::id(kGpuC)));
  CHECK(f.platform.logged("launch " + Platform::id(kGpuA) + " 0"));   // the launch mode reset
  CHECK(f.d().runtime_info().runtime_state == rs::kDebugRuntimeStateEnabled);
}

void test_activation_failures() {
  // The debug VMID taken by another session: BUSY, and the GPUs before it undone.
  {
    Fixture f;
    Debugger g(f.d());
    CHECK(runtime(f.d(), 1) == 0);
    f.platform.fail_reserve_gpu = kGpuC;
    f.platform.clear();
    CHECK(enable(g) == 0);
    CHECK(f.d().runtime_info().runtime_state == rs::kDebugRuntimeStateEnabledBusy);
    CHECK(f.platform.logged("tma " + Platform::id(kGpuA) + " 0") && f.platform.logged("tma " + Platform::id(kGpuB) + " 0"));
    CHECK(!f.platform.logged("release " + Platform::id(kGpuC)));
    f.platform.reserve_error = -5;
    std::vector<uint8_t> off = trap_args(ops::kKfdIocDbgTrapDisable);
    CHECK(trap(g, off) == 0 && f.d().runtime_info().runtime_state == rs::kDebugRuntimeStateEnabled);   // reset for a re-attach
    CHECK(enable(g) == 0 && f.d().runtime_info().runtime_state == rs::kDebugRuntimeStateEnabledError);
  }
  // A refresh failure on GPU B: ERROR, GPU A undone, GPU B left as it is (the reference stops before it).
  {
    Fixture f;
    Debugger g(f.d());
    CHECK(runtime(f.d(), 1) == 0);
    f.platform.fail_mes_gpu = kGpuB;
    f.platform.clear();
    CHECK(enable(g) == 0 && f.d().runtime_info().runtime_state == rs::kDebugRuntimeStateEnabledError);
    CHECK(f.platform.count("tma " + Platform::id(kGpuA) + " 0") == 1 && f.platform.count("tma " + Platform::id(kGpuB) + " 0") == 0);
  }
  // The CWSR workaround refused by a queue with a user CU mask: BUSY, the workaround taken off every queue again.
  {
    Fixture f;
    Debugger g(f.d());
    CHECK(runtime(f.d(), 1) == 0);
    CHECK(f.d().queue_created(kGpuB, 1, 10, true) && f.d().queue_created(kGpuB, 2, 11, true) && f.d().queue_created(kGpuA, 3, 12, true));
    f.platform.cu_masked_queues = {1};
    f.platform.clear();
    CHECK(enable(g) == 0 && f.d().runtime_info().runtime_state == rs::kDebugRuntimeStateEnabledBusy);
    CHECK(f.platform.logged("wa 2 1") && f.platform.logged("wa 1 1") && f.platform.logged("wa 2 0") && f.platform.logged("wa 1 0"));
    CHECK(!f.platform.logged("wa 3 1") && !f.platform.logged("tma " + Platform::id(kGpuA) + " 1"));
  }
}

void test_runtime_with_debugger() {
  Fixture f;
  Debugger g(f.d());
  CHECK(enable(g, kfd_ec_mask(ec::kEcProcessRuntime)) == 0);
  f.platform.clear();
  runtime_with_debugger(f, g);
  CHECK(f.platform.logged("tma " + Platform::id(kGpuA) + " 1") && f.platform.notifies >= 1);
  CHECK((f.d().process_exception_status() & kfd_ec_mask(ec::kEcProcessRuntime)) != 0);
  // The debugger reads the runtime information through QUERY_EXCEPTION_INFO.
  std::vector<uint8_t> q = trap_args(ops::kKfdIocDbgTrapQueryExceptionInfo);
  put(q, 8, kUserBase + 0x100, 8);
  put(q, 16, 64, 4);
  put(q, 24, ec::kEcProcessRuntime, 4);
  put(q, 28, 1, 4);
  CHECK(trap(g, q) == 0 && get(q, 16, 4) == 16);
  CHECK(g.memory.read(kUserBase + 0x100, 8) == 0xDEB0 && g.memory.read(kUserBase + 0x108, 4) == rs::kDebugRuntimeStateEnabled);
  CHECK(f.d().process_exception_status() == 0);
  CHECK(trap(g, q) == kEnodata);

  // A signal ends the wait: EINTR, and the next call only waits again (no checks, no second notice).
  f.platform.interrupt_wait = true;
  const int notices = f.platform.notifies;
  CHECK(runtime(f.d(), 0) == kKfdEintr);
  CHECK(f.platform.notifies == notices + 1);
  CHECK(runtime(f.d(), 0) == kKfdEintr && f.platform.notifies == notices + 1);
  f.platform.interrupt_wait = false;
  std::atomic<int> result{1};
  f.platform.waits = 0;
  std::thread t([&] { result = runtime(f.d(), 0); });
  while (f.platform.waits.load() == 0) std::this_thread::yield();
  CHECK(send_runtime_event(g, kfd_ec_mask(ec::kEcProcessRuntime)) == 0);
  t.join();
  CHECK(result == 0 && f.d().runtime_info().runtime_state == rs::kDebugRuntimeStateDisabled);
  CHECK(f.platform.notifies == notices + 1);
}

void test_raise_and_interrupts() {
  Fixture f;
  Debugger g(f.d());
  CHECK(f.d().queue_created(kGpuA, 1, 0x10, true));
  CHECK(!f.d().raise(kfd_ec_mask(ec::kEcQueueWaveTrap), kGpuA, 0x10, false));   // no session: nothing recorded
  CHECK(*f.d().queue_exception_status(1) == 0);
  // Without a debugger, a queue exception of an enabled runtime goes to the context save area's error word and event.
  constexpr uint64_t kCsa = kUserBase + 0x1000;   // queue 1's save area in the platform model
  f.platform.target.write(kCsa + 0x18, kUserBase + 0x8000, 8);
  f.platform.target.write(kUserBase + 0x8000, 0x1, 8);
  f.platform.target.write(kCsa + 0x20, 0x4321, 4);
  CHECK(!f.d().raise_from_interrupt(kGpuA, 0x10, kfd_ec_mask(ec::kEcQueueWaveTrap), {}));   // runtime not enabled
  CHECK(runtime(f.d(), 1) == kEexist);
  f.d().queue_destroyed(kGpuA, 1);
  CHECK(runtime(f.d(), 1) == 0);
  CHECK(f.d().queue_created(kGpuA, 1, 0x10, true));
  CHECK(f.d().raise_from_interrupt(kGpuA, 0x10, kfd_ec_mask(ec::kEcQueueWaveTrap), {}));
  CHECK(f.platform.target.read(kUserBase + 0x8000, 8) == (0x1 | kfd_ec_mask(ec::kEcQueueWaveTrap)));
  CHECK(f.platform.events_set.size() == 1 && f.platform.events_set[0] == 0x4321);
  CHECK(!f.d().raise_from_interrupt(kGpuA, 0x11, kfd_ec_mask(ec::kEcQueueWaveTrap), {}));   // no queue on that doorbell
  CHECK(!f.d().raise_from_interrupt(0x9999, 0x10, kfd_ec_mask(ec::kEcQueueWaveTrap), {}));   // not a GPU of the process
  // A memory violation without a debugger evicts and signals the fault with the interrupt's data.
  const uint8_t data[32] = {1, 2, 3, 4};
  CHECK(f.d().raise_from_interrupt(kGpuB, 0xFFFFFFFF, kfd_ec_mask(ec::kEcDeviceMemoryViolation), ConstByteView(data)));
  CHECK(f.platform.vm_faults.size() == 1 && f.platform.vm_faults[0].size() == 32 && f.platform.vm_faults[0][2] == 3);
  CHECK(!f.d().raise_from_interrupt(kGpuB, 0, kfd_ec_mask(ec::kEcDeviceNew), {}));

  // With a session: queue codes by doorbell, EC_QUEUE_NEW by queue ID, device and process codes; subscription decides the wake-up.
  CHECK(enable(g, kfd_ec_mask(ec::kEcQueueWaveTrap) | kfd_ec_mask(ec::kEcDeviceMemoryViolation)) == 0);
  CHECK(f.d().queue_created(kGpuB, 2, 0x10, true));   // same doorbell on another GPU
  CHECK(*f.d().queue_exception_status(2) == kfd_ec_mask(ec::kEcQueueNew));
  CHECK(f.d().raise_from_interrupt(kGpuA, 0x10, kfd_ec_mask(ec::kEcQueueWaveTrap), {}) && f.platform.deferred_notifies == 1);
  CHECK(*f.d().queue_exception_status(1) == kfd_ec_mask(ec::kEcQueueWaveTrap) && *f.d().queue_exception_status(2) == kfd_ec_mask(ec::kEcQueueNew));
  CHECK(!f.d().raise(kfd_ec_mask(ec::kEcQueueWaveMathError), kGpuB, 0x10, false));   // recorded, not subscribed
  CHECK(*f.d().queue_exception_status(2) == (kfd_ec_mask(ec::kEcQueueNew) | kfd_ec_mask(ec::kEcQueueWaveMathError)));
  // A queue code with a device code goes to the device only.
  CHECK(f.d().raise(kfd_ec_mask(ec::kEcQueueWaveTrap) | kfd_ec_mask(ec::kEcDeviceRasError), kGpuA, 0x10, false));
  CHECK(*f.d().gpu_exception_status(kGpuA) == kfd_ec_mask(ec::kEcDeviceRasError));
  // The first fault's data is kept; a second one's is dropped; data over 32 bytes is never kept.
  const uint8_t first[32] = {9, 9, 9}, second[32] = {7};
  CHECK(f.d().raise(kfd_ec_mask(ec::kEcDeviceMemoryViolation), kGpuB, 0, false, ConstByteView(first)));
  CHECK(f.d().raise(kfd_ec_mask(ec::kEcDeviceMemoryViolation), kGpuB, 0, false, ConstByteView(second)));
  uint8_t big[40] = {};
  CHECK(f.d().raise(kfd_ec_mask(ec::kEcDeviceMemoryViolation), kGpuC, 0, false, ConstByteView(big)));
  // SEND_RUNTIME_EVENT with a memory violation passes the saved data on (ENODEV for an unknown GPU).
  CHECK(send_runtime_event(g, kfd_ec_mask(ec::kEcDeviceMemoryViolation), 0x9999) == kEnodev);
  CHECK(send_runtime_event(g, kfd_ec_mask(ec::kEcDeviceMemoryViolation), kGpuB) == 0);
  CHECK(f.platform.vm_faults.size() == 2 && f.platform.vm_faults[1].size() == 32 && f.platform.vm_faults[1][0] == 9);
  CHECK(send_runtime_event(g, kfd_ec_mask(ec::kEcDeviceMemoryViolation), kGpuC) == 0 && f.platform.vm_faults[2].empty());
  // Queue codes go to the queue's save area; an unknown queue is ignored.
  f.platform.target.write(kUserBase + 0x8000, 0, 8);
  CHECK(send_runtime_event(g, kfd_ec_mask(ec::kEcQueueWaveAbort), kGpuA, 1) == 0);
  CHECK(f.platform.target.read(kUserBase + 0x8000, 8) == kfd_ec_mask(ec::kEcQueueWaveAbort));
  CHECK(send_runtime_event(g, kfd_ec_mask(ec::kEcQueueWaveAbort), kGpuA, 77) == 0 && f.platform.events_set.size() == 2);
  // A save area out of reach reads 0s: the event 0 is set, nothing written.
  f.d().queue_destroyed(kGpuA, 1);
  CHECK(f.d().queue_created(kGpuA, 200, 0x20, true));   // save area at kUserBase + 0xC8000: outside the model's memory
  CHECK(send_runtime_event(g, kfd_ec_mask(ec::kEcQueueWaveAbort), kGpuA, 200) == 0 && f.platform.events_set.back() == 0);
  // SET_EXCEPTIONS_ENABLED wakes the debugger when something it now subscribes to is pending.
  const int before = f.platform.notifies;
  std::vector<uint8_t> en = trap_args(ops::kKfdIocDbgTrapSetExceptionsEnabled);
  put(en, 8, kfd_ec_mask(ec::kEcProcessDeviceRemove), 8);
  CHECK(trap(g, en) == 0 && f.platform.notifies == before && f.d().exception_enable_mask() == kfd_ec_mask(ec::kEcProcessDeviceRemove));
  put(en, 8, kfd_ec_mask(ec::kEcQueueWaveMathError), 8);
  CHECK(trap(g, en) == 0 && f.platform.notifies == before + 1);
  // Destroying a queue raises EC_DEVICE_QUEUE_DELETE on its GPU.
  f.d().queue_destroyed(kGpuB, 2);
  CHECK((*f.d().gpu_exception_status(kGpuB) & kfd_ec_mask(ec::kEcDeviceQueueDelete)) != 0 && !f.d().queue_exception_status(2).has_value());
}

void test_launch() {
  Fixture f;
  Debugger g(f.d());
  CHECK(enable(g) == 0);
  runtime_with_debugger(f, g);
  std::vector<uint8_t> o = trap_args(ops::kKfdIocDbgTrapSetWaveLaunchOverride);
  put(o, 8, 1, 4);
  put(o, 12, 0x3, 4);
  put(o, 16, 0x103, 4);
  CHECK(trap(g, o) == kEacces && get(o, 16, 4) == 0xFF && get(o, 12, 4) == 0x3);   // 0x100 not supported
  put(o, 16, 0x3, 4);
  f.platform.clear();
  CHECK(trap(g, o) == 0 && get(o, 12, 4) == 0x5A && get(o, 16, 4) == 0xFF);
  CHECK(f.platform.logged("override " + Platform::id(kGpuC)) && f.platform.logged("runlist " + Platform::id(kGpuC)));
  CHECK(f.platform.gfx_off_balance == 0);   // every GPU here restores the debug registers: GFXOFF back on after each write
  put(o, 8, 2, 4);
  CHECK(trap(g, o) == kEinval && get(o, 16, 4) == 0xFFFFFFFF);   // refused before any GPU narrowed it
  f.platform.fail_validate_gpu = kGpuB;
  put(o, 8, 0, 4);
  CHECK(trap(g, o) == kEinval);
  f.platform.fail_validate_gpu = 0;
  f.platform.fail_refresh_gpu = kGpuA;
  f.platform.clear();
  CHECK(trap(g, o) == -5 && !f.platform.logged("override " + Platform::id(kGpuB)));
  f.platform.fail_refresh_gpu = 0;
  // The MES gets the override and the launch mode together.
  std::vector<uint8_t> m = trap_args(ops::kKfdIocDbgTrapSetWaveLaunchMode);
  put(m, 8, 2, 4);
  CHECK(trap(g, m) == kEinval);
  put(m, 8, 0x103, 4);   // the reference's uint8_t: 0x103 is DEBUG
  f.platform.clear();
  CHECK(trap(g, m) == 0 && f.platform.logged("launch " + Platform::id(kGpuA) + " 3"));
  // GPU B: the override of the first call (0x2300 | 3) with the launch mode (3 << 16).
  CHECK(f.platform.shader_debugger.back().spi_debug_control == 0x32303u);
  put(m, 8, 1, 4);
  CHECK(trap(g, m) == 0);
}

void test_flags() {
  {
    Fixture f;
    Debugger g(f.d());
    CHECK(enable(g) == 0);
    runtime_with_debugger(f, g);
    std::vector<uint8_t> a = trap_args(ops::kKfdIocDbgTrapSetFlags);
    put(a, 8, 3, 4);
    CHECK(trap(g, a) == 0 && get(a, 8, 4) == 0 && f.d().debug_flags() == 3);
    CHECK(f.platform.shader_debugger.back().flags == 3);
    put(a, 8, 5, 4);
    CHECK(trap(g, a) == 0 && get(a, 8, 4) == 3 && f.d().debug_flags() == 5);
    // A refresh failure on GPU B puts the old flags back and refreshes the GPUs done before it.
    f.platform.fail_mes_gpu = kGpuB;
    f.platform.clear();
    put(a, 8, 1, 4);
    CHECK(trap(g, a) == -5 && f.d().debug_flags() == 5 && get(a, 8, 4) == 5);
    CHECK(f.platform.count("runlist " + Platform::id(kGpuA)) == 2 && !f.platform.logged("runlist " + Platform::id(kGpuC)));
    f.platform.fail_mes_gpu = 0;
  }
  {
    AmdCoreKfdDebugDevice d1, d2;
    KfdDebugGpuInfo b = gpu_info(kGpuB, IpVersion{11, 0, 4}, true, d2);
    b.capability = kfd::kHsaCapTrapDebugPreciseMemoryOperationsSupported;
    b.capability2 = 0;
    Fixture h(5, {gpu_info(kGpuA, IpVersion{9, 4, 2}, false, d1), b});
    Debugger g(h.d());
    CHECK(enable(g) == 0);
    runtime_with_debugger(h, g);
    std::vector<uint8_t> a = trap_args(ops::kKfdIocDbgTrapSetFlags);
    for (uint32_t refused : {4u, 2u, 7u}) {
      put(a, 8, refused, 4);
      CHECK(trap(g, a) == kEacces && get(a, 8, 4) == 0 && h.d().debug_flags() == 0);
    }
    put(a, 8, 1, 4);
    CHECK(trap(g, a) == 0 && h.d().debug_flags() == 1);
  }
}

namespace q = kfd::kfd_queue_snapshot_entry;
constexpr uint64_t kArray = kUserBase + 0x200;

std::vector<uint8_t> queue_op(uint32_t op, ArrayView<const uint32_t> ids, Debugger& g, uint64_t clear = 0, uint32_t grace = 7,
                              uint64_t address = kArray) {
  for (uint32_t i = 0; i < ids.size(); ++i) g.memory.write(kArray + 4 * i, ids[i], 4);
  std::vector<uint8_t> a = trap_args(op);
  if (op == ops::kKfdIocDbgTrapSuspendQueues) {
    put(a, 8, clear, 8);
    put(a, 16, address, 8);
    put(a, 24, ids.size(), 4);
    put(a, 28, grace, 4);
  } else {
    put(a, 8, address, 8);
    put(a, 16, ids.size(), 4);
  }
  return a;
}
uint32_t array_word(Debugger& g, uint32_t i) { return static_cast<uint32_t>(g.memory.read(kArray + 4 * i, 4)); }

int snapshot(Debugger& g, uint64_t clear, uint64_t buffer, uint32_t* count, uint32_t* entry_size) {
  std::vector<uint8_t> a = trap_args(ops::kKfdIocDbgTrapGetQueueSnapshot);
  put(a, 8, clear, 8);
  put(a, 16, buffer, 8);
  put(a, 24, *count, 4);
  put(a, 28, *entry_size, 4);
  const int r = trap(g, a);
  *count = static_cast<uint32_t>(get(a, 24, 4));
  *entry_size = static_cast<uint32_t>(get(a, 28, 4));
  return r;
}

// A session with the runtime enabled and queues: A 1, 2; B (MES) 3, 4 (SDMA); C 5. EC_QUEUE_NEW cleared through a snapshot.
struct Session {
  Fixture f;
  Debugger g{f.d()};
  Session() {
    CHECK(enable(g) == 0);
    runtime_with_debugger(f, g);
    CHECK(f.d().queue_created(kGpuA, 1, 0x10, true) && f.d().queue_created(kGpuA, 2, 0x11, true));
    CHECK(f.d().queue_created(kGpuB, 3, 0x12, true) && f.d().queue_created(kGpuB, 4, 0x13, false));
    CHECK(f.d().queue_created(kGpuC, 5, 0x14, true));
    uint32_t count = 8, size = 64;
    CHECK(snapshot(g, kfd_ec_mask(ec::kEcQueueNew), kUserBase + 0x4000, &count, &size) == 0 && count == 5);
    CHECK(*f.d().queue_exception_status(1) == 0);
    f.platform.clear();
  }
};

void test_suspend_resume() {
  Session s;
  Fixture& f = s.f;
  Debugger& g = s.g;
  CHECK(f.d().raise(kfd_ec_mask(ec::kEcQueueNew), kGpuA, 2, false));   // queue 2 is new again: busy
  CHECK(f.d().raise(kfd_ec_mask(ec::kEcQueueWaveTrap), kGpuB, 0x12, false));
  CHECK(f.d().raise(kfd_ec_mask(ec::kEcQueueWaveTrap), kGpuA, 0x10, false));
  const uint32_t ids[] = {1, 3, 5, 99, 2};
  std::vector<uint8_t> a = queue_op(ops::kKfdIocDbgTrapSuspendQueues, ArrayView<const uint32_t>(ids), g,
                                    kfd_ec_mask(ec::kEcQueueWaveTrap));
  CHECK(trap(g, a) == 3);
  CHECK(array_word(g, 0) == 1 && array_word(g, 1) == 3 && array_word(g, 2) == 5);
  CHECK(array_word(g, 3) == (99 | kfd::kKfdDbgQueueInvalidMask) && array_word(g, 4) == (2 | kfd::kKfdDbgQueueInvalidMask));
  CHECK(f.d().queue_suspended(1) && f.d().queue_suspended(3) && f.d().queue_suspended(5) && !f.d().queue_suspended(2));
  CHECK(f.platform.logged("execute " + Platform::id(kGpuA) + " 7") && f.platform.logged("hdp " + Platform::id(kGpuA)));
  CHECK(f.platform.logged("fence " + Platform::id(kGpuB)) && !f.platform.logged("execute " + Platform::id(kGpuB) + " 7"));
  CHECK(!f.platform.logged("suspend 2"));
  // The cleared exceptions: queue 1 (HWS, after the run list), queue 3 (MES), queue 2 (in the array, so cleared too).
  CHECK(*f.d().queue_exception_status(1) == 0 && *f.d().queue_exception_status(3) == 0);
  CHECK(*f.d().queue_exception_status(2) == kfd_ec_mask(ec::kEcQueueNew));
  // Every compute queue's wave state, GPU by GPU, newest first.
  CHECK((f.platform.wave_copies == std::vector<uint32_t>{2, 1, 3, 5}));
  // Again: already suspended counts as suspended.
  f.platform.clear();
  a = queue_op(ops::kKfdIocDbgTrapSuspendQueues, ArrayView<const uint32_t>(ids), g);
  CHECK(trap(g, a) == 3 && !f.platform.logged("suspend 1"));
  // A queue the scheduler fails to suspend: ERROR, and the GPU's walk stops.
  f.platform.fail_suspend_queues = {4};
  const uint32_t failing[] = {4, 3};
  a = queue_op(ops::kKfdIocDbgTrapSuspendQueues, ArrayView<const uint32_t>(failing), g);
  CHECK(trap(g, a) == 0);
  CHECK(array_word(g, 0) == (4 | kfd::kKfdDbgQueueInvalidMask | kfd::kKfdDbgQueueErrorMask));
  CHECK(array_word(g, 1) == (3 | kfd::kKfdDbgQueueInvalidMask));
  f.platform.fail_suspend_queues.clear();
  // A queue being destroyed: busy, left INVALID and not suspended.
  uint32_t count = 8, size = 64;
  CHECK(snapshot(g, kfd_ec_mask(ec::kEcQueueNew), kUserBase + 0x4000, &count, &size) == 0);
  f.platform.busy_queues = {2};
  const uint32_t two[] = {2};
  a = queue_op(ops::kKfdIocDbgTrapSuspendQueues, ArrayView<const uint32_t>(two), g);
  CHECK(trap(g, a) == 0 && array_word(g, 0) == (2 | kfd::kKfdDbgQueueInvalidMask) && !f.d().queue_suspended(2));
  f.platform.busy_queues.clear();
  // A run-list failure marks the GPU's queues ERROR and counts none of them.
  f.platform.fail_execute_gpu = kGpuA;
  a = queue_op(ops::kKfdIocDbgTrapSuspendQueues, ArrayView<const uint32_t>(two), g);
  CHECK(trap(g, a) == 0 && array_word(g, 0) == (2 | kfd::kKfdDbgQueueErrorMask) && f.d().queue_suspended(2));
  f.platform.fail_execute_gpu = 0;
  // Argument errors: too many IDs, a count without an array, an unreadable array; no array and no count is nothing to do.
  std::vector<uint8_t> big = queue_op(ops::kKfdIocDbgTrapSuspendQueues, {}, g);
  put(big, 24, 1025, 4);
  CHECK(trap(g, big) == kEinval);
  put(big, 16, 0, 8);
  put(big, 24, 1, 4);
  CHECK(trap(g, big) == kEinval);
  put(big, 24, 0, 4);
  CHECK(trap(g, big) == 0);
  put(big, 16, 0x10, 8);
  put(big, 24, 4, 4);
  CHECK(trap(g, big) == kEfault);

  // RESUME with an array: queue 1 (HWS: the run list executed with the default grace period) and 3 (MES); 99 unknown.
  f.platform.clear();
  const uint32_t back[] = {1, 3, 99};
  a = queue_op(ops::kKfdIocDbgTrapResumeQueues, ArrayView<const uint32_t>(back), g);
  CHECK(trap(g, a) == 2);
  CHECK(array_word(g, 0) == 1 && array_word(g, 1) == 3 && array_word(g, 2) == (99 | kfd::kKfdDbgQueueInvalidMask));
  CHECK(f.platform.logged("execute " + Platform::id(kGpuA) + " 4294967295") && f.platform.logged("wake " + Platform::id(kGpuB)));
  CHECK(!f.d().queue_suspended(1) && !f.d().queue_suspended(3) && f.d().queue_suspended(5));
  // A failed MES re-add: ERROR, and the walk stops.
  CHECK(trap(g, (a = queue_op(ops::kKfdIocDbgTrapSuspendQueues, ArrayView<const uint32_t>(back), g), a)) == 2);
  f.platform.fail_resume_queues = {3};
  const uint32_t three[] = {3};
  a = queue_op(ops::kKfdIocDbgTrapResumeQueues, ArrayView<const uint32_t>(three), g);
  CHECK(trap(g, a) == 0 && array_word(g, 0) == (3 | kfd::kKfdDbgQueueInvalidMask | kfd::kKfdDbgQueueErrorMask));
  f.platform.fail_resume_queues.clear();
  // A run-list failure on resume marks the GPU's listed queues ERROR.
  f.platform.fail_execute_gpu = kGpuA;
  const uint32_t one[] = {1};
  a = queue_op(ops::kKfdIocDbgTrapResumeQueues, ArrayView<const uint32_t>(one), g);
  CHECK(trap(g, a) == 0 && array_word(g, 0) == (1 | kfd::kKfdDbgQueueErrorMask));
  f.platform.fail_execute_gpu = 0;
  // Without an array every suspended queue resumes (5 and 4, whose MES removal had failed); the count is ignored.
  a = queue_op(ops::kKfdIocDbgTrapResumeQueues, {}, g, 0, 0, 0);
  put(a, 16, 2000, 4);
  CHECK(trap(g, a) >= 2 && !f.d().queue_suspended(5) && !f.d().queue_suspended(4) && !f.d().queue_suspended(2));
  std::vector<uint8_t> r = queue_op(ops::kKfdIocDbgTrapResumeQueues, {}, g);
  put(r, 16, 1025, 4);
  CHECK(trap(g, r) == kEinval);
  // Out of memory for the ID array.
  f.arena.fail_after(0);
  a = queue_op(ops::kKfdIocDbgTrapSuspendQueues, ArrayView<const uint32_t>(one), g);
  CHECK(trap(g, a) == kEnomem);
  f.arena.clear_failures();
  {
    Fixture h;
    h.arena.fail_after(0);
    CHECK(!h.d().queue_created(kGpuA, 9, 0x30, true) && !h.d().queue_exception_status(9).has_value());
    h.arena.clear_failures();
    CHECK(h.d().queue_created(kGpuA, 9, 0x30, true));
  }
  // DISABLE resumes everything still suspended.
  a = queue_op(ops::kKfdIocDbgTrapSuspendQueues, ArrayView<const uint32_t>(one), g);
  CHECK(trap(g, a) == 1 && f.d().queue_suspended(1));
  std::vector<uint8_t> off = trap_args(ops::kKfdIocDbgTrapDisable);
  CHECK(trap(g, off) == 0 && !f.d().queue_suspended(1));
}

int set_watch(Debugger& g, uint32_t gpu, uint32_t* id, uint64_t address = 0x7000, uint32_t mask = 0xFFF, uint32_t mode = 3) {
  std::vector<uint8_t> a = trap_args(ops::kKfdIocDbgTrapSetNodeAddressWatch);
  put(a, 8, address, 8);
  put(a, 16, mode, 4);
  put(a, 20, mask, 4);
  put(a, 24, gpu, 4);
  put(a, 28, 0x77, 4);
  const int r = trap(g, a);
  *id = static_cast<uint32_t>(get(a, 28, 4));
  return r;
}
int clear_watch(Debugger& g, uint32_t gpu, uint32_t id) {
  std::vector<uint8_t> a = trap_args(ops::kKfdIocDbgTrapClearNodeAddressWatch);
  put(a, 8, gpu, 4);
  put(a, 12, id, 4);
  return trap(g, a);
}

void test_watch() {
  Fixture f;
  Debugger g(f.d());
  CHECK(enable(g) == 0);
  runtime_with_debugger(f, g);
  uint32_t id = 0;
  f.platform.clear();
  CHECK(set_watch(g, kGpuA, &id) == 0 && id == 0);
  // HWS: the queues unmapped around the writes, one write per XCC (0 and 2).
  CHECK(f.platform.logged("lock " + Platform::id(kGpuA)) && f.platform.logged("unlock " + Platform::id(kGpuA)));
  CHECK(f.platform.watch_sets.size() == 2 && f.platform.watch_sets[0].second == 0 && f.platform.watch_sets[1].second == 2);
  CHECK(set_watch(g, kGpuA, &id) == 0 && id == 1 && set_watch(g, kGpuA, &id) == 0 && id == 2);
  CHECK(set_watch(g, kGpuA, &id) == 0 && id == 3);
  CHECK(set_watch(g, kGpuA, &id) == kEnomem && id == 0xFFFFFFFF);
  // A second process on the same GPU shares the four watch points.
  {
    Fixture other(78, {gpu_info(kGpuA, IpVersion{9, 4, 2}, false, f.device_a)});
    Debugger h(other.d());
    CHECK(enable(h) == 0);
    runtime_with_debugger(other, h);
    CHECK(set_watch(h, kGpuA, &id) == kEnomem);
    CHECK(clear_watch(g, kGpuA, 1) == 0);
    CHECK(set_watch(h, kGpuA, &id) == 0 && id == 1);
    CHECK(clear_watch(g, kGpuA, 1) == kEinval);   // not this process's any more
    // The queues cannot be unmapped: the watch point is given back.
    other.platform.fail_lock_gpu = kGpuA;
    CHECK(clear_watch(h, kGpuA, 1) == kEbusy);
    other.platform.fail_lock_gpu = 0;
    std::vector<uint8_t> off = trap_args(ops::kKfdIocDbgTrapDisable);
    CHECK(trap(h, off) == 0 && f.device_a.allocated() == 0xD);   // the session's end freed id 1
  }
  CHECK(clear_watch(g, kGpuA, 4) == kEinval && clear_watch(g, kGpuA, 1) == kEinval);
  f.platform.fail_lock_gpu = kGpuA;
  CHECK(set_watch(g, kGpuA, &id) == kEbusy && id == 1 && f.device_a.allocated() == 0xD);
  f.platform.fail_lock_gpu = 0;
  // A failed run-list update after the write: the watch point is freed, but the call reports success.
  f.platform.fail_map_gpu = kGpuA;
  CHECK(set_watch(g, kGpuA, &id) == 0 && id == 1 && f.device_a.allocated() == 0xD);
  f.platform.fail_map_gpu = 0;
  // MES: the watch register value goes to SET_SHADER_DEBUGGER.
  CHECK(set_watch(g, kGpuB, &id) == 0 && id == 0);
  CHECK(f.platform.shader_debugger.back().watch_points[0] == 0xAA00 && !f.platform.logged("lock " + Platform::id(kGpuB)));
  CHECK(*f.d().watch_points_owned(kGpuB) == 1 && *f.d().watch_points_owned(kGpuA) == 0xD);
  std::vector<uint8_t> off = trap_args(ops::kKfdIocDbgTrapDisable);
  CHECK(trap(g, off) == 0 && f.device_a.allocated() == 0 && f.device_b.allocated() == 0);
}

void test_queries() {
  Session s;
  Fixture& f = s.f;
  Debugger& g = s.g;
  std::vector<uint8_t> en = trap_args(ops::kKfdIocDbgTrapSetExceptionsEnabled);
  put(en, 8, kfd_ec_mask(ec::kEcQueueWaveTrap) | kfd_ec_mask(ec::kEcDeviceMemoryViolation) | kfd_ec_mask(ec::kEcProcessRuntime), 8);
  CHECK(trap(g, en) == 0);
  const uint8_t fault[32] = {0xAB, 0xCD, 0xEF};
  CHECK(f.d().raise(kfd_ec_mask(ec::kEcDeviceMemoryViolation), kGpuC, 0, false, ConstByteView(fault)));
  CHECK(f.d().raise(kfd_ec_mask(ec::kEcQueueWaveTrap), kGpuA, 0x10, false));
  CHECK(f.d().raise(kfd_ec_mask(ec::kEcQueueWaveTrap), kGpuB, 0x12, false));
  CHECK(!f.d().raise(kfd_ec_mask(ec::kEcQueueWaveAbort), kGpuC, 0x14, false));
  std::vector<uint8_t> a = trap_args(ops::kKfdIocDbgTrapQueryDebugEvent);
  auto query = [&](uint64_t clear, uint32_t* queue, uint32_t* gpu, uint64_t* status) {
    put(a, 8, clear, 8);
    const int r = trap(g, a);
    *status = get(a, 8, 8);
    *gpu = static_cast<uint32_t>(get(a, 16, 4));
    *queue = static_cast<uint32_t>(get(a, 20, 4));
    return r;
  };
  uint32_t queue = 0, gpu = 0;
  uint64_t status = 0;
  // Newest queue first (queue 3 is newer than 1), the subscribed bits decide, queue 5's abort is not subscribed.
  CHECK(query(0, &queue, &gpu, &status) == 0 && queue == 3 && gpu == kGpuB && status == kfd_ec_mask(ec::kEcQueueWaveTrap));
  CHECK(query(~0ull, &queue, &gpu, &status) == 0 && queue == 3);
  CHECK(query(~0ull, &queue, &gpu, &status) == 0 && queue == 1 && gpu == kGpuA);
  CHECK(query(0, &queue, &gpu, &status) == 0 && queue == 0 && gpu == kGpuC && status == kfd_ec_mask(ec::kEcDeviceMemoryViolation));
  // Exception info of the device: the fault data in at most the caller's room, the whole size returned.
  std::vector<uint8_t> x = trap_args(ops::kKfdIocDbgTrapQueryExceptionInfo);
  auto info = [&](uint32_t source, uint32_t code, bool clear, uint64_t ptr, uint32_t* size) {
    put(x, 8, ptr, 8);
    put(x, 16, *size, 4);
    put(x, 20, source, 4);
    put(x, 24, code, 4);
    put(x, 28, clear ? 1 : 0, 4);
    const int r = trap(g, x);
    *size = static_cast<uint32_t>(get(x, 16, 4));
    return r;
  };
  uint32_t size = 2;
  g.memory.write(kUserBase + 0x300, 0, 8);
  CHECK(info(kGpuC, ec::kEcDeviceMemoryViolation, false, kUserBase + 0x300, &size) == 0 && size == 32);
  CHECK(g.memory.read(kUserBase + 0x300, 4) == 0xCDAB);
  size = 64;
  CHECK(info(kGpuC, ec::kEcDeviceMemoryViolation, false, 0x10, &size) == kEfault && size == 64);
  CHECK(info(kGpuC, ec::kEcDeviceMemoryViolation, false, 0, &size) == kEinval);
  CHECK(info(kGpuC, ec::kEcDeviceMemoryViolation, true, kUserBase + 0x300, &size) == 0 && size == 32);
  CHECK(info(kGpuC, ec::kEcDeviceMemoryViolation, true, kUserBase + 0x300, &size) == kEnodata);
  CHECK(info(0x9999, ec::kEcDeviceMemoryViolation, true, kUserBase + 0x300, &size) == kEinval);
  CHECK(info(kGpuC, ec::kEcDeviceRasError, true, kUserBase + 0x300, &size) == kEnodata);
  // Queue exceptions: unknown queue EINVAL, the code not pending ENODATA, no data (size 0).
  CHECK(f.d().raise(kfd_ec_mask(ec::kEcQueueWaveTrap), kGpuA, 0x11, false));
  size = 8;
  CHECK(info(77, ec::kEcQueueWaveTrap, true, kUserBase + 0x300, &size) == kEinval);
  CHECK(info(2, ec::kEcQueueWaveAbort, true, kUserBase + 0x300, &size) == kEnodata && size == 8);
  CHECK(info(2, ec::kEcQueueWaveTrap, true, kUserBase + 0x300, &size) == 0 && size == 0 && *f.d().queue_exception_status(2) == 0);
  // Codes of no kind.
  for (uint32_t code : {0u, 7u, 40u, 50u, 0xFFFFFFFFu}) CHECK(info(2, code, true, kUserBase + 0x300, &size) == kEinval);
  // Queue 5's abort was recorded though not subscribed; with nothing subscribed pending: EAGAIN.
  CHECK(query(~0ull, &queue, &gpu, &status) == 0 && queue == 0 && gpu == 0 && status == kfd_ec_mask(ec::kEcProcessRuntime));
  CHECK(query(~0ull, &queue, &gpu, &status) == kEagain && queue == 0 && gpu == 0 && status == 0);
  CHECK(*f.d().queue_exception_status(5) == kfd_ec_mask(ec::kEcQueueWaveAbort));
}

void test_snapshots() {
  Session s;
  Fixture& f = s.f;
  Debugger& g = s.g;
  CHECK(f.d().raise(kfd_ec_mask(ec::kEcQueueWaveTrap), kGpuC, 0x14, false));
  uint32_t count = 7, size = 0;
  CHECK(snapshot(g, 0, kUserBase, &count, &size) == kEinval && count == 0 && size == 0);
  // Room for two of five, 32 bytes of each entry at a 48-byte stride.
  for (uint32_t i = 0; i < 0x100; ++i) g.memory.write(kUserBase + 0x400 + i, 0xEE, 1);
  count = 2;
  size = 48;
  CHECK(snapshot(g, kfd_ec_mask(ec::kEcQueueWaveTrap), kUserBase + 0x400, &count, &size) == 0 && count == 5 && size == 48);
  CHECK(g.memory.read(kUserBase + 0x400 + q::queue_id.offset, 4) == 5 && g.memory.read(kUserBase + 0x400, 8) == kfd_ec_mask(ec::kEcQueueWaveTrap));
  CHECK(g.memory.read(kUserBase + 0x400 + q::gpu_id.offset, 4) == kGpuC && g.memory.read(kUserBase + 0x400 + q::ring_base_address.offset, 8) == 0x50000);
  CHECK(g.memory.read(kUserBase + 0x400 + 48 + q::queue_id.offset, 4) == 4 && g.memory.read(kUserBase + 0x400 + 48 + q::gpu_id.offset, 4) == kGpuB);
  CHECK(g.memory.read(kUserBase + 0x400 + q::ctx_save_restore_address.offset, 8) == kUserBase + 0x5000 &&
        g.memory.read(kUserBase + 0x400 + 96, 4) == 0xEEEEEEEE);
  CHECK(*f.d().queue_exception_status(5) == 0);
  for (uint32_t i = 0; i < 0x100; ++i) g.memory.write(kUserBase + 0x400 + i, 0xEE, 1);
  count = 3;
  size = 32;
  CHECK(snapshot(g, 0, kUserBase + 0x400, &count, &size) == 0 && size == 32);
  CHECK(g.memory.read(kUserBase + 0x400 + 32 + q::ring_base_address.offset, 8) == 0x40000);   // queue 4 at a 32-byte stride
  CHECK(g.memory.read(kUserBase + 0x400 + 96, 4) == 0xEEEEEEEE);   // three entries of 32 bytes, nothing after them
  count = 5;
  size = 64;
  CHECK(snapshot(g, 0, 0x10, &count, &size) == kEfault && count == 0);
  count = 0;
  CHECK(snapshot(g, 0, 0, &count, &size) == 0 && count == 5);   // counting only
  // Device snapshot.
  std::vector<uint8_t> a = trap_args(ops::kKfdIocDbgTrapGetDeviceSnapshot);
  auto devices = [&](uint64_t clear, uint64_t buffer, uint32_t* n, uint32_t* entry) {
    put(a, 8, clear, 8);
    put(a, 16, buffer, 8);
    put(a, 24, *n, 4);
    put(a, 28, *entry, 4);
    const int r = trap(g, a);
    *n = static_cast<uint32_t>(get(a, 24, 4));
    *entry = static_cast<uint32_t>(get(a, 28, 4));
    return r;
  };
  namespace dv = kfd::kfd_dbg_device_info_entry;
  uint32_t n = 1, entry = 200;
  CHECK(devices(0, 0, &n, &entry) == kEinval && n == 1 && entry == 200);
  CHECK(f.d().raise(kfd_ec_mask(ec::kEcDeviceNew), kGpuA, 0, false));
  CHECK(devices(kfd_ec_mask(ec::kEcDeviceNew), kUserBase + 0x800, &n, &entry) == 0 && n == 3 && entry == 128);
  CHECK(g.memory.read(kUserBase + 0x800 + dv::gpu_id.offset, 4) == kGpuA && g.memory.read(kUserBase + 0x800, 8) == kfd_ec_mask(ec::kEcDeviceNew));
  CHECK(g.memory.read(kUserBase + 0x800 + dv::num_xcc.offset, 4) == 2 && g.memory.read(kUserBase + 0x800 + dv::gfx_target_version.offset, 4) == 90402);
  CHECK(g.memory.read(kUserBase + 0x800 + dv::lds_base.offset, 8) == 0x1000000000000ull && g.memory.read(kUserBase + 0x800 + dv::debug_prop.offset, 4) == 0x55);
  CHECK(*f.d().gpu_exception_status(kGpuA) == 0);
  n = 0;
  entry = 16;
  CHECK(devices(0, kUserBase + 0x800, &n, &entry) == 0 && n == 3 && entry == 16);
  n = 3;
  f.platform.fail_info_gpu = kGpuB;
  CHECK(devices(0, kUserBase + 0x800, &n, &entry) == kEinval && n == 3);
  f.platform.fail_info_gpu = 0;
  n = 3;
  entry = 128;
  CHECK(devices(0, kUserBase + 0xFFC0, &n, &entry) == kEfault);
}

// Random DBG_TRAP requests against a live session: no crash, sanitizer-clean, and the watch-point books agree with the device.
void test_bit_flips() {
  Session s;
  Fixture& f = s.f;
  Debugger& g = s.g;
  std::mt19937_64 rng(1234);
  for (int i = 0; i < 4000; ++i) {
    std::vector<uint8_t> a = trap_args(static_cast<uint32_t>(rng() % 16));
    for (size_t b = 8; b < a.size(); ++b) a[b] = static_cast<uint8_t>(rng());
    switch (rng() % 4) {
      case 0: put(a, 16, kUserBase + rng() % 0x10000, 8); break;   // a pointer field into the debugger's memory
      case 1: put(a, 8, kUserBase + rng() % 0x10000, 8); break;
      case 2: put(a, 24, rng() % 8, 4); put(a, 16, kUserBase + 0x100, 8); break;
      default: break;
    }
    const uint32_t op = static_cast<uint32_t>(get(a, 4, 4));
    if (op == ops::kKfdIocDbgTrapSendRuntimeEvent) put(a, 8, get(a, 8, 8) & ~kfd_ec_mask(ec::kEcProcessRuntime), 8);
    if (op == ops::kKfdIocDbgTrapSetNodeAddressWatch || op == ops::kKfdIocDbgTrapClearNodeAddressWatch) {
      const uint32_t gpus[] = {kGpuA, kGpuB, kGpuC, 0x4444};
      put(a, op == ops::kKfdIocDbgTrapSetNodeAddressWatch ? 24 : 8, gpus[rng() % 4], 4);
      if (op == ops::kKfdIocDbgTrapClearNodeAddressWatch) put(a, 12, rng() % 6, 4);
    }
    (void)trap(g, a);
    if (!f.d().debug_trap_enabled()) CHECK(enable(g) == 0);
    CHECK(f.d().watch_points_owned(kGpuA).value_or(99) == f.device_a.allocated());
    CHECK(f.d().watch_points_owned(kGpuB).value_or(99) == f.device_b.allocated());
  }
  CHECK(g.targets.held == 0 && g.files.open.load() == f.platform.files_put.load() + 1);
}

// Interrupts raising on two threads while the debugger queries, snapshots and suspends, and the queue manager adds and removes.
void test_threads() {
  Session s;
  Fixture& f = s.f;
  Debugger& g = s.g;
  std::vector<uint8_t> en = trap_args(ops::kKfdIocDbgTrapSetExceptionsEnabled);
  put(en, 8, ~0ull, 8);
  CHECK(trap(g, en) == 0);
  std::atomic<bool> stop{false};
  std::atomic<int> raised{0};
  std::vector<std::thread> threads;
  for (int t = 0; t < 2; ++t) {
    threads.emplace_back([&, t] {
      uint32_t n = 0;
      while (!stop) {
        const uint32_t gpus[] = {kGpuA, kGpuB, kGpuC};
        if (f.d().raise_from_interrupt(gpus[n % 3], 0x10 + n % 5, kfd_ec_mask(1 + n % 6), {})) ++raised;
        if (t == 1) (void)f.d().raise(kfd_ec_mask(ec::kEcDeviceRasError), gpus[n % 3], 0, true);
        ++n;
      }
    });
  }
  threads.emplace_back([&] {
    uint32_t id = 100;
    while (!stop) {
      if (f.d().queue_created(kGpuA, id, 0x40, true)) f.d().queue_destroyed(kGpuA, id);
      ++id;
    }
  });
  for (int i = 0; i < 2000; ++i) {
    std::vector<uint8_t> a = trap_args(ops::kKfdIocDbgTrapQueryDebugEvent);
    put(a, 8, ~0ull, 8);
    const int r = trap(g, a);
    CHECK(r == 0 || r == kEagain);
    uint32_t count = 8, size = 64;
    CHECK(snapshot(g, 0, kUserBase + 0x1000, &count, &size) == 0);
    if (i % 50 == 0) {
      const uint32_t ids[] = {1, 2, 3};
      std::vector<uint8_t> sus = queue_op(ops::kKfdIocDbgTrapSuspendQueues, ArrayView<const uint32_t>(ids), g, ~0ull);
      CHECK(trap(g, sus) >= 0);
      std::vector<uint8_t> res = queue_op(ops::kKfdIocDbgTrapResumeQueues, ArrayView<const uint32_t>(ids), g);
      CHECK(trap(g, res) >= 0);
    }
  }
  stop = true;
  for (auto& t : threads) t.join();
  CHECK(raised.load() > 0);
  std::vector<uint8_t> off = trap_args(ops::kKfdIocDbgTrapDisable);
  CHECK(trap(g, off) == 0 && f.d().process_exception_status() == 0 && *f.d().gpu_exception_status(kGpuB) == 0);
}

}  // namespace

int main() {
  test_rules();
  test_watch_device();
  test_runtime_enable_alone();
  test_trap_checks();
  test_enable_disable();
  test_activation_failures();
  test_runtime_with_debugger();
  test_raise_and_interrupts();
  test_launch();
  test_flags();
  test_suspend_resume();
  test_watch();
  test_queries();
  test_snapshots();
  test_bit_flips();
  test_threads();
  if (g_failed != 0) {
    printf("AmdCoreKfdDebugTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdCoreKfdDebugTest: all passed\n");
  return 0;
}
