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

// Host test of the Kaveri / Kabini / Mullins legacy DPM (AmdFwKvDpm) against docs/Hardware/AMD/FirmwarePspSmu.md section 15.3.3 and the
// SMU7_Fusion layouts of SouthernSeaIslands.Smc.md section 4, with tests/FakeAmdFwSmc.hpp playing the SMC behind SMC_IND_INDEX_0 /
// _DATA_0 and the message mailbox: the platform parse with its defaults, checks and VID compaction (with every single-bit flip of its
// fields), the big-endian DPM table the enable sequence writes, the message orders of enable, state change, forced levels, multimedia
// gating and disable, every failure path, the read-backs, and several threads sharing one instance.
#include <stdio.h>
#include <string.h>
#include <thread>
#include <vector>
#include "FakeAmdFwSmc.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwKvDpm.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwRegisters.hpp"
#include "RegisterModel.hpp"

using namespace hardware::amd_fw;
using amd_fw_test::FakeAmdFwSmc;
using drivertest::FakeDriverTime;
using drivertest::RegisterModel;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

constexpr uint32_t kDpm = 0x30000;   // where the fake firmware header says the DPM table is

class Hooks final : public IKvDpmHooks {
 public:
  Optional<uint8_t> engine_post_divider(uint32_t clock) override {
    divider_calls.push_back(clock);
    if (clock == fail_clock) return Optional<uint8_t>();
    return Optional<uint8_t>(static_cast<uint8_t>(clock / 10000 + 1));
  }
  bool didt_update(uint32_t reg, uint32_t bits, bool set) override {
    didt.push_back({reg, bits, set});
    return !didt_fails;
  }
  void vce_clock_gating(bool gate) override { vce_cg.push_back(gate); }

  struct Didt {
    uint32_t reg, bits;
    bool set;
  };
  std::vector<uint32_t> divider_calls;
  std::vector<Didt> didt;
  std::vector<bool> vce_cg;
  uint32_t fail_clock = 0xFFFFFFFF;
  bool didt_fails = false;
};

ResolvedMailbox kv_mailbox() {
  ResolvedMailbox m;
  m.message = 4 * kv::kSmcMessage0;
  m.response = 4 * kv::kSmcResp0;
  m.arguments[0] = 4 * kv::kSmcMsgArg0;
  m.argument_count = 1;
  return m;
}

KvSystemInfoValues sysinfo() {
  KvSystemInfoValues v;
  v.content_revision = 8;
  v.boot_sclk = 30000;
  v.boot_uma_clock = 40000;
  v.boot_nb_voltage_index = 2;
  v.system_config = 1u << 3;   // NB DPM present
  v.gpu_cap_info = 0x10;       // DFS bypass
  const uint32_t mem[4] = {80000, 66600, 53300, 40000};
  for (uint32_t i = 0; i < 4; ++i) {
    v.nb_pstate_memory_clock[i] = mem[i];
    v.nb_pstate_nclk[i] = 100000 - i * 10000;
  }
  v.available_sclk[0] = {20000, 0, 80};
  v.available_sclk[1] = {30000, 1, 70};
  v.available_sclk[2] = {40000, 2, 60};
  v.available_sclk[3] = {62000, 3, 40};
  return v;
}

const KvClockVoltage kSclkTable[] = {{20000, 80}, {30000, 70}, {40000, 60}, {50000, 50}, {62000, 40}};
const KvUvdClockVoltage kUvdTable[] = {{20000, 15000, 100}, {40000, 30000, 90}};
const KvVceClockVoltage kVceTable[] = {{20000, 0, 100}, {30000, 0, 90}, {40000, 0, 80}};
const KvClockVoltage kSamuTable[] = {{20000, 100}};
const KvClockVoltage kAcpTable[] = {{10000, 110}, {20000, 100}};

KvTables tables() {
  KvTables t;
  t.vddc_on_sclk = ArrayView<const KvClockVoltage>(kSclkTable, 5);
  t.uvd = ArrayView<const KvUvdClockVoltage>(kUvdTable, 2);
  t.vce = ArrayView<const KvVceClockVoltage>(kVceTable, 3);
  t.samu = ArrayView<const KvClockVoltage>(kSamuTable, 1);
  t.acp = ArrayView<const KvClockVoltage>(kAcpTable, 2);
  return t;
}

// One machine: the register model, the SMC model with a firmware header, the mailbox, the SMC pair and the hooks.
struct Rig {
  RegisterModel mmio{"mmio", 0x10000};
  FakeDriverTime time;
  FakeAmdFwSmc fake{mmio, FakeAmdFwSmc::Layout{kv::kSmcIndIndex0, kv::kSmcIndData0, kv::kSmcIndAccessCntl, 1}};
  AmdFwSmc smc{mmio, kv_access_layout()};
  LegacyMailbox mailbox{mmio, time, kv_mailbox(), LegacyKind::Smu7Fusion, 100};
  Hooks hooks;
  uint32_t enabled_mask = 0x1F;   // what SCLKDPM_GetEnabledMask answers

  Rig() {
    fake.mem[0x20000 + 0x30] = 0x31000;   // SoftRegisters
    fake.mem[0x20000 + 0x34] = kDpm;      // DpmTable
    fake.on_message = [this](uint32_t message, uint32_t, uint32_t response) {
      if (message == kv::kMsgSCLKDPMGetEnabledMask) fake.mem[kKvSysconMsgArg0] = enabled_mask;
      return response;
    };
  }
  uint8_t byte(uint32_t address) const { return static_cast<uint8_t>(fake.load(address) >> (8 * (3 - (address & 3)))); }
  uint16_t be16(uint32_t address) const { return static_cast<uint16_t>((byte(address) << 8) | byte(address + 1)); }
  uint32_t be32(uint32_t address) const { return fake.load(address); }
  uint32_t level(uint32_t index, uint32_t field) const { return kDpm + kvdpm::kGraphicsLevel + index * kKvGraphicsLevelBytes + field; }
  void clear() {
    fake.messages.clear();
    fake.arguments.clear();
  }
};

KvPlatform platform() {
  KvPlatform p;
  CHECK(kv_parse_platform(sysinfo(), &p) == KvStatus::Ok);
  return p;
}

bool same(const std::vector<uint32_t>& got, std::initializer_list<uint32_t> want) {
  if (got.size() != want.size()) {
    printf("  messages:");
    for (uint32_t m : got) printf(" 0x%x", m);
    printf("\n");
    return false;
  }
  size_t i = 0;
  for (uint32_t w : want) {
    if (got[i++] != w) {
      printf("  message %zu = 0x%x, expected 0x%x\n", i - 1, got[i - 1], w);
      return false;
    }
  }
  return true;
}

// ------------------------------------------------------------------------------------------------------------------------------------------

void test_helpers() {
  CHECK_EQ(kv_vid_to_mv(0), 6200);
  CHECK_EQ(kv_vid_to_mv(80), 4200);
  CHECK_EQ(kv_vid_to_mv(248), 0);
  CHECK_EQ(kv_vid_to_mv(249), 0);
  CHECK_EQ(kv_vid_to_mv(255), 0);
  // Graphics bypass codes within 2 MHz (inclusive), 0 just outside.
  CHECK_EQ(kv_graphics_bypass_code(40000), 3);
  CHECK_EQ(kv_graphics_bypass_code(39800), 3);
  CHECK_EQ(kv_graphics_bypass_code(40200), 3);
  CHECK_EQ(kv_graphics_bypass_code(40201), 0);
  CHECK_EQ(kv_graphics_bypass_code(39799), 0);
  CHECK_EQ(kv_graphics_bypass_code(30000), 2);
  CHECK_EQ(kv_graphics_bypass_code(26600), 7);
  CHECK_EQ(kv_graphics_bypass_code(20000), 6);
  CHECK_EQ(kv_graphics_bypass_code(10000), 8);
  CHECK_EQ(kv_graphics_bypass_code(15000), 0);
  CHECK_EQ(kv_graphics_bypass_code(0), 0);
  CHECK_EQ(kv_graphics_bypass_code(0xFFFFFFFF), 0);
  CHECK_EQ(kv_media_bypass_code(20000), 7);
  CHECK_EQ(kv_media_bypass_code(15000), 6);
  CHECK_EQ(kv_media_bypass_code(26600), 0);
  CHECK_EQ(kv_media_bypass_code(10100), 8);
  // Deep sleep: the largest id <= 5 with sclk >> id >= 10000.
  CHECK_EQ(kv_deep_sleep_divider_id(9999, true), 0);
  CHECK_EQ(kv_deep_sleep_divider_id(10000, true), 0);
  CHECK_EQ(kv_deep_sleep_divider_id(20000, true), 1);
  CHECK_EQ(kv_deep_sleep_divider_id(39999, true), 1);
  CHECK_EQ(kv_deep_sleep_divider_id(40000, true), 2);
  CHECK_EQ(kv_deep_sleep_divider_id(320000, true), 5);
  CHECK_EQ(kv_deep_sleep_divider_id(1000000, true), 5);
  CHECK_EQ(kv_deep_sleep_divider_id(1000000, false), 0);
  CHECK(kv_nb_dpm_allowed(0x1002) && !kv_nb_dpm_allowed(0x1849));
  const KvCaps kaveri = kv_default_caps(Chip::Kaveri, 0x1849);
  CHECK(!kaveri.bapm && !kaveri.nb_dpm_allowed && kaveri.uvd_power_gating && kaveri.uvd_dpm && !kaveri.vce_power_gating && kaveri.cac);
  CHECK(!kaveri.sq_ramping && !kaveri.stable_pstate && kaveri.sclk_deep_sleep && kaveri.high_voltage_limit_mv == 0);
  CHECK(kv_default_caps(Chip::Kabini, 0).bapm && kv_default_caps(Chip::Mullins, 0).bapm && kv_default_caps(Chip::Mullins, 0).nb_dpm_allowed);
  // The level image: big-endian, 28 bytes.
  KvGraphicsLevel l;
  l.min_vdd_nb = 0x01020304;
  l.sclk = 0x0A0B0C0D;
  l.vid = 0x11;
  l.vid_offset = 0x12;
  l.activity_target = 0x1314;
  l.power_throttle = 0x15;
  l.gnb_slow = 0x16;
  l.force_nb_ps1 = 0x17;
  l.sclk_did = 0x18;
  l.display_watermark = 0x19;
  l.enabled_for_activity = 0x1A;
  l.enabled_for_throttle = 0x1B;
  l.up_h = 0x1C;
  l.down_h = 0x1D;
  l.voltage_down_h = 0x1E;
  l.deep_sleep_div_id = 0x1F;
  l.clk_bypass_cntl = 0x20;
  uint8_t image[28];
  memset(image, 0xEE, sizeof(image));
  kv_encode_graphics_level(l, ByteView(image, sizeof(image)));
  const uint8_t want[28] = {1, 2, 3, 4, 0xA, 0xB, 0xC, 0xD, 0x11, 0x12, 0x13, 0x14, 0x15, 0x16, 0x17, 0x18,
                            0x19, 0x1A, 0x1B, 0x1C, 0x1D, 0x1E, 0x1F, 0x20, 0, 0, 0, 0};
  CHECK(memcmp(image, want, 28) == 0);
}

void test_platform() {
  KvPlatform p = platform();
  CHECK(p.boot_sclk == 30000 && p.boot_uma_clock == 40000 && p.boot_nb_voltage_index == 2);
  CHECK(p.htc_temperature_limit == 203 && p.htc_hysteresis == 5);   // 0 means the defaults
  CHECK(p.nb_dpm_present && p.dfs_bypass_allowed);
  CHECK(p.nb_pstate_memory_clock[3] == 40000 && p.nb_pstate_nclk[1] == 90000);
  CHECK_EQ(p.sclk_map_count, 4);
  CHECK(p.sclk_map[0].sclk == 20000 && p.sclk_map[3].sclk == 62000 && p.sclk_map[3].vid_2bit == 3);
  CHECK_EQ(p.vid_map_count, 4);
  CHECK(p.vid_map[1].vid_2bit == 1 && p.vid_map[1].vid_7bit == 70);

  KvSystemInfoValues v = sysinfo();
  v.content_revision = 7;
  CHECK(kv_parse_platform(v, &p) == KvStatus::BadPlatform);
  v = sysinfo();
  v.htc_temperature_limit = 100;
  v.htc_hysteresis = 100;
  CHECK(kv_parse_platform(v, &p) == KvStatus::BadPlatform);   // the limit must be above the hysteresis
  v.htc_hysteresis = 10;
  CHECK(kv_parse_platform(v, &p) == KvStatus::Ok && p.htc_temperature_limit == 100 && p.htc_hysteresis == 10);
  v = sysinfo();
  v.htc_hysteresis = 210;   // above the 203 default
  CHECK(kv_parse_platform(v, &p) == KvStatus::BadPlatform);
  v = sysinfo();
  v.available_sclk[2].voltage_index = 4;
  CHECK(kv_parse_platform(v, &p) == KvStatus::BadPlatform);
  v = sysinfo();
  v.system_config = 0;
  v.gpu_cap_info = ~0x10u;
  CHECK(kv_parse_platform(v, &p) == KvStatus::Ok && !p.nb_dpm_present && !p.dfs_bypass_allowed);

  // Strictly increasing clocks: a repeat, a lower clock and a zero are left out of the SCLK map.
  v = sysinfo();
  v.available_sclk[0] = {30000, 1, 70};
  v.available_sclk[1] = {30000, 1, 70};
  v.available_sclk[2] = {0, 0, 0};
  v.available_sclk[3] = {20000, 3, 40};
  v.available_sclk[4] = {50000, 3, 40};
  CHECK(kv_parse_platform(v, &p) == KvStatus::Ok);
  CHECK(p.sclk_map_count == 2 && p.sclk_map[0].sclk == 30000 && p.sclk_map[1].sclk == 50000);
  // VID map compacted: indices 1 and 3 only, no holes.
  CHECK(p.vid_map_count == 2 && p.vid_map[0].vid_2bit == 1 && p.vid_map[0].vid_7bit == 70 && p.vid_map[1].vid_2bit == 3);
  // An index whose VID is 0 leaves a hole that is compacted away.
  v = sysinfo();
  v.available_sclk[1].voltage_id = 0;
  CHECK(kv_parse_platform(v, &p) == KvStatus::Ok && p.vid_map_count == 3 && p.vid_map[1].vid_2bit == 2 && p.vid_map[2].vid_2bit == 3);

  // Every single-bit flip of every field: the parse either refuses or produces a table that respects its bounds.
  uint8_t raw[sizeof(KvSystemInfoValues)];
  const KvSystemInfoValues good = sysinfo();
  memcpy(raw, &good, sizeof(raw));
  for (uint32_t bit = 0; bit < sizeof(raw) * 8; ++bit) {
    uint8_t flipped[sizeof(raw)];
    memcpy(flipped, raw, sizeof(raw));
    flipped[bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
    KvSystemInfoValues f;
    memcpy(&f, flipped, sizeof(f));
    KvPlatform out;
    if (kv_parse_platform(f, &out) != KvStatus::Ok) continue;
    CHECK(out.sclk_map_count <= kKvMaxMappingEntries && out.vid_map_count <= kKvMaxVidEntries);
    CHECK(out.htc_temperature_limit > out.htc_hysteresis);
    for (uint32_t i = 1; i < out.sclk_map_count; ++i) CHECK(out.sclk_map[i].sclk > out.sclk_map[i - 1].sclk);
    for (uint32_t i = 0; i < out.vid_map_count; ++i) CHECK(out.vid_map[i].vid_2bit < 4 && out.vid_map[i].vid_7bit != 0);
  }
}

void test_vid_conversions() {
  Rig rig;
  AmdFwKvDpm dpm(rig.smc, rig.mailbox, rig.hooks, Chip::Kaveri, platform(), kv_default_caps(Chip::Kaveri, 0));
  // Without the VDDC-on-SCLK table: through the VID map, the last entry when the index is not listed.
  CHECK_EQ(dpm.vid2_to_mv(1), kv_vid_to_mv(70));
  CHECK_EQ(dpm.vid7_to_vid2(60), 2);
  CHECK_EQ(dpm.vid7_to_vid2(99), 3);   // not listed: the last entry
  CHECK(dpm.set_tables(tables()) == KvStatus::Ok);
  // With it: the entry at the 2-bit index, the last entry beyond the table.
  CHECK_EQ(dpm.vid2_to_mv(1), kv_vid_to_mv(70));
  CHECK_EQ(dpm.vid2_to_mv(3), kv_vid_to_mv(50));
  KvTables small;
  const KvClockVoltage two[] = {{20000, 80}, {30000, 66}};
  small.vddc_on_sclk = ArrayView<const KvClockVoltage>(two, 2);
  CHECK(dpm.set_tables(small) == KvStatus::Ok);
  CHECK_EQ(dpm.vid2_to_mv(3), kv_vid_to_mv(66));
  // More than eight entries in any table.
  KvClockVoltage nine[9] = {};
  KvTables big = tables();
  big.samu = ArrayView<const KvClockVoltage>(nine, 9);
  CHECK(dpm.set_tables(big) == KvStatus::BadTable);
  big = tables();
  big.vddc_on_sclk = ArrayView<const KvClockVoltage>(nine, 9);
  CHECK(dpm.set_tables(big) == KvStatus::BadTable);
}

void test_enable_kaveri() {
  Rig rig;
  KvCaps caps = kv_default_caps(Chip::Kaveri, 0);
  caps.sq_ramping = true;
  caps.tcp_ramping = true;
  AmdFwKvDpm dpm(rig.smc, rig.mailbox, rig.hooks, Chip::Kaveri, platform(), caps);
  CHECK(dpm.set_tables(tables()) == KvStatus::Ok);
  rig.fake.mem[kvsmc::kSclkPwrmgtCntl] = kvsmc::kResetSclkCnt | kvsmc::kResetBusyCnt | 1u;
  CHECK(dpm.set_power_state(KvPowerState{}, KvContext{}) == KvStatus::BadState);
  KvPowerState one;
  one.level_count = 1;
  one.sclk[0] = 20000;
  CHECK(dpm.set_power_state(one, KvContext{}) == KvStatus::NotEnabled);
  CHECK(dpm.force_level(KvForcedLevel::High) == KvStatus::NotEnabled);
  CHECK(dpm.set_uvd_gated(true) == KvStatus::NotEnabled);
  CHECK(dpm.disable() == KvStatus::NotEnabled);
  rig.clear();

  CHECK(dpm.enable() == KvStatus::Ok);
  CHECK_EQ(dpm.dpm_table_address(), kDpm);
  // Graphics levels from the five VDDC-on-SCLK entries.
  CHECK_EQ(dpm.graphics_level_count(), 5);
  CHECK_EQ(rig.byte(kDpm + kvdpm::kGraphicsDpmLevelCount), 5);
  CHECK_EQ(dpm.boot_level(), 1);   // the level at the VBIOS boot SCLK (30000)
  const uint32_t clocks[5] = {20000, 30000, 40000, 50000, 62000};
  const uint8_t bypass[5] = {6, 2, 3, 0, 0};
  for (uint32_t i = 0; i < 5; ++i) {
    CHECK_EQ(rig.be32(rig.level(i, 4)), clocks[i]);
    CHECK_EQ(rig.byte(rig.level(i, 0xF)), clocks[i] / 10000 + 1);   // SclkDid from the hook
    CHECK_EQ(rig.be16(rig.level(i, 0xA)), 30);                     // AT
    CHECK_EQ(rig.byte(rig.level(i, 0x12)), 1);                     // EnabledForThrottle
    CHECK_EQ(rig.byte(rig.level(i, 0x15)), 0);                     // VoltageDownH
    CHECK_EQ(rig.byte(rig.level(i, 0x17)), bypass[i]);             // ClkBypassCntl
    CHECK_EQ(rig.byte(rig.level(i, 0x11)), i == 1 ? 1 : 0);        // EnabledForActivity: the boot level only
  }
  // MinVddNb: the entry's VID back to its 2-bit index (80 -> 0, 70 -> 1, 60 -> 2, 50 -> not mapped -> 3, 40 -> 3), then the voltage of
  // the table entry at that index.
  CHECK_EQ(rig.be32(rig.level(0, 0)), kv_vid_to_mv(80));
  CHECK_EQ(rig.be32(rig.level(1, 0)), kv_vid_to_mv(70));
  CHECK_EQ(rig.be32(rig.level(2, 0)), kv_vid_to_mv(60));
  CHECK_EQ(rig.be32(rig.level(3, 0)), kv_vid_to_mv(50));
  CHECK_EQ(rig.be32(rig.level(4, 0)), kv_vid_to_mv(50));
  for (uint32_t i = 5; i < 8; ++i) CHECK_EQ(rig.be32(rig.level(i, 4)), 0);   // the empty slots are written as zeros
  // The divider is asked for each graphics clock, then UVD (VCLK, DCLK per level), VCE, SAMU, ACP.
  CHECK(rig.hooks.divider_calls.size() == 5 + 4 + 3 + 1 + 2);
  // UVD levels.
  const uint32_t uvd = kDpm + kvdpm::kUvdLevel;
  CHECK_EQ(rig.byte(kDpm + kvdpm::kUvdLevelCount), 2);
  CHECK_EQ(rig.byte(kDpm + kvdpm::kUvdInterval), 1);
  CHECK_EQ(rig.be32(uvd + 0), 20000);
  CHECK_EQ(rig.be32(uvd + 4), 15000);
  CHECK_EQ(rig.be16(uvd + 8), kv_vid_to_mv(100));
  CHECK_EQ(rig.byte(uvd + 0xA), 3);    // VclkDivider (20000 / 10000 + 1)
  CHECK_EQ(rig.byte(uvd + 0xB), 2);    // DclkDivider
  CHECK_EQ(rig.byte(uvd + 0xC), 7);    // VClkBypassCntl (media 20000)
  CHECK_EQ(rig.byte(uvd + 0xD), 6);    // DClkBypassCntl (media 15000)
  CHECK_EQ(rig.be32(uvd + 16 + 4), 30000);
  CHECK_EQ(rig.byte(uvd + 16 + 0xC), 3);
  CHECK_EQ(rig.byte(uvd + 16 + 0xD), 2);
  // VCE, SAMU, ACP levels (12 bytes each), counts and intervals.
  const uint32_t vce = kDpm + kvdpm::kVceLevel;
  CHECK_EQ(rig.byte(kDpm + kvdpm::kVceLevelCount), 3);
  CHECK_EQ(rig.be32(vce + 12 * 2), 40000);
  CHECK_EQ(rig.be16(vce + 12 * 2 + 4), kv_vid_to_mv(80));
  CHECK_EQ(rig.byte(vce + 12 * 2 + 6), 5);
  CHECK_EQ(rig.byte(vce + 12 * 2 + 7), 3);
  CHECK_EQ(rig.byte(kDpm + kvdpm::kSamuLevelCount), 1);
  CHECK_EQ(rig.be32(kDpm + kvdpm::kSamuLevel), 20000);
  CHECK_EQ(rig.byte(kDpm + kvdpm::kSamuLevel + 7), 7);
  CHECK_EQ(rig.byte(kDpm + kvdpm::kAcpLevelCount), 2);
  CHECK_EQ(rig.be32(kDpm + kvdpm::kAcpLevel), 10000);
  CHECK_EQ(rig.byte(kDpm + kvdpm::kAcpLevel + 7), 0);   // ACP has no bypass
  for (uint32_t off : {kvdpm::kVceInterval, kvdpm::kSamuInterval, kvdpm::kAcpInterval}) CHECK_EQ(rig.byte(kDpm + off), 1);
  // Registers.
  CHECK_EQ(rig.fake.load(kvsmc::kCgFreqTranVoting0), 0x3FFFC100);
  CHECK_EQ(rig.fake.load(kvsmc::kSclkPwrmgtCntl), kvsmc::kDynamicPmEn | 1u);   // reset bits cleared, other bits kept
  CHECK_EQ(rig.fake.load(kvsmc::kGeneralPwrmgt) & 1, 1);
  // GraphicsBootLevel, GraphicsInterval, GraphicsThermThrottleEnable, GraphicsVoltageChangeEnable.
  CHECK_EQ(rig.be32(kDpm + kvdpm::kGraphicsBootLevel), 0x01010101);
  // No FPS cap: the FPS fields are left alone.
  CHECK_EQ(rig.be16(kDpm + kvdpm::kFpsHighT), 0);
  // DIDT for the two ramping capabilities, then the messages.
  CHECK(rig.hooks.didt.size() == 2 && rig.hooks.didt[0].reg == kDidtSqCtrl0 && rig.hooks.didt[1].reg == kDidtTcpCtrl0 &&
        rig.hooks.didt[0].set && rig.hooks.didt[0].bits == kDidtCtrlEn);
  CHECK(same(rig.fake.messages, {kv::kMsgEnableULV, kv::kMsgDPMEnable, kv::kMsgEnableCac, kv::kMsgDisableBAPM}));
  CHECK(dpm.enabled());
}

void test_enable_variants() {
  {
    // Without the dependency table: the levels come from the SCLK map, the voltage from the VID map. FPS cap, no CAC, no throttling,
    // no DFS bypass, and a boot SCLK no level has (level 0).
    Rig rig;
    KvSystemInfoValues v = sysinfo();
    v.gpu_cap_info = 0;
    v.boot_sclk = 12345;
    KvPlatform p;
    CHECK(kv_parse_platform(v, &p) == KvStatus::Ok);
    KvCaps caps = kv_default_caps(Chip::Kabini, 0);
    caps.fps_cap = true;
    caps.cac = false;
    caps.auto_thermal_throttling = false;
    AmdFwKvDpm dpm(rig.smc, rig.mailbox, rig.hooks, Chip::Kabini, p, caps);
    CHECK(dpm.enable() == KvStatus::Ok);
    CHECK_EQ(dpm.graphics_level_count(), 4);
    CHECK_EQ(dpm.boot_level(), 0);
    CHECK_EQ(rig.be32(rig.level(3, 4)), 62000);
    CHECK_EQ(rig.be32(rig.level(1, 0)), kv_vid_to_mv(70));
    CHECK_EQ(rig.byte(rig.level(0, 0x17)), 0);
    CHECK_EQ(rig.be16(kDpm + kvdpm::kFpsHighT), 45);
    CHECK_EQ(rig.be16(kDpm + kvdpm::kFpsLowT), 30);
    CHECK_EQ(rig.be32(kDpm + kvdpm::kGraphicsBootLevel), 0x00010001);
    CHECK_EQ(rig.byte(kDpm + kvdpm::kUvdLevelCount), 0);   // empty tables are not written
    CHECK(rig.hooks.didt.empty());
    CHECK(same(rig.fake.messages, {kv::kMsgEnableULV, kv::kMsgDPMEnable, kv::kMsgDisableBAPM}));
  }
  {
    // The high-voltage limit stops the graphics, UVD, VCE and SAMU levels at the first entry above it; ACP takes every entry.
    Rig rig;
    KvCaps caps = kv_default_caps(Chip::Kaveri, 0);
    caps.high_voltage_limit_mv = kv_vid_to_mv(70);   // 4450: VIDs 70 and above are within
    AmdFwKvDpm dpm(rig.smc, rig.mailbox, rig.hooks, Chip::Kaveri, platform(), caps);
    CHECK(dpm.set_tables(tables()) == KvStatus::Ok);
    CHECK(dpm.enable() == KvStatus::Ok);
    CHECK_EQ(dpm.graphics_level_count(), 2);
    CHECK_EQ(dpm.media_level_count(0), 2);   // UVD VIDs 100, 90
    CHECK_EQ(dpm.media_level_count(1), 3);   // VCE VIDs 100, 90, 80: all within
    CHECK_EQ(dpm.media_level_count(2), 1);
    CHECK_EQ(dpm.media_level_count(3), 2);
    CHECK_EQ(rig.byte(kDpm + kvdpm::kGraphicsDpmLevelCount), 2);
  }
}

void test_enable_failures() {
  {
    Rig rig;   // no level at all
    KvSystemInfoValues v = sysinfo();
    for (KvAvailableSclk& e : v.available_sclk) e = KvAvailableSclk{};
    KvPlatform p;
    CHECK(kv_parse_platform(v, &p) == KvStatus::Ok);
    AmdFwKvDpm dpm(rig.smc, rig.mailbox, rig.hooks, Chip::Kaveri, p, kv_default_caps(Chip::Kaveri, 0));
    CHECK(dpm.enable() == KvStatus::BadTable);
    CHECK(rig.fake.messages.empty() && !dpm.enabled());
  }
  {
    Rig rig;   // the post-divider query fails on a graphics level, then on a UVD DCLK
    AmdFwKvDpm dpm(rig.smc, rig.mailbox, rig.hooks, Chip::Kaveri, platform(), kv_default_caps(Chip::Kaveri, 0));
    CHECK(dpm.set_tables(tables()) == KvStatus::Ok);
    rig.hooks.fail_clock = 40000;
    CHECK(dpm.enable() == KvStatus::NoDivider);
    rig.hooks.fail_clock = 15000;
    CHECK(dpm.enable() == KvStatus::NoDivider);
    CHECK(rig.fake.messages.empty() && !dpm.enabled());
  }
  {
    Rig rig;   // a DPM table the RAM cannot hold
    rig.fake.mem[0x20034] = 0x40000 - 100;
    AmdFwKvDpm dpm(rig.smc, rig.mailbox, rig.hooks, Chip::Kaveri, platform(), kv_default_caps(Chip::Kaveri, 0));
    CHECK(dpm.enable() == KvStatus::SmcAccess);
    rig.fake.mem[0x20034] = 0xFFFFFF00;
    CHECK(dpm.enable() == KvStatus::SmcAccess);
  }
  {
    Rig rig;   // every message fails in turn
    for (uint32_t failing : {kv::kMsgEnableULV, kv::kMsgDPMEnable, kv::kMsgEnableCac, kv::kMsgDisableBAPM}) {
      rig.fake.on_message = [failing](uint32_t m, uint32_t, uint32_t r) { return m == failing ? 0xFFu : r; };
      AmdFwKvDpm dpm(rig.smc, rig.mailbox, rig.hooks, Chip::Kaveri, platform(), kv_default_caps(Chip::Kaveri, 0));
      CHECK(dpm.enable() == KvStatus::MessageFailed);
      CHECK_EQ(dpm.failed_message(), failing);
      CHECK(dpm.failed_status() == SmuStatus::Failed && !dpm.enabled());
    }
  }
  {
    Rig rig;   // a DIDT hook failure
    KvCaps caps = kv_default_caps(Chip::Kaveri, 0);
    caps.db_ramping = true;
    rig.hooks.didt_fails = true;
    AmdFwKvDpm dpm(rig.smc, rig.mailbox, rig.hooks, Chip::Kaveri, platform(), caps);
    CHECK(dpm.enable() == KvStatus::HookFailed);
    CHECK(rig.hooks.didt.size() == 1 && rig.hooks.didt[0].reg == kDidtDbCtrl0);
  }
}

KvPowerState state_of(std::initializer_list<uint32_t> clocks) {
  KvPowerState s;
  for (uint32_t c : clocks) s.sclk[s.level_count++] = c;
  return s;
}

void test_state_kabini() {
  Rig rig;
  KvCaps caps = kv_default_caps(Chip::Kabini, 0);
  AmdFwKvDpm dpm(rig.smc, rig.mailbox, rig.hooks, Chip::Kabini, platform(), caps);
  CHECK(dpm.set_tables(tables()) == KvStatus::Ok);
  CHECK(dpm.enable() == KvStatus::Ok);
  rig.clear();
  rig.enabled_mask = 0x0C;   // levels 2 and 3 enabled: lowest bit 2
  KvContext ctx;
  ctx.ac_power = true;
  CHECK(dpm.set_power_state(state_of({30000, 50000}), ctx) == KvStatus::Ok);
  CHECK(dpm.lowest_valid() == 1 && dpm.highest_valid() == 3);
  CHECK(same(rig.fake.messages, {kv::kMsgEnableBAPM, kv::kMsgSCLKDPMGetEnabledMask, kv::kMsgDPMForceState, kv::kMsgNoForcedLevel,
                                 kv::kMsgSCLKDPMSetEnabledMask, kv::kMsgSCLKDPMGetEnabledMask, kv::kMsgDPMForceState,
                                 kv::kMsgNoForcedLevel}));
  CHECK_EQ(rig.fake.arguments[2], 2);       // forced to the lowest enabled level
  CHECK_EQ(rig.fake.arguments[4], 0x0E);    // levels 1..3
  // Levels in SMC RAM: activity on 1..3, watermark on 3, deep sleep per clock, GnbSlow: NB DPM present, mclk 80000 >= 40000 (NB PS3):
  // force high, so 0 on the valid levels.
  for (uint32_t i = 0; i < 5; ++i) {
    CHECK_EQ(rig.byte(rig.level(i, 0x11)), (i >= 1 && i <= 3) ? 1 : 0);
  }
  CHECK_EQ(rig.byte(rig.level(3, 0x10)), 1);
  CHECK_EQ(rig.byte(rig.level(2, 0x10)), 0);
  CHECK_EQ(rig.byte(rig.level(1, 0x16)), 1);   // 30000 >> 1 >= 10000
  CHECK_EQ(rig.byte(rig.level(3, 0x16)), 2);   // 50000 >> 2 = 12500
  CHECK_EQ(rig.byte(rig.level(1, 0xD)), 0);
  CHECK_EQ(rig.byte(rig.level(3, 0xD)), 0);
  // DFS bypass: the boot level's code was written into its slot.
  CHECK_EQ(rig.byte(rig.level(1, 0x17)), 2);
  CHECK_EQ(dpm.nb_dpm_config(), 0x00010001u);   // computed, not written
  CHECK(rig.fake.load(kvsmc::kNbDpmConfig1) == 0);
  // Kabini never sends NBDPM_Enable; on battery BAPM goes off.
  rig.clear();
  KvPowerState low = state_of({20000});
  low.battery = true;
  ctx.ac_power = false;
  CHECK(dpm.set_power_state(low, ctx) == KvStatus::Ok);
  CHECK(rig.fake.messages[0] == kv::kMsgDisableBAPM);
  for (uint32_t m : rig.fake.messages) CHECK(m != kv::kMsgNBDPMEnable);
  CHECK(dpm.lowest_valid() == 0 && dpm.highest_valid() == 0);

  // Not force-high (mclk below NB PS3, fewer than three displays, no video): GnbSlow 0 on levels 1 to 4, ForceNbPs1 on level 0 on battery.
  Rig rig2;
  KvSystemInfoValues v = sysinfo();
  v.nb_pstate_memory_clock[3] = 90000;
  KvPlatform p;
  CHECK(kv_parse_platform(v, &p) == KvStatus::Ok);
  AmdFwKvDpm dpm2(rig2.smc, rig2.mailbox, rig2.hooks, Chip::Mullins, p, kv_default_caps(Chip::Mullins, 0));
  CHECK(dpm2.set_tables(tables()) == KvStatus::Ok);
  CHECK(dpm2.enable() == KvStatus::Ok);
  rig2.clear();
  KvPowerState s = state_of({20000, 62000});
  s.battery = true;
  CHECK(dpm2.set_power_state(s, KvContext{}) == KvStatus::Ok);
  CHECK_EQ(rig2.byte(rig2.level(0, 0xE)), 1);
  CHECK_EQ(rig2.byte(rig2.level(0, 0xD)), 1);
  for (uint32_t i = 1; i <= 4; ++i) CHECK_EQ(rig2.byte(rig2.level(i, 0xD)), 0);
  // Mullins turns NB DPM on once.
  CHECK(rig2.fake.messages.back() == kv::kMsgNBDPMEnable && dpm2.nb_dpm_enabled());
  rig2.clear();
  CHECK(dpm2.set_power_state(s, KvContext{}) == KvStatus::Ok);
  for (uint32_t m : rig2.fake.messages) CHECK(m != kv::kMsgNBDPMEnable);
  // Three displays: force high, GnbSlow 0 on every valid level, ForceNbPs1 stays 0.
  KvContext three;
  three.active_displays = 3;
  CHECK(dpm2.set_power_state(s, three) == KvStatus::Ok);
  CHECK_EQ(rig2.byte(rig2.level(0, 0xE)), 0);
  CHECK_EQ(rig2.byte(rig2.level(0, 0xD)), 0);
  // An empty enabled mask forces level 0.
  rig2.enabled_mask = 0;
  rig2.clear();
  CHECK(dpm2.force_level(KvForcedLevel::Low) == KvStatus::Ok);
  CHECK(same(rig2.fake.messages, {kv::kMsgSCLKDPMGetEnabledMask, kv::kMsgDPMForceState}) && rig2.fake.arguments[1] == 0);
  rig2.enabled_mask = 0x16;
  rig2.clear();
  CHECK(dpm2.force_level(KvForcedLevel::High) == KvStatus::Ok);
  CHECK(rig2.fake.arguments[1] == 4);
  rig2.clear();
  CHECK(dpm2.force_level(KvForcedLevel::Auto) == KvStatus::Ok);
  CHECK(same(rig2.fake.messages, {kv::kMsgNoForcedLevel}));
}

void test_state_kaveri() {
  Rig rig;
  KvCaps caps = kv_default_caps(Chip::Kaveri, 0);
  caps.low_sclk_interrupt = true;
  AmdFwKvDpm dpm(rig.smc, rig.mailbox, rig.hooks, Chip::Kaveri, platform(), caps);
  CHECK(dpm.set_tables(tables()) == KvStatus::Ok);
  CHECK(dpm.enable() == KvStatus::Ok);
  rig.clear();
  KvContext ctx;
  ctx.low_sclk_interrupt_t = 0x12345678;
  CHECK(dpm.set_power_state(state_of({20000, 40000}), ctx) == KvStatus::Ok);
  CHECK(dpm.lowest_valid() == 0 && dpm.highest_valid() == 2);
  // Kaveri has no BAPM by default: freeze, upload, NB_DPM_CONFIG_1, unfreeze, mask; the ACP boot level once; NB DPM on.
  CHECK(same(rig.fake.messages, {kv::kMsgSCLKDPMFreezeLevel, kv::kMsgSCLKDPMUnfreezeLevel, kv::kMsgSCLKDPMSetEnabledMask,
                                 kv::kMsgACPDPMSetEnabledMask, kv::kMsgNBDPMEnable}));
  CHECK_EQ(rig.fake.arguments[2], 0x07);
  CHECK_EQ(rig.fake.arguments[3], 1);
  // mclk 80000 >= NB PS3 40000: force high: 2, 2, 2, 2.
  CHECK_EQ(rig.fake.load(kvsmc::kNbDpmConfig1), 0x02020202);
  CHECK_EQ(rig.be32(kDpm + kvdpm::kLowSclkInterruptT), 0x12345678);
  // Kaveri leaves EnabledForActivity alone (the mask message selects the levels).
  CHECK_EQ(rig.byte(rig.level(0, 0x11)), 0);
  CHECK_EQ(rig.byte(rig.level(1, 0x11)), 1);
  // The second change sends no ACP mask and no NB DPM enable.
  rig.clear();
  CHECK(dpm.set_power_state(state_of({20000, 40000}), ctx) == KvStatus::Ok);
  CHECK(same(rig.fake.messages, {kv::kMsgSCLKDPMFreezeLevel, kv::kMsgSCLKDPMUnfreezeLevel, kv::kMsgSCLKDPMSetEnabledMask}));

  // Not force-high, on battery: 3, 2, 3, 2; the lowest valid level gets UpH 0x28, GnbSlow 0, ForceNbPs1 (more than one level valid).
  Rig rig2;
  KvSystemInfoValues v = sysinfo();
  v.nb_pstate_memory_clock[3] = 90000;
  KvPlatform p;
  CHECK(kv_parse_platform(v, &p) == KvStatus::Ok);
  AmdFwKvDpm dpm2(rig2.smc, rig2.mailbox, rig2.hooks, Chip::Kaveri, p, kv_default_caps(Chip::Kaveri, 0));
  CHECK(dpm2.set_tables(tables()) == KvStatus::Ok);
  CHECK(dpm2.enable() == KvStatus::Ok);
  KvPowerState s = state_of({30000, 50000});
  s.battery = true;
  CHECK(dpm2.set_power_state(s, KvContext{}) == KvStatus::Ok);
  CHECK_EQ(rig2.fake.load(kvsmc::kNbDpmConfig1), 0x02030203);
  CHECK_EQ(rig2.byte(rig2.level(1, 0x13)), 0x28);
  CHECK_EQ(rig2.byte(rig2.level(1, 0xD)), 0);
  CHECK_EQ(rig2.byte(rig2.level(1, 0xE)), 1);
  CHECK_EQ(rig2.byte(rig2.level(2, 0xD)), 1);
  // One valid level: no ForceNbPs1.
  KvPowerState one = state_of({30000});
  one.battery = true;
  CHECK(dpm2.set_power_state(one, KvContext{}) == KvStatus::Ok);
  CHECK_EQ(rig2.byte(rig2.level(1, 0xE)), 0);
  // Video (UVD clocks) makes it force-high.
  KvPowerState video = state_of({30000});
  video.vclk = 20000;
  CHECK(dpm2.set_power_state(video, KvContext{}) == KvStatus::Ok);
  CHECK_EQ(rig2.fake.load(kvsmc::kNbDpmConfig1), 0x02020202);
  // Forced levels on Kaveri use the enabled mask.
  rig2.enabled_mask = 0x0A;
  rig2.clear();
  CHECK(dpm2.force_level(KvForcedLevel::High) == KvStatus::Ok);
  CHECK(same(rig2.fake.messages, {kv::kMsgSCLKDPMGetEnabledMask, kv::kMsgSCLKDPMSetEnabledMask}) && rig2.fake.arguments[1] == 0x08);
  rig2.clear();
  CHECK(dpm2.force_level(KvForcedLevel::Low) == KvStatus::Ok);
  CHECK(rig2.fake.arguments[1] == 0x02);
  rig2.clear();
  CHECK(dpm2.force_level(KvForcedLevel::Auto) == KvStatus::Ok);
  CHECK(same(rig2.fake.messages, {kv::kMsgSCLKDPMSetEnabledMask}) && rig2.fake.arguments[0] == 0x02);   // valid range: level 1 only

  // Without NB DPM present the config is 3, 0, 3, 0 and not written.
  Rig rig3;
  v = sysinfo();
  v.system_config = 0;
  CHECK(kv_parse_platform(v, &p) == KvStatus::Ok);
  AmdFwKvDpm dpm3(rig3.smc, rig3.mailbox, rig3.hooks, Chip::Kaveri, p, kv_default_caps(Chip::Kaveri, 0x1849));
  CHECK(dpm3.set_tables(tables()) == KvStatus::Ok);
  CHECK(dpm3.enable() == KvStatus::Ok);
  rig3.clear();
  CHECK(dpm3.set_power_state(state_of({20000}), KvContext{}) == KvStatus::Ok);
  CHECK_EQ(dpm3.nb_dpm_config(), 0x00030003);
  CHECK(rig3.fake.load(kvsmc::kNbDpmConfig1) == 0);
  for (uint32_t m : rig3.fake.messages) CHECK(m != kv::kMsgNBDPMEnable);   // not allowed on this board
}

void test_valid_range() {
  Rig rig;
  AmdFwKvDpm dpm(rig.smc, rig.mailbox, rig.hooks, Chip::Kaveri, platform(), kv_default_caps(Chip::Kaveri, 0));
  CHECK(dpm.set_tables(tables()) == KvStatus::Ok);   // levels 20000 30000 40000 50000 62000
  CHECK(dpm.enable() == KvStatus::Ok);
  // Between two levels: lowest = first >= 35000 (2), highest = last <= 36000 (1): inverted; 35000 - 30000 = 5000 > 40000 - 36000 = 4000,
  // so both become the lowest.
  CHECK(dpm.set_power_state(state_of({35000, 36000}), KvContext{}) == KvStatus::Ok);
  CHECK(dpm.lowest_valid() == 2 && dpm.highest_valid() == 2);
  // 31000..39000: 1000 < 1000? no (1000 > 1000 is false): both become the highest (1).
  CHECK(dpm.set_power_state(state_of({31000, 39000}), KvContext{}) == KvStatus::Ok);
  CHECK(dpm.lowest_valid() == 1 && dpm.highest_valid() == 1);
  // Above every level: lowest falls back to the last level.
  CHECK(dpm.set_power_state(state_of({70000, 80000}), KvContext{}) == KvStatus::Ok);
  CHECK(dpm.lowest_valid() == 4 && dpm.highest_valid() == 4);
  // Below every level: the 10000 floor still lies below level 0; lowest 0, highest from the top: none <= 10000 -> 0.
  CHECK(dpm.set_power_state(state_of({5000, 8000}), KvContext{}) == KvStatus::Ok);
  CHECK(dpm.lowest_valid() == 0 && dpm.highest_valid() == 0);
  // VCE active raises the floor to the VCE state's SCLK.
  KvContext vce;
  vce.vce_active = true;
  vce.vce_sclk = 40000;
  CHECK(dpm.set_power_state(state_of({20000, 62000}), vce) == KvStatus::Ok);
  CHECK(dpm.lowest_valid() == 2 && dpm.highest_valid() == 4);
  // A state with more than eight levels.
  KvPowerState big;
  big.level_count = 9;
  CHECK(dpm.set_power_state(big, KvContext{}) == KvStatus::BadState);

  // Stable P-state: the floor is 75 % of the AC maximum (62000 -> 46500), rounded down to a table entry (40000).
  Rig rig2;
  KvCaps caps = kv_default_caps(Chip::Kaveri, 0);
  caps.stable_pstate = true;
  AmdFwKvDpm dpm2(rig2.smc, rig2.mailbox, rig2.hooks, Chip::Kaveri, platform(), caps);
  CHECK(dpm2.set_tables(tables()) == KvStatus::Ok);
  CHECK(dpm2.enable() == KvStatus::Ok);
  CHECK(dpm2.set_power_state(state_of({20000, 62000}), KvContext{}) == KvStatus::Ok);
  CHECK(dpm2.lowest_valid() == 2 && dpm2.highest_valid() == 4);
  // Without deep sleep the dividers stay 0.
  Rig rig3;
  caps = kv_default_caps(Chip::Kaveri, 0);
  caps.sclk_deep_sleep = false;
  AmdFwKvDpm dpm3(rig3.smc, rig3.mailbox, rig3.hooks, Chip::Kaveri, platform(), caps);
  CHECK(dpm3.set_tables(tables()) == KvStatus::Ok);
  CHECK(dpm3.enable() == KvStatus::Ok);
  CHECK(dpm3.set_power_state(state_of({20000, 62000}), KvContext{}) == KvStatus::Ok);
  for (uint32_t i = 0; i < 5; ++i) CHECK_EQ(rig3.byte(rig3.level(i, 0x16)), 0);
}

void test_vce() {
  Rig rig;
  KvCaps caps = kv_default_caps(Chip::Kabini, 0);
  caps.vce_power_gating = true;
  caps.bapm = false;
  AmdFwKvDpm dpm(rig.smc, rig.mailbox, rig.hooks, Chip::Kabini, platform(), caps);
  CHECK(dpm.set_tables(tables()) == KvStatus::Ok);
  CHECK(dpm.enable() == KvStatus::Ok);
  CHECK(dpm.late_enable() == KvStatus::Ok);   // VCE gated now
  rig.clear();
  KvContext ctx;
  ctx.vce_active = true;
  ctx.evclk = 25000;
  CHECK(dpm.set_power_state(state_of({20000}), ctx) == KvStatus::Ok);
  // Start: power on, clock gating off, boot level = first VCE level >= 25000 (1), VCEDPM_Enable.
  const size_t n = rig.fake.messages.size();
  CHECK(n >= 2 && rig.fake.messages[n - 2] == kv::kMsgVCEPowerON && rig.fake.messages[n - 1] == kv::kMsgVCEDPMEnable);
  CHECK(rig.hooks.vce_cg.size() == 1 && !rig.hooks.vce_cg[0]);
  CHECK_EQ(rig.byte(kDpm + kvdpm::kVceBootLevel), 1);
  // The same VCE clock again: nothing.
  rig.clear();
  CHECK(dpm.set_power_state(state_of({20000}), ctx) == KvStatus::Ok);
  for (uint32_t m : rig.fake.messages) CHECK(m != kv::kMsgVCEDPMEnable && m != kv::kMsgVCEPowerON);
  // Stop: VCEDPM_Disable, clock gating on, power off.
  rig.clear();
  CHECK(dpm.set_power_state(state_of({20000}), KvContext{}) == KvStatus::Ok);
  const size_t m = rig.fake.messages.size();
  CHECK(m >= 2 && rig.fake.messages[m - 2] == kv::kMsgVCEDPMDisable && rig.fake.messages[m - 1] == kv::kMsgVCEPowerOFF);
  CHECK(rig.hooks.vce_cg.size() == 2 && rig.hooks.vce_cg[1]);
  // A request above every VCE level: the last level.
  ctx.evclk = 99999;
  CHECK(dpm.set_power_state(state_of({20000}), ctx) == KvStatus::Ok);
  CHECK_EQ(rig.byte(kDpm + kvdpm::kVceBootLevel), 2);

  // Stable P-state: the last level, with its mask.
  Rig rig2;
  caps = kv_default_caps(Chip::Kaveri, 0);
  caps.stable_pstate = true;
  AmdFwKvDpm dpm2(rig2.smc, rig2.mailbox, rig2.hooks, Chip::Kaveri, platform(), caps);
  CHECK(dpm2.set_tables(tables()) == KvStatus::Ok);
  CHECK(dpm2.enable() == KvStatus::Ok);
  rig2.clear();
  ctx.evclk = 20000;
  CHECK(dpm2.set_power_state(state_of({20000}), ctx) == KvStatus::Ok);
  CHECK_EQ(rig2.byte(kDpm + kvdpm::kVceBootLevel), 2);
  bool mask_seen = false;
  for (size_t i = 0; i < rig2.fake.messages.size(); ++i) {
    if (rig2.fake.messages[i] == kv::kMsgVCEDPMSetEnabledMask) mask_seen = rig2.fake.arguments[i] == 4;
    CHECK(rig2.fake.messages[i] != kv::kMsgACPDPMSetEnabledMask);   // not with the stable power state
  }
  CHECK(mask_seen);
}

void test_gating() {
  Rig rig;
  KvCaps caps = kv_default_caps(Chip::Kaveri, 0);
  caps.samu_power_gating = true;
  caps.acp_power_gating = true;
  AmdFwKvDpm dpm(rig.smc, rig.mailbox, rig.hooks, Chip::Kaveri, platform(), caps);
  CHECK(dpm.set_tables(tables()) == KvStatus::Ok);
  CHECK(dpm.enable() == KvStatus::Ok);
  rig.clear();
  // Late enable: thermal range 90..120, interrupts on, then ACP, SAMU, VCE (no VCE gating cap: no message), UVD gated.
  rig.fake.mem[kvsmc::kCgThermalIntCtrl] = 0xF0000000;
  CHECK(dpm.late_enable() == KvStatus::Ok);
  CHECK_EQ(rig.fake.load(kvsmc::kCgThermalIntCtrl), 0xF0000000u | kvsmc::kThermIntHMask | kvsmc::kThermIntLMask | ((49 + 90) << 8) | (49 + 120));
  CHECK(same(rig.fake.messages, {kv::kMsgACPDPMDisable, kv::kMsgACPPowerOFF, kv::kMsgSAMUDPMDisable, kv::kMsgSAMPowerOFF,
                                 kv::kMsgUVDDPMDisable, kv::kMsgUVDPowerOFF}));
  // Gating again: nothing.
  rig.clear();
  CHECK(dpm.set_uvd_gated(true) == KvStatus::Ok && rig.fake.messages.empty());
  // UVD ungate: power on, boot level = last level, mask 0x1F, enable.
  CHECK(dpm.set_uvd_gated(false) == KvStatus::Ok);
  CHECK(same(rig.fake.messages, {kv::kMsgUVDPowerON, kv::kMsgUVDDPMSetEnabledMask, kv::kMsgUVDDPMEnable}));
  CHECK_EQ(rig.fake.arguments[1], 0x1F);
  CHECK_EQ(rig.byte(kDpm + kvdpm::kUvdBootLevel), 1);
  // SAMU and ACP ungate: boot level 0, no mask without the stable power state.
  rig.clear();
  CHECK(dpm.set_samu_gated(false) == KvStatus::Ok);
  CHECK(dpm.set_acp_gated(false) == KvStatus::Ok);
  CHECK(same(rig.fake.messages, {kv::kMsgSAMPowerON, kv::kMsgSAMUDPMEnable, kv::kMsgACPPowerON, kv::kMsgACPDPMEnable}));
  CHECK_EQ(rig.byte(kDpm + kvdpm::kSamuBootLevel), 0);
  CHECK_EQ(rig.byte(kDpm + kvdpm::kAcpBootLevel), 0);
  // Thermal clamps: below 0 and above 255 degrees; the field saturates at 255.
  dpm.set_thermal_range(-20, 300);
  CHECK_EQ(rig.fake.load(kvsmc::kCgThermalIntCtrl) & 0xFFFF, (49u << 8) | 255u);
  dpm.set_thermal_interrupt(false);
  CHECK_EQ(rig.fake.load(kvsmc::kCgThermalIntCtrl) & (3u << 24), 0);

  // Disable: DisableBAPM; un-gate (ACP, SAMU already ungated; VCE no message; UVD ungated already); CAC off; DIDT; voting 0; DPM off; ULV
  // off; the activity-monitor reset bits; thermal interrupt off.
  rig.clear();
  CHECK(dpm.set_uvd_gated(true) == KvStatus::Ok);
  rig.clear();
  rig.fake.mem[kvsmc::kSclkPwrmgtCntl] = kvsmc::kDynamicPmEn;
  dpm.set_thermal_interrupt(true);
  CHECK(dpm.disable() == KvStatus::Ok);
  CHECK(same(rig.fake.messages, {kv::kMsgDisableBAPM, kv::kMsgUVDPowerON, kv::kMsgUVDDPMSetEnabledMask, kv::kMsgUVDDPMEnable,
                                 kv::kMsgDisableCac, kv::kMsgDPMDisable, kv::kMsgDisableULV}));
  CHECK_EQ(rig.fake.load(kvsmc::kCgFreqTranVoting0), 0);
  CHECK_EQ(rig.fake.load(kvsmc::kSclkPwrmgtCntl), kvsmc::kDynamicPmEn | kvsmc::kResetSclkCnt | kvsmc::kResetBusyCnt);
  CHECK_EQ(rig.fake.load(kvsmc::kCgThermalIntCtrl) & (3u << 24), 0);
  CHECK(!dpm.enabled());

  // Stable power state: UVD mask is 1 << boot, SAMU and ACP boot at the last level with their mask. Without UVD DPM likewise for UVD.
  Rig rig2;
  caps = kv_default_caps(Chip::Kaveri, 0);
  caps.stable_pstate = true;
  AmdFwKvDpm dpm2(rig2.smc, rig2.mailbox, rig2.hooks, Chip::Kaveri, platform(), caps);
  CHECK(dpm2.set_tables(tables()) == KvStatus::Ok);
  CHECK(dpm2.enable() == KvStatus::Ok);
  CHECK(dpm2.late_enable() == KvStatus::Ok);
  rig2.clear();
  CHECK(dpm2.set_uvd_gated(false) == KvStatus::Ok);
  CHECK(dpm2.set_acp_gated(false) == KvStatus::Ok);
  CHECK(same(rig2.fake.messages, {kv::kMsgUVDPowerON, kv::kMsgUVDDPMSetEnabledMask, kv::kMsgUVDDPMEnable, kv::kMsgACPDPMSetEnabledMask,
                                  kv::kMsgACPDPMEnable}));
  CHECK_EQ(rig2.fake.arguments[1], 0x2);
  CHECK_EQ(rig2.fake.arguments[3], 0x2);
  CHECK_EQ(rig2.byte(kDpm + kvdpm::kAcpBootLevel), 1);

  // Kabini and Mullins: ACP gating does nothing. Mullins turns NB DPM off on disable.
  Rig rig3;
  AmdFwKvDpm dpm3(rig3.smc, rig3.mailbox, rig3.hooks, Chip::Mullins, platform(), kv_default_caps(Chip::Mullins, 0));
  CHECK(dpm3.set_tables(tables()) == KvStatus::Ok);
  CHECK(dpm3.enable() == KvStatus::Ok);
  CHECK(dpm3.set_power_state(state_of({20000}), KvContext{}) == KvStatus::Ok);
  CHECK(dpm3.nb_dpm_enabled());
  rig3.clear();
  CHECK(dpm3.set_acp_gated(true) == KvStatus::Ok && rig3.fake.messages.empty());
  CHECK(dpm3.disable() == KvStatus::Ok);
  CHECK(rig3.fake.messages.size() >= 2 && rig3.fake.messages[0] == kv::kMsgDisableBAPM && rig3.fake.messages[1] == kv::kMsgNBDPMDisable);
  CHECK(!dpm3.nb_dpm_enabled());

  // A failing message in disable: every step still runs, the first failure is returned.
  Rig rig4;
  AmdFwKvDpm dpm4(rig4.smc, rig4.mailbox, rig4.hooks, Chip::Kaveri, platform(), kv_default_caps(Chip::Kaveri, 0));
  CHECK(dpm4.set_tables(tables()) == KvStatus::Ok);
  CHECK(dpm4.enable() == KvStatus::Ok);
  rig4.clear();
  rig4.fake.on_message = [](uint32_t msg, uint32_t, uint32_t r) { return msg == kv::kMsgDisableBAPM ? 0xFEu : r; };
  CHECK(dpm4.disable() == KvStatus::MessageFailed);
  CHECK_EQ(dpm4.failed_message(), kv::kMsgDisableBAPM);
  CHECK(rig4.fake.messages.back() == kv::kMsgDisableULV && !dpm4.enabled());
  // A failing gating message keeps the old gating state, so the next call tries again.
  Rig rig5;
  AmdFwKvDpm dpm5(rig5.smc, rig5.mailbox, rig5.hooks, Chip::Kaveri, platform(), kv_default_caps(Chip::Kaveri, 0));
  CHECK(dpm5.set_tables(tables()) == KvStatus::Ok);
  CHECK(dpm5.enable() == KvStatus::Ok);
  rig5.fake.on_message = [](uint32_t msg, uint32_t, uint32_t r) { return msg == kv::kMsgUVDPowerOFF ? 0xFFu : r; };
  CHECK(dpm5.set_uvd_gated(true) == KvStatus::MessageFailed);
  rig5.fake.on_message = nullptr;
  rig5.clear();
  CHECK(dpm5.set_uvd_gated(true) == KvStatus::Ok);
  CHECK(same(rig5.fake.messages, {kv::kMsgUVDDPMDisable, kv::kMsgUVDPowerOFF}));
}

void test_state_failures() {
  for (uint32_t failing : {kv::kMsgEnableBAPM, kv::kMsgSCLKDPMGetEnabledMask, kv::kMsgDPMForceState, kv::kMsgNoForcedLevel,
                           kv::kMsgSCLKDPMSetEnabledMask, kv::kMsgNBDPMEnable}) {
    Rig rig;
    AmdFwKvDpm dpm(rig.smc, rig.mailbox, rig.hooks, Chip::Mullins, platform(), kv_default_caps(Chip::Mullins, 0));
    CHECK(dpm.set_tables(tables()) == KvStatus::Ok);
    CHECK(dpm.enable() == KvStatus::Ok);
    rig.fake.on_message = [&rig, failing](uint32_t m, uint32_t, uint32_t r) {
      if (m == kv::kMsgSCLKDPMGetEnabledMask) rig.fake.mem[kKvSysconMsgArg0] = rig.enabled_mask;
      return m == failing ? 0xFFu : r;
    };
    CHECK(dpm.set_power_state(state_of({20000}), KvContext{}) == KvStatus::MessageFailed);
    CHECK_EQ(dpm.failed_message(), failing);
  }
  for (uint32_t failing : {kv::kMsgSCLKDPMFreezeLevel, kv::kMsgSCLKDPMUnfreezeLevel, kv::kMsgACPDPMSetEnabledMask}) {
    Rig rig;
    AmdFwKvDpm dpm(rig.smc, rig.mailbox, rig.hooks, Chip::Kaveri, platform(), kv_default_caps(Chip::Kaveri, 0));
    CHECK(dpm.set_tables(tables()) == KvStatus::Ok);
    CHECK(dpm.enable() == KvStatus::Ok);
    rig.fake.on_message = [failing](uint32_t m, uint32_t, uint32_t r) { return m == failing ? 0xFFu : r; };
    CHECK(dpm.set_power_state(state_of({20000}), KvContext{}) == KvStatus::MessageFailed);
    CHECK_EQ(dpm.failed_message(), failing);
  }
  // A mailbox that never answers.
  Rig rig;
  AmdFwKvDpm dpm(rig.smc, rig.mailbox, rig.hooks, Chip::Kaveri, platform(), kv_default_caps(Chip::Kaveri, 0));
  CHECK(dpm.enable() == KvStatus::Ok);
  rig.fake.on_message = [](uint32_t, uint32_t, uint32_t) { return 0u; };
  rig.mmio.poke(4 * kv::kSmcResp0, 0);
  CHECK(dpm.force_level(KvForcedLevel::Auto) == KvStatus::MessageFailed);
  CHECK(dpm.failed_status() == SmuStatus::Timeout);
}

void test_readbacks() {
  Rig rig;
  AmdFwKvDpm dpm(rig.smc, rig.mailbox, rig.hooks, Chip::Kaveri, platform(), kv_default_caps(Chip::Kaveri, 0));
  CHECK(dpm.set_tables(tables()) == KvStatus::Ok);
  uint32_t level = 99, sclk = 0;
  CHECK(!dpm.current_sclk(&level, &sclk));   // not enabled
  CHECK(dpm.enable() == KvStatus::Ok);
  rig.fake.mem[kvsmc::kTargetAndCurrentProfileIndex] = (3u << 16) | 0xFFFF;
  CHECK(dpm.current_sclk(&level, &sclk) && level == 3 && sclk == 50000);
  rig.fake.mem[kvsmc::kTargetAndCurrentProfileIndex] = 9u << 16;
  CHECK(!dpm.current_sclk(&level, &sclk));
  rig.fake.mem[kvsmc::kSmuVoltageStatus] = (60u << 1) | 1u | (1u << 9);
  CHECK_EQ(dpm.current_voltage_mv(), kv_vid_to_mv(60));   // bits 8:1 only: bit 0 and bit 9 are not part of the level
  rig.fake.mem[0xC0300E0C] = (49 + 61) * 8;
  CHECK(dpm.temperature() == 61);
  CHECK(strcmp(kv_status_name(KvStatus::NoDivider), "no engine-PLL post divider") == 0);
}

void test_threads() {
  // Several threads changing the state, forcing levels and reading the sensors: every operation is serialized by the instance.
  Rig rig;
  AmdFwKvDpm dpm(rig.smc, rig.mailbox, rig.hooks, Chip::Kabini, platform(), kv_default_caps(Chip::Kabini, 0));
  CHECK(dpm.set_tables(tables()) == KvStatus::Ok);
  CHECK(dpm.enable() == KvStatus::Ok);
  rig.fake.mem[0xC0300E0C] = (49 + 40) * 8;
  rig.fake.mem[kvsmc::kSmuVoltageStatus] = 80u << 1;
  std::vector<std::thread> threads;
  int failures[4] = {};
  for (int t = 0; t < 4; ++t) {
    threads.emplace_back([&dpm, &failures, t] {
      for (int i = 0; i < 50; ++i) {
        bool ok = true;
        switch ((t + i) % 4) {
          case 0: ok = dpm.set_power_state(state_of({20000, static_cast<uint32_t>(30000 + 10000 * (i % 4))}), KvContext{}) == KvStatus::Ok; break;
          case 1: ok = dpm.force_level(i % 2 ? KvForcedLevel::High : KvForcedLevel::Auto) == KvStatus::Ok; break;
          case 2: ok = dpm.temperature() == 40; break;
          case 3: ok = dpm.current_voltage_mv() == kv_vid_to_mv(80); break;
        }
        failures[t] += ok ? 0 : 1;
      }
    });
  }
  for (std::thread& th : threads) th.join();
  for (int f : failures) CHECK(f == 0);
  CHECK(dpm.lowest_valid() <= dpm.highest_valid() && dpm.highest_valid() < 5);
}

}  // namespace

int main() {
  test_helpers();
  test_platform();
  test_vid_conversions();
  test_enable_kaveri();
  test_enable_variants();
  test_enable_failures();
  test_state_kabini();
  test_state_kaveri();
  test_valid_range();
  test_vce();
  test_gating();
  test_state_failures();
  test_readbacks();
  test_threads();
  if (g_failed) {
    printf("AmdFwKvDpmTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdFwKvDpmTest: all passed\n");
  return 0;
}
