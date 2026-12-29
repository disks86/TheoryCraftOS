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

// The Adreno A6xx hardware init (AdrenoA6xxHwInit; docs/Hardware/Qualcomm/AdrenoA6xx.md 7.2 steps 1-38, 7.4, 10.5, 15.4) against the shared
// register model, the AdrenoGmu firmware model (OOB votes) and the AdrenoCommandStream CP model (FakeAdrenoCsCp: consumes the ring on WPTR):
// - the exact GPU-space write sequence of whole inits for an A650 (GMU, APRIV, a650 protect table), an A630 (legacy GMU, VBIF, GMEM range,
//   CP_WHERE_AM_I), an A610 (wrapper, QSB, small pool), an A702 (no UBWC, chicken bit), an A690 (LPAC, CMDQ, QoS 0) and an A619 "holi";
// - the protect table with 32 and 48 slots, and the tables it refuses;
// - every failure: missing inputs, the OOB vote refused, a CP that does not run (SQE halted again, vote released), every zap result, the
//   idle test bit by bit, an allocation failure at every index.
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <string>
#include <vector>
#include "DmaArena.hpp"
#include "FakeAdrenoCsCp.hpp"
#include "FakeAdrenoGmuFirmware.hpp"
#include "FakeAdrenoGmuSecureWorld.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA6xx/AdrenoA6xxHwInit.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA6xx/AdrenoA6xxRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuRegisters.hpp"
#include "RegisterModel.hpp"

using namespace hardware;
using namespace hardware::adreno_a6xx;
using drivertest::DmaArena;
using drivertest::FakeAdrenoGmuFirmware;
using drivertest::RegisterModel;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint64_t kGmuOffset = 0x1a000 * 4;
constexpr uint32_t kRingBytes = 32768;
constexpr uint64_t kSqeAddress = 0x0001'0000'4000ull;
uint64_t W(uint32_t reg) { return uint64_t{reg} * 4; }

using Writes = std::vector<RegisterModel::Write>;

struct World {
  RegisterModel gpu{"gpu", 0x90000};
  RegisterModel gmu{"gmu", 0x30000};
  RegisterModel rscc{"rscc", 0x10000};
  drivertest::FakeDriverTime time;
  DmaArena arena;
  ChipInfo chip;
  adreno_gmu::PowerControl power;
  adreno_gmu::AdrenoGmuRegisterMap map;
  adreno_gmu::AdrenoGmuOob oob;
  FakeAdrenoGmuFirmware firmware;
  drivertest::FakeAdrenoGmuSecureWorld secure;
  driver::DmaBuffer ring_memory, memptrs_memory;
  adreno_cs::Ring ring;
  adreno_cs::Memptrs memptrs;
  UbwcProgram ubwc;
  bool ok = true;

  static adreno_gmu::PowerControl power_of(uint32_t id, const char* soc, bool holi) {
    StringView machine[1] = {StringView(soc)};
    const adreno_gmu::ChipInfo* info = adreno_gmu::find_chip(id, ArrayView<const StringView>(machine, 1));
    return holi ? adreno_gmu::PowerControl::Wrapper : info->power;
  }
  static FakeAdrenoGmuFirmware::Scheme scheme(adreno_gmu::PowerControl p) {
    return p == adreno_gmu::PowerControl::LegacyGmu ? FakeAdrenoGmuFirmware::Scheme::Legacy
           : p == adreno_gmu::PowerControl::Rgmu    ? FakeAdrenoGmuFirmware::Scheme::Rgmu
                                                    : FakeAdrenoGmuFirmware::Scheme::V2;
  }

  World(uint32_t id, const char* soc, bool holi = false)
      : power(power_of(id, soc, holi)), firmware(gmu, kGmuOffset, scheme(power)) {
    StringView machine[1] = {StringView(soc)};
    ok &= find_chip(id, ArrayView<const StringView>(machine, 1), &chip);
    adreno_gmu::AdrenoGmuRegisterMap::Spaces spaces{&gpu, &gmu, kGmuOffset, &rscc, nullptr, nullptr, nullptr};
    ok &= map.bind(*chip.gmu, power, spaces) == adreno_gmu::AdrenoGmuRegisterMap::Status::Ok;
    oob.bind(map, time, power);
    ok &= ring_memory.allocate(arena, kRingBytes) && memptrs_memory.allocate(arena, 4096);
    ok &= ring.attach(ring_memory.view().first(kRingBytes), 0x0001'0000'0000ull + ring_memory.bus()) &&
          memptrs.attach(memptrs_memory.view().first(adreno_cs::kMemptrsBytes), 0x0001'0000'0000ull + memptrs_memory.bus());
    const Optional<UbwcConfig> config = ubwc_for_machine(ArrayView<const StringView>(machine, 1));
    ok &= static_cast<bool>(config);
    if (config) {
      const Optional<UbwcProgram> program = ubwc_program(*config, *chip.entry);
      ok &= static_cast<bool>(program);
      if (program) ubwc = *program;
    }
    if (!ok) printf("world setup failed for %08x\n", id);
  }
  uint64_t g(uint32_t reg) const { return map.gmu_byte(reg); }
  bool shadow() const { return has_quirk(*chip.entry, kQuirkHwApriv); }
  bool gmu_part() const { return host_has_gmu(chip, power); }
};

// One init with every piece wired; `tweak` changes the inputs before the run.
struct Run {
  World& w;
  drivertest::FakeAdrenoCsCp cp;
  AdrenoA6xxIdle idle;
  adreno_cs::WptrDoorbell doorbell;
  adreno_cs::ShadowRptrReader shadow;
  adreno_cs::MmioRptrReader mmio;
  HwInitInputs in;
  bool where_am_i;

  explicit Run(World& world, bool firmware_where_am_i = true)
      : w(world), cp(world.gpu, adreno_cs::Generation::A6xx, world.ring, &world.memptrs, world.shadow()), idle(world.map, world.gmu_part()),
        doorbell(world.gpu, adreno_cs::Generation::A6xx, world.time, world.gmu_part() ? &world.gmu : nullptr,
                 world.map.gmu_byte(adreno_gmu::reg::gmu::kGmuAhbFenceStatus)),
        shadow(world.memptrs), mmio(world.gpu, reg::gpu::kCpRbRptr), where_am_i(firmware_where_am_i) {
    in.map = &w.map;
    in.chip = w.chip;
    in.power = w.power;
    in.oob = w.gmu_part() ? &w.oob : nullptr;
    in.ubwc = &w.ubwc;
    in.ring = &w.ring;
    in.memptrs = &w.memptrs;
    in.sqe_address = kSqeAddress;
    in.firmware_where_am_i = firmware_where_am_i;
    in.zap = adreno_cs::ZapResult::Loaded;
    in.secure = &w.secure;
    in.doorbell = &doorbell;
    in.rptr = rptr_policy(*w.chip.entry, firmware_where_am_i).source == adreno_cs::RptrSource::Mmio ? static_cast<adreno_cs::IRptrReader*>(&mmio)
                                                                                                       : static_cast<adreno_cs::IRptrReader*>(&shadow);
    in.idle = &idle;
    in.allocator = &w.arena;
    in.time = &w.time;
  }
  HwInitReport go() { return hw_init(in); }
};

void add(Writes& out, uint32_t reg, uint32_t value) { out.push_back({W(reg), value}); }
void add64(Writes& out, uint32_t reg, uint64_t value) {
  add(out, reg, static_cast<uint32_t>(value));
  add(out, reg + 1, static_cast<uint32_t>(value >> 32));
}

// What every chip writes, in the document's order, with the per-chip values given by the caller from AdrenoA6xx.md 7.2 / 7.3 (typed here, not
// taken from the catalog helpers the driver uses).
struct Expected {
  bool gbif = true, holi = false, qsb = false, vbif_qos = false, vbif_gate = false, gmem_range = true, lpac = false, bicubic = false;
  bool apriv = false, qos_zero = false;
  uint32_t gmem = 0, roq2 = 0, roq1 = 0, pool = 128, pool_dbg = 0, prim_fifo = 0, hang = 0, clock = 0x8aa8aa82;
  int64_t chicken = -1, cmdq = -1;
  const adreno_gmu::tables::ValueList* hwcg = nullptr;
  const tables::ProtectTable* protect = nullptr;
  uint32_t rb_cntl = 0x20c;
  bool rptr_addr = true;
  bool secure_mode = true;   // CP_SET_SECURE_MODE through the ring (a second WPTR write)
};

Writes expected_writes(const World& w, const Expected& e) {
  using namespace reg::gpu;
  Writes out;
  // 1-4.
  if (e.holi) {
    add(out, kGbifHalt, 0);
    add(out, kRbbmGpr0Cntl, 0);
  } else if (e.gbif) {
    add(out, kGbifHalt, 0);
    add(out, kRbbmGbifHalt, 0);
  }
  add(out, kRbbmSecvidTsbCntl, 0);
  add64(out, kRbbmSecvidTsbTrustedBase, 0);
  add(out, kRbbmSecvidTsbTrustedSize, 0);
  // 5.
  for (const uint32_t r : {kCpAddrModeCntl, kVscAddrModeCntl, kGrasAddrModeCntl, kRbAddrModeCntl, kPcAddrModeCntl, kHlsqAddrModeCntl,
                           kVfdAddrModeCntl, kVpcAddrModeCntl, kUcheAddrModeCntl, kSpAddrModeCntl, kTpl1AddrModeCntl, kRbbmSecvidTsbAddrModeCntl})
    add(out, r, 1);
  // 6.
  if (e.hwcg) {
    for (const adreno_gmu::tables::RegisterValue& entry : e.hwcg->entries) add(out, entry.offset, entry.value);
    add(out, kRbbmClockCntl, e.clock);
  }
  // 7-10.
  if (e.qsb)
    for (const uint32_t r : {kGbifQsbSide0, kGbifQsbSide1, kGbifQsbSide2, kGbifQsbSide3}) add(out, r, 0x00071620);
  add(out, e.vbif_qos ? kRbbmVbifClientQosCntl : kRbbmGbifClientQosCntl, 3);
  if (e.vbif_gate) add(out, kVbifGateOffWrreqEn, 9);
  add(out, kRbbmPerfctrGpuBusyMasked, 0xffffffff);
  // 11-13.
  add64(out, kUcheWriteRangeMax, 0x0001ffffffffffc0ull);
  add64(out, kUcheTrapBase, 0x0001fffffffff000ull);
  add64(out, kUcheWriteThruBase, 0x0001fffffffff000ull);
  if (e.gmem_range) {
    add64(out, kUcheGmemRangeMin, 0x100000);
    add64(out, kUcheGmemRangeMax, 0x100000 + e.gmem - 1);
  }
  add(out, kUcheFilterCntl, 0x804);
  add(out, kUcheCacheWays, 0x4);
  // 14-18.
  add(out, kCpRoqThresholds2, e.roq2);
  add(out, kCpRoqThresholds1, e.roq1);
  if (e.lpac) add(out, 0x00b34, 0x20);
  add(out, kCpMemPoolSize, e.pool);
  if (e.pool_dbg) add(out, kCpMemPoolDbgAddr, e.pool_dbg);
  add(out, kPcDbgEcoCntl, e.prim_fifo);
  add(out, kCpAhbCntl, 1);
  add(out, kRbbmPerfctrCntl, 1);
  add(out, kCpPerfctrCpSel, 0);
  // 19.
  add(out, kRbNcModeCntl, w.ubwc.rb_nc_mode_cntl);
  add(out, kTpl1NcModeCntl, w.ubwc.tpl1_nc_mode_cntl);
  add(out, kSpNcModeCntl, w.ubwc.sp_nc_mode_cntl);
  add(out, kUcheModeCntl, w.ubwc.uche_mode_cntl);
  add(out, kRbbmNcModeCntl, w.ubwc.rbbm_nc_mode_cntl);
  // 20-22.
  add(out, kRbbmInterfaceHangIntCntl, (1u << 30) | e.hang);
  add(out, kUcheClientPf, 0x81);
  if (e.bicubic) {
    const uint32_t weights[5] = {0, 0x3fe05ff4, 0x3fa0ebee, 0x3f5193ed, 0x3f0243f0};
    for (uint32_t i = 0; i < 5; ++i) add(out, 0xb608 + i, weights[i]);
  }
  // 24.
  add(out, kCpProtectCntl, 0xb);
  const tables::ProtectTable& t = *e.protect;
  for (uint32_t i = 0; i + 1 < t.rows.size(); ++i)
    if (t.rows[i].value != 0) add(out, 0x850 + i, t.rows[i].value);
  add(out, 0x850 + t.slots - 1, t.rows[t.rows.size() - 1].value);
  // 25-28.
  if (e.chicken >= 0) add(out, kCpChickenDbg, static_cast<uint32_t>(e.chicken));
  if (e.qos_zero) add(out, kRbbmGbifClientQosCntl, 0);
  if (e.cmdq >= 0) add(out, kUcheCmdqConfig, static_cast<uint32_t>(e.cmdq));
  if (e.apriv) add(out, kCpAprivCntl, 0x6e);
  add(out, kRbbmInt0Mask, 0x03d0e242);
  // 29-37 (the CP bring-up writes CP_PROTECT_CNTL once more).
  add(out, kCpProtectCntl, 0xb);
  add64(out, kCpSqeInstrBase, kSqeAddress);
  add64(out, kCpRbBase, w.ring.gpu_address());
  add(out, kCpRbCntl, e.rb_cntl);
  if (e.rptr_addr) add64(out, kCpRbRptrAddr, w.memptrs.address_of(adreno_cs::kMemptrsRptr));
  add(out, kCpSqeCntl, 1);
  return out;
}

uint64_t last_sqe_cntl(const World& w) {
  const std::vector<uint64_t> v = w.gpu.writes_to(W(reg::gpu::kCpSqeCntl));
  return v.empty() ? ~uint64_t{0} : v.back();
}

// The writes after CP_SQE_CNTL = 1: the WPTR doorbells (and nothing else).
bool tail_is_doorbells(const World& w, uint64_t from, uint32_t count) {
  const Writes all = w.gpu.writes();
  if (all.size() != from + count) return false;
  for (uint64_t i = from; i < all.size(); ++i)
    if (all[i].offset != W(reg::gpu::kCpRbWptr)) return false;
  return true;
}

bool check_init(World& w, const Expected& e, bool where_am_i = true) {
  Run run(w, where_am_i);
  const HwInitReport report = run.go();
  bool good = report.ok() && report.cp == adreno_cs::BringUpError::None;
  if (!good) printf("  init failed: %s / %s\n", hw_init_error_name(report.error), adreno_cs::bring_up_error_name(report.cp));
  const Writes want = expected_writes(w, e);
  const Writes all = w.gpu.writes();
  bool prefix = all.size() >= want.size();
  for (uint64_t i = 0; prefix && i < want.size(); ++i) {
    if (all[i].offset != want[i].offset || all[i].value != want[i].value) {
      printf("  write %llu: got %llx = %llx, wanted %llx = %llx\n", static_cast<unsigned long long>(i), static_cast<unsigned long long>(all[i].offset),
             static_cast<unsigned long long>(all[i].value), static_cast<unsigned long long>(want[i].offset),
             static_cast<unsigned long long>(want[i].value));
      prefix = false;
    }
  }
  if (!prefix && all.size() < want.size()) printf("  %zu writes, wanted at least %zu\n", all.size(), want.size());
  good &= prefix;
  good &= tail_is_doorbells(w, want.size(), e.secure_mode ? 2 : 1);
  // The CP saw CP_ME_INIT (Linux form) and, with a zap shader, CP_SET_SECURE_MODE 0; with CP_WHERE_AM_I each batch ends with one.
  std::vector<uint8_t> opcodes;
  for (const auto& p : run.cp.packets) opcodes.push_back(p.opcode);
  const bool wai = rptr_policy(*w.chip.entry, where_am_i).source == adreno_cs::RptrSource::WhereAmI;
  std::vector<uint8_t> wanted_ops = {adreno_cs::op::kCpMeInit};
  if (wai) wanted_ops.push_back(adreno_cs::op::kCpWhereAmI);
  if (e.secure_mode) {
    wanted_ops.push_back(adreno_cs::op::kCpSetSecureMode);
    if (wai) wanted_ops.push_back(adreno_cs::op::kCpWhereAmI);
  }
  good &= opcodes == wanted_ops;
  if (!run.cp.packets.empty())
    good &= run.cp.packets[0].payload == std::vector<uint32_t>({0x2f, 3, 0x20000000, 0, 0, 0, 0, 0});
  good &= w.gpu.violations().empty() && w.gmu.violations().empty();
  // The vote is released (GMU parts) and the aperture was asked for once.
  good &= w.firmware.held_requests.empty();
  good &= w.secure.calls == std::vector<std::string>({"aperture 0"});
  return good;
}

void test_a650() {
  World w(0x06050002, "qcom,sm8250");
  CHECK(w.ok);
  Expected e;
  e.hwcg = w.chip.gmu->clock_gating;
  e.gmem_range = false;
  e.roq2 = 0x02000140, e.roq1 = 0x8040362c;
  e.prim_fifo = 0x00300200;
  e.hang = 0x1fffff;
  e.bicubic = true;
  e.protect = &tables::kA650Protect;
  e.apriv = true;
  CHECK(check_init(w, e));
  // UBWC of SM8250 (7.5), the OOB vote set then cleared, the GMU-side clock gating and busy counter.
  CHECK(w.ubwc.rb_nc_mode_cntl == 0x816 && w.ubwc.sp_nc_mode_cntl == 0x26);
  CHECK(w.firmware.oob_log.size() >= 2);
  using namespace adreno_gmu::reg::gmu;
  CHECK(w.gmu.wrote_in_order({{w.g(kGpuGmuAoGmuCgcModeCntl), 0x20202}, {w.g(kGpuGmuAoGmuCgcDelayCntl), 0x10111}, {w.g(kGpuGmuAoGmuCgcHystCntl), 0x5555},
                              {w.g(kGpuGmuAoGpuCxBusyMask), 0xff000000}, {w.g(kGmuCxGmuPowerCounterSelect0), 0x20},
                              {w.g(kGmuCxGmuPowerCounterEnable), 1}}));
  // The last protect entry went to slot 47.
  CHECK(w.gpu.writes_to(W(0x850 + 47)) == std::vector<uint64_t>({tables::kA650Protect.rows[38].value}));
}

void test_a630() {
  World w(0x06030001, "qcom,sdm845");
  CHECK(w.ok);
  Expected e;
  e.gbif = false;
  e.vbif_qos = true;
  e.vbif_gate = true;
  e.gmem = 1048576;
  e.hwcg = w.chip.gmu->clock_gating;
  e.clock = 0x8aa8aa02;
  e.roq2 = 0x010000c0, e.roq1 = 0x8040362c;
  e.prim_fifo = 0x00180000;
  e.hang = 0x1fffff;
  e.protect = &tables::kA630Protect;
  e.rb_cntl = 0x0800020c;   // no APRIV: NO_UPDATE, the RPTR comes through CP_WHERE_AM_I
  CHECK(check_init(w, e));
  CHECK(w.gpu.writes_to(W(0x850 + 31)) == std::vector<uint64_t>({tables::kA630Protect.rows[31].value}));
  // Legacy GMU with BOOT_SLUMBER held: both released.
  World w2(0x06030001, "qcom,sdm845");
  Run run(w2);
  run.in.boot_slumber_held = true;
  CHECK(run.go().ok() && w2.firmware.held_requests.empty());
}

void test_a630_without_where_am_i() {
  World w(0x06030001, "qcom,sdm845");
  Expected e;
  e.gbif = false, e.vbif_qos = true, e.vbif_gate = true, e.gmem = 1048576, e.hwcg = w.chip.gmu->clock_gating, e.clock = 0x8aa8aa02;
  e.roq2 = 0x010000c0, e.roq1 = 0x8040362c, e.prim_fifo = 0x00180000, e.hang = 0x1fffff, e.protect = &tables::kA630Protect;
  e.rb_cntl = 0x0800020c;
  e.rptr_addr = false;   // no shadow: RPTR read through CP_RB_RPTR
  CHECK(check_init(w, e, false));
}

void test_a610() {
  World w(0x06010000, "qcom,sm6115");
  CHECK(w.ok);
  Expected e;
  e.qsb = true;
  e.gmem = 135168;
  e.hwcg = w.chip.gmu->clock_gating;
  e.clock = 0xaaa8aa82;
  e.roq2 = 0x00800060, e.roq1 = 0x40201b16;
  e.pool = 48, e.pool_dbg = 47;
  e.prim_fifo = 0x00080000;
  e.hang = 0x3ffff;
  e.protect = &tables::kA630Protect;
  e.rb_cntl = 0x0800020c;
  CHECK(check_init(w, e));
  CHECK(w.firmware.oob_log.empty());   // the wrapper takes no vote
  // A610 family: no SPTPRAC clock toggle around the HWCG writes.
  CHECK(w.gmu.writes_to(w.g(adreno_gmu::reg::gmu::kGpuGmuGxSptpracClockControl)).empty());
}

void test_a702() {
  World w(0x07000400, "qcom,shikra");   // an A704: the A702 entry and every A702 rule
  CHECK(w.ok);
  Expected e;
  e.qsb = true;
  e.gmem_range = false;
  e.hwcg = w.chip.gmu->clock_gating;
  e.clock = 0xaaaaaa82;
  e.roq2 = 0x00800060, e.roq1 = 0x40201b16;
  e.pool = 64, e.pool_dbg = 63;
  e.prim_fifo = 0x0000c000;
  e.hang = 0x3ffff;
  e.protect = &tables::kA650Protect;
  e.chicken = 1 << 24;
  e.apriv = true;
  CHECK(check_init(w, e));
  CHECK(w.ubwc.rb_nc_mode_cntl == 0x1004 && w.ubwc.swizzle == 0);
}

void test_a690() {
  World w(0x06090000, "qcom,sc8280xp");
  CHECK(w.ok);
  Expected e;
  e.gmem_range = false;
  e.hwcg = w.chip.gmu->clock_gating;
  e.roq2 = 0x02000140, e.roq1 = 0x8040362c;
  e.lpac = true;
  e.prim_fifo = 0x00800200;
  e.hang = 0x4fffff;
  e.bicubic = true;
  e.protect = &tables::kA690Protect;
  e.chicken = 0x28801;
  e.qos_zero = true;
  e.cmdq = 0x90;
  e.apriv = true;
  CHECK(check_init(w, e));
}

void test_a660_and_a635() {
  World w(0x06060001, "qcom,sm8350");
  Expected e;
  e.gmem_range = false, e.hwcg = w.chip.gmu->clock_gating, e.roq2 = 0x02000140, e.roq1 = 0x8040362c, e.lpac = true, e.prim_fifo = 0x00300200;
  e.hang = 0x1fffff, e.bicubic = true, e.protect = &tables::kA660Protect, e.chicken = 1, e.qos_zero = true, e.cmdq = 0x66906, e.apriv = true;
  CHECK(check_init(w, e));
  World a635(0x06030500, "qcom,sc7280");
  Expected f = e;
  f.hwcg = a635.chip.gmu->clock_gating;
  f.prim_fifo = 0x00200200;
  f.cmdq = -1;   // A635: UCHE_CMDQ_CONFIG not written
  CHECK(check_init(a635, f));
}

void test_a619_holi() {
  World w(0x06010901, "qcom,sm6375", true);   // (SM4350 has no UBWC row: Linux fails its probe)
  CHECK(w.ok && w.power == adreno_gmu::PowerControl::Wrapper);
  w.gmu.poke(w.g(adreno_gmu::reg::gmu::kGmuSptpracPwrClkStatusA6xx), 0x28);   // SPTPRAC reports on
  Expected e;
  e.holi = true;
  e.vbif_qos = true;
  e.gmem = 524288;
  e.hwcg = w.chip.gmu->clock_gating;
  e.roq2 = 0x010000c0, e.roq1 = 0x8040362c;
  e.prim_fifo = 0x00018000;
  e.hang = 0x3fffff;
  e.protect = &tables::kA630Protect;
  e.rb_cntl = 0x0800020c;
  CHECK(check_init(w, e));
  CHECK(w.firmware.oob_log.empty());
}

void test_protect_table() {
  RegisterModel gpu("gpu", 0x40000);
  CHECK(program_protect_table(gpu, tables::kA630Protect));
  Writes want;
  add(want, 0x84f, 0xb);
  for (uint32_t i = 0; i + 1 < 32; ++i)
    if (tables::kA630Protect.rows[i].value) add(want, 0x850 + i, tables::kA630Protect.rows[i].value);
  add(want, 0x850 + 31, tables::kA630Protect.rows[31].value);
  CHECK(gpu.wrote_exactly(want));
  // A zero entry is skipped; the last slot of a 48-slot table is 47.
  const tables::ProtectRow rows[3] = {{0x10, 0x10, true, 0x80000010}, {0, 0, false, 0}, {0x20, 0xffffffff, true, 0x80000020}};
  gpu.clear_log();
  CHECK(program_protect_table(gpu, tables::ProtectTable{"t", 48, ArrayView<const tables::ProtectRow>(rows, 3)}));
  CHECK(gpu.wrote_exactly({{W(0x84f), 0xb}, {W(0x850), 0x80000010}, {W(0x850 + 47), 0x80000020}}));
  // Refused, nothing written: empty, more entries than slots, more slots than the 48 registers.
  gpu.clear_log();
  CHECK(!program_protect_table(gpu, tables::ProtectTable{"t", 48, ArrayView<const tables::ProtectRow>()}));
  CHECK(!program_protect_table(gpu, tables::ProtectTable{"t", 2, ArrayView<const tables::ProtectRow>(rows, 3)}));
  CHECK(!program_protect_table(gpu, tables::ProtectTable{"t", 49, ArrayView<const tables::ProtectRow>(rows, 3)}));
  CHECK(gpu.write_count() == 0);
}

void test_bad_inputs() {
  World w(0x06050002, "qcom,sm8250");
  {
    Run run(w);
    run.in.map = nullptr;
    CHECK(run.go().error == HwInitError::BadInputs);
  }
  {
    Run run(w);
    run.in.ubwc = nullptr;
    CHECK(run.go().error == HwInitError::BadInputs);
  }
  {
    Run run(w);
    run.in.oob = nullptr;   // a GMU part without its vote channel
    CHECK(run.go().error == HwInitError::BadInputs);
  }
  {
    Run run(w);
    run.in.chip.gmu = nullptr;
    CHECK(run.go().error == HwInitError::BadInputs);
  }
  CHECK(w.gpu.write_count() == 0 && w.gmu.write_count() == 0);
  CHECK(strcmp(hw_init_error_name(HwInitError::Cp), "CP bring-up") == 0);
}

void test_oob_refused() {
  World w(0x06050002, "qcom,sm8250");
  w.firmware.oob_answers = false;
  Run run(w);
  const HwInitReport report = run.go();
  CHECK(report.error == HwInitError::Oob && report.oob == adreno_gmu::OobStatus::Timeout);
  CHECK(w.gpu.write_count() == 0 && w.secure.calls.empty());
}

void test_cp_not_running() {
  World w(0x06050002, "qcom,sm8250");
  Run run(w);
  run.cp.broken = true;   // the SQE never consumes the ring
  const HwInitReport report = run.go();
  CHECK(report.error == HwInitError::Cp && report.cp == adreno_cs::BringUpError::NotIdle);
  CHECK(w.gpu.writes_to(W(reg::gpu::kCpSqeCntl)) == std::vector<uint64_t>({1, 3}));   // halted again
  CHECK(w.firmware.held_requests.empty());                                            // the vote is released
}

void test_zap_results() {
  {
    World w(0x06050002, "qcom,sm8250");
    Run run(w);
    run.in.zap = adreno_cs::ZapResult::NoNode;   // no zap shader: RBBM_SECVID_TRUST_CNTL = 0, no CP_SET_SECURE_MODE
    CHECK(run.go().ok());
    CHECK(w.gpu.writes_to(W(reg::gpu::kRbbmSecvidTrustCntl)) == std::vector<uint64_t>({0}));
    CHECK(run.cp.packets.size() == 1);
  }
  {
    World w(0x06050002, "qcom,sm8250");
    Run run(w);
    run.in.zap = adreno_cs::ZapResult::Failed;
    const HwInitReport report = run.go();
    CHECK(report.error == HwInitError::Cp && report.cp == adreno_cs::BringUpError::ZapFailed && w.firmware.held_requests.empty());
    CHECK(last_sqe_cntl(w) == 3);
  }
  {
    World w(0x06050002, "qcom,sm8250");
    Run run(w);
    run.in.zap = adreno_cs::ZapResult::PasUnavailable;
    CHECK(run.go().cp == adreno_cs::BringUpError::ZapRetry);
  }
  {
    World w(0x06050002, "qcom,sm8250");
    w.secure.aperture = adreno_gmu::SecureStatus::Failed;   // only logged
    Run run(w);
    const HwInitReport report = run.go();
    CHECK(report.ok() && report.aperture_failed);
  }
  {
    World w(0x06050002, "qcom,sm8250");
    w.secure.is_present = false;   // no secure world: no aperture call
    Run run(w);
    CHECK(run.go().ok() && w.secure.calls.empty());
  }
  {
    World w(0x06050002, "qcom,sm8250");
    Run run(w);
    run.in.secure = nullptr;
    CHECK(run.go().ok());
  }
  CHECK(zap_result(adreno_gmu::AdrenoGmuZap::State::Loaded) == adreno_cs::ZapResult::Loaded &&
        zap_result(adreno_gmu::AdrenoGmuZap::State::None) == adreno_cs::ZapResult::NoNode &&
        zap_result(adreno_gmu::AdrenoGmuZap::State::Unknown) == adreno_cs::ZapResult::PasUnavailable &&
        zap_result(adreno_gmu::AdrenoGmuZap::State::Failed) == adreno_cs::ZapResult::Failed);
}

void test_idle() {
  using namespace reg::gpu;
  World w(0x06050002, "qcom,sm8250");
  AdrenoA6xxIdle gmu_idle(w.map, true), wrapper_idle(w.map, false);
  CHECK(gmu_idle.idle() && wrapper_idle.idle());
  // CP_AHB_BUSY_CX_MASTER alone does not count as busy; every other RBBM_STATUS bit does.
  w.gpu.poke(W(kRbbmStatus), 1);
  CHECK(gmu_idle.idle());
  for (uint32_t bit = 1; bit < 32; ++bit) {
    w.gpu.poke(W(kRbbmStatus), 1u << bit);
    CHECK(!gmu_idle.idle());
  }
  w.gpu.poke(W(kRbbmStatus), 0);
  w.gpu.poke(W(kRbbmInt0Status), kIntHangDetect);
  CHECK(!gmu_idle.idle() && !wrapper_idle.idle());
  w.gpu.poke(W(kRbbmInt0Status), ~kIntHangDetect);
  CHECK(gmu_idle.idle());
  w.gpu.poke(W(kRbbmInt0Status), 0);
  // The GMU's view: GPUBUSYIGNAHB.
  w.gmu.poke(w.g(0x23b0c), 1u << 23);
  CHECK(!gmu_idle.idle() && wrapper_idle.idle());
  w.gmu.poke(w.g(0x23b0c), ~(1u << 23));
  CHECK(gmu_idle.idle());
  // In an init: a busy GPU after CP_ME_INIT fails the bring-up (after 1 s).
  World busy(0x06050002, "qcom,sm8250");
  busy.gpu.poke(W(kRbbmStatus), 1u << 23);
  Run run(busy);
  CHECK(run.go().cp == adreno_cs::BringUpError::NotIdle);
}

void test_allocation_failures() {
  // Every allocation the init makes (the CP streams) fails once in turn: the init fails cleanly and the vote is released, or (once the index is
  // past the last allocation) succeeds.
  bool succeeded = false;
  for (uint32_t index = 0; index < 32 && !succeeded; ++index) {
    World w(0x06050002, "qcom,sm8250");
    Run run(w);
    w.arena.fail_after(index);
    const HwInitReport report = run.go();
    w.arena.clear_failures();
    CHECK(w.firmware.held_requests.empty());
    if (report.ok()) {
      succeeded = true;
      CHECK(index > 0);
    } else {
      CHECK(report.error == HwInitError::Cp &&
            (report.cp == adreno_cs::BringUpError::OutOfMemory || report.cp == adreno_cs::BringUpError::Stream));
      CHECK(last_sqe_cntl(w) == 3);
    }
  }
  CHECK(succeeded);
}

}  // namespace

// The A612 on an RGMU node (15.2 "RGMU", 7.6 item 8): the OOB vote through the RGMU (set 16, release 24), GX retention and the CP IPC
// interrupt written after the performance-counter enable; on a wrapper node (Linux) neither the vote nor the two writes.
void test_a612_rgmu() {
  {
    World w(0x06010200, "qcom,sm6150");
    CHECK(w.ok && w.power == adreno_gmu::PowerControl::Rgmu && w.gmu_part());
    Run run(w);
    const HwInitReport report = run.go();
    CHECK(report.error == HwInitError::None);
    CHECK(w.firmware.oob_log.size() >= 2 && w.firmware.oob_log.front() == 16 && w.firmware.oob_log.back() == 24);
    CHECK(w.gpu.wrote_in_order({{W(reg::gpu::kRbbmPerfctrCntl), 1}, {W(0x00050), 0x7fb}, {W(0x0003a), 0x10}, {W(reg::gpu::kRbbmInt0Mask), 0x03d0e242}}));
    CHECK(w.gpu.writes_to(W(0x00050)).size() == 1 && w.gpu.writes_to(W(0x0003a)).size() == 1);
    // The fenced doorbell went through the GMU AHB fence status (6.2) as on GMU parts.
    CHECK(w.gmu.read_count(w.g(adreno_gmu::reg::gmu::kGmuAhbFenceStatus)) > 0);
  }
  {
    World w(0x06010200, "qcom,sm6150", true);   // a wrapper node
    CHECK(w.ok && w.power == adreno_gmu::PowerControl::Wrapper && !w.gmu_part());
    Run run(w);
    CHECK(run.go().error == HwInitError::None);
    CHECK(w.firmware.oob_log.empty() && w.gpu.writes_to(W(0x00050)).empty() && w.gpu.writes_to(W(0x0003a)).empty());
  }
  {
    // The RGMU part needs the OOB object.
    World w(0x06010200, "qcom,sm6150");
    Run run(w);
    run.in.oob = nullptr;
    CHECK(run.go().error == HwInitError::BadInputs && w.gpu.write_count() == 0);
  }
}

int main() {
  test_a650();
  test_a630();
  test_a630_without_where_am_i();
  test_a610();
  test_a702();
  test_a690();
  test_a660_and_a635();
  test_a619_holi();
  test_protect_table();
  test_bad_inputs();
  test_oob_refused();
  test_cp_not_running();
  test_zap_results();
  test_idle();
  test_allocation_failures();
  test_a612_rgmu();
  if (g_failed) {
    printf("AdrenoA6xxHwInitTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AdrenoA6xxHwInitTest: all passed\n");
  return 0;
}
