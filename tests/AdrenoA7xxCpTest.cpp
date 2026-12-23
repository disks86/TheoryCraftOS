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

// The command processor of the Adreno A7xx unit (docs/Hardware/Qualcomm/AdrenoA7xx.md sections 6.2, 7.3 steps 32-42, 10.1, 10.2, 10.6,
// 15.6): fenced writes and their loss, the wake-on-fence poll and its 100 ms timeout, the kernel buffers (kinds, zeroing, record headers, SMMU
// info, rollback after a failure at every allocation), the CP start write order and ring contents for an A7xx with one and four rings and for
// the A702, the zap and no-zap paths, and each failure (CP never drains, busy RBBM, HANG_DETECT, GMU busy, lost doorbell, no zap decision,
// bad input) with the SQE halted again.
#include <stdint.h>
#include <stdio.h>
#include <vector>
#include "FakeAdrenoA7xxCp.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA7xx/AdrenoA7xxCp.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA7xx/AdrenoA7xxInterrupts.hpp"

using namespace hardware;
using namespace hardware::adreno_a7xx;
using drivertest::FakeAdrenoA7xx;
using drivertest::RegisterModel;
using Write = RegisterModel::Write;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint32_t kA740 = 0x43050a01, kA750 = 0x43051401, kA702 = 0x07000200;
uint64_t W(uint32_t reg) { return uint64_t{reg} * 4; }

// ------------------------------------------------------------------------------------------------------------------- fenced writes

void test_fenced_writes() {
  using namespace reg::gpu;
  {
    FakeAdrenoA7xx w(kA740);
    CHECK(w.identity.chip->chip == Chip::A740);
    CHECK(write_wptr(w.map, w.chip(), w.time, 0x40) == adreno_gmu::FencedWrite::Ok);
    CHECK(w.gpu.writes_to(W(kCpRbWptr)) == std::vector<uint64_t>{0x40});
    // A context-switch register in the range goes through the fence with bit 1; outside it nothing is written.
    CHECK(write_context_switch(w.map, w.chip(), w.time, kCpContextSwitchCntl, 0x341) == adreno_gmu::FencedWrite::Ok);
    CHECK(write_context_switch(w.map, w.chip(), w.time, kCpRbWptr, 1) == adreno_gmu::FencedWrite::Lost);
    CHECK(write_context_switch(w.map, w.chip(), w.time, kFencedRangeFirst + kFencedRangeCount, 1) == adreno_gmu::FencedWrite::Lost);
    CHECK(write_context_switch64(w.map, w.chip(), w.time, kFencedRangeFirst + kFencedRangeCount - 1, 1) == adreno_gmu::FencedWrite::Lost);
    CHECK(write_context_switch64(w.map, w.chip(), w.time, kCpContextSwitchSmmuInfo, 0x0000'0012'3456'7000) == adreno_gmu::FencedWrite::Ok);
    CHECK(w.gpu.wrote_in_order({{W(kCpContextSwitchCntl), 0x341}, {W(kCpContextSwitchSmmuInfo), 0x34567000}, {W(kCpContextSwitchSmmuInfo + 1), 0x12}}));
    CHECK(w.gpu.writes_to(W(kCpRbWptr)).size() == 1);
  }
  {
    // The fence keeps dropping WPTR writes (status bit 0 stays set): the write is lost, after retries.
    FakeAdrenoA7xx w(kA740);
    w.gmu.define(w.g(reg::gmu::kGmuAhbFenceStatus)).reset_value(adreno_gmu::kFenceDroppedWrite);
    CHECK(write_wptr(w.map, w.chip(), w.time, 7) == adreno_gmu::FencedWrite::Lost);
    CHECK(w.gpu.writes_to(W(kCpRbWptr)).size() > 2);
    // A dropped context-switch write (bit 1) does not affect a WPTR write, and the other way round.
    CHECK(write_context_switch(w.map, w.chip(), w.time, kCpContextSwitchCntl, 1) == adreno_gmu::FencedWrite::Ok);
  }
  {
    // The A702 has no GMU: one plain write, no fence read.
    FakeAdrenoA7xx w(kA702);
    CHECK(w.identity.chip->chip == Chip::A702);
    w.gmu.define(w.g(reg::gmu::kGmuAhbFenceStatus)).reset_value(3);
    CHECK(write_wptr(w.map, w.chip(), w.time, 9) == adreno_gmu::FencedWrite::Ok);
    CHECK(w.gpu.writes_to(W(kCpRbWptr)) == std::vector<uint64_t>{9});
    CHECK(wait_gmu_active(w.map, w.chip(), w.time));
  }
}

void test_wake_on_fence() {
  {
    FakeAdrenoA7xx w(kA740);
    w.gmu.define(w.g(w.map.set().rpmh_power_state)).script({0x3, 0x3, 0x10});   // bits 3:0 reach 0 on the third read
    const uint64_t start = w.time.now_us();
    CHECK(wait_gmu_active(w.map, w.chip(), w.time));
    CHECK(w.time.now_us() - start == 2 * kWakePollUs);
  }
  {
    FakeAdrenoA7xx w(kA740);
    w.gmu.define(w.g(w.map.set().rpmh_power_state)).reset_value(0x1);
    const uint64_t start = w.time.now_us();
    CHECK(!wait_gmu_active(w.map, w.chip(), w.time));
    CHECK(w.time.now_us() - start >= kWakeTimeoutUs);
    CHECK(w.time.now_us() - start < kWakeTimeoutUs + 2 * kWakePollUs);
  }
}

// ------------------------------------------------------------------------------------------------------------------- kernel buffers

void test_buffers_one_ring() {
  FakeAdrenoA7xx w(kA740);
  CHECK(w.buffers.allocate(w.memory, w.chip(), 1) == AdrenoA7xxKernelBuffers::Status::Ok);
  // Shadow, ring, memptrs, power-up list: all privileged, zeroed.
  CHECK(w.memory.allocations == 4);
  CHECK(!w.buffers.preemption());
  for (const auto& [address, kind] : w.memory.kinds) CHECK(kind == "priv");
  CHECK(w.memory.buffers[w.buffers.ring(0).gpu_address()].size() == kRingBytes);
  for (uint8_t byte : w.memory.buffers[w.buffers.ring(0).gpu_address()]) {
    if (byte != 0) { CHECK(byte == 0); break; }
  }
  CHECK(w.dword(w.buffers.shadow_address(0)) == 0);
  CHECK(w.buffers.memptrs(0).address_of(adreno_cs::kMemptrsBvRptr) == w.buffers.memptrs(0).address_of(0) + 8);
  // Twice is refused.
  CHECK(w.buffers.allocate(w.memory, w.chip(), 1) == AdrenoA7xxKernelBuffers::Status::BadInput);
  w.buffers.release(w.memory);
  CHECK(w.memory.buffers.empty());
  CHECK(!w.buffers.allocated());
}

void test_buffers_four_rings() {
  FakeAdrenoA7xx w(kA740);
  CHECK(w.buffers.allocate(w.memory, w.chip(), 4) == AdrenoA7xxKernelBuffers::Status::Ok);
  // Shadow, 4 x (ring, memptrs, record, SMMU info), postamble, power-up list.
  CHECK(w.memory.allocations == 19);
  CHECK(w.buffers.preemption());
  for (uint32_t r = 0; r < 4; ++r) {
    CHECK(w.memory.kinds[w.buffers.record_address(r)] == "priv");
    CHECK(w.memory.kinds[w.buffers.smmu_info_address(r)] == "ro");
    CHECK(w.memory.buffers[w.buffers.record_address(r)].size() == uint64_t{w.chip().preempt_record_kib} * 1024);
    CHECK(w.memory.buffers[w.buffers.smmu_info_address(r)].size() == kSmmuInfoBytes);
    CHECK(w.buffers.shadow_address(r) == w.buffers.shadow_address(0) + 4 * r);
  }
  CHECK(w.memory.kinds[w.buffers.postamble_address()] == "ro");
  // The postamble (10.6): CP_REG_RMW of RBBM_PERFCTR_SRAM_INIT_CMD, then CP_WAIT_REG_MEM on RBBM_PERFCTR_SRAM_INIT_STATUS.
  const uint32_t first = w.dword(w.buffers.postamble_address());
  const adreno_cs::PacketHeader h = adreno_cs::decode_header(adreno_cs::Generation::A7xx, first);
  CHECK(h.ok() && h.is_opcode() && h.opcode == adreno_cs::op::kCpRegRmw);
  CHECK(w.dword(w.buffers.postamble_address() + 4) == reg::gpu::kRbbmPerfctrSramInitCmd);

  // Records and SMMU info (10.6 hardware init).
  CHECK(w.buffers.reset_preemption_records(0x0000'00aa'bbcc'd000));
  for (uint32_t r = 0; r < 4; ++r) {
    const uint64_t rec = w.buffers.record_address(r), info = w.buffers.smmu_info_address(r);
    CHECK(w.dword(rec + 0x00) == 0xae399d6e);
    CHECK(w.dword(rec + 0x04) == 0);
    CHECK(w.dword(rec + 0x08) == 0);
    CHECK(w.dword(rec + 0x10) == 0x20c);
    CHECK(w.dword(rec + 0x14) == 0);
    CHECK(w.dword(rec + 0x18) == 0);
    CHECK(w.qword(rec + 0x20) == w.buffers.shadow_address(r));
    CHECK(w.qword(rec + 0x28) == w.buffers.ring(r).gpu_address());
    CHECK(w.qword(rec + 0x30) == 0);
    CHECK(w.qword(rec + 0x38) == w.buffers.memptrs(r).address_of(adreno_cs::kMemptrsBvRptr));
    CHECK(w.dword(rec + 0x1000) == 0);   // the save area is zeroed (the fake fills 0xee)
    CHECK(w.dword(info + 0x00) == 0x241350d5);
    CHECK(w.qword(info + 0x08) == 0x0000'00aa'bbcc'd000);
    CHECK(w.dword(info + 0x10) == 0xdecafbad);
    CHECK(w.dword(info + 0x14) == 0);
    CHECK(w.dword(info + 0x18) == 0);
  }
  // A switch to ring 2 (10.6 trigger step 2).
  w.buffers.prepare_switch(2, 0x0000'0012'3400'0000, 7, 99, 0x55);
  CHECK(w.qword(w.buffers.smmu_info_address(2) + 0x08) == 0x0000'0012'3400'0000);
  CHECK(w.dword(w.buffers.smmu_info_address(2) + 0x10) == 7);
  CHECK(w.dword(w.buffers.smmu_info_address(2) + 0x14) == 99);
  CHECK(w.dword(w.buffers.record_address(2) + 0x18) == 0x55);
  CHECK(w.dword(w.buffers.record_address(1) + 0x18) == 0);
}

void test_buffers_failures() {
  {
    FakeAdrenoA7xx w(kA740);
    CHECK(w.buffers.allocate(w.memory, w.chip(), 0) == AdrenoA7xxKernelBuffers::Status::BadInput);
    CHECK(w.buffers.allocate(w.memory, w.chip(), 5) == AdrenoA7xxKernelBuffers::Status::BadInput);
    CHECK(w.memory.allocations == 0);
    CHECK(!w.buffers.reset_preemption_records(0));   // nothing allocated
  }
  {
    // The A702 has no preemption: one ring only, and no power-up list (no GMU).
    FakeAdrenoA7xx w(kA702);
    CHECK(w.buffers.allocate(w.memory, w.chip(), 4) == AdrenoA7xxKernelBuffers::Status::BadInput);
    CHECK(w.buffers.allocate(w.memory, w.chip(), 1) == AdrenoA7xxKernelBuffers::Status::Ok);
    CHECK(w.memory.allocations == 3);
    CHECK(!w.buffers.reset_preemption_records(0));
  }
  // A failure at every allocation leaves nothing allocated.
  for (const uint32_t rings : {1u, 4u}) {
    const uint32_t total = rings == 1 ? 4 : 19;
    for (uint32_t at = 0; at < total; ++at) {
      FakeAdrenoA7xx w(kA740);
      w.memory.fail_at = at;
      CHECK(w.buffers.allocate(w.memory, w.chip(), rings) == AdrenoA7xxKernelBuffers::Status::NoMemory);
      CHECK(w.memory.buffers.empty());
      CHECK(w.memory.releases == at);
      CHECK(!w.buffers.allocated());
      // And a later try works.
      CHECK(w.buffers.allocate(w.memory, w.chip(), rings) == AdrenoA7xxKernelBuffers::Status::Ok);
    }
  }
}

// ------------------------------------------------------------------------------------------------------------------- idle

void test_idle() {
  using namespace reg::gpu;
  {
    FakeAdrenoA7xx w(kA740);
    CHECK(gpu_idle(w.map, w.chip()));
    w.gpu.poke(W(kRbbmStatus), kRbbmStatusCpAhbBusyCxMaster);   // the CX master's AHB access does not count
    CHECK(gpu_idle(w.map, w.chip()));
    w.gpu.poke(W(kRbbmStatus), 0x80000000);
    CHECK(!gpu_idle(w.map, w.chip()));
    w.gpu.poke(W(kRbbmStatus), 0);
    w.gpu.poke(W(kRbbmInt0Status), kIrqHangDetect);
    CHECK(!gpu_idle(w.map, w.chip()));
    w.gpu.poke(W(kRbbmInt0Status), ~kIrqHangDetect);
    CHECK(gpu_idle(w.map, w.chip()));
    w.gmu.poke(w.g(reg::gmu::kGpuGmuAoGpuCxBusyStatus), 1u << 23);
    CHECK(!gpu_idle(w.map, w.chip()));
    w.gmu.poke(w.g(reg::gmu::kGpuGmuAoGpuCxBusyStatus), ~(1u << 23));
    CHECK(gpu_idle(w.map, w.chip()));
  }
  {
    // The A702 has no GMU busy bit.
    FakeAdrenoA7xx w(kA702);
    w.gmu.poke(w.g(reg::gmu::kGpuGmuAoGpuCxBusyStatus), 1u << 23);
    CHECK(gpu_idle(w.map, w.chip()));
  }
  {
    // A drained BR pipe is not enough while BV still lags.
    FakeAdrenoA7xx w(kA740);
    CHECK(w.buffers.allocate(w.memory, w.chip(), 1) == AdrenoA7xxKernelBuffers::Status::Ok);
    w.set_dword(w.buffers.shadow_address(0), 0x20);
    w.set_dword(w.buffers.memptrs(0).address_of(adreno_cs::kMemptrsBvRptr), 0x10);
    const uint64_t start = w.time.now_us();
    CHECK(wait_for_idle(w.map, w.chip(), w.buffers, 0, 0x20, w.time) == IdleStatus::RingNotDrained);
    CHECK(w.time.now_us() - start >= kIdleTimeoutUs);
    w.set_dword(w.buffers.memptrs(0).address_of(adreno_cs::kMemptrsBvRptr), 0x20);
    CHECK(wait_for_idle(w.map, w.chip(), w.buffers, 0, 0x20, w.time) == IdleStatus::Idle);
    w.gpu.poke(W(kRbbmStatus), 0x2);
    CHECK(wait_for_idle(w.map, w.chip(), w.buffers, 0, 0x20, w.time) == IdleStatus::Busy);
  }
}

// ------------------------------------------------------------------------------------------------------------------- CP start

struct Start {
  FakeAdrenoA7xx w;
  drivertest::FakeAdrenoGmuSecureWorld secure;
  adreno_gmu::AdrenoGmuZap zap;
  CpStartInput input;
  static constexpr uint64_t kSqe = 0x0000'0001'2345'6000;
  static constexpr uint64_t kGlobalTtbr0 = 0x0000'0000'8765'4000;

  Start(uint32_t chip_id, uint32_t rings, bool zap_shader) : w(chip_id) {
    if (w.buffers.allocate(w.memory, w.chip(), rings) != AdrenoA7xxKernelBuffers::Status::Ok) printf("allocate failed\n");
    adreno_gmu::ZapNode node;
    node.has_child = zap_shader;
    node.has_memory_region = zap_shader;
    node.firmware_name = StringView("qcom/zap.mbn");
    if (zap.prepare(zap_shader ? &secure : nullptr, *w.identity.gmu, node) != adreno_gmu::AdrenoGmuZap::Result::Ready) printf("zap failed\n");
    input.chip = w.identity.chip;
    input.gmu_chip = w.identity.gmu;
    input.buffers = &w.buffers;
    input.sqe_address = kSqe;
    input.zap = &zap;
    input.global_ttbr0 = kGlobalTtbr0;
  }
  CpStartReport run() { return run_cp_start(w.map, input, w.time, w.heap); }
};

void test_start_a7xx_one_ring() {
  using namespace reg::gpu;
  for (const uint32_t id : {kA740, kA750}) {
    Start s(id, 1, false);
    FakeAdrenoA7xx& w = s.w;
    const CpStartReport report = s.run();
    CHECK(report.ok());
    CHECK(report.step == 0);
    CHECK(!report.secure_mode_left);
    CHECK(!report.preemption_started);
    const uint64_t shadow = w.buffers.shadow_address(0), ring = w.buffers.ring(0).gpu_address();
    const uint64_t bv = w.buffers.memptrs(0).address_of(adreno_cs::kMemptrsBvRptr);
    // Steps 32-38, then the CP init doorbell, then step 41's RBBM_SECVID_TRUST_CNTL.
    CHECK(w.gpu.wrote_exactly({{W(kCpSqeInstrBase), 0x23456000},
                               {W(kCpSqeInstrBase + 1), 0x1},
                               {W(kCpRbBase), static_cast<uint32_t>(ring)},
                               {W(kCpRbBase + 1), static_cast<uint32_t>(ring >> 32)},
                               {W(kCpRbCntl), 0x20c},
                               {W(kCpRbRptrAddr), static_cast<uint32_t>(shadow)},
                               {W(kCpRbRptrAddr + 1), static_cast<uint32_t>(shadow >> 32)},
                               {W(kCpBvRbRptrAddr), static_cast<uint32_t>(bv)},
                               {W(kCpBvRbRptrAddr + 1), static_cast<uint32_t>(bv >> 32)},
                               {W(kCpSqeCntl), 1},
                               // Step 39: the dynamic part of the power-up list reads GRAS_NC_MODE_CNTL per pipe through the aperture.
                               {W(kCpApertureCntlHost), 0x1000},
                               {W(kCpApertureCntlHost), 0x2000},
                               {W(kCpApertureCntlHost), 0},
                               {W(kCpRbWptr), w.buffers.ring(0).committed()},
                               {W(kRbbmSecvidTrustCntl), 0}}));
    CHECK(w.gpu.writes_to(W(kCpContextSwitchSmmuInfo)).empty());
    CHECK(w.gpu.writes_to(W(kRbContextSwitchGmemSaveRestoreEnable)).empty());
    CHECK(w.gpu.writes_to(W(kRbbmSecvidTrustCntl)) == std::vector<uint64_t>{0});
    CHECK(w.wptr_writes == 1);
    // Ring 0: CP_THREAD_CONTROL 0x08000000, CP_ME_INIT with the seven dwords of 10.2.
    const std::vector<drivertest::FakeA7xxPacket> p = w.packets(0);
    CHECK(p.size() == 2);
    if (p.size() == 2) {
      CHECK(p[0].decoded.opcode == adreno_cs::op::kCpThreadControl);
      CHECK(p[0].payload == std::vector<uint32_t>{0x08000000});
      CHECK(p[1].decoded.opcode == adreno_cs::op::kCpMeInit);
      const uint64_t list = w.buffers.power_up_list().gpu_address();
      CHECK(p[1].payload ==
            (std::vector<uint32_t>{0x14b, 3, 0x20000000, 2, static_cast<uint32_t>(list), static_cast<uint32_t>(list >> 32), 0x80000000}));
    }
    // The power-up list was filled (its lengths are non-zero).
    CHECK(w.dword(w.buffers.power_up_list().gpu_address() + 0x0c) != 0);
  }
}

void test_start_zap() {
  using namespace reg::gpu;
  Start s(kA740, 1, true);
  FakeAdrenoA7xx& w = s.w;
  CHECK(s.zap.state() == adreno_gmu::AdrenoGmuZap::State::Loaded);
  const CpStartReport report = s.run();
  CHECK(report.ok());
  CHECK(report.secure_mode_left);
  CHECK(w.gpu.writes_to(W(kRbbmSecvidTrustCntl)).empty());
  CHECK(w.wptr_writes == 2);
  CHECK(w.shape(0) == (std::vector<uint32_t>{adreno_cs::op::kCpThreadControl, adreno_cs::op::kCpMeInit, adreno_cs::op::kCpSetSecureMode}));
  const std::vector<drivertest::FakeA7xxPacket> p = w.packets(0);
  if (p.size() == 3) CHECK(p[2].payload == std::vector<uint32_t>{0});
  // No second aperture request: step 31 made it.
  for (const std::string& call : s.secure.calls) CHECK(call.rfind("aperture", 0) != 0);
}

void test_start_preemption() {
  using namespace reg::gpu;
  Start s(kA740, 4, false);
  FakeAdrenoA7xx& w = s.w;
  const CpStartReport report = s.run();
  CHECK(report.ok());
  CHECK(report.preemption_started);
  // Step 37 before step 38.
  CHECK(w.gpu.wrote_in_order({{W(kCpBvRbRptrAddr + 1), static_cast<uint32_t>(w.buffers.memptrs(0).address_of(8) >> 32)},
                              {W(kCpContextSwitchSmmuInfo), 0},
                              {W(kCpContextSwitchSmmuInfo + 1), 0},
                              {W(kRbContextSwitchGmemSaveRestoreEnable), 1},
                              {W(kCpSqeCntl), 1}}));
  CHECK(w.dword(w.buffers.record_address(3)) == 0xae399d6e);
  CHECK(w.qword(w.buffers.smmu_info_address(1) + 8) == Start::kGlobalTtbr0);
  // Ring 0: CP init, then the preemption start of 10.6.
  CHECK(w.shape(0) == (std::vector<uint32_t>{adreno_cs::op::kCpThreadControl, adreno_cs::op::kCpMeInit, adreno_cs::op::kCpSetProtectedMode,
                                             adreno_cs::op::kCpSetPseudoReg, adreno_cs::op::kCpSetAmble, adreno_cs::op::kCpContextSwitchYield}));
  const std::vector<drivertest::FakeA7xxPacket> p = w.packets(0);
  if (p.size() == 6) {
    CHECK(p[2].payload == std::vector<uint32_t>{0});
    const uint64_t rec = w.buffers.record_address(0);
    CHECK(p[3].payload ==
          (std::vector<uint32_t>{0, 0, 0, 1, static_cast<uint32_t>(rec), static_cast<uint32_t>(rec >> 32), 3, 0, 0, 4, 0, 0}));
    CHECK(p[4].payload.size() == 3);
    if (p[4].payload.size() == 3) {
      const uint64_t post = w.buffers.postamble_address();
      CHECK(p[4].payload[0] == static_cast<uint32_t>(post));
      CHECK(p[4].payload[1] == static_cast<uint32_t>(post >> 32));
      CHECK(p[4].payload[2] == (adreno_cs::kKernelPostambleDwords | 3u << 20));
    }
    CHECK(p[5].payload == (std::vector<uint32_t>{0, 0, 1, 0}));
  }
  CHECK(w.wptr_writes == 2);
  CHECK(w.gpu.writes_to(W(kCpRbWptr)).back() == w.buffers.ring(0).committed());
}

void test_start_a702() {
  using namespace reg::gpu;
  Start s(kA702, 1, false);
  FakeAdrenoA7xx& w = s.w;
  const CpStartReport report = s.run();
  CHECK(report.ok());
  CHECK(w.gpu.writes_to(W(kCpBvRbRptrAddr)).empty());
  CHECK(w.gpu.writes_to(W(kCpRbCntl)) == std::vector<uint64_t>{0x20c});
  const std::vector<drivertest::FakeA7xxPacket> p = w.packets(0);
  CHECK(p.size() == 1);
  if (p.size() == 1) {
    CHECK(p[0].decoded.opcode == adreno_cs::op::kCpMeInit);
    CHECK(p[0].payload == (std::vector<uint32_t>{0x2f, 3, 0x20000000, 0, 0, 0, 0, 0}));
  }
  CHECK(w.gpu.writes_to(W(kRbbmSecvidTrustCntl)) == std::vector<uint64_t>{0});
}

void test_start_failures() {
  using namespace reg::gpu;
  {
    // The CP never moves: step 40 times out after 1 s and the SQE is halted again.
    Start s(kA740, 1, false);
    s.w.cp_stalled = true;
    const CpStartReport report = s.run();
    CHECK(report.error == CpStartError::NotIdle);
    CHECK(report.step == 40);
    CHECK(report.idle == IdleStatus::RingNotDrained);
    CHECK(report.sqe_halted);
    CHECK(s.w.gpu.writes_to(W(kCpSqeCntl)) == (std::vector<uint64_t>{1, 3}));
    CHECK(s.w.gpu.writes_to(W(kRbbmSecvidTrustCntl)).empty());
  }
  {
    Start s(kA740, 1, false);
    s.w.gpu.define(W(kRbbmStatus)).reset_value(0x00800000);
    const CpStartReport report = s.run();
    CHECK(report.error == CpStartError::NotIdle && report.idle == IdleStatus::Busy && report.sqe_halted);
  }
  {
    Start s(kA740, 1, false);
    s.w.gpu.define(W(kRbbmInt0Status)).reset_value(kIrqHangDetect);
    CHECK(s.run().idle == IdleStatus::Busy);
  }
  {
    Start s(kA740, 1, false);
    s.w.gmu.define(s.w.g(reg::gmu::kGpuGmuAoGpuCxBusyStatus)).reset_value(1u << 23);
    CHECK(s.run().idle == IdleStatus::Busy);
  }
  {
    // The doorbell is lost at the fence.
    Start s(kA740, 1, false);
    s.w.gmu.define(s.w.g(reg::gmu::kGmuAhbFenceStatus)).reset_value(adreno_gmu::kFenceDroppedWrite);
    const CpStartReport report = s.run();
    CHECK(report.error == CpStartError::Doorbell && report.step == 40 && report.sqe_halted);
  }
  {
    // The zap shader runs but the CP does not finish CP_SET_SECURE_MODE.
    Start s(kA740, 1, true);
    s.w.gpu.define(W(kCpRbWptr)).on_write([&s](uint64_t value) {
      if (++s.w.wptr_writes == 1) s.w.consume(0, static_cast<uint32_t>(value));
    });
    const CpStartReport report = s.run();
    CHECK(report.error == CpStartError::NotIdle && report.step == 41 && report.sqe_halted);
  }
  {
    // No zap decision.
    Start s(kA740, 1, false);
    adreno_gmu::AdrenoGmuZap undecided;
    s.input.zap = &undecided;
    const CpStartReport report = s.run();
    CHECK(report.error == CpStartError::Zap && report.step == 41);
  }
  {
    // Bad input writes nothing.
    Start s(kA740, 1, false);
    s.input.sqe_address = 0;
    CHECK(s.run().error == CpStartError::BadInput);
    s.input.sqe_address = Start::kSqe;
    s.input.zap = nullptr;
    CHECK(s.run().error == CpStartError::BadInput);
    s.input.zap = &s.zap;
    s.input.buffers = nullptr;
    CHECK(s.run().error == CpStartError::BadInput);
    CHECK(s.w.gpu.writes().empty());
  }
  {
    // A dead GPU (all ones): the read pointers never match, the start fails and does not hang.
    Start s(kA740, 1, false);
    s.w.cp_stalled = true;
    s.w.gpu.set_dead(true);
    const CpStartReport report = s.run();
    CHECK(!report.ok());
  }
  {
    // A restart after a failure resets the rings: CP init is at the start of ring 0 again.
    Start s(kA740, 1, false);
    s.w.cp_stalled = true;
    CHECK(!s.run().ok());
    s.w.cp_stalled = false;
    CHECK(s.run().ok());
    CHECK(s.w.shape(0) == (std::vector<uint32_t>{adreno_cs::op::kCpThreadControl, adreno_cs::op::kCpMeInit}));
  }
  CHECK(cp_start_error_name(CpStartError::Doorbell)[0] != 'u');
  CHECK(idle_status_name(IdleStatus::Busy)[0] == 'b');
}

}  // namespace

int main() {
  test_fenced_writes();
  test_wake_on_fence();
  test_buffers_one_ring();
  test_buffers_four_rings();
  test_buffers_failures();
  test_idle();
  test_start_a7xx_one_ring();
  test_start_zap();
  test_start_preemption();
  test_start_a702();
  test_start_failures();
  if (g_failed) {
    printf("AdrenoA7xxCpTest: %d failures\n", g_failed);
    return 1;
  }
  printf("AdrenoA7xxCpTest: all passed\n");
  return 0;
}
