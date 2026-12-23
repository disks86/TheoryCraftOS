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

// Host test of the Adreno CP driving code (AdrenoCsCp) against docs/Hardware/Qualcomm/AdrenoCommandStream.md 6, 7 and 8.3, on a CP device model
// (FakeAdrenoCsCp.hpp) that consumes the ring when WPTR is written: the bring-up of A3xx, A5xx (CP_WHERE_AM_I) and A6xx (APRIV shadow) register by
// register and packet by packet, every failure (CP not started, busy, zap results, missing pieces), the GMU AHB fence retry and timeout, the deferred
// doorbell, and the fence clamp of step 3.
#include <stdio.h>
#include <vector>
#include "DmaArena.hpp"
#include "FakeAdrenoCsCp.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoCommandStream/AdrenoCsCp.hpp"
#include "FakeDriverTime.hpp"

using namespace hardware;
using namespace hardware::adreno_cs;
using drivertest::DmaArena;
using drivertest::FakeDriverTime;
using drivertest::RegisterModel;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

struct ScriptedReader final : IRptrReader {
  uint32_t value = 0;
  uint32_t read_rptr() override { return value; }
};

struct Idle final : ICpIdleTest {
  bool value = true;
  uint32_t calls = 0;
  bool idle() override {
    ++calls;
    return value;
  }
};

// Ring and memptrs in device memory, with GPU address = bus address so the fake CP can reach them.
struct Buffers {
  driver::DmaBuffer ring_memory, memptrs_memory;
  Ring ring;
  Memptrs memptrs;
  bool make(DmaArena& arena, uint32_t ring_bytes = 4096) {
    if (!ring_memory.allocate(arena, ring_bytes) || !memptrs_memory.allocate(arena, 4096)) return false;
    return ring.attach(ring_memory.view().first(ring_bytes), ring_memory.bus()) &&
           memptrs.attach(memptrs_memory.view().first(kMemptrsBytes), memptrs_memory.bus());
  }
};

void test_a6xx(DmaArena& arena) {
  Buffers b;
  CHECK(b.make(arena));
  RegisterModel regs("cp", 0x10000);
  FakeDriverTime time;
  drivertest::FakeAdrenoCsCp cp(regs, Generation::A6xx, b.ring, &b.memptrs, true);
  Idle idle;
  WptrDoorbell doorbell(regs, Generation::A6xx, time);
  ShadowRptrReader rptr(b.memptrs);
  CpBringUp p;
  p.generation = Generation::A6xx;
  p.has_apriv = true;
  const uint32_t table[2] = {0x11, 0x22};
  p.protect_table = ArrayView<const uint32_t>(table, 2);
  p.ring = &b.ring;
  p.memptrs = &b.memptrs;
  p.pm4_or_sqe_address = 0x1'0000'0000ull;
  p.rptr = rptr_policy(Generation::A6xx, true, true);
  p.zap = ZapResult::Loaded;
  b.memptrs.set_fence(1234);
  p.last_fence_issued = 1000;   // memptrs.fence newer than the last issued: clamped
  p.last_fence_completed = 990;
  CHECK(bring_up_cp(regs, arena, p, doorbell, rptr, idle, time) == BringUpError::None);
  CHECK(b.memptrs.fence() == 1000 && b.memptrs.bv_fence() == 990);
  const CpRegisters& r = cp_registers(Generation::A6xx);
  const uint64_t ring_address = b.ring.gpu_address();
  CHECK(regs.wrote_in_order({{0x84f * 4, 0xb},
                             {0x850 * 4, 0x11},
                             {0x86f * 4, 0x22},
                             {0x844 * 4, 0x6e},
                             {0x830 * 4, 0},
                             {0x831 * 4, 1},
                             {r.rb_base * 4ull, static_cast<uint32_t>(ring_address)},
                             {r.rb_base * 4ull + 4, static_cast<uint32_t>(ring_address >> 32)},
                             {r.rb_cntl * 4ull, 0x00000009u | (2u << 8)},   // 4 KiB ring: BUFSZ 9, BLKSZ 2, no NO_UPDATE (hardware shadow)
                             {r.rb_rptr_addr * 4ull, static_cast<uint32_t>(b.memptrs.address_of(0))},
                             {0x808 * 4, 1}}));
  CHECK(cp.packets.size() == 2 && cp.packets[0].opcode == op::kCpMeInit && cp.packets[0].payload.size() == 8 && cp.packets[1].opcode == op::kCpSetSecureMode &&
        cp.packets[1].payload == std::vector<uint32_t>{0});
  CHECK(regs.writes_to(r.rb_wptr * 4ull).size() == 2);
  CHECK(regs.violations().empty());
}

void test_a3xx(DmaArena& arena) {
  Buffers b;
  CHECK(b.make(arena));
  // GPU addresses of A3xx are 32 bits: reattach at a low address the fake maps back to the buffer.
  CHECK(b.ring.attach(b.ring_memory.view().first(4096), 0x10000));
  RegisterModel regs("cp", 0x10000);
  FakeDriverTime time;
  drivertest::FakeAdrenoCsCp cp(regs, Generation::A3xx, b.ring, nullptr, false);
  Idle idle;
  WptrDoorbell doorbell(regs, Generation::A3xx, time);
  MmioRptrReader rptr(regs, cp_registers(Generation::A3xx).rb_rptr);
  std::vector<uint8_t> pm4_raw = {0, 0, 0, 0, 1, 0, 0, 0}, pfp_raw = {0, 0, 0, 0, 2, 0, 0, 0};
  FirmwareImage pm4, pfp;
  CHECK(pm4.parse(ConstByteView(pm4_raw.data(), 8)) && pfp.parse(ConstByteView(pfp_raw.data(), 8)));
  CpBringUp p;
  p.generation = Generation::A3xx;
  const uint32_t table[1] = {0x63000040};
  p.protect_table = ArrayView<const uint32_t>(table, 1);
  p.ring = &b.ring;
  p.memptrs = &b.memptrs;
  p.pm4 = &pm4;
  p.pfp = &pfp;
  p.queue_thresholds = kQueueThresholdsA3xx;
  p.rptr = rptr_policy(Generation::A3xx, false, false);
  CHECK(bring_up_cp(regs, arena, p, doorbell, rptr, idle, time) == BringUpError::None);
  const CpRegisters& r = cp_registers(Generation::A3xx);
  CHECK(regs.wrote_in_order({{0x1f6 * 4, kMeCntlHalt},
                             {0x45e * 4, 7},
                             {0x460 * 4, 0x63000040},
                             {0x1fc * 4, 0x0a000000},
                             {0x1fa * 4, 1},
                             {0x1ca * 4, 2},
                             {0x1d5 * 4, 0x000E0602},
                             {r.rb_base * 4ull, 0x10000},
                             {r.rb_cntl * 4ull, 0x08000209},
                             {0x1f6 * 4, 0}}));
  CHECK(regs.writes_to(r.rb_rptr_addr * 4ull).empty());
  CHECK(cp.packets.size() == 1 && cp.packets[0].opcode == op::kCpMeInit && cp.packets[0].payload.size() == 17);
  // A ring above 4 GiB cannot be programmed on A3xx.
  CHECK(b.ring.attach(b.ring_memory.view().first(4096), 0x1'0000'0000ull));
  CHECK(bring_up_cp(regs, arena, p, doorbell, rptr, idle, time) == BringUpError::Ring);
  // A2xx without images.
  CpBringUp a2 = p;
  a2.generation = Generation::A2xx;
  a2.pm4 = nullptr;
  CHECK(b.ring.attach(b.ring_memory.view().first(4096), 0x10000));
  CHECK(bring_up_cp(regs, arena, a2, doorbell, rptr, idle, time) == BringUpError::Firmware);
}

void test_a5xx_where_am_i(DmaArena& arena) {
  Buffers b;
  CHECK(b.make(arena));
  RegisterModel regs("cp", 0x40000);   // RBBM_SECVID_TRUST_CNTL at 0xf400
  FakeDriverTime time;
  drivertest::FakeAdrenoCsCp cp(regs, Generation::A5xx, b.ring, &b.memptrs, false);
  Idle idle;
  WptrDoorbell doorbell(regs, Generation::A5xx, time);
  MmioRptrReader rptr(regs, cp_registers(Generation::A5xx).rb_rptr);   // the GPU is powered during bring-up
  CpBringUp p;
  p.generation = Generation::A5xx;
  p.ring = &b.ring;
  p.memptrs = &b.memptrs;
  p.pm4_or_sqe_address = 0x2000;
  p.pfp_address = 0x3000;
  p.rptr = rptr_policy(Generation::A5xx, false, true);
  p.me_init.chip_id = 0x05030000;
  p.zap = ZapResult::NoNode;
  p.secvid_trust_cntl = 0xf400;
  CHECK(bring_up_cp(regs, arena, p, doorbell, rptr, idle, time) == BringUpError::None);
  const CpRegisters& r = cp_registers(Generation::A5xx);
  CHECK(regs.wrote_in_order({{0x835 * 4, 0x3000}, {0x838 * 4, 0x2000}, {r.rb_cntl * 4ull, 0x08000209}, {r.rb_rptr_addr * 4ull, static_cast<uint32_t>(b.memptrs.address_of(0))},
                             {0x832 * 4, 0}, {0xf400 * 4, 0}}));
  // CP_WHERE_AM_I goes last, right before the WPTR write (6).
  CHECK(cp.packets.size() == 2 && cp.packets[0].opcode == op::kCpMeInit && cp.packets[0].payload[5] == 0x0b && cp.packets[1].opcode == op::kCpWhereAmI);
  // Other zap outcomes.
  p.zap = ZapResult::PasUnavailable;
  CHECK(bring_up_cp(regs, arena, p, doorbell, rptr, idle, time) == BringUpError::ZapRetry);
  p.zap = ZapResult::Failed;
  CHECK(bring_up_cp(regs, arena, p, doorbell, rptr, idle, time) == BringUpError::ZapFailed);
  p.zap = ZapResult::NoNode;
  p.secvid_trust_cntl = kNoRegister;
  CHECK(bring_up_cp(regs, arena, p, doorbell, rptr, idle, time) == BringUpError::ZapFailed);
  CHECK(secure_exit(Generation::A4xx, ZapResult::Failed) == SecureExit::NotNeeded && secure_exit(Generation::A8xx, ZapResult::Loaded) == SecureExit::SetSecureMode0);
}

// Steps 6 and 10 (A7xx with four rings): the family's preemption setup runs between the ring registers and the CP start, and after the secure-mode
// exit the preemption-start stream goes out: CP_SET_PROTECTED_MODE 0, CP_SET_PSEUDO_REG, CP_SET_AMBLE, CP_CONTEXT_SWITCH_YIELD.
struct RecordingPreemption final : IPreemptionSetup {
  RegisterModel* regs = nullptr;
  bool result = true;
  uint32_t calls = 0;
  uint64_t writes_before = 0;
  bool program() override {
    ++calls;
    writes_before = regs->writes().size();
    return result;
  }
};

void test_a7xx_preemption(DmaArena& arena) {
  Buffers b;
  CHECK(b.make(arena));
  RegisterModel regs("cp", 0x10000);
  FakeDriverTime time;
  drivertest::FakeAdrenoCsCp cp(regs, Generation::A7xx, b.ring, &b.memptrs, true);
  Idle idle;
  WptrDoorbell doorbell(regs, Generation::A7xx, time);
  ShadowRptrReader rptr(b.memptrs);
  RecordingPreemption preemption;
  preemption.regs = &regs;
  CpBringUp p;
  p.generation = Generation::A7xx;
  p.has_apriv = true;
  p.ring = &b.ring;
  p.memptrs = &b.memptrs;
  p.pm4_or_sqe_address = 0x1'0000'0000ull;
  p.rptr = rptr_policy(Generation::A7xx, true, true);
  p.me_init.chip_id = 0x07030001;
  p.zap = ZapResult::Loaded;
  p.preemption = &preemption;
  p.start_preemption = true;
  p.preempt_start.generation = Generation::A7xx;
  p.preempt_start.preempt_record = 0x1'2000'0000ull;
  p.preempt_start.kernel_postamble = 0x1'3000'0000ull;
  CHECK(bring_up_cp(regs, arena, p, doorbell, rptr, idle, time) == BringUpError::None);
  CHECK(preemption.calls == 1);
  // Setup ran after the ring registers and before the SQE start.
  const auto writes = regs.writes();
  const CpRegisters& r = cp_registers(Generation::A7xx);
  bool start_after = false, ring_before = false;
  for (uint64_t i = 0; i < writes.size(); ++i) {
    if (writes[i].offset == r.sqe_cntl * 4ull && i >= preemption.writes_before) start_after = true;
    if (writes[i].offset == r.rb_cntl * 4ull && i < preemption.writes_before) ring_before = true;
  }
  CHECK(start_after && ring_before);
  // ME_INIT (with its thread-control prefix), SET_SECURE_MODE 0, then the preemption start.
  std::vector<uint8_t> opcodes;
  for (const auto& packet : cp.packets) opcodes.push_back(packet.opcode);
  const std::vector<uint8_t> tail = {op::kCpSetSecureMode, op::kCpSetProtectedMode, op::kCpSetPseudoReg, op::kCpSetAmble, op::kCpContextSwitchYield};
  CHECK(opcodes.size() >= tail.size() && std::vector<uint8_t>(opcodes.end() - tail.size(), opcodes.end()) == tail);
  const auto& pseudo = cp.packets[cp.packets.size() - 3].payload;
  CHECK(pseudo.size() == 12 && pseudo[3] == 1 && pseudo[4] == 0x2000'0000u && pseudo[5] == 1);
  const auto& amble = cp.packets[cp.packets.size() - 2].payload;
  CHECK(amble == std::vector<uint32_t>({0x3000'0000u, 1, 11u | (3u << 20)}));
  CHECK(cp.packets.back().payload == std::vector<uint32_t>({0, 0, 1, 0}));
  CHECK(cp.packets[cp.packets.size() - 4].payload == std::vector<uint32_t>{0});
  // Failures: the setup, and a preemption start without the postamble on A7xx.
  preemption.result = false;
  CHECK(bring_up_cp(regs, arena, p, doorbell, rptr, idle, time) == BringUpError::Preemption);
  preemption.result = true;
  p.preempt_start.kernel_postamble = 0;
  CHECK(bring_up_cp(regs, arena, p, doorbell, rptr, idle, time) == BringUpError::Preemption);
  p.preempt_start.kernel_postamble = 0x1'3000'0000ull;
  p.preempt_start.generation = Generation::A6xx;
  CHECK(bring_up_cp(regs, arena, p, doorbell, rptr, idle, time) == BringUpError::Preemption);
  CHECK(regs.violations().empty());
}

void test_failures(DmaArena& arena) {
  Buffers b;
  CHECK(b.make(arena));
  RegisterModel regs("cp", 0x10000);
  FakeDriverTime time;
  drivertest::FakeAdrenoCsCp cp(regs, Generation::A6xx, b.ring, &b.memptrs, true);
  Idle idle;
  WptrDoorbell doorbell(regs, Generation::A6xx, time);
  ShadowRptrReader rptr(b.memptrs);
  CpBringUp p;
  p.generation = Generation::A6xx;
  p.has_apriv = true;
  p.ring = &b.ring;
  p.memptrs = &b.memptrs;
  p.pm4_or_sqe_address = 0x1000;
  p.rptr = rptr_policy(Generation::A6xx, true, false);
  p.zap = ZapResult::Loaded;
  // The firmware does not run: RPTR never moves.
  cp.broken = true;
  uint64_t start = time.now_us();
  CHECK(bring_up_cp(regs, arena, p, doorbell, rptr, idle, time) == BringUpError::NotIdle && time.now_us() - start >= kIdleTimeoutUs);
  // The failed bring-up halted the SQE again (CP_SQE_CNTL = 3).
  CHECK(!cp.started() && regs.peek(reg_byte(cp_registers(Generation::A6xx).sqe_cntl)) == kSqeCntlHalt);
  cp.broken = false;
  // Drained but busy.
  idle.value = false;
  start = time.now_us();
  CHECK(bring_up_cp(regs, arena, p, doorbell, rptr, idle, time) == BringUpError::NotIdle && time.now_us() - start >= kIdleTimeoutUs);
  CHECK(!cp.started());
  idle.value = true;
  // Missing pieces.
  CpBringUp no_ring = p;
  no_ring.ring = nullptr;
  CHECK(bring_up_cp(regs, arena, no_ring, doorbell, rptr, idle, time) == BringUpError::Ring);
  CpBringUp no_firmware = p;
  no_firmware.pm4_or_sqe_address = 0;
  CHECK(bring_up_cp(regs, arena, no_firmware, doorbell, rptr, idle, time) == BringUpError::Firmware);
  CpBringUp a8 = p;
  a8.generation = Generation::A8xx;
  CHECK(bring_up_cp(regs, arena, a8, doorbell, rptr, idle, time) == BringUpError::Protect);
  std::vector<uint32_t> big(40, 1);
  CpBringUp too_many = p;
  too_many.protect_table = ArrayView<const uint32_t>(big.data(), big.size());
  CHECK(bring_up_cp(regs, arena, too_many, doorbell, rptr, idle, time) == BringUpError::Protect);
  // Out of memory at every allocation: an error, never a crash or a leak.
  const uint64_t heap = arena.live_heap_allocations();
  bool done = false;
  for (uint32_t n = 0; n < 8 && !done; ++n) {
    arena.fail_after(n);
    const BringUpError e = bring_up_cp(regs, arena, p, doorbell, rptr, idle, time);
    arena.fail_after(UINT32_MAX);
    done = e == BringUpError::None;
    CHECK(done || e == BringUpError::OutOfMemory);
    CHECK(arena.live_heap_allocations() == heap);
  }
  CHECK(done);
  // halt_cp per generation.
  {
    RegisterModel h("halt", 0x10000);
    CHECK(halt_cp(h, Generation::A3xx) && h.peek(reg_byte(0x1f6)) == kMeCntlHalt);
    CHECK(halt_cp(h, Generation::A4xx) && h.peek(reg_byte(0x22d)) == kMeCntlHalt);
    CHECK(halt_cp(h, Generation::A8xx) && h.peek(reg_byte(0x815)) == 3);
    CHECK(!halt_cp(h, Generation::A5xx) && h.peek(reg_byte(0x832)) == 0);
  }
  // wait_idle on its own.
  ScriptedReader scripted;
  scripted.value = 3;
  CHECK(wait_idle(scripted, 4, idle, time) == IdleStatus::RingNotDrained);
  CHECK(wait_idle(scripted, 3, idle, time) == IdleStatus::Idle);
  CHECK(idle_status_name(IdleStatus::Busy)[0] == 'b' && bring_up_error_name(BringUpError::ZapRetry)[0] == 'z');
}

void test_doorbell() {
  FakeDriverTime time;
  RegisterModel cp_regs("cp", 0x10000), gmu("gmu", 0x1000);
  const uint64_t wptr = reg_byte(cp_registers(Generation::A7xx).rb_wptr);
  WptrDoorbell plain(cp_regs, Generation::A7xx, time);
  CHECK(plain.ring(5) == WptrStatus::Written && cp_regs.writes_to(wptr) == std::vector<uint64_t>{5});
  // The fence drops the write twice, then lets it through: three WPTR writes, 10 us apart.
  WptrDoorbell fenced(cp_regs, Generation::A7xx, time, &gmu, 0x40);
  gmu.define(0x40).script({1, 1, 0});
  cp_regs.clear_log();
  const uint64_t start = time.now_us();
  CHECK(fenced.ring(9) == WptrStatus::Written && cp_regs.writes_to(wptr) == (std::vector<uint64_t>{9, 9, 9}) && time.now_us() - start >= 20);
  // Always dropped: two rounds of 1 ms, then TimedOut.
  gmu.poke(0x40, 1);
  const uint64_t t0 = time.now_us();
  CHECK(fenced.ring(10) == WptrStatus::TimedOut && time.now_us() - t0 >= 2 * kAhbFenceTimeoutUs);
  gmu.poke(0x40, 0);
  // Deferred while preempting or not current; written by flush_deferred.
  cp_regs.clear_log();
  CHECK(fenced.ring(11, true) == WptrStatus::Deferred && fenced.deferred() && cp_regs.write_count() == 0);
  CHECK(fenced.ring(12, false, false) == WptrStatus::Deferred);
  CHECK(fenced.flush_deferred() == WptrStatus::Written && cp_regs.writes_to(wptr) == std::vector<uint64_t>{12} && !fenced.deferred());
  CHECK(fenced.flush_deferred() == WptrStatus::Written && cp_regs.write_count() == 1);
}

}  // namespace

int main() {
  DmaArena arena;
  const uint64_t heap = arena.live_heap_allocations();
  const uint64_t device = arena.live_device_allocations();
  test_a6xx(arena);
  test_a3xx(arena);
  test_a5xx_where_am_i(arena);
  test_a7xx_preemption(arena);
  test_failures(arena);
  test_doorbell();
  CHECK(arena.live_heap_allocations() == heap && arena.live_device_allocations() == device);
  if (g_failed) {
    printf("AdrenoCsCpTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AdrenoCsCpTest: all passed\n");
  return 0;
}
