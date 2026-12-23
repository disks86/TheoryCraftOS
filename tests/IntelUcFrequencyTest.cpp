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

// GT frequency and forcewake around a GuC load (GuCHuC/IntelUcFrequency, docs/Hardware/Intel/GuCHuC.md 15.1, 7.4): the fused limits in both
// register layouts and units, the actual frequency, the Wa_22019338487 caps, the RP_CONTROL / RPNSWREQ request sequence, and a whole boot
// under forcewake against the GuC shim model (frequency raised before the reset, forcewake held for every GuC access and released on every
// failure path).
#include <stdint.h>
#include <stdio.h>
#include <vector>
#include "FakeDriverTime.hpp"
#include "FakeIntelUcGuc.hpp"
#include "FakeIntelUcImages.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcFrequency.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcWopcm.hpp"

using namespace hardware::intel_uc;
using namespace drivertest;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

UcPlatform platform(UcPlatformId id, uint16_t graphics, uint16_t media, bool media_gt = false) {
  UcPlatform p;
  p.platform = id;
  p.graphics_ip = graphics;
  p.media_ip = media;
  p.media_gt = media_gt;
  return p;
}

void test_units() {
  CHECK(uc_ratio_to_mhz(0) == 0 && uc_ratio_to_mhz(3) == 50 && uc_ratio_to_mhz(1) == 17 && uc_ratio_to_mhz(2) == 33);
  CHECK(uc_ratio_to_mhz(135) == 2250 && uc_ratio_to_mhz(0x1FF) == 8517);
  CHECK(uc_mhz_to_ratio(2250) == 135 && uc_mhz_to_ratio(800) == 48 && uc_mhz_to_ratio(2133) == 128 && uc_mhz_to_ratio(0) == 0);
  for (uint32_t r = 0; r <= 0x1FF; ++r) CHECK(uc_mhz_to_ratio(uc_ratio_to_mhz(r)) == r);
}

void test_fused() {
  FakeDriverTime time;
  {
    FakeIntelUcGuc guc(time);
    const UcPlatform mtl = platform(UcPlatformId::MeteorLake, 1270, 1300);
    guc.gt.poke(freq_reg::kMtlRpStateCap, 135u | 18u << 16 | 0xFE00FE00u);   // RP0 2250, RPn 300 (bits above the fields ignored)
    guc.gt.poke(freq_reg::kMtlGtRpe, 60u | 0xFFFFFE00u);
    guc.gt.poke(freq_reg::kMtlGtRpa, 90);
    UcFusedFrequencies f;
    CHECK(uc_read_fused_frequencies(guc.gt, mtl, &f));
    CHECK(f.rp0_mhz == 2250 && f.rpn_mhz == 300 && f.rpe_mhz == 1000 && f.rpa_mhz == 1500 && f.rp1_mhz == 0);
    // The media GT has its own registers.
    guc.gt.poke(freq_reg::kMtlMediapStateCap, 75u | 12u << 16);
    guc.gt.poke(freq_reg::kMtlMpe, 30);
    guc.gt.poke(freq_reg::kMtlMpa, 45);
    CHECK(uc_read_fused_frequencies(guc.gt, platform(UcPlatformId::MeteorLake, 1270, 1300, true), &f));
    CHECK(f.rp0_mhz == 1250 && f.rpn_mhz == 200 && f.rpe_mhz == 500 && f.rpa_mhz == 750);
    guc.gt.poke(freq_reg::kMtlMirrorTargetWp1, 0xFFFFFE00u | 81);
    CHECK(uc_actual_frequency_mhz(guc.gt, mtl) == 1350);
  }
  {
    FakeIntelUcGuc guc(time);
    const UcPlatform tgl = platform(UcPlatformId::TigerLake, 1200, 1200);
    guc.gt.poke(freq_reg::kRpStateCap, 27u | 20u << 8 | 6u << 16 | 0xFF000000u);
    guc.gt.poke(freq_reg::kFreqInfoRec, 0xAAu | 7u << 8 | 26u << 16);
    UcFusedFrequencies f;
    CHECK(uc_read_fused_frequencies(guc.gt, tgl, &f));
    CHECK(f.rp0_mhz == 1350 && f.rp1_mhz == 1000 && f.rpn_mhz == 300 && f.rpe_mhz == 350 && f.rpa_mhz == 1300);
    guc.gt.poke(freq_reg::kGtPerfStatus, (0xFFF007FFu & ~(0x1FFu << 11)) | 66u << 11);
    CHECK(uc_actual_frequency_mhz(guc.gt, tgl) == 1100);
    // PVC reads its own RP_STATE_CAP.
    guc.gt.poke(freq_reg::kPvcRpStateCap, 32);
    CHECK(uc_read_fused_frequencies(guc.gt, platform(UcPlatformId::Pvc, 1260, 1260), &f) && f.rp0_mhz == 1600);
    // Gen9 and Gen11: the document has no registers; nothing is read and `out` is left alone.
    f.rp0_mhz = 77;
    guc.gt.clear_log();
    CHECK(!uc_read_fused_frequencies(guc.gt, platform(UcPlatformId::IceLake, 1100, 1100), &f) && f.rp0_mhz == 77);
    CHECK(guc.gt.accesses().empty());
  }
}

void test_caps() {
  UcFusedFrequencies f;
  f.rp0_mhz = 2850;
  f.rpe_mhz = 1500;
  // Lunar Lake (graphics 20.04, media 20.00): Wa_22019338487 on both GTs.
  const UcPlatform lnl = platform(UcPlatformId::LunarLake, 2004, 2000);
  const UcPlatform lnl_media = platform(UcPlatformId::LunarLake, 2004, 2000, true);
  CHECK(uc_frequency_cap_mhz(lnl_media, f) == 800);
  CHECK(uc_load_frequency_mhz(lnl_media, f) == 800 && uc_unload_frequency_mhz(lnl_media, f) == 800);
  // Battlemage (graphics 20.01): primary GT capped at 2133.
  const UcPlatform bmg = platform(UcPlatformId::Battlemage, 2001, 1301);
  CHECK(uc_frequency_cap_mhz(bmg, f) == 2133 && uc_unload_frequency_mhz(bmg, f) == 1500);
  f.rp0_mhz = 1900;
  CHECK(uc_frequency_cap_mhz(bmg, f) == 1900);   // RP0 below the cap
  // Meteor Lake: no cap.
  const UcPlatform mtl = platform(UcPlatformId::MeteorLake, 1270, 1300);
  f.rp0_mhz = 2850;
  CHECK(uc_frequency_cap_mhz(mtl, f) == 2850 && uc_unload_frequency_mhz(mtl, f) == 1500);
  f.rpe_mhz = 3000;
  CHECK(uc_unload_frequency_mhz(mtl, f) == 2850);
  (void)lnl;
}

void test_request() {
  FakeDriverTime time;
  FakeIntelUcGuc guc(time);
  guc.gt.poke(freq_reg::kRpControl, 0x80000001u | 1u << 9);
  guc.gt.poke(freq_reg::kRpnswreq, 0x007FFFFFu);
  guc.gt.clear_log();
  const uint64_t before = time.now_us();
  uc_request_frequency(guc.gt, time, 2250);
  CHECK(time.now_us() - before >= 100);
  CHECK(guc.gt.writes_to(freq_reg::kRpControl) == std::vector<uint64_t>({0x80000001u | 2u << 9, 0x80000001u}));
  CHECK(guc.gt.writes_to(freq_reg::kRpnswreq) == std::vector<uint64_t>({0x007FFFFFu | 135u << 23}));
  // Order: control to software, request, (wait), control back.
  const std::vector<RegisterModel::Write> w = guc.gt.writes();
  CHECK(w.size() == 3 && w[0].offset == freq_reg::kRpControl && w[1].offset == freq_reg::kRpnswreq && w[2].offset == freq_reg::kRpControl);
  // A frequency beyond the field saturates.
  guc.gt.clear_log();
  uc_request_frequency(guc.gt, time, 20000);
  CHECK(guc.gt.writes_to(freq_reg::kRpnswreq) == std::vector<uint64_t>({0x007FFFFFu | 0x1FFu << 23}));
}

struct FakeForcewake final : IUcForcewake {
  explicit FakeForcewake(RegisterModel& gt_) : gt(gt_) {}
  RegisterModel& gt;
  bool refuse = false;
  int gets = 0, puts = 0, depth = 0;
  size_t got_at = 0, put_at = 0;   // the register log's length when forcewake was taken and given back
  bool get_all() override {
    ++gets;
    if (refuse) return false;
    ++depth;
    got_at = gt.accesses().size();
    return true;
  }
  void put_all() override {
    ++puts;
    --depth;
    put_at = gt.accesses().size();
  }
};

struct BootRig {
  FakeDriverTime time;
  FakeIntelUcGuc guc;
  FakeForcewake forcewake;
  UcPlatform p;
  UcLoader loader;
  std::vector<uint8_t> file;
  UcUpload upload;
  uint32_t params[kBootParamCount] = {};
  static constexpr uint64_t kGgtt = 0x400000;

  explicit BootRig(const UcPlatform& platform_) : guc(time), forcewake(guc.gt), p(platform_), loader(guc.gt, time, p), file(make_css()) {
    guc.memory = [this](uint64_t ggtt, uint64_t bytes) -> const uint8_t* {
      return ggtt >= kGgtt && ggtt - kGgtt <= file.size() && bytes <= file.size() - (ggtt - kGgtt) ? file.data() + (ggtt - kGgtt) : nullptr;
    };
    guc.gt.poke(FakeIntelUcGuc::kPmintrmsk, 0x201);
    upload.ggtt = kGgtt;
    upload.image = ConstByteView(file.data(), file.size());
    CHECK(uc_parse_css(upload.image, 0, false, &upload.css) == UcImageError::None);
    UcBootOptions o;
    o.ads_ggtt = 0x300000;
    CHECK(uc_build_boot_params(p, UcVersion{70, 44, 1, 0}, o, params) == UcBootParamError::None);
    UcWopcmLayout layout;
    CHECK(uc_wopcm_program(guc.gt, p, upload.css.upload_size(), 0, &layout) == UcWopcmError::None);
    guc.gt.clear_log();
  }
  // The index of the first write to `offset`, or -1.
  long first_write(uint32_t offset) const {
    const std::vector<RegisterModel::Access> a = guc.gt.accesses();
    for (size_t i = 0; i < a.size(); ++i)
      if (a[i].write && a[i].offset == offset) return static_cast<long>(i);
    return -1;
  }
};

void test_boot_under_forcewake() {
  const UcPlatform tgl = platform(UcPlatformId::TigerLake, 1200, 1200);
  {
    BootRig rig(tgl);
    UcFusedFrequencies f;
    f.rp0_mhz = 1350;
    const UcBootResult r = uc_boot_guc(rig.loader, rig.forcewake, rig.guc.gt, rig.time, tgl, &f, nullptr, rig.upload, rig.params);
    CHECK(r.error == UcLoadError::None && r.failed_step == UcBootStep::None && !r.forcewake_timeout);
    CHECK(r.status.ukernel == kUkernelReady);
    CHECK(rig.forcewake.gets == 1 && rig.forcewake.puts == 1 && rig.forcewake.depth == 0);
    CHECK(rig.forcewake.got_at == 0 && rig.forcewake.put_at == rig.guc.gt.accesses().size());   // every access under forcewake
    const long request = rig.first_write(freq_reg::kRpnswreq), reset = rig.first_write(FakeIntelUcGuc::kGdrst);
    CHECK(request >= 0 && reset > request);   // frequency raised before the reset
    CHECK(rig.guc.gt.writes_to(freq_reg::kRpnswreq) == std::vector<uint64_t>({81u << 23}));
    CHECK(rig.guc.violations().empty());
  }
  {
    // No fused limits known: no request, the boot still happens.
    BootRig rig(tgl);
    const UcBootResult r = uc_boot_guc(rig.loader, rig.forcewake, rig.guc.gt, rig.time, tgl, nullptr, nullptr, rig.upload, rig.params);
    CHECK(r.error == UcLoadError::None && rig.first_write(freq_reg::kRpnswreq) == -1 && rig.first_write(freq_reg::kRpControl) == -1);
  }
  {
    // Forcewake does not wake: nothing touched.
    BootRig rig(tgl);
    rig.forcewake.refuse = true;
    const UcBootResult r = uc_boot_guc(rig.loader, rig.forcewake, rig.guc.gt, rig.time, tgl, nullptr, nullptr, rig.upload, rig.params);
    CHECK(r.forcewake_timeout && r.failed_step == UcBootStep::Forcewake && rig.forcewake.puts == 0 && rig.guc.gt.accesses().empty());
  }
  {
    // The reset hangs: forcewake still released.
    BootRig rig(tgl);
    rig.guc.reset_sticks = true;
    const UcBootResult r = uc_boot_guc(rig.loader, rig.forcewake, rig.guc.gt, rig.time, tgl, nullptr, nullptr, rig.upload, rig.params);
    CHECK(r.error == UcLoadError::ResetTimeout && r.failed_step == UcBootStep::Reset && rig.forcewake.depth == 0 && rig.forcewake.puts == 1);
  }
  {
    // A HuC upload whose DMA hangs.
    BootRig rig(tgl);
    rig.guc.dma_sticks = true;
    const UcBootResult r = uc_boot_guc(rig.loader, rig.forcewake, rig.guc.gt, rig.time, tgl, nullptr, &rig.upload, rig.upload, rig.params);
    CHECK(r.error == UcLoadError::DmaTimeout && r.failed_step == UcBootStep::HucUpload && rig.forcewake.depth == 0);
  }
  {
    // The firmware reports a failure.
    BootRig rig(tgl);
    rig.guc.boot_ukernel = 0x71;
    const UcBootResult r = uc_boot_guc(rig.loader, rig.forcewake, rig.guc.gt, rig.time, tgl, nullptr, nullptr, rig.upload, rig.params);
    CHECK(r.error == UcLoadError::BootFailed && r.failed_step == UcBootStep::GucLoad && r.status.ukernel == 0x71 && rig.forcewake.depth == 0);
  }
}

}  // namespace

int main() {
  test_units();
  test_fused();
  test_caps();
  test_request();
  test_boot_under_forcewake();
  if (g_failed) {
    printf("IntelUcFrequencyTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelUcFrequencyTest: all passed\n");
  return 0;
}
