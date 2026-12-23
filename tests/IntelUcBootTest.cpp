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

// The GuC boot (docs/Hardware/Intel/GuCHuC.md 7.3, 7.4, and the HuC DMA load of 7.5): the boot parameter words per platform, then
// IntelUcLoader against the GuC shim model of tests/FakeIntelUcGuc.hpp: the exact register sequence, the Gen9 and Xe2 variants, signatures
// by value and by address, the HuC copy before the GuC, Wa_14025883347, and every way a boot fails or times out.
#include <stdint.h>
#include <stdio.h>
#include <deque>
#include <vector>
#include "FakeDriverTime.hpp"
#include "FakeIntelUcGuc.hpp"
#include "FakeIntelUcImages.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcBootParams.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcLoader.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcWopcm.hpp"
#include "RegisterModel.hpp"

using namespace hardware::intel_uc;
using namespace drivertest;
using W = RegisterModel::Write;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

UcPlatform platform(UcPlatformId id, uint16_t graphics, uint16_t media, uint8_t compute = 0, bool media_gt = false) {
  UcPlatform p;
  p.platform = id;
  p.graphics_ip = graphics;
  p.media_ip = media;
  p.compute_engines = compute;
  p.media_gt = media_gt;
  p.pci_device = 0x9A49;
  p.pci_revision = 1;
  return p;
}

void test_log_params() {
  uint32_t word = 0;
  // xe's sizes: crash 16 KiB (4 units of 4 KiB), events 64 KiB (16 units), capture 1 MiB (1 unit of 1 MiB).
  CHECK(uc_log_params(0x200000, UcLogSections{16 * 1024, 64 * 1024, 1024 * 1024}, &word));
  CHECK(word == (0x200000u | 1 | 2 | 4 | (3u << 4) | (15u << 6) | (0u << 10)));
  // Debug sizes: crash 1 MiB and events 8 MiB in MiB units; capture 2 MiB.
  CHECK(uc_log_params(0x1000, UcLogSections{1024 * 1024, 8 * 1024 * 1024, 2 * 1024 * 1024}, &word));
  CHECK(word == (0x1000u | 1 | 2 | 4 | 8 | (0u << 4) | (7u << 6) | (1u << 10)));
  // Crash in MiB but events not: both fall back to 4 KiB units.
  CHECK(uc_log_params(0x1000, UcLogSections{16 * 1024, 64 * 1024, 4 * 4096}, &word));
  CHECK((word & 8) == 0 && (word & 4) == 0 && ((word >> 10) & 3) == 3);
  // Not expressible: 128 KiB of events is 32 units of 4 KiB and no whole MiB; 20 KiB crash is 5 units; zero; odd sizes; unaligned buffer.
  CHECK(!uc_log_params(0x1000, UcLogSections{16 * 1024, 128 * 1024, 1024 * 1024}, &word));
  CHECK(!uc_log_params(0x1000, UcLogSections{20 * 1024, 64 * 1024, 1024 * 1024}, &word));
  CHECK(!uc_log_params(0x1000, UcLogSections{0, 64 * 1024, 1024 * 1024}, &word));
  CHECK(!uc_log_params(0x1000, UcLogSections{16 * 1024, 64 * 1024 + 4, 1024 * 1024}, &word));
  CHECK(!uc_log_params(0x1800, UcLogSections{}, &word));
  CHECK(!uc_log_params(0x1000, UcLogSections{16 * 1024, 64 * 1024, 5 * 1024 * 1024}, &word));
}

void test_flags() {
  const UcVersion v = UcVersion{70, 44, 1, 0};
  CHECK(uc_workaround_flags(platform(UcPlatformId::TigerLake, 1200, 1200), v) == (kWaPreParser | kWaPollcs));
  CHECK(uc_workaround_flags(platform(UcPlatformId::IceLake, 1100, 1100), v) == (kWaPreParser | kWaPollcs | kWaEnableTscCheckOnRc6));   // i915: GuC >= 70.7
  CHECK(uc_workaround_flags(platform(UcPlatformId::IceLake, 1100, 1100), UcVersion{70, 6, 0, 0}) == (kWaPreParser | kWaPollcs));
  CHECK(uc_workaround_flags(platform(UcPlatformId::Skylake, 900, 900), v) == (kWaPreParser | kWaEnableTscCheckOnRc6));
  UcPlatform dg2 = platform(UcPlatformId::Dg2, 1255, 1255, 4);
  CHECK(uc_workaround_flags(dg2, v) == (kWaDualQueue | kWaPreParser | kWaHoldCcsSwitchout | kWaEnableTscCheckOnRc6));
  dg2.dg2_g11 = true;
  CHECK(uc_workaround_flags(dg2, v) & kWaContextIsolation);
  CHECK(uc_workaround_flags(platform(UcPlatformId::MeteorLake, 1270, 1300, 1), v) == (kWaDualQueue | kWaEnableTscCheckOnRc6));
  CHECK(uc_workaround_flags(platform(UcPlatformId::MeteorLake, 1270, 1300, 0, true), v) == kWaEnableTscCheckOnRc6);   // media 13.00 row
  CHECK(uc_workaround_flags(platform(UcPlatformId::LunarLake, 2004, 2000, 1), v) == kWaDualQueue);
  UcPlatform lnl_media = platform(UcPlatformId::LunarLake, 2004, 2000, 0, true);
  CHECK(uc_workaround_flags(lnl_media, v) == 0);
  lnl_media.psmi_enabled = true;
  CHECK(uc_workaround_flags(lnl_media, v) == kWaSaveRestoreMcfgRegAtMc6);
  UcPlatform ptl_media = platform(UcPlatformId::PantherLake, 3000, 3000, 0, true);
  ptl_media.psmi_enabled = true;
  ptl_media.media_stepping = kSteppingA0;
  CHECK(uc_workaround_flags(ptl_media, v) == kWaSaveRestoreMcfgRegAtMc6);
  ptl_media.media_stepping = kSteppingB0;   // A0..B0 excludes B0
  CHECK(uc_workaround_flags(ptl_media, v) == 0);
  UcPlatform pvc = platform(UcPlatformId::Pvc, 1260, 1260, 4);
  pvc.has_render = false;
  CHECK(uc_workaround_flags(pvc, v) == (kWaPreParser | kWaRcsRegsInCcsRegsList));
  pvc.has_render = true;
  CHECK(uc_workaround_flags(pvc, v) == kWaPreParser);

  UcBootOptions o;
  CHECK(uc_feature_flags(platform(UcPlatformId::TigerLake, 1200, 1200), v, o) == (kFeatureEnableSlpc | kFeatureEnableLiteRestore));
  o.slpc = false;
  o.disable_scheduler = true;
  o.pxp_ctl = true;
  o.psmi_logging = true;
  o.l2flush_opt = true;
  CHECK(uc_feature_flags(platform(UcPlatformId::TigerLake, 1200, 1200), v, o) ==
        (kFeatureEnableLiteRestore | kFeatureDisableScheduler | kFeatureEnableGucPxpCtl | kFeatureEnablePsmiLogging | kFeatureEnableL2flushOpt));
  o = UcBootOptions();
  o.multi_queue = false;
  CHECK(uc_feature_flags(platform(UcPlatformId::TigerLake, 1200, 1200), UcVersion{70, 65, 0, 0}, o) & kFeatureDisableMultiQueue);
  CHECK(!(uc_feature_flags(platform(UcPlatformId::TigerLake, 1200, 1200), UcVersion{70, 66, 0, 0}, o) & kFeatureDisableMultiQueue));
  // Main GAM controller queues: IP 35 and later; a media GT of media 35 only with sub-IP flag 0.
  o = UcBootOptions();
  CHECK(uc_feature_flags(platform(UcPlatformId::NovaLakeP, 3510, 3500), v, o) & kFeatureMainGamctrlQueues);
  CHECK(!(uc_feature_flags(platform(UcPlatformId::PantherLake, 3000, 3000), v, o) & kFeatureMainGamctrlQueues));
  UcPlatform nvl_media = platform(UcPlatformId::NovaLakeP, 3510, 3500, 0, true);
  CHECK(uc_uses_main_gamctrl_queues(nvl_media));
  nvl_media.gmd_sub_ip_flag = 1;
  CHECK(!uc_uses_main_gamctrl_queues(nvl_media));
  nvl_media.gmd_sub_ip_flag = 7;
  CHECK(!uc_uses_main_gamctrl_queues(nvl_media));
  nvl_media.media_ip = 3600;
  CHECK(uc_uses_main_gamctrl_queues(nvl_media));
  CHECK(!uc_uses_main_gamctrl_queues(platform(UcPlatformId::NovaLakeP, 3510, 3500, 0, true)) == false);

  // DEBUG word.
  o = UcBootOptions();
  CHECK(uc_debug_flags(o) == kDebugLogDisabled);
  o.log_level = 1;
  CHECK(uc_debug_flags(o) == kDebugLogDisabled);
  o.log_level = 2;
  CHECK(uc_debug_flags(o) == 0);
  o.log_level = 5;
  CHECK(uc_debug_flags(o) == 3);
  o.log_level = 200;
  CHECK(uc_debug_flags(o) == 3);
  o.log_level = 3;
  o.profile = true;
  CHECK(uc_debug_flags(o) == (1 | kDebugProfileEnabled));
}

void test_build() {
  const UcPlatform tgl = platform(UcPlatformId::TigerLake, 1200, 1200);
  UcBootOptions o;
  o.ads_ggtt = 0x300000;
  o.log_ggtt = 0x200000;
  uint32_t params[kBootParamCount];
  CHECK(uc_build_boot_params(tgl, UcVersion{70, 44, 1, 0}, o, params) == UcBootParamError::None);
  CHECK(params[kParamLog] == (0x200000u | 0x3F7));
  CHECK(params[kParamWa] == (kWaPreParser | kWaPollcs));
  CHECK(params[kParamFeature] == (kFeatureEnableSlpc | kFeatureEnableLiteRestore));
  CHECK(params[kParamDebug] == kDebugLogDisabled);
  CHECK(params[kParamAds] == (0x300u << 1));
  CHECK(params[kParamDevid] == 0x9A490001);
  for (uint32_t i = 6; i < kBootParamCount; ++i) CHECK(params[i] == 0);
  // The minimal load: only log, debug, ADS and device id.
  o.minimal = true;
  CHECK(uc_build_boot_params(tgl, UcVersion{70, 44, 1, 0}, o, params) == UcBootParamError::None);
  CHECK(params[kParamWa] == 0 && params[kParamFeature] == 0 && params[kParamAds] != 0 && params[kParamDevid] != 0 && params[kParamLog] != 0);
  // No log buffer: LOG_PARAMS 0.
  o.log_ggtt = 0;
  CHECK(uc_build_boot_params(tgl, UcVersion{70, 44, 1, 0}, o, params) == UcBootParamError::None && params[kParamLog] == 0);
  // Bad addresses and sizes.
  o.ads_ggtt = 0;
  CHECK(uc_build_boot_params(tgl, UcVersion{}, o, params) == UcBootParamError::AdsAddress);
  o.ads_ggtt = 0x300800;
  CHECK(uc_build_boot_params(tgl, UcVersion{}, o, params) == UcBootParamError::AdsAddress);
  o.ads_ggtt = 0xFEE00000;
  CHECK(uc_build_boot_params(tgl, UcVersion{}, o, params) == UcBootParamError::AdsAddress);
  o.ads_ggtt = 0xFEDFF000;
  CHECK(uc_build_boot_params(tgl, UcVersion{}, o, params) == UcBootParamError::None && params[kParamAds] == (0xFEDFFu << 1));
  o.log_ggtt = 0xFEDFF000;   // the log buffer would run past the GuC's reach
  CHECK(uc_build_boot_params(tgl, UcVersion{}, o, params) == UcBootParamError::LogAddress);
  o.log_ggtt = 0x200000;
  o.log.event_bytes = 128 * 1024;
  CHECK(uc_build_boot_params(tgl, UcVersion{}, o, params) == UcBootParamError::LogSize);
}

// The memory the model's DMA reads: one firmware buffer per GGTT address.
struct Memory {
  struct Buffer {
    uint64_t ggtt;
    std::vector<uint8_t> bytes;
  };
  std::deque<Buffer> buffers;   // (a deque: views of earlier buffers stay valid when one is added)
  const uint8_t* at(uint64_t ggtt, uint64_t bytes) const {
    for (const Buffer& b : buffers)
      if (ggtt >= b.ggtt && ggtt - b.ggtt <= b.bytes.size() && bytes <= b.bytes.size() - (ggtt - b.ggtt)) return b.bytes.data() + (ggtt - b.ggtt);
    return nullptr;
  }
};

struct Rig {
  FakeDriverTime time;
  FakeIntelUcGuc guc;
  Memory memory;
  UcPlatform p;
  UcLoader loader;
  uint32_t params[kBootParamCount] = {};

  explicit Rig(const UcPlatform& platform) : guc(time, uc_is_gen9(platform), platform.media_gt), p(platform), loader(guc.gt, time, p) {
    guc.memory = [this](uint64_t ggtt, uint64_t bytes) { return memory.at(ggtt, bytes); };
    guc.gt.poke(reg::kPmintrmsk, 0x201);
    UcBootOptions o;
    o.ads_ggtt = 0x300000;
    (void)uc_build_boot_params(p, UcVersion{70, 44, 1, 0}, o, params);
  }
  // The driver's view of the file (what it reads the signature from) and the copy in GGTT memory (what the GuC's DMA reads) are the same
  // bytes, as on the hardware; `driver_copy` keeps a separate copy for the driver, to make the two differ.
  std::deque<std::vector<uint8_t>> driver_copies;
  UcUpload upload(const std::vector<uint8_t>& file, uint64_t ggtt, bool huc_cpd = false, bool driver_copy = false) {
    memory.buffers.push_back({ggtt, file});
    UcUpload u;
    u.ggtt = ggtt;
    const std::vector<uint8_t>& seen = driver_copy ? driver_copies.emplace_back(file) : memory.buffers.back().bytes;
    u.image = ConstByteView(seen.data(), seen.size());
    if (huc_cpd) {
      UcHucImage huc;
      CHECK(uc_parse_huc(u.image, true, &huc) == UcImageError::None);
      u.css = huc.css;
    } else {
      CHECK(uc_parse_css(u.image, 0, false, &u.css) == UcImageError::None);
    }
    return u;
  }
  bool lock_wopcm(uint32_t guc_upload, uint32_t huc_upload = 0) {
    UcWopcmLayout layout;
    return uc_wopcm_program(guc.gt, p, guc_upload, huc_upload, &layout) == UcWopcmError::None;
  }
};

void test_guc_boot() {
  Rig rig(platform(UcPlatformId::TigerLake, 1200, 1200));
  const UcUpload guc = rig.upload(make_css(), 0x400000);
  CHECK(rig.lock_wopcm(guc.css.upload_size()));
  CHECK(rig.loader.reset_guc() == UcLoadError::None);
  CHECK(rig.guc.gt.writes_to(reg::kGdrst) == std::vector<uint64_t>{1u << 3});
  CHECK(rig.guc.gt.writes_to(reg::kGucMaxIdleCount).empty());   // Wa_14025883347 does not apply to Tiger Lake
  rig.guc.gt.clear_log();
  UcGucStatus status;
  const uint64_t before = rig.time.now_us();
  CHECK(rig.loader.load_guc(guc, rig.params, &status) == UcLoadError::None);
  CHECK(status.ukernel == 0xF0 && status.bootrom == 0x76 && status.auth == kAuthGood && !status.in_reset);
  CHECK(rig.time.now_us() - before >= 50'000);   // the model boots in 50 ms
  // The exact order of 7.4 steps 2 to 5.
  std::vector<W> want = {{reg::kSoftScratch(0), 0}};
  for (uint32_t i = 0; i < kBootParamCount; ++i) want.push_back({reg::kSoftScratch(1 + i), rig.params[i]});
  want.push_back({reg::kGucShimControl, 0x8607});
  want.push_back({reg::kGtPmConfig, 1});
  want.push_back({reg::kPmintrmsk, 0x001});
  for (uint32_t i = 0; i < 64; ++i) {
    const uint8_t* s = guc.image.data() + guc.css.signature_offset() + 4 * i;
    want.push_back({reg::kUosRsaScratch(i), uint32_t{s[0]} | uint32_t{s[1]} << 8 | uint32_t{s[2]} << 16 | uint32_t{s[3]} << 24});
  }
  want.push_back({reg::kDmaAddr0Low, 0x400000});
  want.push_back({reg::kDmaAddr0High, 8u << 16});
  want.push_back({reg::kDmaAddr1Low, 0x2000});
  want.push_back({reg::kDmaAddr1High, 7u << 16});
  want.push_back({reg::kDmaCopySize, 128 + 256});
  want.push_back({reg::kDmaCtrl, 0x00110011});
  want.push_back({reg::kDmaCtrl, 0x00100000});
  CHECK(rig.guc.gt.wrote_exactly(want));
  CHECK(rig.guc.copies.size() == 1 && rig.guc.copies[0].size == 384);
  CHECK(rig.guc.violations().empty());
}

void test_gen9_and_xe2() {
  {
    Rig rig(platform(UcPlatformId::Skylake, 900, 900));
    const UcUpload guc = rig.upload(make_css(), 0x100000);
    CHECK(rig.lock_wopcm(guc.css.upload_size()));
    CHECK(rig.loader.reset_guc() == UcLoadError::None);
    CHECK(rig.guc.gt.writes_to(reg::kGdrst) == std::vector<uint64_t>{1u << 5});
    UcGucStatus status;
    CHECK(rig.loader.load_guc(guc, rig.params, &status) == UcLoadError::None);
    CHECK(rig.guc.gt.writes_to(reg::kMisccpctl) == std::vector<uint64_t>{1u << 4});
    CHECK(rig.guc.gt.writes_to(reg::kGucAratC6dis) == std::vector<uint64_t>{0x1FF});
    CHECK(rig.guc.gt.writes_to(reg::kGtPmConfig) == std::vector<uint64_t>{1});
    CHECK(rig.guc.gt.wrote_in_order({{reg::kGucShimControl, 0x8607}, {reg::kGtPmConfig, 1}, {reg::kPmintrmsk, 1}, {reg::kMisccpctl, 0x10}, {reg::kGucAratC6dis, 0x1FF}}));
    CHECK(rig.guc.violations().empty());
  }
  {
    Rig rig(platform(UcPlatformId::Broxton, 900, 900));
    const UcUpload guc = rig.upload(make_css(), 0x100000);
    CHECK(rig.lock_wopcm(guc.css.upload_size()));
    CHECK(rig.loader.reset_guc() == UcLoadError::None);
    UcGucStatus status;
    CHECK(rig.loader.load_guc(guc, rig.params, &status) == UcLoadError::None);
    CHECK(rig.guc.gt.writes_to(kGtPmConfigGen9Lp) == std::vector<uint64_t>{1} && rig.guc.gt.writes_to(reg::kGtPmConfig).empty());
  }
  {
    UcPlatform lnl = platform(UcPlatformId::LunarLake, 2004, 2000);
    lnl.uc_mocs_index = 3;
    Rig rig(lnl);
    CHECK(rig.loader.shim_control_value() == (0x8602u | (3u << 24)));
    const UcUpload guc = rig.upload(make_css(), 0x800000);
    CHECK(rig.lock_wopcm(guc.css.upload_size()));
    CHECK(rig.loader.reset_guc() == UcLoadError::None);
    UcGucStatus status;
    CHECK(rig.loader.load_guc(guc, rig.params, &status) == UcLoadError::None);
    CHECK(rig.guc.gt.writes_to(reg::kGucShimControl) == std::vector<uint64_t>{0x03008602});
    CHECK(rig.guc.gt.writes_to(reg::kMisccpctl).empty());
  }
  {
    FakeDriverTime time;
    RegisterModel gt("gt", 0x400000);
    CHECK(UcLoader(gt, time, platform(UcPlatformId::Dg2, 1255, 1255)).shim_control_value() == 0x8602);   // 12.55: no pre-12.50 bits
    CHECK(UcLoader(gt, time, platform(UcPlatformId::TigerLake, 1200, 1200)).shim_control_value() == 0x8607);
  }
}

void test_large_signature() {
  Rig rig(platform(UcPlatformId::TigerLake, 1200, 1200));
  CssSpec spec;
  spec.key_dwords = 96;
  spec.modulus_dwords = 96;
  const UcUpload guc = rig.upload(make_css(spec), 0x400000);
  CHECK(rig.lock_wopcm(guc.css.upload_size()));
  CHECK(rig.loader.reset_guc() == UcLoadError::None);
  rig.guc.gt.clear_log();
  UcGucStatus status;
  CHECK(rig.loader.load_guc(guc, rig.params, &status) == UcLoadError::None);
  CHECK(rig.guc.gt.writes_to(reg::kUosRsaScratch(0)) == std::vector<uint64_t>{0x400000 + 128 + 256});
  CHECK(rig.guc.gt.writes_to(reg::kUosRsaScratch(1)).empty());
}

void test_boot_failures() {
  // A corrupt signature byte: the boot ROM reports RSA_FAILED.
  {
    Rig rig(platform(UcPlatformId::TigerLake, 1200, 1200));
    std::vector<uint8_t> file = make_css();
    UcUpload guc = rig.upload(file, 0x400000, false, true);
    rig.memory.buffers.back().bytes[guc.css.signature_offset() + 17] ^= 0x40;   // what the GuC reads differs from what the driver read
    CHECK(rig.lock_wopcm(guc.css.upload_size()));
    CHECK(rig.loader.reset_guc() == UcLoadError::None);
    UcGucStatus status;
    CHECK(rig.loader.load_guc(guc, rig.params, &status) == UcLoadError::BootFailed);
    CHECK(status.bootrom == 0x50 && status.auth == kAuthBad);
    CHECK(rig.time.total_delay_us() < 100'000);   // a failure value ends the wait at once
  }
  // The firmware rejects the ADS.
  {
    Rig rig(platform(UcPlatformId::TigerLake, 1200, 1200));
    rig.guc.boot_ukernel = 0x71;
    const UcUpload guc = rig.upload(make_css(), 0x400000);
    CHECK(rig.lock_wopcm(guc.css.upload_size()));
    CHECK(rig.loader.reset_guc() == UcLoadError::None);
    UcGucStatus status;
    CHECK(rig.loader.load_guc(guc, rig.params, &status) == UcLoadError::BootFailed && status.ukernel == 0x71);
  }
  // Never ready: 3 s polled every 10 ms.
  {
    Rig rig(platform(UcPlatformId::TigerLake, 1200, 1200));
    rig.guc.boot_ukernel = 0x50;   // DPC_READY, not a final value
    const UcUpload guc = rig.upload(make_css(), 0x400000);
    CHECK(rig.lock_wopcm(guc.css.upload_size()));
    CHECK(rig.loader.reset_guc() == UcLoadError::None);
    UcGucStatus status;
    const uint64_t before = rig.time.now_us();
    CHECK(rig.loader.load_guc(guc, rig.params, &status) == UcLoadError::BootTimeout && status.ukernel == 0x50);
    CHECK(rig.time.now_us() - before >= 3'000'000 && rig.time.now_us() - before < 3'100'000);
  }
  // The WOPCM was never programmed: the boot ROM refuses.
  {
    Rig rig(platform(UcPlatformId::TigerLake, 1200, 1200));
    const UcUpload guc = rig.upload(make_css(), 0x400000);
    CHECK(rig.loader.reset_guc() == UcLoadError::None);
    UcGucStatus status;
    CHECK(rig.loader.load_guc(guc, rig.params, &status) == UcLoadError::BootFailed && status.bootrom == 0x74);
  }
  // Reset that never completes.
  {
    Rig rig(platform(UcPlatformId::TigerLake, 1200, 1200));
    rig.guc.reset_sticks = true;
    CHECK(rig.loader.reset_guc() == UcLoadError::ResetTimeout);
    CHECK(rig.time.total_delay_us() >= kGucResetTimeoutUs);
  }
  // Reset completes but the GuC does not show MIA_IN_RESET.
  {
    FakeDriverTime time;
    RegisterModel gt("gt", 0x400000);
    gt.define(reg::kGdrst).self_clearing(1u << 3);   // the reset ends, but GUC_STATUS stays 0
    UcLoader loader(gt, time, platform(UcPlatformId::TigerLake, 1200, 1200));
    CHECK(loader.reset_guc() == UcLoadError::NotInReset);
  }
  // A dead device (all-ones): the reset bit never reads clear.
  {
    Rig rig(platform(UcPlatformId::TigerLake, 1200, 1200));
    rig.guc.gt.set_dead(true);
    CHECK(rig.loader.reset_guc() == UcLoadError::ResetTimeout);
  }
  // DMA that never completes: 100 ms, then the move flag is cleared anyway.
  {
    Rig rig(platform(UcPlatformId::TigerLake, 1200, 1200));
    rig.guc.dma_sticks = true;
    const UcUpload guc = rig.upload(make_css(), 0x400000);
    CHECK(rig.lock_wopcm(guc.css.upload_size()));
    CHECK(rig.loader.reset_guc() == UcLoadError::None);
    UcGucStatus status;
    const uint64_t before = rig.time.now_us();
    CHECK(rig.loader.load_guc(guc, rig.params, &status) == UcLoadError::DmaTimeout);
    CHECK(rig.time.now_us() - before >= kDmaTimeoutUs);
    CHECK(rig.guc.gt.writes_to(reg::kDmaCtrl).back() == 0x00100000);
  }
  // Uploads that cannot be loaded.
  {
    Rig rig(platform(UcPlatformId::TigerLake, 1200, 1200));
    UcUpload empty;
    UcGucStatus status;
    CHECK(rig.loader.load_guc(empty, rig.params, &status) == UcLoadError::BadImage);
    CHECK(rig.loader.upload_huc(empty) == UcLoadError::BadImage);
    UcUpload guc = rig.upload(make_css(), 0x400000);
    guc.image = guc.image.first(guc.css.signature_offset() + 100);   // the signature is not all there
    CHECK(rig.loader.write_signature(guc) == UcLoadError::BadImage);
    CHECK(rig.loader.dma_copy(0x400000, 0x2000, 0, 0x10) == UcLoadError::BadImage);
    CHECK(rig.loader.dma_copy(uint64_t{1} << 48, 0x2000, 4, 0x10) == UcLoadError::BadImage);
    CssSpec spec;
    spec.key_dwords = 96;
    spec.modulus_dwords = 96;
    UcUpload big = rig.upload(make_css(spec), 0xFEDFFF00);
    CHECK(rig.loader.write_signature(big) == UcLoadError::BadImage);   // the signature's address is beyond the GuC's reach
    CHECK(rig.guc.gt.writes_to(reg::kUosRsaScratch(0)).empty());
  }
}

void test_huc_then_guc() {
  UcPlatform mtl_media = platform(UcPlatformId::MeteorLake, 1270, 1300, 0, true);
  Rig rig(mtl_media);
  const UcUpload huc = rig.upload(make_huc_cpd(), 0x500000, true);
  const UcUpload guc = rig.upload(make_css(), 0x600000);
  CHECK(rig.lock_wopcm(guc.css.upload_size(), huc.css.upload_size()));
  CHECK((rig.guc.gt.peek(reg::kDmaGucWopcmOffset) & 2) != 0);   // the GuC DMA loads the HuC
  CHECK(rig.loader.reset_guc() == UcLoadError::None);
  CHECK(rig.loader.upload_huc(huc) == UcLoadError::None);
  UcGucStatus status;
  CHECK(rig.loader.load_guc(guc, rig.params, &status) == UcLoadError::None);
  CHECK(rig.guc.copies.size() == 2);
  CHECK(rig.guc.copies[0].source == 0x500000 + huc.css.css_offset && rig.guc.copies[0].size == huc.css.upload_size());
  CHECK(rig.guc.copies[0].destination_low == 0 && (rig.guc.copies[0].flags & 0x200) && !(rig.guc.copies[0].flags & 0x10));
  CHECK(rig.guc.copies[1].source == 0x600000 && (rig.guc.copies[1].flags & 0x10));
  CHECK(rig.guc.gt.wrote_in_order({{reg::kDmaCtrl, 0x02010201}, {reg::kDmaCtrl, 0x02000000}, {reg::kDmaCtrl, 0x00110011}, {reg::kDmaCtrl, 0x00100000}}));
  CHECK(rig.guc.violations().empty());
  // The media GT's MMIO base is the caller's (a RegisterWindow at 0x380000); the loader uses the same offsets.
}

void test_wa_14025883347() {
  UcPlatform lnl = platform(UcPlatformId::LunarLake, 2004, 2000);
  Rig rig(lnl);
  // A GuC that is running a valid image, still saving its SRAM for 2 ms.
  rig.guc.gt.poke(reg::kGucStatus, 0xF0u << 8);
  rig.guc.gt.poke(reg::kBootHashChk, 1u << 31);
  rig.guc.gt.poke(reg::kGucSramStatus, 0x180);
  rig.time.at(2'000, [&] { rig.guc.gt.poke(reg::kGucSramStatus, 0); });
  CHECK(rig.loader.reset_guc() == UcLoadError::None);
  CHECK(rig.guc.gt.wrote_in_order({{reg::kGucMaxIdleCount, 0x80000000}, {reg::kGdrst, 1u << 3}}));
  CHECK(rig.time.total_delay_us() >= 2'000);
  // In reset already, or no valid image: nothing but the reset.
  Rig idle(lnl);
  CHECK(idle.loader.reset_guc() == UcLoadError::None);
  CHECK(idle.guc.gt.writes_to(reg::kGucMaxIdleCount).empty());
  // The waits are waits, not conditions: SRAM never idle still resets (after 100 ms + 5 ms at most).
  Rig stuck(lnl);
  stuck.guc.gt.poke(reg::kGucStatus, 0x02u << 8);   // ukernel never reaches 0xF0
  stuck.guc.gt.poke(reg::kBootHashChk, 1u << 31);
  stuck.guc.gt.poke(reg::kGucSramStatus, 0x80);
  CHECK(stuck.loader.reset_guc() == UcLoadError::None);
  CHECK(stuck.time.total_delay_us() >= kIdleFlowReadyTimeoutUs + kSramIdleTimeoutUs);
  CHECK(stuck.guc.resets == 1);
}

void test_status_decoding() {
  const UcGucStatus s = uc_decode_guc_status((2u << 30) | (5u << 16) | (0xF0u << 8) | (0x76u << 1) | 1);
  CHECK(s.auth == 2 && s.mia == 5 && s.ukernel == 0xF0 && s.bootrom == 0x76 && s.in_reset);
  for (uint32_t v : {0x02, 0x03, 0x04, 0x07, 0x08, 0x60, 0x70, 0x71, 0x73, 0x74, 0x75, 0x76}) CHECK(uc_ukernel_is_failure(static_cast<uint8_t>(v)));
  for (uint32_t v : {0x00, 0x01, 0x05, 0x06, 0x10, 0x50, 0x72, 0xF0}) CHECK(!uc_ukernel_is_failure(static_cast<uint8_t>(v)));
  for (uint32_t v : {0x13, 0x2B, 0x50, 0x73, 0x74, 0x75, 0x77, 0x79, 0x7A, 0x7E}) CHECK(uc_bootrom_is_failure(static_cast<uint8_t>(v)));
  for (uint32_t v : {0x00, 0x1A, 0x76}) CHECK(!uc_bootrom_is_failure(static_cast<uint8_t>(v)));
  CHECK(uc_load_error_name(UcLoadError::BootTimeout) != nullptr);
}

}  // namespace

int main() {
  test_log_params();
  test_flags();
  test_build();
  test_guc_boot();
  test_gen9_and_xe2();
  test_large_signature();
  test_boot_failures();
  test_huc_then_guc();
  test_wa_14025883347();
  test_status_decoding();
  if (g_failed) {
    printf("IntelUcBootTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelUcBootTest: all passed\n");
  return 0;
}
