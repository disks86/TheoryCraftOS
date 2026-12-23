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

// GPU hardware init of the Adreno A7xx unit (docs/Hardware/Qualcomm/AdrenoA7xx.md section 7.3 steps 1-31, 7.4 protect, 15.3 clock gating):
// for every chip the register writes in the document's order with the document's values, what each chip leaves out (GMEM range on A730 and
// A702, bicubic table only on X1-85, the A750 ECO bits, the whole A702 path), the read-modify-writes keeping other bits, the secure-monitor
// aperture request and its failure, and bad input.
#include <stdint.h>
#include <stdio.h>
#include <vector>
#include "FakeAdrenoGmuSecureWorld.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA7xx/AdrenoA7xxHwInit.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA7xx/AdrenoA7xxInterrupts.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA7xx/AdrenoA7xxRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA7xx/AdrenoA7xxTables.hpp"
#include "RegisterModel.hpp"

using namespace hardware;
using namespace hardware::adreno_a7xx;
using drivertest::RegisterModel;
using Write = RegisterModel::Write;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint64_t kGmuOffset = 0x1a000 * 4;
uint64_t W(uint32_t reg) { return uint64_t{reg} * 4; }

struct World {
  RegisterModel gpu{"gpu", 0x90000};
  RegisterModel gmu{"gmu", 0x30000};
  RegisterModel rscc{"rscc", 0x10000};
  drivertest::FakeDriverTime time;
  drivertest::FakeAdrenoGmuSecureWorld secure;
  Identity identity;
  adreno_gmu::AdrenoGmuRegisterMap map;
  HwInitInput input;

  explicit World(uint32_t id) : identity(identify_chip_id(id)) {
    adreno_gmu::AdrenoGmuRegisterMap::Spaces spaces{&gpu, &gmu, kGmuOffset, &rscc, nullptr, nullptr, nullptr};
    if (map.bind(*identity.gmu, identity.gmu->power, spaces) != adreno_gmu::AdrenoGmuRegisterMap::Status::Ok) printf("bind failed\n");
    input.chip = identity.chip;
    input.gmu_chip = identity.gmu;
    if (!ubwc_values(*identity.chip, identity.chip->ubwc, &input.ubwc)) printf("ubwc failed\n");
    input.secure = &secure;
    // The A750's global clock-gating handshake reports TXDONE at once.
    gpu.define(W(map.set().rbbm_cgc_p2s_status)).reset_value(1);
  }
  uint64_t g(uint32_t reg) const { return map.gmu_byte(reg); }
  // The GPU writes from the first write to `reg` on.
  std::vector<Write> gpu_from(uint32_t reg) const {
    const std::vector<Write> all = gpu.writes();
    for (size_t i = 0; i < all.size(); ++i)
      if (all[i].offset == W(reg)) return std::vector<Write>(all.begin() + static_cast<long>(i), all.end());
    return {};
  }
};

std::vector<Write> protect_writes(ArrayView<const tables::ProtectSlot> table) {
  std::vector<Write> out{{W(reg::gpu::kCpProtectCntl), 0x0b}};
  for (const tables::ProtectSlot& s : table) out.push_back({W(reg::gpu::kCpProtect + s.slot), s.value});
  return out;
}

void append(std::vector<Write>& to, const std::vector<Write>& more) { to.insert(to.end(), more.begin(), more.end()); }

// The writes from step 7 to step 30 of a GMU chip (A7xx), given its GMEM range, bicubic table and ECO bits.
std::vector<Write> a7xx_tail(const World& w, uint32_t rb_cmp_old) {
  using namespace reg::gpu;
  const ChipConfig& chip = *w.identity.chip;
  std::vector<Write> e = {
      {W(kRbbmGbifClientQosCntl), 0x02120212},
      {W(kUcheGbifGxConfig), 0x010240e0},
      {W(kRbbmPerfctrGpuBusyMasked), 0xffffffff},
      {W(kUcheTrapBase), 0xfffff000},
      {W(kUcheTrapBase + 1), 0x0001ffff},
      {W(kUcheWriteThruBase), 0xfffff000},
      {W(kUcheWriteThruBase + 1), 0x0001ffff},
  };
  if (chip.chip != Chip::A730) {
    const uint64_t min = 16u << 20, max = min + chip.gmem_bytes - 1;
    append(e, {{W(kUcheGmemRangeMin), static_cast<uint32_t>(min)},
               {W(kUcheGmemRangeMin + 1), 0},
               {W(kUcheGmemRangeMax), static_cast<uint32_t>(max)},
               {W(kUcheGmemRangeMax + 1), 0}});
  }
  append(e, {{W(kUcheCacheWays), 1u << 23}, {W(kCpAhbCntl), 1}, {W(kRbbmPerfctrCntl), 1}, {W(kCpPerfctrCpSel), 0}});
  const UbwcValues& u = w.input.ubwc;
  append(e, {{W(kRbNcModeCntl), u.rb_nc_mode_cntl},
             {W(kTpl1NcModeCntl), u.tpl1_nc_mode_cntl},
             {W(kSpNcModeCntl), u.sp_nc_mode_cntl},
             {W(kCpApertureCntlHost), 0x1000},
             {W(kGrasNcModeCntl), u.gras_nc_mode_cntl},
             {W(kCpApertureCntlHost), 0x2000},
             {W(kGrasNcModeCntl), u.gras_nc_mode_cntl},
             {W(kCpApertureCntlHost), 0},
             {W(kUcheModeCntl), u.uche_mode_cntl},
             {W(kRbbmNcModeCntl), u.rbbm_nc_mode_cntl},
             {W(kRbbmInterfaceHangIntCntl), (1u << 30) | 0xcfffff},
             {W(kUcheClientPf), 0x81}});
  if (chip.chip == Chip::X185)
    append(e, {{W(0xb608), 0}, {W(0xb609), 0x3fe05ff4}, {W(0xb60a), 0x3fa0ebee}, {W(0xb60b), 0x3f5193ed}, {W(0xb60c), 0x3f0243f0}});
  append(e, protect_writes(ArrayView<const tables::ProtectSlot>(tables::kA7xxProtect, tables::kA7xxProtectCount)));
  append(e, {{W(kUcheCmdqConfig), 0x6690e}, {W(kCpAprivCntl), 0x6f}, {W(kCpBvAprivCntl), 0x0f}, {W(kCpLpacAprivCntl), 0x0f}});
  if (chip.chip == Chip::A750)
    append(e, {{W(kRbCmpDbgEcoCntl), rb_cmp_old | (1u << 19)}, {W(kTpl1DbgEcoCntl1), 0xc0700}});
  else
    append(e, {{W(kRbCmpDbgEcoCntl), rb_cmp_old | (1u << 11)}});
  append(e, {{W(kRbbmInt0Mask), 0x33d283c2}});
  return e;
}

void test_a7xx_chips() {
  using namespace reg::gpu;
  for (const uint32_t id : {0x07030001u, 0x43020100u, 0x43050a01u, 0x43050c01u, 0x43030c00u, 0x43051401u}) {
    World w(id);
    const uint32_t rb_cmp_old = 0x00000300;   // other bits survive the read-modify-write
    w.gpu.define(W(kRbCmpDbgEcoCntl)).reset_value(rb_cmp_old);
    w.gmu.define(w.g(reg::gmu::kGmuCxGmuPowerCounterSelect0)).reset_value(0xabcd00ff);
    const HwInitReport report = run_hw_init(w.map, w.input, w.time);
    CHECK(report.ok());
    CHECK(report.protect_slots == 46);
    CHECK(report.clock_gating == adreno_gmu::ClockGatingResult::Done);
    // Steps 1-5 open the sequence, in order, with the halts read back.
    const std::vector<Write> all = w.gpu.writes();
    CHECK(all.size() > 6);
    CHECK(all[0].offset == W(kGbifHalt) && all[1].offset == W(kRbbmGbifHalt) && all[2].offset == W(kRbbmSecvidTsbCntl) &&
          all[3].offset == W(kRbbmSecvidTsbTrustedBase) && all[4].offset == W(kRbbmSecvidTsbTrustedBase + 1) &&
          all[5].offset == W(kRbbmSecvidTsbTrustedSize));
    CHECK(w.gpu.read_count(W(kGbifHalt)) == 1 && w.gpu.read_count(W(kRbbmGbifHalt)) == 1);
    // Steps 7-30: exactly these writes after clock gating, nothing between them.
    const std::vector<Write> expected = a7xx_tail(w, rb_cmp_old);
    const std::vector<Write> tail = w.gpu_from(kRbbmGbifClientQosCntl);
    CHECK(tail.size() == expected.size());
    bool same = tail.size() == expected.size();
    for (size_t i = 0; same && i < tail.size(); ++i) same = tail[i].offset == expected[i].offset && tail[i].value == expected[i].value;
    CHECK(same);
    if (!same) printf("  chip 0x%08x: tail differs\n", id);
    // Clock gating (step 6) sits between steps 5 and 7: the GMU CGC triple, then the list or the A750 global load.
    CHECK(!w.gmu.writes_to(w.g(reg::gmu::kGpuGmuAoGmuCgcModeCntl)).empty());
    if (w.identity.chip->chip == Chip::A750)
      CHECK(w.gpu.writes_to(W(kRbbmClockCntl)).empty());
    else
      // The section 7.5 lists hold RBBM_CLOCK_CNTL themselves; the final write is the target.
      CHECK(!w.gpu.writes_to(W(kRbbmClockCntl)).empty() && w.gpu.writes_to(W(kRbbmClockCntl)).back() == 0x8aa8aa82);
    // GMU-side steps 15, 21-23 in order; SELECT_0 keeps its upper bits.
    CHECK(w.gmu.wrote_in_order({{w.g(reg::gmu::kGmuCxGmuPowerCounterSelect1), 4},
                                {w.g(reg::gmu::kGpuGmuAoGpuCxBusyMask), 0xff000000},
                                {w.g(reg::gmu::kGmuCxGmuPowerCounterSelect0), 0xabcd0020},
                                {w.g(reg::gmu::kGmuCxGmuPowerCounterEnable), 1}}));
    // Step 31.
    CHECK(report.aperture_requested && report.aperture == adreno_gmu::SecureStatus::Ok);
    CHECK(w.secure.calls == std::vector<std::string>{"aperture 0"});
    CHECK(w.gpu.violations().empty() && w.gmu.violations().empty() && w.map.bad_accesses() == 0);
    // Slots 45 and 46 untouched.
    CHECK(w.gpu.writes_to(W(kCpProtect + 45)).empty() && w.gpu.writes_to(W(kCpProtect + 46)).empty());
  }
}

void test_a702() {
  using namespace reg::gpu;
  World w(0x07000200);
  const HwInitReport report = run_hw_init(w.map, w.input, w.time);
  CHECK(report.ok() && report.protect_slots == 39);
  const std::vector<Write> all = w.gpu.writes();
  // Steps 1-5, then the twelve A6xx 64-bit addressing selects in the A6xx order.
  const std::vector<Write> head = {{W(kGbifHalt), 0},
                                   {W(kRbbmGbifHalt), 0},
                                   {W(kRbbmSecvidTsbCntl), 0},
                                   {W(kRbbmSecvidTsbTrustedBase), 0},
                                   {W(kRbbmSecvidTsbTrustedBase + 1), 0},
                                   {W(kRbbmSecvidTsbTrustedSize), 0},
                                   {W(0x842), 1}, {W(0xc01), 1}, {W(0x8601), 1}, {W(0x8e05), 1}, {W(0x9e01), 1}, {W(0xbe05), 1},
                                   {W(0xa601), 1}, {W(0x9601), 1}, {W(0xe00), 1}, {W(0xae01), 1}, {W(0xb601), 1}, {W(0xf810), 1}};
  bool same = all.size() > head.size();
  for (size_t i = 0; same && i < head.size(); ++i) same = all[i].offset == head[i].offset && all[i].value == head[i].value;
  CHECK(same);
  // The A702 clock-gating target.
  CHECK(!w.gpu.writes_to(W(kRbbmClockCntl)).empty() && w.gpu.writes_to(W(kRbbmClockCntl)).back() == 0xaaaaaa82);
  std::vector<Write> e = {{W(kGbifQsbSide0), 0x71620},
                          {W(kGbifQsbSide1), 0x71620},
                          {W(kGbifQsbSide2), 0x71620},
                          {W(kGbifQsbSide3), 0x71620},
                          {W(kRbbmGbifClientQosCntl), 3},
                          {W(kRbbmPerfctrGpuBusyMasked), 0xffffffff},
                          {W(0xe05), 0xffffffc0},
                          {W(0xe06), 0x0001ffff},
                          {W(kUcheTrapBase), 0xfffff000},
                          {W(kUcheTrapBase + 1), 0x0001ffff},
                          {W(kUcheWriteThruBase), 0xfffff000},
                          {W(kUcheWriteThruBase + 1), 0x0001ffff},
                          {W(kUcheFilterCntl), 0x804},
                          {W(kUcheCacheWays), 0x4},
                          {W(0x8c2), 0x00800060},
                          {W(0x8c1), 0x40201b16},
                          {W(0x8c3), 64},
                          {W(kCpMemPoolDbgAddr), 63},
                          {W(kPcDbgEcoCntl), 0xc000},
                          {W(kCpAhbCntl), 1},
                          {W(kRbbmPerfctrCntl), 1},
                          {W(kCpPerfctrCpSel), 0},
                          {W(kRbNcModeCntl), 0x1004},
                          {W(kTpl1NcModeCntl), 0x44},
                          {W(kSpNcModeCntl), 0x1004},
                          {W(kUcheModeCntl), 0x400000},
                          {W(kRbbmNcModeCntl), 0},
                          {W(kRbbmInterfaceHangIntCntl), (1u << 30) | 0x3ffff},
                          {W(kUcheClientPf), 0x81}};
  append(e, protect_writes(ArrayView<const tables::ProtectSlot>(tables::kA702Protect, tables::kA702ProtectCount)));
  append(e, {{W(kCpChickenDbg), 1u << 24}, {W(kCpAprivCntl), 0x6e}, {W(kRbbmInt0Mask), 0x03d0e242}});
  const std::vector<Write> tail = w.gpu_from(kGbifQsbSide0);
  CHECK(tail.size() == e.size());
  same = tail.size() == e.size();
  for (size_t i = 0; same && i < tail.size(); ++i) {
    same = tail[i].offset == e[i].offset && tail[i].value == e[i].value;
    if (!same) printf("  A702 write %zu: 0x%llx = 0x%llx, wanted 0x%llx = 0x%llx\n", i, (unsigned long long)tail[i].offset,
                      (unsigned long long)tail[i].value, (unsigned long long)e[i].offset, (unsigned long long)e[i].value);
  }
  CHECK(same);
  // Not on the A702: GMEM range, UCHE_GBIF_GX_CONFIG, CMDQ, BV/LPAC APRIV, RB_CMP ECO, POWER_COUNTER_SELECT_1, the aperture register.
  CHECK(w.gpu.writes_to(W(kUcheGmemRangeMin)).empty() && w.gpu.writes_to(W(kUcheGbifGxConfig)).empty() && w.gpu.writes_to(W(kUcheCmdqConfig)).empty());
  CHECK(w.gpu.writes_to(W(kCpBvAprivCntl)).empty() && w.gpu.writes_to(W(kRbCmpDbgEcoCntl)).empty() && w.gpu.writes_to(W(kCpApertureCntlHost)).empty());
  CHECK(w.gmu.writes_to(w.g(reg::gmu::kGmuCxGmuPowerCounterSelect1)).empty());
  // Steps 21-23 still go through the wrapper window.
  CHECK(w.gmu.wrote_in_order({{w.g(reg::gmu::kGpuGmuAoGpuCxBusyMask), 0xff000000},
                              {w.g(reg::gmu::kGmuCxGmuPowerCounterSelect0), 0x20},
                              {w.g(reg::gmu::kGmuCxGmuPowerCounterEnable), 1}}));
  CHECK(w.gpu.violations().empty() && w.gmu.violations().empty());
}

void test_secure_and_input() {
  {
    World w(0x43050a01);
    w.secure.aperture = adreno_gmu::SecureStatus::Failed;
    const HwInitReport report = run_hw_init(w.map, w.input, w.time);
    CHECK(report.ok() && report.aperture_requested && report.aperture == adreno_gmu::SecureStatus::Failed);
  }
  {
    World w(0x43050a01);
    w.secure.is_present = false;
    const HwInitReport report = run_hw_init(w.map, w.input, w.time);
    CHECK(report.ok() && !report.aperture_requested && w.secure.calls.empty());
  }
  {
    World w(0x43050a01);
    w.input.secure = nullptr;
    CHECK(run_hw_init(w.map, w.input, w.time).ok());
  }
  {
    World w(0x43050a01);
    HwInitInput bad = w.input;
    bad.chip = nullptr;
    CHECK(run_hw_init(w.map, bad, w.time).status == HwInitStatus::BadInput && w.gpu.write_count() == 0);
    bad = w.input;
    bad.gmu_chip = nullptr;
    CHECK(run_hw_init(w.map, bad, w.time).status == HwInitStatus::BadInput && w.gpu.write_count() == 0);
  }
  {
    // A750 clock-gating handshake never completes: reported, init continues.
    World w(0x43051401);
    w.gpu.define(W(w.map.set().rbbm_cgc_p2s_status)).reset_value(0);
    const HwInitReport report = run_hw_init(w.map, w.input, w.time);
    CHECK(report.ok() && report.clock_gating == adreno_gmu::ClockGatingResult::Timeout);
    CHECK(w.gpu.writes_to(W(reg::gpu::kRbbmInt0Mask)) == std::vector<uint64_t>{0x33d283c2});
  }
}

void test_gmem_range() {
  uint64_t min = 0, max = 0;
  CHECK(!uche_gmem_range(*identify_chip_id(0x07030001).chip, &min, &max));
  CHECK(!uche_gmem_range(*identify_chip_id(0x07000200).chip, &min, &max));
  CHECK(uche_gmem_range(*identify_chip_id(0x43020100).chip, &min, &max) && min == 0x1000000 && max == 0x10fffff);
  CHECK(uche_gmem_range(*identify_chip_id(0x43030c00).chip, &min, &max) && min == 0x1000000 && max == 0x1000000 + 1536 * 1024 - 1);
  CHECK(uche_gmem_range(*identify_chip_id(0x43051401).chip, &min, &max) && max == 0x1000000 + 3 * 1024 * 1024 - 1);
}

}  // namespace

int main() {
  test_a7xx_chips();
  test_a702();
  test_secure_and_input();
  test_gmem_range();
  if (g_failed) {
    printf("AdrenoA7xxHwInitTest: %d failures\n", g_failed);
    return 1;
  }
  printf("AdrenoA7xxHwInitTest: all passed\n");
  return 0;
}
