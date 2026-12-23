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

// Firmware of Xe2/Xe3 devices (Xe2Xe3.md 8): the UcPlatform each GT hands to IntelUc, then every row of 8.1 (files, minimum versions,
// which GT), 8.2 (the GuC workaround KLVs and the multi-queue switch, for every graphics and media IP, stepping, GuC release and PSMI
// setting) and 8.3 (the GuC reset with workaround 14025883347, against the GuC model of FakeIntelXe2Device) checked against what IntelUc
// does with it; the forcewake wells of the GSC load (8.4); and Battlemage late binding (8.5) with the pcode model, an in-memory file
// and a CSC model, including the suspend wait (threads) and the D3cold re-push.
#include <stdio.h>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <vector>
#include "DmaArena.hpp"
#include "FakeDriverTime.hpp"
#include "FakeIntelXe2Device.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcBootParams.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcLoader.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Firmware.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Quirks.hpp"

using namespace hardware::intel_xe2;
using hardware::intel_uc::UcFirmwareCandidates;
using hardware::intel_uc::UcFirmwareKind;
using hardware::intel_uc::UcLateBindStatus;
using hardware::intel_uc::UcMeiClient;
using hardware::intel_uc::UcMeiResult;
using hardware::intel_uc::UcPlatform;
using hardware::intel_uc::UcPlatformId;
using hardware::intel_uc::UcVersion;
using drivertest::FakeDriverTime;
using drivertest::FakeIntelXe2Device;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

namespace {

using Bytes = std::vector<uint8_t>;

const Xe2PciId* first_id(Xe2Platform platform, Xe2Subplatform sub = Xe2Subplatform::None) {
  for (const Xe2PciId& row : pci_ids()) {
    if (row.platform == platform && row.subplatform == sub) return &row;
  }
  return nullptr;
}

// An identity as identify() would build it, for any version pair (the KLV sweep tries pairs no platform has).
Xe2Identity make_identity(Xe2Platform platform, uint16_t graphics, uint16_t media, uint8_t graphics_rev = 0, uint8_t media_rev = 0,
                          Xe2Subplatform sub = Xe2Subplatform::None) {
  Xe2Identity id;
  const Xe2PciId* pci = first_id(platform, sub);
  id.platform = platform;
  id.subplatform = sub;
  id.device_id = pci ? pci->device : 0;
  id.pci_revision = 3;
  id.graphics = graphics_ip(graphics);
  id.media = media_ip(media);
  id.graphics_step.revision = graphics_rev;
  id.media_step.revision = media_rev;
  return id;
}

struct PlatformRow {
  Xe2Platform platform;
  uint16_t graphics, media;
};
// 1.1: one version pair per platform.
const PlatformRow kPlatforms[] = {
    {Xe2Platform::LunarLake, 2004, 2000},   {Xe2Platform::Battlemage, 2001, 1301}, {Xe2Platform::PantherLake, 3000, 3000},
    {Xe2Platform::WildcatLake, 3003, 3002}, {Xe2Platform::NovaLakeS, 3004, 3500},  {Xe2Platform::NovaLakeP, 3510, 3500},
    {Xe2Platform::CrescentIsland, 3511, 3503},
};

// ---------------------------------------------------------------------------------------------------------------------------------
// UcPlatform

void test_uc_platform() {
  CHECK(uc_stepping(Xe2Stepping{0}) == 0x00 && uc_stepping(Xe2Stepping{1}) == 0x01 && uc_stepping(Xe2Stepping{4}) == 0x10 &&
        uc_stepping(Xe2Stepping{11}) == 0x23);
  CHECK(uc_platform_id(Xe2Platform::WildcatLake) == UcPlatformId::PantherLake);   // 1.1
  CHECK(uc_platform_id(Xe2Platform::CrescentIsland) == UcPlatformId::CrescentIsland);
  {
    const Xe2Identity lnl = make_identity(Xe2Platform::LunarLake, 2004, 2000, 4, 1);
    Xe2UcOptions o;
    o.compute_engines = 1;
    o.psmi_enabled = true;
    const UcPlatform p = uc_platform(lnl, Gt::Primary, o);
    CHECK(p.platform == UcPlatformId::LunarLake && p.graphics_ip == 2004 && p.media_ip == 2000);
    CHECK(p.graphics_stepping == 0x10 && p.media_stepping == 0x01);
    CHECK(!p.media_gt && !p.discrete && !p.virtual_function && p.has_render && p.compute_engines == 1 && p.psmi_enabled);
    CHECK(p.pci_device == lnl.device_id && p.pci_revision == 3 && p.uc_mocs_index == 3 && p.gmd_sub_ip_flag == 0 && !p.bmg_g21);
    const UcPlatform m = uc_platform(lnl, Gt::Media, o);
    CHECK(m.media_gt && !m.has_render && m.compute_engines == 0);
  }
  {
    const Xe2Identity g21 = make_identity(Xe2Platform::Battlemage, 2002, 1301, 0, 0, Xe2Subplatform::BattlemageG21);
    const UcPlatform p = uc_platform(g21, Gt::Primary, Xe2UcOptions{});
    CHECK(p.platform == UcPlatformId::Battlemage && p.discrete && p.bmg_g21 && p.pci_device == g21.device_id);
  }
  {
    // Crescent Island: no render engine, its own uncached MOCS index; the media GT of version 35 passes its sub-IP flags.
    const Xe2Identity cri = make_identity(Xe2Platform::CrescentIsland, 3511, 3503);
    Xe2UcOptions o;
    o.media_gmd_id = FakeIntelXe2Device::gmd(35, 3, 0) | (0x5Au << 6);
    CHECK(!uc_platform(cri, Gt::Primary, o).has_render && uc_platform(cri, Gt::Primary, o).uc_mocs_index == 1);
    CHECK(uc_platform(cri, Gt::Media, o).gmd_sub_ip_flag == 0x5A && uc_platform(cri, Gt::Primary, o).gmd_sub_ip_flag == 0);
    const Xe2Identity ptl = make_identity(Xe2Platform::PantherLake, 3000, 3000);
    CHECK(uc_platform(ptl, Gt::Media, o).gmd_sub_ip_flag == 0);   // media 30: not used
  }
  CHECK(!uc_platform(Xe2Identity{}, Gt::Primary, Xe2UcOptions{}).media_gt);   // an invalid identity: the default value
}

// ---------------------------------------------------------------------------------------------------------------------------------
// 8.1

struct FilesRow {
  Xe2Platform platform;
  const char* guc;
  UcVersion guc_min;
  const char* huc;
  const char* gsc;
  uint16_t gsc_major, gsc_compat;
};
const FilesRow kFiles[] = {
    {Xe2Platform::LunarLake, "xe/lnl_guc_70.bin", {70, 53, 0, 0}, "xe/lnl_huc.bin", "xe/lnl_gsc_1.bin", 104, 1},
    {Xe2Platform::Battlemage, "xe/bmg_guc_70.bin", {70, 54, 0, 0}, "xe/bmg_huc.bin", nullptr, 0, 0},
    {Xe2Platform::PantherLake, "xe/ptl_guc_70.bin", {70, 54, 0, 0}, "xe/ptl_huc.bin", "xe/ptl_gsc_1.bin", 105, 1},
    {Xe2Platform::WildcatLake, "xe/ptl_guc_70.bin", {70, 54, 0, 0}, "xe/ptl_huc.bin", "xe/ptl_gsc_1.bin", 105, 1},
    {Xe2Platform::NovaLakeS, "xe/nvl_guc_70.bin", {70, 71, 0, 0}, nullptr, "xe/nvl_gsc_1.bin", 108, 1},
    {Xe2Platform::NovaLakeP, nullptr, {}, nullptr, nullptr, 0, 0},
    {Xe2Platform::CrescentIsland, nullptr, {}, nullptr, nullptr, 0, 0},
};

bool same(const char* a, const char* b) { return (a == nullptr && b == nullptr) || (a && b && std::string(a) == b); }

void test_files() {
  for (const FilesRow& row : kFiles) {
    const Xe2FirmwareFiles& f = firmware_files(row.platform);
    CHECK(same(f.guc, row.guc) && same(f.huc, row.huc) && same(f.gsc, row.gsc));
    CHECK(f.guc_minimum == row.guc_min && f.gsc_minimum_major == row.gsc_major && f.gsc_minimum_compat == row.gsc_compat);
    const PlatformRow* versions = nullptr;
    for (const PlatformRow& p : kPlatforms) versions = p.platform == row.platform ? &p : versions;
    const Xe2Identity id = make_identity(row.platform, versions->graphics, versions->media);
    CHECK(id.valid());
    for (const Gt gt : {Gt::Primary, Gt::Media}) {
      const UcPlatform p = uc_platform(id, gt, Xe2UcOptions{});
      // The same GuC image on both GTs, with the minimum of 8.1 as the version IntelUc wants.
      const UcFirmwareCandidates guc = hardware::intel_uc::uc_firmware_candidates(p, UcFirmwareKind::Guc);
      if (row.guc) {
        CHECK(guc.count == 1 && same(guc.entries[0].path, row.guc) && guc.entries[0].wanted == row.guc_min && !guc.entries[0].exact);
      } else {
        CHECK(guc.count == 0);
      }
      // HuC and GSC belong to the media GT.
      const UcFirmwareCandidates huc = hardware::intel_uc::uc_firmware_candidates(p, UcFirmwareKind::Huc);
      const UcFirmwareCandidates gsc = hardware::intel_uc::uc_firmware_candidates(p, UcFirmwareKind::Gsc);
      const bool media = gt == Gt::Media;
      if (media && row.huc) {
        CHECK(huc.count == 1 && same(huc.entries[0].path, row.huc) && huc.huc_css_inside_cpd);   // the GSC-style container
      } else {
        CHECK(huc.count == 0);
      }
      if (media && row.gsc) {
        CHECK(gsc.count == 1 && same(gsc.entries[0].path, row.gsc) && gsc.gsc_project_major == row.gsc_major &&
              gsc.gsc_compat_major == row.gsc_compat);
      } else {
        CHECK(gsc.count == 0);   // Battlemage: the on-card CSC firmware is not loaded by the driver
      }
      CHECK(gt_loads_huc(id, gt) == (media && row.huc != nullptr));
      CHECK(gt_loads_gsc(id, gt) == (media && row.gsc != nullptr));
    }
    // The release check.
    if (row.guc) {
      const StringView file(row.guc);
      UcVersion v = row.guc_min;
      CHECK(check_guc_release(id, Gt::Primary, file, v) == FirmwareVerdict::Accepted);
      CHECK(check_guc_release(id, Gt::Media, file, v) == FirmwareVerdict::Accepted);
      v.build = 9;
      CHECK(check_guc_release(id, Gt::Primary, file, v) == FirmwareVerdict::Accepted);
      v = row.guc_min;
      v.patch = 7;
      CHECK(check_guc_release(id, Gt::Primary, file, v) == FirmwareVerdict::Accepted);
      v = row.guc_min;
      v.minor = static_cast<uint16_t>(v.minor + 10);
      CHECK(check_guc_release(id, Gt::Primary, file, v) == FirmwareVerdict::Accepted);
      v = row.guc_min;
      v.minor = static_cast<uint16_t>(v.minor - 1);
      v.patch = 99;
      CHECK(check_guc_release(id, Gt::Primary, file, v) == FirmwareVerdict::BelowMinimum);
      v = row.guc_min;
      v.major = 71;
      CHECK(check_guc_release(id, Gt::Primary, file, v) == FirmwareVerdict::WrongMajor);
      CHECK(check_guc_release(id, Gt::Primary, StringView("xe/lnl_guc_70.bin.bak"), row.guc_min) == FirmwareVerdict::WrongFile);
    } else {
      CHECK(check_guc_release(id, Gt::Primary, StringView("xe/nvlp_guc_70.bin"), UcVersion{70, 99, 0, 0}) == FirmwareVerdict::NotListed);
    }
  }
  CHECK(check_guc_release(Xe2Identity{}, Gt::Primary, StringView("x"), UcVersion{}) == FirmwareVerdict::NotListed);
  for (const FirmwareVerdict v : {FirmwareVerdict::Accepted, FirmwareVerdict::NotListed, FirmwareVerdict::WrongGt, FirmwareVerdict::WrongFile,
                                  FirmwareVerdict::WrongMajor, FirmwareVerdict::BelowMinimum}) {
    CHECK(firmware_verdict_name(v)[0] != '?');
  }
}

// ---------------------------------------------------------------------------------------------------------------------------------
// 8.2, written from the table (not from IntelUc).

using KlvMap = std::map<uint16_t, std::vector<uint32_t>>;

bool in(uint16_t v, uint16_t a, uint16_t b) { return v >= a && v <= b; }

KlvMap expected_klvs(const Xe2Identity& id, Gt gt, UcVersion guc, bool psmi, bool mq_disabled) {
  KlvMap m;
  const bool primary = gt == Gt::Primary;
  const uint16_t g = primary ? id.graphics_version() : 0;   // a graphics condition matches the primary GT only
  const uint16_t md = primary ? 0 : id.media_version();     // a media condition the media GT only
  const bool g_a0_b0 = primary && id.graphics_step.revision < kStepB0;
  const bool m_a0_b0 = !primary && id.media_step.revision < kStepB0;
  auto at_least = [&](uint16_t minor) { return guc.major > 70 || (guc.major == 70 && guc.minor >= minor); };
  if (psmi && (in(g, 2001, 2004) || in(md, 2000, 3002))) m[0x9004] = {};
  if (g == 2001 || g == 2004 || md == 2000) m[0x9005] = {};
  if (g == 2001 || g == 2004) m[0x9007] = {};
  if (in(g, 2004, 3005)) m[0x9008] = {0xC40};
  if (in(g, 2001, 3005)) m[0x9009] = {};
  if ((g == 3000 && g_a0_b0) || (md == 3000 && m_a0_b0)) m[0x900A] = {};
  if ((in(g, 1200, 3005) || in(md, 1300, 3002)) && at_least(44)) m[0x900B] = {};
  if (md == 3000 && at_least(47)) m[0x900C] = {0x0, 0xF};
  // 14025515070 (16.2): graphics 20.04; media 13.01 to 30.00, 30.02; graphics 30.00, 30.01, 30.03 to 30.05; media 35.00; graphics 35.10
  // A0 up to B0.
  const bool wa_900e = g == 2004 || in(md, 1301, 3000) || md == 3002 || in(g, 3000, 3001) || in(g, 3003, 3005) || md == 3500 ||
                       (g == 3510 && g_a0_b0);
  if (wa_900e && at_least(53)) m[0x900E] = {};
  if ((md == 3503 || in(g, 3510, 3511)) && at_least(62)) m[0x900F] = {};
  if ((md == 3500 || g == 3510) && id.platform != Xe2Platform::NovaLakeS && at_least(69)) m[0x9010] = {};
  if (g == 3510 && at_least(73)) m[0x9011] = {};
  if (primary && mq_disabled && at_least(66)) m[0x5001] = {1};
  return m;
}

KlvMap built_klvs(const UcPlatform& p, UcVersion guc, bool mq_disabled, bool* ok) {
  uint32_t buffer[64] = {};
  uint32_t dwords = 0;
  *ok = hardware::intel_uc::uc_build_workaround_klvs(p, guc, guc_klv_options(mq_disabled), ArrayView<uint32_t>(buffer, 64), &dwords);
  KlvMap m;
  for (uint32_t i = 0; i < dwords;) {
    const uint16_t key = static_cast<uint16_t>(buffer[i] >> 16);
    const uint32_t length = buffer[i] & 0xFFFF;
    std::vector<uint32_t> data(buffer + i + 1, buffer + i + 1 + length);
    if (m.count(key)) *ok = false;   // a key twice
    m[key] = data;
    i += 1 + length;
  }
  return m;
}

void test_guc_klvs() {
  const UcVersion releases[] = {{70, 40, 0, 0}, {70, 44, 0, 0}, {70, 47, 0, 0}, {70, 53, 0, 0}, {70, 62, 0, 0},
                                {70, 66, 0, 0}, {70, 69, 0, 0}, {70, 73, 0, 0}, {71, 0, 0, 0}};
  const uint8_t steps[] = {kStepA0, 1, kStepB0, kStepC0};
  const Xe2Platform platforms[] = {Xe2Platform::LunarLake, Xe2Platform::NovaLakeS, Xe2Platform::NovaLakeP};
  uint32_t combinations = 0, mismatches = 0;
  for (const Xe2GraphicsIp& gip : graphics_ips()) {
    for (const Xe2MediaIp& mip : media_ips()) {
      for (const Xe2Platform platform : platforms) {
        for (const uint8_t gs : steps) {
          for (const uint8_t ms : steps) {
            const Xe2Identity id = make_identity(platform, gip.version, mip.version, gs, ms);
            for (const UcVersion& guc : releases) {
              for (int flags = 0; flags < 4; ++flags) {
                const bool psmi = (flags & 1) != 0, mq = (flags & 2) != 0;
                Xe2UcOptions o;
                o.psmi_enabled = psmi;
                for (const Gt gt : {Gt::Primary, Gt::Media}) {
                  bool ok = false;
                  const KlvMap got = built_klvs(uc_platform(id, gt, o), guc, mq, &ok);
                  const KlvMap want = expected_klvs(id, gt, guc, psmi, mq);
                  ++combinations;
                  if (!ok || got != want) {
                    if (++mismatches <= 5) {
                      printf("KLV mismatch: graphics %u media %u steps %u/%u guc %u.%u psmi %d mq %d gt %d\n", gip.version, mip.version, gs,
                             ms, guc.major, guc.minor, psmi, mq, static_cast<int>(gt));
                    }
                  }
                }
              }
            }
          }
        }
      }
    }
  }
  CHECK(combinations > 10000 && mismatches == 0);

  // A list that does not fit is refused.
  {
    const UcPlatform p = uc_platform(make_identity(Xe2Platform::LunarLake, 2004, 2000), Gt::Primary, Xe2UcOptions{});
    uint32_t tiny[2] = {};
    uint32_t dwords = 7;
    CHECK(!hardware::intel_uc::uc_build_workaround_klvs(p, UcVersion{70, 53, 0, 0}, guc_klv_options(false), ArrayView<uint32_t>(tiny, 2),
                                                       &dwords));
  }

  // 16023683509 (8.2): the MCFG save/restore boot flag on media 20.00, or media 30.00 A0 up to B0, with PSMI capture only.
  for (const Xe2MediaIp& mip : media_ips()) {
    for (const uint8_t ms : steps) {
      for (const bool psmi : {false, true}) {
        const Xe2Identity id = make_identity(Xe2Platform::LunarLake, 2004, mip.version, 0, ms);
        Xe2UcOptions o;
        o.psmi_enabled = psmi;
        for (const Gt gt : {Gt::Primary, Gt::Media}) {
          const uint32_t wa = hardware::intel_uc::uc_workaround_flags(uc_platform(id, gt, o), UcVersion{70, 53, 0, 0});
          const bool want = psmi && gt == Gt::Media && (mip.version == 2000 || (mip.version == 3000 && ms < kStepB0));
          CHECK(((wa & hardware::intel_uc::kWaSaveRestoreMcfgRegAtMc6) != 0) == want);
        }
      }
    }
  }

  // The multi-queue switch on older firmware: GUC_CTL_FEATURE bit 24, primary GT only, below 70.66.
  {
    const Xe2Identity id = make_identity(Xe2Platform::NovaLakeP, 3510, 3500);
    for (const bool disabled : {false, true}) {
      for (const UcVersion& guc : releases) {
        for (const Gt gt : {Gt::Primary, Gt::Media}) {
          hardware::intel_uc::UcBootOptions boot;
          boot.multi_queue = guc_boot_multi_queue(gt, disabled);
          const uint32_t feature = hardware::intel_uc::uc_feature_flags(uc_platform(id, gt, Xe2UcOptions{}), guc, boot);
          const bool older = guc.major == 70 && guc.minor < 66;
          CHECK(((feature & hardware::intel_uc::kFeatureDisableMultiQueue) != 0) == (disabled && gt == Gt::Primary && older));
        }
      }
    }
  }
}

// ---------------------------------------------------------------------------------------------------------------------------------
// 8.3

constexpr uint32_t kGucStatus = 0xC000, kBootHashChk = 0xC010, kSram = 0xC398, kMaxIdle = 0xC3E4, kGdrst = 0x941C;

struct ResetCase {
  Xe2Platform platform;
  uint16_t graphics, media;
  bool primary_wa, media_wa;   // workaround 14025883347 per GT (8.3: media 13.01 to 35.00, graphics 20.04 to 30.05)
};
const ResetCase kResetCases[] = {
    {Xe2Platform::LunarLake, 2004, 2000, true, true},       {Xe2Platform::Battlemage, 2001, 1301, false, true},
    {Xe2Platform::PantherLake, 3000, 3000, true, true},     {Xe2Platform::WildcatLake, 3003, 3002, true, true},
    {Xe2Platform::NovaLakeS, 3005, 3500, true, true},       {Xe2Platform::NovaLakeP, 3510, 3500, false, true},
    {Xe2Platform::CrescentIsland, 3511, 3503, false, false},
};

// The index of the first access matching (offset, write), from `from`; -1 if none.
int find_access(const std::vector<drivertest::RegisterModel::Access>& log, uint64_t offset, bool write, int from = 0) {
  for (int i = from; i < static_cast<int>(log.size()); ++i) {
    if (log[i].offset == offset && log[i].write == write) return i;
  }
  return -1;
}

void test_guc_reset() {
  for (const ResetCase& c : kResetCases) {
    const Xe2Identity id = make_identity(c.platform, c.graphics, c.media);
    for (const Gt gt : {Gt::Primary, Gt::Media}) {
      const uint32_t base = gt == Gt::Media ? kMediaGtDisplacement : 0;
      const bool wa = gt == Gt::Primary ? c.primary_wa : c.media_wa;
      CHECK(gt_workarounds(id, gt).guc_quiesce_before_reset_14025883347 == wa);
      FakeIntelXe2Device dev;
      FakeDriverTime time;
      IntelXe2Mmio mmio(dev.regs, false);
      IntelXe2GtRegisters regs(mmio, gt);
      dev.add_guc(base, FakeIntelXe2Device::GucBehaviour{});
      hardware::intel_uc::UcLoader loader(regs, time, uc_platform(id, gt, Xe2UcOptions{}));
      CHECK(loader.gdrst_guc_bit() == (1u << 3));
      CHECK(loader.reset_guc() == hardware::intel_uc::UcLoadError::None);
      CHECK(dev.guc_resets(base) == 1);
      const auto log = dev.regs.accesses();
      const int reset_write = find_access(log, base + kGdrst, true);
      CHECK(reset_write >= 0 && log[reset_write].value == (1u << 3));
      if (wa) {
        // Steps 1 to 5, in order, all before the reset; every access on this GT's registers.
        const int s1 = find_access(log, base + kGucStatus, false);
        const int s2 = find_access(log, base + kBootHashChk, false);
        const int s3 = find_access(log, base + kMaxIdle, true);
        const int s4 = find_access(log, base + kGucStatus, false, s3 + 1);
        const int s5 = find_access(log, base + kSram, false, s3 + 1);
        CHECK(s1 >= 0 && s1 < s2 && s2 < s3 && s3 < s4 && s4 < s5 && s5 < reset_write);
        CHECK(dev.guc_idle_flow_disabled(base) && (log[s3].value & 0x80000000u) != 0);
      } else {
        CHECK(find_access(log, base + kBootHashChk, false) < 0 && find_access(log, base + kMaxIdle, true) < 0);
        CHECK(!dev.guc_idle_flow_disabled(base));
      }
      // Nothing reached the other GT's copy.
      const uint32_t other = gt == Gt::Media ? 0 : kMediaGtDisplacement;
      CHECK(find_access(log, other + kGdrst, true) < 0 && find_access(log, other + kGucStatus, false) < 0);
    }
  }

  const Xe2Identity lnl = make_identity(Xe2Platform::LunarLake, 2004, 2000);
  auto run = [&](const FakeIntelXe2Device::GucBehaviour& b, FakeIntelXe2Device& dev, FakeDriverTime& time) {
    IntelXe2Mmio mmio(dev.regs, false);
    IntelXe2GtRegisters regs(mmio, Gt::Primary);
    dev.add_guc(0, b);
    hardware::intel_uc::UcLoader loader(regs, time, uc_platform(lnl, Gt::Primary, Xe2UcOptions{}));
    return loader.reset_guc();
  };
  {
    // Step 1: already held in reset: no quiesce.
    FakeIntelXe2Device dev;
    FakeDriverTime time;
    FakeIntelXe2Device::GucBehaviour b;
    b.in_reset = true;
    CHECK(run(b, dev, time) == hardware::intel_uc::UcLoadError::None);
    CHECK(!dev.guc_idle_flow_disabled(0) && dev.guc_resets(0) == 1);
  }
  {
    // Step 2: the image was never validated: no quiesce.
    FakeIntelXe2Device dev;
    FakeDriverTime time;
    FakeIntelXe2Device::GucBehaviour b;
    b.image_valid = false;
    CHECK(run(b, dev, time) == hardware::intel_uc::UcLoadError::None);
    CHECK(!dev.guc_idle_flow_disabled(0) && dev.guc_resets(0) == 1);
  }
  {
    // Step 4 times out after 100 ms and step 5 after 5 ms: only logged, the reset follows.
    FakeIntelXe2Device dev;
    FakeDriverTime time;
    FakeIntelXe2Device::GucBehaviour b;
    b.ready_after_reads = FakeIntelXe2Device::kNever;
    b.sram_busy_reads = FakeIntelXe2Device::kNever;
    const uint64_t t0 = time.now_us();
    CHECK(run(b, dev, time) == hardware::intel_uc::UcLoadError::None);
    CHECK(dev.guc_resets(0) == 1);
    const uint64_t spent = time.now_us() - t0;
    CHECK(spent >= 100'000 + 5'000 && spent < 100'000 + 5'000 + 2'000);
  }
  {
    // GDRST bit 3 never clears: the 5 ms poll fails.
    FakeIntelXe2Device dev;
    FakeDriverTime time;
    FakeIntelXe2Device::GucBehaviour b;
    b.reset_busy_reads = FakeIntelXe2Device::kNever;
    b.ready_after_reads = 0;
    b.sram_busy_reads = 0;
    const uint64_t t0 = time.now_us();
    CHECK(run(b, dev, time) == hardware::intel_uc::UcLoadError::ResetTimeout);
    const uint64_t spent = time.now_us() - t0;
    CHECK(spent >= 5'000 && spent < 5'000 + 1'000);
  }
  {
    // A device that does not answer: all-ones reads as "held in reset", so no quiesce; the reset bit never reads clear.
    FakeIntelXe2Device dev;
    FakeDriverTime time;
    dev.regs.set_dead(true);
    CHECK(run(FakeIntelXe2Device::GucBehaviour{}, dev, time) == hardware::intel_uc::UcLoadError::ResetTimeout);
  }
}

// ---------------------------------------------------------------------------------------------------------------------------------
// 8.4

void test_gsc_load_hold() {
  const EngineMask media_engines = media_ip_engines(2000);
  {
    // Lunar Lake (graphics 20.04): every primary well and the GSC well.
    FakeIntelXe2Device dev;
    dev.add_xe2_wells();
    FakeDriverTime time;
    IntelXe2Mmio mmio(dev.regs, false);
    const Xe2Identity lnl = make_identity(Xe2Platform::LunarLake, 2004, 2000);
    IntelXe2Forcewake fw(mmio, time, lnl, media_engines);
    {
      IntelXe2GscLoadHold hold(fw, lnl);
      CHECK(hold.holds_primary());
      CHECK(hold.acquire() == ForcewakeStatus::Ok && hold.held());
      CHECK(hold.acquire() == ForcewakeStatus::Ok);   // a second acquire holds nothing more
      CHECK(fw.gt(Gt::Primary).users(Domain::Gt) == 1 && fw.gt(Gt::Primary).users(Domain::Render) == 1);
      CHECK(fw.gt(Gt::Media).users(Domain::Gsc) == 1 && fw.gt(Gt::Media).users(Domain::Gt) == 0);
      CHECK((dev.regs.peek(0xA278) & 1) && (dev.regs.peek(0xA188) & 1) && (dev.regs.peek(0x38A618) & 1));
    }
    // The destructor released them.
    CHECK(fw.gt(Gt::Primary).users(Domain::Gt) == 0 && fw.gt(Gt::Primary).users(Domain::Render) == 0 && fw.gt(Gt::Media).users(Domain::Gsc) == 0);
  }
  for (const PlatformRow& row : kPlatforms) {
    const Xe2Identity id = make_identity(row.platform, row.graphics, row.media);
    const bool wa = row.graphics == 2001 || row.graphics == 2002 || row.graphics == 2004;   // 16.2
    FakeIntelXe2Device dev;
    dev.add_xe2_wells();
    FakeDriverTime time;
    IntelXe2Mmio mmio(dev.regs, false);
    IntelXe2Forcewake fw(mmio, time, id, media_ip_engines(row.media));
    IntelXe2GscLoadHold hold(fw, id);
    CHECK(hold.holds_primary() == wa);
    CHECK(hold.acquire() == ForcewakeStatus::Ok);
    CHECK(fw.gt(Gt::Primary).users(Domain::Gt) == (wa ? 1u : 0u) && fw.gt(Gt::Media).users(Domain::Gsc) == 1);
    hold.release();
    CHECK(!hold.held() && fw.gt(Gt::Media).users(Domain::Gsc) == 0 && fw.gt(Gt::Primary).users(Domain::Gt) == 0);
    hold.release();   // twice: nothing happens
  }
  {
    // The render well never acknowledges: nothing is held, the GSC well is not requested.
    FakeIntelXe2Device dev;
    dev.add_xe2_wells();
    dev.add_well(0xA278, 0xD84, FakeIntelXe2Device::Mode::Never);
    FakeDriverTime time;
    IntelXe2Mmio mmio(dev.regs, false);
    const Xe2Identity bmg = make_identity(Xe2Platform::Battlemage, 2001, 1301);
    IntelXe2Forcewake fw(mmio, time, bmg, media_ip_engines(1301));
    IntelXe2GscLoadHold hold(fw, bmg);
    CHECK(hold.acquire() == ForcewakeStatus::Timeout && !hold.held());
    CHECK(fw.gt(Gt::Primary).users(Domain::Gt) == 0 && fw.gt(Gt::Media).users(Domain::Gsc) == 0);
    CHECK(dev.regs.writes_to(0x38A618).empty());
  }
  {
    // The GSC well never acknowledges: the primary wells are given back.
    FakeIntelXe2Device dev;
    dev.add_xe2_wells();
    dev.add_well(0x380000 + 0xA618, 0x380000 + 0xDF8, FakeIntelXe2Device::Mode::Never);
    FakeDriverTime time;
    IntelXe2Mmio mmio(dev.regs, false);
    const Xe2Identity lnl = make_identity(Xe2Platform::LunarLake, 2004, 2000);
    IntelXe2Forcewake fw(mmio, time, lnl, media_engines);
    IntelXe2GscLoadHold hold(fw, lnl);
    CHECK(hold.acquire() == ForcewakeStatus::Timeout && !hold.held());
    CHECK(fw.gt(Gt::Primary).users(Domain::Gt) == 0 && fw.gt(Gt::Primary).users(Domain::Render) == 0);
  }
}

// ---------------------------------------------------------------------------------------------------------------------------------
// 8.5

void put32(Bytes& b, size_t at, uint32_t v) {
  if (b.size() < at + 4) b.resize(at + 4, 0);
  for (int i = 0; i < 4; ++i) b[at + i] = static_cast<uint8_t>(v >> (8 * i));
}
void put16(Bytes& b, size_t at, uint16_t v) {
  if (b.size() < at + 2) b.resize(at + 2, 0);
  b[at] = static_cast<uint8_t>(v);
  b[at + 1] = static_cast<uint8_t>(v >> 8);
}
uint32_t get32(const Bytes& b, size_t at) {
  return b.size() < at + 4 ? 0 : (uint32_t{b[at]} | uint32_t{b[at + 1]} << 8 | uint32_t{b[at + 2]} << 16 | uint32_t{b[at + 3]} << 24);
}

// A GSC manifest header (GuCHuC.md): type 4, 32-dword header, the version at 0x24.
Bytes make_manifest(uint16_t major, uint16_t minor, uint16_t hotfix, uint16_t build) {
  Bytes m(128, 0);
  put32(m, 0x00, 4);
  put32(m, 0x04, 32);
  put32(m, 0x08, 0x10000);
  put32(m, 0x10, 0x8086);
  put32(m, 0x18, 32);
  put16(m, 0x24, major);
  put16(m, 0x26, minor);
  put16(m, 0x28, hotfix);
  put16(m, 0x2A, build);
  put32(m, 0x78, 96);
  put32(m, 0x7C, 1);
  return m;
}

// A "$CPD" directory with LTES.man and a payload entry; entry offsets from the directory's start.
Bytes make_cpd() {
  const Bytes manifest = make_manifest(2, 7, 1, 33);
  const Bytes payload(48, 0x5A);
  Bytes cpd;
  put32(cpd, 0, 0x44504324);
  put32(cpd, 4, 2);
  cpd.resize(20, 0);
  cpd[8] = 2;
  cpd[9] = 1;
  cpd[10] = 20;
  put32(cpd, 12, 0x5345544C);
  const size_t data = 20 + 2 * 24 + 4;   // 72: 8-byte aligned
  const char* names[2] = {"LTES.man", "payload"};
  const Bytes* bodies[2] = {&manifest, &payload};
  size_t at = data;
  for (int i = 0; i < 2; ++i) {
    const size_t e = 20 + 24 * i;
    cpd.resize(e + 24, 0);
    for (size_t c = 0; names[i][c]; ++c) cpd[e + c] = static_cast<uint8_t>(names[i][c]);
    put32(cpd, e + 12, static_cast<uint32_t>(at));
    put32(cpd, e + 16, static_cast<uint32_t>(bodies[i]->size()));
    at += bodies[i]->size();
  }
  cpd.resize(data, 0);
  cpd.insert(cpd.end(), manifest.begin(), manifest.end());
  cpd.insert(cpd.end(), payload.begin(), payload.end());
  return cpd;
}

// A "$FPT" flash partition table with one LTES entry pointing at the directory (8.5 step 3).
Bytes make_fan_table(size_t pad_to = 0) {
  Bytes f;
  put32(f, 0, 0x54504624);
  put32(f, 4, 1);
  f.resize(32, 0);
  f[8] = 0x20;
  f[9] = 0x10;
  f[10] = 32;
  const Bytes cpd = make_cpd();
  f.resize(64, 0);
  f[32] = 'L', f[33] = 'T', f[34] = 'E', f[35] = 'S';
  put32(f, 40, 64);
  put32(f, 44, static_cast<uint32_t>(cpd.size()));
  f.insert(f.end(), cpd.begin(), cpd.end());
  if (pad_to > f.size()) f.resize(pad_to, 0);
  return f;
}

// The CSC's late-binding client (version 2, 8.5.1): checks each request, answers status 0 (or `status`), and can hold a send until
// released (to test the suspend wait).
class FakeCsc final : public hardware::intel_uc::IUcLateBindMei {
 public:
  bool bound() override { return true; }
  bool has_client(UcMeiClient client) override { return client == UcMeiClient::LateBinding; }
  uint32_t mtu(UcMeiClient) override { return 4096; }
  UcMeiResult send(UcMeiClient client, ConstByteView message, uint64_t) override {
    std::unique_lock<std::mutex> lock(mutex_);
    in_send_ = true;
    cv_.notify_all();
    cv_.wait(lock, [&] { return !hold_; });
    in_send_ = false;
    if (client != UcMeiClient::LateBinding) bad_ = true;
    Bytes m(message.data(), message.data() + message.size());
    messages_.push_back(m);
    return UcMeiResult::Ok;
  }
  UcMeiResult receive(UcMeiClient, ByteView buffer, uint32_t* received, uint64_t) override {
    std::lock_guard<std::mutex> lock(mutex_);
    Bytes r(24, 0);
    put32(r, 0, 1);
    r[4] = 1;   // reply
    put32(r, 8, status_);
    put32(r, 12, 1);
    if (buffer.size() < r.size()) return UcMeiResult::Error;
    for (size_t i = 0; i < r.size(); ++i) buffer[i] = r[i];
    *received = static_cast<uint32_t>(r.size());
    return UcMeiResult::Ok;
  }
  void hold(bool on) {
    std::lock_guard<std::mutex> lock(mutex_);
    hold_ = on;
    cv_.notify_all();
  }
  void wait_in_send() {
    std::unique_lock<std::mutex> lock(mutex_);
    cv_.wait(lock, [&] { return in_send_; });
  }
  std::vector<Bytes> messages() {
    std::lock_guard<std::mutex> lock(mutex_);
    return messages_;
  }
  void set_status(uint32_t s) {
    std::lock_guard<std::mutex> lock(mutex_);
    status_ = s;
  }

 private:
  std::mutex mutex_;
  std::condition_variable cv_;
  bool hold_ = false, in_send_ = false, bad_ = false;
  uint32_t status_ = 0;
  std::vector<Bytes> messages_;
};

struct LateBindRig {
  FakeIntelXe2Device dev;
  FakeDriverTime time;
  IntelXe2Mmio mmio{dev.regs, false};
  IntelXe2Pcode pcode{mmio, time};
  drivertest::DmaArena arena{1u << 20};
  IntelXe2LateBind late{pcode, arena};
  uint32_t fans = 2;
  uint32_t capability = (1u << 0) | (1u << 16) | (1u << 3);
  bool fail_fan_command = false;
  std::atomic<uint32_t> fan_reads{0}, capability_reads{0};
  LateBindRig() {
    dev.set_pcode_handler([this](const FakeIntelXe2Device::PcodeRequest& r) {
      FakeIntelXe2Device::PcodeAnswer a;
      if (r.command == 0x5C && r.param1 == 0) {
        ++capability_reads;
        a.data0 = capability;
      } else if (r.command == 0x7D && r.param1 == 4) {
        ++fan_reads;
        a.error = fail_fan_command ? 0x01 : 0;
        a.data0 = fans;
      } else {
        a.error = 0x01;
      }
      return a;
    });
  }
};

void test_late_bind() {
  const Xe2Identity bmg = make_identity(Xe2Platform::Battlemage, 2001, 1301);
  char name[64];
  snprintf(name, sizeof name, "xe/fan_control_8086_%04x_%04x_%04x.bin", bmg.device_id, 0x1d72, 0x1234);
  const Bytes file = make_fan_table();
  const hardware::driver::MemoryFirmwareSource::Image images[] = {{StringView(name), ConstByteView(file.data(), file.size())}};
  hardware::driver::MemoryFirmwareSource source(ArrayView<const hardware::driver::MemoryFirmwareSource::Image>(images, 1));

  CHECK(decode_late_bind_capabilities(0x00080009).fan_supported && decode_late_bind_capabilities(0x00080009).vr_supported &&
        decode_late_bind_capabilities(0x00080009).vr_provisioned && !decode_late_bind_capabilities(0x00080009).fan_provisioned);
  {
    LateBindRig rig;
    FakeCsc csc;
    CHECK(rig.late.load(bmg, source, 0x1d72, 0x1234) == UcLateBindStatus::Ok);
    CHECK(rig.fan_reads == 1 && rig.capability_reads == 1);
    const LateBindCapabilities& caps = rig.late.capabilities();
    CHECK(caps.read && caps.fan_supported && caps.fan_provisioned && caps.vr_supported && !caps.vr_provisioned && caps.raw == 0x10009);
    CHECK(rig.late.state().loaded() && rig.late.state().fan_count() == 2 && rig.late.state().version() == (UcVersion{2, 7, 1, 33}));
    CHECK(rig.late.push(csc, rig.time) == UcLateBindStatus::Ok);
    const std::vector<Bytes> sent = csc.messages();
    CHECK(sent.size() == 1);
    if (sent.size() == 1) {
      const Bytes& m = sent[0];
      // 8.5.1 version 2: command 1, request flags 0, type 1 (fan control), first and last chunk, persistent clear, sizes, the file.
      CHECK(get32(m, 0) == 1 && m[4] == 0 && get32(m, 8) == 1 && get32(m, 12) == ((1u << 1) | (1u << 2)));
      CHECK(get32(m, 20) == file.size() && get32(m, 24) == file.size() && m.size() == 28 + file.size());
      CHECK(Bytes(m.begin() + 28, m.end()) == file);
    }
    // Suspend, then a resume that kept power: nothing is sent; push() while suspended is refused.
    rig.late.suspend();
    CHECK(rig.late.push(csc, rig.time) == UcLateBindStatus::Busy);
    CHECK(rig.late.resume(false, csc, rig.time) == UcLateBindStatus::Ok && csc.messages().size() == 1);
    // A resume from D3cold pushes again.
    rig.late.suspend();
    CHECK(rig.late.resume(true, csc, rig.time) == UcLateBindStatus::Ok && csc.messages().size() == 2);
    // A firmware error ends pushing for this boot (IntelUc's rule); later resumes report NotLoaded.
    csc.set_status(7);
    CHECK(rig.late.push(csc, rig.time) == UcLateBindStatus::FirmwareStatus && rig.late.state().firmware_status() == 7);
    CHECK(rig.late.resume(true, csc, rig.time) == UcLateBindStatus::NotLoaded);
  }
  {
    // suspend() waits for a push in progress (step 5).
    LateBindRig rig;
    FakeCsc csc;
    CHECK(rig.late.load(bmg, source, 0x1d72, 0x1234) == UcLateBindStatus::Ok);
    csc.hold(true);
    std::atomic<int> pushed{-1};
    std::thread pusher([&] { pushed = static_cast<int>(rig.late.push(csc, rig.time)); });
    csc.wait_in_send();
    std::atomic<bool> suspended{false};
    std::thread suspender([&] {
      rig.late.suspend();
      suspended = true;
    });
    std::this_thread::sleep_for(std::chrono::milliseconds(30));
    CHECK(!suspended);   // still waiting for the reply
    csc.hold(false);
    pusher.join();
    suspender.join();
    CHECK(suspended && pushed == static_cast<int>(UcLateBindStatus::Ok));
  }
  {
    // Not Battlemage: no pcode traffic at all.
    LateBindRig rig;
    const Xe2Identity lnl = make_identity(Xe2Platform::LunarLake, 2004, 2000);
    CHECK(rig.late.load(lnl, source, 0x1d72, 0x1234) == UcLateBindStatus::NotApplicable);
    CHECK(rig.dev.pcode_commands() == 0);
    CHECK(rig.late.load(Xe2Identity{}, source, 0, 0) == UcLateBindStatus::NotApplicable);
    FakeCsc csc;
    CHECK(rig.late.push(csc, rig.time) == UcLateBindStatus::NotLoaded && csc.messages().empty());
    CHECK(rig.late.resume(true, csc, rig.time) == UcLateBindStatus::NotLoaded);
  }
  {
    // Step 1: no fans, or a failing fan command: skipped.
    LateBindRig rig;
    rig.fans = 0;
    CHECK(rig.late.load(bmg, source, 0x1d72, 0x1234) == UcLateBindStatus::NotApplicable);
    LateBindRig rig2;
    rig2.fail_fan_command = true;
    CHECK(rig2.late.load(bmg, source, 0x1d72, 0x1234) == UcLateBindStatus::NotApplicable);
    // The capability word failing is only reported (not read).
    LateBindRig rig3;
    rig3.dev.set_pcode_handler([](const FakeIntelXe2Device::PcodeRequest& r) {
      FakeIntelXe2Device::PcodeAnswer a;
      a.error = r.command == 0x7D ? 0 : 0x04;
      a.data0 = 1;
      return a;
    });
    CHECK(rig3.late.load(bmg, source, 0x1d72, 0x1234) == UcLateBindStatus::Ok && !rig3.late.capabilities().read);
  }
  {
    // Step 2: another board has no file (not an error); step 3: too large, or not a partition table.
    LateBindRig rig;
    CHECK(rig.late.load(bmg, source, 0x1d72, 0x9999) == UcLateBindStatus::NoFile);
    const Bytes big = make_fan_table(4097);
    const Bytes four_k = make_fan_table(4096);
    Bytes broken = file;
    broken[0] ^= 1;
    const hardware::driver::MemoryFirmwareSource::Image one[] = {{StringView(name), ConstByteView(big.data(), big.size())}};
    hardware::driver::MemoryFirmwareSource big_source(ArrayView<const hardware::driver::MemoryFirmwareSource::Image>(one, 1));
    CHECK(rig.late.load(bmg, big_source, 0x1d72, 0x1234) == UcLateBindStatus::TooLarge);
    const hardware::driver::MemoryFirmwareSource::Image two[] = {{StringView(name), ConstByteView(four_k.data(), four_k.size())}};
    hardware::driver::MemoryFirmwareSource four_k_source(ArrayView<const hardware::driver::MemoryFirmwareSource::Image>(two, 1));
    CHECK(rig.late.load(bmg, four_k_source, 0x1d72, 0x1234) == UcLateBindStatus::Ok);
    const hardware::driver::MemoryFirmwareSource::Image three[] = {{StringView(name), ConstByteView(broken.data(), broken.size())}};
    hardware::driver::MemoryFirmwareSource broken_source(ArrayView<const hardware::driver::MemoryFirmwareSource::Image>(three, 1));
    CHECK(rig.late.load(bmg, broken_source, 0x1d72, 0x1234) == UcLateBindStatus::BadImage);
  }
  {
    // Every truncation of the file and every bit flip of its headers is rejected or parsed without reading outside it.
    LateBindRig rig;
    for (size_t n = 0; n < file.size(); ++n) {
      const hardware::driver::MemoryFirmwareSource::Image cut[] = {{StringView(name), ConstByteView(file.data(), n)}};
      hardware::driver::MemoryFirmwareSource cut_source(ArrayView<const hardware::driver::MemoryFirmwareSource::Image>(cut, 1));
      const UcLateBindStatus s = rig.late.load(bmg, cut_source, 0x1d72, 0x1234);
      CHECK(s == UcLateBindStatus::BadImage || s == UcLateBindStatus::NoFile);
    }
    for (size_t bit = 0; bit < 8 * 140; ++bit) {
      Bytes flipped = file;
      flipped[bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
      const hardware::driver::MemoryFirmwareSource::Image f[] = {{StringView(name), ConstByteView(flipped.data(), flipped.size())}};
      hardware::driver::MemoryFirmwareSource flipped_source(ArrayView<const hardware::driver::MemoryFirmwareSource::Image>(f, 1));
      const UcLateBindStatus s = rig.late.load(bmg, flipped_source, 0x1d72, 0x1234);
      CHECK(s == UcLateBindStatus::Ok || s == UcLateBindStatus::BadImage);
    }
  }
}

}  // namespace

int main() {
  test_uc_platform();
  test_files();
  test_guc_klvs();
  test_guc_reset();
  test_gsc_load_hold();
  test_late_bind();
  if (g_failed) {
    printf("IntelXe2FirmwareTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelXe2FirmwareTest: all passed\n");
  return 0;
}
