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

// Host test of the MI300 NBIO 7.9, IH and SDMA 4.4.2 blocks (docs/Hardware/AMD/Vega.md 1.5, Vega.Mi300.md 3 step 1, 6, 7) against the
// per-instance register BAR model of FakeAmdGfx9Mi300.hpp:
//   - NBIO common init: the doorbell fence of AID 0 and SHUB_SLV_MODE of the other AIDs through SMN, the interrupt monitor mask, the
//     BACO bits (bare metal only, written only when set), the HDP remap (bare metal with 4 KiB pages), the doorbell aperture and every
//     SDMA route (DOORBELL0 entry on NBIO 0, S2A entry on the engine's AID); a VF writes no route; the IH and VCN routes, the self-ring
//     aperture, the HDP flush with and without remap, fini; failures (absent AID, refused SMN, bad dummy page, device lost);
//   - IH init on OSSSYS 4.4.2 through AmdGfx9Ih's profile constructor: rings 0 and 1 only, IH_CHICKEN 0x18D (bare metal, bus rings),
//     the retry CAM at 0x88 / 0xEA, the IH route; the IV node decode, the fault hub, partition bitmaps, the CP XCC and the SDMA engine
//     of an entry, the retry-CAM release;
//   - SDMA: golden settings, the bare-metal direct-load start, the VF start order, stop with and without a GPU reset, engine reset
//     through the SMU (and its timeout and refusal), trap, clock gating, idle, the HDP flush masks; argument failures write nothing.
#include <stdio.h>
#include <vector>
#include "FakeAmdGfx9Mi300.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreRegisterTables.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Vega/AmdGfx9Mi300Interrupts.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Vega/AmdGfx9Mi300Nbio.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Vega/AmdGfx9Mi300Sdma.hpp"

using namespace hardware::amd_gfx9;
using namespace amdgfx9mi300test;
namespace nbr = hardware::amd_gfx9::reg::mi300::nbio;
namespace sdr = hardware::amd_gfx9::reg::mi300::sdma;
namespace core = hardware::amd_core;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

struct Base {
  explicit Base(uint32_t xcc_mask = 0xFF, uint32_t sdma_mask = 0xFFFF, uint32_t vcn_mask = 0xF)
      : topology(*Mi300Topology::create(xcc_mask, sdma_mask, vcn_mask)), core_mmio(gpu.bar, time),
        mmio(core_mmio, topology, make_bases(topology)) {}
  uint32_t peek(uint64_t byte) { return static_cast<uint32_t>(gpu.bar.peek(byte)); }

  drivertest::FakeDriverTime time;
  FakeMi300Gpu gpu;
  Mi300Topology topology;
  core::AmdCoreMmio core_mmio;
  AmdGfx9Mi300Mmio mmio;
};

Reg seg8(uint32_t index) { return Reg{8, index}; }
Reg seg5(uint32_t index) { return Reg{5, index}; }

// ---- NBIO ----

void test_nbio_common_init() {
  Base b(0b00111111, 0x0FFF, 0x7);   // three AIDs, six XCCs
  for (uint32_t a = 0; a < 3; ++a) {
    if (a == 0) b.gpu.bar.poke(nbio_byte(nbr::kBifBx0BacoCntl), 0x105);
    else b.gpu.set_smn(nbio_smn(a, nbr::kBifBx0BacoCntl), a == 1 ? 0x4u : 0x200u);
  }
  b.gpu.set_smn(nbio_smn(2, nbr::kXccDoorbellFence), 0x3);
  AmdGfx9Mi300Nbio nbio(b.mmio, Mi300NbioConfig{});
  CHECK(nbio.common_init() == Mi300Status::kOk);
  CHECK_EQ(b.peek(nbio_byte(nbr::kXccDoorbellFence)), 0xC0);
  CHECK_EQ(b.gpu.smn(nbio_smn(1, nbr::kXccDoorbellFence)), 1u << 16);
  CHECK_EQ(b.gpu.smn(nbio_smn(2, nbr::kXccDoorbellFence)), 0x3u | (1u << 16));
  CHECK(!b.gpu.smn_written(nbio_smn(3, nbr::kXccDoorbellFence)));
  CHECK_EQ(b.peek(nbio_byte(nbr::kBifcGfxIntMonitorMask)), 0x7FF);
  CHECK_EQ(b.peek(nbio_byte(nbr::kBifBx0BacoCntl)), 0x100);           // BACO_EN and BACO_DUMMY_EN cleared
  CHECK_EQ(b.gpu.smn(nbio_smn(1, nbr::kBifBx0BacoCntl)), 0);
  CHECK_EQ(b.gpu.smn(nbio_smn(2, nbr::kBifBx0BacoCntl)), 0x200);      // neither set: kept
  CHECK(nbio.hdp_remapped());
  CHECK_EQ(b.peek(nbio_byte(nbr::kBifBx0RemapHdpMemFlushCntl)), 0x1A000);
  CHECK_EQ(b.peek(nbio_byte(nbr::kBifBx0RemapHdpRegFlushCntl)), 0x1A004);
  CHECK_EQ(b.peek(nbio_byte(nbr::kBifcDoorbellAccessEnPf)), 0xFFFFF);
  CHECK_EQ(b.peek(nbio_byte(nbr::kRccDev0Epf0RccDoorbellAperEn)) & 1, 1);
  // SDMA routes of the 12 engines: logical 0 on AID 0 slot 0 and logical 5 on AID 1 slot 1, spelled out; the rest from the topology.
  CHECK_EQ(b.peek(nbio_byte(seg8(0xCD01))), 0x200u | (20u << 10));
  CHECK_EQ(b.peek(nbio_byte(seg5(0x7A81))), 1u | (0xEu << 1) | (0xEu << 7) | (20u << 17) | (1u << 28));
  CHECK_EQ(b.peek(nbio_byte(seg8(0xCD06))), 0x264u | (20u << 10));
  CHECK_EQ(b.gpu.smn(nbio_smn(1, seg5(0x7A82))), 1u | (8u << 1) | (8u << 7) | (20u << 17) | (2u << 28));
  for (uint32_t e = 0; e < 12; ++e) {
    const Mi300DoorbellRoute r = *mi300_sdma_doorbell_route(b.topology, e);
    CHECK_EQ(b.peek(nbio_byte(seg8(r.doorbell0_register))), r.doorbell0_value);
    const uint32_t s2a = r.s2a_aid == 0 ? b.peek(nbio_byte(seg5(r.s2a_register))) : b.gpu.smn(nbio_smn(r.s2a_aid, seg5(r.s2a_register)));
    CHECK_EQ(s2a, r.s2a_value);
  }
  CHECK_EQ(b.mmio.misses(), 0);
  // The MMIO HDP flush through the remap hole, then the posting read.
  b.gpu.bar.clear_log();
  nbio.hdp_flush();
  CHECK(b.gpu.bar.wrote_exactly({{0x1A000, 0}}));
  CHECK_EQ(b.gpu.bar.read_count(nbio_byte(nbr::kRccDev0Epf0RccConfigMemsize)), 1);
}

void test_nbio_vf_and_routes() {
  Base b;
  Mi300NbioConfig cfg;
  cfg.virtual_function = true;
  AmdGfx9Mi300Nbio vf(b.mmio, cfg);
  b.gpu.bar.poke(nbio_byte(nbr::kBifBx0BacoCntl), 0x5);
  CHECK(vf.common_init() == Mi300Status::kOk);
  CHECK_EQ(b.peek(nbio_byte(nbr::kBifBx0BacoCntl)), 0x5);            // BACO bits: bare metal only
  CHECK(!vf.hdp_remapped());
  CHECK(b.gpu.bar.writes_to(nbio_byte(nbr::kBifBx0RemapHdpMemFlushCntl)).empty());
  CHECK(b.gpu.bar.writes_to(nbio_byte(seg8(0xCD01))).empty());       // routes are the host's
  CHECK_EQ(b.peek(nbio_byte(nbr::kBifcDoorbellAccessEnPf)), 0xFFFFF);
  b.gpu.bar.clear_log();
  CHECK(vf.set_ih_doorbell_range(true) == Mi300Status::kOk);
  CHECK(vf.set_sdma_doorbell_range(3) == Mi300Status::kOk);
  CHECK(vf.set_selfring_aperture(true, 0x1234500000ull) == Mi300Status::kOk);
  CHECK_EQ(b.gpu.bar.write_count(), 0);
  CHECK(vf.set_sdma_doorbell_range(16) == Mi300Status::kBadConfig);
  // Without the remap the flush goes to the coherency register.
  vf.hdp_flush();
  CHECK(b.gpu.bar.wrote_exactly({{nbio_byte(nbr::kBifBxDev0Epf0Vf0HdpMemCoherencyFlushCntl), 0}}));

  Base m;
  Mi300NbioConfig big;
  big.cpu_page_bytes = 65536;
  AmdGfx9Mi300Nbio nbio(m.mmio, big);
  CHECK(nbio.common_init() == Mi300Status::kOk);
  CHECK(!nbio.hdp_remapped());                                        // 64 KiB pages: no remap
  // IH route, with and without doorbells.
  CHECK(nbio.set_ih_doorbell_range(true) == Mi300Status::kOk);
  CHECK_EQ(m.peek(nbio_byte(seg8(0xCD00))), 0x340u | (8u << 10));
  CHECK_EQ(m.peek(nbio_byte(seg5(0x7A83))), 1u | (8u << 17));
  CHECK(nbio.set_ih_doorbell_range(false) == Mi300Status::kOk);
  CHECK_EQ(m.peek(nbio_byte(seg8(0xCD00))), 0x340u);
  CHECK_EQ(m.peek(nbio_byte(seg5(0x7A83))), 1u);
  CHECK(!nbio.ih_doorbell_range(0xF4, true));                          // not the IH slot of layout 1
  // VCN on AID 2 (fence enable, through SMN) and GC 9.5.0's size.
  CHECK(nbio.set_vcn_doorbell_range(Mi300Gc::k943, 2, 0x370) == Mi300Status::kOk);
  CHECK_EQ(m.peek(nbio_byte(seg8(0xCD13))), 0x370u | (9u << 10) | (4u << 16));
  CHECK_EQ(m.gpu.smn(nbio_smn(2, seg5(0x7A84))), 1u | (4u << 1) | (4u << 7) | (9u << 17) | (4u << 28));
  CHECK(nbio.set_vcn_doorbell_range(Mi300Gc::k950, 0, 0x360) == Mi300Status::kOk);
  CHECK_EQ(m.peek(nbio_byte(seg8(0xCD11))), 0x360u | (0xBu << 10));
  CHECK(nbio.set_vcn_doorbell_range(Mi300Gc::k943, 4, 0x360) == Mi300Status::kBadConfig);
  CHECK(nbio.set_vcn_doorbell_range(Mi300Gc::k943, 1, 0x400) == Mi300Status::kBadConfig);   // above 10 bits
  // Interrupt control.
  m.gpu.bar.poke(nbio_byte(nbr::kBifBx0InterruptCntl), 0x10F);
  CHECK(nbio.program_interrupt_control(0x12345600ull) == Mi300Status::kOk);
  CHECK_EQ(m.peek(nbio_byte(nbr::kBifBx0InterruptCntl2)), 0x123456);
  CHECK_EQ(m.peek(nbio_byte(nbr::kBifBx0InterruptCntl)), 0x106);
  CHECK(nbio.program_interrupt_control(0x12345680ull) == Mi300Status::kBadConfig);
  CHECK(nbio.program_interrupt_control(1ull << 40) == Mi300Status::kBadConfig);
  // Self-ring aperture and fini.
  CHECK(nbio.set_selfring_aperture(true, 0x3FC00000000ull) == Mi300Status::kOk);
  CHECK_EQ(m.peek(nbio_byte(nbr::kBifBxPf0DoorbellSelfringGpaAperBaseLow)), 0);
  CHECK_EQ(m.peek(nbio_byte(nbr::kBifBxPf0DoorbellSelfringGpaAperBaseHigh)), 0x3FC);
  CHECK_EQ(m.peek(nbio_byte(nbr::kBifBxPf0DoorbellSelfringGpaAperCntl)), 0x3);
  CHECK(nbio.fini() == Mi300Status::kOk);
  CHECK_EQ(m.peek(nbio_byte(nbr::kBifBxPf0DoorbellSelfringGpaAperCntl)), 0);
  CHECK_EQ(m.peek(nbio_byte(nbr::kRccDev0Epf0RccDoorbellAperEn)) & 1, 0);
}

void test_nbio_failures() {
  {
    Base b;
    b.gpu.bar.define(nbio_byte(nbr::kXccDoorbellFence)).on_read([](uint64_t) -> uint64_t { return 0xFFFFFFFFu; });
    AmdGfx9Mi300Nbio nbio(b.mmio, Mi300NbioConfig{});
    CHECK(nbio.common_init() == Mi300Status::kDeviceLost);
  }
  {
    // NBIO segment 5 so high that its registers have no SMN form on AID 1-3: the SMN access is refused.
    Base b;
    Mi300Bases high = make_bases(b.topology);
    high.nbio.base[5] = 0x40000000u;
    AmdGfx9Mi300Mmio far(b.core_mmio, b.topology, high);
    AmdGfx9Mi300Nbio nbio(far, Mi300NbioConfig{});
    CHECK(nbio.common_init() == Mi300Status::kFirmware);
  }
  {
    Base b;
    Mi300Bases missing = make_bases(b.topology);
    missing.nbio.count = 8;
    AmdGfx9Mi300Mmio bad(b.core_mmio, b.topology, missing);
    AmdGfx9Mi300Nbio nbio(bad, Mi300NbioConfig{});
    CHECK(nbio.common_init() == Mi300Status::kMissingBase);
    CHECK(nbio.set_ih_doorbell_range(true) == Mi300Status::kMissingBase);
    CHECK(!nbio.ih_interrupt_control(0));
    CHECK_EQ(b.gpu.bar.write_count(), 0);
  }
}

// ---- IH ----

class FakeIhPlatform final : public IAmdGfx9IhPlatform {
 public:
  bool enable_bus_mastering() override {
    ++bus_master;
    return true;
  }
  bool psp_program_register(uint32_t id, uint32_t value) override {
    psp.push_back({id, value});
    return true;
  }
  int bus_master = 0;
  std::vector<std::pair<uint32_t, uint32_t>> psp;
};

struct IhRig : Base {
  explicit IhRig(bool vf)
      : nbio(mmio, vf_config(vf)), doorbells("doorbells", 0x1000 * 8), wb_memory(core::AmdCoreWriteback::kWords),
        wb(ArrayView<uint32_t>(wb_memory.data(), wb_memory.size()), 0x80000000ull),
        ih(core_mmio, ih_profile_mi300(), *mi300_osssys_base(mmio), nbio, wb, &doorbells) {
    for (uint32_t i = 0; i < kIhRingCount; ++i) {
      memory[i].assign(ih_ring_bytes(i) / 4, 0);
      rings[i] = {ArrayView<uint32_t>(memory[i].data(), memory[i].size()), 0x100000000ull + 0x100000ull * i, true};
    }
    config.ih_doorbell_index = kMi300DoorbellIhRing0;
    config.virtual_function = vf;
    config.dummy_page_bus_address = 0x7000;
  }
  static Mi300NbioConfig vf_config(bool vf) {
    Mi300NbioConfig c;
    c.virtual_function = vf;
    return c;
  }
  IhStatus init() { return ih.init(config, ArrayView<const IhRingMemory>(rings, kIhRingCount), platform); }
  uint32_t oss(uint32_t index) { return peek(4ull * (kOsssysBase + index)); }

  AmdGfx9Mi300Nbio nbio;
  drivertest::RegisterModel doorbells;
  std::vector<uint32_t> wb_memory;
  core::AmdCoreWriteback wb;
  AmdGfx9Ih ih;
  FakeIhPlatform platform;
  std::vector<uint32_t> memory[kIhRingCount];
  IhRingMemory rings[kIhRingCount];
  IhConfig config;
};

void test_ih_init() {
  const IhProfile p = ih_profile_mi300();
  CHECK(p.variant == IhVariant::kVega20);
  CHECK(p.ring_present[0] && p.ring_present[1] && !p.ring_present[2]);
  CHECK_EQ(p.chicken, 0x18D);
  CHECK_EQ(p.retry_int_cam_cntl, 0xEA);
  {
    IhRig rig(false);
    CHECK(rig.init() == IhStatus::kOk);
    CHECK(rig.ih.enabled());
    // Ring 0 and ring 1 (Vega 20 indices), ring 2 never touched.
    CHECK_EQ(rig.oss(0x81), static_cast<uint32_t>(0x100000000ull >> 8));
    CHECK_EQ(rig.oss(0x82), 0x0);
    CHECK_EQ(rig.oss(0x8D), static_cast<uint32_t>(0x100100000ull >> 8));
    CHECK_EQ(rig.oss(0x87), 0x340u | (1u << 28));
    CHECK_EQ(rig.oss(0x93), 0x342u | (1u << 28));
    CHECK(rig.gpu.bar.writes_to(4ull * (kOsssysBase + 0x98)).empty());
    const uint32_t c0 = rig.oss(0x80), c1 = rig.oss(0x8C);
    CHECK_EQ(c0 & 1, 1);
    CHECK_EQ((c0 >> 1) & 0x1F, 16);           // 256 KiB / 4 = 2^16
    CHECK_EQ((c0 >> 17) & 1, 1);              // ENABLE_INTR on ring 0
    CHECK_EQ((c0 >> 21) & 1, 1);              // RPTR_REARM (MSI)
    CHECK_EQ((c0 >> 28) & 7, 1);              // bus address
    CHECK_EQ((c1 >> 9) & 1, 1);               // RB_FULL_DRAIN_ENABLE on ring 1
    CHECK_EQ((c1 >> 1) & 0x1F, 10);
    CHECK_EQ(rig.oss(0x18D) & 0x10, 0x10);    // GPA mode, bare metal, bus rings
    CHECK(rig.gpu.bar.writes_to(4ull * (kOsssysBase + 0x18C)).empty());
    CHECK_EQ(rig.oss(0x88), 0x346u | (1u << 28));
    CHECK_EQ(rig.oss(0xEA) & (1u << 16), 1u << 16);
    CHECK(rig.gpu.bar.writes_to(4ull * (kOsssysBase + 0xE9)).empty());
    // NBIO: the interrupt control and the IH route.
    CHECK_EQ(rig.peek(nbio_byte(nbr::kBifBx0InterruptCntl2)), 0x70);
    CHECK_EQ(rig.peek(nbio_byte(seg8(0xCD00))), 0x340u | (8u << 10));
    CHECK_EQ(rig.platform.bus_master, 1);
    CHECK(rig.platform.psp.empty());
    CHECK_EQ(rig.mmio.misses(), 0);
    CHECK(rig.ih.disable() == IhStatus::kOk);
    CHECK_EQ(rig.oss(0x80) & 1, 0);
  }
  {
    // A VF: IH_RB_CNTL through the PSP (IDs 0 and 1 only), no GPA bit, no route.
    IhRig rig(true);
    CHECK(rig.init() == IhStatus::kOk);
    bool ring2 = false;
    for (const auto& w : rig.platform.psp) ring2 |= w.first == 2;
    CHECK(!ring2);
    CHECK(!rig.platform.psp.empty());
    CHECK(rig.gpu.bar.writes_to(4ull * (kOsssysBase + 0x18D)).empty());
    CHECK(rig.gpu.bar.writes_to(nbio_byte(seg8(0xCD00))).empty());
  }
  {
    // A wrong IH doorbell index cannot be routed: init fails at step 5 and leaves nothing on.
    IhRig rig(false);
    rig.config.ih_doorbell_index = 0x1A8;
    CHECK(rig.init() == IhStatus::kNbioFailed);
    CHECK(!rig.ih.enabled());
    CHECK_EQ(rig.wb.used(), 0);
  }
}

core::IvEntry iv(uint8_t client, uint8_t node, uint8_t vmid = 0) {
  core::IvEntry e;
  e.client = client;
  e.node = node;
  e.vmid = vmid;
  return e;
}

void test_iv_routing() {
  namespace cl = core::reg::client_soc15;
  // 6.1 table.
  const uint8_t xcc_of_node[16] = {0xFF, 0, 1, 0xFE, 0xFF, 2, 3, 0xFE, 0xFF, 4, 5, 0xFE, 0xFF, 6, 7, 0xFE};
  for (uint32_t n = 0; n < 16; ++n) {
    const Optional<Mi300IhNode> d = mi300_decode_ih_node(n);
    if (xcc_of_node[n] == 0xFE) {
      CHECK(!d.has_value());
      continue;
    }
    CHECK(d.has_value());
    CHECK_EQ(d->aid, n / 4);
    CHECK_EQ(d->xcd, xcc_of_node[n] != 0xFF);
    if (d->xcd) {
      CHECK_EQ(d->physical_xcc, xcc_of_node[n]);
      CHECK_EQ(*mi300_xcc_ih_node(xcc_of_node[n]), n);
    }
  }
  CHECK(!mi300_decode_ih_node(16).has_value());
  CHECK(!mi300_xcc_ih_node(8).has_value());
  CHECK_EQ(*mi300_aid_ih_node(3), 12);
  CHECK(!mi300_aid_ih_node(4).has_value());

  const Mi300Topology full = *Mi300Topology::create(0xFF, 0xFFFF, 0xF);
  const Mi300Topology holed = *Mi300Topology::create(0b1010, 0x00FF, 0x3);   // XCCs 1 and 3, AIDs 0 and 1
  CHECK_EQ(*mi300_fault_hub(full, iv(cl::kVmc, 4)), 9);
  CHECK_EQ(*mi300_fault_hub(full, iv(cl::kVmc, 14)), 11);                    // an XCD's node still names its AID's MMHUB
  CHECK_EQ(*mi300_fault_hub(full, iv(cl::kUtcl2, 6)), 3);
  CHECK_EQ(*mi300_fault_hub(holed, iv(cl::kUtcl2, 6)), 1);                   // physical XCC 3 = logical 1
  CHECK(!mi300_fault_hub(holed, iv(cl::kUtcl2, 1)).has_value());             // XCC 0 absent
  CHECK(!mi300_fault_hub(holed, iv(cl::kVmc, 8)).has_value());               // AID 2 absent
  CHECK(!mi300_fault_hub(full, iv(cl::kUtcl2, 4)).has_value());              // an AID node for UTCL2
  CHECK(!mi300_fault_hub(full, iv(cl::kGrbmCp, 1)).has_value());
  CHECK(!mi300_fault_hub(full, iv(cl::kVmc, 3)).has_value());                // reserved node

  // 6.5 bitmaps.
  CHECK_EQ(mi300_partition_interrupt_bitmap(0b11), 0b111);
  CHECK_EQ(mi300_partition_interrupt_bitmap(0b1100), 0x70);
  CHECK_EQ(mi300_partition_interrupt_bitmap(0b10), 0b101);
  CHECK_EQ(mi300_partition_interrupt_bitmap(0xFF), 0x7777);
  const uint32_t bm = mi300_partition_interrupt_bitmap(0b1100);   // DPX partition 1 of a 4-XCC part... AID 1's XCCs
  CHECK(mi300_partition_accepts(full, 1, bm, 0xFF00, iv(cl::kGrbmCp, 5, 9)));
  CHECK(mi300_partition_accepts(full, 1, bm, 0xFF00, iv(cl::kSdma0, 4, 8)));   // the AID node
  CHECK(!mi300_partition_accepts(full, 1, bm, 0xFF00, iv(cl::kGrbmCp, 1, 9)));
  CHECK(!mi300_partition_accepts(full, 1, bm, 0xFF00, iv(cl::kGrbmCp, 5, 2)));  // not its VMID
  const Mi300Topology one_aid = *Mi300Topology::create(0b11, 0x000F, 0x1);
  CHECK(mi300_partition_accepts(one_aid, 0, 0, 0, iv(cl::kGrbmCp, 2, 3)));
  CHECK(!mi300_partition_accepts(one_aid, 1, 0xFFFF, 0xFFFF, iv(cl::kGrbmCp, 2, 3)));

  // 6.6 CP and SDMA entries.
  CHECK_EQ(*mi300_cp_entry_xcc(full, iv(cl::kGrbmCp, 10)), 5);
  CHECK_EQ(*mi300_cp_entry_xcc(holed, iv(cl::kGrbmCp, 2)), 0);
  CHECK(!mi300_cp_entry_xcc(full, iv(cl::kGrbmCp, 8)).has_value());
  CHECK_EQ(*mi300_sdma_entry_engine(full, iv(cl::kSdma1, 8), false), 9);
  CHECK_EQ(*mi300_sdma_entry_engine(full, iv(cl::kAcp, 13), false), 14);     // SDMA2 on AID 3, from an XCD node
  CHECK_EQ(*mi300_sdma_entry_engine(full, iv(cl::kDce, 0), false), 3);
  CHECK(!mi300_sdma_entry_engine(holed, iv(cl::kSdma0, 8), false).has_value());
  CHECK(!mi300_sdma_entry_engine(full, iv(cl::kVmc, 0), false).has_value());
  const Mi300Topology vf = *Mi300Topology::create(0x1, 0x3, 0x1);
  CHECK_EQ(*mi300_sdma_entry_engine(vf, iv(cl::kAcp, 0), true), 0);
  CHECK_EQ(*mi300_sdma_entry_engine(vf, iv(cl::kDce, 0), true), 1);
  CHECK(!mi300_sdma_entry_engine(vf, iv(cl::kSdma0, 0), true).has_value());

  // 6.4: retry fault fields and the CAM release.
  core::IvEntry f = iv(cl::kUtcl2, 1);
  f.data[1] = 0x80;
  f.data[2] = 0xFFFF;
  CHECK(mi300_is_retry_fault(f));
  CHECK_EQ(mi300_retry_cam_index(f), 0x3FF);
  drivertest::RegisterModel doorbells("doorbells", 0x1000 * 8);
  CHECK(mi300_release_retry_cam(doorbells, 0x123));
  CHECK(doorbells.wrote_exactly({{0x346 * 4, 0x123}}));
  drivertest::RegisterModel tiny("tiny", 0x100);
  CHECK(!mi300_release_retry_cam(tiny, 1));
}

// ---- SDMA ----

class FakeSmu final : public IAmdGfx9Mi300SdmaPlatform {
 public:
  bool smu_message(uint32_t message, uint32_t parameter) override {
    messages.push_back({message, parameter});
    if (on_message) on_message(parameter);
    return ok;
  }
  std::vector<std::pair<uint32_t, uint32_t>> messages;
  std::function<void(uint32_t)> on_message;
  bool ok = true;
};

Mi300SdmaQueue queue(uint32_t e) {
  Mi300SdmaQueue q;
  q.ring_address = 0x40000000ull + 0x10000ull * e;
  q.ring_bytes = 4096;
  q.rptr_writeback = 0x80000100ull + 8 * e;
  q.wptr_poll = 0x80000200ull + 8 * e;
  q.wptr_bytes = 0x40;
  return q;
}

void test_sdma_start() {
  Base b(0xFF, 0x00FF, 0x3);
  FakeSmu smu;
  AmdGfx9Mi300Sdma sdma(b.mmio, smu);
  for (uint32_t d = 0; d < 8; ++d) b.gpu.bar.poke(sdma_byte(d, sdr::kSdmaGbAddrConfig), 0x7FFFFFFF);
  CHECK(sdma.apply_golden() == Mi300Status::kOk);
  CHECK_EQ(b.peek(sdma_byte(5, sdr::kSdmaGbAddrConfig)), (0x7FFFFFFFu & ~(7u << 12) & ~(7u << 3)) | (4u << 12));
  CHECK_EQ(b.peek(sdma_byte(5, sdr::kSdmaGbAddrConfigRead)), 4u << 12);

  std::vector<Mi300SdmaQueue> qs;
  for (uint32_t e = 0; e < 8; ++e) qs.push_back(queue(e));
  const uint32_t microcode[3] = {0x11, 0x22, 0x33};
  Mi300SdmaStart o;
  o.direct_load = true;
  o.microcode = ArrayView<const uint32_t>(microcode, 3);
  o.firmware_version = 0x2A;
  CHECK(sdma.start(0b00100001, ArrayView<const Mi300SdmaQueue>(qs.data(), qs.size()), o) == Mi300Status::kOk);
  for (uint32_t e : {0u, 5u}) {
    CHECK(b.gpu.bar.writes_to(sdma_byte(e, sdr::kSdmaUcodeData)) == std::vector<uint64_t>({0x11, 0x22, 0x33}));
    CHECK(b.gpu.bar.writes_to(sdma_byte(e, sdr::kSdmaUcodeAddr)) == std::vector<uint64_t>({0, 0x2A}));
    CHECK_EQ(b.peek(sdma_byte(e, sdr::kSdmaF32Cntl)) & 1, 0);
    CHECK_EQ(b.peek(sdma_byte(e, sdr::kSdmaPhase0Quantum)), 0x2000);
    CHECK_EQ(b.peek(sdma_byte(e, sdr::kSdmaPhase2Quantum)), 0x2000);
    CHECK_EQ(b.peek(sdma_byte(e, sdr::kSdmaUtcl1Timeout)), 0x00800080);
    const uint32_t cntl = b.peek(sdma_byte(e, sdr::kSdmaCntl));
    CHECK_EQ(cntl, (1u << 18) | (1u << 1) | (1u << 28));    // AUTO_CTXSW, UTC_L1, CTXEMPTY_INT
    const uint32_t rb = b.peek(sdma_byte(e, sdr::kSdmaGfxRbCntl));
    CHECK_EQ(rb, 1u | (10u << 1) | (1u << 12));
    CHECK_EQ(b.peek(sdma_byte(e, sdr::kSdmaGfxRbBase)), static_cast<uint32_t>(qs[e].ring_address >> 8));
    CHECK_EQ(b.peek(sdma_byte(e, sdr::kSdmaGfxRbRptrAddrLo)), static_cast<uint32_t>(qs[e].rptr_writeback));
    CHECK_EQ(b.peek(sdma_byte(e, sdr::kSdmaGfxDoorbell)), 1u << 28);
    CHECK_EQ(b.peek(sdma_byte(e, sdr::kSdmaGfxDoorbellOffset)), (0x200u + 20 * e) << 2);
    CHECK_EQ(b.peek(sdma_byte(e, sdr::kSdmaGfxRbWptr)), 0x40);
    CHECK_EQ(b.peek(sdma_byte(e, sdr::kSdmaGfxMinorPtrUpdate)), 0);
    CHECK(b.gpu.bar.writes_to(sdma_byte(e, sdr::kSdmaGfxMinorPtrUpdate)) == std::vector<uint64_t>({1, 0}));
    CHECK_EQ(b.peek(sdma_byte(e, sdr::kSdmaGfxRbWptrPollCntl)) & 4, 0);   // bare metal: no F32 poll
    CHECK_EQ(b.peek(sdma_byte(e, sdr::kSdmaGfxRbWptrPollAddrLo)), static_cast<uint32_t>(qs[e].wptr_poll));
    CHECK_EQ(b.peek(sdma_byte(e, sdr::kSdmaGfxIbCntl)) & 1, 1);
    CHECK(b.gpu.bar.writes_to(sdma_byte(e, sdr::kSdmaPageRbCntl)).empty());   // the page queue is never used
  }
  CHECK(b.gpu.bar.writes_to(sdma_byte(1, sdr::kSdmaGfxRbCntl)).empty());
  CHECK_EQ(b.mmio.misses(), 0);

  // GC 9.5.0 (SDMA 4.4.5): no CTXEMPTY_INT_ENABLE; PSP-loaded firmware: no microcode and no HALT writes.
  Mi300SdmaStart psp;
  psp.gc = Mi300Gc::k950;
  psp.time_slice = 0;
  b.gpu.bar.clear_log();
  CHECK(sdma.start(0b10, ArrayView<const Mi300SdmaQueue>(qs.data(), qs.size()), psp) == Mi300Status::kOk);
  CHECK_EQ(b.peek(sdma_byte(1, sdr::kSdmaCntl)), (1u << 18) | (1u << 1));
  CHECK(b.gpu.bar.writes_to(sdma_byte(1, sdr::kSdmaUcodeData)).empty());
  CHECK(b.gpu.bar.writes_to(sdma_byte(1, sdr::kSdmaF32Cntl)).empty());
  CHECK(b.gpu.bar.writes_to(sdma_byte(1, sdr::kSdmaPhase0Quantum)).empty());

  // Argument failures write nothing.
  b.gpu.bar.clear_log();
  CHECK(sdma.start(0x100, ArrayView<const Mi300SdmaQueue>(qs.data(), qs.size()), psp) == Mi300Status::kBadConfig);
  CHECK(sdma.start(0, ArrayView<const Mi300SdmaQueue>(qs.data(), qs.size()), psp) == Mi300Status::kBadConfig);
  CHECK(sdma.start(0b1000, ArrayView<const Mi300SdmaQueue>(qs.data(), 3), psp) == Mi300Status::kBadConfig);
  std::vector<Mi300SdmaQueue> bad = qs;
  bad[2].ring_bytes = 3000;
  CHECK(sdma.start(0b100, ArrayView<const Mi300SdmaQueue>(bad.data(), bad.size()), psp) == Mi300Status::kBadConfig);
  bad = qs;
  bad[2].ring_address = 1ull << 48;
  CHECK(sdma.start(0b100, ArrayView<const Mi300SdmaQueue>(bad.data(), bad.size()), psp) == Mi300Status::kBadConfig);
  bad = qs;
  bad[2].rptr_writeback |= 2;
  CHECK(sdma.start(0b100, ArrayView<const Mi300SdmaQueue>(bad.data(), bad.size()), psp) == Mi300Status::kBadConfig);
  Mi300SdmaStart no_image;
  no_image.direct_load = true;
  CHECK(sdma.start(0b100, ArrayView<const Mi300SdmaQueue>(qs.data(), qs.size()), no_image) == Mi300Status::kBadConfig);
  Mi300SdmaStart vf_direct;
  vf_direct.virtual_function = true;
  vf_direct.direct_load = true;
  vf_direct.microcode = ArrayView<const uint32_t>(microcode, 3);
  CHECK(sdma.start(0b100, ArrayView<const Mi300SdmaQueue>(qs.data(), qs.size()), vf_direct) == Mi300Status::kBadConfig);
  CHECK_EQ(b.gpu.bar.write_count(), 0);
}

void test_sdma_vf_stop_reset() {
  Base b(0b0110, 0x00F0, 0x3);   // a VF-like slice: XCCs 1-2, engines 4-7 (AID 1)
  FakeSmu smu;
  AmdGfx9Mi300Sdma sdma(b.mmio, smu);
  std::vector<Mi300SdmaQueue> qs;
  for (uint32_t e = 0; e < 4; ++e) qs.push_back(queue(e));
  Mi300SdmaStart vf;
  vf.virtual_function = true;
  b.gpu.bar.poke(sdma_byte(4, sdr::kSdmaCntl), 1u << 18);
  CHECK(sdma.start(0b1, ArrayView<const Mi300SdmaQueue>(qs.data(), qs.size()), vf) == Mi300Status::kOk);
  // Logical 0 = physical 4: context switching off and halted first, then on and un-halted after the queue.
  CHECK(b.gpu.bar.writes_to(sdma_byte(4, sdr::kSdmaF32Cntl)) == std::vector<uint64_t>({1, 0}));
  const std::vector<uint64_t> cntl = b.gpu.bar.writes_to(sdma_byte(4, sdr::kSdmaCntl));
  CHECK(!cntl.empty() && (cntl.front() & (1u << 18)) == 0);
  CHECK_EQ(b.peek(sdma_byte(4, sdr::kSdmaCntl)) & (1u << 18), 1u << 18);
  CHECK_EQ(b.peek(sdma_byte(4, sdr::kSdmaGfxRbWptrPollCntl)) & 4, 4);   // F32 poll on a VF
  CHECK_EQ(b.peek(sdma_byte(4, sdr::kSdmaGfxDoorbellOffset)), 0x200u << 2);
  CHECK(b.gpu.bar.writes_to(sdma_byte(0, sdr::kSdmaCntl)).empty());

  // Stop: bare metal during a GPU reset leaves HALT alone; otherwise halts.
  Mi300SdmaStart bm;
  CHECK(sdma.start(0xF, ArrayView<const Mi300SdmaQueue>(qs.data(), qs.size()), bm) == Mi300Status::kOk);
  b.gpu.bar.clear_log();
  CHECK(sdma.stop(0b10, false, true) == Mi300Status::kOk);
  CHECK_EQ(b.peek(sdma_byte(5, sdr::kSdmaGfxRbCntl)) & 1, 0);
  CHECK_EQ(b.peek(sdma_byte(5, sdr::kSdmaGfxIbCntl)) & 1, 0);
  CHECK_EQ(b.peek(sdma_byte(5, sdr::kSdmaCntl)) & 2, 0);
  CHECK_EQ(b.peek(sdma_byte(5, sdr::kSdmaGfxDoorbell)), 0);
  CHECK(b.gpu.bar.writes_to(sdma_byte(5, sdr::kSdmaF32Cntl)).empty());
  CHECK(sdma.stop(0b100, false, false) == Mi300Status::kOk);
  CHECK_EQ(b.peek(sdma_byte(6, sdr::kSdmaF32Cntl)) & 1, 1);
  CHECK(sdma.stop(0b1000, true, true) == Mi300Status::kOk);             // a VF always halts
  CHECK_EQ(b.peek(sdma_byte(7, sdr::kSdmaF32Cntl)) & 1, 1);
  CHECK(sdma.stop(0x10, false, false) == Mi300Status::kBadConfig);

  // 7.7 reset of logical 2 (physical 6): ResetSDMA with 1 << 6, 50 us, HALT polled to 0, restart without microcode.
  smu.on_message = [&](uint32_t) { b.gpu.bar.poke(sdma_byte(6, sdr::kSdmaF32Cntl), 0); };
  b.gpu.bar.clear_log();
  const uint64_t before = b.time.total_delay_us();
  Mi300SdmaStart direct;
  direct.direct_load = true;
  CHECK(sdma.reset_engine(2, queue(2), direct) == Mi300Status::kOk);
  CHECK_EQ(smu.messages.size(), 1);
  CHECK_EQ(smu.messages[0].first, 0x4D);
  CHECK_EQ(smu.messages[0].second, 1u << 6);
  CHECK(b.time.total_delay_us() - before >= 50);
  CHECK(b.gpu.bar.writes_to(sdma_byte(6, sdr::kSdmaUcodeData)).empty());
  CHECK_EQ(b.peek(sdma_byte(6, sdr::kSdmaGfxRbCntl)) & 1, 1);
  CHECK_EQ(b.peek(sdma_byte(6, sdr::kSdmaF32Cntl)) & 1, 0);
  // The firmware does not restart: kTimeout. The SMU refuses: kFirmware. A VF: kNotSupported. Out of range: kBadConfig.
  smu.on_message = nullptr;
  CHECK(sdma.reset_engine(2, queue(2), direct) == Mi300Status::kTimeout);
  smu.ok = false;
  CHECK(sdma.reset_engine(2, queue(2), direct) == Mi300Status::kFirmware);
  Mi300SdmaStart vfo;
  vfo.virtual_function = true;
  CHECK(sdma.reset_engine(2, queue(2), vfo) == Mi300Status::kNotSupported);
  CHECK(sdma.reset_engine(4, queue(2), direct) == Mi300Status::kBadConfig);
}

void test_sdma_misc() {
  Base b(0xFF, 0x00FF, 0x3);
  FakeSmu smu;
  AmdGfx9Mi300Sdma sdma(b.mmio, smu);
  CHECK(sdma.set_trap(true) == Mi300Status::kOk);
  CHECK_EQ(b.peek(sdma_byte(7, sdr::kSdmaCntl)) & 1, 1);
  CHECK(sdma.set_trap(false) == Mi300Status::kOk);
  CHECK_EQ(b.peek(sdma_byte(7, sdr::kSdmaCntl)) & 1, 0);
  for (uint32_t d = 0; d < 8; ++d) b.gpu.bar.poke(sdma_byte(d, sdr::kSdmaClkCtrl), 0xFF000100u);
  CHECK(sdma.set_clock_gating(true) == Mi300Status::kOk);
  CHECK_EQ(b.peek(sdma_byte(3, sdr::kSdmaClkCtrl)), 0x03000100u);   // SOFT_OVERRIDE6/7 kept
  b.gpu.bar.clear_log();
  CHECK(sdma.set_clock_gating(true) == Mi300Status::kOk);
  CHECK_EQ(b.gpu.bar.write_count(), 0);                               // already gated: no writes
  CHECK(sdma.set_clock_gating(false) == Mi300Status::kOk);
  CHECK_EQ(b.peek(sdma_byte(3, sdr::kSdmaClkCtrl)), 0xFF000100u);
  CHECK(!sdma.idle());
  for (uint32_t d = 0; d < 8; ++d) b.gpu.bar.poke(sdma_byte(d, sdr::kSdmaStatusReg), 1);
  CHECK(sdma.idle());
  b.gpu.bar.poke(sdma_byte(4, sdr::kSdmaStatusReg), 0xFFFFFFFF);
  CHECK(!sdma.idle());
  // 7.6 HDP flush masks.
  CHECK_EQ(mi300_sdma_hdp_flush_mask(0), 1u << 10);
  CHECK_EQ(mi300_sdma_hdp_flush_mask(7), 1u << 13);
  CHECK_EQ(mi300_compute_hdp_flush_mask(3), 1u << 5);
  CHECK_EQ(kMi300KiqHdpFlushMask, 1u << 9);
  // 7.7 reset gate: bare metal, the MEC version floor per GC, and SMU support.
  CHECK(mi300_sdma_reset_supported(Mi300Gc::k943, false, 0xB0, true));
  CHECK(!mi300_sdma_reset_supported(Mi300Gc::k943, false, 0xAF, true));
  CHECK(mi300_sdma_reset_supported(Mi300Gc::k944, false, 0xB0, true));
  CHECK(mi300_sdma_reset_supported(Mi300Gc::k950, false, 0xF, true));
  CHECK(!mi300_sdma_reset_supported(Mi300Gc::k950, false, 0xE, true));
  CHECK(!mi300_sdma_reset_supported(Mi300Gc::k943, true, 0xFF, true));
  CHECK(!mi300_sdma_reset_supported(Mi300Gc::k943, false, 0xFF, false));
}

}  // namespace

int main() {
  test_nbio_common_init();
  test_nbio_vf_and_routes();
  test_nbio_failures();
  test_ih_init();
  test_iv_routing();
  test_sdma_start();
  test_sdma_vf_stop_reset();
  test_sdma_misc();
  if (g_failed) {
    printf("AmdGfx9Mi300BlocksTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdGfx9Mi300BlocksTest: all passed\n");
  return 0;
}
