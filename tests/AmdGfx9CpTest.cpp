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

// Host test of the GFX9 command-processor queues (docs/Hardware/AMD/Vega.md 10.1, 10.3, 10.5, 10.6, 10.8, 10.9, Vega.Structures.md)
// against FakeAmdGfx9Gpu and the KIQ model of FakeAmdGfx9Kiq: the generated structure layout, queue placement and the queue mask, every
// MQD field of 10.5 with the "reg" fields read under the queue's selection, saving and restoring the MQD, the exact KIQ HQD sequence of
// 10.6 (with an active queue dequeued first, and one that never goes inactive), the KIQ fini, the graphics ring start of 10.3, the
// queue mapping through AmdgpuCore's KIQ against the model (packets, a hung KIQ, refused requests), the compute queue reset and the
// soft recovery of 10.8, the wave limit of 10.9, the RLC path of a virtual function, and several threads building MQDs at once.
#include <stdio.h>
#include <thread>
#include <vector>
#include "FakeAmdGfx9Gpu.hpp"
#include "FakeAmdGfx9Kiq.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreSriov.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Vega/AmdGfx9Cp.hpp"

using namespace hardware::amd_gfx9;
using amdgfx9test::FakeAmdGfx9Gpu;
using amdgfx9test::FakeAmdGfx9Kiq;
using amdgfx9test::gc_byte;
namespace gcr = hardware::amd_gfx9::reg::gc;
namespace core = hardware::amd_core;
namespace mqd = hardware::amd_gfx9::structs::mqd;
namespace alloc = hardware::amd_gfx9::structs::mqd_allocation;
using Write = drivertest::RegisterModel::Write;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

struct Rig {
  explicit Rig(Chip chip = Chip::kVega10) : mmio(gpu.bar, time), gc(mmio, chip, bases(chip)), cp(gc) {}
  FakeAmdGfx9Gpu gpu;
  drivertest::FakeDriverTime time;
  core::AmdCoreMmio mmio;
  AmdGfx9Gc gc;
  AmdGfx9Cp cp;
};

Write w(hardware::amd_gfx9::reg::Reg r, uint64_t value) { return {gc_byte(r), value}; }

MqdParams params(uint32_t doorbell = 0x10) {
  MqdParams p;
  p.mqd_address = 0x0000123400001000ull;
  p.eop_address = 0x0000123400003000ull;
  p.ring_address = 0x0000123400010000ull;
  p.ring_bytes = 4096;
  p.rptr_address = 0x0000123400020004ull;
  p.wptr_poll_address = 0x0000123400020010ull;
  p.doorbell_dword = doorbell;
  return p;
}

// The register values the "reg" fields of 10.5 start from.
void preset_queue_registers(FakeAmdGfx9Gpu& gpu) {
  gpu.bar.poke(gc_byte(gcr::kCpHqdEopControl), 0x00001000);          // PROCESS_EOP_EN kept
  gpu.bar.poke(gc_byte(gcr::kCpHqdPqDoorbellControl), 0x90000000);   // HIT and SOURCE set: both cleared
  gpu.bar.poke(gc_byte(gcr::kCpMqdControl), 0x00000105);             // VMID 5 -> 0, PRIV_STATE kept
  gpu.bar.poke(gc_byte(gcr::kCpHqdPqControl), 0x30100000);           // MIN_AVAIL_SIZE kept, UNORD/ROQ flip cleared
  gpu.bar.poke(gc_byte(gcr::kCpHqdPersistentState), 0x00000001);     // PRELOAD_REQ kept
  gpu.bar.poke(gc_byte(gcr::kCpHqdIbControl), 0x00800000);           // IB_EXE_DISABLE kept
  gpu.bar.poke(gc_byte(gcr::kCpHqdQuantum), 0x80000000);             // QUANTUM_ACTIVE kept
}

constexpr uint32_t kEopControl = 0x00001000 | 9;
constexpr uint32_t kPqControl = 0x00100000u | 9u | (9u << 8) | (1u << 30) | (1u << 31);
constexpr uint32_t kMqdControl = 0x00000100;
constexpr uint32_t kPersistent = 0x00000001 | (0x53 << 8);
constexpr uint32_t kIbControl = 0x00800000 | (3 << 20);
constexpr uint32_t kQuantum = 0x80000000u | 1u | (1u << 4) | (1u << 8);
uint32_t doorbell_control(uint32_t dword) { return (dword << 2) | (1u << 30); }

void check_mqd(ArrayView<const uint32_t> a, const MqdParams& p, bool active, bool high) {
  CHECK_EQ(a[mqd::kHeader], 0xC0310800u);
  CHECK_EQ(a[mqd::kComputePipelinestatEnable], 1);
  for (uint32_t field : {23u, 24u, 26u, 27u, 39u, 40u, 41u, 42u}) CHECK_EQ(a[field], 0xFFFFFFFFu);
  CHECK_EQ(a[mqd::kComputeMiscReserved], 3);
  CHECK_EQ(a[alloc::kDynamicCuMask], 0xFFFFFFFFu);
  CHECK_EQ(a[alloc::kDynamicRbMask], 0xFFFFFFFFu);
  CHECK_EQ(a[mqd::kDynamicCuMaskAddrLo], static_cast<uint32_t>(p.mqd_address + 514 * 4));
  CHECK_EQ(a[mqd::kDynamicCuMaskAddrHi], static_cast<uint32_t>((p.mqd_address + 514 * 4) >> 32));
  CHECK_EQ(a[mqd::kCpHqdEopBaseAddrLo], static_cast<uint32_t>(p.eop_address >> 8));
  CHECK_EQ(a[mqd::kCpHqdEopBaseAddrHi], static_cast<uint32_t>(p.eop_address >> 40));
  CHECK_EQ(a[mqd::kCpHqdEopControl], kEopControl);
  CHECK_EQ(a[mqd::kCpHqdPqDoorbellControl], doorbell_control(p.doorbell_dword));
  CHECK_EQ(a[mqd::kCpMqdBaseAddrLo], static_cast<uint32_t>(p.mqd_address) & ~3u);
  CHECK_EQ(a[mqd::kCpMqdBaseAddrHi], static_cast<uint32_t>(p.mqd_address >> 32));
  CHECK_EQ(a[mqd::kCpMqdControl], kMqdControl);
  CHECK_EQ(a[mqd::kCpHqdPqBaseLo], static_cast<uint32_t>(p.ring_address >> 8));
  CHECK_EQ(a[mqd::kCpHqdPqBaseHi], static_cast<uint32_t>(p.ring_address >> 40));
  CHECK_EQ(a[mqd::kCpHqdPqControl], kPqControl);
  CHECK_EQ(a[mqd::kCpHqdPqRptrReportAddrLo], static_cast<uint32_t>(p.rptr_address) & ~3u);
  CHECK_EQ(a[mqd::kCpHqdPqRptrReportAddrHi], static_cast<uint32_t>(p.rptr_address >> 32) & 0xFFFF);
  CHECK_EQ(a[mqd::kCpHqdPqWptrPollAddrLo], static_cast<uint32_t>(p.wptr_poll_address));
  CHECK_EQ(a[mqd::kCpHqdPqWptrPollAddrHi], static_cast<uint32_t>(p.wptr_poll_address >> 32) & 0xFFFF);
  CHECK_EQ(a[mqd::kCpHqdPersistentState], kPersistent);
  CHECK_EQ(a[mqd::kCpHqdIbControl], kIbControl);
  CHECK_EQ(a[mqd::kCpHqdQuantum], kQuantum);
  CHECK_EQ(a[mqd::kCpHqdPipePriority], high ? 2 : 0);
  CHECK_EQ(a[mqd::kCpHqdQueuePriority], high ? 15 : 0);
  CHECK_EQ(a[mqd::kCpHqdActive], active ? 1 : 0);
  // Every other word is 0 (10.5: fields not listed are 0).
  uint32_t nonzero = 0;
  for (uint32_t i = 0; i < alloc::kWords; ++i) nonzero += a[i] != 0;
  CHECK_EQ(nonzero, 32u + (high ? 2 : 0) + (active ? 1 : 0));
}

void test_layout_and_placement() {
  CHECK_EQ(mqd::kWords, 512);
  CHECK_EQ(alloc::kWords, 516);
  CHECK_EQ(hardware::amd_gfx9::structs::sdma_mqd::kWords, 128);
  CHECK_EQ(hardware::amd_gfx9::structs::ce_ib_state::kWords, 10);
  CHECK_EQ(hardware::amd_gfx9::structs::de_ib_state::kWords, 27);
  CHECK_EQ(hardware::amd_gfx9::structs::gfx_meta_data::kWords, 1024);
  CHECK_EQ(hardware::amd_gfx9::structs::gfx_meta_data::kDePayload, 64);
  CHECK_EQ(mqd::kCpHqdPqControl, 145);
  CHECK_EQ(mqd::kCpHqdPqWptrLo, 182);
  CHECK_EQ(mqd::kComputeStaticThreadMgmtSe7, 42);
  CHECK_EQ(hardware::amd_gfx9::structs::sdma_mqd::kSdmaEngineId, 126);

  // 10.1: consecutive rings on different pipes; the queue mask of 10.6.
  CHECK(kernel_compute_queue(0) == (QueuePlace{1, 0, 0}));
  CHECK(kernel_compute_queue(3) == (QueuePlace{1, 3, 0}));
  CHECK(kernel_compute_queue(5) == (QueuePlace{1, 1, 1}));
  CHECK(kernel_compute_queue(7) == (QueuePlace{1, 3, 1}));
  CHECK_EQ(kernel_queue_mask(8), 0x03030303ull);
  CHECK_EQ(kernel_queue_mask(1), 1ull);
  CHECK_EQ(kernel_queue_mask(20), 0x03030303ull);
  CHECK_EQ(rlc_cp_schedulers_value(0x11223344, kKiqQueue), 0x112233C8u);
  KernelQueue queue{QueuePlace{2, 3, 7}, 0x40, 0x1000, 0x2000};
  const core::MapQueue request = map_request(queue);
  CHECK_EQ(request.me, 1);   // MEC2
  CHECK_EQ(request.pipe, 3);
  CHECK_EQ(request.queue, 7);
  CHECK_EQ(request.doorbell_slot, 0x40);
  CHECK_EQ(exact_log2(4096), 12);
  CHECK_EQ(exact_log2(4095), 0xFFFFFFFFu);
  CHECK_EQ(exact_log2(0), 0xFFFFFFFFu);
}

void test_mqd() {
  Rig rig;
  preset_queue_registers(rig.gpu);
  std::vector<uint32_t> allocation(alloc::kWords, 0xDEADBEEF), backup(alloc::kWords, 0), ring(1024, 0x12345678);
  MqdParams p = params(0x20);
  p.high_priority = true;
  rig.gpu.bar.clear_log();
  CHECK(rig.cp.init_mqd(kernel_compute_queue(5), p, MqdMode::kFresh, ArrayView<uint32_t>(allocation.data(), allocation.size()),
                        ArrayView<uint32_t>(backup.data(), backup.size()), ArrayView<uint32_t>(ring.data(), ring.size())) == GcStatus::kOk);
  check_mqd(ArrayView<const uint32_t>(allocation.data(), allocation.size()), p, false, true);
  CHECK(backup == allocation);
  CHECK_EQ(ring[0], 0x12345678u);   // a fresh build leaves the ring alone
  // Only the selection is written: the MQD is memory.
  const uint64_t cntl = gc_byte(gcr::kGrbmGfxCntl);
  CHECK(rig.gpu.bar.wrote_exactly({{cntl, grbm_gfx_cntl_value(1, 1, 1, 0)}, {cntl, 0}}));

  // Restore: the saved copy with the write pointer zeroed, and the ring filled with NOPs, no register read.
  backup[mqd::kCpHqdPqWptrLo] = 0x55;
  backup[mqd::kCpHqdPqWptrHi] = 0x66;
  backup[mqd::kCpHqdPqRptr] = 0x77;
  std::vector<uint32_t> restored(alloc::kWords, 0);
  rig.gpu.bar.clear_log();
  CHECK(rig.cp.init_mqd(kernel_compute_queue(5), p, MqdMode::kRestore, ArrayView<uint32_t>(restored.data(), restored.size()),
                        ArrayView<uint32_t>(backup.data(), backup.size()), ArrayView<uint32_t>(ring.data(), ring.size())) == GcStatus::kOk);
  CHECK_EQ(restored[mqd::kCpHqdPqWptrLo], 0);
  CHECK_EQ(restored[mqd::kCpHqdPqWptrHi], 0);
  CHECK_EQ(restored[mqd::kCpHqdPqRptr], 0x77);
  CHECK_EQ(restored[mqd::kCpHqdPqControl], kPqControl);
  for (uint32_t word : ring) CHECK_EQ(word, 0xFFFF1000u);
  CHECK_EQ(rig.gpu.bar.read_count(gc_byte(gcr::kCpHqdPqControl)), 0);

  // Restore without a saved copy builds it (and keeps it).
  std::vector<uint32_t> empty_backup(alloc::kWords, 0), fresh(alloc::kWords, 1);
  CHECK(rig.cp.init_mqd(kernel_compute_queue(0), params(), MqdMode::kRestore, ArrayView<uint32_t>(fresh.data(), fresh.size()),
                        ArrayView<uint32_t>(empty_backup.data(), empty_backup.size()), {}) == GcStatus::kOk);
  check_mqd(ArrayView<const uint32_t>(fresh.data(), fresh.size()), params(), false, false);
  CHECK(empty_backup == fresh);
  // No backup at all.
  CHECK(rig.cp.init_mqd(kernel_compute_queue(0), params(), MqdMode::kFresh, ArrayView<uint32_t>(fresh.data(), fresh.size()), {}, {}) ==
        GcStatus::kOk);

  // Refusals write nothing at all.
  struct Bad {
    const char* what;
    MqdParams p;
  };
  std::vector<Bad> bad;
  bad.push_back({"eop", params()});
  bad.back().p.eop_address += 0x80;
  bad.push_back({"ring align", params()});
  bad.back().p.ring_address += 0x40;
  bad.push_back({"ring size", params()});
  bad.back().p.ring_bytes = 6000;
  bad.push_back({"ring small", params()});
  bad.back().p.ring_bytes = 2048;
  bad.push_back({"mqd", params()});
  bad.back().p.mqd_address += 2;
  bad.push_back({"rptr", params()});
  bad.back().p.rptr_address += 1;
  bad.push_back({"wptr", params()});
  bad.back().p.wptr_poll_address += 4;
  bad.push_back({"high address", params()});
  bad.back().p.ring_address = 1ull << 48;
  bad.push_back({"doorbell", params()});
  bad.back().p.doorbell_dword = 1u << 26;
  for (const Bad& b : bad) {
    std::vector<uint32_t> untouched(alloc::kWords, 0xA5A5A5A5u);
    rig.gpu.bar.clear_log();
    const GcStatus status = rig.cp.init_mqd(kernel_compute_queue(0), b.p, MqdMode::kFresh, ArrayView<uint32_t>(untouched.data(), untouched.size()),
                                            {}, {});
    if (status != GcStatus::kBadArgument) printf("bad case %s\n", b.what);
    CHECK(status == GcStatus::kBadArgument);
    CHECK_EQ(rig.gpu.bar.write_count(), 0);
    CHECK_EQ(untouched[0], 0xA5A5A5A5u);
  }
  std::vector<uint32_t> short_allocation(alloc::kWords - 1, 0);
  CHECK(rig.cp.init_mqd(kernel_compute_queue(0), params(), MqdMode::kFresh,
                        ArrayView<uint32_t>(short_allocation.data(), short_allocation.size()), {}, {}) == GcStatus::kBadArgument);
  CHECK(rig.cp.init_mqd(kernel_compute_queue(0), params(), MqdMode::kFresh, ArrayView<uint32_t>(allocation.data(), allocation.size()),
                        ArrayView<uint32_t>(short_allocation.data(), short_allocation.size()), {}) == GcStatus::kBadArgument);
  CHECK(rig.cp.init_mqd(QueuePlace{3, 0, 0}, params(), MqdMode::kFresh, ArrayView<uint32_t>(allocation.data(), allocation.size()), {}, {}) ==
        GcStatus::kBadArgument);
  CHECK(rig.cp.init_mqd(QueuePlace{1, 4, 0}, params(), MqdMode::kFresh, ArrayView<uint32_t>(allocation.data(), allocation.size()), {}, {}) ==
        GcStatus::kBadArgument);
  CHECK(rig.cp.init_mqd(QueuePlace{1, 0, 8}, params(), MqdMode::kFresh, ArrayView<uint32_t>(allocation.data(), allocation.size()), {}, {}) ==
        GcStatus::kBadArgument);
  CHECK(rig.gpu.bar.violations().empty());
}

std::vector<Write> kiq_sequence(const MqdParams& p, uint32_t kiq_doorbell_index, uint32_t upper) {
  return {
      w(gcr::kRlcCpSchedulers, 0x112233C8u),
      w(gcr::kGrbmGfxCntl, grbm_gfx_cntl_value(2, 1, 0, 0)),
      w(gcr::kCpPqWptrPollCntl, 0x00000010u),
      w(gcr::kCpHqdEopBaseAddr, static_cast<uint32_t>(p.eop_address >> 8)),
      w(gcr::kCpHqdEopBaseAddrHi, static_cast<uint32_t>(p.eop_address >> 40)),
      w(gcr::kCpHqdEopControl, kEopControl),
      w(gcr::kCpHqdPqDoorbellControl, doorbell_control(p.doorbell_dword)),
      w(gcr::kCpMqdBaseAddr, static_cast<uint32_t>(p.mqd_address)),
      w(gcr::kCpMqdBaseAddrHi, static_cast<uint32_t>(p.mqd_address >> 32)),
      w(gcr::kCpMqdControl, kMqdControl),
      w(gcr::kCpHqdPqBase, static_cast<uint32_t>(p.ring_address >> 8)),
      w(gcr::kCpHqdPqBaseHi, static_cast<uint32_t>(p.ring_address >> 40)),
      w(gcr::kCpHqdPqControl, kPqControl),
      w(gcr::kCpHqdPqRptrReportAddr, static_cast<uint32_t>(p.rptr_address) & ~3u),
      w(gcr::kCpHqdPqRptrReportAddrHi, static_cast<uint32_t>(p.rptr_address >> 32)),
      w(gcr::kCpHqdPqWptrPollAddr, static_cast<uint32_t>(p.wptr_poll_address)),
      w(gcr::kCpHqdPqWptrPollAddrHi, static_cast<uint32_t>(p.wptr_poll_address >> 32)),
      w(gcr::kCpMecDoorbellRangeLower, (kiq_doorbell_index * 2) << 2),
      w(gcr::kCpMecDoorbellRangeUpper, upper),
      w(gcr::kCpHqdPqDoorbellControl, doorbell_control(p.doorbell_dword)),
      w(gcr::kCpHqdPqWptrLo, 0),
      w(gcr::kCpHqdPqWptrHi, 0),
      w(gcr::kCpHqdVmid, 0),
      w(gcr::kCpHqdPersistentState, kPersistent),
      w(gcr::kCpHqdActive, 1),
      w(gcr::kCpPqStatus, 0x2),
      w(gcr::kGrbmGfxCntl, 0),
  };
}

void test_kiq_init() {
  const DoorbellIndices doorbells = doorbell_indices(Chip::kVega10);
  MecDoorbellRange range;
  range.kiq_doorbell = doorbells.kiq;
  range.user_queue_end = doorbells.user_queue_end;
  const MqdParams p = params(doorbell_dword(doorbells.kiq));
  {
    Rig rig;
    preset_queue_registers(rig.gpu);
    rig.gpu.bar.poke(gc_byte(gcr::kRlcCpSchedulers), 0x11223344);
    rig.gpu.bar.poke(gc_byte(gcr::kCpPqWptrPollCntl), 0x80000010);
    std::vector<uint32_t> allocation(alloc::kWords, 0), backup(alloc::kWords, 0);
    rig.gpu.bar.clear_log();
    CHECK(rig.cp.kiq_init(p, range, MqdMode::kFresh, ArrayView<uint32_t>(allocation.data(), allocation.size()),
                          ArrayView<uint32_t>(backup.data(), backup.size()), {}) == GcStatus::kOk);
    const bool exact = rig.gpu.bar.wrote_exactly(kiq_sequence(p, doorbells.kiq, (doorbells.user_queue_end * 2) << 2));
    if (!exact) rig.gpu.bar.dump_writes();
    CHECK(exact);
    check_mqd(ArrayView<const uint32_t>(allocation.data(), allocation.size()), p, true, false);
    CHECK(backup == allocation);

    // A reset with the saved copy: not rebuilt (no "reg" read), write pointer 0, same HQD sequence.
    backup[mqd::kCpHqdPqWptrLo] = 9;
    rig.gpu.bar.poke(gc_byte(gcr::kCpHqdActive), 0);   // the reset left the HQD inactive
    std::vector<uint32_t> ring(256, 7);
    rig.gpu.bar.clear_log();
    CHECK(rig.cp.kiq_init(p, range, MqdMode::kRestore, ArrayView<uint32_t>(allocation.data(), allocation.size()),
                          ArrayView<uint32_t>(backup.data(), backup.size()), ArrayView<uint32_t>(ring.data(), ring.size())) == GcStatus::kOk);
    CHECK_EQ(rig.gpu.bar.read_count(gc_byte(gcr::kCpHqdPqControl)), 0);
    CHECK_EQ(allocation[mqd::kCpHqdPqWptrLo], 0);
    CHECK_EQ(ring[17], 0xFFFF1000u);
    CHECK(rig.gpu.bar.wrote_in_order({w(gcr::kCpHqdPqControl, kPqControl), w(gcr::kCpHqdActive, 1), w(gcr::kGrbmGfxCntl, 0)}));
  }
  {
    // The enlarged MEC doorbell range of GC 9.3.0 (8.3).
    Rig rig(Chip::kRenoir);
    preset_queue_registers(rig.gpu);
    MecDoorbellRange enlarged = range;
    enlarged.enlarged = true;
    enlarged.aperture_bytes = 0x800000;
    std::vector<uint32_t> allocation(alloc::kWords, 0);
    CHECK(rig.cp.kiq_init(p, enlarged, MqdMode::kFresh, ArrayView<uint32_t>(allocation.data(), allocation.size()), {}, {}) == GcStatus::kOk);
    CHECK_EQ(rig.gpu.bar.peek(gc_byte(gcr::kCpMecDoorbellRangeUpper)), 0x800000 - 4);
    enlarged.aperture_bytes = 2;
    rig.gpu.bar.clear_log();
    CHECK(rig.cp.kiq_init(p, enlarged, MqdMode::kFresh, ArrayView<uint32_t>(allocation.data(), allocation.size()), {}, {}) ==
          GcStatus::kBadArgument);
    CHECK_EQ(rig.gpu.bar.write_count(), 0);
  }
  {
    // An active KIQ HQD is dequeued first (step 3.3); the CP clears ACTIVE on the request.
    Rig rig;
    preset_queue_registers(rig.gpu);
    rig.gpu.bar.poke(gc_byte(gcr::kCpHqdActive), 1);
    rig.gpu.bar.define(gc_byte(gcr::kCpHqdDequeueRequest)).on_write([&rig](uint64_t v) {
      if (v & 1) rig.time.at(5, [&rig]() { rig.gpu.bar.poke(gc_byte(gcr::kCpHqdActive), 0); });
    });
    std::vector<uint32_t> allocation(alloc::kWords, 0);
    CHECK(rig.cp.kiq_init(p, range, MqdMode::kFresh, ArrayView<uint32_t>(allocation.data(), allocation.size()), {}, {}) == GcStatus::kOk);
    CHECK(rig.gpu.bar.wrote_in_order({w(gcr::kCpHqdPqDoorbellControl, doorbell_control(p.doorbell_dword)), w(gcr::kCpHqdDequeueRequest, 1),
                                      w(gcr::kCpHqdDequeueRequest, 0), w(gcr::kCpHqdPqRptr, 0), w(gcr::kCpHqdPqWptrLo, 0),
                                      w(gcr::kCpHqdPqWptrHi, 0), w(gcr::kCpMqdBaseAddr, static_cast<uint32_t>(p.mqd_address)),
                                      w(gcr::kCpHqdActive, 1)}));
    CHECK(rig.time.total_delay_us() >= 5);
  }
  {
    // One that never goes inactive: kTimeout after the usual timeout, nothing more programmed, the selection restored.
    Rig rig;
    preset_queue_registers(rig.gpu);
    rig.gpu.bar.poke(gc_byte(gcr::kCpHqdActive), 1);
    std::vector<uint32_t> allocation(alloc::kWords, 0);
    CHECK(rig.cp.kiq_init(p, range, MqdMode::kFresh, ArrayView<uint32_t>(allocation.data(), allocation.size()), {}, {}) == GcStatus::kTimeout);
    CHECK(rig.time.total_delay_us() >= kUsualTimeoutUs);
    CHECK(rig.gpu.bar.writes_to(gc_byte(gcr::kCpMqdBaseAddr)).empty());
    CHECK_EQ(rig.gpu.bar.writes_to(gc_byte(gcr::kGrbmGfxCntl)).back(), 0);
  }
}

void test_kiq_fini() {
  Rig rig;
  rig.gpu.bar.poke(gc_byte(gcr::kCpHqdActive), 1);
  rig.gpu.bar.define(gc_byte(gcr::kCpHqdDequeueRequest)).on_write([&rig](uint64_t v) {
    if (v & 1) rig.gpu.bar.poke(gc_byte(gcr::kCpHqdActive), 0);
  });
  rig.gpu.bar.clear_log();
  CHECK(rig.cp.kiq_fini() == GcStatus::kOk);
  const std::vector<Write> tail = {w(gcr::kCpHqdDequeueRequest, 0), w(gcr::kCpHqdIqTimer, 0), w(gcr::kCpHqdIbControl, 0),
                                   w(gcr::kCpHqdPersistentState, 0), w(gcr::kCpHqdPqDoorbellControl, 0x40000000),
                                   w(gcr::kCpHqdPqDoorbellControl, 0), w(gcr::kCpHqdPqRptr, 0), w(gcr::kCpHqdPqWptrHi, 0),
                                   w(gcr::kCpHqdPqWptrLo, 0), w(gcr::kGrbmGfxCntl, 0)};
  std::vector<Write> expected = {w(gcr::kGrbmGfxCntl, grbm_gfx_cntl_value(2, 1, 0, 0)), w(gcr::kCpHqdDequeueRequest, 1)};
  expected.insert(expected.end(), tail.begin(), tail.end());
  CHECK(rig.gpu.bar.wrote_exactly(expected));

  // Never inactive: ACTIVE is cleared by hand, the rest runs, and the timeout is reported.
  Rig stuck;
  stuck.gpu.bar.poke(gc_byte(gcr::kCpHqdActive), 1);
  stuck.gpu.bar.define(gc_byte(gcr::kCpHqdActive)).reset_value(1).read_only(1);
  stuck.gpu.bar.clear_log();
  CHECK(stuck.cp.kiq_fini() == GcStatus::kTimeout);
  CHECK(stuck.time.total_delay_us() >= kUsualTimeoutUs);
  std::vector<Write> forced = {w(gcr::kGrbmGfxCntl, grbm_gfx_cntl_value(2, 1, 0, 0)), w(gcr::kCpHqdDequeueRequest, 1), w(gcr::kCpHqdActive, 0)};
  forced.insert(forced.end(), tail.begin(), tail.end());
  CHECK(stuck.gpu.bar.wrote_exactly(forced));

  // Already inactive: no dequeue request.
  Rig idle;
  CHECK(idle.cp.kiq_fini() == GcStatus::kOk);
  CHECK_EQ(idle.gpu.bar.writes_to(gc_byte(gcr::kCpHqdDequeueRequest)).size(), 1);   // only the final 0
}

void test_gfx_ring() {
  Rig rig;
  rig.gpu.bar.poke(gc_byte(gcr::kCpRb0Cntl), 0x00300000);           // MIN_IB_AVAILSZ kept
  rig.gpu.bar.poke(gc_byte(gcr::kCpRbDoorbellControl), 0x80000001); // HIT and BIF_DROP kept as read
  GfxRingParams p;
  p.ring_address = 0x0000004500002000ull & ~0xFFull;
  p.ring_bytes = 64 * 1024;
  p.rptr_address = 0x0000004500100008ull;
  p.wptr_poll_address = 0x0000004500100010ull;
  p.doorbell_dword = doorbell_dword(doorbell_indices(Chip::kVega10).gfx_ring0);
  rig.gpu.bar.clear_log();
  CHECK(rig.cp.gfx_ring_start(p) == GcStatus::kOk);
  const uint32_t cntl = 0x00300000u | 13u | (11u << 8);   // log2(65536 / 8) = 13
  const std::vector<Write> expected = {
      w(gcr::kCpRbWptrDelay, 0),
      w(gcr::kCpRbVmid, 0),
      w(gcr::kCpRb0Cntl, cntl),
      w(gcr::kCpRb0Wptr, 0),
      w(gcr::kCpRb0WptrHi, 0),
      w(gcr::kCpRb0RptrAddr, 0x00100008u),
      w(gcr::kCpRb0RptrAddrHi, 0x45),
      w(gcr::kCpRbWptrPollAddrLo, 0x00100010u),
      w(gcr::kCpRbWptrPollAddrHi, 0x45),
      w(gcr::kCpRb0Cntl, cntl),
      w(gcr::kCpRb0Base, static_cast<uint32_t>(p.ring_address >> 8)),
      w(gcr::kCpRb0BaseHi, static_cast<uint32_t>(p.ring_address >> 40)),
      w(gcr::kCpRbDoorbellControl, 0x80000001u | (p.doorbell_dword << 2) | (1u << 30)),
      w(gcr::kCpRbDoorbellRangeLower, p.doorbell_dword << 2),
      w(gcr::kCpRbDoorbellRangeUpper, 0x0FFFFFFCu),
  };
  const bool exact = rig.gpu.bar.wrote_exactly(expected);
  if (!exact) rig.gpu.bar.dump_writes();
  CHECK(exact);
  CHECK(rig.time.total_delay_us() >= 1000);

  // Without a doorbell the enable is cleared.
  p.use_doorbell = false;
  rig.gpu.bar.poke(gc_byte(gcr::kCpRbDoorbellControl), 0x40000000);
  CHECK(rig.cp.gfx_ring_start(p) == GcStatus::kOk);
  CHECK_EQ(rig.gpu.bar.peek(gc_byte(gcr::kCpRbDoorbellControl)), 0);

  // Refusals: no graphics pipe, bad sizes and alignments; nothing written.
  Rig arcturus(Chip::kArcturus);
  CHECK(arcturus.cp.gfx_ring_start(p) == GcStatus::kBadArgument);
  CHECK_EQ(arcturus.gpu.bar.write_count(), 0);
  rig.gpu.bar.clear_log();
  GfxRingParams bad = p;
  bad.ring_bytes = 3000;
  CHECK(rig.cp.gfx_ring_start(bad) == GcStatus::kBadArgument);
  bad = p;
  bad.ring_address += 4;
  CHECK(rig.cp.gfx_ring_start(bad) == GcStatus::kBadArgument);
  bad = p;
  bad.rptr_address += 2;
  CHECK(rig.cp.gfx_ring_start(bad) == GcStatus::kBadArgument);
  bad = p;
  bad.ring_bytes = 1u << 31;   // the largest ring: RB_BUFSZ 28
  CHECK(rig.cp.gfx_ring_start(bad) == GcStatus::kOk);
  rig.gpu.bar.clear_log();
  bad = p;
  bad.wptr_poll_address = 1ull << 48;
  CHECK(rig.cp.gfx_ring_start(bad) == GcStatus::kBadArgument);
  CHECK_EQ(rig.gpu.bar.write_count(), 0);
}

// The KIQ ring, its write-back memory, fences and AmdgpuCore's KIQ on the model.
struct KiqRig {
  static constexpr uint64_t kWritebackGpu = 0x100000;
  static constexpr uint64_t kRingGpu = 0x200000;
  explicit KiqRig(Rig& rig)
      : kiq_doorbell(doorbell_dword(doorbell_indices(Chip::kVega10).kiq)),
        model(rig.gpu.bar, kiq_doorbell),
        writeback_words(core::AmdCoreWriteback::kWords, 0),
        ring_words(1024, 0),
        writeback(ArrayView<uint32_t>(writeback_words.data(), writeback_words.size()), kWritebackGpu),
        ring(config(kiq_doorbell), ArrayView<uint32_t>(ring_words.data(), ring_words.size()), kRingGpu, writeback, rig.mmio,
             &model.doorbells) {
    ok = ring.init() == core::RingError::kNone;
    model.attach(ring_words.data(), static_cast<uint32_t>(ring_words.size()), writeback_words.data(),
                 static_cast<uint32_t>(writeback_words.size()), kWritebackGpu, ring.rptr_slot());
    fences.emplace(writeback, ring.fence_slot(), core::ring_defaults(core::RingType::kKiq).hw_submissions, rig.time);
    kiq.emplace(ring, *fences, core::CpGeneration::kGfx9, rig.time);
  }
  static core::RingConfig config(uint32_t doorbell) {
    core::RingConfig c;
    c.type = core::RingType::kKiq;
    c.wptr_64 = true;
    c.use_doorbell = true;
    c.doorbell_slot = doorbell;
    c.doorbell_64 = true;
    return c;
  }
  uint32_t kiq_doorbell;
  FakeAmdGfx9Kiq model;
  std::vector<uint32_t> writeback_words, ring_words;
  core::AmdCoreWriteback writeback;
  core::AmdCoreRing ring;
  Optional<core::AmdCoreFences> fences;
  Optional<core::AmdCoreKiq> kiq;
  bool ok = false;
};

void test_map_queues() {
  Rig rig;
  KiqRig k(rig);
  CHECK(k.ok);
  const DoorbellIndices doorbells = doorbell_indices(Chip::kVega10);
  KernelQueue queues[2];
  for (uint32_t i = 0; i < 2; ++i) {
    queues[i].place = kernel_compute_queue(i);
    queues[i].doorbell_dword = doorbell_dword(doorbells.mec_ring0 + i);
    queues[i].mqd_address = 0x0000001200004000ull + 0x1000 * i;
    queues[i].wptr_poll_address = KiqRig::kWritebackGpu + 0x100 + 8 * i;
  }
  CHECK(AmdGfx9Cp::map_kernel_queues(*k.kiq, ArrayView<const KernelQueue>(queues, 2), 0x0000000ABCDE0000ull) == core::KiqStatus::kOk);
  const auto packets = k.model.packets();
  CHECK_EQ(packets.size(), 3);
  if (packets.size() == 3) {
    // SET_RESOURCES: queue mask of MEC1 pipes 0 and 1 queue 0, the cleaner shader address >> 8; OAC mask and GDS heap 0.
    CHECK_EQ(packets[0].size(), 8);
    CHECK_EQ((packets[0][0] >> 8) & 0xFF, 0xA0);
    CHECK_EQ(packets[0][1] & 0xE000FFFFu, 0);   // VMID_MASK 0, QUEUE_TYPE 0
    CHECK_EQ(packets[0][2], 0x00000101u);
    CHECK_EQ(packets[0][3], 0);
    CHECK_EQ(packets[0][4], 0x0ABCDE00u);
    CHECK_EQ(packets[0][5], 0);
    CHECK_EQ(packets[0][6], 0);
    CHECK_EQ(packets[0][7], 0);
    for (uint32_t i = 0; i < 2; ++i) {
      const std::vector<uint32_t>& m = packets[1 + i];
      CHECK_EQ(m.size(), 7);
      CHECK_EQ((m[0] >> 8) & 0xFF, 0xA2);
      CHECK_EQ((m[1] >> 13) & 7, queues[i].place.queue);
      CHECK_EQ((m[1] >> 16) & 3, queues[i].place.pipe);
      CHECK_EQ((m[1] >> 18) & 3, 0);           // ME 0 = MEC1
      CHECK_EQ((m[1] >> 26) & 7, 0);           // compute
      CHECK_EQ((m[1] >> 29) & 7, 1);           // one queue
      CHECK_EQ((m[1] >> 8) & 0xF, 0);          // VMID 0
      CHECK_EQ(m[2], queues[i].doorbell_dword << 2);
      CHECK_EQ(m[3], static_cast<uint32_t>(queues[i].mqd_address));
      CHECK_EQ(m[4], static_cast<uint32_t>(queues[i].mqd_address >> 32));
      CHECK_EQ(m[5], static_cast<uint32_t>(queues[i].wptr_poll_address));
    }
  }
  CHECK_EQ(k.model.violations(), 0);

  // Refused requests put nothing on the ring.
  CHECK(AmdGfx9Cp::map_kernel_queues(*k.kiq, {}, 0) == core::KiqStatus::kBadRequest);
  KernelQueue nine[9];
  CHECK(AmdGfx9Cp::map_kernel_queues(*k.kiq, ArrayView<const KernelQueue>(nine, 9), 0) == core::KiqStatus::kBadRequest);
  KernelQueue wrong = queues[0];
  wrong.place.me = 0;
  CHECK(AmdGfx9Cp::map_kernel_queues(*k.kiq, ArrayView<const KernelQueue>(&wrong, 1), 0) == core::KiqStatus::kBadRequest);
  CHECK(AmdGfx9Cp::map_kernel_queues(*k.kiq, ArrayView<const KernelQueue>(queues, 1), 0x123) == core::KiqStatus::kBadRequest);
  CHECK_EQ(k.model.packets().size(), 3);

  // A hung KIQ: the fence never comes.
  k.model.set_hung(true);
  const uint64_t before = rig.time.total_delay_us();
  CHECK(AmdGfx9Cp::map_kernel_queues(*k.kiq, ArrayView<const KernelQueue>(queues, 1), 0) == core::KiqStatus::kTimeout);
  CHECK(rig.time.total_delay_us() - before >= core::AmdCoreKiq::kPollUs);
  // A ring that is not ready.
  k.ring.set_ready(false);
  CHECK(AmdGfx9Cp::map_kernel_queues(*k.kiq, ArrayView<const KernelQueue>(queues, 1), 0) == core::KiqStatus::kNotReady);
}

void test_reset_and_recovery() {
  Rig rig;
  KiqRig k(rig);
  preset_queue_registers(rig.gpu);
  rig.gpu.bar.poke(gc_byte(gcr::kRlcCntl), 1);   // the RLC runs: safe mode is used
  const DoorbellIndices doorbells = doorbell_indices(Chip::kVega10);
  KernelQueue queue;
  queue.place = kernel_compute_queue(2);
  queue.doorbell_dword = doorbell_dword(doorbells.mec_ring0 + 2);
  MqdParams p = params(queue.doorbell_dword);
  queue.mqd_address = p.mqd_address;
  queue.wptr_poll_address = p.wptr_poll_address;
  // The CP drops the queue when the KIQ resets it.
  rig.gpu.bar.poke(gc_byte(gcr::kCpHqdActive), 1);
  std::vector<std::string> order;
  k.model.queue_hook = [&rig, &order](const std::vector<uint32_t>& packet) {
    const uint32_t opcode = (packet[0] >> 8) & 0xFF;
    order.push_back(opcode == 0xA3 ? "unmap" : "map");
    if (opcode == 0xA3 && (packet[1] & 3) == 1) rig.gpu.bar.poke(gc_byte(gcr::kCpHqdActive), 0);
  };
  std::vector<uint32_t> allocation(alloc::kWords, 0x77), ring(512, 3);
  CHECK(rig.cp.reset_compute_queue(*k.kiq, queue, p, ArrayView<uint32_t>(allocation.data(), allocation.size()),
                                   ArrayView<uint32_t>(ring.data(), ring.size())) == AmdGfx9Cp::ResetResult::kOk);
  CHECK(order == (std::vector<std::string>{"unmap", "map"}));
  check_mqd(ArrayView<const uint32_t>(allocation.data(), allocation.size()), p, false, false);
  CHECK_EQ(ring[100], 0xFFFF1000u);
  const auto packets = k.model.packets();
  CHECK(packets.size() == 2 && packets[0][2] == queue.doorbell_dword << 2 && (packets[0][1] & 3) == 1);
  CHECK_EQ(rig.gc.safe_mode_depth(), 0);
  CHECK(rig.gpu.bar.wrote_in_order({w(gcr::kGrbmGfxCntl, grbm_gfx_cntl_value(1, 2, 0, 0)), w(gcr::kGrbmGfxCntl, 0)}));

  // A queue that stays active: nothing is mapped, safe mode is left, the MQD is untouched.
  rig.gpu.bar.poke(gc_byte(gcr::kCpHqdActive), 1);
  k.model.queue_hook = nullptr;
  std::vector<uint32_t> untouched(alloc::kWords, 0x99);
  CHECK(rig.cp.reset_compute_queue(*k.kiq, queue, p, ArrayView<uint32_t>(untouched.data(), untouched.size()), {}) ==
        AmdGfx9Cp::ResetResult::kStillActive);
  CHECK_EQ(untouched[0], 0x99);
  CHECK_EQ(k.model.packets().size(), 3);   // only the unmap
  CHECK_EQ(rig.gc.safe_mode_depth(), 0);
  CHECK_EQ(rig.gpu.bar.writes_to(gc_byte(gcr::kGrbmGfxCntl)).back(), 0);
  // Mismatched queue and parameters, the KIQ itself as the queue.
  MqdParams other = p;
  other.mqd_address += 0x1000;
  CHECK(rig.cp.reset_compute_queue(*k.kiq, queue, other, ArrayView<uint32_t>(untouched.data(), untouched.size()), {}) ==
        AmdGfx9Cp::ResetResult::kBadArgument);
  KernelQueue kiq_queue = queue;
  kiq_queue.place = kKiqQueue;
  CHECK(rig.cp.reset_compute_queue(*k.kiq, kiq_queue, p, ArrayView<uint32_t>(untouched.data(), untouched.size()), {}) ==
        AmdGfx9Cp::ResetResult::kBadArgument);
  // A hung KIQ fails the unmap.
  k.model.set_hung(true);
  CHECK(rig.cp.reset_compute_queue(*k.kiq, queue, p, ArrayView<uint32_t>(untouched.data(), untouched.size()), {}) ==
        AmdGfx9Cp::ResetResult::kKiqFailed);
  k.model.set_hung(false);

  // 10.8 graphics VMID reset, step 1: the register write goes through the KIQ.
  CHECK(rig.cp.request_vmid_reset(*k.kiq, 5) == core::KiqStatus::kOk);
  CHECK_EQ(rig.gpu.bar.peek(gc_byte(gcr::kCpVmidReset)), 1u << 5);
  CHECK(rig.cp.request_vmid_reset(*k.kiq, 16) == core::KiqStatus::kBadRequest);
  CHECK_EQ(k.model.violations(), 0);

  // Soft recovery in safe mode.
  rig.gpu.bar.clear_log();
  CHECK(rig.cp.soft_recovery(7) == GcStatus::kOk);
  const uint64_t sq_cmd = gc_byte(gcr::kSqCmd);
  CHECK_EQ(rig.gpu.bar.peek(sq_cmd), 3u | (1u << 4) | (1u << 7) | (7u << 28));
  const std::vector<uint64_t> safe = rig.gpu.bar.writes_to(gc_byte(gcr::kRlcSafeMode));
  CHECK(safe.size() == 2 && (safe[0] & 1) == 1 && (safe[1] & 1) == 1);
  CHECK(rig.cp.soft_recovery(0) == GcStatus::kBadArgument);
  CHECK(rig.cp.soft_recovery(16) == GcStatus::kBadArgument);
  rig.gpu.set_rlc_deaf(true);
  rig.gpu.bar.clear_log();
  CHECK(rig.cp.soft_recovery(7) == GcStatus::kTimeout);
  CHECK(rig.gpu.bar.writes_to(sq_cmd).empty());
}

void test_wave_limit() {
  Rig rig;
  uint32_t ib[64] = {};
  core::AmdCorePm4Writer writer(ArrayView<uint32_t>(ib, 64), core::CpGeneration::kGfx9);
  CHECK(rig.cp.emit_wave_limit(writer, 2, true));
  CHECK_EQ(writer.written(), kWaveLimitWords);
  uint32_t gfx = 0, cs[4] = {};
  CHECK(rig.gc.gc_word(gcr::kSpiWclPipePercentGfx, &gfx));
  const hardware::amd_gfx9::reg::Reg cs_regs[4] = {gcr::kSpiWclPipePercentCs0, gcr::kSpiWclPipePercentCs1, gcr::kSpiWclPipePercentCs2,
                                                    gcr::kSpiWclPipePercentCs3};
  for (uint32_t i = 0; i < 4; ++i) CHECK(rig.gc.gc_word(cs_regs[i], &cs[i]));
  // Four WRITE_DATA packets: register, then the value; graphics first, then every pipe but 2.
  const uint32_t expected_regs[4] = {gfx, cs[0], cs[1], cs[3]};
  for (uint32_t i = 0; i < 4; ++i) {
    CHECK_EQ((ib[5 * i] >> 8) & 0xFF, 0x37);
    CHECK_EQ((ib[5 * i + 1] >> 8) & 0xF, 0);   // register destination
    CHECK_EQ(ib[5 * i + 1] & (1u << 20), 1u << 20);
    CHECK_EQ(ib[5 * i + 2], expected_regs[i]);
    CHECK_EQ(ib[5 * i + 4], i == 0 ? 0x1Fu : 1u);
  }
  core::AmdCorePm4Writer restore(ArrayView<uint32_t>(ib, 64), core::CpGeneration::kGfx9);
  CHECK(rig.cp.emit_wave_limit(restore, 0, false));
  CHECK_EQ(ib[4], 0x07FFFFFFu);
  CHECK_EQ(ib[7], cs[1]);
  CHECK_EQ(ib[9], 0x7Fu);
  core::AmdCorePm4Writer refused(ArrayView<uint32_t>(ib, 64), core::CpGeneration::kGfx9);
  CHECK(!rig.cp.emit_wave_limit(refused, 4, true));
  CHECK(!refused.ok());
  uint32_t small[8] = {};
  core::AmdCorePm4Writer short_ib(ArrayView<uint32_t>(small, 8), core::CpGeneration::kGfx9);
  CHECK(!rig.cp.emit_wave_limit(short_ib, 0, true));
}

void test_virtual_function() {
  // On a VF every HQD write of 10.6 goes through the RLCG path (6.2); CP_PQ_WPTR_POLL_CNTL, the MEC doorbell range and CP_PQ_STATUS are
  // plain MMIO.
  FakeAmdGfx9Gpu gpu;
  drivertest::FakeDriverTime time;
  core::AmdCoreMmio mmio(gpu.bar, time);
  const Bases b = bases(Chip::kVega10);
  core::RlcgRegisters regs;
  CHECK(core::rlcg_registers(core::IpVersion{9, 0, 1, 0, 0}, ArrayView<const uint32_t>(b.gc, 2), &regs));
  const uint64_t scratch1 = 4ull * regs.scratch1;
  std::vector<uint32_t> through_rlc;
  gpu.bar.define(4ull * regs.spare_int).on_write([&](uint64_t) {
    through_rlc.push_back(static_cast<uint32_t>(gpu.bar.peek(scratch1) & 0xFFFFF));
    gpu.bar.poke(scratch1, gpu.bar.peek(scratch1) & ~0xFFFFFull);
  });
  core::AmdCoreRlcg rlcg(mmio, regs);
  AmdGfx9Gc gc(mmio, Chip::kVega10, b, &rlcg);
  AmdGfx9Cp cp(gc);
  const DoorbellIndices doorbells = doorbell_indices(Chip::kVega10);
  MecDoorbellRange range;
  range.kiq_doorbell = doorbells.kiq;
  range.user_queue_end = doorbells.user_queue_end;
  std::vector<uint32_t> allocation(alloc::kWords, 0);
  CHECK(cp.kiq_init(params(doorbell_dword(doorbells.kiq)), range, MqdMode::kFresh, ArrayView<uint32_t>(allocation.data(), allocation.size()),
                    {}, {}) == GcStatus::kOk);
  // RLC_CP_SCHEDULERS + 4 (step 3.2) + 10 (step 3.4) + 6 (step 3.6) writes.
  CHECK_EQ(through_rlc.size(), 21);
  uint32_t word = 0;
  CHECK(gc.gc_word(gcr::kRlcCpSchedulers, &word));
  CHECK(!through_rlc.empty() && through_rlc[0] == word);
  CHECK(gc.gc_word(gcr::kCpHqdActive, &word));
  CHECK(!through_rlc.empty() && through_rlc.back() == word);
  through_rlc.clear();
  CHECK(cp.kiq_fini() == GcStatus::kOk);
  CHECK_EQ(through_rlc.size(), 9);
  // A refusal stops the bring-up and is reported.
  gpu.bar.define(4ull * regs.spare_int).on_write([&gpu, scratch1](uint64_t) { gpu.bar.poke(scratch1, 0x01000000u); });
  CHECK(cp.kiq_init(params(doorbell_dword(doorbells.kiq)), range, MqdMode::kFresh, ArrayView<uint32_t>(allocation.data(), allocation.size()),
                    {}, {}) == GcStatus::kRlcRefused);
}

void test_threads() {
  // Several threads building MQDs of different queues at once: each MQD's "reg" fields come from its own queue's registers (the model
  // banks CP_HQD_PQ_CONTROL by the GRBM_GFX_CNTL selection), and the selection is restored at the end.
  Rig rig;
  preset_queue_registers(rig.gpu);
  rig.gpu.bar.define(gc_byte(gcr::kCpHqdPqControl)).on_read([&rig](uint64_t) -> uint64_t {
    const uint32_t cntl = static_cast<uint32_t>(rig.gpu.bar.peek(gc_byte(gcr::kGrbmGfxCntl)));
    return uint64_t{(cntl & 3) | ((cntl >> 8) & 7) << 2} << 20;   // pipe and queue mirrored into bits 20-24
  });
  std::vector<std::thread> threads;
  int mismatches = 0;
  std::mutex mutex;
  for (uint32_t t = 0; t < 4; ++t) {
    threads.emplace_back([&rig, &mismatches, &mutex, t]() {
      std::vector<uint32_t> allocation(alloc::kWords, 0);
      for (uint32_t i = 0; i < 50; ++i) {
        const QueuePlace place{1, t, i % 8};
        if (rig.cp.init_mqd(place, params(0x30 + t), MqdMode::kFresh, ArrayView<uint32_t>(allocation.data(), allocation.size()), {}, {}) !=
            GcStatus::kOk) {
          std::lock_guard<std::mutex> guard(mutex);
          ++mismatches;
          continue;
        }
        const uint32_t mirrored = (allocation[mqd::kCpHqdPqControl] >> 20) & 0x1F;
        if (mirrored != (t | (place.queue << 2))) {
          std::lock_guard<std::mutex> guard(mutex);
          ++mismatches;
        }
      }
    });
  }
  for (std::thread& thread : threads) thread.join();
  CHECK_EQ(mismatches, 0);
  CHECK_EQ(rig.gpu.bar.peek(gc_byte(gcr::kGrbmGfxCntl)), 0);
}

}  // namespace

int main() {
  test_layout_and_placement();
  test_mqd();
  test_kiq_init();
  test_kiq_fini();
  test_gfx_ring();
  test_map_queues();
  test_reset_and_recovery();
  test_wave_limit();
  test_virtual_function();
  test_threads();
  if (g_failed) {
    printf("AmdGfx9CpTest: %d failure(s)\n", g_failed);
    return 1;
  }
  printf("AmdGfx9CpTest: all passed\n");
  return 0;
}
