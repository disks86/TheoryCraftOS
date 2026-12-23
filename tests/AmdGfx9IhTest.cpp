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

// Host test of the GFX9 interrupt handler (docs/Hardware/AMD/Vega.md 14.1-14.3, 13.2a PSP register programming) against the register
// BAR model, a doorbell BAR model and write-back memory: the two variants and the rings each chip has, the exact init order and
// IH_RB_CNTL values, the Vega 20 triple enable write and retry CAM, the GPA chicken bit, a VF writing IH_RB_CNTL through the PSP, ring
// processing with doorbells and without, self-interrupts for rings 1 and 2, overflow recovery (and the Vega 20 VF software flag), the VF
// read-pointer re-arm, disable, every init failure undone (slots given back, rings off), and several threads processing at once while
// a producer fills the ring.
#include <stdio.h>
#include <atomic>
#include <thread>
#include <vector>
#include "FakeAmdGfx9Gpu.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Vega/AmdGfx9Ih.hpp"

using namespace hardware::amd_gfx9;
using namespace hardware::amd_gfx9::ih_reg;
using amdgfx9test::FakeAmdGfx9Gpu;
namespace core = hardware::amd_core;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

constexpr uint64_t oss(uint32_t index) { return 4 * (uint64_t{0x10A0} + index); }
constexpr uint64_t nb(uint32_t index) { return 4 * (uint64_t{0x0D20} + index); }

class FakePlatform final : public IAmdGfx9IhPlatform {
 public:
  bool enable_bus_mastering() override {
    ++bus_master_calls;
    return bus_master_ok;
  }
  bool psp_program_register(uint32_t id, uint32_t value) override {
    psp.push_back({id, value});
    if (psp_fail_after >= 0 && static_cast<int>(psp.size()) > psp_fail_after) return false;
    return true;
  }
  bool bus_master_ok = true;
  int bus_master_calls = 0;
  int psp_fail_after = -1;
  std::vector<std::pair<uint32_t, uint32_t>> psp;
};

struct Rig {
  explicit Rig(Chip chip = Chip::kVega10, bool vf = false)
      : chip_(chip), doorbells("doorbells", 0x2000 * 8), wb_memory(core::AmdCoreWriteback::kWords), mmio(gpu.bar, time),
        nbio(mmio, chip, bases(chip), vf), wb(ArrayView<uint32_t>(wb_memory.data(), wb_memory.size()), 0x80000000ull),
        ih(mmio, chip, bases(chip), nbio, wb, &doorbells) {
    for (uint32_t i = 0; i < kIhRingCount; ++i) {
      memory[i].assign(ih_ring_bytes(i) / 4, 0);
      rings[i] = {ArrayView<uint32_t>(memory[i].data(), memory[i].size()), 0x100000000ull + 0x100000ull * i, true};
    }
    config.ih_doorbell_index = doorbell_indices(chip).ih;
    config.virtual_function = vf;
    config.dummy_page_bus_address = 0x7000;
  }
  IhStatus init() { return ih.init(config, ArrayView<const IhRingMemory>(rings, kIhRingCount), platform); }
  // Writes an IV entry at ring `ring` byte `at`.
  void put(uint32_t ring, uint32_t at, uint8_t client, uint8_t source, uint8_t ring_id, uint32_t data0 = 0) {
    uint32_t* w = memory[ring].data() + at / 4;
    w[0] = client | uint32_t{source} << 8 | uint32_t{ring_id} << 16;
    for (int i = 1; i < 8; ++i) w[i] = 0;
    w[4] = data0;
  }
  // The IH wrote ring 0 up to byte `wptr` (write-back slot).
  void set_wptr0(uint32_t wptr) { wb_memory_atomic_store(ih.wptr_writeback_address(), wptr); }
  void wb_memory_atomic_store(uint64_t gpu, uint32_t value) {
    __atomic_store_n(&wb_memory[(gpu - 0x80000000ull) / 4], value, __ATOMIC_RELEASE);
  }
  uint32_t cntl(uint32_t ring) { return static_cast<uint32_t>(gpu.bar.peek(oss(ih_ring_registers(ih.variant(), ring).cntl))); }

  Chip chip_;
  FakeAmdGfx9Gpu gpu;
  drivertest::RegisterModel doorbells;
  drivertest::FakeDriverTime time;
  std::vector<uint32_t> wb_memory;
  core::AmdCoreMmio mmio;
  AmdGfx9Nbio nbio;
  core::AmdCoreWriteback wb;
  AmdGfx9Ih ih;
  FakePlatform platform;
  std::vector<uint32_t> memory[kIhRingCount];
  IhRingMemory rings[kIhRingCount];
  IhConfig config;
};

struct Counter {
  std::atomic<int> calls{0};
  std::atomic<uint32_t> last_data{0};
};
void count_handler(void* context, const core::IvEntry& iv) {
  Counter* c = static_cast<Counter*>(context);
  c->calls.fetch_add(1);
  c->last_data.store(iv.data[0]);
}

void test_variants() {
  CHECK(ih_variant(Chip::kVega10) == IhVariant::kVega10);
  CHECK(ih_variant(Chip::kVega12) == IhVariant::kVega10);
  CHECK(ih_variant(Chip::kRaven) == IhVariant::kVega10);
  CHECK(ih_variant(Chip::kRenoir) == IhVariant::kVega10);   // OSSSYS 4.3.0
  CHECK(ih_variant(Chip::kVega20) == IhVariant::kVega20);
  CHECK(ih_variant(Chip::kArcturus) == IhVariant::kVega20);
  CHECK(ih_variant(Chip::kAldebaran) == IhVariant::kVega20);   // OSSSYS 4.4.0
  for (Chip chip : {Chip::kVega10, Chip::kVega12, Chip::kVega20, Chip::kArcturus, Chip::kAldebaran}) {
    CHECK(ih_ring_present(chip, 1) && ih_ring_present(chip, 2));
  }
  for (Chip chip : {Chip::kRaven, Chip::kPicasso, Chip::kRaven2, Chip::kRenoir, Chip::kGreenSardine}) {
    CHECK(ih_ring_present(chip, 0) && !ih_ring_present(chip, 1) && !ih_ring_present(chip, 2));
  }
  CHECK(!ih_ring_present(Chip::kVega10, 3));
  CHECK(ih_has_retry_cam(Chip::kVega20) && !ih_has_retry_cam(Chip::kVega10));
  const IhRingRegisterIndices v10r1 = ih_ring_registers(IhVariant::kVega10, 1);
  CHECK(v10r1.cntl == 0x88 && v10r1.wptr == 0x8C && v10r1.doorbell_rptr == 0x8F);
  const IhRingRegisterIndices v20r2 = ih_ring_registers(IhVariant::kVega20, 2);
  CHECK(v20r2.cntl == 0x98 && v20r2.base_hi == 0x9A && v20r2.doorbell_rptr == 0x9F);
  CHECK_EQ(ih_ring_doorbell_dword(0xF4, 2), 0x1ECu);
  CHECK_EQ(ih_retry_cam_doorbell_dword(0x178), 0x2F6u);
}

void test_init_vega10() {
  Rig rig;
  CHECK(rig.init() == IhStatus::kOk);
  CHECK(rig.ih.enabled());
  CHECK(rig.ih.soft_ring_enabled());
  CHECK_EQ(rig.platform.bus_master_calls, 1);
  const uint64_t wb = rig.ih.wptr_writeback_address();
  const uint32_t cntl0 = 0x90310120u;    // SIZE 16, WB, OVERFLOW_ENABLE, SNOOP, REARM, MC_SPACE 1, OVERFLOW_CLEAR
  const uint32_t cntl1 = 0x90110314u;    // SIZE 10, FULL_DRAIN
  const uint32_t cntl2 = 0x90110114u;
  CHECK(rig.gpu.bar.wrote_in_order({
      {oss(0x80), kRbGpuTsEnable},           // step 1: disable
      {nb(0xF2), 0x70},                      // step 2: INTERRUPT_CNTL2
      {oss(0x81), 0x01000000},               // ring 0 BASE
      {oss(0x82), 0x00},
      {oss(0x80), cntl0},
      {oss(0x86), static_cast<uint32_t>(wb)},
      {oss(0x85), static_cast<uint32_t>(wb >> 32)},
      {oss(0x84), 0},
      {oss(0x83), 0},
      {oss(0x87), 0x100001E8},
      {oss(0x89), 0x01001000},               // ring 1
      {oss(0x88), cntl1},
      {oss(0x8F), 0x100001EA},
      {oss(0x91), 0x01002000},               // ring 2
      {oss(0x90), cntl2},
      {oss(0x97), 0x100001EC},
      {nb(0x1D2), 0x7A0u | 6u << 16},        // step 5
      {oss(0x80), cntl0 | kRbEnable | kRbGpuTsEnable | kEnableIntr},
      {oss(0x88), cntl1 | kRbEnable | kRbGpuTsEnable},
      {oss(0x90), cntl2 | kRbEnable | kRbGpuTsEnable},
  }));
  // The Vega 10 variant writes each CNTL once to enable; no retry CAM, no chicken bit.
  // (index 0x88 is ring 1's CNTL on this variant, so the retry CAM is checked through its control register.)
  CHECK(rig.gpu.bar.writes_to(oss(kRetryIntCamCntl)).empty());
  CHECK(rig.gpu.bar.writes_to(oss(kChicken)).empty());
  CHECK(rig.platform.psp.empty());
  CHECK_EQ(rig.wb.used(), 4u);   // three read-pointer slots and ring 0's write-pointer slot
}

void test_init_vega20_and_aldebaran() {
  {
    Rig rig(Chip::kVega20);
    CHECK(rig.init() == IhStatus::kOk);
    const uint32_t cntl0 = 0x90310120u;
    const uint32_t enabled = cntl0 | kRbEnable | kRbGpuTsEnable;
    CHECK(rig.gpu.bar.wrote_in_order({
        {nb(0x1D2), (0x178u << 1) << 2 | 8u << 16},
        {oss(kDoorbellRetryCam), 0x100002F6},
        {oss(kRetryIntCamCntl), kRetryIntCamEnable},
        {oss(0x80), enabled & ~kWptrOverflowClear},
        {oss(0x80), enabled | kWptrOverflowClear},
        {oss(0x80), (enabled & ~kWptrOverflowClear) | kEnableIntr},
    }));
    // Ring 1 at the Vega 20 indices, with its own doorbell.
    CHECK_EQ(rig.gpu.bar.peek(oss(0x93)), 0x100002F2u);
    CHECK_EQ(rig.cntl(1) & (kRbEnable | kEnableIntr), kRbEnable);
  }
  {
    Rig rig(Chip::kAldebaran);
    CHECK(rig.init() == IhStatus::kOk);
    CHECK(rig.gpu.bar.writes_to(oss(kRetryIntCamCntlAldebaran)).size() == 1);
    CHECK(rig.gpu.bar.writes_to(oss(kRetryIntCamCntl)).empty());
  }
  {
    // OSSSYS 4.2.1 (Arcturus) with direct firmware loading: the GPA chicken bit.
    Rig rig(Chip::kArcturus);
    rig.config.direct_firmware_load = true;
    CHECK(rig.init() == IhStatus::kOk);
    CHECK_EQ(rig.gpu.bar.peek(oss(kChicken)), kChickenMcSpaceGpaEnable);
  }
}

void test_gpa_and_mc_space() {
  {
    Rig rig(Chip::kRenoir);   // OSSSYS 4.3.0 with bus addresses: GPA chicken bit
    CHECK(rig.init() == IhStatus::kOk);
    CHECK_EQ(rig.gpu.bar.peek(oss(kChicken)), kChickenMcSpaceGpaEnable);
    CHECK_EQ(rig.wb.used(), 2u);   // ring 0 only
    CHECK_EQ(rig.gpu.bar.peek(nb(0x1D2)), 0x7A0u | 2u << 16);
  }
  {
    Rig rig(Chip::kRenoir);
    rig.rings[0].bus_address = false;   // an MC address: MC_SPACE 4, no chicken bit
    CHECK(rig.init() == IhStatus::kOk);
    CHECK(rig.gpu.bar.writes_to(oss(kChicken)).empty());
    CHECK_EQ((rig.cntl(0) & kMcSpaceMask) >> kMcSpaceShift, kMcSpaceMcAddress);
  }
  {
    Rig rig(Chip::kRaven);
    rig.config.msi = false;   // no RPTR_REARM
    CHECK(rig.init() == IhStatus::kOk);
    CHECK_EQ(rig.cntl(0) & kRptrRearm, 0u);
    CHECK(rig.gpu.bar.writes_to(oss(kChicken)).empty());   // OSSSYS 4.1: no GPA step
  }
}

void test_virtual_function() {
  {
    Rig rig(Chip::kVega10, true);
    CHECK(rig.init() == IhStatus::kOk);
    // Every IH_RB_CNTL* write went to the PSP: disable (3), program (3), enable (3).
    CHECK(rig.platform.psp.size() == 9);
    CHECK(rig.gpu.bar.writes_to(oss(0x80)).empty());
    CHECK(rig.gpu.bar.writes_to(oss(0x88)).empty());
    CHECK(rig.platform.psp[0].first == kPspRegIhRbCntl && rig.platform.psp[1].first == kPspRegIhRbCntlRing1 &&
          rig.platform.psp[2].first == kPspRegIhRbCntlRing2);
    CHECK((rig.platform.psp[6].second & (kRbEnable | kEnableIntr)) == (kRbEnable | kEnableIntr));
    CHECK(rig.gpu.bar.writes_to(nb(0x1D2)).empty());   // the IH doorbell range is the host's
  }
  {
    Rig rig(Chip::kVega20, true);
    rig.config.ih_registers_indirect = false;   // the host lets the VF write them
    CHECK(rig.init() == IhStatus::kOk);
    CHECK(rig.platform.psp.empty());
    CHECK(!rig.gpu.bar.writes_to(oss(0x80)).empty());
  }
  {
    // The PSP refuses during programming: kPspFailed, everything undone.
    Rig rig(Chip::kVega10, true);
    rig.platform.psp_fail_after = 4;
    CHECK(rig.init() == IhStatus::kPspFailed);
    CHECK(!rig.ih.enabled());
    CHECK_EQ(rig.wb.used(), 0u);
  }
}

void test_processing() {
  Rig rig;
  core::AmdCoreIrqTable table;
  Counter counter;
  CHECK(table.add(0x14, 181, &count_handler, &counter));
  table.seal();
  CHECK(rig.init() == IhStatus::kOk);
  CHECK(!rig.ih.pending());
  for (uint32_t i = 0; i < 3; ++i) rig.put(0, i * 32, 0x14, 181, 0, 100 + i);
  rig.set_wptr0(96);
  CHECK(rig.ih.pending());
  rig.doorbells.clear_log();
  CHECK_EQ(rig.ih.process_all(table), 3u);
  CHECK_EQ(counter.calls.load(), 3);
  CHECK_EQ(counter.last_data.load(), 102u);
  CHECK_EQ(rig.ih.read_pointer(0), 96u);
  CHECK(!rig.ih.pending());
  CHECK(rig.doorbells.wrote_exactly({{0x1E8 * 4, 96}}));
  // An entry nobody handles is counted.
  rig.put(0, 96, 0x14, 183, 0);
  rig.set_wptr0(128);
  CHECK_EQ(rig.ih.process_all(table), 1u);
  CHECK_EQ(rig.ih.unhandled(), 1u);

  // Without doorbells the read pointer goes to IH_RB_RPTR.
  Rig plain;
  plain.config.use_doorbells = false;
  CHECK(plain.init() == IhStatus::kOk);
  CHECK_EQ(plain.gpu.bar.peek(oss(0x87)), 0u);   // DOORBELL_RPTR disabled
  CHECK_EQ(plain.gpu.bar.peek(nb(0x1D2)) & (0x1Fu << 16), 0u);
  plain.put(0, 0, 0x14, 181, 0);
  plain.set_wptr0(32);
  plain.gpu.bar.clear_log();
  CHECK_EQ(plain.ih.process_all(table), 1u);
  CHECK(plain.gpu.bar.writes_to(oss(0x83)) == std::vector<uint64_t>{32});
  CHECK(plain.doorbells.writes().empty());
}

void test_self_interrupt() {
  Rig rig;
  core::AmdCoreIrqTable table;
  Counter counter;
  CHECK(table.add(0x1B, 1, &count_handler, &counter));   // a retry fault on ring 1
  table.seal();
  CHECK(rig.init() == IhStatus::kOk);
  rig.put(0, 0, 0x00, 0, 1);              // "ring 1 has entries"
  rig.put(1, 0, 0x1B, 1, 0, 0xABC);
  rig.gpu.bar.poke(oss(0x8C), 32);        // ring 1's write pointer is read from its register
  rig.set_wptr0(32);
  rig.doorbells.clear_log();
  CHECK_EQ(rig.ih.process_all(table), 2u);
  CHECK_EQ(counter.calls.load(), 1);
  CHECK_EQ(counter.last_data.load(), 0xABCu);
  CHECK_EQ(rig.ih.read_pointer(1), 32u);
  CHECK(rig.doorbells.wrote_exactly({{0x1E8 * 4, 32}, {0x1EA * 4, 32}}));
  CHECK_EQ(rig.ih.unhandled(), 0u);
}

void test_overflow() {
  Rig rig;
  core::AmdCoreIrqTable table;
  table.seal();
  CHECK(rig.init() == IhStatus::kOk);
  // The IH wrapped: the write pointer has RB_OVERFLOW; the pulse of WPTR_OVERFLOW_CLEAR clears it (model).
  const uint64_t cntl = oss(0x80);
  rig.gpu.bar.define(cntl).on_write([&rig](uint64_t v) {
    if (v & kWptrOverflowClear) {
      rig.gpu.bar.poke(oss(0x84), rig.gpu.bar.peek(oss(0x84)) & ~uint64_t{kRbOverflow});
      rig.set_wptr0(static_cast<uint32_t>(rig.gpu.bar.peek(oss(0x84))));
    }
  });
  rig.gpu.bar.poke(oss(0x84), 0x40 | kRbOverflow);
  rig.set_wptr0(0x40 | kRbOverflow);
  rig.gpu.bar.clear_log();
  const uint32_t handled = rig.ih.process_all(table);
  CHECK_EQ(rig.ih.overflows(0), 1u);
  // The oldest entry (at 0x40) was skipped: processing ran from 0x60 round to 0x40.
  CHECK_EQ(handled, kIhRing0Bytes / 32 - 1);
  CHECK_EQ(rig.ih.read_pointer(0), 0x40u);
  const std::vector<uint64_t> writes = rig.gpu.bar.writes_to(cntl);
  CHECK(writes.size() == 2 && (writes[0] & kWptrOverflowClear) && !(writes[1] & kWptrOverflowClear));

  // Vega 20 variant on a VF: flagged in software, no pulse, the read pointer stays.
  Rig vf(Chip::kVega20, true);
  vf.config.ih_registers_indirect = false;
  CHECK(vf.init() == IhStatus::kOk);
  vf.gpu.bar.poke(oss(0x84), 0x20 | kRbOverflow);
  vf.set_wptr0(0x20 | kRbOverflow);
  vf.gpu.bar.clear_log();
  CHECK_EQ(vf.ih.process_all(table), 1u);
  CHECK(vf.ih.overflowed_in_software(0));
  CHECK_EQ(vf.ih.overflows(0), 0u);
  CHECK(vf.gpu.bar.writes_to(oss(0x80)).empty());
}

void test_vf_rearm() {
  core::AmdCoreIrqTable table;
  table.seal();
  {
    // IH_RB_RPTR keeps reading an old in-range value: the doorbell is written again, 10 more times at most.
    Rig rig(Chip::kVega10, true);
    CHECK(rig.init() == IhStatus::kOk);
    rig.put(0, 0, 0x14, 181, 0);
    rig.set_wptr0(32);
    rig.doorbells.clear_log();
    rig.gpu.bar.define(oss(0x83)).script({0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0});
    CHECK_EQ(rig.ih.process_all(table), 1u);
    CHECK_EQ(rig.doorbells.writes().size(), 11u);
  }
  {
    // The register shows the new value after one retry.
    Rig rig(Chip::kVega10, true);
    CHECK(rig.init() == IhStatus::kOk);
    rig.put(0, 0, 0x14, 181, 0);
    rig.set_wptr0(32);
    rig.doorbells.clear_log();
    rig.gpu.bar.define(oss(0x83)).script({0, 32});
    CHECK_EQ(rig.ih.process_all(table), 1u);
    CHECK_EQ(rig.doorbells.writes().size(), 2u);
  }
  {
    // A value outside the ring stops the retries.
    Rig rig(Chip::kVega10, true);
    CHECK(rig.init() == IhStatus::kOk);
    rig.put(0, 0, 0x14, 181, 0);
    rig.set_wptr0(32);
    rig.doorbells.clear_log();
    rig.gpu.bar.define(oss(0x83)).script({0xFFFFFFFFu});
    CHECK_EQ(rig.ih.process_all(table), 1u);
    CHECK_EQ(rig.doorbells.writes().size(), 1u);
  }
}

void test_disable() {
  Rig rig;
  CHECK(rig.init() == IhStatus::kOk);
  rig.gpu.bar.clear_log();
  const uint64_t delay_before = rig.time.total_delay_us();
  CHECK(rig.ih.disable() == IhStatus::kOk);
  CHECK(!rig.ih.enabled());
  CHECK_EQ(rig.cntl(0) & (kRbEnable | kEnableIntr), 0u);
  CHECK_EQ(rig.cntl(0) & kRbGpuTsEnable, kRbGpuTsEnable);
  CHECK_EQ(rig.cntl(2) & kRbEnable, 0u);
  CHECK(rig.gpu.bar.wrote_in_order({{oss(0x80), rig.cntl(0)}, {oss(0x83), 0}, {oss(0x84), 0}}));
  CHECK(rig.time.total_delay_us() - delay_before >= kIhDisableWaitUs);
  core::AmdCoreIrqTable table;
  table.seal();
  CHECK_EQ(rig.ih.process_all(table), 0u);   // nothing processed while disabled
}

void test_init_failures() {
  {
    Rig rig;
    rig.platform.bus_master_ok = false;
    CHECK(rig.init() == IhStatus::kBusMaster);
    CHECK(!rig.ih.enabled());
    CHECK_EQ(rig.cntl(0) & kRbEnable, 0u);
    CHECK_EQ(rig.gpu.bar.peek(nb(0x1D2)) & (0x1Fu << 16), 0u);   // the IH doorbell range is off again
    CHECK_EQ(rig.wb.used(), 0u);
    rig.platform.bus_master_ok = true;
    CHECK(rig.init() == IhStatus::kOk);   // and a later init works
  }
  {
    Rig rig;
    rig.rings[1].memory = rig.rings[1].memory.first(8);   // too small
    CHECK(rig.init() == IhStatus::kBadConfig);
    CHECK(rig.gpu.bar.writes().empty());
    CHECK_EQ(rig.wb.used(), 0u);
  }
  {
    Rig rig;
    rig.rings[0].gpu_address = 0x100000080ull;   // not 256-byte aligned
    CHECK(rig.init() == IhStatus::kBadConfig);
    rig.rings[0].gpu_address = uint64_t{1} << 48;
    CHECK(rig.init() == IhStatus::kBadConfig);
    CHECK(rig.gpu.bar.writes().empty());
  }
  {
    Rig rig;
    CHECK(rig.ih.init(rig.config, ArrayView<const IhRingMemory>(rig.rings, 1), rig.platform) == IhStatus::kBadConfig);   // ring 1 missing
    Rig raven(Chip::kRaven);   // ring 0 is all Raven needs
    CHECK(raven.ih.init(raven.config, ArrayView<const IhRingMemory>(raven.rings, 1), raven.platform) == IhStatus::kOk);
  }
  {
    Rig rig;
    rig.config.dummy_page_bus_address = 0x7010;
    CHECK(rig.init() == IhStatus::kBadConfig);
    rig.config.dummy_page_bus_address = uint64_t{1} << 40;
    CHECK(rig.init() == IhStatus::kBadConfig);
    CHECK(rig.gpu.bar.writes().empty());
  }
  {
    // Write-back slots run out at every point: nothing kept.
    for (uint32_t free_slots = 0; free_slots < 4; ++free_slots) {
      Rig rig;
      std::vector<uint32_t> taken;
      while (rig.wb.used() < core::AmdCoreWriteback::kSlots - free_slots) taken.push_back(rig.wb.allocate().value());
      CHECK(rig.init() == IhStatus::kNoWriteback);
      CHECK_EQ(rig.wb.used(), core::AmdCoreWriteback::kSlots - free_slots);
      CHECK(rig.gpu.bar.writes().empty());
    }
  }
  {
    Rig rig;
    rig.config.use_doorbells = true;
    AmdGfx9Ih no_doorbells(rig.mmio, Chip::kVega10, bases(Chip::kVega10), rig.nbio, rig.wb, nullptr);
    CHECK(no_doorbells.init(rig.config, ArrayView<const IhRingMemory>(rig.rings, kIhRingCount), rig.platform) == IhStatus::kBadConfig);
  }
}

void test_threads() {
  Rig rig;
  core::AmdCoreIrqTable table;
  Counter counter;
  CHECK(table.add(0x14, 181, &count_handler, &counter));
  table.seal();
  CHECK(rig.init() == IhStatus::kOk);
  constexpr uint32_t kEntries = 3000;
  std::atomic<bool> done{false};
  std::atomic<uint32_t> handled{0};
  std::vector<std::thread> consumers;
  for (int t = 0; t < 3; ++t) {
    consumers.emplace_back([&] {
      while (!done.load()) handled.fetch_add(rig.ih.process_all(table));
    });
  }
  for (uint32_t i = 0; i < kEntries; ++i) {
    rig.put(0, (i * 32) & (kIhRing0Bytes - 1), 0x14, 181, 0, i);
    rig.set_wptr0(((i + 1) * 32) & (kIhRing0Bytes - 1));
  }
  while (handled.load() < kEntries) std::this_thread::yield();
  done.store(true);
  for (std::thread& t : consumers) t.join();
  CHECK_EQ(handled.load(), kEntries);
  CHECK_EQ(counter.calls.load(), static_cast<int>(kEntries));
  CHECK_EQ(counter.last_data.load(), kEntries - 1);
}

}  // namespace

int main() {
  test_variants();
  test_init_vega10();
  test_init_vega20_and_aldebaran();
  test_gpa_and_mc_space();
  test_virtual_function();
  test_processing();
  test_self_interrupt();
  test_overflow();
  test_vf_rearm();
  test_disable();
  test_init_failures();
  test_threads();
  if (g_failed) {
    printf("AmdGfx9IhTest: %d failure(s)\n", g_failed);
    return 1;
  }
  printf("AmdGfx9IhTest: all passed\n");
  return 0;
}
