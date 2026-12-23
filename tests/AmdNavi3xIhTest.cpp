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

// Host test of the GC 11 interrupts (Navi3x.md 14): the OSSSYS 6.0 / 6.1 layouts against the indices of Navi3x.KernelRegisters.md (and
// 6.0 against AmdgpuCore's own OSSSYS 6 layout, a second reading), the ring plans per chip and load type, the bring-up of 14.3 on a
// discrete part (NBIO 4.3, two rings, S2A IH entry, retry CAM, the NBIO interrupt control) and on an APU (NBIO 7.11, OSSSYS 6.1, one ring
// with bus addresses, the GDC0 IH range on the port pair), every refusal before the first write, a failing bus master, disable and resume,
// the IH clock and SRAM gating, the router's handler table and the decode of every source it handles (EOP to a kernel ring's fences, to a
// user queue, MES messages, SDMA traps and fences, faults, VM faults per hub, RAS, the self-interrupt), entries going through a real IH
// ring, several threads dispatching end-of-pipe entries at once, and the CP / SDMA interrupt enables of 14.5.
#include <stdio.h>
#include <atomic>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>
#include "FakeAmdNavi3xNbio.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xFirmwareLoad.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xIh.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xIrq.hpp"
#include "RegisterModel.hpp"

using namespace hardware::amd_navi3x;
namespace amd_core = hardware::amd_core;
namespace n43 = hardware::amd_navi3x::reg::nbio_4_3_0;
namespace n711 = hardware::amd_navi3x::reg::nbio_7_11_0;
namespace gc = hardware::amd_navi3x::reg::gc;
using drivertest::FakeAmdNavi3xNbio;
using drivertest::FakeDriverTime;
using drivertest::RegisterModel;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

IpVersion v(uint8_t major, uint8_t minor, uint8_t rev = 0) { return IpVersion{major, minor, rev, 0, 0}; }
constexpr uint32_t kOsssysBase = 0x30000;   // dwords; inside the fake's 1 MiB BAR and clear of the NBIO segments
const uint32_t kOsssysBases[1] = {kOsssysBase};
uint64_t ob(uint32_t index) { return (uint64_t{kOsssysBase} + index) * 4; }
uint32_t bits(uint32_t value, uint32_t low, uint32_t high) { return (value >> low) & ((1u << (high - low + 1)) - 1); }

void test_layouts() {
  const amd_core::reg::IhLayout* l60 = ih_layout(v(6, 0, 2));
  const amd_core::reg::IhLayout* l61 = ih_layout(v(6, 1, 0));
  CHECK(l60 != nullptr && l61 != nullptr && ih_layout(v(6, 4, 0)) == nullptr && ih_layout(v(5, 2, 0)) == nullptr && ih_layout(v(7, 0, 0)) == nullptr);
  CHECK(ih_pulses_overflow_clear(v(6, 0, 0)) && !ih_pulses_overflow_clear(v(6, 1, 0)));
  if (l60 == nullptr || l61 == nullptr) return;
  // OSSSYS 6.0 as Navi3x.KernelRegisters.md lists it.
  CHECK(l60->rb_cntl.offset == 0x80 && l60->rb_base.offset == 0x81 && l60->rb_base_hi.offset == 0x82 && l60->rb_rptr.offset == 0x83 &&
        l60->rb_wptr.offset == 0x84 && l60->rb_wptr_addr_hi.offset == 0x85 && l60->rb_wptr_addr_lo.offset == 0x86 && l60->doorbell_rptr.offset == 0x87);
  CHECK(l60->doorbell_retry_cam.offset == 0x88 && l60->rb_cntl_ring1.offset == 0x8C && l60->rb_base_ring1.offset == 0x8D &&
        l60->rb_rptr_ring1.offset == 0x8F && l60->rb_wptr_ring1.offset == 0x90 && l60->doorbell_rptr_ring1.offset == 0x93);
  CHECK(l60->cntl2.offset == 0xC1 && l60->int_flood_cntl.offset == 0xD5 && l60->storm_client_list_cntl.offset == 0xDA &&
        l60->retry_int_cam_cntl.offset == 0xEF && l60->msi_storm_ctrl.offset == 0xF1 && l60->ring1_client_cfg_index.offset == 0x185 &&
        l60->ring1_client_cfg_data.offset == 0x186 && l60->chicken.offset == 0x18D);
  CHECK(!l60->rb_cntl_ring2.present() && !l60->doorbell_rptr_ring2.present());
  // The second reading: AmdgpuCore's OSSSYS 6 layout has the same 6.0 indices and fields.
  const amd_core::reg::IhLayout& c = amd_core::reg::kIhOsssys6;
  const amd_core::reg::Reg a[] = {l60->rb_cntl, l60->rb_base, l60->rb_base_hi, l60->rb_rptr, l60->rb_wptr, l60->rb_wptr_addr_lo,
                                  l60->rb_wptr_addr_hi, l60->doorbell_rptr, l60->rb_cntl_ring1, l60->rb_base_ring1, l60->rb_base_hi_ring1,
                                  l60->rb_rptr_ring1, l60->rb_wptr_ring1, l60->doorbell_rptr_ring1, l60->doorbell_retry_cam,
                                  l60->retry_int_cam_cntl, l60->storm_client_list_cntl, l60->int_flood_cntl, l60->msi_storm_ctrl,
                                  l60->ring1_client_cfg_index, l60->ring1_client_cfg_data, l60->cntl2, l60->chicken};
  const amd_core::reg::Reg b[] = {c.rb_cntl, c.rb_base, c.rb_base_hi, c.rb_rptr, c.rb_wptr, c.rb_wptr_addr_lo, c.rb_wptr_addr_hi,
                                  c.doorbell_rptr, c.rb_cntl_ring1, c.rb_base_ring1, c.rb_base_hi_ring1, c.rb_rptr_ring1, c.rb_wptr_ring1,
                                  c.doorbell_rptr_ring1, c.doorbell_retry_cam, c.retry_int_cam_cntl, c.storm_client_list_cntl,
                                  c.int_flood_cntl, c.msi_storm_ctrl, c.ring1_client_cfg_index, c.ring1_client_cfg_data, c.cntl2, c.chicken};
  for (size_t i = 0; i < sizeof(a) / sizeof(a[0]); ++i) CHECK(a[i].offset == b[i].offset && a[i].segment == b[i].segment);
  CHECK(l60->rb_cntl_mc_space.shift == c.rb_cntl_mc_space.shift && l60->rb_cntl_rptr_rearm.shift == c.rb_cntl_rptr_rearm.shift &&
        l60->storm_client_list_cntl_client18_is_storm_client.shift == 18 && l60->chicken_mc_space_gpa_enable.shift == 4);
  // OSSSYS 6.1 moves the base and pointer registers and drops the retry CAM.
  CHECK(l61->rb_rptr.offset == 0x81 && l61->rb_wptr.offset == 0x82 && l61->rb_base.offset == 0x83 && l61->rb_base_hi.offset == 0x84);
  CHECK(l61->rb_rptr_ring1.offset == 0x8D && l61->rb_wptr_ring1.offset == 0x8E && l61->rb_base_ring1.offset == 0x8F &&
        l61->rb_base_hi_ring1.offset == 0x90 && l61->storm_client_list_cntl.offset == 0xAA);
  CHECK(!l61->doorbell_retry_cam.present() && !l61->retry_int_cam_cntl.present());
}

void test_plans() {
  const IhRingPlan d = ih_ring_plan(chip_info(Chip::kNavi31), v(6, 0, 0), true, true);
  CHECK(d.has_ring1 && d.ring0_bytes == 256 * 1024 && d.ring1_bytes == 256 * 1024);
  CHECK(d.ring0_config.index == 0 && !d.ring0_config.bus_address && d.ring0_config.use_doorbell && d.ring0_config.doorbell_slot == 0x2F0);
  CHECK(d.ring1_config.index == 1 && d.ring1_config.doorbell_slot == 0x2F2);
  CHECK(d.init.ih_doorbell == 0x178 && d.init.msi && !d.init.direct_firmware_load && d.init.dgpu && d.init.retry_cam);
  CHECK(amd_core::ih_ring_doorbell(d.init.ih_doorbell, 2) == 0x2F4);
  const IhRingPlan a = ih_ring_plan(chip_info(Chip::kStrixPoint), v(6, 1, 0), false, false);
  CHECK(!a.has_ring1 && a.ring0_config.bus_address && a.init.direct_firmware_load && !a.init.dgpu && !a.init.retry_cam && !a.init.msi);
  CHECK(!ih_ring_plan(chip_info(Chip::kPhoenix1), v(6, 0, 0), true, true).init.retry_cam);
}

class Bus final : public IIhBusMaster {
 public:
  bool ok = true;
  int calls = 0;
  bool enable_bus_mastering() override {
    ++calls;
    return ok;
  }
};

struct IhRig {
  static constexpr uint64_t kWbGpu = 0x8000'0010'0000ull, kRing0Gpu = 0x8000'0100'0000ull, kRing1Gpu = 0x8000'0200'0000ull;
  explicit IhRig(Chip chip, NbioModel model, IpVersion osssys, bool psp = true)
      : fake(model), mmio(fake.bar, time), nbio(mmio, model, ArrayView<const uint32_t>(FakeAmdNavi3xNbio::kBases, 6)),
        ih(mmio, nbio, chip_info(chip), osssys, ArrayView<const uint32_t>(kOsssysBases, 1), bus),
        plan(ih_ring_plan(chip_info(chip), osssys, psp, true)) {
    (void)nbio.configure_indirect();
    const uint32_t extra = plan.ring0_config.bus_address ? 2 : 0;
    ring0_memory.assign(plan.ring0_bytes / 4 + extra, 0);
    ring0 = std::make_unique<amd_core::AmdCoreIhRing>(plan.ring0_config, ArrayView<uint32_t>(ring0_memory.data(), ring0_memory.size()), kRing0Gpu,
                                                      wb, mmio, &doorbells);
    CHECK(ring0->init(plan.ring0_bytes) == amd_core::IhError::kNone);
    if (plan.has_ring1) {
      ring1_memory.assign(plan.ring1_bytes / 4 + extra, 0);
      ring1 = std::make_unique<amd_core::AmdCoreIhRing>(plan.ring1_config, ArrayView<uint32_t>(ring1_memory.data(), ring1_memory.size()),
                                                        kRing1Gpu, wb, mmio, &doorbells);
      CHECK(ring1->init(plan.ring1_bytes) == amd_core::IhError::kNone);
    }
  }
  FakeAmdNavi3xNbio fake;
  FakeDriverTime time;
  amd_core::AmdCoreMmio mmio;
  AmdNavi3xNbio nbio;
  Bus bus;
  AmdNavi3xIh ih;
  IhRingPlan plan;
  RegisterModel doorbells{"doorbells", 0x2000};
  std::vector<uint32_t> wb_words = std::vector<uint32_t>(amd_core::AmdCoreWriteback::kWords, 0);
  amd_core::AmdCoreWriteback wb{ArrayView<uint32_t>(wb_words.data(), wb_words.size()), kWbGpu};
  std::vector<uint32_t> ring0_memory, ring1_memory;
  std::unique_ptr<amd_core::AmdCoreIhRing> ring0, ring1;
  uint32_t reg(uint32_t index) { return static_cast<uint32_t>(fake.bar.peek(ob(index))); }
};

void test_init_discrete() {
  IhRig rig(Chip::kNavi31, NbioModel::kNbio43, v(6, 0, 0));
  // Firmware left ring 0 running and the NBIO control with the snoop-off bits set.
  rig.fake.bar.poke(ob(0x80), 1u | 1u << 17);
  rig.fake.set(n43::BifBx0InterruptCntl::kRegister, 0x9u | 0x100u);
  IhSetup setup;
  setup.dummy_page_bus = 0x12'3456'7800ull;
  CHECK(rig.ih.init(setup, *rig.ring0, rig.ring1.get()) == IhStatus::kOk && rig.ih.enabled() && rig.bus.calls == 1);
  // NBIO side: the dummy page >> 8, the override and non-snoop bits cleared, other bits kept.
  CHECK(rig.fake.value(n43::BifBx0InterruptCntl2::kRegister) == 0x12345678u);
  CHECK(rig.fake.value(n43::BifBx0InterruptCntl::kRegister) == 0x100u);
  // The IH doorbell range: S2A entry 1, AWID 0, offset 0x2F0, size 8.
  const uint32_t e1 = rig.fake.value(n43::S2aDoorbellEntry1Ctrl::kRegister);
  CHECK(bits(e1, 0, 0) == 1 && bits(e1, 1, 5) == 0 && bits(e1, 7, 16) == 0x2F0 && bits(e1, 17, 24) == 8 && bits(e1, 28, 31) == 0);
  // Ring 0 (doc bit positions of IH_RB_CNTL).
  const uint32_t c0 = rig.reg(0x80);
  CHECK(bits(c0, 0, 0) == 1 && bits(c0, 1, 5) == 16 && bits(c0, 8, 8) == 1 && bits(c0, 9, 9) == 0 && bits(c0, 16, 16) == 1 &&
        bits(c0, 17, 17) == 1 && bits(c0, 20, 20) == 1 && bits(c0, 21, 21) == 1 && bits(c0, 22, 22) == 0 && bits(c0, 24, 27) == 0 &&
        bits(c0, 28, 30) == 4 && bits(c0, 31, 31) == 0);
  CHECK(rig.reg(0x81) == static_cast<uint32_t>(IhRig::kRing0Gpu >> 8) && rig.reg(0x82) == ((IhRig::kRing0Gpu >> 40) & 0xFF));
  CHECK(rig.reg(0x86) == (static_cast<uint32_t>(rig.ring0->wptr_address()) & ~3u) && rig.reg(0x85) == ((rig.ring0->wptr_address() >> 32) & 0xFFFF));
  CHECK(rig.reg(0x83) == 0 && rig.reg(0x84) == 0 && rig.reg(0x87) == (0x2F0u | 1u << 28));
  // WPTR_OVERFLOW_CLEAR pulsed 0, 1, 0 on OSSSYS 6.0.
  const std::vector<uint64_t> w0 = rig.fake.bar.writes_to(ob(0x80));
  bool pulsed = false;
  for (size_t i = 2; i < w0.size(); ++i) pulsed |= !(w0[i - 2] >> 31 & 1) && (w0[i - 1] >> 31 & 1) && !(w0[i] >> 31 & 1);
  CHECK(pulsed);
  // Ring 1: no overflow enable, no interrupt enable, full drain, the page-fault routing.
  const uint32_t c1 = rig.reg(0x8C);
  CHECK(bits(c1, 0, 0) == 1 && bits(c1, 9, 9) == 1 && bits(c1, 16, 16) == 0 && bits(c1, 17, 17) == 0 && bits(c1, 28, 30) == 4 &&
        bits(c1, 12, 15) == 0 && bits(c1, 1, 5) == 16);
  CHECK(rig.reg(0x8D) == static_cast<uint32_t>(IhRig::kRing1Gpu >> 8) && rig.reg(0x93) == (0x2F2u | 1u << 28));
  CHECK(rig.reg(0x185) == 0 && rig.reg(0x186) == (0x0Au | 0u << 8 | 1u << 16));
  // Storms and the retry CAM.
  CHECK(bits(rig.reg(0xDA), 18, 18) == 1 && bits(rig.reg(0xD5), 3, 3) == 1 && bits(rig.reg(0xF1), 0, 11) == 3);
  CHECK(rig.reg(0x88) == (0x2F4u | 1u << 28) && bits(rig.reg(0xEF), 16, 16) == 1 && bits(rig.reg(0xEF), 0, 4) == 0xF);
  // Self-interrupt; PSP load: no MC_SPACE_GPA_ENABLE.
  CHECK(bits(rig.reg(0xC1), 0, 4) == 8 && bits(rig.reg(0xC1), 8, 8) == 1 && bits(rig.reg(0x18D), 4, 4) == 0);

  // 14.6: rings off, pointers 0, the IH range off last.
  rig.fake.bar.poke(ob(0x83), 0x40);
  rig.fake.bar.poke(ob(0x90), 0x80);
  rig.ih.disable();
  CHECK(!rig.ih.enabled() && bits(rig.reg(0x80), 0, 0) == 0 && bits(rig.reg(0x80), 17, 17) == 0 && bits(rig.reg(0x8C), 0, 0) == 0);
  CHECK(rig.reg(0x83) == 0 && rig.reg(0x84) == 0 && rig.reg(0x8F) == 0 && rig.reg(0x90) == 0 && bits(rig.reg(0xC1), 8, 8) == 0);
  CHECK(bits(rig.fake.value(n43::S2aDoorbellEntry1Ctrl::kRegister), 0, 0) == 0);
  CHECK(rig.time.total_delay_us() >= 1000);
  // Resume: the same programming again.
  CHECK(rig.ih.resume() == IhStatus::kOk && rig.ih.enabled() && bits(rig.fake.value(n43::S2aDoorbellEntry1Ctrl::kRegister), 0, 0) == 1);
  CHECK(rig.bus.calls == 2 && bits(rig.reg(0x80), 0, 0) == 1);
}

void test_init_apu() {
  // Strix Point: OSSSYS 6.1, NBIO 7.11, backdoor load (bus addresses), one ring.
  IhRig rig(Chip::kStrixPoint, NbioModel::kNbio711, v(6, 1, 0), false);
  IhSetup setup;
  setup.psp_load = false;
  setup.dummy_page_bus = 0x1000;
  CHECK(rig.ih.init(setup, *rig.ring0, nullptr) == IhStatus::kOk);
  CHECK(rig.fake.value(n711::BifBx1InterruptCntl2::kRegister) == 0x10);
  // GDC0 IH range on the port pair, size 2.
  CHECK(rig.fake.port_value(n711::Gdc0BifIhDoorbellRange::kRegister) ==
        (n711::Gdc0BifIhDoorbellRange::kOffset.place(0x2F0) | n711::Gdc0BifIhDoorbellRange::kSize.place(2)));
  // 6.1 indices: RB_BASE at 0x83, RB_RPTR at 0x81; bus address (MC_SPACE 2) and MC_SPACE_GPA_ENABLE.
  CHECK(rig.reg(0x83) == static_cast<uint32_t>(IhRig::kRing0Gpu >> 8) && bits(rig.reg(0x80), 28, 30) == 2 && bits(rig.reg(0x18D), 4, 4) == 1);
  CHECK(bits(rig.reg(0xAA), 18, 18) == 1 && rig.reg(0x8C) == 0 && rig.reg(0x186) == 0);
  // No pulse of WPTR_OVERFLOW_CLEAR is required on 6.1; ring 0 ends enabled.
  CHECK(bits(rig.reg(0x80), 0, 0) == 1 && bits(rig.reg(0x80), 17, 17) == 1);
  rig.ih.disable();
  CHECK(rig.fake.port_value(n711::Gdc0BifIhDoorbellRange::kRegister) == n711::Gdc0BifIhDoorbellRange::kOffset.place(0x2F0));
}

void test_refusals() {
  {
    // OSSSYS 6.4: no layout.
    IhRig rig(Chip::kGfx1170, NbioModel::kNbio711, v(6, 4, 0));
    CHECK(!rig.ih.supported() && rig.ih.init({}, *rig.ring0, nullptr) == IhStatus::kUnsupported && rig.ih.controller() == nullptr);
    CHECK(rig.ih.set_clock_gating(true) == IhStatus::kUnsupported && rig.ih.enable_sram_power_gating() == IhStatus::kUnsupported);
    CHECK(rig.fake.total_writes() <= 2);   // only configure_indirect()
  }
  {
    // NBIO 7.11.4: the interrupt control registers are not indexed.
    IhRig rig(Chip::kGfx1153, NbioModel::kNbif631, v(6, 1, 0));
    const size_t before = rig.fake.total_writes();
    CHECK(rig.ih.init({}, *rig.ring0, nullptr) == IhStatus::kUnsupported && rig.fake.total_writes() == before);
  }
  IhRig rig(Chip::kNavi31, NbioModel::kNbio43, v(6, 0, 0));
  const size_t before = rig.fake.total_writes();
  IhSetup bad;
  bad.dummy_page_bus = 0x1080;   // not 256-byte aligned
  CHECK(rig.ih.init(bad, *rig.ring0, rig.ring1.get()) == IhStatus::kBadConfig);
  bad.dummy_page_bus = uint64_t{1} << 40;
  CHECK(rig.ih.init(bad, *rig.ring0, rig.ring1.get()) == IhStatus::kBadConfig);
  // A discrete part needs ring 1; ring 0 built for bus addresses does not match PSP load.
  CHECK(rig.ih.init({}, *rig.ring0, nullptr) == IhStatus::kBadConfig);
  IhSetup direct;
  direct.psp_load = false;
  CHECK(rig.ih.init(direct, *rig.ring0, rig.ring1.get()) == IhStatus::kBadConfig);
  CHECK(rig.ih.init({}, *rig.ring1, rig.ring0.get()) == IhStatus::kBadConfig);
  CHECK(rig.fake.total_writes() == before && rig.ih.resume() == IhStatus::kBadConfig);
  // Bus mastering refused: everything is taken down again.
  rig.bus.ok = false;
  CHECK(rig.ih.init({}, *rig.ring0, rig.ring1.get()) == IhStatus::kBusMaster && !rig.ih.enabled());
  CHECK(bits(rig.reg(0x80), 0, 0) == 0 && bits(rig.fake.value(n43::S2aDoorbellEntry1Ctrl::kRegister), 0, 0) == 0);
}

void test_gating() {
  IhRig rig(Chip::kNavi31, NbioModel::kNbio43, v(6, 0, 0));
  constexpr uint32_t kOverrides = 1u << 27 | 1u << 28 | 1u << 29 | 1u << 30 | 1u << 31;
  rig.fake.bar.poke(ob(0xDB), kOverrides | 0x55);
  CHECK(rig.ih.set_clock_gating(true) == IhStatus::kOk && rig.reg(0xDB) == 0x55);
  const size_t writes = rig.fake.bar.writes_to(ob(0xDB)).size();
  CHECK(rig.ih.set_clock_gating(true) == IhStatus::kOk && rig.fake.bar.writes_to(ob(0xDB)).size() == writes);   // no change, no write
  CHECK(rig.ih.set_clock_gating(false) == IhStatus::kOk && rig.reg(0xDB) == (kOverrides | 0x55));
  rig.fake.bar.poke(ob(0xE9), 0xFFFFFFFFu);
  CHECK(rig.ih.enable_sram_power_gating() == IhStatus::kOk);
  const std::vector<uint64_t> w = rig.fake.bar.writes_to(ob(0xE9));
  CHECK(w.size() == 3 && (w[0] & 1) == 0 && (w[0] >> 16 & 1) == 0);
  CHECK(bits(static_cast<uint32_t>(w[1]), 1, 3) == 2 && bits(static_cast<uint32_t>(w[1]), 17, 19) == 2 && (w[1] & 1) == 0);
  CHECK(bits(static_cast<uint32_t>(w[2]), 0, 3) == 5 && bits(static_cast<uint32_t>(w[2]), 16, 19) == 5);
  CHECK(bits(static_cast<uint32_t>(w[2]), 4, 15) == 0xFFF);   // the hysteresis and delays are kept
  // OSSSYS 6.1 has them elsewhere.
  IhRig apu(Chip::kStrixPoint, NbioModel::kNbio711, v(6, 1, 0), false);
  apu.fake.bar.poke(ob(0xA9), kOverrides);
  CHECK(apu.ih.set_clock_gating(true) == IhStatus::kOk && apu.reg(0xA9) == 0);
  CHECK(apu.ih.enable_sram_power_gating() == IhStatus::kOk && apu.fake.bar.writes_to(ob(0xAD)).size() == 3);
}

// --- router ------------------------------------------------------------------------------------------------------------------------------

struct Sink final : IAmdNavi3xIrqSink {
  std::atomic<int> user_fences{0}, sdma_user{0}, mes{0}, faults{0}, vm{0}, fatal{0}, self{0};
  uint32_t last_doorbell = 0, last_sdma_doorbell = 0;
  bool last_sdma_known = false;
  uint8_t last_mes_type = 0;
  QueueFault last_fault = QueueFault::kBadOpcode;
  amd_core::CpRingId last_ring{};
  FaultHub last_hub = FaultHub::kGfx;
  amd_core::VmFault last_vm{};
  SdmaRingId last_sdma{};
  // The router calls the sink from every thread that processes an IH ring: the last-seen fields are written under this lock.
  std::mutex lock;
  void user_queue_fence(const amd_core::CpRingId& ring, uint32_t doorbell) override {
    std::lock_guard<std::mutex> guard(lock);
    ++user_fences;
    last_ring = ring;
    last_doorbell = doorbell;
  }
  void user_sdma_fence(const SdmaRingId& ring, bool known, uint32_t doorbell) override {
    std::lock_guard<std::mutex> guard(lock);
    ++sdma_user;
    last_sdma = ring;
    last_sdma_known = known;
    last_sdma_doorbell = doorbell;
  }
  void mes_message(uint8_t type, const amd_core::IvEntry&) override {
    std::lock_guard<std::mutex> guard(lock);
    ++mes;
    last_mes_type = type;
  }
  void queue_fault(QueueFault fault, const amd_core::CpRingId& ring, const amd_core::IvEntry&) override {
    std::lock_guard<std::mutex> guard(lock);
    ++faults;
    last_fault = fault;
    last_ring = ring;
  }
  void vm_fault(FaultHub hub, const amd_core::VmFault& fault, const amd_core::IvEntry&) override {
    std::lock_guard<std::mutex> guard(lock);
    ++vm;
    last_hub = hub;
    last_vm = fault;
  }
  void fatal_error(const amd_core::IvEntry&) override { ++fatal; }
  void self_interrupt(const amd_core::IvEntry&) override { ++self; }
};

amd_core::IvEntry iv(uint8_t client, uint8_t source, uint8_t ring_id = 0, uint32_t data0 = 0) {
  amd_core::IvEntry e;
  e.client = client;
  e.source = source;
  e.ring_id = ring_id;
  e.data[0] = data0;
  return e;
}
constexpr uint8_t cp_ring(uint8_t me, uint8_t pipe, uint8_t queue) { return static_cast<uint8_t>(queue << 4 | me << 2 | pipe); }

struct FenceRig {
  static constexpr uint64_t kWbGpu = 0x100000;
  FakeDriverTime time;
  std::vector<uint32_t> wb_words = std::vector<uint32_t>(amd_core::AmdCoreWriteback::kWords, 0);
  amd_core::AmdCoreWriteback wb{ArrayView<uint32_t>(wb_words.data(), wb_words.size()), kWbGpu};
  uint32_t slot = wb.allocate().value_or(0);
  amd_core::AmdCoreFences fences{wb, slot, 256, time};
};

void AmdNavi3xIrqRouterTestNoop(void*, const amd_core::IvEntry&) {}

void test_router() {
  CHECK(irq_client_name(irq_client::kGrbmCp) != nullptr && irq_client_name(0x01) == nullptr && irq_client_name(0x1F) != nullptr &&
        irq_client_name(0x40) == nullptr);
  Sink sink;
  AmdNavi3xIrqRouter router(sink, true);
  FenceRig compute, sdma1;
  CHECK(router.bind_kernel_ring(1, 2, 1, compute.fences));
  CHECK(!router.bind_kernel_ring(1, 2, 1, compute.fences));   // duplicate
  CHECK(!router.bind_kernel_ring(3, 0, 0, compute.fences));   // the MES is not a kernel ring
  CHECK(!router.bind_kernel_ring(0, 4, 0, compute.fences) && !router.bind_kernel_ring(0, 0, 8, compute.fences));
  CHECK(router.bind_sdma_ring(1, sdma1.fences) && !router.bind_sdma_ring(1, sdma1.fences) && !router.bind_sdma_ring(2, sdma1.fences));
  amd_core::AmdCoreIrqTable table;
  CHECK(router.register_handlers(table) && table.size() == 11);
  table.seal();
  router.seal();
  CHECK(!router.bind_kernel_ring(0, 0, 0, compute.fences));   // sealed

  // EOP of the bound compute ring: its fence sequence sees the value in the slot.
  const uint64_t seq = compute.fences.next().value_or(0);
  compute.wb.write(compute.slot, static_cast<uint32_t>(seq));
  CHECK(table.dispatch(iv(0x14, 181, cp_ring(1, 2, 1))) && compute.fences.signalled(seq) && router.kernel_fences() == 1);
  // EOP of an unbound ring: a user queue, by the doorbell in src_data[0].
  CHECK(table.dispatch(iv(0x14, 181, cp_ring(1, 3, 2), 0x2A)) && sink.user_fences == 1 && sink.last_doorbell == 0x2A);
  CHECK(sink.last_ring.me == 1 && sink.last_ring.pipe == 3 && sink.last_ring.queue == 2);
  // ME 3: a MES message.
  CHECK(table.dispatch(iv(0x14, 181, cp_ring(3, 0, 0), 7u << 26 | 5)) && sink.mes == 1 && sink.last_mes_type == 7 && sink.user_fences == 1);
  // Faults.
  CHECK(table.dispatch(iv(0x14, 183, cp_ring(0, 1, 0))) && sink.last_fault == QueueFault::kBadOpcode && sink.last_ring.pipe == 1);
  CHECK(table.dispatch(iv(0x14, 184, cp_ring(1, 0, 3))) && sink.last_fault == QueueFault::kPrivilegedRegister && sink.last_ring.queue == 3);
  CHECK(table.dispatch(iv(0x14, 185, cp_ring(0, 0, 0))) && sink.last_fault == QueueFault::kPrivilegedInstruction && sink.faults == 3);
  // SDMA trap: instance 1 queue 0 is the kernel ring; queue 2 a user queue.
  const uint64_t s = sdma1.fences.next().value_or(0);
  sdma1.wb.write(sdma1.slot, static_cast<uint32_t>(s));
  CHECK(table.dispatch(iv(0x0A, 49, 0x10)) && sdma1.fences.signalled(s) && router.kernel_fences() == 2);
  CHECK(table.dispatch(iv(0x0A, 49, 0x02)) && sink.sdma_user == 1 && sink.last_sdma.instance == 0 && sink.last_sdma.queue == 2 && !sink.last_sdma_known);
  // An SDMA trap of instance 0 queue 0 with no kernel ring bound goes to the sink.
  CHECK(table.dispatch(iv(0x0A, 49, 0x00)) && sink.sdma_user == 2);
  // SDMA fence: the doorbell is src_data[0] >> 2.
  CHECK(table.dispatch(iv(0x0A, 67, 0x13, 0x400)) && sink.last_sdma_known && sink.last_sdma_doorbell == 0x100 && sink.last_sdma.instance == 1);
  // VM faults per hub.
  amd_core::IvEntry f = iv(0x12, 0);
  f.vmid = 3;
  f.vmid_mmhub = true;
  f.pasid = 0x42;
  CHECK(table.dispatch(f) && sink.last_hub == FaultHub::kMm && sink.last_vm.pasid == 0x42);
  CHECK(table.dispatch(iv(0x0A, 0)) && sink.last_hub == FaultHub::kGfx && sink.vm == 2);
  // RAS and the self-interrupt.
  CHECK(table.dispatch(iv(0x0A, 128)) && table.dispatch(iv(0x17, 0)) && sink.fatal == 2);
  CHECK(table.dispatch(iv(0x00, 0)) && sink.self == 1);
  // Sources nobody handles.
  CHECK(!table.dispatch(iv(0x14, 177)) && !table.dispatch(iv(0x0A, 50)) && !table.dispatch(iv(0x12, 1)));
  // A full table refuses.
  amd_core::AmdCoreIrqTable small;
  AmdNavi3xIrqRouter other(sink, false);
  for (uint32_t i = 0; i < amd_core::AmdCoreIrqTable::kMaxHandlers - 5; ++i) CHECK(small.add(0x30, static_cast<uint8_t>(i), &AmdNavi3xIrqRouterTestNoop, nullptr));
  CHECK(!other.register_handlers(small));
  amd_core::AmdCoreIrqTable sealed;
  sealed.seal();
  CHECK(!other.register_handlers(sealed));
}

void test_through_ring() {
  // Entries written into a real IH ring (OSSSYS 6.0, GPU addresses) are dispatched through the router.
  IhRig rig(Chip::kNavi31, NbioModel::kNbio43, v(6, 0, 0));
  CHECK(rig.ih.init({}, *rig.ring0, rig.ring1.get()) == IhStatus::kOk);
  Sink sink;
  AmdNavi3xIrqRouter router(sink, true);
  amd_core::AmdCoreIrqTable table;
  CHECK(router.register_handlers(table));
  table.seal();
  router.seal();
  const uint32_t entries[3][8] = {
      {0x14u | 181u << 8 | uint32_t{cp_ring(1, 0, 4)} << 16, 0, 0, 0, 0x33, 0, 0, 0},   // user queue EOP, doorbell 0x33
      {0x14u | 184u << 8, 0, 0, 0, 0, 0, 0, 0},                                         // privileged register on gfx pipe 0
      {0x0Au | 67u << 8 | 0x10u << 16, 0, 0, 0, 0x88, 0, 0, 0},                         // SDMA fence, doorbell 0x22
  };
  for (uint32_t e = 0; e < 3; ++e)
    for (uint32_t w = 0; w < 8; ++w) rig.ring0_memory[e * 8 + w] = entries[e][w];
  rig.wb.write(static_cast<uint32_t>((rig.ring0->wptr_address() - IhRig::kWbGpu) / 4), 3 * 32);
  CHECK(rig.ih.process(table) == 3);
  CHECK(sink.user_fences == 1 && sink.last_doorbell == 0x33 && sink.faults == 1 && sink.last_fault == QueueFault::kPrivilegedRegister);
  CHECK(sink.sdma_user == 1 && sink.last_sdma_doorbell == 0x22 && rig.ring0->read_pointer() == 96);
  // The read pointer went to the ring 0 doorbell (32-bit slot 0x2F0).
  CHECK(!rig.doorbells.writes_to(0x2F0 * 4).empty() && rig.doorbells.writes_to(0x2F0 * 4).back() == 96);
}

void test_threads() {
  Sink sink;
  AmdNavi3xIrqRouter router(sink, false);
  FenceRig rings[4];
  for (uint8_t p = 0; p < 4; ++p) CHECK(router.bind_kernel_ring(1, p, 0, rings[p].fences));
  amd_core::AmdCoreIrqTable table;
  CHECK(router.register_handlers(table));
  table.seal();
  router.seal();
  std::vector<std::thread> threads;
  for (uint8_t t = 0; t < 4; ++t) {
    threads.emplace_back([&, t] {
      for (uint32_t i = 0; i < 200; ++i) {
        (void)table.dispatch(iv(0x14, 181, cp_ring(1, static_cast<uint8_t>((t + i) % 4), 0)));
        (void)table.dispatch(iv(0x14, 181, cp_ring(2, 0, 0), i));   // user queues
      }
    });
  }
  for (std::thread& th : threads) th.join();
  CHECK(router.kernel_fences() == 800 && sink.user_fences == 800);
}

// --- 14.5 ---------------------------------------------------------------------------------------------------------------------------------

uint64_t gb(reg::Reg r) { return reg::gc_byte(r); }

void test_cp_interrupts() {
  RegisterModel mmio("gc", 0x100000);
  AmdNavi3xGc g(mmio, reg::GcHeader::Gc1100);
  mmio.poke(gb(gc::CpIntCntlRing0::kRegister), 0x1);           // an unrelated bit is kept
  CpInterruptSet set;
  set.gfx_pipes = 2;
  set.sdma_instances = 2;
  set.mes_debug = true;
  set.gui_idle = true;
  CHECK(set_cp_interrupts(g, set, true));
  const uint32_t r0 = static_cast<uint32_t>(mmio.peek(gb(gc::CpIntCntlRing0::kRegister)));
  // TIME_STAMP [26], GENERIC0 [31], PRIV_REG [23], OPCODE_ERROR [24], PRIV_INSTR [22], GUI idle [21:18].
  CHECK(r0 == (0x1u | 1u << 26 | 1u << 31 | 1u << 23 | 1u << 24 | 1u << 22 | 0xFu << 18));
  CHECK(mmio.peek(gb(gc::CpIntCntlRing1::kRegister)) == (1u << 26 | 1u << 31 | 1u << 23 | 1u << 24 | 1u << 22));
  for (const reg::Reg p : {gc::CpMe1Pipe0IntCntl::kRegister, gc::CpMe1Pipe3IntCntl::kRegister})
    CHECK(mmio.peek(gb(p)) == (1u << 26 | 1u << 31 | 1u << 23 | 1u << 24));
  CHECK((mmio.peek(gb(gc::Sdma0Cntl::kRegister)) & 1) == 1 && (mmio.peek(gb(sdma_register(gc::Sdma0Cntl::kRegister, 1))) & 1) == 1);
  CHECK(mmio.peek(gb(gc::CpcIntCntl::kRegister)) == 1u << 26);
  // CPC_INT_CNTL was written with ME 3 pipe 0 selected, and the select is 0 again.
  const std::vector<uint64_t> sel = mmio.writes_to(gb(gc::GrbmGfxCntl::kRegister));
  CHECK(sel.size() == 2 && sel[0] != 0 && sel[1] == 0 && mmio.peek(gb(gc::GrbmGfxCntl::kRegister)) == 0);
  // Disable clears exactly those bits.
  CHECK(set_cp_interrupts(g, set, false));
  CHECK(mmio.peek(gb(gc::CpIntCntlRing0::kRegister)) == 0x1 && mmio.peek(gb(gc::CpIntCntlRing1::kRegister)) == 0 &&
        mmio.peek(gb(gc::CpMe1Pipe2IntCntl::kRegister)) == 0 && mmio.peek(gb(gc::CpcIntCntl::kRegister)) == 0);
  // One gfx pipe leaves ring 1 alone; the legacy KIQ's GENERIC2 on its pipe and in CPC_INT_CNTL.
  RegisterModel m2("gc", 0x100000);
  AmdNavi3xGc g2(m2, reg::GcHeader::Gc1100);
  CpInterruptSet kiq;
  kiq.legacy_kiq = true;
  kiq.kiq_pipe = 1;
  kiq.end_of_pipe = false;
  kiq.faults = false;
  CHECK(set_cp_interrupts(g2, kiq, true));
  CHECK(m2.writes_to(gb(gc::CpIntCntlRing1::kRegister)).empty() && m2.writes_to(gb(gc::CpIntCntlRing0::kRegister)).empty());
  CHECK(m2.peek(gb(gc::CpMe1Pipe1IntCntl::kRegister)) == 1u << 29 && m2.writes_to(gb(gc::CpMe1Pipe0IntCntl::kRegister)).empty());
  CHECK(m2.peek(gb(gc::CpcIntCntl::kRegister)) == 1u << 29);
  // Refusals write nothing.
  RegisterModel m3("gc", 0x100000);
  AmdNavi3xGc g3(m3, reg::GcHeader::Gc1100);
  CpInterruptSet bad;
  bad.gfx_pipes = 3;
  CHECK(!set_cp_interrupts(g3, bad, true));
  bad.gfx_pipes = 0;
  CHECK(!set_cp_interrupts(g3, bad, true));
  bad = CpInterruptSet{};
  bad.sdma_instances = 3;
  CHECK(!set_cp_interrupts(g3, bad, true));
  bad = CpInterruptSet{};
  bad.kiq_pipe = 4;
  CHECK(!set_cp_interrupts(g3, bad, true) && m3.write_count() == 0);

  // The doorbell of a user gfx queue from a privileged-register fault.
  RegisterModel m4("gc", 0x100000);
  AmdNavi3xGc g4(m4, reg::GcHeader::Gc1100);
  m4.poke(gb(gc::CpRbDoorbellControl::kRegister), 1u << 30 | 0x11Au << 2);
  CHECK(user_gfx_queue_doorbell(g4, amd_core::CpRingId{0, 1, 0}).value_or(0) == 0x11A);
  const std::vector<uint64_t> s4 = m4.writes_to(gb(gc::GrbmGfxCntl::kRegister));
  CHECK(s4.size() == 2 && s4[1] == 0);
  CHECK(!user_gfx_queue_doorbell(g4, amd_core::CpRingId{1, 0, 0}));
}

}  // namespace

int main() {
  test_layouts();
  test_plans();
  test_init_discrete();
  test_init_apu();
  test_refusals();
  test_gating();
  test_router();
  test_through_ring();
  test_threads();
  test_cp_interrupts();
  if (g_failed != 0) {
    printf("AmdNavi3xIhTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdNavi3xIhTest: all passed\n");
  return 0;
}
