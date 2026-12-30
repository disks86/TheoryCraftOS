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

// Host test of the GFX9 engine bring-up (docs/Hardware/AMD/Vega.md 18 steps 3-8 and 10, 7.1-7.12) against the register BAR model
// (FakeAmdGfx9Gpu), the hub invalidation engines (FakeAmdGfx9Hub), the SMN pair (FakeAmdGfx9Smn) and the engine model behind the
// doorbells (FakeAmdGfx9Engines): the order of the blocks, the ring and queue programming the CP and SDMA registers hold afterwards, the
// KIQ packets, every ring test passing on the model, the fini order of 7.12, suspend and resume (MQDs restored), and the failure paths:
// no memory at each allocation, a failed microcode load, a dead graphics ring, KIQ and SDMA engine (each undoing every earlier step), a
// dead compute ring (marked not ready, the bring-up goes on), Arcturus without a graphics ring, Aldebaran stopping at the GMC; and the
// GFXOFF part of step 10 on Raven (15.3, 15.5, 7.7 step 6, 8.4): the CP jump tables in the CP table, RLC_JUMP_TABLE_RESTORE and the
// power-gating parameters, the gate after everything else with GFXOFF allowed last, the ungate with GFXOFF disallowed before any write
// of the fini, the pairs kept over suspend and resume, GFXOFF not permitted, a missing jump table, a gate whose safe mode fails.
#include <stdio.h>
#include <deque>
#include <memory>
#include <vector>
#include "FakeAmdGfx9Engines.hpp"
#include "FakeAmdGfx9Gpu.hpp"
#include "FakeAmdGfx9Hub.hpp"
#include "FakeAmdGfx9Smn.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Vega/AmdGfx9BringUp.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Vega/AmdGfx9ClearState.hpp"

using namespace hardware::amd_gfx9;
using amdgfx9test::FakeAmdGfx9Engines;
using amdgfx9test::FakeAmdGfx9Gpu;
using amdgfx9test::FakeAmdGfx9HubEngine;
using amdgfx9test::FakeAmdGfx9Smn;
using amdgfx9test::gc_byte;
using amdgfx9test::TestAllocator;
namespace core = hardware::amd_core;
namespace gcr = hardware::amd_gfx9::reg::gc;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

// An SMU owner's GFXOFF control: each call with the register-write count of the BAR at that moment.
class FakeGfxoff final : public IGfxoffControl {
 public:
  explicit FakeGfxoff(drivertest::RegisterModel& bar) : bar_(bar) {}
  struct Event {
    bool allow;
    uint64_t at;
  };
  void disallow_gfxoff() override { events.push_back({false, bar_.write_count()}); }
  void allow_gfxoff() override { events.push_back({true, bar_.write_count()}); }
  uint32_t count(bool allow) const {
    uint32_t n = 0;
    for (const Event& e : events) n += e.allow == allow;
    return n;
  }
  std::vector<Event> events;

 private:
  drivertest::RegisterModel& bar_;
};

class FakeSdmaPower final : public ISdmaPowerControl {
 public:
  bool power_up_sdma() override { ++ups; return true; }
  void power_down_sdma() override { ++downs; }
  uint32_t ups = 0, downs = 0;
};

// A CP image with a recognisable jump table: payload word i of engine k is (k << 16) | i; the table is 4 words at word 8 (8.4).
struct CpImage {
  explicit CpImage(uint32_t engine) {
    for (uint32_t i = 0; i < 32; ++i) {
      const uint32_t w = (engine << 16) | i;
      for (uint32_t b = 0; b < 4; ++b) bytes.push_back(static_cast<uint8_t>(w >> (8 * b)));
    }
    firmware.version = 0x100 + engine;
    firmware.jt_offset = 8;
    firmware.jt_size = 4;
    firmware.ucode = ConstByteView(bytes.data(), bytes.size());
  }
  std::vector<uint8_t> bytes;
  GfxFirmware firmware;
};

// GPU-visible memory: host words at made-up GART and bus addresses; allocation `fail_at` (0 = the first) fails.
class TestPlatform final : public IAmdGfx9BringUpPlatform, public IGmcPlatform, public IAmdGfx9IhPlatform {
 public:
  explicit TestPlatform(drivertest::RegisterModel& bar) : bar_(bar) { rlc.version = 1; }

  bool allocate(uint64_t bytes, uint64_t alignment, BringUpBuffer* out) override {
    if (fail_at >= 0 && allocations >= fail_at) return false;
    ++allocations;
    const uint64_t rounded = (bytes + 4095) & ~uint64_t{4095};
    next_ = (next_ + alignment - 1) & ~(alignment - 1);
    Block block;
    block.gpu = next_;
    block.words = std::make_unique<std::vector<uint32_t>>(rounded / 4, 0);
    next_ += rounded + 0x1000;
    out->words = ArrayView<uint32_t>(block.words->data(), block.words->size());
    out->gpu_address = block.gpu;
    out->bus_address = block.gpu + kBusOffset;
    out->handle = ++handles_;
    block.handle = out->handle;
    blocks_.push_back(std::move(block));
    ++live;
    return true;
  }
  void release(BringUpBuffer& buffer) override {
    if (!buffer.valid()) return;
    for (Block& b : blocks_) {
      if (b.handle == buffer.handle && b.words) {
        b.words.reset();
        --live;
      }
    }
    buffer = BringUpBuffer();
  }
  // 8.4: the table stays where the bring-up built it (these GPU addresses are all below 1 TiB); refused on request.
  bool place_cp_table(ArrayView<const uint32_t> table, uint64_t* mc_address) override {
    ++cp_table_placements;
    *mc_address = 0;
    if (refuse_cp_table) return false;
    for (Block& b : blocks_) {
      if (b.words && b.words->data() == table.data()) {
        *mc_address = b.gpu;
        return true;
      }
    }
    return false;
  }
  bool load_microcode(bool resume, MicrocodeState* out) override {
    ++loads;
    load_at = bar_.write_count();
    resumed_load = resume;
    if (!microcode_ok) return false;
    out->psp_loaded = true;
    out->versions.me = 0xA5;
    out->versions.me_feature = 52;
    out->versions.pfp = 0xC0;
    out->versions.pfp_feature = 52;
    out->versions.mec = mec_version;
    out->versions.mec_feature = 52;
    out->sdma_version = 430;     // SDMA 4.0.0 >= 430: page queues (8.3)
    out->rlc = &rlc;
    if (cp_images) {
      out->ce = &ce.firmware;
      out->pfp = &pfp.firmware;
      out->me = &me.firmware;
      out->mec = &mec.firmware;
      out->mec2 = without_mec2 ? nullptr : &mec2.firmware;
    }
    return true;
  }
  GfxoffSetup gfxoff_setup(const MicrocodeState& microcode) override {
    ++setups;
    setup_saw_rlc = microcode.rlc == &rlc;
    return setup;
  }
  void unload_microcode(bool suspend) override { unloads.push_back(suspend); }
  uint32_t cp_table_placements = 0;
  bool refuse_cp_table = false;
  IGmcPlatform& gmc_platform() override { return *this; }
  IAmdGfx9IhPlatform& ih_platform() override { return *this; }

  bool release_legacy_vga() override { return true; }
  bool request_mmhub_power_gating() override { return true; }
  bool umc_init() override { return true; }
  bool enable_bus_mastering() override { return true; }
  bool psp_program_register(uint32_t, uint32_t) override { return true; }

  uint32_t* translate(uint64_t gpu) {
    for (Block& b : blocks_) {
      if (b.words && gpu >= b.gpu && gpu < b.gpu + 4 * b.words->size()) return &(*b.words)[(gpu - b.gpu) / 4];
    }
    return nullptr;
  }

  static constexpr uint64_t kBusOffset = 0x0000000800000000ull;
  int64_t fail_at = -1;
  int64_t allocations = 0;
  int64_t live = 0;
  uint32_t loads = 0;
  uint64_t load_at = 0;
  bool resumed_load = false;
  bool microcode_ok = true;
  uint32_t mec_version = 0x1B0;   // >= 0x193: the combined write-then-wait on the KIQ (8.3, GC 9.0.1)
  std::vector<bool> unloads;
  RlcFirmware rlc;
  bool cp_images = false, without_mec2 = false;
  CpImage ce{1}, pfp{2}, me{3}, mec{4}, mec2{5};
  GfxoffSetup setup;
  uint32_t setups = 0;
  bool setup_saw_rlc = false;

 private:
  struct Block {
    uint64_t gpu = 0;
    uint32_t handle = 0;
    std::unique_ptr<std::vector<uint32_t>> words;
  };
  drivertest::RegisterModel& bar_;
  std::deque<Block> blocks_;
  uint64_t next_ = 0x0000000040000000ull;
  uint32_t handles_ = 0;
};

uint64_t hub_word(Chip chip, HubId id, hardware::amd_core::reg::Reg r) {
  const Bases b = bases(chip);
  const uint32_t* base = id == HubId::kGfx ? b.gc : b.mmhub;
  const uint32_t stride = (id == HubId::kMm1) ? 0x3000 : 0;
  return uint64_t{base[r.segment]} + r.offset + stride;
}

struct Rig {
  explicit Rig(Chip chip = Chip::kVega10)
      : chip(chip),
        smn(gpu.bar),
        mmio(gpu.bar, time),
        gc(mmio, chip, bases(chip)),
        nbio(mmio, chip, bases(chip), false),
        gmc(mmio, chip, 0, bases(chip), false),
        engines(gpu.bar, gc_byte(gcr::kCpMeCntl), gc_byte(gcr::kCpMecCntl)),
        platform(gpu.bar),
        gfxoff(gpu.bar),
        bring_up(allocator, mmio, gc, nbio, gmc, &engines.doorbells, platform, chip_info(chip).apu ? &sdma_power : nullptr) {
    for (uint32_t i = 0; i < gmc.hub_count(); ++i) {
      const HubId id = static_cast<HubId>(i);
      const hub::Layout* L = hub_layout(chip, id);
      if (!L) continue;
      hubs[i] = std::make_unique<FakeAmdGfx9HubEngine>(gpu.bar, hub_word(chip, id, L->inv_sem) + 17, hub_word(chip, id, L->inv_req) + 17,
                                                       hub_word(chip, id, L->inv_ack) + 17, hub_uses_semaphore(chip, id, false));
    }
    // The selected HQD leaves the active state when a dequeue is requested (10.6 step 3.1, 7.12 step 4).
    gpu.bar.define(gc_byte(gcr::kCpHqdDequeueRequest)).on_write([this](uint64_t v) {
      if (v & 3) gpu.bar.poke(gc_byte(gcr::kCpHqdActive), 0);
    });
    engines.translate = [this](uint64_t gpu_address) { return platform.translate(gpu_address); };
    engines.resolve = [this](uint32_t doorbell, FakeAmdGfx9Engines::RingView* out) { return resolve(doorbell, out); };
  }

  bool resolve(uint32_t doorbell, FakeAmdGfx9Engines::RingView* out) {
    core::AmdCoreRing* rings[2 + kMaxKernelComputeRings + 2 * kMaxSdmaEngines] = {};
    uint32_t n = 0;
    rings[n++] = bring_up.gfx_ring();
    rings[n++] = bring_up.kiq_ring();
    for (uint32_t i = 0; i < kMaxKernelComputeRings; ++i) rings[n++] = bring_up.compute_ring(i);
    for (uint32_t e = 0; e < kMaxSdmaEngines; ++e) {
      rings[n++] = bring_up.sdma_ring(e, SdmaQueue::kGfx);
      rings[n++] = bring_up.sdma_ring(e, SdmaQueue::kPage);
    }
    for (core::AmdCoreRing* r : rings) {
      if (r == nullptr || r->config().doorbell_slot != doorbell) continue;
      out->words = r->words().data();
      out->size_words = static_cast<uint32_t>(r->words().size());
      switch (r->type()) {
        case core::RingType::kGfx: out->kind = FakeAmdGfx9Engines::Kind::kGfx; break;
        case core::RingType::kKiq: out->kind = FakeAmdGfx9Engines::Kind::kKiq; break;
        case core::RingType::kSdma:
        case core::RingType::kSdmaPage: out->kind = FakeAmdGfx9Engines::Kind::kSdma; break;
        default: out->kind = FakeAmdGfx9Engines::Kind::kCompute; break;
      }
      out->write_rptr = [r](uint64_t value) { r->writeback().write64(r->rptr_slot(), value); };
      return true;
    }
    return false;
  }

  BringUpParams params() {
    BringUpParams p;
    p.identity.chip = chip;
    const bool apu = chip_info(chip).apu;
    p.gc_config.shader_engines = chip == Chip::kArcturus ? 8 : apu ? 1 : 4;
    p.gc_config.sh_per_se = 1;
    p.gc_config.cu_per_sh = 16;
    p.gc_config.rb_per_se = chip == Chip::kArcturus ? 0 : apu ? 2 : 4;
    FbInfo fb;
    fb.fb_location_base = 0x8000ull << 24;
    fb.vram_bytes = 8ull << 30;
    CHECK(gmc.place_windows(fb, 0, false, false, &p.layout) == GmcStatus::kOk);
    p.gart_pde = 0x8000100000ull | 1;
    p.doorbell_bus_address = 0x00000000E0000000ull;
    p.doorbell_aperture_bytes = 2ull << 20;
    return p;
  }
  long first_write(uint64_t byte) {
    const auto writes = gpu.bar.writes();
    for (size_t i = 0; i < writes.size(); ++i) {
      if (writes[i].offset == byte) return static_cast<long>(i);
    }
    return -1;
  }
  long last_write(uint64_t byte) {
    const auto writes = gpu.bar.writes();
    for (size_t i = writes.size(); i > 0; --i) {
      if (writes[i - 1].offset == byte) return static_cast<long>(i - 1);
    }
    return -1;
  }

  Chip chip;
  FakeAmdGfx9Gpu gpu;
  FakeAmdGfx9Smn smn;
  drivertest::FakeDriverTime time;
  TestAllocator allocator;
  core::AmdCoreMmio mmio;
  AmdGfx9Gc gc;
  AmdGfx9Nbio nbio;
  AmdGfx9Gmc gmc;
  FakeAmdGfx9Engines engines;
  TestPlatform platform;
  FakeGfxoff gfxoff;
  FakeSdmaPower sdma_power;
  std::unique_ptr<FakeAmdGfx9HubEngine> hubs[3];
  AmdGfx9BringUp bring_up;
};

uint64_t nbio_byte(Chip chip, uint32_t index) { return 4ull * (bases(chip).nbio[2] + index); }
uint64_t ih_cntl_byte(Chip chip) { return 4ull * (bases(chip).osssys + ih_ring_registers(ih_variant(chip), 0).cntl); }

void check_everything_off(Rig& rig) {
  CHECK_EQ(rig.gpu.bar.peek(nbio_byte(rig.chip, nbio_reg::kDoorbellAperEn)) & 1, 0);
  CHECK_EQ(rig.gpu.bar.peek(ih_cntl_byte(rig.chip)) & ih_reg::kRbEnable, 0);
  CHECK(!rig.bring_up.running());
  CHECK(rig.bring_up.gfx_ring() == nullptr && rig.bring_up.kiq_ring() == nullptr && rig.bring_up.writeback() == nullptr);
}

void test_vega10_bring_up_and_fini() {
  Rig rig;
  const BringUpParams p = rig.params();
  BringUpReport report;
  CHECK(rig.bring_up.init(p, &report));
  CHECK(report.failed == BringUpStage::kNone);
  CHECK(report.kiq_test == core::RingTestResult::kPassed);
  CHECK(report.gfx_test == core::RingTestResult::kPassed);
  CHECK_EQ(report.compute_rings_ready, 8);
  for (uint32_t e = 0; e < 2; ++e) {
    CHECK(report.sdma_test[e][0] == core::RingTestResult::kPassed);
    CHECK(report.sdma_test[e][1] == core::RingTestResult::kPassed);   // SDMA 4.0.0 firmware 430: page queues
  }
  CHECK(!report.firmware_old);
  CHECK(rig.bring_up.running());
  CHECK_EQ(rig.engines.violations(), 0);
  CHECK_EQ(rig.platform.loads, 1);
  CHECK(!rig.platform.resumed_load);
  // No graphics power gating on Vega 10 (15.2): the setup was asked once with the loaded images, no CP table, no gate.
  CHECK_EQ(rig.platform.setups, 1);
  CHECK(rig.platform.setup_saw_rlc);
  CHECK_EQ(report.pg_flags, 0);
  CHECK(!report.gfxoff_enabled && !report.power_gated && !rig.bring_up.power_gated());
  CHECK(!rig.bring_up.cp_table_buffer().valid());
  CHECK_EQ(rig.first_write(gc_byte(gcr::kRlcJumpTableRestore)), -1);

  // The block order of 7: NBIO (doorbell aperture), GMC (MMHUB golden, then the GART), IH, then the microcode, then the RLC and CP.
  const long aperture = rig.first_write(nbio_byte(Chip::kVega10, nbio_reg::kDoorbellAperEn));
  const long ih = rig.first_write(ih_cntl_byte(Chip::kVega10));
  const long csb = rig.first_write(gc_byte(gcr::kRlcCsibAddrLo));
  const long rb = rig.first_write(gc_byte(gcr::kCpRb0Base));
  CHECK(aperture >= 0 && ih > aperture);
  CHECK(ih >= 0 && static_cast<uint64_t>(ih) < rig.platform.load_at);
  CHECK(csb >= 0 && static_cast<uint64_t>(csb) >= rig.platform.load_at);
  CHECK(rb > csb);

  // The graphics ring (10.3) and the CSB (7.7 step 4) in the registers; the CSB words of 7.9.
  core::AmdCoreRing* gfx = rig.bring_up.gfx_ring();
  CHECK(gfx != nullptr);
  if (gfx) CHECK_EQ(rig.gpu.bar.peek(gc_byte(gcr::kCpRb0Base)), static_cast<uint32_t>(gfx->gpu_address() >> 8));
  CHECK_EQ(rig.engines.opcode_count(0x4A), 2);   // PREAMBLE_CNTL begin and end on the graphics ring
  CHECK_EQ(rig.engines.opcode_count(0x12), 1);   // CLEAR_STATE
  CHECK_EQ(rig.engines.opcode_count(0x11), 1);   // SET_BASE (CE partition)
  // The KIQ mapped the 8 kernel compute queues (SET_RESOURCES + 8 MAP_QUEUES), each on its doorbell.
  auto packets = rig.engines.queue_packets();
  CHECK_EQ(packets.size(), 9);
  if (packets.size() == 9) {
    CHECK_EQ((packets[0][0] >> 8) & 0xFF, 0xA0);
    CHECK_EQ(packets[0][2], 0x03030303);       // queue mask: MEC1 pipes 0-3, queues 0 and 1 (rings 0-7: bit pipe x 8 + queue, 10.6)
    for (uint32_t i = 0; i < 8; ++i) {
      CHECK_EQ((packets[1 + i][0] >> 8) & 0xFF, 0xA2);
      CHECK(rig.engines.mapped(doorbell_dword(doorbell_indices(Chip::kVega10).mec_ring0 + i)));
    }
  }
  CHECK_EQ(rig.bring_up.kernel_queues().size(), 8);
  // Every ring took its 5 write-back slots (2 gfx/KIQ + 8 compute + 4 SDMA rings) and the IH its own.
  CHECK(rig.bring_up.writeback() && rig.bring_up.writeback()->used() >= 14 * 5);
  // The CP fault interrupts on (7.5 step 8): PRIV_REG and OPCODE_ERROR enables in CP_INT_CNTL_RING0.
  CHECK(rig.gpu.bar.peek(gc_byte(gcr::kCpIntCntlRing0)) != 0);

  // 7.12: graphics core (unmap, halt), SDMA, GMC, IH, NBIO, then the microcode unload.
  const uint64_t before = rig.gpu.bar.write_count();
  GfxFiniResult gfx_result;
  CHECK(rig.bring_up.fini(GfxFiniReason::kUnload, &gfx_result));
  CHECK_EQ(gfx_result.unmapped, 8);
  packets = rig.engines.queue_packets();
  CHECK_EQ(packets.size(), 17);
  const long mec_halt = rig.last_write(gc_byte(gcr::kCpMecCntl));
  const long ih_off = rig.last_write(ih_cntl_byte(Chip::kVega10));
  const long aperture_off = rig.last_write(nbio_byte(Chip::kVega10, nbio_reg::kDoorbellAperEn));
  CHECK(mec_halt >= static_cast<long>(before) && ih_off > mec_halt && aperture_off > ih_off);
  CHECK(rig.platform.unloads.size() == 1 && !rig.platform.unloads[0]);
  CHECK_EQ(rig.platform.live, 0);   // unload gives every buffer back
  check_everything_off(rig);
  CHECK(!rig.bring_up.fini(GfxFiniReason::kUnload));   // not running
}

void test_suspend_resume() {
  Rig rig;
  CHECK(rig.bring_up.init(rig.params(), nullptr));
  const int64_t live = rig.platform.live;
  CHECK(rig.bring_up.suspend());
  CHECK(rig.platform.unloads.size() == 1 && rig.platform.unloads[0]);
  CHECK_EQ(rig.platform.live, live);   // memory kept over the suspend
  check_everything_off(rig);
  rig.engines.reset_engines();
  BringUpReport report;
  CHECK(rig.bring_up.resume(&report));
  CHECK(rig.platform.resumed_load);
  CHECK_EQ(report.compute_rings_ready, 8);
  CHECK(report.gfx_test == core::RingTestResult::kPassed);
  CHECK_EQ(rig.platform.live, live);   // no new buffers
  CHECK_EQ(rig.engines.violations(), 0);
  CHECK(!rig.bring_up.resume(&report));   // already running
  CHECK(report.failed == BringUpStage::kArguments);
  // The fini before a full reset (15.6): every block off, the memory and the PSP kept (the reset runs through it), then the bring-up
  // again from the kept buffers.
  for (GfxFiniReason reason : {GfxFiniReason::kReset, GfxFiniReason::kApuMode2Reset}) {
    rig.platform.unloads.clear();
    CHECK(rig.bring_up.fini(reason));
    CHECK(rig.platform.unloads.size() == 1 && rig.platform.unloads[0]);
    CHECK_EQ(rig.platform.live, live);
    check_everything_off(rig);
    rig.engines.reset_engines();
    CHECK(rig.bring_up.resume(&report));
    CHECK(report.gfx_test == core::RingTestResult::kPassed);
    CHECK_EQ(rig.platform.live, live);
  }
}

void test_failures() {
  // Every allocation in turn fails: nothing is written to the device and every buffer goes back.
  {
    Rig probe;
    CHECK(probe.bring_up.init(probe.params(), nullptr));
    const int64_t total = probe.platform.allocations;
    CHECK(total > 20);
    for (int64_t n = 0; n < total; ++n) {
      Rig rig;
      rig.platform.fail_at = n;
      BringUpReport report;
      CHECK(!rig.bring_up.init(rig.params(), &report));
      CHECK(report.failed == BringUpStage::kMemory);
      CHECK_EQ(rig.platform.live, 0);
      CHECK_EQ(rig.gpu.bar.write_count(), 0);
    }
  }
  // The microcode is not there: NBIO, GMC and IH are undone; no unload (nothing was loaded).
  {
    Rig rig;
    rig.platform.microcode_ok = false;
    BringUpReport report;
    CHECK(!rig.bring_up.init(rig.params(), &report));
    CHECK(report.failed == BringUpStage::kMicrocode);
    CHECK(rig.platform.unloads.empty());
    CHECK_EQ(rig.platform.live, 0);
    check_everything_off(rig);
  }
  // A dead graphics ring: the ring test times out, the bring-up stops and undoes everything (with the microcode unload).
  {
    Rig rig;
    rig.engines.set_dead(doorbell_dword(doorbell_indices(Chip::kVega10).gfx_ring0), true);
    BringUpReport report;
    CHECK(!rig.bring_up.init(rig.params(), &report));
    CHECK(report.failed == BringUpStage::kGfxRing);
    CHECK(report.gfx_test == core::RingTestResult::kTimeout);
    CHECK(rig.platform.unloads.size() == 1 && !rig.platform.unloads[0]);
    CHECK_EQ(rig.platform.live, 0);
    check_everything_off(rig);
  }
  // A dead KIQ: nothing can be mapped.
  {
    Rig rig;
    rig.engines.set_dead(doorbell_dword(doorbell_indices(Chip::kVega10).kiq), true);
    BringUpReport report;
    CHECK(!rig.bring_up.init(rig.params(), &report));
    CHECK(report.failed == BringUpStage::kKiq);
    CHECK(report.kiq_test == core::RingTestResult::kTimeout);
    CHECK(rig.engines.queue_packets().empty());
    check_everything_off(rig);
  }
  // A dead compute ring: marked not ready, the bring-up goes on (7.8 step 7).
  {
    Rig rig;
    rig.engines.set_dead(doorbell_dword(doorbell_indices(Chip::kVega10).mec_ring0 + 3), true);
    BringUpReport report;
    CHECK(rig.bring_up.init(rig.params(), &report));
    CHECK_EQ(report.compute_rings_ready, 7);
    CHECK(report.compute_test[3] == core::RingTestResult::kTimeout);
    CHECK(rig.bring_up.compute_ring(3) && !rig.bring_up.compute_ring(3)->ready());
    CHECK(rig.bring_up.compute_ring(2) && rig.bring_up.compute_ring(2)->ready());
  }
  // A dead SDMA page queue on engine 1.
  {
    Rig rig;
    rig.engines.set_dead(sdma_page_doorbell_dword(Chip::kVega10, 1), true);
    BringUpReport report;
    CHECK(!rig.bring_up.init(rig.params(), &report));
    CHECK(report.failed == BringUpStage::kSdma);
    CHECK(report.sdma_test[0][0] == core::RingTestResult::kPassed && report.sdma_test[1][1] == core::RingTestResult::kTimeout);
    CHECK_EQ(rig.platform.live, 0);
    check_everything_off(rig);
  }
  // Refused arguments: no doorbells, no compute ring, a second init.
  {
    Rig rig;
    BringUpParams p = rig.params();
    p.compute_rings = 0;
    BringUpReport report;
    CHECK(!rig.bring_up.init(p, &report));
    CHECK(report.failed == BringUpStage::kArguments);
    p.compute_rings = 9;
    CHECK(!rig.bring_up.init(p, &report));
    p.compute_rings = 2;
    p.identity.chip = Chip::kVega20;
    CHECK(!rig.bring_up.init(p, &report));
    CHECK_EQ(rig.gpu.bar.write_count(), 0);
    p.identity.chip = Chip::kVega10;
    CHECK(rig.bring_up.init(p, &report));
    CHECK_EQ(report.compute_rings_ready, 2);
    CHECK(!rig.bring_up.init(p, &report));
    CHECK(report.failed == BringUpStage::kArguments);
    TestPlatform platform(rig.gpu.bar);
    AmdGfx9BringUp no_doorbells(rig.allocator, rig.mmio, rig.gc, rig.nbio, rig.gmc, nullptr, platform);
    CHECK(!no_doorbells.init(p, &report));
    CHECK(report.failed == BringUpStage::kArguments);
  }
  // A GC configuration the CU discovery cannot take.
  {
    Rig rig;
    BringUpParams p = rig.params();
    p.gc_config.cu_per_sh = 17;
    BringUpReport report;
    CHECK(!rig.bring_up.init(p, &report));
    CHECK(report.failed == BringUpStage::kGraphicsCore);
    check_everything_off(rig);
  }
}

void test_arcturus_and_aldebaran() {
  {
    Rig rig(Chip::kArcturus);
    BringUpReport report;
    CHECK(rig.bring_up.init(rig.params(), &report));
    CHECK(report.failed == BringUpStage::kNone);
    CHECK(rig.bring_up.gfx_ring() == nullptr);          // compute only (1.4)
    CHECK(report.gfx_test == core::RingTestResult::kNotReady);
    CHECK_EQ(report.compute_rings_ready, 8);
    for (uint32_t e = 0; e < 8; ++e) CHECK(report.sdma_test[e][0] == core::RingTestResult::kPassed);
    CHECK_EQ(rig.engines.opcode_count(0x4A), 0);       // no preamble without a graphics ring
    CHECK_EQ(rig.engines.violations(), 0);
    CHECK(rig.bring_up.fini(GfxFiniReason::kUnload));
    CHECK_EQ(rig.platform.live, 0);
  }
  {
    // MMHUB 1.7 is in no companion (G-MMHUB17): the GMC refuses before writing the hubs, and NBIO is undone.
    Rig rig(Chip::kAldebaran);
    BringUpParams p = rig.params();
    BringUpReport report;
    CHECK(!rig.bring_up.init(p, &report));
    CHECK(report.failed == BringUpStage::kGmc);
    CHECK_EQ(report.detail, static_cast<uint32_t>(GmcStatus::kAbsent));
    CHECK_EQ(rig.platform.live, 0);
    CHECK(rig.platform.loads == 0);
  }
}

// 9.6: once the bring-up runs, the TLB flushes go through the KIQ; before init and after fini through MMIO engine 17.
void test_kiq_flushes() {
  Rig rig;
  CHECK(!rig.gmc.kiq_attached());
  CHECK(rig.bring_up.init(rig.params(), nullptr));
  CHECK(rig.gmc.kiq_attached());
  const hub::Layout* G = hub_layout(Chip::kVega10, HubId::kGfx);
  const hub::Layout* M = hub_layout(Chip::kVega10, HubId::kMm0);
  CHECK(G != nullptr && M != nullptr);
  if (G == nullptr || M == nullptr) return;
  rig.hubs[0]->clear();
  rig.hubs[1]->clear();
  // One write-then-wait (WAIT_REG_MEM operation 1) on engine 17's REQ / ACK, reference the request word, mask the VMID bit.
  CHECK(rig.gmc.flush_vmid(5, HubId::kGfx, FlushType::kLightweight) == HubStatus::kOk);
  auto waits = rig.engines.wait_packets();
  CHECK_EQ(waits.size(), 1);
  if (waits.size() == 1) {
    CHECK_EQ((waits[0][1] >> 6) & 3, 1);
    CHECK_EQ(waits[0][2], hub_word(Chip::kVega10, HubId::kGfx, G->inv_req) + 17);
    CHECK_EQ(waits[0][3], hub_word(Chip::kVega10, HubId::kGfx, G->inv_ack) + 17);
    CHECK_EQ(waits[0][4], invalidate_request(*G, 5, FlushType::kLightweight));
    CHECK_EQ(waits[0][5], 1u << 5);
  }
  CHECK_EQ(rig.hubs[0]->requests().size(), 1);
  // MMHUB through the KIQ: no semaphore (one packet).
  CHECK(rig.gmc.flush_vmid(7, HubId::kMm0, FlushType::kLegacy) == HubStatus::kOk);
  CHECK_EQ(rig.hubs[1]->requests().size(), 1);
  CHECK_EQ(rig.hubs[1]->acquired(), 0);
  CHECK_EQ(rig.engines.wait_packets().size(), 2);
  // The PASID flush: INVALIDATE_TLBS with DST_SEL 1, ALL_HUB, PASID, FLUSH_TYPE; no register walk.
  uint32_t flushed = 0xDEAD;
  const uint64_t athub_reads = rig.gpu.bar.read_count(4ull * (bases(Chip::kVega10).athub + 0x0C + 1));
  CHECK(rig.gmc.flush_pasid(0x1234, FlushType::kHeavyweight, true, &flushed) == HubStatus::kOk);
  CHECK_EQ(flushed, 0);
  auto tlbs = rig.engines.tlb_packets();
  CHECK_EQ(tlbs.size(), 1);
  if (tlbs.size() == 1) CHECK_EQ(tlbs[0][1], 1u | 1u << 4 | 0x1234u << 5 | 2u << 29);
  CHECK_EQ(rig.gpu.bar.read_count(4ull * (bases(Chip::kVega10).athub + 0x0C + 1)), athub_reads);
  CHECK(rig.gmc.flush_pasid(0x1234, static_cast<FlushType>(3), false) == HubStatus::kBadConfig);
  // An ACK that never comes: the KIQ stalls on the wait, its fence never lands, the flush fails.
  rig.hubs[0]->set_deaf(true);
  CHECK(rig.gmc.flush_vmid(3, HubId::kGfx, FlushType::kLegacy) == HubStatus::kKiqFailed);
  CHECK(rig.engines.stalls() >= 1);
  rig.hubs[0]->set_deaf(false);
  CHECK_EQ(rig.engines.violations(), 0);
  // After the fini the flushes are MMIO again (the KIQ is gone).
  CHECK(rig.bring_up.fini(GfxFiniReason::kUnload));
  CHECK(!rig.gmc.kiq_attached());
  const size_t before = rig.engines.wait_packets().size();
  rig.hubs[1]->clear();
  CHECK(rig.gmc.flush_vmid(7, HubId::kMm0, FlushType::kLegacy) == HubStatus::kOk);
  CHECK_EQ(rig.engines.wait_packets().size(), before);
  CHECK_EQ(rig.hubs[1]->acquired(), 1);   // the MMIO path takes MMHUB's semaphore
}

// 8.3: MEC firmware below the write-then-wait gate: a KIQ register write, then KIQ reads of ACK.
void test_kiq_flush_old_firmware() {
  Rig rig;
  rig.platform.mec_version = 0x190;
  CHECK(rig.bring_up.init(rig.params(), nullptr));
  rig.hubs[0]->clear();
  const uint32_t writes = rig.engines.opcode_count(0x37), copies = rig.engines.opcode_count(0x40);
  CHECK(rig.gmc.flush_vmid(4, HubId::kGfx, FlushType::kLegacy) == HubStatus::kOk);
  CHECK(rig.engines.wait_packets().empty());
  CHECK_EQ(rig.hubs[0]->requests().size(), 1);
  CHECK(rig.engines.opcode_count(0x37) > writes);   // the request (and the fences)
  CHECK(rig.engines.opcode_count(0x40) > copies);   // the ACK read
  // The ACK never set: the reads go on until the usual timeout.
  rig.hubs[0]->set_deaf(true);
  CHECK(rig.gmc.flush_vmid(4, HubId::kGfx, FlushType::kLegacy) == HubStatus::kAckTimeout);
  rig.hubs[0]->set_deaf(false);
  CHECK(rig.bring_up.fini(GfxFiniReason::kUnload));
}

// 15.8 / 18 step 11: the GDS clear and the counter reset at cold boot of a GFX RAS chip, not on a resume.
void test_ras_late_init() {
  Rig rig(Chip::kArcturus);
  BringUpParams p = rig.params();
  p.gfx_ras = true;
  const uint64_t gds_size = 4ull * (bases(Chip::kArcturus).gc[0] + gcr::kGdsVmid0Size.offset);
  BringUpReport report;
  CHECK(rig.bring_up.init(p, &report));
  CHECK(report.ras_gds_cleared && !report.ras_gds_skipped && report.ras_counters_reset);
  auto dma = rig.engines.dma_packets();
  CHECK_EQ(dma.size(), 1);
  if (dma.size() == 1) CHECK_EQ(dma[0][6] & 0x3FFFFFF, gds_info(Chip::kArcturus).gds_bytes);   // the byte count
  const auto sizes = rig.gpu.bar.writes_to(gds_size);
  CHECK(sizes.size() >= 2 && sizes.front() == gds_info(Chip::kArcturus).gds_bytes && sizes.back() == 0);
  // A resume does not clear the GDS again (several boards' CP firmware does not move the read pointer then).
  CHECK(rig.bring_up.suspend());
  rig.engines.reset_engines();
  CHECK(rig.bring_up.resume(&report));
  CHECK(!report.ras_gds_cleared && !report.ras_counters_reset);
  CHECK_EQ(rig.engines.dma_packets().size(), 1);
  CHECK(rig.bring_up.fini(GfxFiniReason::kUnload));
  // Without RAS on the GFX block nothing of step 11 runs.
  Rig off(Chip::kArcturus);
  CHECK(off.bring_up.init(off.params(), &report));
  CHECK(!report.ras_gds_cleared && !report.ras_counters_reset);
  CHECK(off.engines.dma_packets().empty());
  // Compute ring 0 not ready: no GDS clear, the counters still reset.
  Rig dead(Chip::kArcturus);
  dead.engines.set_dead(doorbell_dword(doorbell_indices(Chip::kArcturus).mec_ring0), true);
  CHECK(dead.bring_up.init(p, &report));
  CHECK(report.ras_gds_skipped && !report.ras_gds_cleared && report.ras_counters_reset);
  CHECK(dead.engines.dma_packets().empty());
  // A chip without GFX RAS ignores the option.
  Rig v10;
  BringUpParams q = v10.params();
  q.gfx_ras = true;
  CHECK(v10.bring_up.init(q, &report));
  CHECK(!report.ras_counters_reset && v10.engines.dma_packets().empty());
}

// 9.7 / 18 step 13: the VM fault interrupts are on after init and off after fini; a fault entry in IH ring 0 reaches the fault path.
void test_faults_through_ih() {
  Rig rig;
  CHECK(rig.bring_up.init(rig.params(), nullptr));
  const hub::Layout* G = hub_layout(Chip::kVega10, HubId::kGfx);
  CHECK(G != nullptr);
  if (G == nullptr) return;
  const uint32_t enables = G->ctx_interrupt_range.mask() | G->ctx_interrupt_valid.mask() | G->ctx_interrupt_write.mask();
  const uint64_t ctx1 = 4ull * (hub_word(Chip::kVega10, HubId::kGfx, G->context0_cntl) + 1);
  CHECK_EQ(rig.gpu.bar.peek(ctx1) & enables, enables);
  AmdGfx9Ih* ih = rig.bring_up.ih();
  CHECK(ih != nullptr);
  if (ih == nullptr) return;
  // The IV in ring 0 (14.3 layout), then the write pointer in its write-back slot.
  const uint64_t ring_bus = uint64_t{static_cast<uint32_t>(rig.gpu.bar.peek(4ull * (bases(Chip::kVega10).osssys + 0x81)))} << 8;
  uint32_t* ring = rig.platform.translate(ring_bus - TestPlatform::kBusOffset);
  uint32_t* wptr = rig.platform.translate(ih->wptr_writeback_address());
  CHECK(ring != nullptr && wptr != nullptr);
  if (ring == nullptr || wptr == nullptr) return;
  const uint64_t address = 0x0000000123456000ull;
  auto put = [&](uint32_t at, uint8_t client, bool retry, uint64_t ts) {
    uint32_t* e = ring + at * 8;
    e[0] = client | 0u << 8 | 0u << 16 | 3u << 24;
    e[1] = static_cast<uint32_t>(ts);
    e[2] = static_cast<uint32_t>(ts >> 32) & 0xFFFF;
    e[3] = 0x42;
    e[4] = static_cast<uint32_t>(address >> 12);
    e[5] = (retry ? 0x80u : 0u) | 0x20u;
    e[6] = 0;
    e[7] = 0;
  };
  rig.gpu.bar.poke(4ull * (hub_word(Chip::kVega10, HubId::kGfx, G->fault_status)), 3u << 20);
  put(0, kClientUtcl2, false, 100);
  put(1, kClientUtcl2, true, 200);
  put(2, 0x14, false, 300);   // a CP entry: to the table (none registered: unhandled)
  __atomic_store_n(wptr, 3u * 32, __ATOMIC_RELEASE);
  hardware::amd_core::AmdCoreIrqTable table;
  table.seal();
  CHECK_EQ(ih->process_all(table), 3);
  CHECK_EQ(ih->unhandled(), 1);
  const FaultCounts c = rig.bring_up.faults().counts();
  CHECK_EQ(c.reported, 1);
  CHECK_EQ(c.delegated, 1);   // the ring-0 retry fault waits on the soft ring
  CHECK_EQ(ih->processed_timestamp(0), 300);
  const LastFault last = rig.bring_up.faults().last_fault();
  CHECK(last.valid && last.hub == HubId::kGfx);
  CHECK_EQ(last.status.vmid, 3);
  // The worker: no VM owner, so the retry fault is reported too.
  CHECK_EQ(rig.bring_up.faults().drain(), 1);
  CHECK_EQ(rig.bring_up.faults().counts().reported, 2);
  // The last written timestamp of ring 0 is that of the newest entry.
  uint64_t ts = 0;
  CHECK(ih->last_written_timestamp(0, &ts));
  CHECK_EQ(ts, 300);
  CHECK(rig.bring_up.fini(GfxFiniReason::kUnload));
  CHECK_EQ(rig.gpu.bar.peek(ctx1) & enables, 0);
  CHECK(!ih_ring_present(Chip::kRaven, 1));
}

// 15.3 / 15.5 / 7.7 step 6 / 8.4 on Raven with GFXOFF permitted.
std::unique_ptr<Rig> raven_rig(bool permitted) {
  auto rig = std::make_unique<Rig>(Chip::kRaven);
  rig->platform.cp_images = true;
  rig->platform.setup.control = &rig->gfxoff;
  rig->platform.setup.enabled = permitted;
  return rig;
}

void test_raven_gfxoff() {
  constexpr uint32_t kGfxoffSet = kPgGfx | kPgCp | kPgRlcSmuHandshake;
  const uint64_t pg_cntl = gc_byte(gcr::kRlcPgCntl);
  const uint32_t gated_bits = gcr::kRlcPgCntl_GfxPowerGatingEnable.mask() | gcr::kRlcPgCntl_SmuClkSlowdownOnPuEnable.mask() |
                              gcr::kRlcPgCntl_SmuClkSlowdownOnPdEnable.mask();
  {
    std::unique_ptr<Rig> rig = raven_rig(true);
    BringUpReport report;
    CHECK(rig->bring_up.init(rig->params(), &report));
    CHECK(report.failed == BringUpStage::kNone);
    CHECK(report.gfxoff_enabled && report.power_gated && rig->bring_up.power_gated());
    CHECK_EQ(report.pg_flags, power_gating_flags(Chip::kRaven, true));
    CHECK_EQ(report.pg_flags & kGfxoffSet, kGfxoffSet);
    CHECK(rig->sdma_power.ups >= 1);
    // 8.4: CE, PFP, ME, MEC, MEC2 jump tables (GC 9.1.0 has its own MEC2 image: 5 tables) in the CP table, in that order.
    const BringUpBuffer& table = rig->bring_up.cp_table_buffer();
    CHECK(table.valid());
    CHECK_EQ(cp_jump_table_count(Chip::kRaven), 5);
    if (table.valid()) {
      for (uint32_t k = 0; k < 5; ++k) {
        for (uint32_t i = 0; i < 4; ++i) CHECK_EQ(table.words[k * 4 + i], ((k + 1) << 16) | (8 + i));
      }
      CHECK_EQ(table.words[20], 0);
      // 7.7 step 6: the table's address, then the 15.3 parameters.
      CHECK_EQ(rig->gpu.bar.peek(gc_byte(gcr::kRlcJumpTableRestore)), static_cast<uint32_t>(table.gpu_address >> 8));
    }
    CHECK_EQ(rig->gpu.bar.peek(gc_byte(gcr::kRlcPgDelay)), kPgDelayValue);
    // The gate: GFX PG and the SMU handshake on, CP PG not disabled; GFXOFF allowed once, after the last write of the gate.
    CHECK_EQ(rig->gpu.bar.peek(pg_cntl) & gated_bits, gated_bits);
    CHECK_EQ(rig->gpu.bar.peek(pg_cntl) & gcr::kRlcPgCntl_CpPgDisable.mask(), 0);
    CHECK_EQ(rig->gfxoff.count(true), 1);
    CHECK_EQ(rig->gfxoff.count(false), 0);
    const long last_pg = rig->last_write(pg_cntl);
    const long last_cp_rb = rig->last_write(gc_byte(gcr::kCpRb0Base));
    CHECK(last_pg > last_cp_rb);                       // power gating after the CP resume and the ring tests
    if (!rig->gfxoff.events.empty()) CHECK(rig->gfxoff.events.back().at == rig->gpu.bar.write_count());
    CHECK_EQ(rig->engines.violations(), 0);

    // Suspend: GFXOFF disallowed before the first write of the fini, then the gate's bits cleared.
    const uint64_t before = rig->gpu.bar.write_count();
    CHECK(rig->bring_up.suspend());
    CHECK_EQ(rig->gfxoff.count(false), 1);
    if (rig->gfxoff.events.size() == 2) CHECK(!rig->gfxoff.events[1].allow && rig->gfxoff.events[1].at == before);
    CHECK_EQ(rig->gpu.bar.peek(pg_cntl) & gated_bits, 0);
    CHECK(!rig->bring_up.power_gated());
    // Resume gates again; the pairs stay balanced.
    rig->engines.reset_engines();
    CHECK(rig->bring_up.resume(&report));
    CHECK(report.power_gated);
    CHECK_EQ(rig->gfxoff.count(true), 2);
    CHECK_EQ(rig->gfxoff.count(false), 1);
    CHECK_EQ(rig->platform.setups, 2);
    CHECK_EQ(rig->platform.cp_table_placements, 2);   // placed again on every RLC resume
    CHECK(rig->bring_up.fini(GfxFiniReason::kUnload));
    CHECK_EQ(rig->gfxoff.count(true), 2);
    CHECK_EQ(rig->gfxoff.count(false), 2);
    CHECK_EQ(rig->platform.live, 0);
  }
  {
    // GFXOFF not permitted (a quirk board or the 8.3 RLC rule): no GFXOFF set, no jump tables, no gate, no GFXOFF call.
    std::unique_ptr<Rig> rig = raven_rig(false);
    BringUpReport report;
    CHECK(rig->bring_up.init(rig->params(), &report));
    CHECK(!report.gfxoff_enabled && !report.power_gated);
    CHECK_EQ(report.pg_flags, power_gating_flags(Chip::kRaven, false));
    CHECK_EQ(rig->first_write(gc_byte(gcr::kRlcJumpTableRestore)), -1);
    CHECK_EQ(rig->gpu.bar.peek(pg_cntl) & gated_bits, 0);
    CHECK(rig->gfxoff.events.empty());
    CHECK(rig->bring_up.fini(GfxFiniReason::kUnload));
    CHECK(rig->gfxoff.events.empty());
  }
  {
    // Permitted, but the platform gives no control: treated as not permitted (nothing could allow or disallow it).
    std::unique_ptr<Rig> rig = raven_rig(true);
    rig->platform.setup.control = nullptr;
    BringUpReport report;
    CHECK(rig->bring_up.init(rig->params(), &report));
    CHECK(!report.gfxoff_enabled && !report.power_gated);
    CHECK_EQ(report.pg_flags & kGfxoffSet, 0);
  }
  {
    // Power gating turned off by the caller: the RLC still has the GFXOFF set (7.7 step 6), but nothing gates or allows GFXOFF.
    std::unique_ptr<Rig> rig = raven_rig(true);
    BringUpParams p = rig->params();
    p.power_gating = false;
    BringUpReport report;
    CHECK(rig->bring_up.init(p, &report));
    CHECK(report.gfxoff_enabled && !report.power_gated);
    CHECK(rig->first_write(gc_byte(gcr::kRlcJumpTableRestore)) >= 0);
    CHECK(rig->gfxoff.events.empty());
    CHECK(rig->bring_up.fini(GfxFiniReason::kUnload));
    CHECK(rig->gfxoff.events.empty());
  }
  {
    // A jump table missing (no MEC2 image) with the GFXOFF set: the RLC step refuses, everything is undone, GFXOFF never allowed.
    std::unique_ptr<Rig> rig = raven_rig(true);
    rig->platform.without_mec2 = true;
    BringUpReport report;
    CHECK(!rig->bring_up.init(rig->params(), &report));
    CHECK(report.failed == BringUpStage::kRlc);
    CHECK_EQ(report.detail, static_cast<uint32_t>(RlcStatus::kBadFirmware));
    CHECK(rig->gfxoff.events.empty());
    CHECK_EQ(rig->platform.live, 0);
    check_everything_off(*rig);
  }
  {
    // 8.4: the platform cannot place the CP table where the RLC reaches it (no VRAM below 1 TiB): the RLC step refuses before
    // RLC_JUMP_TABLE_RESTORE is written, everything is undone, GFXOFF never allowed.
    std::unique_ptr<Rig> rig = raven_rig(true);
    rig->platform.refuse_cp_table = true;
    BringUpReport report;
    CHECK(!rig->bring_up.init(rig->params(), &report));
    CHECK(report.failed == BringUpStage::kRlc);
    CHECK_EQ(report.detail, static_cast<uint32_t>(RlcStatus::kBadArgument));
    CHECK_EQ(rig->platform.cp_table_placements, 1);
    CHECK_EQ(rig->first_write(gc_byte(gcr::kRlcJumpTableRestore)), -1);
    CHECK(rig->gfxoff.events.empty());
    CHECK_EQ(rig->platform.live, 0);
    check_everything_off(*rig);
  }
  {
    // The RLC stops answering safe mode before the gate (clock gating off so that step 10 starts with the gate): the gate fails after
    // it re-allowed GFXOFF (D29), the unwinding ungates (disallow), and the pairs are balanced.
    std::unique_ptr<Rig> rig = raven_rig(true);
    BringUpParams p = rig->params();
    p.clock_gating = false;
    const uint64_t delay = gc_byte(gcr::kRlcPgDelay);
    rig->gpu.bar.define(delay).on_write([&](uint64_t) { rig->gpu.set_rlc_deaf(true); });
    BringUpReport report;
    CHECK(!rig->bring_up.init(p, &report));
    CHECK(report.failed == BringUpStage::kLateInit);
    CHECK_EQ(report.detail, 0x400u + static_cast<uint32_t>(GcStatus::kTimeout));
    CHECK_EQ(rig->gfxoff.count(true), 1);
    CHECK_EQ(rig->gfxoff.count(false), 1);
    if (rig->gfxoff.events.size() == 2) CHECK(rig->gfxoff.events[0].allow && !rig->gfxoff.events[1].allow);
    CHECK(!rig->bring_up.power_gated());
    CHECK_EQ(rig->platform.live, 0);
    check_everything_off(*rig);
  }
}

}  // namespace

int main() {
  setvbuf(stdout, nullptr, _IONBF, 0);
  test_vega10_bring_up_and_fini();
  test_suspend_resume();
  test_failures();
  test_arcturus_and_aldebaran();
  test_kiq_flushes();
  test_kiq_flush_old_firmware();
  test_ras_late_init();
  test_faults_through_ih();
  test_raven_gfxoff();
  if (g_failed) {
    printf("AmdGfx9BringUpTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdGfx9BringUpTest: all passed\n");
  return 0;
}
