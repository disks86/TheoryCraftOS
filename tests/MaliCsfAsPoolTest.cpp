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

// The AS pool (MaliCsfAsPool, docs/Hardware/Arm/MaliValhallCsf.md 9.2), the errata of section 16 that touch the MMU and power paths (GPU2019_3901
// as an exact register sequence with its SHADER_PWRTRANS timeout, the TITANHW_2922 and GPU2019_3901 product lists) and the power-family dispatch
// of MaliCsfPowerOps, against tests/FakeMaliCsfGpu.hpp. Several threads acquire and release ASes at once.
#include <stdint.h>
#include <stdio.h>
#include <atomic>
#include <memory>
#include <thread>
#include <vector>
#include "DmaArena.hpp"
#include "FakeDriverTime.hpp"
#include "FakeMaliCsfGpu.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallCsf/MaliCsfAsPool.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallCsf/MaliCsfPowerOps.hpp"

using namespace hardware;
using namespace hardware::mali_csf;
using namespace drivertest;

static std::atomic<int> g_failed{0};
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

FakeMaliCsfGpu::Config config(uint32_t gpu_id, uint32_t as_present) {
  FakeMaliCsfGpu::Config c;
  c.gpu_id = gpu_id;
  c.as_present = as_present;
  return c;
}

struct Rig {
  explicit Rig(uint32_t as_present = 0xF, uint32_t gpu_id = 0xA8670000)
      : gpu(config(gpu_id, as_present), &time), control(gpu.registers(), time, decode_gpu_id(gpu_id)),
        mmu(gpu.registers(), time, control, as_present, false), pool(mmu) {}
  FakeDriverTime time;
  FakeMaliCsfGpu gpu;
  MaliCsfGpuControl control;
  MaliCsfMmu mmu;
  MaliCsfAsPool pool;
  // AS_TRANSTAB of `as` as the GPU holds it.
  uint64_t transtab(uint32_t as) const { return gpu.read64(0x2400 + 0x40 * as); }
};

std::unique_ptr<MaliCsfVm> user_vm(DmaArena& arena) {
  auto vm = std::make_unique<MaliCsfVm>(arena, false);
  if (vm->initialize_user(48, 0, 0) != Status::Ok) return nullptr;
  return vm;
}

void test_pool_rules() {
  DmaArena arena;
  Rig rig(0xF);   // AS0 (MCU) and three user ASes
  MaliCsfVm mcu(arena, false);
  CHECK(mcu.initialize_mcu(48) == Status::Ok);
  uint32_t as = 99;
  CHECK(rig.pool.acquire(mcu, &as) == Status::InvalidArgument && as == 99);
  MaliCsfVm raw(arena, false);
  CHECK(rig.pool.acquire(raw, &as) == Status::InvalidArgument);
  auto a = user_vm(arena), b = user_vm(arena), c = user_vm(arena), d = user_vm(arena);
  CHECK(a && b && c && d);
  // The lowest free AS above 0, in order.
  CHECK(rig.pool.acquire(*a, &as) == Status::Ok && as == 1 && a->active_as() == 1 && rig.transtab(1) == a->root());
  CHECK(rig.pool.acquire(*b, &as) == Status::Ok && as == 2);
  CHECK(rig.pool.acquire(*c, &as) == Status::Ok && as == 3 && rig.pool.held() == 3);
  // The same VM again: its AS, no AS command.
  const size_t commands = rig.gpu.as_commands.size();
  CHECK(rig.pool.acquire(*a, &as) == Status::Ok && as == 1 && rig.pool.resident(*a) == 2 && rig.gpu.as_commands.size() == commands);
  // All resident: the fourth VM waits.
  CHECK(rig.pool.acquire(*d, &as) == Status::Busy && rig.pool.as_of(*d) == -1 && d->active_as() == -1);
  // Release b, then c: b is the least recently released idle VM, so d takes AS 2 (disable for b, enable for d).
  rig.pool.release(*b);
  rig.pool.release(*c);
  CHECK(rig.pool.resident(*b) == 0 && rig.pool.as_of(*b) == 2 && b->active_as() == 2);   // idle VMs keep their AS
  CHECK(rig.pool.acquire(*d, &as) == Status::Ok && as == 2 && b->active_as() == -1 && rig.pool.as_of(*b) == -1 && d->active_as() == 2);
  CHECK(rig.transtab(2) == d->root());
  // a is resident (twice): never taken. b comes back on c's AS (the only idle one).
  CHECK(rig.pool.acquire(*b, &as) == Status::Ok && as == 3 && c->active_as() == -1 && rig.pool.as_of(*c) == -1);
  // A release of a VM the pool does not hold changes nothing; release below zero neither.
  rig.pool.release(*c);
  CHECK(rig.pool.resident(*c) == 0);
  // remove() needs every group gone.
  CHECK(rig.pool.remove(*a) == Status::InvalidArgument);
  rig.pool.release(*a);
  rig.pool.release(*a);
  rig.pool.release(*a);   // (one too many: stays at 0)
  CHECK(rig.pool.resident(*a) == 0 && rig.pool.as_of(*a) == 1);
  CHECK(rig.pool.remove(*a) == Status::Ok && a->active_as() == -1 && rig.pool.as_of(*a) == -1 && rig.transtab(1) == 0);
  CHECK(rig.pool.remove(*a) == Status::Ok);   // (not held: nothing to do)
  // The next VM gets the lowest free AS again.
  CHECK(rig.pool.acquire(*c, &as) == Status::Ok && as == 1);
  // A fault disabled c's AS: acquire enables it again on the same AS.
  CHECK(rig.mmu.disable(1) == Status::Ok && c->active_as() == -1);
  CHECK(rig.pool.acquire(*c, &as) == Status::Ok && as == 1 && c->active_as() == 1 && rig.pool.resident(*c) == 2);
  // After a reset every assignment is forgotten.
  rig.mmu.forget_all();
  rig.pool.forget_all();
  CHECK(rig.pool.held() == 0 && rig.pool.as_of(*c) == -1 && rig.pool.as_of(*d) == -1);
  CHECK(rig.pool.acquire(*d, &as) == Status::Ok && as == 1);
  // Tear down: every VM inactive before it goes.
  rig.pool.release(*d);
  CHECK(rig.pool.remove(*d) == Status::Ok);
  for (uint32_t i = 1; i < 4; ++i)
    if (rig.mmu.active_vm(i)) (void)rig.mmu.disable(i);
}

void test_pool_sparse_present() {
  DmaArena arena;
  Rig rig(0x15);   // AS0, AS2, AS4
  auto a = user_vm(arena), b = user_vm(arena), c = user_vm(arena);
  uint32_t as = 0;
  CHECK(rig.pool.acquire(*a, &as) == Status::Ok && as == 2);
  CHECK(rig.pool.acquire(*b, &as) == Status::Ok && as == 4);
  CHECK(rig.pool.acquire(*c, &as) == Status::Busy);
  rig.pool.release(*a);
  rig.pool.release(*b);
  CHECK(rig.pool.acquire(*c, &as) == Status::Ok && as == 2);   // a was released first
  (void)rig.mmu.disable(2);
  (void)rig.mmu.disable(4);
}

void test_pool_stuck() {
  DmaArena arena;
  Rig rig(0x3);
  auto a = user_vm(arena);
  rig.gpu.as_stuck = true;
  uint32_t as = 0;
  CHECK(rig.pool.acquire(*a, &as) == Status::MmuStuck && rig.mmu.reset_requested() && rig.pool.held() == 0);
  rig.gpu.as_stuck = false;
  rig.mmu.forget_all();
  rig.mmu.clear_reset_request();
  CHECK(rig.pool.acquire(*a, &as) == Status::Ok && as == 1);
  (void)rig.mmu.disable(1);
}

void test_pool_threads() {
  DmaArena arena;
  Rig rig(0xFF);   // seven user ASes, eight threads with a VM each: at times one waits
  std::vector<std::unique_ptr<MaliCsfVm>> vms;
  for (int i = 0; i < 8; ++i) vms.push_back(user_vm(arena));
  std::atomic<int> errors{0}, busy{0}, ok{0};
  std::vector<std::thread> threads;
  for (int t = 0; t < 8; ++t) {
    threads.emplace_back([&, t] {
      for (int i = 0; i < 300; ++i) {
        uint32_t as = 0;
        const Status s = rig.pool.acquire(*vms[t], &as);
        if (s == Status::Busy) {
          ++busy;
          continue;
        }
        if (s != Status::Ok || as == 0 || as > 7 || rig.pool.as_of(*vms[t]) != static_cast<int32_t>(as)) ++errors;
        ++ok;
        rig.pool.release(*vms[t]);
      }
    });
  }
  for (std::thread& t : threads) t.join();
  CHECK(errors == 0 && ok > 0 && ok + busy == 8 * 300);
  CHECK(rig.pool.held() <= 7);
  // No two VMs share an AS.
  for (int i = 0; i < 8; ++i)
    for (int j = i + 1; j < 8; ++j) CHECK(rig.pool.as_of(*vms[i]) == -1 || rig.pool.as_of(*vms[i]) != rig.pool.as_of(*vms[j]));
  for (auto& vm : vms) CHECK(rig.pool.remove(*vm) == Status::Ok && vm->active_as() == -1);
}

void test_errata_lists() {
  // GPU_ID: [31:28] arch major, [27:24] minor, [23:20] rev, [19:16] product major, [15:12] version major, [11:4] minor, [3:0] status.
  auto id = [](uint32_t major, uint32_t minor, uint32_t prod, uint32_t rmaj, uint32_t rmin) {
    return decode_gpu_id(major << 28 | minor << 24 | prod << 16 | rmaj << 12 | rmin << 4);
  };
  // GPU2019_3901: TODX (10, 2), TGRX (10, 3), TVAX (10, 4), TTUX (11, 2), every revision.
  CHECK(erratum_gpu2019_3901(id(10, 8, 2, 0, 0)) && erratum_gpu2019_3901(id(10, 8, 3, 1, 5)) && erratum_gpu2019_3901(id(10, 12, 4, 0, 0)));
  CHECK(erratum_gpu2019_3901(id(11, 8, 2, 2, 0)) && !erratum_gpu2019_3901(id(10, 8, 7, 0, 0)) && !erratum_gpu2019_3901(id(12, 8, 2, 0, 0)));
  CHECK(!erratum_gpu2019_3901(id(11, 8, 3, 0, 0)) && !erratum_gpu2019_3901(id(13, 8, 0, 0, 0)));
  // TITANHW_2922: tTUx (11, 2) r0p1 and later, tTIx (12, 0) r0p0, tKRx (13, 0) r0p0.
  CHECK(!erratum_titanhw_2922(id(11, 8, 2, 0, 0)) && erratum_titanhw_2922(id(11, 8, 2, 0, 1)) && erratum_titanhw_2922(id(11, 8, 2, 1, 0)));
  CHECK(erratum_titanhw_2922(id(12, 8, 0, 0, 0)) && !erratum_titanhw_2922(id(12, 8, 0, 0, 1)) && !erratum_titanhw_2922(id(12, 8, 0, 1, 0)));
  CHECK(erratum_titanhw_2922(id(13, 8, 0, 0, 0)) && !erratum_titanhw_2922(id(13, 8, 0, 1, 0)) && !erratum_titanhw_2922(id(10, 8, 7, 0, 0)));
  CHECK(!erratum_titanhw_2922(id(14, 8, 0, 0, 0)) && !erratum_titanhw_2922(id(11, 8, 3, 0, 1)));
}

// The erratum's flush of a page-table update on an active AS: LOCK, GPU_CMD 0x3004, SHADER_PWRTRANS idle, FLUSH_PT, and no UNLOCK.
void test_gpu2019_3901_sequence() {
  DmaArena arena;
  const uint32_t ttux = 0xB8020000;   // 11.8, product 2
  CHECK(erratum_gpu2019_3901(decode_gpu_id(ttux)));
  Rig rig(0x3, ttux);
  rig.mmu.set_gpu2019_3901(true);
  CHECK(rig.mmu.gpu2019_3901());
  auto vm = user_vm(arena);
  uint32_t as = 0;
  CHECK(rig.pool.acquire(*vm, &as) == Status::Ok && as == 1);
  rig.gpu.flushes.clear();
  rig.gpu.as_commands.clear();
  rig.gpu.registers().clear_log();
  // SHADER_PWRTRANS (0x200, 64-bit) busy for a while: the MMU waits for it.
  rig.gpu.set64(0x200, 0x5);
  rig.time.at(300, [&] { rig.gpu.set64(0x200, 0); });
  const uint64_t before = rig.time.now_us();
  CHECK(vm->map(0x10'0000, 0x8000'0000, 0x1000, 0) == Status::Ok);
  CHECK(rig.time.now_us() - before >= 300);
  CHECK(rig.gpu.flushes.size() == 1 && rig.gpu.flushes[0] == 0x3004);
  std::vector<uint32_t> cmds;
  for (const auto& c : rig.gpu.as_commands) cmds.push_back(c.command);
  CHECK(cmds.size() == 2 && cmds[0] == kAsLock && cmds[1] == kAsFlushPt);
  CHECK(rig.mmu.shader_trans_timeouts() == 0 && !rig.mmu.reset_requested());
  // SHADER_PWRTRANS never idle: 50 ms, counted, the flush goes on.
  rig.gpu.as_commands.clear();
  rig.gpu.flushes.clear();
  rig.gpu.set64(0x200, 1);
  const uint64_t start = rig.time.now_us();
  CHECK(vm->map(0x20'0000, 0x8000'1000, 0x1000, 0) == Status::Ok);
  CHECK(rig.time.now_us() - start >= kShaderTransTimeoutUs && rig.time.now_us() - start < kShaderTransTimeoutUs + 2000);
  CHECK(rig.mmu.shader_trans_timeouts() == 1 && rig.gpu.as_commands.size() == 2 && rig.gpu.as_commands[1].command == kAsFlushPt);
  // Without the erratum: flush 0x3304 and UNLOCK.
  rig.gpu.set64(0x200, 0);
  rig.mmu.set_gpu2019_3901(false);
  rig.gpu.as_commands.clear();
  rig.gpu.flushes.clear();
  CHECK(vm->map(0x30'0000, 0x8000'2000, 0x1000, 0) == Status::Ok);
  CHECK(rig.gpu.flushes.size() == 1 && rig.gpu.flushes[0] == 0x3304 && rig.gpu.as_commands.size() == 2 && rig.gpu.as_commands[1].command == kAsUnlock);
  // A stuck FLUSH_PT requests a reset.
  rig.mmu.set_gpu2019_3901(true);
  rig.gpu.as_stuck = true;
  CHECK(vm->map(0x40'0000, 0x8000'3000, 0x1000, 0) == Status::MmuStuck && rig.mmu.reset_requested());
  rig.gpu.as_stuck = false;
  rig.mmu.forget_all();
  rig.pool.forget_all();
}

void test_power_ops() {
  // v10..v13: GPU_CONTROL; the TITANHW_2922 flag from the ID.
  {
    FakeDriverTime time;
    const uint32_t ttux_r0p1 = 0xB8020010;
    FakeMaliCsfGpu gpu(config(ttux_r0p1, 0x3), &time);
    MaliCsfGpuControl control(gpu.registers(), time, decode_gpu_id(ttux_r0p1));
    MaliCsfPowerOps ops(decode_gpu_id(ttux_r0p1), control, nullptr, L2Config{});
    CHECK(ops.family() == PowerFamily::GpuControl && ops.mcu_disable_after_l2_off());
    CHECK(ops.soft_reset() == Status::Ok && gpu.soft_resets == 1);
    CHECK(ops.l2_power_on() == Status::Ok && (gpu.read64(FakeMaliCsfGpu::kL2Ready) & 1) == 1);
    CHECK(ops.l2_power_off() == Status::Ok && (gpu.read64(FakeMaliCsfGpu::kL2Ready) & 1) == 0);
    gpu.reset_never = true;
    CHECK(ops.soft_reset() != Status::Ok);
  }
  {
    FakeDriverTime time;
    FakeMaliCsfGpu gpu(config(0xA8670000, 0xFF), &time);
    MaliCsfGpuControl control(gpu.registers(), time, decode_gpu_id(0xA8670000));
    MaliCsfPowerOps ops(decode_gpu_id(0xA8670000), control, nullptr, L2Config{});
    CHECK(!ops.mcu_disable_after_l2_off());
  }
  // v14 without its PWR block: Unsupported (never a silent success).
  {
    FakeDriverTime time;
    const uint32_t v14 = 0xE8000000;
    FakeMaliCsfGpu gpu(config(v14, 0x3), &time);
    MaliCsfGpuControl control(gpu.registers(), time, decode_gpu_id(v14));
    MaliCsfPowerOps ops(decode_gpu_id(v14), control, nullptr, L2Config{});
    CHECK(ops.family() == PowerFamily::PwrControl && ops.soft_reset() == Status::Unsupported && ops.l2_power_on() == Status::Unsupported &&
          ops.l2_power_off() == Status::Unsupported);
  }
}

}  // namespace

int main() {
  test_pool_rules();
  test_pool_sparse_present();
  test_pool_stuck();
  test_pool_threads();
  test_errata_lists();
  test_gpu2019_3901_sequence();
  test_power_ops();
  if (g_failed) {
    printf("MaliCsfAsPoolTest: %d failures\n", g_failed.load());
    return 1;
  }
  printf("MaliCsfAsPoolTest: all passed\n");
  return 0;
}
