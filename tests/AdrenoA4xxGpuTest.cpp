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

// Host test of the A4xx device (AdrenoA4xxGpu) on the GPU model of FakeAdrenoA4xxGpu.hpp, single-threaded (KernelStubs: no thread starts, so the
// deferred work and the housekeeping run from poll() and wait()): start and every start failure with everything given back, the submission sequence of
// section 10 packet by packet, the three command-buffer types, fences, the interrupt path and polling, error interrupts (14), the hang check and both
// recovery paths with replay (15), recovery giving up, runtime suspend after 66 ms and power-up on the next submission, suspend/resume, GET_PARAM (17),
// and a dead GPU.
#include <stdio.h>
#include <string>
#include <vector>
#include "DmaArena.hpp"
#include "DriverEventLog.hpp"
#include "FakeAdrenoA4xxGpu.hpp"
#include "FakeDriverTime.hpp"
#include "FakeInterruptLines.hpp"
#include "FakePlatformBus.hpp"
#include "FakeResourceControl.hpp"
#include "Hardware/Driver/FirmwareSource.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA4xx/AdrenoA4xxGpu.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA4xx/AdrenoA4xxRegisters.hpp"

using namespace hardware;
using namespace hardware::adreno_a4xx;
using drivertest::DmaArena;
using drivertest::EventLog;
using drivertest::FakeAdrenoA4xxGpu;
using drivertest::FakeDriverTime;
using drivertest::FakeInterruptLines;
using drivertest::FakePlatformBus;
using drivertest::FakeResourceControl;
using drivertest::RegisterModel;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint32_t kIrq = 33 + 32;

std::vector<uint8_t> firmware_file(uint32_t dwords, uint32_t seed) {
  std::vector<uint8_t> out(dwords * 4);
  for (uint32_t i = 1; i < dwords; ++i)
    for (uint32_t k = 0; k < 4; ++k) out[i * 4 + k] = static_cast<uint8_t>((seed + i * 0x01010101u) >> (8 * k));
  return out;
}

const std::vector<uint8_t>& pm4_file() {
  static const std::vector<uint8_t> file = firmware_file(64, 0x1000);
  return file;
}
const std::vector<uint8_t>& pfp_file() {
  static const std::vector<uint8_t> file = firmware_file(48, 0x2000);
  return file;
}

// The node, the platform services and the GPU model for one test case.
struct Rig {
  explicit Rig(uint32_t chip_id = 0x04020000, bool with_lines = false, bool qcom_prefix = true) : res(log), regs("a4xx", 0x40000), gpu(regs, &arena, with_lines ? &lines : nullptr, kIrq) {
    device = FakePlatformBus::make("qcom,kgsl-3d0@fdb00000", "qcom,kgsl-3d0");
    FakePlatformBus::add_range(device, "kgsl_3d0_reg_memory", 0xfdb00000, 0x40000);
    FakePlatformBus::add_interrupt(device, "kgsl_3d0_irq", kIrq);
    for (const char* c : {"core_clk", "iface_clk", "rbbmtimer_clk"}) FakePlatformBus::add_reference(device, driver::PlatformReferenceKind::Clock, c, 1);
    FakePlatformBus::add_reference(device, driver::PlatformReferenceKind::Supply, "vdd", 2);
    FakePlatformBus::add_reference(device, driver::PlatformReferenceKind::Supply, "vddcx", 3);
    images[0] = {qcom_prefix ? StringView("qcom/a420_pm4.fw") : StringView("a420_pm4.fw"), ConstByteView(pm4_file().data(), pm4_file().size())};
    images[1] = {qcom_prefix ? StringView("qcom/a420_pfp.fw") : StringView("a420_pfp.fw"), ConstByteView(pfp_file().data(), pfp_file().size())};
    config.allocator = &arena;
    config.time = &time;
    config.registers = &regs;
    config.resources = &res;
    config.firmware = &firmware;
    config.interrupts = &lines;
    config.device = &device;
    config.chip = find_chip(chip_id);
    config.has_interrupt = with_lines;
    config.interrupt = kIrq;
    config.threads = false;
    lines.refuse_attach = !with_lines;
  }
  bool make_buffer(GpuBuffer* out, uint32_t dwords = 16) {
    if (!dev.create_buffer(dwords * 4, out)) return false;
    // A few type-2 fillers as the command buffer's content.
    for (uint32_t i = 0; i < dwords; ++i) for (uint32_t k = 0; k < 4; ++k) out->view()[i * 4 + k] = k == 3 ? 0x80 : 0;
    out->clean();
    return true;
  }
  GpuSubmit one(const GpuBuffer& b, uint32_t dwords = 16, uint32_t context = 0) {
    GpuSubmit s;
    s.buffers[0] = {b.gpu, dwords, CommandBufferType::Buffer};
    s.count = 1;
    s.context = context;
    return s;
  }
  // The packets the ring carried (not those of the called buffers), from `from` on.
  std::vector<FakeAdrenoA4xxGpu::Packet> ring_packets(uint64_t from = 0) {
    std::vector<FakeAdrenoA4xxGpu::Packet> out;
    const std::vector<FakeAdrenoA4xxGpu::Packet> all = gpu.packets_copy();
    for (uint64_t i = from; i < all.size(); ++i)
      if (!all[i].from_ib) out.push_back(all[i]);
    return out;
  }

  DmaArena arena;
  FakeDriverTime time;
  EventLog log;
  FakeResourceControl res;
  FakeInterruptLines lines;
  RegisterModel regs;
  FakeAdrenoA4xxGpu gpu;
  driver::PlatformDevice device;
  driver::MemoryFirmwareSource::Image images[2];
  driver::MemoryFirmwareSource firmware{ArrayView<const driver::MemoryFirmwareSource::Image>(images, 2)};
  AdrenoA4xxGpu::Config config;
  AdrenoA4xxGpu dev;
};

bool is_type3(const FakeAdrenoA4xxGpu::Packet& p, uint8_t opcode) { return p.type == 3 && p.opcode == opcode; }

void test_start_and_submit() {
  Rig rig;
  CHECK(rig.dev.start(rig.config) == GpuStartError::None);
  CHECK(rig.dev.started() && rig.dev.powered() && !rig.dev.interrupt_driven());
  CHECK(rig.gpu.started() && rig.gpu.me_ram.size() == 63 && rig.gpu.pfp_ram.size() == 47);
  CHECK(rig.res.enable_count(rig.device, "core_clk") == 1 && rig.res.rate(rig.device, "core_clk") == 600'000'000);
  // The start sequence ran: VBIF, protect, interrupt mask, ring.
  CHECK(rig.regs.peek(reg::byte(reg::kVbifAbitSort)) == 0x1001F && rig.regs.peek(reg::byte(reg::kCpProtectCtrl)) == 7);
  CHECK(rig.regs.peek(reg::byte(reg::kRbbmInt0Mask)) == kInterruptMask && rig.regs.peek(reg::byte(reg::kCpRbCntl)) == 0x0800020C);
  const uint64_t after_init = rig.gpu.packets_copy().size();
  CHECK(after_init == 1);   // CP_ME_INIT
  GpuBuffer b;
  CHECK(rig.make_buffer(&b));
  uint64_t fence = 0;
  CHECK(rig.dev.submit(rig.one(b), &fence) == GpuSubmitError::None && fence == 1);
  CHECK(rig.dev.wait(fence, 1'000'000) == driver::FenceStatus::Done);
  // Section 10, packet by packet; on A420 the first submission after the power-up calls the power-on fixup first (15).
  const std::vector<FakeAdrenoA4xxGpu::Packet> all = rig.ring_packets(after_init);
  CHECK(all.size() == 10);
  if (all.size() == 10) {
    CHECK(is_type3(all[0], 0x5f) && all[0].payload.size() == 1 && all[0].payload[0] == 0);
    CHECK(is_type3(all[1], 0x3f) && all[1].payload.size() == 2 && all[1].payload[0] != b.gpu && all[1].payload[1] == 298);
    CHECK(all[2].type == 2);
    CHECK(is_type3(all[3], 0x5f) && all[3].payload[0] == 1);
    const std::vector<FakeAdrenoA4xxGpu::Packet> p(all.begin() + 4, all.end());
    CHECK(is_type3(p[0], 0x3f) && p[0].payload.size() == 2 && p[0].payload[0] == b.gpu && p[0].payload[1] == 16);
    CHECK(p[1].type == 2);
    CHECK(p[2].type == 0 && p[2].reg == 0x057a && p[2].payload.size() == 1 && p[2].payload[0] == 1);
    CHECK(is_type3(p[3], 0x46) && p[3].payload.size() == 1 && p[3].payload[0] == 7);
    CHECK(is_type3(p[4], 0x26) && p[4].payload.size() == 1 && p[4].payload[0] == 0);
    CHECK(is_type3(p[5], 0x46) && p[5].payload.size() == 3 && p[5].payload[0] == (4u | 0x80000000u) && p[5].payload[2] == 1);
  }
  CHECK(rig.regs.peek(reg::byte(reg::kCpScratch(2))) == 1);
  // The called buffers ran too: the fixup's 29 packets and the 16 fillers.
  std::vector<FakeAdrenoA4xxGpu::Packet> ib;
  for (const FakeAdrenoA4xxGpu::Packet& q : rig.gpu.packets_copy())
    if (q.from_ib) ib.push_back(q);
  CHECK(ib.size() == 29 + 16);
  if (ib.size() == 45) {
    // The fixup, step by step (15).
    CHECK(is_type3(ib[0], 0x26) && ib[1].type == 0 && ib[1].reg == 0x0ec3 && ib[1].payload[0] == 0x18 && ib[2].reg == 0x0f03 && ib[2].payload[0] == 2);
    CHECK(is_type3(ib[3], 0x26) && ib[4].reg == 0x23c0 && ib[4].payload.size() == 5 && ib[4].payload[4] == 0xccfcfcfc);
    CHECK(ib[5].reg == 0x22e9 && ib[5].payload[0] == 0x80000000);
    CHECK(ib[6].reg == 0x23db && ib[6].payload[0] == 0x38 && ib[7].reg == 0x0e05 && ib[7].payload[0] == 3 && ib[8].reg == 0x23db && ib[8].payload[0] == 0);
    CHECK(ib[9].reg == 0x23a0 && ib[9].payload[0] == 0x8000 && ib[10].reg == 0x23c0 && ib[10].payload.size() == 2);
    CHECK(ib[11].reg == 0x23ca && ib[11].payload[0] == 0x07018030);
    CHECK(ib[12].reg == 0x23cd && ib[12].payload == (std::vector<uint32_t>{0xfd, 0x40, 0, 1, 0, 1, 0}));
    CHECK(ib[13].reg == 0x23d4 && ib[13].payload == (std::vector<uint32_t>{0x0001201f, 0x0000f003}));
    CHECK(ib[14].reg == 0x23d6 && ib[14].payload[0] == 0x0001800b && ib[15].reg == 0x23d7 && ib[15].payload == (std::vector<uint32_t>{1, 1, 1}));
    CHECK(ib[16].reg == 0x23da && ib[16].payload[0] == 0x22 && ib[17].reg == 0x0e8a && ib[17].payload == (std::vector<uint32_t>{0, 0x12}));
    CHECK(ib[18].reg == 0x0e05 && ib[19].reg == 0x22c0 && ib[19].payload[0] == 0x00920000 && ib[20].reg == 0x22c1 && ib[20].payload[0] == 0x260);
    CHECK(ib[21].reg == 0x2300 && ib[21].payload[0] == 0x00200400 && ib[22].reg == 0x2301 && ib[23].reg == 0x2302 && ib[24].reg == 0x2306 && ib[24].payload[0] == 7);
    CHECK(ib[25].reg == 0x0ec3 && ib[25].payload[0] == 0x18);
    const std::vector<uint32_t>& load = ib[26].payload;
    CHECK(is_type3(ib[26], 0x30) && load.size() == 226 && load[0] == 0x01F40000 && load[1] == 0);
    if (load.size() == 226) {
      const uint32_t* sh = load.data() + 2;
      CHECK(sh[0] == 0 && sh[1] == 0x304CC300 && sh[30] == 0 && sh[31] == 0x304CC33C && sh[32] == 0 && sh[33] == 0x400);   // run A and its end
      CHECK(sh[34] == 0x00020000 && sh[35] == 0x63808003 && sh[36] == 0x00060004 && sh[37] == 0x63828007);                // run B, k = 0, 1
      CHECK(sh[68] == 3 && sh[69] == 0x80D00003 && sh[70] == 7 && sh[71] == 0x80D00007);                                   // run C
      CHECK(sh[102] == 0xFFFFFFFF && sh[103] == 0x304CC300);                                                               // run A'
      CHECK(sh[202] == 0 && sh[203] == 0x03000000);                                                                         // the last closing pair
      bool zeros = true;
      for (uint32_t i = 204; i < 224; ++i) zeros &= sh[i] == 0;
      CHECK(zeros);
    }
    CHECK(is_type3(ib[27], 0x31) && ib[27].payload == std::vector<uint32_t>{0} && is_type3(ib[28], 0x26));
  }
  // Command-buffer types: an IB target is not emitted, a context restore only when the context changes.
  GpuBuffer restore;
  CHECK(rig.make_buffer(&restore, 4));
  GpuSubmit s;
  s.buffers[0] = {restore.gpu, 4, CommandBufferType::ContextRestore};
  s.buffers[1] = {b.gpu, 16, CommandBufferType::IbTarget};
  s.buffers[2] = {b.gpu, 8, CommandBufferType::Buffer};
  s.count = 3;
  s.context = 0;   // the same context as the last submission: no restore
  uint64_t before = rig.gpu.packets_copy().size();
  CHECK(rig.dev.submit(s, &fence) == GpuSubmitError::None && fence == 2);
  CHECK(rig.dev.wait(fence, 1'000'000) == driver::FenceStatus::Done);
  std::vector<FakeAdrenoA4xxGpu::Packet> q = rig.ring_packets(before);
  CHECK(q.size() == 6 && is_type3(q[0], 0x3f) && q[0].payload[0] == b.gpu && q[0].payload[1] == 8);
  s.context = 7;   // another context: the restore buffer is called first
  before = rig.gpu.packets_copy().size();
  CHECK(rig.dev.submit(s, &fence) == GpuSubmitError::None && fence == 3);
  CHECK(rig.dev.wait(fence, 1'000'000) == driver::FenceStatus::Done);
  q = rig.ring_packets(before);
  CHECK(q.size() == 8 && is_type3(q[0], 0x3f) && q[0].payload[0] == restore.gpu && q[2].payload[0] == b.gpu);
  // Only IB targets: just the fence.
  GpuSubmit targets;
  targets.buffers[0] = {b.gpu, 16, CommandBufferType::IbTarget};
  targets.count = 1;
  CHECK(rig.dev.submit(targets, &fence) == GpuSubmitError::None && rig.dev.wait(fence, 1'000'000) == driver::FenceStatus::Done);
  // Bad submissions.
  GpuSubmit bad = rig.one(b);
  bad.count = 0;
  CHECK(rig.dev.submit(bad, &fence) == GpuSubmitError::BadBuffer);
  bad = rig.one(b);
  bad.count = kMaxCommandBuffers + 1;
  CHECK(rig.dev.submit(bad, &fence) == GpuSubmitError::BadBuffer);
  bad = rig.one(b);
  bad.buffers[0].gpu += 2;
  CHECK(rig.dev.submit(bad, &fence) == GpuSubmitError::BadBuffer);
  bad = rig.one(b, 0);
  CHECK(rig.dev.submit(bad, &fence) == GpuSubmitError::BadBuffer);
  bad = rig.one(b, kMaxIbDwords + 1);
  CHECK(rig.dev.submit(bad, &fence) == GpuSubmitError::BadBuffer);
  bad = rig.one(b);
  bad.buffers[0].type = static_cast<CommandBufferType>(4);
  CHECK(rig.dev.submit(bad, &fence) == GpuSubmitError::BadBuffer);
  bad = rig.one(b);
  bad.buffers[0].gpu = 0xFFFFFFF0u;
  bad.buffers[0].dwords = 8;
  CHECK(rig.dev.submit(bad, &fence) == GpuSubmitError::BadBuffer);
  bad = rig.one(b);
  bad.buffers[0].gpu = 0;
  CHECK(rig.dev.submit(bad, &fence) == GpuSubmitError::BadBuffer);
  CHECK(rig.dev.wait(0, 10) == driver::FenceStatus::Failed && rig.dev.wait(999, 10) == driver::FenceStatus::Failed);
  const GpuStatistics st = rig.dev.statistics();
  CHECK(st.submits == 4 && st.retired == 4 && st.failed == 0 && st.hangs == 0);
  // After a runtime suspend the fixup runs again on the next submission, and only on that one.
  rig.time.advance(100'000);
  rig.dev.poll();
  CHECK(!rig.dev.powered());
  before = rig.gpu.packets_copy().size();
  CHECK(rig.dev.submit(rig.one(b), &fence) == GpuSubmitError::None && rig.dev.wait(fence, 1'000'000) == driver::FenceStatus::Done);
  q = rig.ring_packets(before);
  CHECK(q.size() == 11 && is_type3(q[0], 0x48) && is_type3(q[1], 0x5f) && q[2].payload[0] == all[1].payload[0]);   // (ME_INIT of the re-init first)
  before = rig.gpu.packets_copy().size();
  CHECK(rig.dev.submit(rig.one(b), &fence) == GpuSubmitError::None && rig.dev.wait(fence, 1'000'000) == driver::FenceStatus::Done);
  CHECK(rig.ring_packets(before).size() == 6);
  CHECK(rig.gpu.bad_accesses == 0 && !rig.gpu.faulted);
  rig.dev.destroy_buffer(&b);
  rig.dev.destroy_buffer(&restore);
  CHECK(!b.valid() && b.gpu == 0);
  rig.dev.stop();
  CHECK(!rig.dev.started() && rig.res.all_off());
  CHECK(rig.arena.live_device_allocations() == 0);
  CHECK(rig.dev.submit(rig.one(b), &fence) == GpuSubmitError::BadBuffer);   // (b was destroyed: address 0)
}

void test_interrupt_path() {
  Rig rig(0x04030002, true, false);   // firmware without the qcom/ prefix
  CHECK(rig.dev.start(rig.config) == GpuStartError::None);
  CHECK(rig.dev.interrupt_driven() && rig.lines.attached(kIrq) == 1);
  GpuBuffer b;
  CHECK(rig.make_buffer(&b));
  uint64_t fence = 0;
  CHECK(rig.dev.submit(rig.one(b), &fence) == GpuSubmitError::None);
  // The fence interrupt arrived while the WPTR write ran; its deferred work runs from wait().
  CHECK(rig.lines.raised(kIrq) == 1 && rig.lines.unhandled(kIrq) == 0);
  CHECK(rig.regs.peek(reg::byte(reg::kRbbmInt0Status)) == 0);   // acknowledged
  CHECK(rig.dev.wait(fence, 1'000'000) == driver::FenceStatus::Done);
  CHECK(rig.dev.statistics().interrupts >= 1 && rig.dev.statistics().polled_interrupts == 0);
  // Error interrupts (14).
  rig.regs.poke(reg::byte(reg::kRbbmAhbErrorStatus), 0x10000123);
  rig.regs.poke(reg::byte(reg::kCpProtectStatus), 0x01000880);
  rig.regs.poke(reg::byte(reg::kCpHwFault), 0xdead);
  rig.regs.clear_log();
  rig.gpu.raise(reg::kInt0RbbmAhbError | reg::kInt0CpRegProtectFault | reg::kInt0CpHwFault | reg::kInt0CpOpcodeError | reg::kInt0UcheOobAccess);
  rig.dev.poll();
  GpuStatistics st = rig.dev.statistics();
  CHECK(st.ahb_errors == 1 && st.last_ahb_error == 0x10000123 && st.protect_faults == 1 && st.last_protect_status == 0x01000880);
  CHECK(((st.last_protect_status & 0xFFFFF) >> 2) == 0x220 && (st.last_protect_status & (1u << 24)));   // a write to CP_RB_BASE's neighbour 0x220
  CHECK(st.hw_faults == 1 && st.last_hw_fault == 0xdead && st.other_errors == 2);
  CHECK(rig.regs.writes_to(reg::byte(reg::kRbbmAhbCmd)) == std::vector<uint64_t>{1u << 4});
  CHECK(rig.regs.peek(reg::byte(reg::kRbbmInt0Mask)) == (kInterruptMask & ~reg::kInt0CpHwFault));   // CP_HW_FAULT masked until the next reset
  // MISC_HANG_DETECT: every interrupt off at once, then recovery (which unmasks them again and resets the HW-fault mask).
  rig.regs.clear_log();
  rig.gpu.raise(reg::kInt0MiscHangDetect);
  CHECK(rig.regs.writes_to(reg::byte(reg::kRbbmInt0Mask)).size() >= 1 && rig.regs.writes_to(reg::byte(reg::kRbbmInt0Mask))[0] == 0);
  rig.dev.poll();
  st = rig.dev.statistics();
  CHECK(st.hang_detect_interrupts == 1 && st.hangs == 1 && st.recoveries == 1 && st.soft_resets == 1);
  CHECK(rig.regs.peek(reg::byte(reg::kRbbmInt0Mask)) == kInterruptMask);
  // Still working afterwards.
  CHECK(rig.dev.submit(rig.one(b), &fence) == GpuSubmitError::None && rig.dev.wait(fence, 1'000'000) == driver::FenceStatus::Done);
  // A foreign interrupt (status 0) is not claimed.
  CHECK(!rig.lines.raise(kIrq));
  rig.dev.destroy_buffer(&b);
  rig.dev.stop();
  CHECK(rig.lines.attached(kIrq) == 0 && rig.res.all_off());
}

void test_hang_and_replay() {
  // Both fences dropped: fences are cumulative, so the second must not be written either for the first to stay pending.
  Rig rig2;
  CHECK(rig2.dev.start(rig2.config) == GpuStartError::None);
  GpuBuffer b2;
  CHECK(rig2.make_buffer(&b2));
  rig2.gpu.drop_fences = 2;
  uint64_t f1 = 0, f2 = 0, f3 = 0;
  CHECK(rig2.dev.submit(rig2.one(b2), &f1) == GpuSubmitError::None);
  CHECK(rig2.dev.submit(rig2.one(b2), &f2) == GpuSubmitError::None);
  // Not yet 500 ms: nothing happens.
  CHECK(rig2.dev.wait(f1, 400'000) == driver::FenceStatus::TimedOut);
  CHECK(rig2.dev.statistics().hangs == 0);
  // Past 500 ms without progress: recovery; the first fails, the second is replayed and finishes.
  CHECK(rig2.dev.wait(f1, 1'000'000) == driver::FenceStatus::Failed);
  CHECK(rig2.dev.wait(f2, 1'000'000) == driver::FenceStatus::Done);
  GpuStatistics st = rig2.dev.statistics();
  CHECK(st.hangs == 1 && st.recoveries == 1 && st.soft_resets == 1 && st.power_cycles == 0 && st.failed == 1 && st.retired == 1);
  CHECK(st.scratch[2] == 2);   // the last sequence number the CP started
  CHECK(rig2.gpu.soft_resets == 1);
  CHECK(rig2.regs.writes_to(reg::byte(reg::kVbifXinHaltCtrl0)) == (std::vector<uint64_t>{0x1F, 0}));
  // After the replay the ring works and the fence numbers go on.
  CHECK(rig2.dev.submit(rig2.one(b2), &f3) == GpuSubmitError::None && f3 == 3 && rig2.dev.wait(f3, 1'000'000) == driver::FenceStatus::Done);
  CHECK(rig2.dev.statistics().failed == 1);
  uint64_t faults = 0;
  CHECK(rig2.dev.get_param(GpuParam::Faults, &faults) == ParamStatus::Ok && faults == 1);
  rig2.dev.destroy_buffer(&b2);
  rig2.dev.stop();
  CHECK(rig2.res.all_off());
}

void test_recovery_power_cycle_and_give_up() {
  {
    // The VBIF does not drain: no soft reset, a power cycle instead.
    Rig rig(0x04030001);
    CHECK(rig.dev.start(rig.config) == GpuStartError::None);
    GpuBuffer b;
    CHECK(rig.make_buffer(&b));
    rig.gpu.drop_fences = 1;
    rig.gpu.vbif_stuck = true;
    uint64_t f = 0;
    CHECK(rig.dev.submit(rig.one(b), &f) == GpuSubmitError::None);
    CHECK(rig.dev.wait(f, 2'000'000) == driver::FenceStatus::Failed);
    const GpuStatistics st = rig.dev.statistics();
    CHECK(st.hangs == 1 && st.soft_resets == 0 && st.power_cycles == 1 && st.recoveries == 1 && st.power_ups == 2 && st.power_downs == 1);
    CHECK(rig.dev.powered() && !rig.dev.broken());
    CHECK(rig.dev.submit(rig.one(b), &f) == GpuSubmitError::None && rig.dev.wait(f, 1'000'000) == driver::FenceStatus::Done);
    rig.dev.destroy_buffer(&b);
    rig.dev.stop();
    CHECK(rig.res.all_off());
  }
  {
    // The GPU never comes back: one soft reset and five power cycles, 20 ms apart, then the device gives up and fails everything.
    Rig rig;
    CHECK(rig.dev.start(rig.config) == GpuStartError::None);
    GpuBuffer b;
    CHECK(rig.make_buffer(&b));
    rig.gpu.drop_fences = 1;
    uint64_t f1 = 0, f2 = 0;
    CHECK(rig.dev.submit(rig.one(b), &f1) == GpuSubmitError::None);
    rig.gpu.hung = true;   // from now on the CP takes nothing (CP_ME_INIT does not finish either)
    CHECK(rig.dev.submit(rig.one(b), &f2) == GpuSubmitError::None);
    CHECK(rig.dev.wait(f2, 30'000'000) == driver::FenceStatus::Failed);
    CHECK(rig.dev.wait(f1, 0) == driver::FenceStatus::Failed);
    const GpuStatistics st = rig.dev.statistics();
    CHECK(st.hangs == 1 && st.soft_resets == 1 && st.power_cycles == 5 && st.recovery_failures == 1 && st.recoveries == 0 && st.failed == 2);
    CHECK(rig.dev.broken() && !rig.dev.powered() && rig.res.all_off());
    CHECK(rig.dev.submit(rig.one(b), &f1) == GpuSubmitError::Stopped);
    rig.dev.destroy_buffer(&b);
    rig.dev.stop();
    CHECK(rig.res.all_off() && rig.arena.live_device_allocations() == 0);
  }
}

void test_runtime_and_system_suspend() {
  Rig rig(0x04030002);
  CHECK(rig.dev.start(rig.config) == GpuStartError::None);
  GpuBuffer b;
  CHECK(rig.make_buffer(&b));
  uint64_t f = 0;
  CHECK(rig.dev.submit(rig.one(b), &f) == GpuSubmitError::None && rig.dev.wait(f, 1'000'000) == driver::FenceStatus::Done);
  for (const FakeAdrenoA4xxGpu::Packet& p : rig.gpu.packets_copy()) CHECK(!is_type3(p, 0x5f));   // no fixup on A430
  // 66 ms idle: powered down (SP/TP collapsed first, clocks off, core parked at 27 MHz).
  rig.time.advance(60'000);
  rig.dev.poll();
  CHECK(rig.dev.powered());
  rig.time.advance(7'000);
  rig.regs.clear_log();
  rig.dev.poll();
  CHECK(!rig.dev.powered() && rig.res.all_off() && rig.res.rate(rig.device, "core_clk") == 27'000'000);
  CHECK(rig.regs.wrote_in_order({{reg::byte(reg::kCpMeCntl), adreno_cs::kMeCntlHalt}, {reg::byte(reg::kRbbmPowerCntlIp), kPowerCntlIpCollapse}}));
  uint64_t suspends = 0;
  CHECK(rig.dev.get_param(GpuParam::Suspends, &suspends) == ParamStatus::Ok && suspends == 1);
  // The next submission powers up and re-initializes (microcode uploaded again).
  CHECK(rig.dev.submit(rig.one(b), &f) == GpuSubmitError::None && rig.dev.powered());
  CHECK(rig.dev.wait(f, 1'000'000) == driver::FenceStatus::Done);
  CHECK(rig.dev.statistics().power_ups == 2 && rig.regs.peek(reg::byte(reg::kRbbmPowerCntlIp)) == kPowerCntlIpOn);
  // System suspend with the ring empty: down, and nothing is accepted until resume.
  CHECK(rig.dev.suspend() && !rig.dev.powered() && rig.res.all_off());
  CHECK(rig.dev.submit(rig.one(b), &f) == GpuSubmitError::Stopped);
  rig.dev.resume();
  CHECK(rig.dev.submit(rig.one(b), &f) == GpuSubmitError::None && rig.dev.wait(f, 1'000'000) == driver::FenceStatus::Done);
  // Suspend while work does not finish: refused after 1 s, still running, the work goes on.
  rig.gpu.drop_fences = 1;
  CHECK(rig.dev.submit(rig.one(b), &f) == GpuSubmitError::None);
  CHECK(!rig.dev.suspend() && rig.dev.powered());
  CHECK(rig.dev.wait(f, 1'000'000) == driver::FenceStatus::Failed);   // (the hang check then resets it)
  CHECK(rig.dev.submit(rig.one(b), &f) == GpuSubmitError::None && rig.dev.wait(f, 1'000'000) == driver::FenceStatus::Done);
  // Runtime resume failing: the power-up fails at a clock.
  rig.time.advance(100'000);
  rig.dev.poll();
  CHECK(!rig.dev.powered());
  rig.res.fail("clock_enable", "iface_clk", driver::ResourceStatus::Failed);
  CHECK(rig.dev.submit(rig.one(b), &f) == GpuSubmitError::NoPower && rig.res.all_off());
  CHECK(rig.dev.last_power_failure() == PowerStep::Clock);
  CHECK(rig.dev.submit(rig.one(b), &f) == GpuSubmitError::None && rig.dev.wait(f, 1'000'000) == driver::FenceStatus::Done);
  rig.dev.destroy_buffer(&b);
  rig.dev.stop();
  CHECK(rig.res.all_off());
}

void test_queue_full_and_stop() {
  Rig rig;
  CHECK(rig.dev.start(rig.config) == GpuStartError::None);
  GpuBuffer b;
  CHECK(rig.make_buffer(&b));
  rig.gpu.drop_fences = 1000;
  uint64_t f = 0;
  for (uint32_t i = 0; i < kMaxInflight; ++i) CHECK(rig.dev.submit(rig.one(b), &f) == GpuSubmitError::None);
  CHECK(rig.dev.pending() == kMaxInflight);
  CHECK(rig.dev.submit(rig.one(b), &f) == GpuSubmitError::QueueFull);
  // Stop fails every outstanding submission.
  rig.dev.stop();
  // (the timeline remembers the last 32 failures)
  for (uint64_t n = kMaxInflight - driver::FenceTimeline::kRememberedFailures + 1; n <= kMaxInflight; ++n) CHECK(rig.dev.wait(n, 0) == driver::FenceStatus::Failed);
  CHECK(rig.dev.statistics().failed == kMaxInflight);
  CHECK(rig.res.all_off() && rig.arena.live_device_allocations() == 1);   // (the buffer is the caller's)
  rig.dev.destroy_buffer(&b);
  CHECK(rig.arena.live_device_allocations() == 0);
}

void test_get_param() {
  Rig rig(0x04030002);
  CHECK(rig.dev.start(rig.config) == GpuStartError::None);
  uint64_t v = 0;
  CHECK(rig.dev.get_param(GpuParam::GpuId, &v) == ParamStatus::Ok && v == 430);
  CHECK(rig.dev.get_param(GpuParam::GmemSize, &v) == ParamStatus::Ok && v == 1572864);
  CHECK(rig.dev.get_param(GpuParam::ChipId, &v) == ParamStatus::Ok && v == 0x04030002);
  CHECK(rig.dev.get_param(GpuParam::MaxFrequency, &v) == ParamStatus::Ok && v == 600'000'000);
  CHECK(rig.dev.get_param(GpuParam::GmemBase, &v) == ParamStatus::Ok && v == 0x100000);
  CHECK(rig.dev.get_param(GpuParam::Priorities, &v) == ParamStatus::Ok && v == 1);
  CHECK(rig.dev.get_param(GpuParam::PageTable, &v) == ParamStatus::Ok && v == 0);
  CHECK(rig.dev.get_param(GpuParam::UcheTrapBase, &v) == ParamStatus::Ok && v == 0xffff0000ffff0000ull);
  CHECK(rig.dev.get_param(GpuParam::Raytracing, &v) == ParamStatus::Ok && v == 0);
  CHECK(rig.dev.get_param(GpuParam::HasPrr, &v) == ParamStatus::Ok && v == 0);
  CHECK(rig.dev.get_param(GpuParam::Aqe, &v) == ParamStatus::Ok && v == 0);
  CHECK(rig.dev.get_param(GpuParam::VaStart, &v) == ParamStatus::Invalid && rig.dev.get_param(GpuParam::VaSize, &v) == ParamStatus::Invalid);
  CHECK(rig.dev.get_param(GpuParam::HighestBankBit, &v) == ParamStatus::NotFound && rig.dev.get_param(GpuParam::UbwcSwizzle, &v) == ParamStatus::NotFound);
  CHECK(rig.dev.get_param(GpuParam::MacrotileMode, &v) == ParamStatus::NotFound);
  CHECK(rig.dev.get_param(static_cast<GpuParam>(0x0b), &v) == ParamStatus::Invalid);
  CHECK(rig.dev.get_param(static_cast<GpuParam>(0x99), &v) == ParamStatus::Invalid);
  // TIMESTAMP: HI, LO, HI (and again when HI moved), powering the GPU up when it is down.
  rig.regs.define(reg::byte(reg::kRbbmPerfctrCp0Hi)).script({5, 6, 6});
  rig.regs.poke(reg::byte(reg::kRbbmPerfctrCp0Lo), 0x10);
  CHECK(rig.dev.get_param(GpuParam::Timestamp, &v) == ParamStatus::Ok && v == ((uint64_t{6} << 32) | 0x10));
  rig.time.advance(100'000);
  rig.dev.poll();
  CHECK(!rig.dev.powered());
  CHECK(rig.dev.get_param(GpuParam::Timestamp, &v) == ParamStatus::Ok && rig.dev.powered());
  rig.dev.stop();
  CHECK(rig.dev.get_param(GpuParam::GpuId, &v) == ParamStatus::NoPower);
}

void test_start_failures() {
  {
    Rig rig;
    AdrenoA4xxGpu::Config c = rig.config;
    c.allocator = nullptr;
    CHECK(rig.dev.start(c) == GpuStartError::BadConfig);
    c = rig.config;
    c.chip = nullptr;
    CHECK(rig.dev.start(c) == GpuStartError::NoChip);
    c = rig.config;
    c.iommu = true;
    CHECK(rig.dev.start(c) == GpuStartError::NoIommu);
    CHECK(rig.regs.write_count() == 0 && rig.log.size() == 0);
  }
  for (uint32_t missing = 0; missing < 2; ++missing) {
    Rig rig;
    rig.images[missing].bytes = ConstByteView();
    CHECK(rig.dev.start(rig.config) == GpuStartError::Firmware);
    CHECK(rig.regs.write_count() == 0 && rig.res.all_off() && rig.arena.live_device_allocations() == 0 && !rig.dev.started());
  }
  {
    // A header-only firmware file.
    Rig rig;
    const uint8_t header[4] = {};
    rig.images[1].bytes = ConstByteView(header, 4);
    CHECK(rig.dev.start(rig.config) == GpuStartError::Firmware);
  }
  {
    // Power: the first supply fails; the SP/TP rail does not come up (A418).
    Rig rig;
    rig.res.fail("supply_enable", "vdd", driver::ResourceStatus::Failed);
    CHECK(rig.dev.start(rig.config) == GpuStartError::Power && rig.dev.last_power_failure() == PowerStep::Supply);
    CHECK(rig.res.all_off() && rig.arena.live_device_allocations() == 0);
    Rig rail(0x04010800);
    rail.gpu.rail_stuck = true;
    CHECK(rail.dev.start(rail.config) == GpuStartError::Power && rail.dev.last_power_failure() == PowerStep::SpTpRail && rail.res.all_off());
  }
  {
    // The CP does not take CP_ME_INIT: halted, powered down, given back.
    Rig rig(0x04000500, true);
    rig.gpu.hung = true;
    CHECK(rig.dev.start(rig.config) == GpuStartError::Cp && rig.dev.last_init_failure() == InitError::NotIdle);
    CHECK(rig.res.all_off() && rig.arena.live_device_allocations() == 0 && rig.lines.attached(kIrq) == 0);
  }
  {
    // A dead GPU (every register reads all-ones).
    Rig rig;
    rig.regs.set_dead(true);
    CHECK(rig.dev.start(rig.config) == GpuStartError::Cp);
    CHECK(rig.res.all_off() && rig.arena.live_device_allocations() == 0);
  }
  {
    // Out of memory at every allocation, until start gets through; each failure gives everything back.
    bool started = false;
    for (uint32_t n = 0; n < 40 && !started; ++n) {
      Rig rig(0x04020000, true);
      const uint64_t heap = rig.arena.live_heap_allocations();
      rig.arena.fail_after(n);
      const GpuStartError e = rig.dev.start(rig.config);
      rig.arena.clear_failures();
      if (e == GpuStartError::None) {
        started = true;
        rig.dev.stop();
      } else {
        CHECK(e == GpuStartError::OutOfMemory || e == GpuStartError::Firmware);
      }
      CHECK(rig.res.all_off() && rig.arena.live_device_allocations() == 0 && rig.arena.live_heap_allocations() == heap && rig.lines.attached(kIrq) == 0);
    }
    CHECK(started);
  }
  {
    // Start twice, stop twice, start again after stop.
    Rig rig;
    CHECK(rig.dev.start(rig.config) == GpuStartError::None);
    CHECK(rig.dev.start(rig.config) == GpuStartError::BadConfig);
    rig.dev.stop();
    rig.dev.stop();
    CHECK(rig.dev.start(rig.config) == GpuStartError::None);
    rig.dev.stop();
    CHECK(rig.res.all_off() && rig.arena.live_device_allocations() == 0);
  }
  CHECK(StringView(gpu_start_error_name(GpuStartError::NoIommu)).starts_with("the GPU is behind"));
  CHECK(StringView(gpu_submit_error_name(GpuSubmitError::RingStuck)).equals("ring stuck"));
}

}  // namespace

int main() {
  test_start_and_submit();
  test_interrupt_path();
  test_hang_and_replay();
  test_recovery_power_cycle_and_give_up();
  test_runtime_and_system_suspend();
  test_queue_full_and_stop();
  test_get_param();
  test_start_failures();
  if (g_failed) {
    printf("AdrenoA4xxGpuTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AdrenoA4xxGpuTest: all passed\n");
  return 0;
}
