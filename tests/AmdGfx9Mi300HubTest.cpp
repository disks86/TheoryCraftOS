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

// Host test of the MI300 register access and VM hubs (docs/Hardware/AMD/Vega.Mi300.md 2.1, 2.2, 4, 5, 9.5) against a register BAR
// model with one region per XCC, AID and engine: the bases check and the discovery copy (segment 8 supplied), instance resolution
// with a holed XCC mask, the SMN path of AID 1-3, GFXHUB 1.2 on a partition's XCCs (bare metal, VF through the RLC path, PDB0 attached
// to the CPU), MMHUB 1.8 on every AID (the DAGB snoop bits, PDB0 without the CPU, the VF with the L1 TLB through the PSP), both
// fault-default rules, both disables, the heavyweight-first flush and its timeout, the GMC-init legacy flush of every hub, the fault
// status, the XGMI information and the framebuffer location. A thread test runs flushes of different hubs at once.
#include <stdio.h>
#include <mutex>
#include <thread>
#include <vector>
#include "FakeAmdGfx9Mi300.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Vega/AmdGfx9Mi300Hub.hpp"

using namespace hardware::amd_gfx9;
using namespace amdgfx9mi300test;
namespace gcr = hardware::amd_gfx9::reg::mi300::gc;
namespace mhr = hardware::amd_gfx9::reg::mi300::mmhub;
namespace nbr = hardware::amd_gfx9::reg::mi300::nbio;
namespace core = hardware::amd_core;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

const hub::Layout& G = reg::mi300::hub::kGfxhub1_2;
const hub::Layout& M = reg::mi300::hub::kMmhub1_8;

Reg at(Reg r, uint32_t by) { return Reg{r.segment, r.offset + by}; }

class FakePlatform final : public IAmdGfx9Mi300HubPlatform {
 public:
  bool rlc_write(uint32_t physical_xcc, uint32_t word, uint32_t value) override {
    rlc.push_back({physical_xcc, word, value});
    return rlc_ok;
  }
  bool psp_program_register(uint32_t id, uint32_t value) override {
    psp.push_back({id, value});
    return psp_ok;
  }
  struct Rlc {
    uint32_t xcc, word, value;
  };
  std::vector<Rlc> rlc;
  std::vector<std::pair<uint32_t, uint32_t>> psp;
  bool rlc_ok = true, psp_ok = true;
};

struct Rig {
  explicit Rig(uint32_t xcc_mask = 0xFF, uint32_t sdma_mask = 0xFFFF, uint32_t vcn_mask = 0xF)
      : topology(*Mi300Topology::create(xcc_mask, sdma_mask, vcn_mask)), core_mmio(gpu.bar, time),
        mmio(core_mmio, topology, make_bases(topology)), hubs(mmio, platform) {
    // Engine 17's ACK follows its REQ on every hub copy (the per-VMID bits of the request).
    for (uint32_t x = 0; x < kMi300MaxXcc; ++x) model_ack(gc_byte(x, at(G.inv_req, kDriverEngine)), gc_byte(x, at(G.inv_ack, kDriverEngine)));
    for (uint32_t a = 0; a < kMi300MaxAid; ++a) {
      model_ack(mmhub_byte(a, at(M.inv_req, kDriverEngine)), mmhub_byte(a, at(M.inv_ack, kDriverEngine)));
    }
  }
  void model_ack(uint64_t req, uint64_t ack) {
    gpu.bar.define(req).on_write([this, ack](uint64_t v) {
      {
        std::lock_guard<std::mutex> g(requests_mutex);
        requests.push_back(static_cast<uint32_t>(v));
      }
      if (acking) gpu.bar.poke(ack, v & 0xFFFF);
    });
  }
  Mi300HubConfig config() const {
    Mi300HubConfig c;
    c.fb_start = 0x8000000000ull;
    c.fb_end = 0x8000000000ull + (192ull << 30) - 1;
    c.gart_pde = 0x123456000ull | 1;
    c.gart_start = 0x7FFF00000000ull;
    c.gart_end = 0x7FFF00000000ull + (512ull << 20) - 1;
    c.agp_start = 0x0000000000ull;
    c.agp_end = 0x3FFFFFFFFull;
    c.scratch_page = 0x40000000ull;
    c.dummy_page = 0x50000000ull;
    return c;
  }

  drivertest::FakeDriverTime time;
  FakeMi300Gpu gpu;
  Mi300Topology topology;
  core::AmdCoreMmio core_mmio;
  AmdGfx9Mi300Mmio mmio;
  FakePlatform platform;
  AmdGfx9Mi300Hubs hubs;
  std::mutex requests_mutex;
  std::vector<uint32_t> requests;
  bool acking = true;
};

constexpr uint32_t kL1Value = 1u | (3u << 3) | (1u << 6) | (3u << 11) | (1u << 13);
constexpr uint32_t kUserContext = 1u | (2u << 1) | (9u << 3) | (1u << 7) | (1u << 10) | (1u << 12) | (1u << 14) | (1u << 16) |
                                  (1u << 18) | (1u << 20) | (1u << 22);

void test_bases() {
  const Mi300Topology t = *Mi300Topology::create(0x0F, 0x00FF, 0x3);
  Mi300Bases b = make_bases(t);
  CHECK(mi300_check_bases(b, t) == Mi300Status::kOk);
  Mi300Bases missing = b;
  missing.gc[3].count = 1;   // segment 1 missing on a present XCC
  CHECK(mi300_check_bases(missing, t) == Mi300Status::kMissingBase);
  Mi300Bases absent_ok = b;
  absent_ok.gc[5].count = 0;  // XCC 5 is not present: nothing needed
  CHECK(mi300_check_bases(absent_ok, t) == Mi300Status::kOk);
  Mi300Bases short_nbio = b;
  short_nbio.nbio.count = 8;
  CHECK(mi300_check_bases(short_nbio, t) == Mi300Status::kMissingBase);
  Mi300Bases no_mmhub = b;
  no_mmhub.mmhub[1].count = 0;
  CHECK(mi300_check_bases(no_mmhub, t) == Mi300Status::kMissingBase);
  Mi300Bases no_sdma = b;
  no_sdma.sdma[7].count = 0;
  CHECK(mi300_check_bases(no_sdma, t) == Mi300Status::kMissingBase);

  // A refused object refuses every access.
  drivertest::FakeDriverTime time;
  FakeMi300Gpu gpu;
  core::AmdCoreMmio core_mmio(gpu.bar, time);
  AmdGfx9Mi300Mmio bad(core_mmio, t, missing);
  CHECK(bad.status() == Mi300Status::kMissingBase);
  CHECK(!bad.word(Mi300Block::kGc, 0, gcr::kGrbmStatus).has_value());
  CHECK_EQ(bad.read(Mi300Block::kGc, 0, gcr::kGrbmStatus), 0xFFFFFFFFu);
  CHECK_EQ(bad.misses(), 1);
  FakePlatform p;
  AmdGfx9Mi300Hubs hubs(bad, p);
  CHECK(!hubs.hub_present(0));
  CHECK(hubs.mmhub_disable(false, false) == Mi300Status::kMissingBase);
}

void test_discovery_copy() {
  const Mi300Topology t = *Mi300Topology::create(0x3, 0xF, 0x1);
  core::DiscoveryTable table;
  table.valid = true;
  auto add = [&](uint16_t hw, uint8_t inst, std::initializer_list<uint32_t> bases) {
    core::IpEntry& e = table.entries[table.entry_count++];
    e.hw_id = hw;
    e.instance = inst;
    e.base_count = static_cast<uint8_t>(bases.size());
    e.bases_listed = e.base_count;
    uint32_t i = 0;
    for (uint32_t b : bases) e.base[i++] = b;
  };
  const uint16_t gc_id = core::kIpHardwareId[static_cast<uint32_t>(core::Ip::kGc)];
  const uint16_t mm_id = core::kIpHardwareId[static_cast<uint32_t>(core::Ip::kMmhub)];
  const uint16_t sd_id = core::kIpHardwareId[static_cast<uint32_t>(core::Ip::kSdma0)];
  const uint16_t os_id = core::kIpHardwareId[static_cast<uint32_t>(core::Ip::kOsssys)];
  const uint16_t nb_id = core::kIpHardwareId[static_cast<uint32_t>(core::Ip::kNbio)];
  add(gc_id, 0, {0x1000, 0x3000});
  add(gc_id, 1, {0x9000, 0xB000});
  add(mm_id, 0, {0x20000});
  for (uint8_t d = 0; d < 4; ++d) add(sd_id, d, {0x30000u + 0x100u * d});
  add(os_id, 0, {0x40000});
  add(nb_id, 0, {0, 0x14, 0xD20, 0x10400, 0x50000, 0x60000, 0x70000, 0x80000});
  Mi300Bases b;
  CHECK(mi300_bases_from_discovery(table, t, Optional<uint32_t>(0x90000u), &b) == Mi300Status::kOk);
  CHECK_EQ(b.gc[1].base[1], 0xB000);
  CHECK_EQ(b.sdma[3].base[0], 0x30300);
  CHECK_EQ(b.nbio.count, 9);
  CHECK_EQ(b.nbio.base[8], 0x90000);
  CHECK_EQ(b.nbio.base[5], 0x60000);
  // Segment 8 cannot come from AmdgpuCore's table (G-MI300SEG8): without it the copy fails.
  Mi300Bases unused;
  CHECK(mi300_bases_from_discovery(table, t, Optional<uint32_t>(), &unused) == Mi300Status::kMissingBase);
  // A present XCC the table lacks.
  const Mi300Topology three = *Mi300Topology::create(0x7, 0xF, 0x1);
  CHECK(mi300_bases_from_discovery(table, three, Optional<uint32_t>(0x90000u), &unused) == Mi300Status::kMissingBase);
  core::DiscoveryTable invalid;
  CHECK(mi300_bases_from_discovery(invalid, t, Optional<uint32_t>(0x90000u), &unused) == Mi300Status::kBadConfig);
}

void test_resolution() {
  Rig rig(0b10110110, 0xFFFF, 0xF);   // physical XCCs 1, 2, 4, 5, 7
  CHECK(rig.mmio.status() == Mi300Status::kOk);
  CHECK_EQ(*rig.mmio.word(Mi300Block::kGc, 4, gcr::kRlcCntl), gc_base(4, 1) + gcr::kRlcCntl.offset);
  CHECK(!rig.mmio.word(Mi300Block::kGc, 3, gcr::kRlcCntl).has_value());     // XCC 3 absent
  CHECK(!rig.mmio.word(Mi300Block::kOsssys, 1, reg::mi300::osssys::kIhRbCntl).has_value());
  CHECK(!rig.mmio.word(Mi300Block::kGc, 1, Reg{}).has_value());
  CHECK(!rig.mmio.word(Mi300Block::kGc, 1, Reg{3, 0x10}).has_value());      // a segment GC does not list
  rig.mmio.write(Mi300Block::kGc, 3, gcr::kScratchReg0, 1);
  CHECK_EQ(rig.mmio.misses(), 1);
  CHECK(rig.hubs.hub_present(mi300_gfxhub(4)));    // five XCCs: hubs 0-4
  CHECK(!rig.hubs.hub_present(mi300_gfxhub(5)));
  CHECK(rig.hubs.hub_present(mi300_mmhub(3)));
  CHECK(!rig.hubs.hub_present(mi300_mmhub(4)));

  // NBIO on AID 0 directly, on AIDs 1-3 through SMN.
  uint32_t v = 0;
  CHECK(rig.mmio.nbio_aid_write(2, nbr::kXccDoorbellFence, 0x10003));
  CHECK_EQ(rig.gpu.smn(nbio_smn(2, nbr::kXccDoorbellFence)), 0x10003);
  rig.gpu.set_smn(nbio_smn(3, nbr::kBifBx0BacoCntl), 0x5);
  CHECK(rig.mmio.nbio_aid_read(3, nbr::kBifBx0BacoCntl, &v));
  CHECK_EQ(v, 0x5);
  CHECK(rig.mmio.nbio_aid_write(0, nbr::kXccDoorbellFence, 0x49));
  CHECK_EQ(rig.gpu.bar.peek(nbio_byte(nbr::kXccDoorbellFence)), 0x49);
  CHECK(!rig.gpu.smn_written(nbio_smn(1, nbr::kXccDoorbellFence)));
  Rig two_aids(0x0F, 0x00FF, 0x3);
  CHECK(!two_aids.mmio.nbio_aid_write(2, nbr::kXccDoorbellFence, 1));   // AID 2 absent
  CHECK(!two_aids.mmio.nbio_aid_write(4, nbr::kXccDoorbellFence, 1));
}

void test_gfxhub_bare_metal() {
  Rig rig;
  const Mi300HubConfig c = rig.config();
  // A partition of XCCs 2 and 3 (DPX on eight XCCs is 4 each; any mask works).
  CHECK(rig.hubs.gfxhub_enable(0b1100, c) == Mi300Status::kOk);
  for (uint32_t x : {2u, 3u}) {
    auto rd = [&](Reg r) { return rig.gpu.bar.peek(gc_byte(x, r)); };
    CHECK_EQ(rd(G.context0_base_lo), 0x23456001u);
    CHECK_EQ(rd(G.context0_base_hi), 0x1);
    CHECK_EQ(rd(G.context0_start_lo), static_cast<uint32_t>(c.gart_start >> 12));
    CHECK_EQ(rd(G.context0_start_hi), static_cast<uint32_t>(c.gart_start >> 44));
    CHECK_EQ(rd(G.context0_end_lo), static_cast<uint32_t>(c.gart_end >> 12));
    CHECK_EQ(rd(G.agp_base), 0);
    CHECK_EQ(rd(G.agp_bot), 0);
    CHECK_EQ(rd(G.agp_top), static_cast<uint32_t>(c.agp_end >> 24));
    CHECK_EQ(rd(G.system_aperture_low), 0);
    CHECK_EQ(rd(G.system_aperture_high), static_cast<uint32_t>(c.fb_end >> 18));
    CHECK_EQ(rd(G.default_addr_lsb), 0x40000);
    CHECK_EQ(rd(G.fault_default_lo), 0x50000);
    CHECK_EQ(rd(G.fault_cntl2), (1u << 18) | (1u << 19));
    CHECK_EQ(rd(G.l1_tlb_cntl), kL1Value);
    CHECK_EQ(rd(G.l2_cntl) & 0x3, 0x3);
    CHECK_EQ((rd(G.l2_cntl) >> 19) & 3, 1);
    CHECK_EQ(rd(G.l2_cntl2), 0x3);
    CHECK_EQ(rd(G.l2_cntl3), (0x80100007u & ~0x3Fu & ~(0x1Fu << 15)) | 12u | (9u << 15));
    CHECK_EQ(rd(G.l2_cntl4), 0x01);            // not attached to the CPU, not an app APU: both tap bits cleared
    CHECK_EQ(rd(G.context0_cntl), 1);          // GART: depth 0, block 0, no retry
    CHECK_EQ(rd(G.identity_low_lo), 0xFFFFFFFFu);
    CHECK_EQ(rd(G.identity_low_hi), 0xF);
    for (uint32_t v = 1; v < 16; ++v) {
      CHECK_EQ(rd(at(G.context0_cntl, v)), kUserContext);   // retry always on
      CHECK_EQ(rd(at(G.context0_end_lo, 2 * v)), 0xFFFFFFFFu);
      CHECK_EQ(rd(at(G.context0_end_hi, 2 * v)), 0xF);
    }
    for (uint32_t e = 0; e < 18; ++e) {
      CHECK_EQ(rd(at(G.inv_range_lo, 2 * e)), 0xFFFFFFFFu);
      CHECK_EQ(rd(at(G.inv_range_hi, 2 * e)), 0x1F);
    }
  }
  // XCCs outside the mask are untouched.
  CHECK_EQ(rig.gpu.bar.peek(gc_byte(0, G.context0_cntl)), 0);
  CHECK_EQ(rig.gpu.bar.peek(gc_byte(4, G.l1_tlb_cntl)), 0);
  CHECK(rig.platform.rlc.empty());
  CHECK_EQ(rig.mmio.misses(), 0);
  // A mask beyond the XCCs and a bad configuration write nothing.
  rig.gpu.bar.clear_log();
  CHECK(rig.hubs.gfxhub_enable(0x100, c) == Mi300Status::kBadConfig);
  CHECK(rig.hubs.gfxhub_enable(0, c) == Mi300Status::kBadConfig);
  Mi300HubConfig bad = c;
  bad.gart_end = bad.gart_start - 1;
  CHECK(rig.hubs.gfxhub_enable(1, bad) == Mi300Status::kBadConfig);
  bad = c;
  bad.geometry.levels = 5;
  CHECK(rig.hubs.gfxhub_enable(1, bad) == Mi300Status::kBadConfig);
  CHECK_EQ(rig.gpu.bar.write_count(), 0);
}

void test_gfxhub_pdb0_and_vf() {
  {
    Rig rig;
    Mi300HubConfig c = rig.config();
    c.pdb0 = true;
    c.cpu_attached = true;
    c.vram_start = 0x9000000000ull;
    CHECK(rig.hubs.gfxhub_enable(0xFF, c) == Mi300Status::kOk);
    auto rd = [&](Reg r) { return rig.gpu.bar.peek(gc_byte(7, r)); };
    CHECK_EQ(rd(G.context0_start_lo), static_cast<uint32_t>(c.fb_start >> 12));   // PDB0: from fb_start
    CHECK_EQ(rd(G.agp_bot), 0xFFFFFF);
    CHECK_EQ(rd(G.agp_top), 0);
    CHECK_EQ(rd(G.fb_location_base), 0xFFFFFF);
    CHECK_EQ(rd(G.fb_location_top), 0);
    CHECK_EQ(rd(G.system_aperture_low), 0x3FFFFFFF);
    CHECK_EQ(rd(G.system_aperture_high), 0);
    CHECK_EQ(rd(G.l2_cntl4), 0xC1u);        // physical page-table fetches (bits 6 and 7)
    CHECK_EQ(rd(G.context0_cntl), 1u | (1u << 1) | (12u << 3));
  }
  {
    // PDB0 for VF page migration without the CPU link: START = vram_start, the apertures stay as programmed.
    Rig rig;
    Mi300HubConfig c = rig.config();
    c.pdb0 = true;
    c.vf_xgmi_migration = true;
    c.vram_start = 0x9000000000ull;
    c.app_apu = true;
    CHECK(rig.hubs.gfxhub_enable(1, c) == Mi300Status::kOk);
    CHECK_EQ(rig.gpu.bar.peek(gc_byte(0, G.context0_start_lo)), static_cast<uint32_t>(c.vram_start >> 12));
    CHECK_EQ(rig.gpu.bar.peek(gc_byte(0, G.agp_top)), static_cast<uint32_t>(c.agp_end >> 24));
    CHECK_EQ(rig.gpu.bar.peek(gc_byte(0, G.fb_location_base)), 0);
    CHECK_EQ(rig.gpu.bar.peek(gc_byte(0, G.l2_cntl4)), 0xC1u);   // app APU: physical too
  }
  {
    Rig rig(0b0110);
    Mi300HubConfig c = rig.config();
    c.virtual_function = true;
    CHECK(rig.hubs.gfxhub_enable(0b10, c) == Mi300Status::kOk);   // logical XCC 1 = physical 2
    CHECK_EQ(rig.platform.rlc.size(), 3);
    CHECK_EQ(rig.platform.rlc[0].xcc, 2);
    CHECK_EQ(rig.platform.rlc[0].word, gc_base(2, 0) + G.agp_base.offset);
    CHECK_EQ(rig.platform.rlc[1].word, gc_base(2, 0) + G.agp_bot.offset);
    CHECK_EQ(rig.platform.rlc[2].value, static_cast<uint32_t>(c.agp_end >> 24));
    auto rd = [&](Reg r) { return rig.gpu.bar.peek(gc_byte(2, r)); };
    CHECK_EQ(rd(G.agp_top), 0);                     // not written directly
    CHECK_EQ(rd(G.system_aperture_high), 0);        // bare metal only
    CHECK_EQ(rd(G.fault_cntl2), 0);
    CHECK_EQ(rd(G.l2_cntl3), 0);                    // no L2 on a VF
    CHECK_EQ(rd(G.identity_low_lo), 0);
    CHECK_EQ(rd(G.l1_tlb_cntl), kL1Value);
    CHECK_EQ(rd(at(G.context0_cntl, 5)), kUserContext);
    CHECK_EQ(rig.gpu.bar.peek(gc_byte(1, G.l1_tlb_cntl)), 0);
    // A refused RLC write ends the sequence with kFirmware.
    rig.platform.rlc_ok = false;
    CHECK(rig.hubs.gfxhub_enable(1, c) == Mi300Status::kFirmware);
  }
}

void test_mmhub() {
  {
    Rig rig;
    const Mi300HubConfig c = rig.config();
    for (uint32_t a = 0; a < 4; ++a) rig.gpu.bar.poke(mmhub_byte(a, at(mhr::kDagb0WrcliGpuSnoopOverride, 0x100)), 0x3);
    CHECK(rig.hubs.mmhub_enable(c) == Mi300Status::kOk);
    for (uint32_t a = 0; a < 4; ++a) {
      auto rd = [&](Reg r) { return rig.gpu.bar.peek(mmhub_byte(a, r)); };
      CHECK_EQ(rd(M.context0_base_lo), 0x23456001u);
      CHECK_EQ(rd(M.agp_top), static_cast<uint32_t>(c.agp_end >> 24));
      CHECK_EQ(rd(M.system_aperture_high), static_cast<uint32_t>(c.fb_end >> 18));
      CHECK_EQ(rd(M.fault_cntl2), 1u << 18);       // no retry-fault interrupt bit on the MMHUB
      CHECK_EQ(rd(M.l1_tlb_cntl), kL1Value);
      CHECK_EQ(rd(M.l2_cntl4), 0x01);
      for (uint32_t d = 0; d < 5; ++d) {
        CHECK_EQ(rd(at(mhr::kDagb0WrcliGpuSnoopOverride, 0x80 * d)) & 0x8000, 0x8000);
        CHECK_EQ(rd(at(mhr::kDagb0WrcliGpuSnoopOverrideValue, 0x80 * d)), 0x8000);
      }
      CHECK_EQ(rd(at(mhr::kDagb0WrcliGpuSnoopOverride, 0x100)), 0x8003);   // other clients kept
      CHECK_EQ(rd(M.context0_cntl), 1);
      CHECK_EQ(rd(at(M.context0_cntl, 15)), kUserContext);
      CHECK_EQ(rd(at(M.inv_range_hi, 2 * 17)), 0x1F);
      CHECK_EQ(rd(M.identity_low_hi), 0xF);
    }
    CHECK(rig.platform.psp.empty());
    CHECK_EQ(rig.mmio.misses(), 0);
  }
  {
    // PDB0 without the CPU link: MMHUB 1.8 disables the apertures anyway (GFXHUB 1.2 would not).
    Rig rig(0x0F, 0x00FF, 0x3);
    Mi300HubConfig c = rig.config();
    c.pdb0 = true;
    CHECK(rig.hubs.mmhub_enable(c) == Mi300Status::kOk);
    CHECK_EQ(rig.gpu.bar.peek(mmhub_byte(1, M.agp_bot)), 0xFFFFFF);
    CHECK_EQ(rig.gpu.bar.peek(mmhub_byte(1, M.fb_location_base)), 0xFFFFFF);
    CHECK_EQ(rig.gpu.bar.peek(mmhub_byte(1, M.system_aperture_low)), 0x3FFFFFFF);
    CHECK_EQ(rig.gpu.bar.peek(mmhub_byte(2, M.context0_cntl)), 0);   // AID 2 absent
    CHECK(rig.hubs.gfxhub_enable(0xF, c) == Mi300Status::kOk);
    CHECK_EQ(rig.gpu.bar.peek(gc_byte(0, G.agp_bot)), 0);           // not attached: no disable values on GFXHUB
  }
  {
    Rig rig;
    Mi300HubConfig c = rig.config();
    c.virtual_function = true;
    c.mmhub_l1_indirect = true;
    rig.gpu.bar.poke(mmhub_byte(0, M.l1_tlb_cntl), 0x80);   // ECO bits kept in the value sent
    CHECK(rig.hubs.mmhub_enable(c) == Mi300Status::kOk);
    CHECK_EQ(rig.platform.psp.size(), 1);
    CHECK_EQ(rig.platform.psp[0].first, 25);
    CHECK_EQ(rig.platform.psp[0].second, kL1Value | 0x80);
    CHECK_EQ(rig.gpu.bar.peek(mmhub_byte(1, M.l1_tlb_cntl)), 0);     // not written directly
    CHECK_EQ(rig.gpu.bar.peek(mmhub_byte(1, M.agp_top)), 0);         // no aperture on a VF
    CHECK_EQ(rig.gpu.bar.peek(mmhub_byte(1, M.l2_cntl3)), 0);
    CHECK_EQ(rig.gpu.bar.peek(mmhub_byte(1, at(mhr::kDagb0WrcliGpuSnoopOverride, 0))), 0);
    CHECK_EQ(rig.gpu.bar.peek(mmhub_byte(3, M.context0_cntl)), 1);   // contexts on a VF too
    CHECK_EQ(rig.gpu.bar.peek(mmhub_byte(3, at(M.context0_cntl, 1))), kUserContext);
    rig.platform.psp_ok = false;
    CHECK(rig.hubs.mmhub_enable(c) == Mi300Status::kFirmware);
    Mi300HubConfig wrong = rig.config();
    wrong.mmhub_l1_indirect = true;   // indirect only on a VF
    CHECK(rig.hubs.mmhub_enable(wrong) == Mi300Status::kBadConfig);
  }
}

void test_fault_defaults_and_disable() {
  Rig rig;
  rig.gpu.bar.poke(gc_byte(0, G.fault_cntl), 0xC0000000u);
  CHECK(rig.hubs.gfxhub_set_fault_default(0xFF, true) == Mi300Status::kOk);
  CHECK_EQ(rig.gpu.bar.peek(gc_byte(0, G.fault_cntl)), 0x1FFCu);          // defaults on, CRASH bits cleared
  CHECK(rig.hubs.gfxhub_set_fault_default(0xFF, false) == Mi300Status::kOk);
  CHECK_EQ(rig.gpu.bar.peek(gc_byte(5, G.fault_cntl)), 0xC0000000u);
  // MMHUB: redirecting keeps whatever CRASH bits there are.
  rig.gpu.bar.poke(mmhub_byte(1, M.fault_cntl), 0x80000000u);
  CHECK(rig.hubs.mmhub_set_fault_default(true, false) == Mi300Status::kOk);
  CHECK_EQ(rig.gpu.bar.peek(mmhub_byte(1, M.fault_cntl)), 0x80001FFCu);
  CHECK_EQ(rig.gpu.bar.peek(mmhub_byte(2, M.fault_cntl)), 0x1FFCu);
  CHECK(rig.hubs.mmhub_set_fault_default(false, false) == Mi300Status::kOk);
  CHECK_EQ(rig.gpu.bar.peek(mmhub_byte(1, M.fault_cntl)), 0xC0000000u);
  rig.gpu.bar.clear_log();
  CHECK(rig.hubs.mmhub_set_fault_default(true, true) == Mi300Status::kNotSupported);
  CHECK_EQ(rig.gpu.bar.write_count(), 0);

  // Disable after enable.
  const Mi300HubConfig c = rig.config();
  CHECK(rig.hubs.gfxhub_enable(0xFF, c) == Mi300Status::kOk);
  CHECK(rig.hubs.mmhub_enable(c) == Mi300Status::kOk);
  CHECK(rig.hubs.gfxhub_disable(0x0F, true) == Mi300Status::kOk);    // VF: L2 left alone
  CHECK_EQ(rig.gpu.bar.peek(gc_byte(1, at(G.context0_cntl, 7))), 0);
  CHECK_EQ(rig.gpu.bar.peek(gc_byte(1, G.l1_tlb_cntl)), kL1Value & ~0x41u);
  CHECK(rig.gpu.bar.peek(gc_byte(1, G.l2_cntl3)) != 0);
  CHECK_EQ(rig.gpu.bar.peek(gc_byte(4, G.l1_tlb_cntl)), kL1Value);   // not in the mask
  CHECK(rig.hubs.gfxhub_disable(0xF0, false) == Mi300Status::kOk);
  CHECK_EQ(rig.gpu.bar.peek(gc_byte(4, G.l2_cntl3)), 0);
  CHECK_EQ(rig.gpu.bar.peek(gc_byte(4, G.l2_cntl) & 1), 0);
  CHECK(rig.hubs.mmhub_disable(false, false) == Mi300Status::kOk);
  for (uint32_t a = 0; a < 4; ++a) {
    CHECK_EQ(rig.gpu.bar.peek(mmhub_byte(a, M.context0_cntl)), 0);
    CHECK_EQ(rig.gpu.bar.peek(mmhub_byte(a, M.l2_cntl3)), 0);
    CHECK_EQ(rig.gpu.bar.peek(mmhub_byte(a, M.l1_tlb_cntl)), kL1Value & ~0x41u);
  }
  // A VF with the indirect L1 TLB: the PSP gets AID 0's value with the two bits cleared, once; L2 is left alone.
  CHECK(rig.hubs.mmhub_enable(c) == Mi300Status::kOk);
  CHECK(rig.hubs.mmhub_disable(true, true) == Mi300Status::kOk);
  CHECK_EQ(rig.platform.psp.size(), 1);
  CHECK_EQ(rig.platform.psp[0].second, kL1Value & ~0x41u);
  CHECK_EQ(rig.gpu.bar.peek(mmhub_byte(2, M.l1_tlb_cntl)), kL1Value);
  CHECK(rig.gpu.bar.peek(mmhub_byte(2, M.l2_cntl3)) != 0);
  CHECK(rig.hubs.mmhub_disable(false, true) == Mi300Status::kBadConfig);
}

void test_flush() {
  Rig rig;
  CHECK(rig.hubs.flush(mi300_gfxhub(3), 5, FlushType::kLightweight) == Mi300Status::kOk);
  CHECK_EQ(rig.requests.size(), 2);
  CHECK_EQ(rig.requests[0], invalidate_request(G, 5, FlushType::kHeavyweight));
  CHECK_EQ(rig.requests[1], invalidate_request(G, 5, FlushType::kLightweight));
  CHECK_EQ(rig.requests[1] & 0xFFFF, 1u << 5);
  CHECK_EQ((rig.requests[1] >> 16) & 3, 1);
  CHECK_EQ((rig.requests[0] >> 16) & 3, 2);
  // No semaphore anywhere: MMHUB 1.8 has none and GFXHUB's is never read.
  CHECK_EQ(rig.gpu.bar.read_count(gc_byte(3, at(G.inv_sem, kDriverEngine))), 0);
  rig.requests.clear();
  CHECK(rig.hubs.flush(mi300_mmhub(2), 0, FlushType::kHeavyweight) == Mi300Status::kOk);
  CHECK_EQ(rig.requests.size(), 2);
  CHECK(rig.hubs.flush(mi300_mmhub(4), 0, FlushType::kLegacy) == Mi300Status::kBadConfig);
  CHECK(rig.hubs.flush(0, 16, FlushType::kLegacy) == Mi300Status::kBadConfig);
  CHECK(rig.hubs.flush(0, 0, static_cast<FlushType>(3)) == Mi300Status::kBadConfig);

  // GMC init: one legacy VMID 0 flush (each with its heavyweight one first) on 8 GFXHUBs and 4 MMHUBs.
  rig.requests.clear();
  CHECK(rig.hubs.flush_all_legacy() == Mi300Status::kOk);
  CHECK_EQ(rig.requests.size(), 24);
  CHECK_EQ(rig.requests[23], invalidate_request(M, 0, FlushType::kLegacy));

  // No acknowledgement: kTimeout after the usual timeout, and the requested flush is not sent.
  rig.acking = false;
  rig.requests.clear();
  rig.gpu.bar.poke(gc_byte(1, at(G.inv_ack, kDriverEngine)), 0);
  CHECK(rig.hubs.flush(mi300_gfxhub(1), 2, FlushType::kLegacy) == Mi300Status::kTimeout);
  CHECK_EQ(rig.requests.size(), 1);
  CHECK(rig.time.total_delay_us() >= 99999);
  // All-ones on the ACK register: the device is gone.
  rig.gpu.bar.define(gc_byte(6, at(G.inv_ack, kDriverEngine))).reset_value(0xFFFFFFFF);
  CHECK(rig.hubs.flush(mi300_gfxhub(6), 2, FlushType::kLegacy) == Mi300Status::kDeviceLost);
}

void test_fault_status_xgmi_fb() {
  Rig rig;
  rig.gpu.bar.poke(mmhub_byte(1, M.fault_status), (1u << 0) | (0x12u << 9) | (1u << 18) | (7u << 20));
  HubFault f;
  CHECK(rig.hubs.read_and_clear_fault(mi300_mmhub(1), &f) == Mi300Status::kOk);
  CHECK(f.more_faults);
  CHECK_EQ(f.cid, 0x12);
  CHECK_EQ(f.vmid, 7);
  CHECK_EQ(rig.gpu.bar.peek(mmhub_byte(1, M.fault_cntl)) & 1, 1);
  rig.gpu.bar.poke(gc_byte(0, G.fault_status), 0xFFFFFFFFu);
  CHECK(rig.hubs.read_and_clear_fault(0, &f) == Mi300Status::kDeviceLost);

  Mi300XgmiInfo x;
  CHECK(rig.hubs.read_xgmi(false, &x) == Mi300Status::kOk);
  CHECK(!x.enabled);
  CHECK_EQ(x.vram_base_offset, 0);
  rig.gpu.bar.poke(gc_byte(0, gcr::kMcVmXgmiLfbCntl), (3u << 4) | 2u);   // 4 nodes, this one is 2
  rig.gpu.bar.poke(gc_byte(0, gcr::kMcVmXgmiLfbSize), 0x1800);            // 96 GiB per node
  rig.gpu.bar.poke(gc_byte(0, gcr::kMcVmFbOffset), 0x10);
  CHECK(rig.hubs.read_xgmi(false, &x) == Mi300Status::kOk);
  CHECK(x.enabled);
  CHECK_EQ(x.nodes, 4);
  CHECK_EQ(x.node_id, 2);
  CHECK_EQ(x.node_segment_size, 0x1800ull << 24);
  CHECK_EQ(x.vram_base_offset, (0x10ull << 24) + 2 * (0x1800ull << 24));
  rig.gpu.bar.poke(gc_byte(0, gcr::kMcVmXgmiLfbCntl), 0);
  CHECK(rig.hubs.read_xgmi(true, &x) == Mi300Status::kOk);   // attached to the CPU: XGMI on with one node
  CHECK(x.enabled);
  CHECK_EQ(x.nodes, 1);
  rig.gpu.bar.poke(gc_byte(0, gcr::kMcVmXgmiLfbCntl), (8u << 4));          // 9 nodes
  CHECK(rig.hubs.read_xgmi(false, &x) == Mi300Status::kBadConfig);
  rig.gpu.bar.poke(gc_byte(0, gcr::kMcVmXgmiLfbCntl), (1u << 4) | 8u);     // node 8
  CHECK(rig.hubs.read_xgmi(false, &x) == Mi300Status::kBadConfig);
  rig.gpu.bar.poke(gc_byte(0, gcr::kMcVmXgmiLfbSize), 0xFFFFFFFFu);
  CHECK(rig.hubs.read_xgmi(false, &x) == Mi300Status::kDeviceLost);
  // XGMI is read from logical XCC 0 = physical 2 on a holed mask.
  Rig holed(0b1100, 0x00FF, 0x3);
  holed.gpu.bar.poke(gc_byte(2, gcr::kMcVmXgmiLfbCntl), (1u << 4) | 1u);
  CHECK(holed.hubs.read_xgmi(false, &x) == Mi300Status::kOk);
  CHECK_EQ(x.node_id, 1);

  uint64_t base = 0, top = 0;
  rig.gpu.bar.poke(mmhub_byte(0, M.fb_location_base), 0x8000);
  rig.gpu.bar.poke(mmhub_byte(0, M.fb_location_top), 0x8BFF);
  rig.gpu.bar.poke(mmhub_byte(1, M.fb_location_base), 0x1);   // only instance 0 counts
  CHECK(rig.hubs.read_fb_location(&base, &top) == Mi300Status::kOk);
  CHECK_EQ(base, 0x8000ull << 24);
  CHECK_EQ(top, 0x8BFFull << 24);
}

void test_threads() {
  Rig rig;
  std::vector<std::thread> threads;
  std::vector<Mi300Status> results(12, Mi300Status::kBadConfig);
  for (uint32_t h = 0; h < 12; ++h) {
    threads.emplace_back([&rig, &results, h] {
      Mi300Status s = Mi300Status::kOk;
      for (uint32_t i = 0; i < 50 && s == Mi300Status::kOk; ++i) s = rig.hubs.flush(h, i % 16, FlushType::kLegacy);
      results[h] = s;
    });
  }
  for (auto& t : threads) t.join();
  for (Mi300Status s : results) CHECK(s == Mi300Status::kOk);
  CHECK_EQ(rig.requests.size(), 12 * 50 * 2);
}

}  // namespace

int main() {
  test_bases();
  test_discovery_copy();
  test_resolution();
  test_gfxhub_bare_metal();
  test_gfxhub_pdb0_and_vf();
  test_mmhub();
  test_fault_defaults_and_disable();
  test_flush();
  test_fault_status_xgmi_fb();
  test_threads();
  if (g_failed) {
    printf("AmdGfx9Mi300HubTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdGfx9Mi300HubTest: all passed\n");
  return 0;
}
