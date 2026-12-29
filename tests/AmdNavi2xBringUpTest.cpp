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

// Host test of the first device bring-up blocks of a GFX10.3 GPU (docs/Hardware/AMD/Navi2x.md 7.1 step 4, 7.2, 7.2.1, 9.1, 9.3,
// 14.1, 14.2, 15.3; AmdgpuCore.md 7.3): COMMON, GMC and IH through AmdgpuCore's sequencer on a Navi 21 (NBIO 3.3, MMHUB 2.1) and a
// Raphael (NBIO 7.5, MMHUB 2.4) identified from their discovery tables. Checked: the block order (doorbell aperture, GFXHUB, MMHUB,
// IH), the GART table base, the IH ring in GTT bound through the GART, the write-back page and IB pools, bus mastering; late init (the
// self-ring aperture, IH and HDP gating per 15.3, the reset magic and its loss); suspend and resume with the GART written back after a
// lost VRAM; teardown; and every failure path leaving nothing enabled or allocated (bad configuration, dead NBIO, FB location
// all-ones, too little CPU-visible VRAM, a hub that never acknowledges, IB pools out of DMA memory, OSSSYS unsupported, no bus master,
// no doorbell BAR for late init, calls out of order).
#include <stdio.h>
#include <string.h>
#include <algorithm>
#include <functional>
#include <memory>
#include <mutex>
#include <vector>
#include "DmaArena.hpp"
#include "FakeAmdCorePci.hpp"
#include "FakeAmdNavi2xGpu.hpp"
#include "FakeAmdNavi2xNbio.hpp"
#include "FakeAmdNavi2xPspSide.hpp"
#include "FakeAmdNavi2xSmu.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreDiscovery.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xBringUp.hpp"
#include "RegisterModel.hpp"

using namespace hardware::amd_navi2x;
using drivertest::RegisterModel;
namespace amd_core = hardware::amd_core;
using hardware::PciAddress;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

constexpr uint64_t kMiB = 1ull << 20, kGiB = 1ull << 30;
constexpr uint64_t kVisible = 8 * kMiB;
constexpr uint64_t kDoorbellBar = 0x000000F812340000ull;

// Byte offsets (KernelRegisters companion, Navi2x.md 7.2.1, 14.2).
constexpr uint64_t kFbBase = 0x0A570, kFbTop = 0x0A574, kFbOffset = 0x0A51C;
constexpr uint64_t kGfxEng0Req = 0x0A1FC, kGfxEng0Ack = 0x0A244, kGfxBaseLo = 0x0A31C, kGfxBaseHi = 0x0A320, kGfxL2Cntl = 0x0A070;
constexpr uint64_t kMm21Eng0Sem = 0x69B44, kMm21Eng0Req = 0x69B8C, kMm21Eng0Ack = 0x69BD4, kMm21BaseLo = 0x69CAC;
constexpr uint64_t kMm23Eng0Sem = 0x6A800, kMm23Eng0Req = 0x6A804, kMm23Eng0Ack = 0x6A808, kMm23BaseLo = 0x6A500;
constexpr uint64_t kDoorbellAperEn = 0x03780, kSelfRingHigh = 0x0384C, kSelfRingLow = 0x03850, kSelfRingCntl = 0x03854;
constexpr uint64_t kFbEnYc = 0x03880, kHdpRemapMem = 0x03934;
constexpr uint64_t kIhRbCntl = 0x04480, kIhRbBase = 0x04484, kIhRbBaseHi = 0x04488, kIhClkCtrl = 0x045EC;
constexpr uint32_t kHubEngineCount = 18;

uint64_t first_write_index(const RegisterModel& m, uint64_t offset) {
  const std::vector<RegisterModel::Write> all = m.writes();
  for (uint64_t i = 0; i < all.size(); ++i)
    if (all[i].offset == offset) return i;
  return ~uint64_t{0};
}
bool wrote(const RegisterModel& m, uint64_t offset) { return !m.writes_to(offset).empty(); }

void auto_ack(RegisterModel& bar, uint64_t req0, uint64_t ack0, uint64_t engine_bytes) {
  for (uint32_t e = 0; e < kHubEngineCount; ++e) {
    const uint64_t ack = ack0 + e * engine_bytes;
    bar.define(req0 + e * engine_bytes).on_write([&bar, ack](uint64_t v) { bar.poke(ack, v & 0xFFFF); });
  }
}

struct Semaphore {
  std::mutex lock;
  bool taken = false;
  void attach(RegisterModel& bar, uint64_t offset) {
    bar.define(offset)
        .on_read([this](uint64_t) -> uint64_t {
          std::lock_guard<std::mutex> g(lock);
          if (taken) return 0;
          taken = true;
          return 1;
        })
        .on_write([this](uint64_t v) {
          std::lock_guard<std::mutex> g(lock);
          if (v == 0) taken = false;
        });
  }
};

struct Rig {
  explicit Rig(navi2xtest::Kind kind, uint64_t dma_bytes = 64ull << 20)
      : kind(kind), mmio(nbio.bar, time), arena(dma_bytes), vram(kVisible / 8, 0) {
    const std::vector<uint8_t> binary = navi2xtest::discovery_binary(kind);
    table = std::make_unique<amd_core::DiscoveryTable>();
    identified = amd_core::parse_discovery(ConstByteView(binary.data(), binary.size()), *table) == amd_core::DiscoveryError::kNone;
    const amd_core::PciIdentity pci_id = kind == navi2xtest::Kind::kRaphael ? amd_core::PciIdentity{0x1002, 0x164E, 0xC1, 0x03, 0x00}
                                                                             : amd_core::PciIdentity{0x1002, 0x73BF, 0xC3, 0x03, 0x00};
    identified = identified && identify_from_discovery(*table, pci_id, &id) == IdentifyStatus::kOk;
    gpu = &pci.add(3, 0, 0, 0x1002, pci_id.device, 0, 0x03);
    function = std::make_unique<amd_core::AmdCorePciFunction>(pci, PciAddress{3, 0, 0});
    const bool apu = kind == navi2xtest::Kind::kRaphael;
    // The firmware's FB placement: 16 GiB at 0x80'0000'0000 on Navi 21; a 512 MiB carve-out at physical 0x8000'0000 on Raphael.
    nbio.bar.poke(kFbBase, apu ? 0xF400 : 0x8000);
    nbio.bar.poke(kFbTop, apu ? 0xF41F : 0x83FF);
    nbio.bar.poke(kFbOffset, apu ? 0x80 : 0);
    auto_ack(nbio.bar, kGfxEng0Req, kGfxEng0Ack, 4);
    if (apu) {
      sem.attach(nbio.bar, kMm23Eng0Sem + 17 * 0x20);
      auto_ack(nbio.bar, kMm23Eng0Req, kMm23Eng0Ack, 0x20);
    } else {
      sem.attach(nbio.bar, kMm21Eng0Sem + 17 * 4);
      auto_ack(nbio.bar, kMm21Eng0Req, kMm21Eng0Ack, 4);
    }
    nbio.bar.poke(kIhClkCtrl, 0xFC000000u);   // the IH clocks forced on, as the firmware leaves them
    up = std::make_unique<AmdNavi2xBringUp>(mmio, id, *function, arena);
  }
  ByteView view() { return ByteView(reinterpret_cast<uint8_t*>(vram.data()), vram.size() * 8); }
  BringUpConfig config() {
    BringUpConfig c;
    const bool apu = kind == navi2xtest::Kind::kRaphael;
    c.vram_bytes = apu ? 512 * kMiB : 16 * kGiB;
    c.vram_cpu = view();
    c.reserved_low = 3 * kMiB;
    c.shader_arrays = apu ? 2 : 8;
    c.doorbells = &doorbells;
    c.doorbell_bar_physical = kDoorbellBar;
    return c;
  }
  bool ih_enabled() const { return (nbio.bar.peek(kIhRbCntl) & 1) != 0; }

  navi2xtest::Kind kind;
  navi2xtest::FakeNbio nbio;
  RegisterModel doorbells{"doorbell", 0x4000};
  drivertest::FakeDriverTime time;
  amd_core::AmdCoreMmio mmio;
  std::unique_ptr<amd_core::DiscoveryTable> table;
  Navi2xIdentity id;
  bool identified = false;
  amdcoretest::FakeAmdCorePci pci;
  amdcoretest::FakeAmdCorePci::Function* gpu = nullptr;
  std::unique_ptr<amd_core::AmdCorePciFunction> function;
  drivertest::DmaArena arena;
  std::vector<uint64_t> vram;
  Semaphore sem;
  std::unique_ptr<AmdNavi2xBringUp> up;
};

// Nothing left enabled or allocated after a failed init or a teardown.
void check_clean(Rig& rig, int line) {
  if (rig.up->memory().ready() || rig.up->memory().live_buffers() != 0 || rig.up->memory().dummy_page_bus() != 0) {
    printf("FAILED line %d: GPU memory left open (%u buffers)\n", line, rig.up->memory().live_buffers());
    ++g_failed;
  }
  if ((rig.nbio.bar.peek(kDoorbellAperEn) & 1) != 0 || rig.ih_enabled() || rig.up->running() || rig.up->writeback() ||
      rig.up->ih_ring0() || rig.up->ib_pool(0).valid()) {
    printf("FAILED line %d: state left enabled\n", line);
    ++g_failed;
  }
}

void test_navi21() {
  Rig rig(navi2xtest::Kind::kNavi21);
  CHECK(rig.identified && rig.id.chip == Chip::kNavi21 && rig.id.nbio_sequences == NbioSequences::kNbio23);
  CHECK(rig.up->init(rig.config()));
  CHECK(rig.up->error() == BringUpError::kNone && rig.up->running() && rig.up->sequencer_result().ok);
  RegisterModel& bar = rig.nbio.bar;
  // 7.1 step 4: COMMON, then the GMC (GFXHUB before MMHUB, 9.3), then the IH.
  const uint64_t doorbell = first_write_index(bar, kDoorbellAperEn);
  const uint64_t gfx = first_write_index(bar, kGfxBaseLo);
  const uint64_t mm = first_write_index(bar, kMm21BaseLo);
  const uint64_t ih = first_write_index(bar, kIhRbBase);
  CHECK(doorbell < gfx && gfx < mm && mm < ih && ih != ~uint64_t{0});
  CHECK_EQ(bar.peek(kDoorbellAperEn) & 1, 1);
  CHECK_EQ(bar.peek(kHdpRemapMem), 0x7F000);   // 7.2 step 3 on bare metal
  // 9.3: the GART table's physical address with VALID (FB_OFFSET 0 on a discrete chip; above the 3 MiB pre-OS frame buffer).
  const uint64_t pde = uint64_t{bar.peek(kGfxBaseHi)} << 32 | bar.peek(kGfxBaseLo);
  CHECK_EQ(pde, rig.up->memory().gart_table_physical() | 1);
  CHECK_EQ(rig.up->memory().gart_table_offset(), 3 * kMiB);
  CHECK_EQ(rig.up->windows().gart_bytes, 512 * kMiB);
  // 14.1: ring 0 in GTT, its address inside the GART window, the pages bound.
  amd_core::AmdCoreIhRing* ring = rig.up->ih_ring0();
  CHECK(ring != nullptr && ring->bytes() == kIhRing0Bytes);
  const uint64_t ring_gpu = ring->gpu_address();
  CHECK(ring_gpu >= rig.up->windows().gart_start && ring_gpu + kIhRing0Bytes - 1 <= rig.up->windows().gart_end);
  CHECK_EQ(bar.peek(kIhRbBase), (ring_gpu >> 8) & 0xFFFFFFFF);
  CHECK_EQ(bar.peek(kIhRbBaseHi) & 0xFF, (ring_gpu >> 40) & 0xFF);
  CHECK(rig.ih_enabled());
  const uint64_t first_page = (ring_gpu - rig.up->windows().gart_start) / kGpuPage;
  for (uint64_t p = 0; p < kIhRing0Bytes / kGpuPage; ++p) CHECK((rig.up->memory().gart_entry(first_page + p) & 1) != 0);
  // The platform steps: the write-back page, the three IB pools; the IH took write-back slots.
  CHECK(rig.up->writeback() != nullptr && rig.up->writeback()->used() != 0);
  for (uint32_t i = 0; i < kIbPools; ++i) CHECK(rig.up->ib_pool(i).valid() && rig.up->ib_pool(i).cpu.size() == kIbPoolBytes[i]);
  CHECK_EQ(rig.up->memory().live_buffers(), 5);   // write-back, three pools, ring 0
  CHECK(rig.function->bus_master());
  // Nothing late yet.
  CHECK(!wrote(bar, kSelfRingCntl));
  CHECK_EQ(bar.peek(kIhClkCtrl), 0xFC000000u);

  // Late init: the self-ring aperture (7.2 step 5), IH clock gating (Navi 21 has IH CG), the reset magic.
  CHECK(rig.up->late_init());
  CHECK_EQ(bar.peek(kSelfRingLow), 0x12340000);
  CHECK_EQ(bar.peek(kSelfRingHigh), 0xF8);
  CHECK_EQ(bar.peek(kSelfRingCntl), 0x3);
  CHECK_EQ(bar.peek(kIhClkCtrl) & 0xFC000000u, 0);
  CHECK(rig.up->reset_magic().size() == 64 && rig.up->reset_magic_intact());
  CHECK_EQ(rig.up->gating_failures(), 0);

  // Suspend: gating off again, the IH and both hubs down, the doorbell apertures closed.
  CHECK(rig.up->suspend());
  CHECK(!rig.up->running() && rig.up->initialized());
  CHECK(!rig.ih_enabled());
  CHECK_EQ(bar.peek(kIhClkCtrl) & 0xFC000000u, 0xFC000000u);
  CHECK_EQ(bar.peek(kDoorbellAperEn) & 1, 0);
  CHECK_EQ(bar.peek(kSelfRingCntl), 0);
  CHECK(!rig.up->suspend());   // not running
  CHECK(rig.up->error() == BringUpError::kNotInitialized);

  // VRAM lost while suspended: the table is gone, the magic says so; resume writes the entries back.
  std::fill(rig.vram.begin(), rig.vram.end(), 0);
  CHECK(!rig.up->reset_magic_intact());
  CHECK((rig.up->memory().gart_entry(first_page) & 1) == 0);
  const uint64_t gfx_writes_before = bar.writes_to(kGfxBaseLo).size();
  CHECK(rig.up->resume(false, true));
  CHECK(rig.up->running());
  for (uint64_t p = 0; p < kIhRing0Bytes / kGpuPage; ++p) CHECK((rig.up->memory().gart_entry(first_page + p) & 1) != 0);
  CHECK(bar.writes_to(kGfxBaseLo).size() > gfx_writes_before);   // not S0ix: the GFXHUB was programmed again
  CHECK(rig.ih_enabled());
  CHECK_EQ(bar.peek(kDoorbellAperEn) & 1, 1);
  CHECK_EQ(bar.peek(kSelfRingCntl), 0x3);                 // late init had run: the self ring is back
  CHECK_EQ(bar.peek(kIhClkCtrl) & 0xFC000000u, 0);        // and the gating
  CHECK(rig.up->reset_magic_intact());                    // the table's first entries are written again
  CHECK(!rig.up->resume(false, false));                   // already running

  rig.up->fini();
  check_clean(rig, __LINE__);
  CHECK(!rig.up->initialized());
  rig.up->fini();   // twice is harmless
  // A second init on the same object works.
  CHECK(rig.up->init(rig.config()));
  CHECK(rig.up->running() && rig.up->memory().live_buffers() == 5);
}

void test_raphael() {
  Rig rig(navi2xtest::Kind::kRaphael);
  CHECK(rig.identified && rig.id.chip == Chip::kRaphael && rig.id.nbio_sequences == NbioSequences::kNbio72);
  CHECK(rig.up->init(rig.config()));
  CHECK(rig.up->error() == BringUpError::kNone);
  RegisterModel& bar = rig.nbio.bar;
  CHECK_EQ(bar.peek(kFbEnYc), 3);                 // 7.2.1 step 4 at the "YC" location of NBIO 7.5.0
  CHECK_EQ(bar.peek(kDoorbellAperEn) & 1, 1);
  CHECK(first_write_index(bar, kGfxBaseLo) < first_write_index(bar, kMm23BaseLo));
  CHECK_EQ(rig.up->windows().gart_bytes, 1 * kGiB);   // 9.1: APU
  // The carve-out's physical base is the PDE's base (GCMC_VM_FB_OFFSET << 24 + the table's offset).
  const uint64_t pde = uint64_t{bar.peek(kGfxBaseLo + 4)} << 32 | bar.peek(kGfxBaseLo);
  CHECK_EQ(pde, (0x80000000ull + 3 * kMiB) | 1);
  CHECK(rig.ih_enabled());
  CHECK(rig.up->late_init());
  CHECK_EQ(bar.peek(kSelfRingCntl), 0x3);
  // Raphael lists IH CG (15.3: as Rembrandt).
  CHECK_EQ(bar.peek(kIhClkCtrl) & 0xFC000000u, 0);
  // S0ix (15.7): the suspend leaves the GFXHUB enabled, and the resume does not write its registers again (9.3).
  CHECK(rig.up->suspend(true));
  CHECK_EQ(bar.peek(kGfxL2Cntl) & 1, 1);
  CHECK(!rig.ih_enabled());
  const uint64_t gfx_writes = bar.writes_to(kGfxBaseLo).size();
  CHECK(rig.up->resume(true, false));
  CHECK_EQ(bar.writes_to(kGfxBaseLo).size(), gfx_writes);
  CHECK(rig.ih_enabled());
  rig.up->fini();
  check_clean(rig, __LINE__);
  CHECK_EQ(bar.peek(kGfxL2Cntl) & 1, 0);   // the GFXHUB L2 off after the teardown
}

void test_failures() {
  {
    // Configurations the sequence cannot use.
    Rig rig(navi2xtest::Kind::kNavi21);
    BringUpConfig c = rig.config();
    c.vram_cpu = ByteView();
    CHECK(!rig.up->init(c) && rig.up->error() == BringUpError::kBadArgument);
    c = rig.config();
    c.doorbells = nullptr;
    CHECK(!rig.up->init(c) && rig.up->error() == BringUpError::kBadArgument);
    c = rig.config();
    c.shader_arrays = 0;
    CHECK(!rig.up->init(c) && rig.up->error() == BringUpError::kBadArgument);
    CHECK(!wrote(rig.nbio.bar, kDoorbellAperEn));
    CHECK(!rig.up->late_init() && rig.up->error() == BringUpError::kNotInitialized);
    CHECK(!rig.up->resume(false, false) && rig.up->error() == BringUpError::kNotInitialized);
  }
  {
    // The NBIO does not answer: COMMON fails, nothing after it runs.
    Rig rig(navi2xtest::Kind::kNavi21);
    rig.nbio.set_dead(true);
    CHECK(!rig.up->init(rig.config()) && rig.up->error() == BringUpError::kNbio);
    CHECK(rig.up->sequencer_result().stage == amd_core::BringUpStage::kSwInit && rig.up->sequencer_result().block == 0);
    rig.nbio.set_dead(false);
    CHECK(!wrote(rig.nbio.bar, kGfxBaseLo));
    check_clean(rig, __LINE__);
  }
  {
    // 9.1: the FB location reads all-ones. COMMON was up and is taken down again.
    Rig rig(navi2xtest::Kind::kNavi21);
    rig.nbio.bar.poke(kFbTop, 0xFFFFFFFF);
    CHECK(!rig.up->init(rig.config()) && rig.up->error() == BringUpError::kMcLocation);
    CHECK(wrote(rig.nbio.bar, kDoorbellAperEn));
    CHECK(!wrote(rig.nbio.bar, kGfxBaseLo));
    check_clean(rig, __LINE__);
  }
  {
    // A window smaller than the reported VRAM: not posted.
    Rig rig(navi2xtest::Kind::kNavi21);
    BringUpConfig c = rig.config();
    c.vram_bytes = 32 * kGiB;
    CHECK(!rig.up->init(c) && rig.up->error() == BringUpError::kMcLocation);
    check_clean(rig, __LINE__);
  }
  {
    // The CPU view holds the pre-OS frame buffer and nothing more.
    Rig rig(navi2xtest::Kind::kNavi21);
    BringUpConfig c = rig.config();
    c.vram_cpu = rig.view().first(3 * kMiB + 4096);
    CHECK(!rig.up->init(c) && rig.up->error() == BringUpError::kGpuMemory);
    check_clean(rig, __LINE__);
  }
  {
    // The GFXHUB never acknowledges a flush: the GMC fails at its GFXHUB flush step, both hubs off, nothing allocated.
    Rig rig(navi2xtest::Kind::kNavi21);
    rig.nbio.bar.define(kGfxEng0Req + 17 * 4).on_write([](uint64_t) {});
    CHECK(!rig.up->init(rig.config()) && rig.up->error() == BringUpError::kGmc);
    CHECK(rig.up->gmc_step() == GmcStep::kGfxhubFlush);
    CHECK_EQ(rig.nbio.bar.peek(kGfxL2Cntl) & 1, 0);
    check_clean(rig, __LINE__);
  }
  {
    // Not enough DMA memory for the IB pools (the write-back page and the dummy page fit).
    Rig rig(navi2xtest::Kind::kNavi21, 512 * 1024);
    CHECK(!rig.up->init(rig.config()) && rig.up->error() == BringUpError::kIbPools);
    CHECK(rig.up->sequencer_result().stage == amd_core::BringUpStage::kIbPools);
    CHECK(!rig.ih_enabled());
    CHECK_EQ(rig.nbio.bar.peek(kGfxL2Cntl) & 1, 0);
    check_clean(rig, __LINE__);
  }
  {
    // An OSSSYS version 14.2 does not cover.
    Rig rig(navi2xtest::Kind::kNavi21);
    rig.id.oss = IpVersion{6, 0, 0, 0, 0};
    AmdNavi2xBringUp up(rig.mmio, rig.id, *rig.function, rig.arena);
    CHECK(!up.init(rig.config()) && up.error() == BringUpError::kIhUnsupported);
    CHECK(!up.running() && !up.writeback() && up.memory().live_buffers() == 0 && !up.memory().ready());
    CHECK_EQ(rig.nbio.bar.peek(kDoorbellAperEn) & 1, 0);
  }
  {
    // The function is not on the bus: no bus mastering, the IH stays off and everything goes back.
    Rig rig(navi2xtest::Kind::kNavi21);
    amd_core::AmdCorePciFunction absent(rig.pci, PciAddress{9, 0, 0});
    AmdNavi2xBringUp up(rig.mmio, rig.id, absent, rig.arena);
    CHECK(!up.init(rig.config()) && up.error() == BringUpError::kIh);
    CHECK(up.ih_status() == IhStatus::kBusMaster);
    CHECK(!rig.ih_enabled() && !up.ih_ring0() && up.memory().live_buffers() == 0 && !up.memory().ready());
    CHECK_EQ(rig.nbio.bar.peek(kGfxL2Cntl) & 1, 0);
  }
  {
    // Late init without the doorbell BAR's address: refused, the device stays up without gating.
    Rig rig(navi2xtest::Kind::kNavi21);
    BringUpConfig c = rig.config();
    c.doorbell_bar_physical = 0;
    CHECK(rig.up->init(c));
    CHECK(!rig.up->late_init() && rig.up->error() == BringUpError::kSelfRing);
    CHECK(rig.up->sequencer_result().stage == amd_core::BringUpStage::kLateInit);
    CHECK_EQ(rig.nbio.bar.peek(kIhClkCtrl), 0xFC000000u);
    CHECK(rig.up->running());
    rig.up->fini();
    check_clean(rig, __LINE__);
  }
  {
    // Resume after a GART flush that the hub no longer acknowledges.
    Rig rig(navi2xtest::Kind::kNavi21);
    CHECK(rig.up->init(rig.config()));
    CHECK(rig.up->suspend());
    rig.nbio.bar.define(kMm21Eng0Req + 17 * 4).on_write([](uint64_t) {});
    rig.nbio.bar.poke(kMm21Eng0Ack + 17 * 4, 0);   // the ACK of the last flush is not kept
    CHECK(!rig.up->resume(false, false));
    CHECK(rig.up->error() == BringUpError::kGmc || rig.up->error() == BringUpError::kGartRestore);
    rig.up->fini();
    check_clean(rig, __LINE__);
  }
}

// The PSP and SMU of a Navi 21 on the firmware unit's fakes: the PSP half (AmdNavi2xBringUpPspSide.cpp, FakeAmdFwPsp) and the SMU on
// FakeAmdFwSmu, each on its own FakeAmdFwGpu, handed to the bring-up.
struct FirmwareRig {
  explicit FirmwareRig(navi2xpspside::Fault fault = navi2xpspside::Fault::kNone)
      : psp(navi2xpspside::make_navi21_psp_side(fault)), smu(navi2xtest::v(10, 3, 0), navi2xtest::v(11, 0, 7), false), primed(smu) {
    psp->on_command = [this] {
      smu_messages_during_psp = std::max<size_t>(smu_messages_during_psp, smu.fake->sent.size() - smu_messages_before);
      if (on_psp_command) on_psp_command();
    };
  }
  FirmwareBlocks blocks() {
    FirmwareBlocks b;
    b.psp = &psp->block();
    b.smu = smu.smu.get();
    b.smu_inputs = primed.inputs;
    b.smu_table_bytes = primed.pp_bytes;
    return b;
  }

  std::unique_ptr<navi2xpspside::PspSide> psp;
  navi2xtest::Rig smu;
  navi2xtest::SmuPrimed primed;
  std::function<void()> on_psp_command;
  size_t smu_messages_before = 0, smu_messages_during_psp = 0;
};

namespace sw = hardware::amd_fw::swsmu;

void test_firmware_blocks() {
  Rig rig(navi2xtest::Kind::kNavi21);
  FirmwareRig fw;
  CHECK(fw.smu.status == SmuSetupStatus::kOk);
  BringUpConfig c = rig.config();
  c.firmware = fw.blocks();
  // 7.3 step 5 runs after phase 1: the IH is up when the PSP gets its first command, and no SMU message goes out while the PSP loads.
  bool ih_before_psp = true;
  fw.on_psp_command = [&] { ih_before_psp = ih_before_psp && rig.ih_enabled(); };
  CHECK(rig.up->init(c));
  CHECK(rig.up->error() == BringUpError::kNone && rig.up->sequencer_result().ok);
  CHECK(ih_before_psp && fw.psp->commands() != 0);
  CHECK_EQ(fw.smu_messages_during_psp, 0);
  // The PSP loaded every image, the SMU image among them; the SMU's bring-up ran after it with the driver table.
  CHECK(rig.up->psp_loaded() && fw.psp->status_ok());
  CHECK(fw.psp->report_clean() && fw.psp->block().smu_image_loaded() && fw.psp->loaded_pfp());
  CHECK(rig.up->smu_started() && fw.smu.smu->started() && fw.smu.smu->driver_table().valid());
  CHECK(fw.smu.count(sw::Message::GetSmuVersion) >= 1 && fw.smu.count(sw::Message::EnableAllSmuFeatures) == 1);
  CHECK(fw.psp->psp_ready() && fw.psp->buffer_valid());
  CHECK_EQ(fw.psp->trainings(), 1);
  const uint32_t loads = fw.psp->commands_of(navi2xpspside::kLoadIpFw);
  CHECK(loads != 0);
  CHECK(rig.up->late_init());

  // S3: the SMU features off (15.10), the PSP's suspend of 7.2, then the rest; resume loads the firmware again and restarts the SMU.
  CHECK(rig.up->suspend());
  CHECK(!rig.up->psp_loaded() && !rig.up->smu_started());
  CHECK_EQ(fw.smu.count(sw::Message::DisableAllSmuFeatures), 1);
  CHECK(!rig.ih_enabled());
  CHECK(rig.up->resume(false, false));
  CHECK(rig.up->psp_loaded() && rig.up->smu_started());
  CHECK_EQ(fw.psp->commands_of(navi2xpspside::kLoadIpFw), 2 * loads);
  CHECK_EQ(fw.psp->trainings(), 2);
  CHECK_EQ(fw.smu.count(sw::Message::EnableAllSmuFeatures), 2);
  CHECK(rig.ih_enabled());

  // S0ix: the PSP is left alone both ways; the SMU suspends with the S0ix plan (Sienna Cichlid still turns its features off).
  const size_t commands = fw.psp->commands();
  CHECK(rig.up->suspend(true));
  CHECK(rig.up->psp_loaded() && !rig.up->smu_started());
  CHECK_EQ(fw.psp->commands(), commands);
  CHECK(rig.up->resume(true, false));
  CHECK_EQ(fw.psp->commands(), commands);
  CHECK(rig.up->smu_started());

  // The teardown: SMU features off, the PSP suspended, the firmware buffer and the driver table given back.
  const uint32_t disables = fw.smu.count(sw::Message::DisableAllSmuFeatures);
  rig.up->fini();
  check_clean(rig, __LINE__);
  CHECK_EQ(fw.smu.count(sw::Message::DisableAllSmuFeatures), disables + 1);
  CHECK(!rig.up->psp_loaded() && !rig.up->smu_started());
  CHECK(!fw.psp->psp_ready() && !fw.psp->buffer_valid());
  CHECK(!fw.smu.smu->driver_table().valid() && !fw.smu.smu->started());
  // A second init brings both back.
  CHECK(rig.up->init(c));
  CHECK(rig.up->psp_loaded() && rig.up->smu_started());
  rig.up->fini();
}

void test_firmware_failures() {
  {
    // Only one of the two, or a PSP prepared for the wrong kind of function.
    Rig rig(navi2xtest::Kind::kNavi21);
    FirmwareRig fw;
    BringUpConfig c = rig.config();
    c.firmware = fw.blocks();
    c.firmware.smu = nullptr;
    CHECK(!rig.up->init(c) && rig.up->error() == BringUpError::kBadArgument);
    c.firmware = fw.blocks();
    c.firmware.psp = nullptr;
    CHECK(!rig.up->init(c) && rig.up->error() == BringUpError::kBadArgument);
    std::unique_ptr<navi2xpspside::PspSide> vf_psp = navi2xpspside::make_navi21_psp_side(navi2xpspside::Fault::kNone, true);
    c.firmware = fw.blocks();
    c.firmware.psp = &vf_psp->block();
    CHECK(!rig.up->init(c) && rig.up->error() == BringUpError::kBadArgument);
    CHECK(!wrote(rig.nbio.bar, kDoorbellAperEn) && fw.psp->commands() == 0 && vf_psp->commands() == 0);
  }
  {
    // A missing sOS file: the PSP's software init fails, every block before it is undone, the SMU never runs.
    Rig rig(navi2xtest::Kind::kNavi21);
    FirmwareRig fw(navi2xpspside::Fault::kMissingSos);
    BringUpConfig c = rig.config();
    c.firmware = fw.blocks();
    CHECK(!rig.up->init(c) && rig.up->error() == BringUpError::kPsp);
    CHECK(fw.psp->status_missing_file());
    CHECK(rig.up->sequencer_result().stage == amd_core::BringUpStage::kSwInit && rig.up->sequencer_result().block == 3);
    CHECK(fw.psp->commands() == 0 && fw.smu.fake->sent.empty());
    CHECK(!fw.smu.smu->driver_table().valid() && !fw.psp->buffer_valid());
    check_clean(rig, __LINE__);
  }
  {
    // The PSP refuses its KM ring: the firmware step fails (block 3), and the buffers go back.
    Rig rig(navi2xtest::Kind::kNavi21);
    FirmwareRig fw(navi2xpspside::Fault::kRingRefused);
    BringUpConfig c = rig.config();
    c.firmware = fw.blocks();
    CHECK(!rig.up->init(c) && rig.up->error() == BringUpError::kPsp);
    CHECK(rig.up->sequencer_result().stage == amd_core::BringUpStage::kFirmware && rig.up->sequencer_result().block == 3);
    CHECK(fw.psp->status_psp_failed() && fw.psp->failed_at_ring());
    CHECK(!rig.up->psp_loaded() && !rig.up->smu_started());
    CHECK(fw.smu.count(sw::Message::GetSmuVersion) == 0);
    CHECK(!fw.psp->psp_ready() && !fw.psp->buffer_valid() && !fw.smu.smu->driver_table().valid());
    check_clean(rig, __LINE__);
  }
  {
    // The SMU does not answer its version query: phase 2 fails at the SMU (block 4); the PSP that loaded is suspended again.
    Rig rig(navi2xtest::Kind::kNavi21);
    FirmwareRig fw;
    fw.smu.respond(sw::Message::GetSmuVersion, 0xFF);
    BringUpConfig c = rig.config();
    c.firmware = fw.blocks();
    CHECK(!rig.up->init(c) && rig.up->error() == BringUpError::kSmu);
    CHECK(rig.up->sequencer_result().stage == amd_core::BringUpStage::kHwInitPhase2 && rig.up->sequencer_result().block == 4);
    CHECK(rig.up->smu_status() != hardware::amd_fw::SmuStatus::Ok);
    CHECK(!rig.up->psp_loaded() && !rig.up->smu_started());
    CHECK(!fw.psp->psp_ready() && !fw.smu.smu->driver_table().valid());
    CHECK_EQ(fw.smu.count(sw::Message::DisableAllSmuFeatures), 0);   // the SMU never started, so the teardown sends nothing
    check_clean(rig, __LINE__);
  }
  {
    // The SMU refuses to turn its features off at suspend: reported; fini still takes the rest of the device down.
    Rig rig(navi2xtest::Kind::kNavi21);
    FirmwareRig fw;
    BringUpConfig c = rig.config();
    c.firmware = fw.blocks();
    CHECK(rig.up->init(c));
    fw.smu.respond(sw::Message::DisableAllSmuFeatures, 0xFF);
    CHECK(!rig.up->suspend() && rig.up->error() == BringUpError::kSmu);
    CHECK(rig.up->sequencer_result().stage == amd_core::BringUpStage::kSuspend && rig.up->sequencer_result().block == 4);
    rig.up->fini();
    check_clean(rig, __LINE__);
    CHECK(!fw.psp->psp_ready() && !fw.smu.smu->driver_table().valid());
  }
}

// The SDMA block after the SMU (18; AmdNavi2xSdmaBlock over the bring-up's memory and sdma_platform()): a model F32 runs each ring from
// the block's own ring and slot views when its doorbell is written (NOP and WRITE), so the ring test of 10.3 step 5 completes.
struct SdmaEngines {
  SdmaEngines(Rig& rig_value, uint32_t firmware)
      : rig(rig_value), gfx(rig.mmio, *rig.id.info),
        block(gfx, rig.id, rig.up->memory(), rig.up->sdma_platform(), &rig.doorbells, config(rig.id, firmware)) {
    for (uint32_t i = 0; i < kSdmaMaxInstances; ++i) {
      rig.doorbells.define(uint64_t{sdma_doorbell_slot(i)} * 4).width(8).on_write([this, i](uint64_t v) { run(i, v); });
    }
  }
  static SdmaBlockConfig config(const Navi2xIdentity& id, uint32_t firmware) {
    SdmaBlockConfig c;
    c.cg_flags = effective_cg_flags(id, false);
    c.firmware_version = firmware;
    return c;
  }
  uint32_t* host(uint32_t instance, uint64_t gpu) {
    const SdmaRingMemory& m = block.ring(instance);
    if (gpu >= m.rptr_gpu && gpu < m.rptr_gpu + kSdmaBlockSlotBytes) return &m.rptr_slot.data()[(gpu - m.rptr_gpu) / 4];
    return nullptr;
  }
  void run(uint32_t i, uint64_t wptr_bytes) {
    ++doorbell_writes;
    if (!executing) return;
    if (!smu_was_up) ++before_smu;
    const SdmaRingMemory& m = block.ring(i);
    const uint32_t mask = static_cast<uint32_t>(m.ring.size()) - 1;
    uint32_t r = (m.rptr_slot[0] >> 2) & mask;
    const uint32_t end = static_cast<uint32_t>(wptr_bytes >> 2) & mask;
    while (r != end) {
      const uint32_t header = m.ring[r];
      auto word = [&](uint32_t k) { return m.ring[(r + k) & mask]; };
      uint32_t len = 1;
      if ((header & 0xFF) == 0) {
        len = ((header >> 16) & 0x3FFF) + 1;
      } else if ((header & 0xFF) == 2) {
        const uint32_t count = (word(3) & 0xFFFFF) + 1;
        for (uint32_t k = 0; k < count; ++k)
          if (uint32_t* p = host(i, (word(1) | uint64_t{word(2)} << 32) + 4ull * k)) *p = word(4 + k);
        len = 4 + count;
      } else {
        ++unknown;
        break;
      }
      r = (r + len) & mask;
    }
    m.rptr_slot[0] = static_cast<uint32_t>(wptr_bytes);
    m.rptr_slot[1] = 0;
  }
  Rig& rig;
  AmdNavi2xGfx gfx;
  AmdNavi2xSdmaBlock block;
  bool executing = true;
  bool smu_was_up = false;
  uint32_t doorbell_writes = 0, unknown = 0, before_smu = 0;
};

void test_sdma_block() {
  {
    Rig rig(navi2xtest::Kind::kNavi21);
    FirmwareRig fw;
    SdmaEngines sdma(rig, 0);
    BringUpConfig c = rig.config();
    c.firmware = fw.blocks();
    c.sdma = &sdma.block;
    // The SMU has started when the SDMA start begins (18: SDMA after the SMU).
    rig.nbio.bar.define(0x08020).on_write([&](uint64_t) { sdma.smu_was_up = fw.smu.smu->started(); });
    CHECK(rig.up->init(c));
    CHECK(rig.up->error() == BringUpError::kNone);
    CHECK(sdma.block.running());
    CHECK_EQ(sdma.block.instances(), rig.id.sdma_instances);
    CHECK_EQ(sdma.doorbell_writes, rig.id.sdma_instances);   // one ring test each
    CHECK_EQ(sdma.before_smu, 0);
    CHECK_EQ(sdma.unknown, 0);
    for (uint32_t i = 0; i < sdma.block.instances(); ++i) CHECK(sdma.block.sdma().running(i));
    CHECK(rig.up->late_init());
    // S0ix: SDMA is neither suspended nor started again (15.7 steps 3 and 6).
    CHECK(rig.up->suspend(true));
    CHECK(sdma.block.running() && sdma.block.sdma().running(0));
    CHECK(rig.up->resume(true, false));
    CHECK_EQ(sdma.doorbell_writes, rig.id.sdma_instances);
    // S3: stopped, then started and tested again after the SMU came back.
    CHECK(rig.up->suspend());
    CHECK(!sdma.block.running() && !sdma.block.sdma().running(0));
    CHECK(rig.up->resume(false, false));
    CHECK(sdma.block.running());
    CHECK_EQ(sdma.doorbell_writes, 2 * rig.id.sdma_instances);
    // The GFXOFF hold of the SDMA rings goes to the SMU's CPU-access holds: the first hold sends DisallowGfxOff, the release AllowGfxOff.
    // The graphics core's vote allows GFXOFF, so a hold has to tell the SMU.
    CHECK(fw.smu.smu->set_gfxoff_allowed(true));
    const uint32_t disallow = fw.smu.count(sw::Message::DisallowGfxOff), allow = fw.smu.count(sw::Message::AllowGfxOff);
    rig.up->sdma_platform().set_gfxoff_allowed(true);   // no hold of its own: nothing released, nothing sent
    CHECK_EQ(fw.smu.smu->gfxoff_holds(), 0);
    CHECK_EQ(fw.smu.count(sw::Message::AllowGfxOff), allow);
    rig.up->sdma_platform().set_gfxoff_allowed(false);
    CHECK_EQ(fw.smu.smu->gfxoff_holds(), 1);
    CHECK_EQ(rig.up->sdma_gfxoff_holds(), 1);
    CHECK_EQ(fw.smu.count(sw::Message::DisallowGfxOff), disallow + 1);
    CHECK(!fw.smu.smu->gfxoff_allowed());
    rig.up->sdma_platform().set_gfxoff_allowed(true);
    CHECK_EQ(fw.smu.smu->gfxoff_holds(), 0);
    CHECK_EQ(rig.up->sdma_gfxoff_holds(), 0);
    CHECK_EQ(fw.smu.count(sw::Message::AllowGfxOff), allow + 1);
    CHECK(fw.smu.smu->gfxoff_allowed());
    CHECK_EQ(rig.up->sdma_refused_gfxoff_votes(), 0);
    // A hold the SMU refuses is counted and not released later (the release must not take another user's hold).
    fw.smu.respond(sw::Message::DisallowGfxOff, 0xFF);
    rig.up->sdma_platform().set_gfxoff_allowed(false);
    CHECK_EQ(fw.smu.smu->gfxoff_holds(), 0);
    CHECK_EQ(rig.up->sdma_gfxoff_holds(), 0);
    CHECK_EQ(rig.up->sdma_refused_gfxoff_votes(), 1);
    CHECK(fw.smu.smu->hold_gfxoff() == false);   // (the same refusal for any holder)
    rig.up->sdma_platform().set_gfxoff_allowed(true);
    CHECK_EQ(fw.smu.smu->gfxoff_holds(), 0);
    CHECK_EQ(rig.up->sdma_refused_gfxoff_votes(), 1);
    // The teardown stops the engines and gives the ring memory back before the GPU memory closes.
    rig.up->fini();
    CHECK(!sdma.block.running());
    check_clean(rig, __LINE__);
  }
  {
    // An SDMA block without the firmware blocks is refused before anything is written.
    Rig rig(navi2xtest::Kind::kNavi21);
    SdmaEngines sdma(rig, 0);
    BringUpConfig c = rig.config();
    c.sdma = &sdma.block;
    CHECK(!rig.up->init(c) && rig.up->error() == BringUpError::kBadArgument);
    CHECK(!wrote(rig.nbio.bar, kDoorbellAperEn));
  }
  {
    // The SDMA ring test never completes: hardware init fails at block 5, everything is undone, the PSP suspended again.
    Rig rig(navi2xtest::Kind::kNavi21);
    FirmwareRig fw;
    SdmaEngines sdma(rig, 0);
    sdma.executing = false;
    BringUpConfig c = rig.config();
    c.firmware = fw.blocks();
    c.sdma = &sdma.block;
    CHECK(!rig.up->init(c) && rig.up->error() == BringUpError::kSdma);
    CHECK(rig.up->sequencer_result().block == 5);
    CHECK(sdma.block.step() == SdmaBlockStep::kRingTest);
    CHECK(!sdma.block.running() && !sdma.block.sdma().running(0));
    CHECK(!rig.up->psp_loaded() && !rig.up->smu_started());
    CHECK(!fw.psp->psp_ready());
    check_clean(rig, __LINE__);
    CHECK(bring_up_error_name(BringUpError::kSdma)[0] != '?');
  }
}

void test_flags() {
  Navi2xIdentity id;
  CHECK_EQ(effective_cg_flags(id, false), 0);   // no chip
  id.chip = Chip::kNavi21;
  id.info = chip_info(Chip::kNavi21);
  CHECK_EQ(effective_cg_flags(id, false), id.info->cg_flags);
  CHECK_EQ(effective_cg_flags(id, true), 0);    // 15.3: a Navi 21 VF clears every flag
  CHECK_EQ(effective_pg_flags(id, true), 0);
  CHECK(effective_cg_flags(id, false) & kCgIh);
  id.chip = Chip::kNavi22;
  id.info = chip_info(Chip::kNavi22);
  CHECK_EQ(effective_cg_flags(id, true), id.info->cg_flags);   // the other chips keep the table's flags
  CHECK_EQ(effective_pg_flags(id, true), id.info->pg_flags);
  CHECK(bring_up_error_name(BringUpError::kGmc)[0] != '?' && bring_up_error_name(static_cast<BringUpError>(200))[0] == '?');
  CHECK(bring_up_error_name(BringUpError::kSmu)[0] != '?' && bring_up_error_name(BringUpError::kPsp)[0] != '?' && bring_up_error_name(BringUpError::kSmuImage)[0] != '?');
}

}  // namespace

int main() {
  test_navi21();
  test_raphael();
  test_failures();
  test_firmware_blocks();
  test_firmware_failures();
  test_sdma_block();
  test_flags();
  if (g_failed) {
    printf("AmdNavi2xBringUpTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdNavi2xBringUpTest: all passed\n");
  return 0;
}
