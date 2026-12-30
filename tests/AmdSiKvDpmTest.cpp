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

// Host test of the Kaveri / Kabini / Mullins DPM (docs/Hardware/AMD/SouthernSeaIslands.Dpm.md sections 3 and 6, the SMU7_Fusion layouts of
// SouthernSeaIslands.Smc.md section 4) against an SMU model written from the document: SMU RAM is FakeAmdSiGpu's SMC store with the
// SMU7_Firmware_Header at 0x20000; the mailbox records each message with its argument, answers 1 (or 0xFF at a chosen message) and answers
// SCLKDPM_GetEnabledMask through SMC_SYSCON_MSG_ARG_0.
//   - the conversions (VID to mV, both DFS bypass tables at and beside each window edge, the deep-sleep divider against the document's loop);
//   - IntegratedSystemInfo revision 8 (defaults, the limit check, the increasing-clock mapping, the compacted VID mapping with holes, a bad
//     2-bit index, the revision check), the options per chip;
//   - the PowerPlay tables from a built PPLib image (VDDC on SCLK, UVD, VCE with a state, SAMU, ACP; voltages patched to mV), missing tables,
//     and every truncation of the image;
//   - enable on each chip: every byte of the eight graphics levels and the multimedia tables in SMU RAM, the count, the boot level, the
//     single-byte fields, the registers, the message order; the mapping-table path; every failure (no header, a table past the RAM, no
//     divider at each call, the SMU refusing each message in turn, no levels, a discrete chip);
//   - late enable (thermal range and interrupt, the gating order and its messages, the engine hooks), disable;
//   - state changes on Kabini, Mullins and Kaveri: the message sequences, the valid range, DFS bypass, deep sleep, NB settings, watermarks,
//     NB_DPM_CONFIG_1, the VCE start and stop, the ACP boot level, BAPM by power source, LowSclkInterruptT; the state adjustment rules
//     (floor, stable P-state, VCE engine clock, high-voltage limit, NB indices) and the valid-range rule against the document's statement
//     over random states;
//   - forcing levels on both families and an empty enabled mask;
//   - the thermal range clamps and its refusal;
//   - four threads changing states and forcing levels at once (every call answered, the log consistent).
#include <stdio.h>
#include <string.h>
#include <mutex>
#include <random>
#include <thread>
#include <utility>
#include <vector>
#include "FakeAmdAtomImage.hpp"
#include "FakeAmdSiGpu.hpp"
#include "FakeAmdSiKvTables.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomMasterTables.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiKvDpm.hpp"

using namespace hardware;
using namespace hardware::amd_si;
using amdsitest::FakeAmdSiGpu;
using amdsitest::Gen;
using amdsitest::kv_powerplay;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

// Messages (Smc.md section 1).
constexpr uint32_t kNoForcedLevel = 0x41, kEnableCac = 0x53, kDisableCac = 0x54, kUvdPowerOff = 0x60, kUvdPowerOn = 0x61, kEnableUlv = 0x62,
                   kDisableUlv = 0x63, kForceState = 0x104, kVcePowerOff = 0x10E, kVcePowerOn = 0x10F, kEnableBapm = 0x120, kDisableBapm = 0x121,
                   kUvdSetMask = 0x12D, kVceSetMask = 0x12E, kAcpSetMask = 0x12F, kSamuSetMask = 0x130, kAcpPowerOff = 0x137, kAcpPowerOn = 0x138,
                   kSamPowerOff = 0x139, kSamPowerOn = 0x13A, kNbDpmEnable = 0x140, kNbDpmDisable = 0x141, kSclkSetMask = 0x145, kDpmEnable = 0x14E,
                   kDpmDisable = 0x14F, kUvdDpmEnable = 0x154, kUvdDpmDisable = 0x155, kSamuDpmEnable = 0x156, kSamuDpmDisable = 0x157,
                   kAcpDpmEnable = 0x158, kAcpDpmDisable = 0x159, kVceDpmEnable = 0x15A, kVceDpmDisable = 0x15B, kGetMask = 0x162,
                   kFreeze = 0x189, kUnfreeze = 0x18A;
// SMC-space registers (Dpm.md 6.2 / 6.6).
constexpr uint32_t kCgFtv0 = 0xC02001A8, kSclkPwrmgt = 0xC0200008, kGeneralPwrmgt = 0xC0200000, kThermalCtrl = 0xC2100028, kNbDpmConfig = 0x3F9E8,
                   kMsgArgReply = 0x80000068;
// SMU7_Fusion_DpmTable (Smc.md section 4).
constexpr uint32_t kDpm = 0x30000, kSoft = 0x31000;
constexpr uint32_t kLevelCount = 0x4C, kUvdCount = 0x4E, kVceCount = 0x4F, kAcpCount = 0x50, kSamuCount = 0x51, kFpsHigh = 0x52, kLevels = 0x54,
                   kUvdLevels = 0x148, kVceLevels = 0x1C8, kAcpLevels = 0x228, kSamuLevels = 0x288, kUvdBoot = 0x2E8, kVceBoot = 0x2E9,
                   kAcpBoot = 0x2EA, kSamuBoot = 0x2EB, kUvdInterval = 0x2EC, kVceInterval = 0x2ED, kAcpInterval = 0x2EE, kSamuInterval = 0x2EF,
                   kBootLevel = 0x2F0, kInterval = 0x2F1, kThermThrottle = 0x2F2, kVoltageChange = 0x2F3, kFpsLow = 0x2F6, kLowSclkT = 0x2FC;

uint32_t mv(uint32_t vid) { return 6200 - 25 * vid; }

// The engine-PLL source: divider = clock % 251 + 1; a chosen call fails.
struct Dividers final : IAmdSiClockDividers {
  bool post_divider(uint32_t clock, uint32_t* divider) override {
    const int call = calls++;
    if (call == fail_at) return false;
    *divider = clock % 251 + 1;
    return true;
  }
  int calls = 0;
  int fail_at = -1;
};
uint8_t div_of(uint32_t clock) { return static_cast<uint8_t>(clock % 251 + 1); }

struct Hooks final : IAmdSiKvEngineHooks {
  void uvd_stop() override { log.push_back("uvd stop"); }
  bool uvd_start() override {
    log.push_back("uvd start");
    return start_ok;
  }
  void uvd_clock_gating(bool on) override { log.push_back(on ? "uvd cg on" : "uvd cg off"); }
  void vce_clock_gating(bool on) override { log.push_back(on ? "vce cg on" : "vce cg off"); }
  std::vector<const char*> log;
  bool start_ok = true;
};

// The SMU model.
struct Smu {
  explicit Smu(Chip chip) : gpu(Gen::Gfx7), access(gpu.bar, Generation::Gfx7, time), smc(access, chip) {
    gpu.bar.define(0x250).on_write([this](uint64_t v) {
      uint32_t reply = 1;
      {
        std::lock_guard<std::mutex> g(mutex);
        const uint32_t message = static_cast<uint32_t>(v) & 0xFFFF;
        log.push_back({message, static_cast<uint32_t>(gpu.bar.peek(0x290))});
        if (static_cast<int>(log.size()) - 1 == fail_at) reply = 0xFF;
        if (message == kGetMask) gpu.smc_poke(kMsgArgReply, enabled_mask);
      }
      gpu.bar.poke(0x254, reply);
    });
    gpu.bar.define(0x254).on_read([](uint64_t current) { return current; });
    gpu.smc_poke(0x20000 + 0x34, kDpm);
    gpu.smc_poke(0x20000 + 0x30, kSoft);
  }
  uint8_t byte(uint32_t address) { return static_cast<uint8_t>(gpu.smc_peek(address & ~3u) >> (24 - 8 * (address & 3))); }
  uint32_t be16(uint32_t address) { return (uint32_t{byte(address)} << 8) | byte(address + 1); }
  uint32_t be32(uint32_t address) { return (be16(address) << 16) | be16(address + 2); }
  std::vector<uint32_t> messages() {
    std::lock_guard<std::mutex> g(mutex);
    std::vector<uint32_t> out;
    for (auto& e : log) out.push_back(e.first);
    return out;
  }
  uint32_t argument_of(size_t index) {
    std::lock_guard<std::mutex> g(mutex);
    return log.at(index).second;
  }
  void clear() {
    std::lock_guard<std::mutex> g(mutex);
    log.clear();
    fail_at = -1;
  }

  drivertest::FakeDriverTime time;
  FakeAmdSiGpu gpu;
  AmdSiRegisterAccess access;
  AmdSiSmc smc;
  std::mutex mutex;
  std::vector<std::pair<uint32_t, uint32_t>> log;
  int fail_at = -1;
  uint32_t enabled_mask = 0x0E;
};

amd_atom::AtomLegacyIntegratedInfo base_info() {
  amd_atom::AtomLegacyIntegratedInfo info;
  info.crev = 8;
  info.boot_engine_clock_10khz = 30000;
  info.boot_uma_clock_10khz = 53300;
  info.boot_nb_voltage = 2;
  info.system_config = 0x8;
  info.fusion.gpu_cap_info = 0x10;
  const uint32_t memclk[4] = {80000, 66700, 53300, 40000};
  for (uint32_t i = 0; i < 4; ++i) {
    info.fusion.nb_pstate_memclk_10khz[i] = memclk[i];
    info.fusion.nb_pstate_nclk_10khz[i] = 100000 + i;
  }
  info.fusion.available_sclk_count = 5;
  const uint32_t sclk[5] = {20000, 30000, 30000, 0, 40000};
  const uint16_t index[5] = {0, 1, 2, 0, 3}, vid[5] = {216, 208, 200, 99, 196};
  for (uint32_t i = 0; i < 5; ++i) info.fusion.available_sclk[i] = {sclk[i], index[i], vid[i]};
  return info;
}

KvPlatform platform() {
  KvPlatform p;
  CHECK(kv_platform_from_info(base_info(), &p) == KvDpmStatus::Ok);
  return p;
}

KvTables tables() {
  KvTables t;
  const uint32_t clocks[4] = {20000, 26600, 30000, 40000};
  const uint16_t vids[4] = {216, 212, 208, 200};
  t.vddc_count = 4;
  for (uint32_t i = 0; i < 4; ++i) t.vddc_on_sclk[i] = {clocks[i], vids[i]};
  t.uvd_count = 2;
  t.uvd[0] = {10000, 20000, 900};
  t.uvd[1] = {30000, 40000, 1000};
  t.vce_count = 3;
  t.vce[0] = {15000, 15000, 900};
  t.vce[1] = {30000, 30000, 950};
  t.vce[2] = {40000, 40000, 1000};
  t.samu_count = 1;
  t.samu[0] = {20000, 1100};
  t.acp_count = 2;
  t.acp[0] = {10000, 800};
  t.acp[1] = {40000, 850};
  t.vce_state_count = 2;
  t.vce_states[0] = {30000, 30000, 26600};
  t.vce_states[1] = {45000, 45000, 35000};
  return t;
}

// ---------------------------------------------------------------------------------------------------------------------------------------

void test_conversions() {
  CHECK_EQ(kv_vid_to_mv(0), 6200);
  CHECK_EQ(kv_vid_to_mv(208), 1000);
  CHECK_EQ(kv_vid_to_mv(248), 0);
  CHECK_EQ(kv_vid_to_mv(255), 0);
  struct Edge { uint32_t clock; uint8_t graphics, multimedia; };
  for (Edge e : {Edge{40000, 3, 3}, Edge{30000, 2, 2}, Edge{26600, 7, 0}, Edge{20000, 6, 7}, Edge{15000, 0, 6}, Edge{10000, 8, 8}}) {
    for (int32_t d : {-200, -1, 0, 1, 200}) {
      CHECK_EQ(kv_graphics_bypass_code(e.clock + d), e.graphics);
      CHECK_EQ(kv_multimedia_bypass_code(e.clock + d), e.multimedia);
    }
    CHECK_EQ(kv_graphics_bypass_code(e.clock + 201), 0);
    CHECK_EQ(kv_graphics_bypass_code(e.clock - 201), 0);
    CHECK_EQ(kv_multimedia_bypass_code(e.clock - 201), 0);
  }
  CHECK_EQ(kv_graphics_bypass_code(0), 0);
  CHECK_EQ(kv_graphics_bypass_code(0xFFFFFFFFu), 0);
  // Deep sleep: the document's loop.
  for (uint32_t sclk = 0; sclk < 400000; sclk += 37) {
    uint8_t want = 0;
    if (sclk >= 10000) {
      for (uint32_t id = 5; id >= 1; --id) {
        if (sclk / (1u << id) >= 10000) {
          want = static_cast<uint8_t>(id);
          break;
        }
      }
    }
    CHECK_EQ(kv_deep_sleep_divider_id(sclk, true), want);
    CHECK_EQ(kv_deep_sleep_divider_id(sclk, false), 0);
  }
  CHECK_EQ(kv_deep_sleep_divider_id(40000, true), 2);
  CHECK_EQ(kv_deep_sleep_divider_id(320000, true), 5);
  CHECK_EQ(kv_deep_sleep_divider_id(19999, true), 0);
  CHECK_EQ(kv_deep_sleep_divider_id(20000, true), 1);
  KvNbPsIndices nb{3, 2, 1, 0};
  CHECK_EQ(kv_nb_dpm_config(nb), 0x00010203u | 0);
  nb = {1, 2, 3, 4};
  CHECK_EQ(kv_nb_dpm_config(nb), 0x04030201u);
  CHECK(strcmp(kv_dpm_status_name(KvDpmStatus::SmcFailed), "SMU failed") == 0);
}

void test_platform() {
  KvPlatform p = platform();
  CHECK_EQ(p.boot_sclk_10khz, 30000);
  CHECK_EQ(p.boot_uma_clock_10khz, 53300);
  CHECK_EQ(p.boot_nb_voltage_index, 2);
  CHECK_EQ(p.htc_temperature_limit, 203);
  CHECK_EQ(p.htc_hysteresis_limit, 5);
  CHECK(p.nb_dpm_present && p.dfs_bypass_allowed);
  CHECK_EQ(p.nb_pstate_memclk_10khz[3], 40000);
  CHECK_EQ(p.nb_pstate_nclk_10khz[2], 100002);
  CHECK_EQ(p.sclk_mapping_count, 3);
  CHECK(p.sclk_mapping[0].sclk_10khz == 20000 && p.sclk_mapping[0].vid_2bit == 0);
  CHECK(p.sclk_mapping[1].sclk_10khz == 30000 && p.sclk_mapping[1].vid_2bit == 1);
  CHECK(p.sclk_mapping[2].sclk_10khz == 40000 && p.sclk_mapping[2].vid_2bit == 3);
  CHECK_EQ(p.vid_mapping_count, 4);
  const uint8_t vids[4] = {216, 208, 200, 196};
  for (uint32_t i = 0; i < 4; ++i) CHECK(p.vid_mapping[i].vid_2bit == i && p.vid_mapping[i].vid_7bit == vids[i]);
  // Holes are compacted away.
  amd_atom::AtomLegacyIntegratedInfo info = base_info();
  info.fusion.available_sclk[1] = {30000, 3, 180};
  info.fusion.available_sclk[2] = {0, 2, 170};
  info.fusion.available_sclk[4] = {0, 1, 0};
  CHECK(kv_platform_from_info(info, &p) == KvDpmStatus::Ok);
  CHECK_EQ(p.vid_mapping_count, 2);
  CHECK(p.vid_mapping[0].vid_2bit == 0 && p.vid_mapping[0].vid_7bit == 216 && p.vid_mapping[1].vid_2bit == 3 && p.vid_mapping[1].vid_7bit == 180);
  CHECK_EQ(p.sclk_mapping_count, 2);
  // Given limits, a bad limit, a bad index, the revision; nothing written on failure.
  info = base_info();
  info.fusion.htc_tmp_limit = 100;
  info.fusion.htc_hyst_limit = 10;
  CHECK(kv_platform_from_info(info, &p) == KvDpmStatus::Ok && p.htc_temperature_limit == 100 && p.htc_hysteresis_limit == 10);
  KvPlatform untouched;
  untouched.boot_sclk_10khz = 77;
  info.fusion.htc_hyst_limit = 100;
  CHECK(kv_platform_from_info(info, &untouched) == KvDpmStatus::BadLimits && untouched.boot_sclk_10khz == 77);
  info = base_info();
  info.fusion.available_sclk[0].voltage_index = 4;
  CHECK(kv_platform_from_info(info, &untouched) == KvDpmStatus::BadTable && untouched.boot_sclk_10khz == 77);
  for (uint8_t crev : {6, 7, 9, 10}) {
    info = base_info();
    info.crev = crev;
    CHECK(kv_platform_from_info(info, &untouched) == KvDpmStatus::BadRevision);
  }
  info = base_info();
  info.system_config = 0;
  info.fusion.gpu_cap_info = 0xEF;
  CHECK(kv_platform_from_info(info, &p) == KvDpmStatus::Ok && !p.nb_dpm_present && !p.dfs_bypass_allowed);
  // Options.
  KvDpmOptions o = kv_default_options(Chip::Kaveri, 0x1002);
  CHECK(o.nb_dpm && !o.bapm && o.uvd_power_gating && o.uvd_dpm && !o.vce_power_gating && !o.samu_power_gating && !o.acp_power_gating && o.deep_sleep &&
        o.auto_thermal_throttling && o.cac && !o.stable_pstate && !o.fps_cap && o.high_voltage_mv == 0);
  CHECK(kv_default_options(Chip::Kabini, 0x1002).bapm && kv_default_options(Chip::Mullins, 0x1002).bapm);
  CHECK(!kv_default_options(Chip::Kabini, 0x1002, 0).bapm && kv_default_options(Chip::Kaveri, 0x1002, 1).bapm);
  CHECK(!kv_default_options(Chip::Kaveri, 0x1849).nb_dpm);
}

struct OpenedPowerPlay {
  std::vector<uint8_t> bytes;
  amd_atom::AmdAtomImage image;
  amd_atom::AmdAtomPowerPlay pp;
  bool open(const std::vector<uint8_t>& body) {
    amdatomtest::ImageBuilder builder;
    (void)builder.data(amd_atom::data::kPowerPlayInfo, body, 5, 1);
    bytes = builder.build();
    return image.open(ConstByteView(bytes.data(), bytes.size())) == amd_atom::AtomError::None && pp.open(image) == amd_atom::AtomError::None;
  }
};

void test_powerplay() {
  amdsitest::TestAllocator allocator;
  static OpenedPowerPlay o;
  CHECK(o.open(kv_powerplay()));
  KvTables t;
  CHECK(kv_tables_from_powerplay(o.pp, allocator, &t) == KvDpmStatus::Ok);
  CHECK_EQ(t.vddc_count, 3);
  CHECK(t.vddc_on_sclk[0].clock_10khz == 20000 && t.vddc_on_sclk[0].voltage == 216 && t.vddc_on_sclk[2].clock_10khz == 40000 &&
        t.vddc_on_sclk[2].voltage == 200);
  CHECK(t.samu_count == 1 && t.samu[0].clock_10khz == 20000 && t.samu[0].voltage == mv(212));
  CHECK(t.acp_count == 2 && t.acp[1].clock_10khz == 40000 && t.acp[1].voltage == mv(214));
  CHECK(t.vce_count == 2 && t.vce[0].evclk_10khz == 15000 && t.vce[0].ecclk_10khz == 15100 && t.vce[0].voltage_mv == mv(210) &&
        t.vce[1].evclk_10khz == 30000 && t.vce[1].voltage_mv == mv(206));
  CHECK(t.vce_state_count == 1 && t.vce_states[0].evclk_10khz == 30000 && t.vce_states[0].ecclk_10khz == 30100 && t.vce_states[0].sclk_10khz == 30000);
  CHECK(t.uvd_count == 1 && t.uvd[0].vclk_10khz == 10000 && t.uvd[0].dclk_10khz == 20000 && t.uvd[0].voltage_mv == mv(204));
  CHECK_EQ(t.dropped, 0);
  // Without the extended header: only the dependency table.
  static OpenedPowerPlay o2;
  CHECK(o2.open(kv_powerplay(false)));
  CHECK(kv_tables_from_powerplay(o2.pp, allocator, &t) == KvDpmStatus::Ok && t.vddc_count == 3 && t.uvd_count == 0 && t.vce_count == 0 &&
        t.samu_count == 0 && t.acp_count == 0 && t.vce_state_count == 0);
  // No scratch memory.
  allocator.fail_at = 0;
  allocator.count = 0;
  KvTables keep;
  keep.vddc_count = 9;
  CHECK(kv_tables_from_powerplay(o.pp, allocator, &keep) == KvDpmStatus::NoMemory && keep.vddc_count == 9);
  allocator.fail_at = -1;
  // A VCE state naming a clock info that is not there.
  std::vector<uint8_t> bad = kv_powerplay();
  bad[0x197 - 4] = 0x7F;   // clock info 63: past the table
  static OpenedPowerPlay o3;
  CHECK(o3.open(bad));
  CHECK(kv_tables_from_powerplay(o3.pp, allocator, &keep) == KvDpmStatus::BadTable && keep.vddc_count == 9);
  // Every truncation: either a result or BadTable, never a read outside the image (ASan).
  const std::vector<uint8_t> full = kv_powerplay();
  uint32_t ok = 0, refused = 0;
  for (size_t len = 0x5C; len <= full.size(); ++len) {
    static OpenedPowerPlay ot;
    if (!ot.open(std::vector<uint8_t>(full.begin(), full.begin() + static_cast<long>(len)))) continue;
    const KvDpmStatus s = kv_tables_from_powerplay(ot.pp, allocator, &t);
    CHECK(s == KvDpmStatus::Ok || s == KvDpmStatus::BadTable);
    ok += s == KvDpmStatus::Ok;
    refused += s == KvDpmStatus::BadTable;
  }
  CHECK(ok > 0 && refused > 0);
  // Every single-bit flip: a result or a refusal, nothing read outside the image.
  for (size_t bit = 0; bit < full.size() * 8; ++bit) {
    std::vector<uint8_t> flipped = full;
    flipped[bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
    static OpenedPowerPlay of;
    if (!of.open(flipped)) continue;
    const KvDpmStatus s = kv_tables_from_powerplay(of.pp, allocator, &t);
    CHECK(s == KvDpmStatus::Ok || s == KvDpmStatus::BadTable);
    CHECK(t.vddc_count <= kKvGraphicsLevels && t.uvd_count <= kKvMultimediaLevels && t.vce_state_count <= kKvVceStates);
  }
}

void check_level(Smu& smu, uint32_t i, uint32_t sclk, uint32_t mv_value, uint8_t bypass, uint8_t activity) {
  const uint32_t at = kDpm + kLevels + 28 * i;
  CHECK_EQ(smu.be32(at + 0x00), mv_value);
  CHECK_EQ(smu.be32(at + 0x04), sclk);
  CHECK_EQ(smu.byte(at + 0x08), 0);
  CHECK_EQ(smu.byte(at + 0x09), 0);
  CHECK_EQ(smu.be16(at + 0x0A), 30);
  CHECK_EQ(smu.byte(at + 0x0F), div_of(sclk));
  CHECK_EQ(smu.byte(at + 0x11), activity);
  CHECK_EQ(smu.byte(at + 0x12), 1);
  CHECK_EQ(smu.byte(at + 0x15), 0);
  CHECK_EQ(smu.byte(at + 0x17), bypass);
}

void test_enable() {
  for (Chip chip : {Chip::Kaveri, Chip::Kabini, Chip::Mullins}) {
    Smu smu(chip);
    Dividers dividers;
    Hooks hooks;
    AmdSiKvDpm dpm(smu.access, smu.smc, chip, dividers, &hooks);
    // Bytes around single-byte fields, to see they are kept.
    smu.gpu.smc_poke(kDpm + kLevelCount, 0xAABBCCDDu);
    smu.gpu.smc_poke(kDpm + kUvdBoot, 0x11223344u);
    smu.gpu.smc_poke(kSclkPwrmgt, 0x30u | 0x1u);
    smu.gpu.smc_poke(kGeneralPwrmgt, 0x100u);
    const KvDpmOptions options = kv_default_options(chip, 0x1002);
    CHECK(dpm.enable(platform(), tables(), options) == KvDpmStatus::Ok);
    CHECK(dpm.enabled() && dpm.dpm_table_start() == kDpm && dpm.soft_registers_start() == kSoft);
    CHECK_EQ(dpm.graphics_level_count(), 4);
    CHECK_EQ(dpm.graphics_boot_level(), 2);   // 30000
    const uint32_t clocks[4] = {20000, 26600, 30000, 40000}, vids[4] = {216, 212, 208, 200};
    const uint8_t bypass[4] = {6, 7, 2, 3};
    for (uint32_t i = 0; i < 4; ++i) check_level(smu, i, clocks[i], mv(vids[i]), bypass[i], i == 2 ? 1 : 0);
    // The unused slots are all zero.
    for (uint32_t b = 0; b < 28 * 4; ++b) CHECK_EQ(smu.byte(kDpm + kLevels + 28 * 4 + b), 0);
    // The count, the GIO count kept, the UVD and VCE counts.
    CHECK_EQ(smu.gpu.smc_peek(kDpm + kLevelCount), 0x04BB0203u);
    // UVD: two levels.
    CHECK_EQ(smu.byte(kDpm + kUvdCount), 2);
    CHECK_EQ(smu.byte(kDpm + kUvdInterval), 1);
    CHECK_EQ(smu.be32(kDpm + kUvdLevels), 10000);
    CHECK_EQ(smu.be32(kDpm + kUvdLevels + 4), 20000);
    CHECK_EQ(smu.be16(kDpm + kUvdLevels + 8), 900);
    CHECK_EQ(smu.byte(kDpm + kUvdLevels + 10), div_of(10000));
    CHECK_EQ(smu.byte(kDpm + kUvdLevels + 11), div_of(20000));
    CHECK_EQ(smu.byte(kDpm + kUvdLevels + 12), 8);   // 10000
    CHECK_EQ(smu.byte(kDpm + kUvdLevels + 13), 7);   // 20000
    CHECK_EQ(smu.be32(kDpm + kUvdLevels + 16), 30000);
    CHECK_EQ(smu.byte(kDpm + kUvdLevels + 16 + 12), 2);
    // VCE, SAMU, ACP.
    CHECK_EQ(smu.byte(kDpm + kVceCount), 3);
    CHECK_EQ(smu.byte(kDpm + kVceInterval), 1);
    CHECK_EQ(smu.be32(kDpm + kVceLevels + 12), 30000);
    CHECK_EQ(smu.be16(kDpm + kVceLevels + 12 + 4), 950);
    CHECK_EQ(smu.byte(kDpm + kVceLevels + 12 + 6), div_of(30000));
    CHECK_EQ(smu.byte(kDpm + kVceLevels + 7), 6);    // 15000
    CHECK_EQ(smu.byte(kDpm + kSamuCount), 1);
    CHECK_EQ(smu.byte(kDpm + kSamuInterval), 1);
    CHECK_EQ(smu.be32(kDpm + kSamuLevels), 20000);
    CHECK_EQ(smu.byte(kDpm + kSamuLevels + 7), 7);
    CHECK_EQ(smu.byte(kDpm + kAcpCount), 2);
    CHECK_EQ(smu.byte(kDpm + kAcpInterval), 1);
    CHECK_EQ(smu.be32(kDpm + kAcpLevels + 12), 40000);
    CHECK_EQ(smu.be16(kDpm + kAcpLevels + 12 + 4), 850);
    CHECK_EQ(smu.byte(kDpm + kAcpLevels + 12 + 7), 0);   // no bypass for ACP
    CHECK_EQ(smu.byte(kDpm + kAcpLevels + 12 + 6), div_of(40000));
    // The rest.
    CHECK_EQ(smu.byte(kDpm + kThermThrottle), 1);
    CHECK_EQ(smu.byte(kDpm + kVoltageChange), 1);
    CHECK_EQ(smu.byte(kDpm + kInterval), 1);
    CHECK_EQ(smu.byte(kDpm + kBootLevel), 2);
    CHECK_EQ(smu.be16(kDpm + kFpsHigh), 0);
    CHECK_EQ(smu.gpu.smc_peek(kDpm + kUvdBoot), 0x11223344u);   // not written by enable
    CHECK_EQ(smu.gpu.smc_peek(kCgFtv0), 0x3FFFC100u);
    CHECK_EQ(smu.gpu.smc_peek(kSclkPwrmgt), (1u << 21) | 0x1u);
    CHECK_EQ(smu.gpu.smc_peek(kGeneralPwrmgt), 0x101u);
    CHECK(smu.messages() == std::vector<uint32_t>({kEnableUlv, kDpmEnable, kEnableCac, kDisableBapm}));
    CHECK_EQ(dpm.acp_boot_level(), 0xFF);
    CHECK_EQ(dividers.calls, 4 + 4 + 3 + 1 + 2);
  }
  // FPS cap, no throttling, no CAC, no bypass; the mapping-table path (no dependency table).
  {
    Smu smu(Chip::Kaveri);
    Dividers dividers;
    AmdSiKvDpm dpm(smu.access, smu.smc, Chip::Kaveri, dividers, nullptr);
    KvDpmOptions o = kv_default_options(Chip::Kaveri, 0x1002);
    o.fps_cap = true;
    o.auto_thermal_throttling = false;
    o.cac = false;
    KvPlatform p = platform();
    p.dfs_bypass_allowed = false;
    KvTables t;
    {
      uint32_t sc = 9, mc = 9;
      CHECK(!dpm.dpm_running());
      CHECK(!dpm.current_clocks(&sc, &mc));
      CHECK(sc == 9 && mc == 9);
    }
    CHECK(dpm.enable(p, t, o) == KvDpmStatus::Ok);
    CHECK_EQ(dpm.graphics_level_count(), 3);
    CHECK_EQ(dpm.graphics_boot_level(), 1);
    {
      // IAmdSiDpmSensors: CURR_SCLK_INDEX (SMC 0xC0200014 bits 20:16) into the graphics levels, the boot UMA clock, the APU sensor.
      IAmdSiDpmSensors& sensors = dpm;
      CHECK(sensors.dpm_running());
      const uint32_t expected[4] = {20000, 30000, 40000, 0};   // index 3 is past the levels
      for (uint32_t i = 0; i < 4; ++i) {
        smu.gpu.smc_poke(0xC0200014, i << 16 | 0xF00 | 0xF0);   // CURR_MCLK_INDEX and CURRENT_STATE do not matter
        uint32_t sc = 1, mc = 1;
        CHECK(sensors.current_clocks(&sc, &mc));
        CHECK_EQ(sc, expected[i]);
        CHECK_EQ(mc, 53300);
      }
      smu.gpu.smc_poke(0xC0200014, 31u << 16);
      uint32_t sc = 1, mc = 1;
      CHECK(sensors.current_clocks(&sc, &mc) && sc == 0);
      smu.gpu.smc_poke(0xC0300E0C, (49 + 63) * 8);
      int32_t temp = 0;
      CHECK(sensors.temperature(&temp));
      CHECK_EQ(static_cast<uint32_t>(temp), 63000);
      smu.gpu.smc_poke(0xC0200014, 0);
    }
    check_level(smu, 0, 20000, mv(216), 0, 0);
    check_level(smu, 1, 30000, mv(208), 0, 1);
    check_level(smu, 2, 40000, mv(196), 0, 0);
    CHECK_EQ(smu.be16(kDpm + kFpsHigh), 45);
    CHECK_EQ(smu.be16(kDpm + kFpsLow), 30);
    CHECK_EQ(smu.byte(kDpm + kThermThrottle), 0);
    CHECK_EQ(smu.byte(kDpm + kUvdCount), 0);
    CHECK(smu.messages() == std::vector<uint32_t>({kEnableUlv, kDpmEnable, kDisableBapm}));
  }
  // A dependency VID that a 2-bit index past the table selects: MinVddNb comes from the entry the index names.
  {
    Smu smu(Chip::Kabini);
    Dividers dividers;
    AmdSiKvDpm dpm(smu.access, smu.smc, Chip::Kabini, dividers, nullptr);
    KvTables t = tables();
    t.vddc_on_sclk[3].voltage = 216;   // the same VID as entry 0: its 2-bit index is 0, so level 3 gets entry 0's voltage
    CHECK(dpm.enable(platform(), t, kv_default_options(Chip::Kabini, 0x1002)) == KvDpmStatus::Ok);
    CHECK_EQ(smu.be32(kDpm + kLevels + 28 * 3), mv(216));
  }
  // The high-voltage limit stops the levels and the multimedia tables at the first entry above it (ACP is not stopped).
  {
    Smu smu(Chip::Kaveri);
    Dividers dividers;
    AmdSiKvDpm dpm(smu.access, smu.smc, Chip::Kaveri, dividers, nullptr);
    KvDpmOptions o = kv_default_options(Chip::Kaveri, 0x1002);
    o.high_voltage_mv = 950;
    CHECK(dpm.enable(platform(), tables(), o) == KvDpmStatus::Ok);
    CHECK_EQ(dpm.graphics_level_count(), 2);   // 800 and 900 mV; 1000 stops
    CHECK_EQ(dpm.graphics_boot_level(), 0);    // 30000 is not among them
    CHECK_EQ(smu.byte(kDpm + kUvdCount), 1);
    CHECK_EQ(smu.byte(kDpm + kVceCount), 2);
    CHECK_EQ(smu.byte(kDpm + kSamuCount), 0);
    CHECK_EQ(smu.byte(kDpm + kAcpCount), 2);
  }
  // Failures.
  {
    Smu smu(Chip::Bonaire);
    Dividers dividers;
    AmdSiKvDpm dpm(smu.access, smu.smc, Chip::Bonaire, dividers, nullptr);
    CHECK(dpm.enable(platform(), tables(), KvDpmOptions{}) == KvDpmStatus::NotApu);
    CHECK(dpm.disable() == KvDpmStatus::NotApu);
    CHECK(smu.messages().empty());
  }
  for (uint32_t header : {0u, 0x3FD00u, 0x30002u}) {
    Smu smu(Chip::Kaveri);
    smu.gpu.smc_poke(0x20034, header);   // none, a table that leaves the RAM, a misaligned one
    Dividers dividers;
    AmdSiKvDpm dpm(smu.access, smu.smc, Chip::Kaveri, dividers, nullptr);
    CHECK(dpm.enable(platform(), tables(), KvDpmOptions{}) == KvDpmStatus::NoFirmwareTable);
    CHECK(!dpm.enabled() && smu.messages().empty());
    CHECK(dpm.set_power_state(KvStateRequest{}) == KvDpmStatus::NotEnabled && dpm.force_level(KvForcedLevel::High) == KvDpmStatus::NotEnabled &&
          dpm.late_enable() == KvDpmStatus::NotEnabled && dpm.powergate_uvd(true) == KvDpmStatus::NotEnabled);
  }
  {
    Smu smu(Chip::Kaveri);
    Dividers dividers;
    AmdSiKvDpm dpm(smu.access, smu.smc, Chip::Kaveri, dividers, nullptr);
    KvPlatform p = platform();
    p.sclk_mapping_count = 0;
    CHECK(dpm.enable(p, KvTables{}, KvDpmOptions{}) == KvDpmStatus::NoLevels);
  }
  for (int fail = 0; fail < 14; ++fail) {
    Smu smu(Chip::Kaveri);
    Dividers dividers;
    dividers.fail_at = fail;
    AmdSiKvDpm dpm(smu.access, smu.smc, Chip::Kaveri, dividers, nullptr);
    CHECK(dpm.enable(platform(), tables(), KvDpmOptions{}) == KvDpmStatus::NoDivider);
    CHECK(!dpm.enabled() && smu.messages().empty());
  }
  for (int fail = 0; fail < 5; ++fail) {
    Smu smu(Chip::Mullins);
    smu.fail_at = fail;
    Dividers dividers;
    AmdSiKvDpm dpm(smu.access, smu.smc, Chip::Mullins, dividers, nullptr);
    const KvDpmStatus s = dpm.enable(platform(), tables(), kv_default_options(Chip::Mullins, 0x1002));
    CHECK(fail < 4 ? s == KvDpmStatus::SmcFailed : s == KvDpmStatus::Ok);
    CHECK_EQ(smu.messages().size(), static_cast<uint32_t>(fail < 4 ? fail + 1 : 4));
    CHECK(dpm.enabled() == (fail >= 4));
  }
}

KvStateRequest request(std::initializer_list<uint32_t> clocks) {
  KvStateRequest r;
  for (uint32_t c : clocks) r.levels[r.level_count++] = {c, 0};
  return r;
}

uint32_t level_byte(Smu& smu, uint32_t level, uint32_t field) { return smu.byte(kDpm + kLevels + 28 * level + field); }

void test_state_kabini() {
  for (Chip chip : {Chip::Kabini, Chip::Mullins}) {
    Smu smu(chip);
    Dividers dividers;
    Hooks hooks;
    AmdSiKvDpm dpm(smu.access, smu.smc, chip, dividers, &hooks);
    KvDpmOptions o = kv_default_options(chip, 0x1002);
    o.sclk_throttle_low_notification = true;
    o.low_sclk_interrupt_10khz = 12345;
    CHECK(dpm.enable(platform(), tables(), o) == KvDpmStatus::Ok);
    smu.clear();
    smu.enabled_mask = 0x0C;
    KvStateRequest r = request({20000, 30000});
    r.ac_power = true;
    CHECK(dpm.set_power_state(r) == KvDpmStatus::Ok);
    CHECK(dpm.valid_range().lowest == 0 && dpm.valid_range().highest == 2);
    std::vector<uint32_t> want = {kEnableBapm, kGetMask, kForceState, kNoForcedLevel, kSclkSetMask, kGetMask, kForceState, kNoForcedLevel};
    if (chip == Chip::Mullins) want.push_back(kNbDpmEnable);
    CHECK(smu.messages() == want);
    CHECK_EQ(smu.argument_of(2), 2);      // the lowest bit of 0x0C
    CHECK_EQ(smu.argument_of(4), 0x07);   // levels 0..2
    CHECK_EQ(dpm.nb_dpm_enabled(), chip == Chip::Mullins);
    // The levels: activity 0..2, the watermark on 2, deep sleep, NB (memclk 80000 >= NB P-state 3's 40000: force high, GnbSlow 0).
    for (uint32_t i = 0; i < 8; ++i) CHECK_EQ(level_byte(smu, i, 0x11), i <= 2 ? 1 : 0);
    CHECK_EQ(level_byte(smu, 2, 0x10), 1);
    CHECK_EQ(level_byte(smu, 1, 0x10), 0);
    CHECK_EQ(level_byte(smu, 0, 0x16), 1);    // 20000 >> 1 >= 10000
    CHECK_EQ(level_byte(smu, 1, 0x16), 1);    // 26600
    CHECK_EQ(level_byte(smu, 2, 0x16), 1);    // 30000
    for (uint32_t i = 0; i <= 2; ++i) CHECK(level_byte(smu, i, 0x0D) == 0 && level_byte(smu, i, 0x0E) == 0 && level_byte(smu, i, 0x13) == 0);
    CHECK_EQ(smu.be32(kDpm + kLowSclkT), 12345);
    // DFS bypass of the boot level (2) kept: the state always needs it.
    CHECK_EQ(level_byte(smu, 2, 0x17), 2);
    // Without force-high (a platform whose NB P-state 3 memory clock is above the AC one), on battery: ForceNbPs1 on level 0, GnbSlow 0 on 1-4.
    KvPlatform p = platform();
    p.nb_pstate_memclk_10khz[3] = 90000;
    Smu smu2(chip);
    AmdSiKvDpm dpm2(smu2.access, smu2.smc, chip, dividers, nullptr);
    CHECK(dpm2.enable(p, tables(), o) == KvDpmStatus::Ok);
    KvStateRequest battery = request({20000, 40000});
    battery.battery_ui_class = true;
    battery.ac_power = false;
    CHECK(dpm2.set_power_state(battery) == KvDpmStatus::Ok);
    CHECK_EQ(level_byte(smu2, 0, 0x0E), 1);
    CHECK_EQ(level_byte(smu2, 0, 0x0D), 1);
    for (uint32_t i = 1; i <= 3; ++i) CHECK_EQ(level_byte(smu2, i, 0x0D), 0);
    CHECK(smu2.messages()[4] == kDisableBapm);   // after the enable's four: BAPM off on battery
    // Three CRTCs force it high again.
    battery.active_crtcs = 3;
    CHECK(dpm2.set_power_state(battery) == KvDpmStatus::Ok);
    CHECK_EQ(level_byte(smu2, 0, 0x0D), 0);
    CHECK_EQ(level_byte(smu2, 0, 0x0E), 0);
    // A failing message stops the change and keeps the previous state.
    smu2.fail_at = static_cast<int>(smu2.messages().size()) + 3;
    KvStateRequest r3 = request({40000});
    CHECK(dpm2.set_power_state(r3) == KvDpmStatus::SmcFailed);
    CHECK_EQ(dpm2.current_state().levels[0].sclk_10khz, 20000);
    // An empty enabled mask cannot be forced.
    smu2.clear();
    smu2.enabled_mask = 0;
    CHECK(dpm2.set_power_state(r3) == KvDpmStatus::NoEnabledLevel);
  }
}

void test_state_kaveri() {
  Smu smu(Chip::Kaveri);
  Dividers dividers;
  Hooks hooks;
  AmdSiKvDpm dpm(smu.access, smu.smc, Chip::Kaveri, dividers, &hooks);
  KvDpmOptions o = kv_default_options(Chip::Kaveri, 0x1002);
  o.vce_power_gating = true;
  CHECK(dpm.enable(platform(), tables(), o) == KvDpmStatus::Ok);
  CHECK(dpm.late_enable() == KvDpmStatus::Ok);
  smu.clear();
  KvStateRequest r = request({26600, 40000});
  CHECK(dpm.set_power_state(r) == KvDpmStatus::Ok);
  CHECK(dpm.valid_range().lowest == 1 && dpm.valid_range().highest == 3);
  CHECK(smu.messages() == std::vector<uint32_t>({kFreeze, kUnfreeze, kSclkSetMask, kAcpSetMask, kNbDpmEnable}));
  CHECK_EQ(smu.argument_of(2), 0x0E);
  CHECK_EQ(smu.argument_of(3), 1);
  // force_high (80000 >= 40000): 2, 2, 2, 2.
  CHECK_EQ(smu.gpu.smc_peek(kNbDpmConfig), 0x02020202u);
  // Not on battery: every valid level GnbSlow 1.
  for (uint32_t i = 1; i <= 3; ++i) CHECK(level_byte(smu, i, 0x0D) == 1 && level_byte(smu, i, 0x13) == 0);
  CHECK_EQ(level_byte(smu, 0, 0x11), 0);
  CHECK_EQ(level_byte(smu, 3, 0x10), 1);
  // Second change: the ACP boot level is not sent again, NB DPM is already on.
  smu.clear();
  CHECK(dpm.set_power_state(r) == KvDpmStatus::Ok);
  CHECK(smu.messages() == std::vector<uint32_t>({kFreeze, kUnfreeze, kSclkSetMask}));
  // On battery with NB DPM, and an NB P-state 3 clock above the AC one: the lowest valid level gets UpH 0x28, GnbSlow 0, ForceNbPs1 1; the
  // indices 3, 2, 3, 2.
  {
    Smu s2(Chip::Kaveri);
    AmdSiKvDpm d2(s2.access, s2.smc, Chip::Kaveri, dividers, nullptr);
    KvPlatform p = platform();
    p.nb_pstate_memclk_10khz[3] = 90000;
    CHECK(d2.enable(p, tables(), o) == KvDpmStatus::Ok);
    KvStateRequest b = request({20000, 30000});
    b.battery_ui_class = true;
    CHECK(d2.set_power_state(b) == KvDpmStatus::Ok);
    CHECK(level_byte(s2, 0, 0x13) == 0x28 && level_byte(s2, 0, 0x0D) == 0 && level_byte(s2, 0, 0x0E) == 1);
    CHECK(level_byte(s2, 1, 0x0D) == 1 && level_byte(s2, 1, 0x0E) == 0);
    CHECK_EQ(s2.gpu.smc_peek(kNbDpmConfig), 0x02030203u);
    // A single valid level: no ForceNbPs1.
    b = request({40000});
    b.battery_ui_class = true;
    CHECK(d2.set_power_state(b) == KvDpmStatus::Ok);
    CHECK(d2.valid_range().lowest == 3 && d2.valid_range().highest == 3 && level_byte(s2, 3, 0x0E) == 0 && level_byte(s2, 3, 0x13) == 0x28);
  }
  // VCE: starting (power on with VCE power gating, clock gating off, boot level = first entry >= evclk, enable), then stopping.
  smu.clear();
  hooks.log.clear();
  KvStateRequest v = request({20000});
  v.vce_active = true;
  v.vce_state = 0;   // evclk 30000, engine clock 26600
  CHECK(dpm.set_power_state(v) == KvDpmStatus::Ok);
  CHECK(smu.messages() == std::vector<uint32_t>({kFreeze, kUnfreeze, kSclkSetMask, kVcePowerOn, kVceDpmEnable}));
  CHECK(hooks.log == std::vector<const char*>({"vce cg off"}));
  CHECK_EQ(dpm.vce_boot_level(), 1);
  CHECK_EQ(smu.byte(kDpm + kVceBoot), 1);
  CHECK_EQ(dpm.current_state().levels[0].sclk_10khz, 26600);   // raised to the VCE state's engine clock
  CHECK(dpm.valid_range().lowest == 1);
  CHECK(dpm.current_state().video_running);
  // A VCE state above every entry: the last entry.
  smu.clear();
  CHECK(dpm.set_power_state(request({20000})) == KvDpmStatus::Ok);
  CHECK(smu.messages() == std::vector<uint32_t>({kFreeze, kUnfreeze, kSclkSetMask, kVceDpmDisable, kVcePowerOff}));
  v.vce_state = 1;   // evclk 45000: above every entry
  CHECK(dpm.set_power_state(v) == KvDpmStatus::Ok);
  CHECK_EQ(dpm.vce_boot_level(), 2);
  v.vce_state = 2;
  CHECK(dpm.set_power_state(v) == KvDpmStatus::BadState);
  KvStateRequest none;
  CHECK(dpm.set_power_state(none) == KvDpmStatus::BadState);
  // Forcing.
  smu.clear();
  smu.enabled_mask = 0x16;
  CHECK(dpm.force_level(KvForcedLevel::High) == KvDpmStatus::Ok);
  CHECK(dpm.force_level(KvForcedLevel::Low) == KvDpmStatus::Ok);
  CHECK(dpm.force_level(KvForcedLevel::Auto) == KvDpmStatus::Ok);
  CHECK(smu.messages() == std::vector<uint32_t>({kGetMask, kSclkSetMask, kGetMask, kSclkSetMask, kSclkSetMask}));
  CHECK_EQ(smu.argument_of(1), 0x10);
  CHECK_EQ(smu.argument_of(3), 0x02);
  CHECK_EQ(smu.argument_of(4), 0x04);   // the valid range of the last state (35000: between 30000 and 40000, equally far: level 2)
  smu.enabled_mask = 0x100;              // nothing among the eight levels
  CHECK(dpm.force_level(KvForcedLevel::High) == KvDpmStatus::NoEnabledLevel);
}

void test_force_kabini() {
  Smu smu(Chip::Kabini);
  Dividers dividers;
  AmdSiKvDpm dpm(smu.access, smu.smc, Chip::Kabini, dividers, nullptr);
  CHECK(dpm.enable(platform(), tables(), kv_default_options(Chip::Kabini, 0x1002)) == KvDpmStatus::Ok);
  smu.clear();
  smu.enabled_mask = 0x0A;
  CHECK(dpm.force_level(KvForcedLevel::High) == KvDpmStatus::Ok);
  CHECK(dpm.force_level(KvForcedLevel::Low) == KvDpmStatus::Ok);
  CHECK(dpm.force_level(KvForcedLevel::Auto) == KvDpmStatus::Ok);
  CHECK(smu.messages() == std::vector<uint32_t>({kGetMask, kForceState, kGetMask, kForceState, kNoForcedLevel}));
  CHECK_EQ(smu.argument_of(1), 3);
  CHECK_EQ(smu.argument_of(3), 1);
  smu.fail_at = static_cast<int>(smu.messages().size());
  CHECK(dpm.force_level(KvForcedLevel::High) == KvDpmStatus::SmcFailed);
}

void test_late_enable_and_disable() {
  // Kaveri: thermal range and interrupt, then ACP, SAMU, VCE, UVD gated.
  {
    Smu smu(Chip::Kaveri);
    Dividers dividers;
    Hooks hooks;
    AmdSiKvDpm dpm(smu.access, smu.smc, Chip::Kaveri, dividers, &hooks);
    KvDpmOptions o = kv_default_options(Chip::Kaveri, 0x1002);
    o.acp_power_gating = o.samu_power_gating = o.vce_power_gating = true;
    smu.gpu.smc_poke(kThermalCtrl, 0xFC00FFFFu);
    CHECK(dpm.enable(platform(), tables(), o) == KvDpmStatus::Ok);
    smu.clear();
    CHECK(dpm.late_enable() == KvDpmStatus::Ok);
    CHECK_EQ(smu.gpu.smc_peek(kThermalCtrl), 0xFF008BA9u);   // INTH 49 + 120, INTL 49 + 90, both interrupt bits
    CHECK(smu.messages() == std::vector<uint32_t>({kAcpDpmDisable, kAcpPowerOff, kSamuDpmDisable, kSamPowerOff, kVcePowerOff, kUvdDpmDisable,
                                                    kUvdPowerOff}));
    CHECK(hooks.log == std::vector<const char*>({"uvd stop", "uvd cg off"}));
    // Gating again does nothing; un-gating UVD: power on, start, clock gating, boot level, mask, enable.
    smu.clear();
    hooks.log.clear();
    CHECK(dpm.powergate_uvd(true) == KvDpmStatus::Ok && smu.messages().empty());
    CHECK(dpm.powergate_uvd(false) == KvDpmStatus::Ok);
    CHECK(smu.messages() == std::vector<uint32_t>({kUvdPowerOn, kUvdSetMask, kUvdDpmEnable}));
    CHECK_EQ(smu.argument_of(1), 0x1F);
    CHECK(hooks.log == std::vector<const char*>({"uvd start", "uvd cg on"}));
    CHECK_EQ(dpm.uvd_boot_level(), 1);
    CHECK_EQ(smu.byte(kDpm + kUvdBoot), 1);
    // SAMU and ACP un-gated: boot level 0, power on, enable.
    smu.clear();
    CHECK(dpm.powergate_samu(false) == KvDpmStatus::Ok && dpm.powergate_acp(false) == KvDpmStatus::Ok);
    CHECK(smu.messages() == std::vector<uint32_t>({kSamPowerOn, kSamuDpmEnable, kAcpPowerOn, kAcpDpmEnable}));
    CHECK(smu.byte(kDpm + kSamuBoot) == 0 && smu.byte(kDpm + kAcpBoot) == 0 && dpm.acp_boot_level() == 0);
    // UVD that does not start.
    CHECK(dpm.powergate_uvd(true) == KvDpmStatus::Ok);
    hooks.start_ok = false;
    CHECK(dpm.powergate_uvd(false) == KvDpmStatus::SmcFailed);
    hooks.start_ok = true;
    // Disable: BAPM off, un-gate (VCE: power on), CAC off, CG_FTV_0 0, DPM off, ULV off, the monitor reset, the interrupt off.
    CHECK(dpm.set_power_state(request({30000})) == KvDpmStatus::Ok);
    smu.clear();
    CHECK(dpm.disable() == KvDpmStatus::Ok);
    CHECK(smu.messages() == std::vector<uint32_t>({kDisableBapm, kVcePowerOn, kUvdPowerOn, kUvdSetMask, kUvdDpmEnable, kDisableCac, kDpmDisable,
                                                    kDisableUlv}));
    CHECK_EQ(smu.gpu.smc_peek(kCgFtv0), 0);
    CHECK_EQ(smu.gpu.smc_peek(kSclkPwrmgt) & 0x30u, 0x30u);
    CHECK_EQ(smu.gpu.smc_peek(kThermalCtrl) & 0x03000000u, 0);
    CHECK(!dpm.enabled());
  }
  // Mullins: ACP gating does nothing, NB DPM off at disable; UVD without power gating (only the DPM messages); no thermal interrupt.
  {
    Smu smu(Chip::Mullins);
    Dividers dividers;
    AmdSiKvDpm dpm(smu.access, smu.smc, Chip::Mullins, dividers, nullptr);
    KvDpmOptions o = kv_default_options(Chip::Mullins, 0x1002);
    o.uvd_power_gating = false;
    o.uvd_dpm = false;
    o.thermal_interrupt = false;
    CHECK(dpm.enable(platform(), tables(), o) == KvDpmStatus::Ok);
    smu.clear();
    CHECK(dpm.late_enable() == KvDpmStatus::Ok);
    CHECK(smu.messages() == std::vector<uint32_t>({kSamuDpmDisable, kUvdDpmDisable}));
    CHECK_EQ(smu.gpu.smc_peek(kThermalCtrl), 0);
    CHECK(dpm.set_power_state(request({20000})) == KvDpmStatus::Ok);
    CHECK(dpm.nb_dpm_enabled());
    smu.clear();
    CHECK(dpm.disable() == KvDpmStatus::Ok);
    CHECK(smu.messages() == std::vector<uint32_t>({kDisableBapm, kNbDpmDisable, kSamuDpmEnable, kUvdSetMask, kUvdDpmEnable, kDisableCac,
                                                    kDpmDisable, kDisableUlv}));
    CHECK_EQ(smu.argument_of(3), 0x02);   // without UVD DPM: 1 << boot level (1)
    // A failure in the middle of disable does not stop the rest.
    CHECK(dpm.enable(platform(), tables(), o) == KvDpmStatus::Ok);
    smu.clear();
    smu.fail_at = 0;
    CHECK(dpm.disable() == KvDpmStatus::SmcFailed);
    CHECK(smu.messages().size() >= 4);
    CHECK(!dpm.enabled());
  }
}

void test_thermal_range() {
  Smu smu(Chip::Kabini);
  Dividers dividers;
  AmdSiKvDpm dpm(smu.access, smu.smc, Chip::Kabini, dividers, nullptr);
  smu.gpu.smc_poke(kThermalCtrl, 0x12340000u);
  CHECK(dpm.set_thermal_range(90000, 120000) == KvDpmStatus::Ok);
  CHECK_EQ(smu.gpu.smc_peek(kThermalCtrl), 0x12340000u | 169u | (139u << 8));
  CHECK(dpm.set_thermal_range(-5000, 400000) == KvDpmStatus::Ok);   // clamped to 0..255
  CHECK_EQ(smu.gpu.smc_peek(kThermalCtrl), 0x12340000u | 0xFFu | (49u << 8));
  CHECK(dpm.set_thermal_range(100000, 90000) == KvDpmStatus::BadRange);
  CHECK_EQ(smu.gpu.smc_peek(kThermalCtrl), 0x12340000u | 0xFFu | (49u << 8));
  dpm.enable_thermal_interrupt(true);
  CHECK_EQ(smu.gpu.smc_peek(kThermalCtrl) & 0x03000000u, 0x03000000u);
  dpm.enable_thermal_interrupt(false);
  CHECK_EQ(smu.gpu.smc_peek(kThermalCtrl) & 0x03000000u, 0);
}

// The document's valid-range rule, written as it states it.
KvValidRange reference_range(const std::vector<uint32_t>& clocks, uint32_t low, uint32_t high) {
  const uint32_t n = static_cast<uint32_t>(clocks.size());
  KvValidRange r{n - 1, 0};
  for (uint32_t i = 0; i < n; ++i) {
    if (clocks[i] >= low) { r.lowest = i; break; }
  }
  for (uint32_t i = n; i-- > 0;) {
    if (clocks[i] <= high) { r.highest = i; break; }
  }
  if (r.lowest > r.highest) {
    if (int64_t{low} - clocks[r.highest] > int64_t{clocks[r.lowest]} - high) r.highest = r.lowest; else r.lowest = r.highest;
  }
  return r;
}

void test_adjust_and_range() {
  const KvPlatform p = platform();
  const KvTables t = tables();
  KvDpmOptions o = kv_default_options(Chip::Kaveri, 0x1002);
  KvAdjustedState s;
  // The floor of 10000.
  KvStateRequest r = request({5000, 30000});
  CHECK(kv_adjust_state(Chip::Kaveri, p, t, o, r, &s) == KvDpmStatus::Ok);
  CHECK(s.levels[0].sclk_10khz == 10000 && s.levels[1].sclk_10khz == 30000 && s.need_dfs_bypass && !s.video_running && !s.battery);
  CHECK(s.nb.dpm0_pg_lo == 2 && s.nb.dpm0_pg_hi == 2 && s.nb.dpmx_lo == 2 && s.nb.dpmx_hi == 2);
  CHECK(kv_adjust_state(Chip::Kabini, p, t, o, r, &s) == KvDpmStatus::Ok && s.nb.dpm0_pg_lo == 1 && s.nb.dpm0_pg_hi == 0 && s.nb.dpmx_lo == 1);
  KvPlatform no_nb = p;
  no_nb.nb_dpm_present = false;
  CHECK(kv_adjust_state(Chip::Kaveri, no_nb, t, o, r, &s) == KvDpmStatus::Ok && s.nb.dpm0_pg_lo == 3 && s.nb.dpm0_pg_hi == 0 && s.nb.dpmx_lo == 3);
  // Kaveri without force-high: 3, 2, 3, 2; each force-high cause.
  KvPlatform low_mem = p;
  low_mem.nb_pstate_memclk_10khz[3] = 90000;
  CHECK(kv_adjust_state(Chip::Kaveri, low_mem, t, o, r, &s) == KvDpmStatus::Ok && s.nb.dpm0_pg_lo == 3 && s.nb.dpm0_pg_hi == 2 && s.nb.dpmx_lo == 3);
  KvStateRequest video = r;
  video.dclk_10khz = 1;
  CHECK(kv_adjust_state(Chip::Kaveri, low_mem, t, o, video, &s) == KvDpmStatus::Ok && s.video_running && s.nb.dpm0_pg_lo == 2);
  KvStateRequest crtcs = r;
  crtcs.active_crtcs = 3;
  CHECK(kv_adjust_state(Chip::Kaveri, low_mem, t, o, crtcs, &s) == KvDpmStatus::Ok && s.nb.dpmx_lo == 2);
  KvDpmOptions ps3 = o;
  ps3.disable_nb_ps3_on_battery = true;
  CHECK(kv_adjust_state(Chip::Kaveri, low_mem, t, ps3, r, &s) == KvDpmStatus::Ok && s.nb.dpm0_pg_lo == 2);
  // Stable P-state: 75 % of 40000 = 30000, which is an entry; 75 % of a 39000 maximum (29250) snaps to 26600.
  KvDpmOptions stable = o;
  stable.stable_pstate = true;
  CHECK(kv_adjust_state(Chip::Kaveri, p, t, stable, request({20000, 40000}), &s) == KvDpmStatus::Ok && s.levels[0].sclk_10khz == 30000 &&
        s.levels[1].sclk_10khz == 40000);
  KvPlatform p39 = p;
  p39.sclk_mapping[2].sclk_10khz = 39000;
  CHECK(kv_adjust_state(Chip::Kaveri, p39, t, stable, request({20000}), &s) == KvDpmStatus::Ok && s.levels[0].sclk_10khz == 26600);
  // Below every entry: the 75 % value itself.
  KvPlatform tiny = p;
  tiny.sclk_mapping[2].sclk_10khz = 20000;
  CHECK(kv_adjust_state(Chip::Kaveri, tiny, t, stable, request({1000}), &s) == KvDpmStatus::Ok && s.levels[0].sclk_10khz == 15000);
  // VCE raises the floor to its engine clock and gives the encode clocks.
  KvStateRequest v = request({20000, 30000});
  v.vce_active = true;
  v.vce_state = 1;
  CHECK(kv_adjust_state(Chip::Kaveri, p, t, o, v, &s) == KvDpmStatus::Ok && s.levels[0].sclk_10khz == 35000 && s.levels[1].sclk_10khz == 35000 &&
        s.evclk_10khz == 45000 && s.ecclk_10khz == 45000 && s.video_running);
  // The high-voltage limit: a level whose VID is above it gets the clock of the highest entry within it.
  KvDpmOptions hv = o;
  hv.high_voltage_mv = 950;   // entries 0 (800) and 1 (900) are within; entry 1 is 26600
  KvStateRequest h = request({20000, 40000});
  h.levels[0].vddc_index = 216;   // 800 mV: kept
  h.levels[1].vddc_index = 200;   // 1200 mV: lowered
  CHECK(kv_adjust_state(Chip::Kaveri, p, t, hv, h, &s) == KvDpmStatus::Ok && s.levels[0].sclk_10khz == 20000 && s.levels[1].sclk_10khz == 26600);
  // Without the dependency table the index is a 2-bit one through the VID mapping.
  KvTables none;
  h.levels[0].vddc_index = 0;   // 800 mV
  h.levels[1].vddc_index = 3;   // 1300 mV
  CHECK(kv_adjust_state(Chip::Kaveri, p, none, hv, h, &s) == KvDpmStatus::Ok && s.levels[0].sclk_10khz == 20000 && s.levels[1].sclk_10khz == 20000);
  // Battery.
  KvStateRequest b = r;
  b.battery_ui_class = true;
  CHECK(kv_adjust_state(Chip::Kaveri, p, t, o, b, &s) == KvDpmStatus::Ok && s.battery);
  // Refusals leave the output alone.
  KvAdjustedState keep;
  keep.level_count = 77;
  CHECK(kv_adjust_state(Chip::Kaveri, p, t, o, KvStateRequest{}, &keep) == KvDpmStatus::BadState && keep.level_count == 77);
  KvStateRequest six;
  six.level_count = 6;
  CHECK(kv_adjust_state(Chip::Kaveri, p, t, o, six, &keep) == KvDpmStatus::BadState);
  v.vce_state = 2;
  CHECK(kv_adjust_state(Chip::Kaveri, p, t, o, v, &keep) == KvDpmStatus::BadState && keep.level_count == 77);

  // The valid range over random level tables and states.
  std::mt19937 random(11);
  for (uint32_t n = 0; n < 50000; ++n) {
    const uint32_t count = 1 + random() % 8;
    std::vector<uint32_t> clocks(count);
    uint32_t c = random() % 5000;
    for (uint32_t i = 0; i < count; ++i) clocks[i] = c += 1 + random() % 10000;
    KvGraphicsLevel levels[kKvGraphicsLevels];
    for (uint32_t i = 0; i < count; ++i) levels[i].sclk_10khz = clocks[i];
    KvAdjustedState st;
    st.level_count = 1 + random() % kKvMaxStateLevels;
    uint32_t sc = random() % 90000;
    for (uint32_t i = 0; i < st.level_count; ++i) st.levels[i].sclk_10khz = sc += random() % 5000;
    const KvValidRange got = kv_valid_range(ArrayView<const KvGraphicsLevel>(levels), count, st);
    const KvValidRange want = reference_range(clocks, st.levels[0].sclk_10khz, st.levels[st.level_count - 1].sclk_10khz);
    if (got.lowest != want.lowest || got.highest != want.highest || got.lowest > got.highest || got.highest >= count) {
      printf("FAILED valid range %u: got %u..%u want %u..%u\n", n, got.lowest, got.highest, want.lowest, want.highest);
      ++g_failed;
      break;
    }
  }
}

// The state the device asks for: the PowerPlay state of a UI class, else the boot state; at most kKvMaxStateLevels levels.
void test_state_from_powerplay() {
  static OpenedPowerPlay o;
  CHECK(o.open(kv_powerplay()));
  KvStateRequest r;
  CHECK(kv_state_from_powerplay(o.pp, kKvUiPerformance, &r) == KvDpmStatus::Ok);   // none: the boot state
  CHECK_EQ(r.level_count, 2u);
  CHECK(r.levels[0].sclk_10khz == 20000 && r.levels[0].vddc_index == 0);
  CHECK(r.levels[1].sclk_10khz == 30000 && r.levels[1].vddc_index == 1);
  CHECK(r.battery_ui_class);
  KvStateRequest b;
  CHECK(kv_state_from_powerplay(o.pp, kKvUiBattery, &b) == KvDpmStatus::Ok && b.level_count == 2 && b.battery_ui_class);
  // Not the boot state and not the class asked for: refused, and the output is left alone.
  std::vector<uint8_t> other = kv_powerplay();
  other[0xA0 - 4] = 0x03;   // balanced, not boot
  static OpenedPowerPlay o2;
  CHECK(o2.open(other));
  KvStateRequest untouched;
  untouched.level_count = 77;
  CHECK(kv_state_from_powerplay(o2.pp, kKvUiPerformance, &untouched) == KvDpmStatus::BadState);
  CHECK_EQ(untouched.level_count, 77u);
  CHECK(kv_state_from_powerplay(o2.pp, kKvUiBalanced, &untouched) == KvDpmStatus::Ok && !untouched.battery_ui_class);
  // A state naming a clock info past the table: BadTable.
  std::vector<uint8_t> bad = kv_powerplay();
  bad[0x62 - 4] = 0x7F;
  static OpenedPowerPlay o3;
  CHECK(o3.open(bad));
  CHECK(kv_state_from_powerplay(o3.pp, kKvUiPerformance, &r) == KvDpmStatus::BadTable);
  // Every truncation and bit flip: a result or a refusal, never more levels than kept.
  const std::vector<uint8_t> full = kv_powerplay();
  for (size_t bit = 0; bit < 0x70 * 8; ++bit) {
    std::vector<uint8_t> flipped = full;
    flipped[bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
    static OpenedPowerPlay of;
    if (!of.open(flipped)) continue;
    KvStateRequest f;
    const KvDpmStatus s = kv_state_from_powerplay(of.pp, kKvUiPerformance, &f);
    CHECK(s == KvDpmStatus::Ok || s == KvDpmStatus::BadTable || s == KvDpmStatus::BadState);
    CHECK(f.level_count <= kKvMaxStateLevels);
  }
}

void test_encode() {
  KvGraphicsLevel l;
  l.min_vdd_nb_mv = 0x01020304;
  l.sclk_10khz = 0x05060708;
  l.vid = 9; l.vid_offset = 10; l.at = 0x0B0C; l.power_throttle = 13; l.gnb_slow = 14; l.force_nb_ps1 = 15; l.sclk_did = 16;
  l.display_watermark = 17; l.enabled_for_activity = 18; l.enabled_for_throttle = 19; l.up_h = 20; l.down_h = 21; l.voltage_down_h = 22;
  l.deep_sleep_div_id = 23; l.clk_bypass_cntl = 24;
  uint8_t bytes[28];
  memset(bytes, 0xEE, sizeof(bytes));
  kv_encode_graphics_level(l, ByteView(bytes, 28));
  for (uint32_t i = 0; i < 24; ++i) CHECK_EQ(bytes[i], i + 1);
  for (uint32_t i = 24; i < 28; ++i) CHECK_EQ(bytes[i], 0);
}

void test_smc_ram() {
  Smu smu(Chip::Kaveri);
  CHECK_EQ(smu.smc.ram_limit(), 0x40000);
  uint32_t value = 0;
  CHECK(smu.smc.smu7_header_word(Smu7HeaderField::DpmTable, &value) == SmcStatus::Ok && value == kDpm);
  smu.gpu.smc_poke(0x1000, 0x11223344u);
  smu.gpu.smc_poke(0x1004, 0x55667788u);
  const uint8_t bytes[3] = {0xA1, 0xA2, 0xA3};
  CHECK(smu.smc.write_ram_bytes(0x1003, ConstByteView(bytes, 3)) == SmcStatus::Ok);
  CHECK_EQ(smu.gpu.smc_peek(0x1000), 0x112233A1u);
  CHECK_EQ(smu.gpu.smc_peek(0x1004), 0xA2A37788u);
  CHECK(smu.smc.write_ram_bytes(0x3FFFF, ConstByteView(bytes, 1)) == SmcStatus::Ok);
  CHECK_EQ(smu.gpu.smc_peek(0x3FFFC) & 0xFF, 0xA1);
  CHECK(smu.smc.write_ram_bytes(0x3FFFF, ConstByteView(bytes, 2)) == SmcStatus::BadAddress);
  CHECK(smu.smc.write_ram_bytes(0x40000, ConstByteView(bytes, 1)) == SmcStatus::BadAddress);
  CHECK(smu.smc.write_ram_bytes(0xFFFFFFFFu, ConstByteView(bytes, 1)) == SmcStatus::BadAddress);
  CHECK(smu.smc.write_ram_bytes(0x40000, ConstByteView()) == SmcStatus::Ok);
  // An APU keeps its RAM limit through a refused load.
  amdsitest::TestAllocator allocator;
  AmdSiFirmwareImage image(allocator);
  CHECK(smu.smc.load(image) == SmcStatus::NotPresent && smu.smc.ram_limit() == 0x40000);
  // A discrete part has no RAM before a load.
  Smu discrete(Chip::Bonaire);
  CHECK(discrete.smc.write_ram_bytes(0, ConstByteView(bytes, 1)) == SmcStatus::BadAddress);
}

// Four threads change states and force levels at once.
void test_threads() {
  Smu smu(Chip::Kaveri);
  Dividers dividers;
  AmdSiKvDpm dpm(smu.access, smu.smc, Chip::Kaveri, dividers, nullptr);
  CHECK(dpm.enable(platform(), tables(), kv_default_options(Chip::Kaveri, 0x1002)) == KvDpmStatus::Ok);
  smu.clear();
  constexpr uint32_t kThreads = 4, kRounds = 200;
  std::vector<uint32_t> ok(kThreads, 0);
  std::vector<std::thread> threads;
  for (uint32_t t = 0; t < kThreads; ++t) {
    threads.emplace_back([&dpm, &ok, t]() {
      for (uint32_t i = 0; i < kRounds; ++i) {
        if ((i + t) % 3 == 0) {
          ok[t] += dpm.force_level(static_cast<KvForcedLevel>(i % 3)) == KvDpmStatus::Ok;
        } else {
          KvStateRequest r = request({20000 + 1000 * ((i + t) % 20), 40000});
          ok[t] += dpm.set_power_state(r) == KvDpmStatus::Ok;
        }
      }
    });
  }
  for (std::thread& th : threads) th.join();
  for (uint32_t t = 0; t < kThreads; ++t) CHECK_EQ(ok[t], kRounds);
  // Each state change is Freeze, Unfreeze, SetEnabledMask (plus the first ACP mask and NB DPM): the log never interleaves two changes.
  const std::vector<uint32_t> m = smu.messages();
  bool ordered = true;
  for (size_t i = 0; i < m.size(); ++i) {
    if (m[i] == kFreeze) ordered &= i + 2 < m.size() && m[i + 1] == kUnfreeze && m[i + 2] == kSclkSetMask;
  }
  CHECK(ordered);
}

}  // namespace

int main() {
  test_conversions();
  test_platform();
  test_powerplay();
  test_state_from_powerplay();
  test_encode();
  test_smc_ram();
  test_enable();
  test_state_kabini();
  test_state_kaveri();
  test_force_kabini();
  test_late_enable_and_disable();
  test_thermal_range();
  test_adjust_and_range();
  test_threads();
  if (g_failed) {
    printf("AmdSiKvDpmTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdSiKvDpmTest: all passed\n");
  return 0;
}
