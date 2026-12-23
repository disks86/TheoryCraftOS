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

// GPU hardware init parts, SQE upload, zap shader and secure mode, LLC slices, secure init, fuses, speed bins, slices and the user-space values
// of the Adreno GMU unit (AdrenoGmuGpuInit, AdrenoGmuLlc, AdrenoGmuFuses; docs/Hardware/Qualcomm/AdrenoGmu.md sections 7.5, 8.2, 8.6, 9.5,
// 15.9, 16 and 17): exact register writes per generation, every decision of the zap path, an allocation failure at each upload, every truncation
// and bit flip of the speed-bin cell.
#include <stdint.h>
#include <stdio.h>
#include <vector>
#include "FakeAdrenoGmuFirmware.hpp"
#include "FakeAdrenoGmuSecureWorld.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuFuses.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuGpuInit.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuLlc.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuPower.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuRegisters.hpp"
#include "RegisterModel.hpp"

using namespace hardware;
using namespace hardware::adreno_gmu;
using drivertest::FakeAdrenoGmuFirmware;
using drivertest::RegisterModel;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint64_t kGmuOffset = 0x1a000 * 4;
uint64_t W(uint32_t reg) { return uint64_t{reg} * 4; }

struct World {
  RegisterModel gpu{"gpu", 0x90000};
  RegisterModel gmu{"gmu", 0x30000};
  RegisterModel rscc{"rscc", 0x10000};
  RegisterModel cx{"cx_mem", 0x2000};
  drivertest::FakeDriverTime time;
  const ChipInfo& info;
  PowerControl power;
  AdrenoGmuRegisterMap map;
  AdrenoGmuOob oob;
  FakeAdrenoGmuFirmware firmware;

  World(uint32_t id, PowerControl p, bool with_cx = true)
      : info(*find_chip(id, {})), power(p),
        firmware(gmu, kGmuOffset, p == PowerControl::LegacyGmu ? FakeAdrenoGmuFirmware::Scheme::Legacy
                                  : p == PowerControl::Rgmu    ? FakeAdrenoGmuFirmware::Scheme::Rgmu
                                                               : FakeAdrenoGmuFirmware::Scheme::V2) {
    AdrenoGmuRegisterMap::Spaces spaces{&gpu, &gmu, kGmuOffset, &rscc, nullptr, nullptr, with_cx ? &cx : nullptr};
    if (map.bind(info, power, spaces) != AdrenoGmuRegisterMap::Status::Ok) printf("bind failed\n");
    oob.bind(map, time, power);
  }
  explicit World(uint32_t id, bool with_cx = true) : World(id, find_chip(id, {})->power, with_cx) {}
  uint64_t g(uint32_t r) const { return map.gmu_byte(r); }
};

void test_begin_gpu_init() {
  using namespace reg::gpu;
  {
    World w(0x43050a01);   // A740: OOB GPU, GBIF halts, secvid
    const GpuInitBeginReport report = begin_gpu_init(w.map, w.info, w.power, &w.oob, w.time);
    CHECK(report.ok() && !report.sptprac_enabled);
    CHECK(w.firmware.held_requests.count(30) == 1);
    CHECK(w.gpu.wrote_exactly({{W(kGbifHalt), 0}, {W(w.map.set().rbbm_gbif_halt), 0}, {W(kRbbmSecvidTsbCntl), 0},
                               {W(kRbbmSecvidTsbTrustedBase), 0}, {W(kRbbmSecvidTsbTrustedBase + 1), 0}, {W(kRbbmSecvidTsbTrustedSize), 0}}));
    // Each halt write is read back before the next write.
    CHECK(w.gpu.read_count(W(kGbifHalt)) == 1 && w.gpu.read_count(W(w.map.set().rbbm_gbif_halt)) == 1);
  }
  {
    World w(0x06030001);   // A630: no GBIF
    CHECK(begin_gpu_init(w.map, w.info, w.power, &w.oob, w.time).ok());
    CHECK(w.gpu.wrote_exactly({{W(kRbbmSecvidTsbCntl), 0}, {W(kRbbmSecvidTsbTrustedBase), 0}, {W(kRbbmSecvidTsbTrustedBase + 1), 0},
                               {W(kRbbmSecvidTsbTrustedSize), 0}}));
    CHECK(w.firmware.held_requests.count(16) == 1);   // legacy GPU request bit
  }
  {
    World w(0x06010900, PowerControl::Wrapper);   // A619 "holi": GBIF_HALT and GPR0, no OOB, SPTPRAC on after TSB_CNTL
    w.gmu.poke(w.g(reg::gmu::kGmuSptpracPwrClkStatusA6xx), 0x28);
    const GpuInitBeginReport report = begin_gpu_init(w.map, w.info, w.power, nullptr, w.time);
    CHECK(report.ok() && report.sptprac_enabled && !report.sptprac_failed);
    CHECK(w.gpu.wrote_exactly({{W(kGbifHalt), 0}, {W(kRbbmGpr0Cntl), 0}, {W(kRbbmSecvidTsbCntl), 0}, {W(kRbbmSecvidTsbTrustedBase), 0},
                               {W(kRbbmSecvidTsbTrustedBase + 1), 0}, {W(kRbbmSecvidTsbTrustedSize), 0}}));
    CHECK(w.gmu.writes_to(w.g(reg::gmu::kGmuGxSptpracPowerControl)) == std::vector<uint64_t>({kSptpracPowerOn}));
    CHECK(w.firmware.oob_log.empty());
  }
  {
    World w(0x06010900, PowerControl::Wrapper);   // SPTPRAC never reports on: logged, init goes on
    CHECK(begin_gpu_init(w.map, w.info, w.power, nullptr, w.time).sptprac_failed);
  }
  {
    World w(0x43050a01);   // the OOB is not acknowledged: nothing else is touched
    w.firmware.oob_answers = false;
    const GpuInitBeginReport report = begin_gpu_init(w.map, w.info, w.power, &w.oob, w.time);
    CHECK(!report.ok() && report.oob == OobStatus::Timeout && w.gpu.write_count() == 0);
    CHECK(begin_gpu_init(w.map, w.info, w.power, nullptr, w.time).oob == OobStatus::NotAvailable);
  }
}

void test_busy_counter() {
  using namespace reg::gmu;
  {
    World w(0x06050002);   // A6xx: select 0 only
    w.gmu.poke(w.g(kGmuCxGmuPowerCounterSelect0), 0xab00);
    setup_busy_counter(w.map, w.info);
    CHECK(w.gmu.wrote_exactly({{w.g(kGpuGmuAoGpuCxBusyMask), 0xff000000}, {w.g(kGmuCxGmuPowerCounterSelect0), 0xab20},
                               {w.g(kGmuCxGmuPowerCounterEnable), 1}}));
  }
  {
    World w(0x43050a01);   // A7xx: countable 4 on select 1
    setup_busy_counter(w.map, w.info);
    CHECK(w.gmu.wrote_exactly({{w.g(kGpuGmuAoGpuCxBusyMask), 0xff000000}, {w.g(kGmuCxGmuPowerCounterSelect0), 0x20},
                               {w.g(kGmuCxGmuPowerCounterSelect1), 0x4}, {w.g(kGmuCxGmuPowerCounterEnable), 1}}));
  }
  {
    World w(0x44050001);   // A8xx: SELECT_XOCLK_0/1 and the A8xx enable
    setup_busy_counter(w.map, w.info);
    CHECK(w.gmu.wrote_exactly({{w.g(kGpuGmuAoGpuCxBusyMask), 0xff000000}, {w.g(kGmuCxGmuPowerCounterSelectXoclk0), 0x20},
                               {w.g(kGmuCxGmuPowerCounterSelectXoclk1), 0x4}, {w.g(kGmuCxGmuPowerCounterEnableA8xx), 1}}));
  }
}

std::vector<uint8_t> sqe_file(uint32_t version_word, uint32_t patch_word, uint32_t extra_words = 4) {
  std::vector<uint8_t> out;
  const auto put = [&](uint32_t v) { for (int i = 0; i < 4; ++i) out.push_back(static_cast<uint8_t>(v >> (8 * i))); };
  put(0xdeadbeef);
  put(version_word);
  put(0x01000040);
  put(patch_word);
  for (uint32_t i = 0; i < extra_words; ++i) put(0x10000000 + i);
  return out;
}
ConstByteView view(const std::vector<uint8_t>& v) { return ConstByteView(v.data(), v.size()); }

void test_sqe() {
  using namespace reg::gpu;
  drivertest::FakeAdrenoGmuGpuMemory memory;
  {
    World w(0x43050a01);
    AdrenoGmuSqe sqe;
    CHECK(sqe.start(w.map, 1) == AdrenoGmuSqe::Status::NotLoaded && w.gpu.write_count() == 0);
    const std::vector<uint8_t> file = sqe_file(0x01740123, 0);
    CHECK(sqe.load(memory, w.info, view(file), {}) == AdrenoGmuSqe::Status::Ok && sqe.loaded() && !sqe.has_aqe() && sqe.supports_where_am_i());
    // The buffer holds the file from byte 4, exactly.
    const std::vector<uint8_t>& buffer = memory.buffers.at(sqe.sqe_address());
    CHECK(buffer == std::vector<uint8_t>(file.begin() + 4, file.end()));
    CHECK(sqe.start(w.map, 1) == AdrenoGmuSqe::Status::Ok);
    CHECK(w.gpu.wrote_exactly({{W(kCpSqeInstrBaseA6xxA7xx), sqe.sqe_address() & 0xffffffff}, {W(kCpSqeInstrBaseA6xxA7xx + 1), sqe.sqe_address() >> 32},
                               {W(kCpSqeCntlA6xxA7xx), 1}}));
    AdrenoGmuSqe::halt(w.map);
    CHECK(w.gpu.writes_to(W(kCpSqeCntlA6xxA7xx)) == std::vector<uint64_t>({1, 3}));
    sqe.release(memory);
    CHECK(memory.buffers.empty() && !sqe.loaded());
  }
  {
    // A8xx with an AQE: both uploaded; the AQE base only with more than one ring.
    World w(0x44050001);
    AdrenoGmuSqe sqe;
    const std::vector<uint8_t> file = sqe_file(0x01500001, 0), aqe = sqe_file(0x01600002, 0, 8);
    CHECK(sqe.load(memory, w.info, view(file), view(aqe)) == AdrenoGmuSqe::Status::Ok && sqe.has_aqe());
    CHECK(memory.buffers.at(sqe.aqe_address()) == std::vector<uint8_t>(aqe.begin() + 4, aqe.end()));
    CHECK(sqe.start(w.map, 1) == AdrenoGmuSqe::Status::Ok && w.gpu.writes_to(W(kCpAqeInstrBase0A8xx)).empty() && !sqe.aqe_in_use(1));
    CHECK(sqe.start(w.map, 4) == AdrenoGmuSqe::Status::Ok && sqe.aqe_in_use(4));
    CHECK(w.gpu.writes_to(W(kCpAqeInstrBase0A8xx)) == std::vector<uint64_t>({sqe.aqe_address() & 0xffffffff}));
    CHECK(w.gpu.writes_to(W(kCpSqeCntlA8xx)) == std::vector<uint64_t>({1, 1}));
    // An allocation failure at each upload leaves nothing allocated.
    for (uint32_t fail = 0; fail < 2; ++fail) {
      sqe.release(memory);
      memory.allocations = 0;
      memory.fail_at = fail;
      CHECK(sqe.load(memory, w.info, view(file), view(aqe)) == AdrenoGmuSqe::Status::NoMemory && memory.buffers.empty() && !sqe.loaded());
    }
    memory.fail_at = ~0u;
    // A bad AQE image is refused before anything is allocated.
    const std::vector<uint8_t> short_aqe(8, 0);
    memory.allocations = 0;
    CHECK(sqe.load(memory, w.info, view(file), view(short_aqe)) == AdrenoGmuSqe::Status::BadImage && memory.allocations == 0);
  }
  {
    // The A630 image checks: too old is refused, a patched image passes and supports CP_WHERE_AM_I.
    World w(0x06030001);
    AdrenoGmuSqe sqe;
    const std::vector<uint8_t> old_file = sqe_file(0x016ee18f, 0), patched = sqe_file(0x016ee15a, 0x1), truncated(12, 0);
    CHECK(sqe.load(memory, w.info, view(old_file), {}) == AdrenoGmuSqe::Status::TooOld && !sqe.loaded());
    CHECK(sqe.load(memory, w.info, view(truncated), {}) == AdrenoGmuSqe::Status::BadImage);
    CHECK(sqe.load(memory, w.info, view(patched), {}) == AdrenoGmuSqe::Status::Ok && sqe.supports_where_am_i());
    sqe.release(memory);
  }
}

void test_zap() {
  using namespace reg::gpu;
  drivertest::FakeAdrenoGmuSecureWorld secure;
  World w(0x43050a01);
  {
    AdrenoGmuZap zap;   // no child: the host writes the trust register
    CHECK(zap.prepare(&secure, w.info, {}) == AdrenoGmuZap::Result::Ready && zap.state() == AdrenoGmuZap::State::None);
    CHECK(secure.calls.empty());
    CHECK(zap.secure_mode(w.map, &secure) == AdrenoGmuZap::Action::Done);
    CHECK(w.gpu.writes_to(W(kRbbmSecvidTrustCntl)) == std::vector<uint64_t>({0}));
    CHECK(secure.calls == std::vector<std::string>({"aperture 0"}));
  }
  ZapNode node{true, true, {}};
  {
    secure.calls.clear();
    AdrenoGmuZap zap;   // the catalog name through the loader; then the secure-mode packet, never the trust register
    CHECK(zap.prepare(&secure, w.info, node) == AdrenoGmuZap::Result::Ready && zap.state() == AdrenoGmuZap::State::Loaded);
    CHECK(secure.calls == std::vector<std::string>({"pas_ready", std::string("load 13 ") + w.info.zap_firmware + " loader"}));
    w.gpu.clear_log();
    CHECK(zap.secure_mode(w.map, &secure) == AdrenoGmuZap::Action::EmitSecureMode && w.gpu.write_count() == 0);
    // Loaded once per boot: a second prepare does not load again.
    CHECK(zap.prepare(&secure, w.info, node) == AdrenoGmuZap::Result::Ready && secure.calls.size() == 3);
    secure.aperture = SecureStatus::Failed;
    CHECK(zap.secure_mode(w.map, &secure) == AdrenoGmuZap::Action::EmitSecureMode && zap.aperture_failures() == 1);
    secure.aperture = SecureStatus::Ok;
    CpPayload payload;
    build_cp_set_secure_mode(&payload);
    CHECK(payload.count == 1 && payload.word[0] == 0);
  }
  {
    secure.calls.clear();
    AdrenoGmuZap zap;   // the child's firmware-name, requested directly
    ZapNode named{true, true, "qcom/sm8550/a740_zap.mbn"};
    CHECK(zap.prepare(&secure, w.info, named) == AdrenoGmuZap::Result::Ready);
    CHECK(secure.calls.back() == "load 13 qcom/sm8550/a740_zap.mbn direct");
  }
  {
    AdrenoGmuZap zap;   // PAS not up: defer, then succeed later
    secure.pas = SecureStatus::NotReady;
    CHECK(zap.prepare(&secure, w.info, node) == AdrenoGmuZap::Result::Defer && zap.state() == AdrenoGmuZap::State::Unknown);
    CHECK(zap.secure_mode(w.map, &secure) == AdrenoGmuZap::Action::Abort);
    secure.pas = SecureStatus::Ok;
    CHECK(zap.prepare(&secure, w.info, node) == AdrenoGmuZap::Result::Ready && zap.state() == AdrenoGmuZap::State::Loaded);
  }
  {
    AdrenoGmuZap zap;   // no memory region: no zap at once, without asking to load
    secure.calls.clear();
    CHECK(zap.prepare(&secure, w.info, {true, false, {}}) == AdrenoGmuZap::Result::Ready && zap.state() == AdrenoGmuZap::State::None);
    CHECK(secure.calls == std::vector<std::string>({"pas_ready"}));
  }
  {
    AdrenoGmuZap zap;   // the secure world says "not supported": no zap
    secure.load = SecureStatus::NotSupported;
    CHECK(zap.prepare(&secure, w.info, node) == AdrenoGmuZap::Result::Ready && zap.state() == AdrenoGmuZap::State::None);
    secure.load = SecureStatus::Failed;   // any other error is fatal, and stays so
    AdrenoGmuZap fatal;
    CHECK(fatal.prepare(&secure, w.info, node) == AdrenoGmuZap::Result::Fatal && fatal.state() == AdrenoGmuZap::State::Failed);
    CHECK(fatal.prepare(&secure, w.info, node) == AdrenoGmuZap::Result::Fatal);
    CHECK(fatal.secure_mode(w.map, &secure) == AdrenoGmuZap::Action::Abort);
    secure.load = SecureStatus::Ok;
  }
  {
    // No name anywhere is an error; no secure world means no zap.
    ChipInfo nameless = w.info;
    nameless.zap_firmware = nullptr;
    AdrenoGmuZap zap;
    secure.calls.clear();
    CHECK(zap.prepare(&secure, nameless, node) == AdrenoGmuZap::Result::Fatal && zap.last_status() == SecureStatus::NoImage);
    CHECK(secure.calls == std::vector<std::string>({"pas_ready"}));
    AdrenoGmuZap none;
    CHECK(none.prepare(nullptr, w.info, node) == AdrenoGmuZap::Result::Ready && none.state() == AdrenoGmuZap::State::None);
    secure.is_present = false;
    AdrenoGmuZap absent;
    CHECK(absent.prepare(&secure, w.info, node) == AdrenoGmuZap::Result::Ready && absent.state() == AdrenoGmuZap::State::None);
    secure.is_present = true;
  }
}

void test_end_gpu_init() {
  {
    World w(0x43050a01);
    CHECK(w.oob.set(OobRequest::Gpu) == OobStatus::Ok);
    GpuInitEndInput input;
    input.system_profiling = true;
    CHECK(end_gpu_init(w.power, w.oob, input).ok());
    CHECK(w.firmware.held_requests == std::set<uint32_t>({28}) && w.oob.perf_counter_holders() == 1);
    CHECK(end_gpu_init(w.power, w.oob, input).ok() && w.oob.perf_counter_holders() == 1);   // already held: not taken twice
  }
  {
    World w(0x06030001);   // legacy: BOOT_SLUMBER cleared too
    CHECK(w.oob.set(OobRequest::Gpu) == OobStatus::Ok && w.oob.set(OobRequest::BootSlumber) == OobStatus::Ok);
    GpuInitEndInput input;
    input.boot_slumber_held = true;
    CHECK(end_gpu_init(w.power, w.oob, input).ok() && w.firmware.held_requests.empty());
  }
  {
    World w(0x07000200, PowerControl::Wrapper);
    CHECK(end_gpu_init(w.power, w.oob, {}).ok() && w.firmware.oob_log.empty());
  }
}

void test_llc() {
  using namespace reg::gpu;
  drivertest::FakeAdrenoGmuLlcc llcc;
  using Slice = LlcSlice;
  {
    World w(0x06040001);   // A640 without an MMU-500: CX_MISC
    llcc.scids = {{Slice::Gpu, 1}, {Slice::GpuHtw, 2}};
    w.cx.poke(W(reg::cx_misc::kSystemCacheCntl0), 0xf0);
    AdrenoGmuLlc llc;
    llc.bind(&llcc, w.info, w.power, false);
    const LlcScids scids = llc.activate(w.map);
    CHECK(scids.gpu == 1 && scids.htw == 2 && scids.gpu_mv == -1);
    CHECK(w.cx.wrote_exactly({{W(reg::cx_misc::kSystemCacheCntl1), 0x04108421}, {W(reg::cx_misc::kSystemCacheCntl0), 0xf3}}));
    llc.deactivate();
    CHECK(llcc.none_active());
    // Only the HTW slice: just its field. Neither: nothing.
    llcc.scids = {{Slice::GpuHtw, 3}};
    w.cx.clear_log();
    (void)llc.activate(w.map);
    CHECK(w.cx.writes_to(W(reg::cx_misc::kSystemCacheCntl1)) == std::vector<uint64_t>({3u << 25}));
    llc.deactivate();
    llcc.scids.clear();
    w.cx.clear_log();
    (void)llc.activate(w.map);
    CHECK(w.cx.write_count() == 0);
  }
  {
    World w(0x06060001);   // A660 with an MMU-500: GBIF read-modify-write, CNTL0 SCID and GFO, the HTW only activated
    llcc.scids = {{Slice::Gpu, 5}, {Slice::GpuHtw, 6}};
    w.gpu.poke(W(kGbifScacheCntl1), 0xfe000000);
    w.gpu.poke(W(kGbifScacheCntl0), 0x80000001);
    AdrenoGmuLlc llc;
    llc.bind(&llcc, w.info, w.power, true);
    (void)llc.activate(w.map);
    CHECK(w.gpu.wrote_exactly({{W(kGbifScacheCntl1), 0xfe000000 | 0x005294a5}, {W(kGbifScacheCntl0), 0x80000001 | (5u << 10) | (1u << 8)}}));
    CHECK(w.cx.write_count() == 0 && llcc.active[Slice::GpuHtw] == 1);
    llc.deactivate();
    // KGSL's GPU MV slice replaces bits 19:15.
    llcc.scids[Slice::GpuMv] = 9;
    w.gpu.clear_log();
    (void)llc.activate(w.map);
    CHECK(w.gpu.writes_to(W(kGbifScacheCntl1)) == std::vector<uint64_t>({0xfe000000 | ((0x005294a5 & ~(0x1fu << 15)) | (9u << 15))}));
    llc.deactivate();
    CHECK(llcc.none_active());
    llcc.scids.erase(Slice::GpuMv);
  }
  {
    World w(0x06040001);   // A640 with an MMU-500: no A660 CNTL0 update
    AdrenoGmuLlc llc;
    llc.bind(&llcc, w.info, w.power, true);
    (void)llc.activate(w.map);
    CHECK(w.gpu.writes_to(W(kGbifScacheCntl0)).empty() && w.gpu.writes_to(W(kGbifScacheCntl1)).size() == 1);
    llc.deactivate();
  }
  {
    World w(0x43050a01);   // A7xx: six 5-bit fields
    AdrenoGmuLlc llc;
    llc.bind(&llcc, w.info, w.power, true);
    (void)llc.activate(w.map);
    CHECK(w.gpu.wrote_exactly({{W(kGbifScacheCntl1), 0x0a5294a5}, {W(kGbifScacheCntl0), (5u << 10) | (1u << 8)}}));
    CHECK(llc_gbif_scache_cntl1(Generation::A7xx, {5, -1, -1}) == 0x0a5294a5 && llc_gbif_scache_cntl1(Generation::A7xx, {}) == 0);
    llc.deactivate();
  }
  {
    World w(0x44050001);   // A8xx: 6-bit fields, three in CNTL0
    llcc.scids = {{Slice::Gpu, 0x21}};
    AdrenoGmuLlc llc;
    llc.bind(&llcc, w.info, w.power, false);
    (void)llc.activate(w.map);
    const uint32_t f = 0x21;
    CHECK(w.gpu.wrote_exactly({{W(kGbifScacheCntl1), f | f << 6 | f << 12 | f << 18 | f << 24},
                               {W(kGbifScacheCntl0), (f << 10) | (f << 16) | (f << 22) | (1u << 8)}}));
    llc.deactivate();
  }
  {
    World w(0x07000200, PowerControl::Wrapper);   // wrapper chips: nothing activated
    AdrenoGmuLlc llc;
    llc.bind(&llcc, w.info, w.power, true);
    const LlcScids scids = llc.activate(w.map);
    CHECK(scids.gpu == -1 && llcc.none_active() && w.gpu.write_count() == 0);
  }
}

void test_secure_init() {
  using namespace reg::cx_misc;
  drivertest::FakeAdrenoGmuSecureWorld secure;
  {
    World w(0x43051401);   // A750: ALWAYS | TSENSE (no CLX table), then the fuse
    w.cx.poke(W(kCxMiscSwFuseValue), 0x4);
    const SecureInitReport report = secure_init(w.map, w.info, &secure);
    CHECK(report.ok() && report.called && report.ray_tracing && report.fuse_value == 4);
    CHECK(secure.calls == std::vector<std::string>({w.info.clx ? "init 0xd" : "init 0x9"}));
    w.cx.poke(W(kCxMiscSwFuseValue), 0x3);
    CHECK(!secure_init(w.map, w.info, &secure).ray_tracing);
    secure.init_registers = SecureStatus::Failed;
    const SecureInitReport failed = secure_init(w.map, w.info, &secure);
    CHECK(!failed.ok() && failed.result == SecureInitReport::Result::CallFailed && failed.call == SecureStatus::Failed);
    secure.init_registers = SecureStatus::Ok;
    // No secure world: the host writes the fuse and assumes ray tracing.
    secure.is_present = false;
    const SecureInitReport host = secure_init(w.map, w.info, &secure);
    CHECK(host.ok() && host.wrote_fuse && host.ray_tracing && w.cx.writes_to(W(kCxMiscSwFuseValue)) == std::vector<uint64_t>({7}));
    secure.is_present = true;
    World nocx(0x43051401, false);
    CHECK(secure_init(nocx.map, nocx.info, &secure).result == SecureInitReport::Result::NoCxMisc);
  }
  {
    World w(0x44050001);   // A830 has a CLX table: CLX_EN requested
    secure.calls.clear();
    CHECK(secure_init(w.map, w.info, &secure).ok());
    CHECK(gpu_init_request(w.info) == (w.info.clx ? 0xdu : 0x9u) && secure.calls.size() == 1);
  }
  {
    World a740(0x43050a01), a650(0x06050002);   // no call; A740 always has ray tracing
    secure.calls.clear();
    const SecureInitReport r740 = secure_init(a740.map, a740.info, &secure), r650 = secure_init(a650.map, a650.info, &secure);
    CHECK(r740.ok() && r740.ray_tracing && !r740.called && r650.ok() && !r650.ray_tracing && secure.calls.empty());
  }
}

void test_speed_bin() {
  const SpeedBinEntry list[] = {{0, 0}, {0x93, 1}, {0x8e, 2}};
  World w(0x43050a01);
  SpeedBin bin;
  CHECK(read_speed_bin(w.map, w.info, nullptr, list, &bin) == SpeedBinStatus::Ok && bin.source == SpeedBin::Source::None);
  CHECK(bin.supported_hw == 1 && bin.reported == 0xffff);
  const uint8_t cell2[] = {0x8e, 0x00};
  ConstByteView cell(cell2, 2);
  CHECK(read_speed_bin(w.map, w.info, &cell, list, &bin) == SpeedBinStatus::Ok);
  CHECK(bin.source == SpeedBin::Source::Nvmem && bin.fuse == 0x8e && bin.known && bin.speed_bin == 2 && bin.supported_hw == 4 && bin.reported == 0x8e);
  // An unknown value gets bin 0; 0 is reported as 0xffff.
  const uint8_t unknown[] = {0x55};
  cell = ConstByteView(unknown, 1);
  CHECK(read_speed_bin(w.map, w.info, &cell, list, &bin) == SpeedBinStatus::Ok && !bin.known && bin.supported_hw == 1 && bin.reported == 0x55);
  const uint8_t zero[] = {0, 0, 0, 0};
  cell = ConstByteView(zero, 4);
  CHECK(read_speed_bin(w.map, w.info, &cell, list, &bin) == SpeedBinStatus::Ok && bin.known && bin.supported_hw == 1 && bin.reported == 0xffff);
  // Every length: 1-4 bytes read little-endian, 0 and 5+ refused; every bit flip of a 4-byte cell is read as that value.
  const uint8_t big[] = {0x01, 0x02, 0x03, 0x04, 0x05};
  for (uint32_t length = 0; length <= 5; ++length) {
    cell = ConstByteView(big, length);
    const SpeedBinStatus status = read_speed_bin(w.map, w.info, &cell, list, &bin);
    if (length == 0 || length > 4) {
      CHECK(status == SpeedBinStatus::BadCell);
    } else {
      uint32_t expected = 0;
      for (uint32_t i = 0; i < length; ++i) expected |= uint32_t{big[i]} << (8 * i);
      CHECK(status == SpeedBinStatus::Ok && bin.fuse == expected && bin.reported == static_cast<uint16_t>(expected));
    }
  }
  for (uint32_t bit = 0; bit < 32; ++bit) {
    uint8_t flipped[4] = {0x93, 0, 0, 0};
    flipped[bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
    cell = ConstByteView(flipped, 4);
    CHECK(read_speed_bin(w.map, w.info, &cell, list, &bin) == SpeedBinStatus::Ok && bin.fuse == (0x93u ^ (1u << bit)));
    CHECK(bin.known == (bin.fuse == 0x8e || bin.fuse == 0x93 || bin.fuse == 0));
  }
  // X285 family: the soft fuse when there is no cell.
  World x285(0x44070001);
  CHECK((x285.info.flags & kFlagSoftFuse) != 0);
  {
    x285.cx.poke(W(reg::cx_misc::kCxMiscSwFuseFreqLimitStatus), 0x01000293);
    CHECK(read_speed_bin(x285.map, x285.info, nullptr, list, &bin) == SpeedBinStatus::Ok && bin.source == SpeedBin::Source::SoftFuse);
    CHECK(bin.fuse == 0x93 && bin.speed_bin == 1 && bin.supported_hw == 2);
  }
}

void test_slices_and_parameters() {
  {
    World a830(0x44050001);   // 8XX_GEN1? read the catalog's family
    a830.cx.poke(W(reg::cx_misc::kCxMiscSliceEnableFinal), 0x5);
    const uint32_t mask = read_slice_mask(a830.map, a830.info);
    const uint32_t all = (1u << a830.info.max_slices) - 1;
    CHECK(mask == (a830.info.family == Family::A8xxGen1 ? all : (all & 0x5)));
    CHECK(chip_id_with_slices(a830.info, 0x44050001, 0x7) == 0x44050031);
    CHECK(chip_id_with_slices(a830.info, 0x44050001, 0x5) == 0x44050021);
  }
  {
    World a840(0x44050a01);
    a840.cx.poke(W(reg::cx_misc::kCxMiscSliceEnableFinal), 0x3);
    if (a840.info.family != Family::A8xxGen1 && a840.info.max_slices) CHECK(read_slice_mask(a840.map, a840.info) == (((1u << a840.info.max_slices) - 1) & 3));
    World nocx(0x44050a01, false);
    CHECK(read_slice_mask(nocx.map, nocx.info) == (1u << nocx.info.max_slices) - 1);
    World a740(0x43050a01);
    CHECK(read_slice_mask(a740.map, a740.info) == 0 && chip_id_with_slices(a740.info, 0x43050a01, 7) == 0x43050a01);
  }
  CHECK(msm_chip_id(0x43050a01, false, 0x8e) == 0x0000008e43050a01ull);
  CHECK(msm_chip_id(0x06030001, true, 0x8e) == 0x06030001ull);
  CHECK(msm_chip_id(0x43050a01, false, 0xffff) == 0x0000ffff43050a01ull);

  SystemProfiling sysprof;
  int oob = 0, awake = 0;
  CHECK(sysprof.change(0, 1, &oob, &awake) && oob == 1 && awake == 0);
  CHECK(sysprof.change(0, 2, &oob, &awake) && oob == 0 && awake == 1);
  CHECK(sysprof.change(2, 1, &oob, &awake) && oob == 0 && awake == -1);
  CHECK(sysprof.change(1, 0, &oob, &awake) && oob == 0 && awake == 0 && sysprof.active());
  CHECK(sysprof.change(1, 0, &oob, &awake) && oob == -1 && !sysprof.active());
  CHECK(!sysprof.change(0, 3, &oob, &awake) && oob == 0);
  CHECK(sysprof.change(1, 0, &oob, &awake) && oob == 0);   // an unbalanced release does not wrap
}

}  // namespace

int main() {
  test_begin_gpu_init();
  test_busy_counter();
  test_sqe();
  test_zap();
  test_end_gpu_init();
  test_llc();
  test_secure_init();
  test_speed_bin();
  test_slices_and_parameters();
  if (g_failed) {
    printf("AdrenoGmuGpuInitTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AdrenoGmuGpuInitTest: all passed\n");
  return 0;
}
