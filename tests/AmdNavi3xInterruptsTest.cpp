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

// Host test of AmdNavi3xInterrupts (Navi3x.md 14.4, 14.5): the kernel rings' timelines bound into the router, entries written into a
// real IH ring (OSSSYS 6.0, Navi 31) and processed by poll() (a kernel ring's end-of-pipe interrupt signals its job, a queue fault of a
// kernel ring marks it faulted for the recovery and restart() clears it, a user queue's fault and fence are only counted, a VM fault is
// kept, a RAS error raises fatal()), init() once only, the line attached through a fake interrupt controller whose routine wakes the work
// thread, and several threads polling at once.
#include <stdio.h>
#include <atomic>
#include <chrono>
#include <memory>
#include <thread>
#include <vector>
#include "DmaArena.hpp"
#include "FakeAmdNavi3xCp.hpp"
#include "FakeAmdNavi3xNbio.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xInterrupts.hpp"
#include "RegisterModel.hpp"

using namespace hardware::amd_navi3x;
namespace amd_core = hardware::amd_core;
namespace driver = hardware::driver;
using drivertest::FakeAmdNavi3xCp;
using drivertest::FakeAmdNavi3xNbio;
using drivertest::FakeDriverTime;
using drivertest::RegisterModel;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint64_t kWbGpu = 0x0000800000100000ull, kIbGpu = 0x0000800000400000ull, kRingGpu = 0x0000800000200000ull;
constexpr uint32_t kOsssysBase = 0x30000;
const uint32_t kOsssysBases[1] = {kOsssysBase};

class Bus final : public IIhBusMaster {
 public:
  bool enable_bus_mastering() override { return true; }
};

amd_core::RingConfig ring_config(amd_core::RingType type, uint32_t doorbell) {
  amd_core::RingConfig c;
  c.type = type;
  c.wptr_64 = true;
  c.use_doorbell = true;
  c.doorbell_slot = doorbell;
  c.doorbell_64 = true;
  return c;
}

KernelQueueSlot slot(amd_core::MesQueueType type, uint8_t me, uint8_t pipe, uint8_t queue) {
  KernelQueueSlot s;
  s.type = type;
  s.me = me;
  s.pipe = pipe;
  s.queue = queue;
  return s;
}

constexpr uint8_t cp_ring(uint8_t me, uint8_t pipe, uint8_t queue) { return static_cast<uint8_t>(queue << 4 | me << 2 | pipe); }

// A one-line interrupt controller: attach() keeps the routine, raise() calls it.
class Lines final : public driver::IInterruptLines {
 public:
  bool attach(uint32_t number, bool, bool, driver::InterruptRoutine routine, void* context, const char*) override {
    if (!deliverable || routine_ != nullptr) return false;
    number_ = number;
    routine_ = routine;
    context_ = context;
    return true;
  }
  void detach(uint32_t number, driver::InterruptRoutine routine, void* context) override {
    if (number == number_ && routine == routine_ && context == context_) routine_ = nullptr, ++detaches;
  }
  Optional<MessageLine> allocate_message_line() override { return MessageLine{7, 0x40}; }
  bool raise() { return routine_ != nullptr && routine_(context_); }
  bool deliverable = true;
  int detaches = 0;

 private:
  uint32_t number_ = 0;
  driver::InterruptRoutine routine_ = nullptr;
  void* context_ = nullptr;
};

struct Rig {
  // The IH (Navi 31, NBIO 4.3, OSSSYS 6.0) with ring 0 over host memory.
  FakeAmdNavi3xNbio fake{NbioModel::kNbio43};
  FakeDriverTime time;
  amd_core::AmdCoreMmio ih_mmio{fake.bar, time};
  AmdNavi3xNbio nbio{ih_mmio, NbioModel::kNbio43, ArrayView<const uint32_t>(FakeAmdNavi3xNbio::kBases, 6)};
  Bus bus;
  AmdNavi3xIh ih{ih_mmio, nbio, chip_info(Chip::kNavi31), IpVersion{6, 0, 0, 0, 0}, ArrayView<const uint32_t>(kOsssysBases, 1), bus};
  IhRingPlan plan = ih_ring_plan(chip_info(Chip::kNavi31), IpVersion{6, 0, 0, 0, 0}, true, true);
  RegisterModel ih_doorbells{"ih doorbells", 0x2000};
  std::vector<uint32_t> ih_wb_words = std::vector<uint32_t>(amd_core::AmdCoreWriteback::kWords, 0);
  amd_core::AmdCoreWriteback ih_wb{ArrayView<uint32_t>(ih_wb_words.data(), ih_wb_words.size()), kWbGpu};
  std::vector<uint32_t> ring0_memory, ring1_memory;
  std::unique_ptr<amd_core::AmdCoreIhRing> ring0, ring1;
  uint32_t entries = 0;

  // The kernel rings: a gfx ring (ME 0 pipe 0 queue 0) and a compute ring (ME 1 pipe 0 queue 0) with fake CPs.
  RegisterModel mmio{"gc", 0x100000};
  RegisterModel doorbells{"doorbells", 0x2000};
  std::vector<uint32_t> wb_words = std::vector<uint32_t>(amd_core::AmdCoreWriteback::kWords, 0);
  std::vector<uint32_t> ib_words = std::vector<uint32_t>(1024, 0);
  std::vector<uint32_t> gfx_words = std::vector<uint32_t>(2048, 0), compute_words = std::vector<uint32_t>(2048, 0);
  amd_core::AmdCoreMmio core{mmio, time};
  amd_core::AmdCoreWriteback wb{ArrayView<uint32_t>(wb_words.data(), wb_words.size()), kWbGpu};
  amd_core::AmdCoreRing gfx{ring_config(amd_core::RingType::kGfx, 0x10), ArrayView<uint32_t>(gfx_words.data(), gfx_words.size()), kRingGpu, wb,
                            core, &doorbells};
  amd_core::AmdCoreRing compute{ring_config(amd_core::RingType::kCompute, 0x20),
                                ArrayView<uint32_t>(compute_words.data(), compute_words.size()), kRingGpu + 0x10000, wb, core, &doorbells};
  FakeAmdNavi3xCp gfx_cp{mmio, doorbells, 0x10, ArrayView<uint32_t>(gfx_words.data(), gfx_words.size()), wb_words, kWbGpu, ib_words, kIbGpu};
  FakeAmdNavi3xCp compute_cp{mmio, doorbells, 0x20, ArrayView<uint32_t>(compute_words.data(), compute_words.size()), wb_words, kWbGpu,
                             ib_words, kIbGpu};
  AmdNavi3xGc gc{mmio, reg::GcHeader::Gc1100};
  drivertest::DmaArena allocator{1u << 20};
  AmdNavi3xKernelRings rings{gc, allocator, time};

  Rig() {
    (void)nbio.configure_indirect();
    const uint32_t extra = plan.ring0_config.bus_address ? 2 : 0;
    ring0_memory.assign(plan.ring0_bytes / 4 + extra, 0);
    ring0 = std::make_unique<amd_core::AmdCoreIhRing>(plan.ring0_config, ArrayView<uint32_t>(ring0_memory.data(), ring0_memory.size()),
                                                      0x8000'0100'0000ull, ih_wb, ih_mmio, &ih_doorbells);
    CHECK(ring0->init(plan.ring0_bytes) == amd_core::IhError::kNone);
    if (plan.has_ring1) {
      ring1_memory.assign(plan.ring1_bytes / 4 + extra, 0);
      ring1 = std::make_unique<amd_core::AmdCoreIhRing>(plan.ring1_config, ArrayView<uint32_t>(ring1_memory.data(), ring1_memory.size()),
                                                        0x8000'0200'0000ull, ih_wb, ih_mmio, &ih_doorbells);
      CHECK(ring1->init(plan.ring1_bytes) == amd_core::IhError::kNone);
    }
    CHECK(ih.init({}, *ring0, ring1.get()) == IhStatus::kOk);
    CHECK(gfx.init() == amd_core::RingError::kNone && compute.init() == amd_core::RingError::kNone);
    gfx.set_ready(true);
    compute.set_ready(true);
    gfx_cp.set_rptr_slot(gfx.rptr_slot());
    compute_cp.set_rptr_slot(compute.rptr_slot());
    CHECK(rings.add_cp_ring(gfx, slot(amd_core::MesQueueType::kGfx, 0, 0, 0)));
    CHECK(rings.add_cp_ring(compute, slot(amd_core::MesQueueType::kCompute, 1, 0, 0)));
    ib_words[0] = amd_core::pm4::type3_header(0x10, 2);   // a NOP IB of 4 words
  }
  // Writes one IV entry (client, source, ring_id, src_data[0]) into IH ring 0 and moves its write pointer.
  void entry(uint8_t client, uint8_t source, uint8_t ring_id, uint32_t data0 = 0) {
    const uint32_t words[8] = {uint32_t{client} | uint32_t{source} << 8 | uint32_t{ring_id} << 16, 0, 0, 0, data0, 0, 0, 0};
    const uint32_t ring_words = plan.ring0_bytes / 4;
    for (uint32_t w = 0; w < 8; ++w) ring0_memory[(entries * 8 + w) % ring_words] = words[w];
    ++entries;
    ih_wb.write(static_cast<uint32_t>((ring0->wptr_address() - kWbGpu) / 4), (entries * 32) % plan.ring0_bytes);
  }
};

const JobIb kNop[] = {{kIbGpu, 4}};

void test_poll() {
  Rig rig;
  AmdNavi3xInterrupts irq(rig.rings, rig.ih.plan().init.retry_cam, nullptr, nullptr);
  CHECK(!irq.ready() && irq.poll(rig.ih) == 0);
  CHECK(irq.init() && irq.ready() && irq.table().sealed());
  CHECK(!irq.init());   // once only

  // A job on the compute ring: the CP wrote its fence; the end-of-pipe interrupt of ME 1 pipe 0 queue 0 signals it.
  uint64_t seq = 0;
  CHECK(rig.rings.submit(1, ArrayView<const JobIb>(kNop, 1), &seq) == RingSubmitStatus::kOk && seq == 1);
  CHECK(rig.rings.fences(1)->last_signalled() == 0);
  rig.entry(0x14, 181, cp_ring(1, 0, 0));
  CHECK(irq.poll(rig.ih) == 1 && rig.rings.fences(1)->last_signalled() == 1 && irq.events().kernel_fences == 1);
  // A user queue's end-of-pipe interrupt and SDMA trap: counted.
  rig.entry(0x14, 181, cp_ring(1, 2, 3), 0x40);
  rig.entry(0x0A, 49, 0x12);
  CHECK(irq.poll(rig.ih) == 2 && irq.events().user_fences == 1 && irq.events().user_sdma_fences == 1);

  // A privileged-register fault on the gfx ring marks it faulted: find_hung() names it.
  rig.entry(0x14, 184, cp_ring(0, 0, 0));
  CHECK(irq.poll(rig.ih) == 1 && rig.rings.faulted(0) && !rig.rings.faulted(1));
  CHECK(rig.rings.find_hung().value_or(99) == 0 && irq.events().queue_faults == 1 && irq.events().kernel_queue_faults == 1);
  rig.rings.restart(0, false);
  CHECK(!rig.rings.faulted(0) && !rig.rings.find_hung().has_value());
  // A user queue's bad opcode: counted, no kernel ring marked.
  rig.entry(0x14, 183, cp_ring(1, 3, 1));
  CHECK(irq.poll(rig.ih) == 1 && irq.events().queue_faults == 2 && irq.events().kernel_queue_faults == 1 && !rig.rings.find_hung());

  // A GFXHUB VM fault (client 0x0A source 0) with no hub given: kept from the vector alone.
  CHECK(!irq.last_vm_fault().has_value());
  rig.entry(0x0A, 0, 0, 0x1234);
  CHECK(irq.poll(rig.ih) == 1 && irq.events().vm_faults == 1);
  const Optional<VmFaultRecord> fault = irq.last_vm_fault();
  CHECK(fault.has_value() && fault.value().hub == FaultHub::kGfx && !fault.value().has_status && fault.value().fault.address == 0x1234000ull);

  // RAS (the DF ECC client 0x17) raises fatal(); the recovery clears it.
  CHECK(!irq.fatal());
  rig.entry(0x17, 0, 0);
  CHECK(irq.poll(rig.ih) == 1 && irq.fatal() && irq.events().fatal_errors == 1);
  irq.clear_fatal();
  CHECK(!irq.fatal());
  // MES messages and the self-interrupt.
  rig.entry(0x14, 181, cp_ring(3, 0, 0), 7u << 26);
  rig.entry(0x00, 0, 0);
  CHECK(irq.poll(rig.ih) == 2 && irq.events().mes_messages == 1 && irq.events().self_interrupts == 1);
}

// The user-queue side (M2): end-of-pipe interrupts nobody's kernel ring claims, and SDMA fence interrupts (source 67, doorbell =
// src_data[0] >> 2), go to it; SDMA traps of user queues carry no doorbell and stay counted only; with none set, everything is counted.
struct UserSide final : IUserQueueInterrupts {
  void user_end_of_pipe(uint32_t doorbell) override { eop.push_back(doorbell); }
  void user_sdma_fence(uint32_t doorbell) override { sdma.push_back(doorbell); }
  std::vector<uint32_t> eop, sdma;
};

void test_user_queues() {
  Rig rig;
  AmdNavi3xInterrupts irq(rig.rings, rig.ih.plan().init.retry_cam, nullptr, nullptr);
  CHECK(irq.init());
  UserSide user;
  irq.set_user_queues(&user);
  rig.entry(0x14, 181, cp_ring(1, 2, 3), 0x40);
  rig.entry(0x14, 181, cp_ring(0, 1, 0), 0x8D);
  rig.entry(0x0A, 67, 0x10, 0x100u << 2);
  rig.entry(0x0A, 49, 0x12);
  CHECK(irq.poll(rig.ih) == 4);
  CHECK(user.eop.size() == 2 && user.eop[0] == 0x40 && user.eop[1] == 0x8D);
  CHECK(user.sdma.size() == 1 && user.sdma[0] == 0x100);
  CHECK(irq.events().user_fences == 2 && irq.events().user_sdma_fences == 2);
  // A kernel ring's end-of-pipe interrupt is not a user queue's.
  uint64_t seq = 0;
  CHECK(rig.rings.submit(1, ArrayView<const JobIb>(kNop, 1), &seq) == RingSubmitStatus::kOk);
  rig.entry(0x14, 181, cp_ring(1, 0, 0));
  CHECK(irq.poll(rig.ih) == 1 && user.eop.size() == 2 && irq.events().kernel_fences == 1);
  // Taken away: counted only.
  irq.set_user_queues(nullptr);
  rig.entry(0x14, 181, cp_ring(1, 2, 3), 0x40);
  rig.entry(0x0A, 67, 0x10, 0x100u << 2);
  CHECK(irq.poll(rig.ih) == 2 && user.eop.size() == 2 && user.sdma.size() == 1 && irq.events().user_fences == 3);
}

void test_attach() {
  Rig rig;
  AmdNavi3xInterrupts irq(rig.rings, false, nullptr, nullptr);
  Lines lines;
  CHECK(!irq.attach(rig.ih, lines, 7));   // not initialized
  CHECK(irq.init());
  lines.deliverable = false;
  CHECK(!irq.attach(rig.ih, lines, 7) && !irq.attached());   // no line: the owner polls
  lines.deliverable = true;
  CHECK(irq.attach(rig.ih, lines, 7) && irq.attached());
  CHECK(!irq.attach(rig.ih, lines, 7));   // once
  CHECK(!lines.raise());                  // nothing in the ring: not ours
  uint64_t seq = 0;
  CHECK(rig.rings.submit(0, ArrayView<const JobIb>(kNop, 1), &seq) == RingSubmitStatus::kOk);
  rig.entry(0x14, 181, cp_ring(0, 0, 0));
  CHECK(lines.raise());
  // The work thread processes the ring.
  for (int i = 0; i < 2000 && rig.rings.fences(0)->last_signalled() < seq; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(1));
  CHECK(rig.rings.fences(0)->last_signalled() == seq && irq.events().kernel_fences == 1);
  irq.detach();
  CHECK(!irq.attached() && lines.detaches == 1);
  irq.detach();   // twice is harmless
  CHECK(lines.detaches == 1);
}

void test_threads() {
  // Several threads poll while entries arrive: every end-of-pipe interrupt is handled once (one processor at a time).
  Rig rig;
  AmdNavi3xInterrupts irq(rig.rings, false, nullptr, nullptr);
  CHECK(irq.init());
  constexpr uint32_t kEntries = 400;
  std::atomic<bool> done{false};
  std::atomic<uint32_t> handled{0};
  std::vector<std::thread> threads;
  for (int t = 0; t < 4; ++t) {
    threads.emplace_back([&] {
      while (!done.load()) handled += irq.poll(rig.ih);
      handled += irq.poll(rig.ih);
    });
  }
  {
    // (the producer writes entries under no lock of the device, as the IH hardware does)
    for (uint32_t i = 0; i < kEntries; ++i) {
      rig.entry(0x14, 181, cp_ring(1, 2, 0), i);
      if ((i & 31) == 0) std::this_thread::sleep_for(std::chrono::microseconds(200));
    }
  }
  for (int i = 0; i < 2000 && irq.events().user_fences < kEntries; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(1));
  done = true;
  for (std::thread& t : threads) t.join();
  CHECK(handled == kEntries && irq.events().user_fences == kEntries);
}

}  // namespace

int main() {
  test_poll();
  test_user_queues();
  test_attach();
  test_threads();
  if (g_failed) {
    printf("AmdNavi3xInterruptsTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdNavi3xInterruptsTest: all passed\n");
  return 0;
}
