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

// The register map of the Adreno GMU unit (AdrenoGmu/AdrenoGmuRegisterMap): the GMU offset arithmetic of section 4.3, where the RSCC is found
// (section 4.1), the per-generation register set, and the rejection of windows too small for the chip — against register models.
#include <stdint.h>
#include <stdio.h>
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuRegisterMap.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuRegisters.hpp"
#include "RegisterModel.hpp"

using namespace hardware;
using namespace hardware::adreno_gmu;
using drivertest::RegisterModel;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint64_t kGmuOffset = 0x1a000 * 4;   // a630: gpu at 0x5000000, gmu at 0x506a000 (section 4.3)
constexpr uint64_t kGmuLength = 0x30000;       // 0x506a000..0x509a000

const ChipInfo& chip(uint32_t id) {
  const ChipInfo* c = find_chip(id, {});
  return *c;
}

void test_gmu_arithmetic() {
  RegisterModel gpu("gpu", 0x90000), gmu("gmu", kGmuLength);
  AdrenoGmuRegisterMap map;
  AdrenoGmuRegisterMap::Spaces spaces;
  spaces.gpu = &gpu;
  spaces.gmu = &gmu;
  spaces.gmu_offset = kGmuOffset;
  CHECK(map.bind(chip(0x06030001), PowerControl::LegacyGmu, spaces) == AdrenoGmuRegisterMap::Status::Ok);
  // GMU_CM3_SYSRESET 0x1f800: byte 0x1f800 * 4 - 0x68000 = 0x16000 of the window.
  map.gmu_write(reg::gmu::kGmuCm3Sysreset, 1);
  CHECK(gmu.writes_to(0x16000).size() == 1 && gmu.peek(0x16000) == 1);
  CHECK(map.gmu_byte(reg::gmu::kGmuCm3ItcmStart) == 0x1b400u * 4 - kGmuOffset);
  // The A630 family's RSCC is inside the gmu mapping at +0x23000; RSCC register r at 0x23000 + r * 4.
  CHECK(map.has_rscc());
  map.rscc_write(reg::rscc::kGpuRsccRscStatus0Drv0, 0x5);
  CHECK(gmu.peek(0x23000 + reg::rscc::kGpuRsccRscStatus0Drv0 * 4) == 0x5);
  // update and poll go through the same arithmetic.
  gmu.poke(map.gmu_byte(reg::gmu::kGmuCm3FwInitResult), 0xbabeface);
  drivertest::FakeDriverTime time;
  uint32_t last = 0;
  CHECK(map.gmu_poll(reg::gmu::kGmuCm3FwInitResult, 0xffffffff, 0xbabeface, time, 100, 10, &last) && last == 0xbabeface);
  CHECK(!map.gmu_poll(reg::gmu::kGmuCm3FwInitResult, 0xffffffff, 0x100, time, 100, 10));
  (void)map.gmu_update(reg::gmu::kGmuCm3FwInitResult, 0xff, 0x12);
  CHECK(gmu.peek(map.gmu_byte(reg::gmu::kGmuCm3FwInitResult)) == 0xbabefa12);
  // GPU registers by their dword offset; 64-bit registers low word first.
  map.gpu_write64(map.set().cp_sqe_instr_base, 0x1122334455667788ull);
  CHECK(gpu.wrote_exactly({{0x830 * 4, 0x55667788}, {0x831 * 4, 0x11223344}}));
  CHECK(map.bad_accesses() == 0 && gmu.violations().empty() && gpu.violations().empty());
  // A register below the window is caught, not wrapped onto another one.
  CHECK(map.gmu_read(0x100) == 0xffffffffu && map.bad_accesses() == 1);
  map.gmu_write(0x100, 1);
  CHECK(map.bad_accesses() == 2 && gmu.write_count() == 3);
}

void test_rscc_locations() {
  // A650 family and A7xx: the `rscc` resource.
  {
    RegisterModel gpu("gpu", 0x90000), gmu("gmu", kGmuLength), rscc("rscc", 0x10000);
    AdrenoGmuRegisterMap map;
    AdrenoGmuRegisterMap::Spaces spaces{&gpu, &gmu, kGmuOffset, &rscc};
    CHECK(map.bind(chip(0x07030001), PowerControl::Gmu, spaces) == AdrenoGmuRegisterMap::Status::Ok);
    map.rscc_write(reg::rscc::kRsccTcs3Drv0Status, 7);
    CHECK(rscc.peek(reg::rscc::kRsccTcs3Drv0Status * 4) == 7 && gmu.write_count() == 0);
    // Without the resource the bind fails.
    AdrenoGmuRegisterMap::Spaces missing{&gpu, &gmu, kGmuOffset};
    CHECK(map.bind(chip(0x06050002), PowerControl::Gmu, missing) == AdrenoGmuRegisterMap::Status::NoRscc);
    // A resource too small for the ten TCSs of the A740 family.
    RegisterModel small("rscc", (reg::rscc::kRsccTcs3Drv0Status + 5) * 4);
    AdrenoGmuRegisterMap::Spaces too_small{&gpu, &gmu, kGmuOffset, &small};
    CHECK(map.bind(chip(0x07030001), PowerControl::Gmu, too_small) == AdrenoGmuRegisterMap::Status::Ok);
    CHECK(map.bind(chip(0x43050a01), PowerControl::Gmu, too_small) == AdrenoGmuRegisterMap::Status::RsccOutside);
  }
  // A8xx: the GPU block + 0x50000.
  {
    RegisterModel gpu("gpu", 0x60000), gmu("gmu", kGmuLength);
    AdrenoGmuRegisterMap map;
    AdrenoGmuRegisterMap::Spaces spaces{&gpu, &gmu, kGmuOffset};
    CHECK(map.bind(chip(0x44050001), PowerControl::Gmu, spaces) == AdrenoGmuRegisterMap::Status::Ok);
    map.rscc_write(reg::rscc::kRsccTcs9Drv0Status, 9);
    CHECK(gpu.peek(0x50000 + reg::rscc::kRsccTcs9Drv0Status * 4) == 9);
    CHECK(map.set().cp_sqe_instr_base == reg::gpu::kCpSqeInstrBaseA8xx && map.set().keepalive == reg::gmu::kGmuGmuPwrColKeepaliveA8xx);
    RegisterModel short_gpu("gpu", 0x50000);
    AdrenoGmuRegisterMap::Spaces short_spaces{&short_gpu, &gmu, kGmuOffset};
    CHECK(map.bind(chip(0x44050001), PowerControl::Gmu, short_spaces) == AdrenoGmuRegisterMap::Status::RsccOutside);
    CHECK(!map.has_rscc());
  }
}

void test_optional_windows() {
  RegisterModel gpu("gpu", 0x90000), gmu("gmu", kGmuLength), pdc("pdc", 0x8000), seq("seq", 0x1000), cx("cx", 0x2000);
  AdrenoGmuRegisterMap map;
  AdrenoGmuRegisterMap::Spaces spaces{&gpu, &gmu, kGmuOffset, nullptr, &pdc, &seq, &cx};
  CHECK(map.bind(chip(0x06030001), PowerControl::LegacyGmu, spaces) == AdrenoGmuRegisterMap::Status::Ok);
  CHECK(map.has_pdc() && map.has_pdc_seq() && map.has_cx_misc());
  map.pdc_write(reg::pdc::kGpuEnablePdc, 0x80000001);
  map.pdc_seq_write(3, 0xfebea1e1);
  map.cx_misc_write(reg::cx_misc::kCxMiscTcmRetCntl, 1);
  CHECK(pdc.peek(reg::pdc::kGpuEnablePdc * 4) == 0x80000001 && map.pdc_read(reg::pdc::kGpuEnablePdc) == 0x80000001);
  CHECK(seq.peek(12) == 0xfebea1e1 && cx.peek(reg::cx_misc::kCxMiscTcmRetCntl * 4) == 1 && map.cx_misc_read(reg::cx_misc::kCxMiscTcmRetCntl) == 1);
  AdrenoGmuRegisterMap::Spaces bare{&gpu, &gmu, kGmuOffset};
  CHECK(map.bind(chip(0x06030001), PowerControl::LegacyGmu, bare) == AdrenoGmuRegisterMap::Status::Ok);
  CHECK(!map.has_pdc() && !map.has_pdc_seq() && !map.has_cx_misc());
}

void test_window_checks() {
  RegisterModel gpu("gpu", 0x90000);
  AdrenoGmuRegisterMap map;
  // No spaces at all.
  CHECK(map.bind(chip(0x06030001), PowerControl::LegacyGmu, {}) == AdrenoGmuRegisterMap::Status::NoGpu);
  AdrenoGmuRegisterMap::Spaces no_gmu{&gpu};
  CHECK(map.bind(chip(0x06030001), PowerControl::LegacyGmu, no_gmu) == AdrenoGmuRegisterMap::Status::NoGmu);
  // A GMU window that stops before GMU_AO_SPARE_CNTL.
  RegisterModel short_gmu("gmu", (reg::gmu::kGmuAoSpareCntl * 4 - kGmuOffset));
  AdrenoGmuRegisterMap::Spaces short_spaces{&gpu, &short_gmu, kGmuOffset};
  CHECK(map.bind(chip(0x06030001), PowerControl::LegacyGmu, short_spaces) == AdrenoGmuRegisterMap::Status::GmuWindowTooSmall);
  // A window that starts above the ITCM (an offset too large).
  RegisterModel gmu("gmu", kGmuLength);
  AdrenoGmuRegisterMap::Spaces high{&gpu, &gmu, reg::gmu::kGmuCm3ItcmStart * 4 + 4};
  CHECK(map.bind(chip(0x06030001), PowerControl::LegacyGmu, high) == AdrenoGmuRegisterMap::Status::GmuWindowTooSmall);
  // Wrapper chips need only the CGC registers in their gmu window; no RSCC.
  const uint64_t wrapper_offset = reg::gmu::kGpuGmuAoGmuCgcModeCntl * 4;
  RegisterModel wrapper_gmu("gmu", 0x10);
  AdrenoGmuRegisterMap::Spaces wrapper{&gpu, &wrapper_gmu, wrapper_offset};
  CHECK(map.bind(chip(0x06010000), PowerControl::Wrapper, wrapper) == AdrenoGmuRegisterMap::Status::Ok);
  CHECK(!map.has_rscc());
  map.gmu_write(reg::gmu::kGpuGmuAoGmuCgcHystCntl, 0x5555);
  CHECK(wrapper_gmu.peek(8) == 0x5555 && map.bad_accesses() == 0);
  // The RSCC of a GMU-window chip must fit in the window.
  RegisterModel no_rscc_room("gmu", 0x23010);
  AdrenoGmuRegisterMap::Spaces cramped{&gpu, &no_rscc_room, kGmuOffset};
  CHECK(map.bind(chip(0x06030001), PowerControl::LegacyGmu, cramped) == AdrenoGmuRegisterMap::Status::GmuWindowTooSmall ||
        map.bind(chip(0x06030001), PowerControl::LegacyGmu, cramped) == AdrenoGmuRegisterMap::Status::RsccOutside);
}

void test_register_sets() {
  const AdrenoGmuRegisterSet a630 = register_set(chip(0x06030001));
  CHECK(a630.log_address == reg::gmu::kGpuGmuCxGmuPwrColCpMsg && a630.chip_id == reg::gmu::kGmuHfiSfrAddr && a630.gx_off_mask == 0xc0);
  CHECK(a630.gx_status == reg::gmu::kGmuSptpracPwrClkStatusA6xx && a630.cp_context_switch_cntl == 0x8a0);
  const AdrenoGmuRegisterSet a730 = register_set(chip(0x07030001));
  CHECK(a730.chip_id == reg::gmu::kGmuGeneral10A7xx && a730.log_address == reg::gmu::kGmuGeneral8A7xx && a730.gx_off_mask == 0x3);
  CHECK(a730.always_on_low == reg::gmu::kGmuAlwaysOnCounterLA6xxA7xx && a730.rbbm_clock_cntl_global == reg::gpu::kRbbmClockCntlGlobalA7xx);
  const AdrenoGmuRegisterSet a750 = register_set(chip(0x43051401));
  CHECK(a750.always_on_low == reg::gmu::kGmuCxAoCounterL && a750.always_on_high == reg::gmu::kGmuCxAoCounterH);
  const AdrenoGmuRegisterSet a830 = register_set(chip(0x44050001));
  CHECK(a830.chip_id == reg::gmu::kGmuGeneral10A8xx && a830.gx_status == reg::gmu::kGmuPwrClkStatus && a830.cp_context_switch_cntl == 0x8c0);
  CHECK(a830.cp_aqe_instr_base_0 == reg::gpu::kCpAqeInstrBase0A8xx && a730.cp_aqe_instr_base_0 == 0);
  // Every A6xx/A7xx chip has the register set its generation says.
  for (const ChipInfo& c : chip_catalog()) {
    const AdrenoGmuRegisterSet s = register_set(c);
    CHECK(s.keepalive != 0 && s.cp_sqe_instr_base != 0 && s.rbbm_status != 0 && s.gx_status != 0);
    CHECK((s.cp_aqe_instr_base_0 != 0) == (generation(c) == Generation::A8xx));
  }
}

void test_sub_window() {
  RegisterModel inner("inner", 0x100);
  AdrenoGmuSubWindow window;
  CHECK(!window.bound() && window.read32(0) == 0xffffffffu && window.bad_accesses() == 1);
  CHECK(!window.bind(&inner, 0x80, 0x81));   // past the end
  CHECK(!window.bind(&inner, 0x101, 0));
  CHECK(!window.bind(nullptr, 0, 0));
  CHECK(window.bind(&inner, 0x80, 0x80));
  window.write32(0x7c, 0xabcd);
  CHECK(inner.peek(0xfc) == 0xabcd && window.read32(0x7c) == 0xabcd);
  window.write32(0x80, 1);   // just past
  CHECK(window.bad_accesses() == 2 && inner.write_count() == 1);
  CHECK(window.read(0x7e, 4) == 0xffffffffu && window.bad_accesses() == 3);
  CHECK(window.read(~uint64_t{0} - 1, 4) == 0xffffffffu && window.bad_accesses() == 4);
}

}  // namespace

int main() {
  test_gmu_arithmetic();
  test_rscc_locations();
  test_optional_windows();
  test_window_checks();
  test_register_sets();
  test_sub_window();
  if (g_failed) {
    printf("AdrenoGmuRegisterMapTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AdrenoGmuRegisterMapTest: all passed\n");
  return 0;
}
