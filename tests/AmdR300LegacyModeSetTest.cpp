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

// Legacy mode setting of R300/R400/RS400/RS480 (AMD/R300/AmdR300LegacyModeSet) against docs/Hardware/AMD/R300.md 12 and 12.5 and the
// RadeonKmsCore legacy display companion, on a register model with the PLL index/data pair: a CRT on CRTC 1 (timing words worked out
// by hand for VESA 1024x768, DAC routing, scan-out offset, the pixel PLL dividers giving the clock, the pixel clock source back on the
// PPLL, the CRTC enabled last, the watermarks written), the TV DAC CRT on CRTC 2, an LVDS panel with its BIOS dividers and the panel
// scaler, TV-out at 800x600, every refusal writing nothing, DPMS, disable, a new scan-out surface, and two threads driving both CRTCs.
#include <stdint.h>
#include <stdio.h>
#include <thread>
#include <vector>
#include "FakeAmdR300Chip.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R300/AmdR300LegacyModeSet.hpp"
#include "RegisterModel.hpp"

using namespace hardware;
using namespace hardware::amd_r300;
using namespace drivertest;
namespace ar = hardware::amd_radeon;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

namespace {

AmdR300Chip make(uint16_t id) {
  AmdR300Chip chip;
  if (!AmdR300Chip::identify(id, BusFacts{}, &chip)) CHECK(false);
  return chip;
}
constexpr uint16_t kR300 = 0x4144, kRv350 = 0x4150, kR420 = 0x4A48, kRs690 = 0x791E;
constexpr uint64_t kVram = 0xE0000000ull;

// Register offsets from RadeonKmsCore.LegacyDisplay.md and R300.md 12.5.
constexpr uint32_t kCrtcGenCntl = 0x0050, kCrtc2GenCntl = 0x03f8, kCrtcHTotalDisp = 0x0200, kCrtc2HTotalDisp = 0x0300;
constexpr uint32_t kCrtcOffset = 0x0224, kCrtc2Offset = 0x0324, kDispOutputCntl = 0x0d64, kDacCntl = 0x0058;
constexpr uint32_t kLvdsPllCntl = 0x02d4, kFpHorzStretch = 0x028c, kGrphBufferCntl = 0x02F0;
constexpr uint32_t kCrtcEn = 0x02000000, kDispReqEnB = 0x04000000, kCrtc2DispDis = 0x00800000;
constexpr uint32_t kPllPpllDiv3 = 0x07, kPllVclkEcpCntl = 0x08, kPllHtotalCntl = 0x09, kPllP2pllDiv0 = 0x2c;

FakeMc fake_mc(const AmdR300Chip& chip) {
  switch (chip.mc_space()) {
    case McSpace::R420: return FakeMc::R420;
    case McSpace::Rv515: return FakeMc::Rv515;
    case McSpace::Rs600: return FakeMc::Rs600;
    case McSpace::Rs400: return FakeMc::Rs400;
    case McSpace::Rs690: return FakeMc::Rs690;
    case McSpace::Mmio: return FakeMc::None;
  }
  return FakeMc::None;
}

ar::PllLimits fallback_limits(const AmdR300Chip& chip) {
  ar::PllLimits l;
  ar::apply_fallback_limits(chip.radeon(), 12, &l);
  return l;
}

LegacyBandwidthBase bandwidth() {
  LegacyBandwidthBase b;
  b.inputs.priority = DisplayPriority::Normal;
  b.inputs.sclk_10khz = 32500, b.inputs.mclk_10khz = 27000, b.inputs.vram_width_bits = 128, b.inputs.ddr = true;
  return b;
}

struct Rig {
  explicit Rig(uint16_t id, uint32_t max_clock = 0)
      : chip(make(id)), model("mmio", 0x10000), spaces(model, fake_mc(chip), chip.pcie_index_mask()), access(model, chip, time),
        modeset(access, fallback_limits(chip), max_clock, kVram, false, bandwidth()) {
    model.poke(0x0144, 0x00005A22);   // MEM_TIMING_CNTL, MEM_SDRAM_MODE_REG, MC_READ_CNTL_AB (watermark inputs)
    model.poke(0x0158, 3u << 20);
    model.poke(0x017C, 1);
  }
  AmdR300Chip chip;
  RegisterModel model;
  FakeAmdR300Spaces spaces;
  FakeDriverTime time;
  AmdR300Access access;
  AmdR300LegacyModeSet modeset;
};

LegacyDisplayMode vesa_1024x768() {
  LegacyDisplayMode m;
  m.clock_khz = 65000;
  m.hdisplay = 1024, m.hsync_start = 1048, m.hsync_end = 1184, m.htotal = 1344;
  m.vdisplay = 768, m.vsync_start = 771, m.vsync_end = 777, m.vtotal = 806;
  m.hsync_negative = m.vsync_negative = true;
  return m;
}

LegacyDisplayMode vesa_800x600() {
  LegacyDisplayMode m;
  m.clock_khz = 40000;
  m.hdisplay = 800, m.hsync_start = 840, m.hsync_end = 968, m.htotal = 1056;
  m.vdisplay = 600, m.vsync_start = 601, m.vsync_end = 605, m.vtotal = 628;
  return m;
}

LegacyScanout scanout(uint64_t offset = 0x100000, ar::LegacyFormat format = ar::LegacyFormat::Xrgb8888) {
  LegacyScanout s;
  s.address = kVram + offset;
  s.pitch_pixels = 1024;
  s.format = format;
  return s;
}

LegacyOutputConfig default_config(const AmdR300Chip& chip) {
  LegacyOutputConfig c;
  c.tmds = ar::AmdRadeonCombios::default_tmds_pll_table(chip.radeon());
  c.tv_dac = ar::AmdRadeonCombios::default_tv_dac_adjust(chip.radeon());
  return c;
}

uint32_t last(const RegisterModel& model, uint32_t reg) {
  const std::vector<uint64_t> w = model.writes_to(reg);
  return w.empty() ? 0xDEADBEEFu : static_cast<uint32_t>(w.back());
}

uint32_t last_pll(const FakeAmdR300Spaces& spaces, uint32_t reg) {
  uint32_t value = 0xDEADBEEFu;
  for (const FakeAmdR300Spaces::Write& w : spaces.pll_writes()) if (w.reg == reg) value = w.value;
  return value;
}

uint32_t post_code(uint32_t divider) {
  uint32_t code = 0;
  CHECK(ar::legacy_post_div_code(divider, &code));
  return code;
}

void test_names_and_devices() {
  LegacyOutput o;
  CHECK(legacy_output_for_device(ar::device::kCrt1, &o) && o == LegacyOutput::PrimaryDac);
  CHECK(legacy_output_for_device(ar::device::kCrt2, &o) && o == LegacyOutput::TvDacCrt);
  CHECK(legacy_output_for_device(ar::device::kTv1, &o) && o == LegacyOutput::TvDacTv);
  CHECK(legacy_output_for_device(ar::device::kDfp1, &o) && o == LegacyOutput::InternalTmds);
  CHECK(legacy_output_for_device(ar::device::kDfp2, &o) && o == LegacyOutput::ExternalTmds);
  CHECK(legacy_output_for_device(ar::device::kLcd1, &o) && o == LegacyOutput::Lvds);
  CHECK(!legacy_output_for_device(ar::device::kCv, &o) && !legacy_output_for_device(ar::device::kDfp3, &o));
  CHECK(!legacy_output_for_device(ar::device::kCrt1 | ar::device::kCrt2, &o));
  for (uint32_t i = 0; i <= static_cast<uint32_t>(LegacyOutput::Lvds); ++i) {
    const LegacyOutput out = static_cast<LegacyOutput>(i);
    LegacyOutput back;
    CHECK(legacy_output_for_device(legacy_output_device(out), &back) && back == out);
    CHECK(legacy_output_name(out)[0] != 'u');
  }
  for (uint32_t i = 0; i <= static_cast<uint32_t>(ModeSetStatus::Bandwidth); ++i) {
    CHECK(mode_set_status_name(static_cast<ModeSetStatus>(i))[0] != 'u');
  }
  const ar::LegacyMode m = legacy_crtc_mode(vesa_1024x768());
  CHECK(m.hblank_start == 1024 && m.hblank_end == 1344 && m.vblank_start == 768 && m.vblank_end == 806 && m.hsync_negative);
}

void test_crt_crtc1() {
  Rig rig(kR300);
  rig.model.poke(kCrtcGenCntl, 0);
  const LegacyOutputConfig config = default_config(rig.chip);
  const ModeSetResult r = rig.modeset.set_mode(0, LegacyOutput::PrimaryDac, vesa_1024x768(), scanout(), config);
  CHECK(r.status == ModeSetStatus::Ok);
  // LegacyDisplay 1: the timing words of VESA 1024x768.
  CHECK(last(rig.model, kCrtcHTotalDisp) == 0x007f00a7);
  CHECK(last(rig.model, 0x0204) == 0x00910410 && last(rig.model, 0x0208) == 0x02ff0325 && last(rig.model, 0x020c) == 0x00860302);
  // The CRTC is on at the end, display requests enabled.
  CHECK((rig.model.peek(kCrtcGenCntl) & kCrtcEn) != 0 && (rig.model.peek(kCrtcGenCntl) & kDispReqEnB) == 0);
  // LegacyDisplay 2: the offset from VRAM start; the primary DAC routed to CRTC 1 and powered up (DAC_PDWN 0x8000 clear).
  CHECK(last(rig.model, kCrtcOffset) == 0x100000);
  CHECK((rig.model.peek(kDispOutputCntl) & 3) == 0 && (rig.model.peek(kDacCntl) & 0x8000) == 0);
  // RadeonKmsCore 12.3: the dividers reach the clock within 0.5 %, the PPLL_DIV_3 word carries them, the clock source is the PPLL.
  const uint64_t f = uint64_t{2700} * r.pll.fb_div * 10 / (uint64_t{r.pll.ref_div} * r.pll.post_div);   // kHz
  CHECK(f > 65000 - 325 && f < 65000 + 325);
  CHECK(last_pll(rig.spaces, kPllPpllDiv3) == (r.pll.fb_div | post_code(r.pll.post_div) << 16));
  CHECK((last_pll(rig.spaces, kPllVclkEcpCntl) & 3) == 3);
  CHECK(last_pll(rig.spaces, kPllHtotalCntl) == (1344u & 7));
  // R300.md 12.5: the watermarks after the mode set.
  CHECK(!rig.model.writes_to(kGrphBufferCntl).empty() && r.bandwidth.legacy.stop_req[0] != 0);
  CHECK(rig.modeset.active(0) && !rig.modeset.active(1));
  LegacyOutput o;
  CHECK(rig.modeset.output_of(0, &o) && o == LegacyOutput::PrimaryDac && !rig.modeset.output_of(1, &o));
  // The CRTC was turned off before its timing was written and on after the encoder's mode set.
  const std::vector<uint64_t> gen = rig.model.writes_to(kCrtcGenCntl);
  CHECK(gen.size() >= 3 && (gen.front() & kCrtcEn) == 0 && (gen.back() & kCrtcEn) != 0);
}

void test_tv_dac_crt_crtc2() {
  Rig rig(kRv350);
  const LegacyOutputConfig config = default_config(rig.chip);
  const ModeSetResult r = rig.modeset.set_mode(1, LegacyOutput::TvDacCrt, vesa_1024x768(), scanout(0x400000, ar::LegacyFormat::Rgb565), config);
  CHECK(r.status == ModeSetStatus::Ok);
  CHECK(last(rig.model, kCrtc2HTotalDisp) == 0x007f00a7 && last(rig.model, kCrtc2Offset) == 0x400000);
  const uint32_t gen2 = static_cast<uint32_t>(rig.model.peek(kCrtc2GenCntl));
  CHECK((gen2 & kCrtcEn) != 0 && (gen2 & (kCrtc2DispDis | kDispReqEnB)) == 0 && ((gen2 >> 8) & 0xF) == 4);
  // P2PLL: post dividers of 1 to 12 only; the word in P2PLL_DIV_0.
  CHECK(r.pll.post_div <= 12 && last_pll(rig.spaces, kPllP2pllDiv0) == (r.pll.fb_div | post_code(r.pll.post_div) << 16));
  CHECK(!rig.modeset.active(0) && rig.modeset.active(1));
  CHECK(r.bandwidth.legacy.stop_req[1] != 0 && r.bandwidth.legacy.stop_req[0] == 0);
}

void test_lvds_bios_dividers_and_rmx() {
  Rig rig(kRv350);
  LegacyOutputConfig config = default_config(rig.chip);
  config.has_panel = true;
  config.panel.width = 1280, config.panel.height = 1024;
  config.panel.ref_divider = 12, config.panel.fb_divider = 120, config.panel.post_divider = 2, config.panel.use_bios_dividers = true;
  config.panel.lvds_gen_cntl = 0xff08;
  config.panel.power_delay_ms = 50;
  config.rmx = ar::RmxMode::Full;
  const ModeSetResult r = rig.modeset.set_mode(0, LegacyOutput::Lvds, vesa_1024x768(), scanout(), config);
  CHECK(r.status == ModeSetStatus::Ok && r.bios_dividers);
  CHECK(r.pll.ref_div == 12 && r.pll.fb_div == 120 && r.pll.post_div == 2);
  CHECK(last_pll(rig.spaces, kPllPpllDiv3) == (120u | post_code(2) << 16));
  CHECK(last_pll(rig.spaces, kPllHtotalCntl) == 0);   // a COMBIOS panel with its own dividers
  // LegacyDisplay 3: 1024 -> 1280 scaled; 5: the R300-class LVDS source select is the RMX.
  CHECK((rig.model.peek(kFpHorzStretch) & 0x02000000) != 0);
  CHECK((rig.model.peek(kLvdsPllCntl) & 0xC0000) == 0x80000);
  // A panel needs a panel record.
  config.has_panel = false;
  CHECK(rig.modeset.set_mode(0, LegacyOutput::Lvds, vesa_1024x768(), scanout(), config).status == ModeSetStatus::BadOutput);
}

void test_lvds_on_crtc2_has_no_scaler() {
  Rig rig(kRv350);
  LegacyOutputConfig config = default_config(rig.chip);
  config.has_panel = true;
  config.panel.width = 1280, config.panel.height = 1024;
  config.rmx = ar::RmxMode::Full;
  const ModeSetResult r = rig.modeset.set_mode(1, LegacyOutput::Lvds, vesa_1024x768(), scanout(), config);
  CHECK(r.status == ModeSetStatus::Ok && !r.bios_dividers);
  CHECK(rig.model.writes_to(kFpHorzStretch).empty());
  CHECK((rig.model.peek(kLvdsPllCntl) & 0xC0000) == 0x40000);   // CRTC 2
}

void test_tv_out() {
  Rig rig(kR300);
  const LegacyOutputConfig config = default_config(rig.chip);
  const ModeSetResult r = rig.modeset.set_mode(0, LegacyOutput::TvDacTv, vesa_800x600(), scanout(), config);
  CHECK(r.status == ModeSetStatus::Ok);
  CHECK(((last(rig.model, kCrtcHTotalDisp) >> 16) & 0x1FF) == 99);   // LegacyDisplay 9.7: 800 / 8 - 1
  CHECK(((last(rig.model, 0x0208) >> 16) & 0xFFFF) == 599);
  CHECK(rig.modeset.active(0));
  // Only 800x600 (9), and a position inside -5..5.
  CHECK(rig.modeset.set_mode(0, LegacyOutput::TvDacTv, vesa_1024x768(), scanout(), config).status == ModeSetStatus::BadTvMode);
  LegacyOutputConfig bad = config;
  bad.tv_position.h_pos = 6;
  CHECK(rig.modeset.set_mode(0, LegacyOutput::TvDacTv, vesa_800x600(), scanout(), bad).status == ModeSetStatus::BadTvMode);
}

void test_tmds_outputs() {
  Rig rig(kR420);
  LegacyOutputConfig config = default_config(rig.chip);
  config.native_width = 1280, config.native_height = 1024;
  CHECK(rig.modeset.set_mode(0, LegacyOutput::InternalTmds, vesa_1024x768(), scanout(), config).status == ModeSetStatus::Ok);
  CHECK(!rig.model.writes_to(0x02a8).empty());   // TMDS_PLL_CNTL from the table (LegacyDisplay 8.1)
  // The external TMDS without a transmitter set-up object: FP2_GEN_CNTL only, which is a success.
  const ModeSetResult r = rig.modeset.set_mode(1, LegacyOutput::ExternalTmds, vesa_1024x768(), scanout(), config);
  CHECK(r.status == ModeSetStatus::Ok && r.transmitter == ar::ScriptStatus::Ok && !rig.model.writes_to(0x0288).empty());
  CHECK(rig.modeset.active(0) && rig.modeset.active(1));
}

// Every refusal is made before anything is written.
void test_refusals_write_nothing() {
  const auto refused = [](uint16_t id, uint32_t crtc, LegacyOutput output, LegacyDisplayMode mode, LegacyScanout s, ModeSetStatus want,
                          uint32_t max_clock = 0) {
    Rig rig(id, max_clock);
    const LegacyOutputConfig config = default_config(rig.chip);
    rig.model.clear_log();
    rig.spaces.clear_logs();
    ModeSetResult preview;
    CHECK(rig.modeset.check(crtc, output, mode, s, config, &preview) == want);
    const ModeSetResult r = rig.modeset.set_mode(crtc, output, mode, s, config);
    const bool ok = r.status == want && rig.model.write_count() == 0 && rig.spaces.pll_writes().empty() && !rig.modeset.active(0) &&
                    !rig.modeset.active(1);
    if (!ok) printf("  refusal %s: got %s, %u writes\n", mode_set_status_name(want), mode_set_status_name(r.status),
                    static_cast<unsigned>(rig.model.write_count()));
    return ok;
  };
  const LegacyDisplayMode good = vesa_1024x768();
  CHECK(refused(kRs690, 0, LegacyOutput::PrimaryDac, good, scanout(), ModeSetStatus::NotLegacy));
  CHECK(refused(kR300, 2, LegacyOutput::PrimaryDac, good, scanout(), ModeSetStatus::BadCrtc));
  LegacyDisplayMode m = good;
  m.clock_khz = 0;
  CHECK(refused(kR300, 0, LegacyOutput::PrimaryDac, m, scanout(), ModeSetStatus::BadMode));
  m = good, m.htotal = 0;
  CHECK(refused(kR300, 0, LegacyOutput::PrimaryDac, m, scanout(), ModeSetStatus::BadMode));
  CHECK(refused(kR300, 0, LegacyOutput::PrimaryDac, good, scanout(), ModeSetStatus::BadMode, 4000));   // above a 40 MHz BIOS maximum
  LegacyScanout s = scanout();
  s.micro_tiled = true;
  CHECK(refused(kR300, 0, LegacyOutput::PrimaryDac, good, s, ModeSetStatus::BadSurface));
  s = scanout(128u << 20);
  CHECK(refused(kR300, 0, LegacyOutput::PrimaryDac, good, s, ModeSetStatus::BadSurface));
  s = scanout(), s.address = kVram - 4096;
  CHECK(refused(kR300, 0, LegacyOutput::PrimaryDac, good, s, ModeSetStatus::BadSurface));
  s = scanout(), s.pitch_pixels = 0;
  CHECK(refused(kR300, 0, LegacyOutput::PrimaryDac, good, s, ModeSetStatus::BadSurface));
  CHECK(refused(kR300, 0, LegacyOutput::PrimaryDac, good, scanout(0, ar::LegacyFormat::Rgb888), ModeSetStatus::BadSurface));
  CHECK(refused(kR300, 0, LegacyOutput::Lvds, good, scanout(), ModeSetStatus::BadOutput));
}

// No divider set: a PLL table without a reference clock (RadeonKmsCore 12.2: the search fails), refused before any write.
void test_no_pll() {
  Rig rig(kR300);
  AmdR300LegacyModeSet modeset(rig.access, ar::PllLimits{}, 0, kVram, false, bandwidth());
  rig.model.clear_log();
  CHECK(modeset.set_mode(0, LegacyOutput::PrimaryDac, vesa_1024x768(), scanout(), default_config(rig.chip)).status == ModeSetStatus::NoPll);
  CHECK(modeset.set_mode(1, LegacyOutput::TvDacCrt, vesa_1024x768(), scanout(), default_config(rig.chip)).status == ModeSetStatus::NoPll);
  CHECK(rig.model.write_count() == 0 && rig.spaces.pll_writes().empty() && !modeset.active(0));
}

void test_bios_dividers_refused() {
  Rig rig(kRv350);
  LegacyOutputConfig config = default_config(rig.chip);
  config.has_panel = true;
  config.panel.ref_divider = 12, config.panel.fb_divider = 120, config.panel.post_divider = 5, config.panel.use_bios_dividers = true;
  rig.model.clear_log();
  CHECK(rig.modeset.set_mode(0, LegacyOutput::Lvds, vesa_1024x768(), scanout(), config).status == ModeSetStatus::NoPll);
  CHECK(rig.model.write_count() == 0);
}

void test_centre_scaler_refused() {
  Rig rig(kRv350);
  LegacyOutputConfig config = default_config(rig.chip);
  config.native_width = 4, config.native_height = 1024;   // narrower than 8 pixels
  config.rmx = ar::RmxMode::Center;
  rig.model.clear_log();
  CHECK(rig.modeset.set_mode(0, LegacyOutput::InternalTmds, vesa_1024x768(), scanout(), config).status == ModeSetStatus::BadScaler);
  CHECK(rig.model.write_count() == 0);
  config.native_width = 1280;
  CHECK(rig.modeset.set_mode(0, LegacyOutput::InternalTmds, vesa_1024x768(), scanout(), config).status == ModeSetStatus::Ok);
  CHECK((rig.model.peek(0x027c) & 0xC) == 0xC);   // CRTC_MORE_CNTL auto centring
}

void test_bandwidth_refused() {
  Rig rig(kR300);
  LegacyBandwidthBase base = bandwidth();
  base.inputs.vram_width_bits = 0;   // refused by AmdR300Bandwidth
  AmdR300LegacyModeSet modeset(rig.access, fallback_limits(rig.chip), 0, kVram, false, base);
  const ModeSetResult r = modeset.set_mode(0, LegacyOutput::PrimaryDac, vesa_1024x768(), scanout(), default_config(rig.chip));
  CHECK(r.status == ModeSetStatus::Bandwidth && modeset.active(0));   // the display runs; the watermarks were not changed
  CHECK(rig.model.writes_to(kGrphBufferCntl).empty());
  BandwidthResult out;
  CHECK(modeset.set_clocks(32500, 27000, &out) == BandwidthStatus::BadInputs);
}

void test_dpms_disable_scanout() {
  Rig rig(kR300);
  const LegacyOutputConfig config = default_config(rig.chip);
  CHECK(!rig.modeset.dpms(0, false, config));   // not set yet
  CHECK(rig.modeset.set_scanout(0, scanout()) == ModeSetStatus::BadCrtc);
  uint16_t lut[256] = {};
  CHECK(!rig.modeset.load_lut(0, ArrayView<const uint16_t>(lut, 256), ArrayView<const uint16_t>(lut, 256), ArrayView<const uint16_t>(lut, 256)));
  CHECK(rig.modeset.set_mode(0, LegacyOutput::PrimaryDac, vesa_1024x768(), scanout(), config).status == ModeSetStatus::Ok);
  CHECK(rig.modeset.dpms(0, false, config) && (rig.model.peek(kCrtcGenCntl) & kCrtcEn) == 0);
  CHECK((rig.model.peek(kDacCntl) & 0x8000) != 0);   // DAC powered down
  CHECK(rig.modeset.dpms(0, false, config));         // already off
  CHECK(rig.modeset.dpms(0, true, config) && (rig.model.peek(kCrtcGenCntl) & kCrtcEn) != 0);
  CHECK(rig.modeset.load_lut(0, ArrayView<const uint16_t>(lut, 256), ArrayView<const uint16_t>(lut, 256), ArrayView<const uint16_t>(lut, 256)));
  CHECK(!rig.modeset.load_lut(0, ArrayView<const uint16_t>(lut, 255), ArrayView<const uint16_t>(lut, 256), ArrayView<const uint16_t>(lut, 256)));
  // A new buffer: the offset moves; a different format or a bad surface is refused without a write.
  CHECK(rig.modeset.set_scanout(0, scanout(0x800000)) == ModeSetStatus::Ok && last(rig.model, kCrtcOffset) == 0x800000);
  rig.model.clear_log();
  CHECK(rig.modeset.set_scanout(0, scanout(0x900000, ar::LegacyFormat::Rgb565)) == ModeSetStatus::BadSurface);
  LegacyScanout bad = scanout();
  bad.micro_tiled = true;
  CHECK(rig.modeset.set_scanout(0, bad) == ModeSetStatus::BadSurface && rig.model.write_count() == 0);
  CHECK(rig.modeset.set_scanout(2, scanout()) == ModeSetStatus::BadCrtc);
  // Disable: off and forgotten; the watermarks recomputed with no display.
  rig.modeset.disable(0, config);
  CHECK(!rig.modeset.active(0) && (rig.model.peek(kCrtcGenCntl) & kCrtcEn) == 0);
  CHECK(!rig.modeset.dpms(0, true, config));
  rig.modeset.disable(0, config);   // twice is harmless
  rig.modeset.disable(5, config);
  BandwidthResult out;
  CHECK(rig.modeset.set_clocks(30000, 25000, &out) == BandwidthStatus::Ok);
}

void test_switch_output_on_crtc() {
  Rig rig(kR300);
  const LegacyOutputConfig config = default_config(rig.chip);
  CHECK(rig.modeset.set_mode(0, LegacyOutput::PrimaryDac, vesa_1024x768(), scanout(), config).status == ModeSetStatus::Ok);
  CHECK(rig.modeset.set_mode(0, LegacyOutput::InternalTmds, vesa_1024x768(), scanout(), config).status == ModeSetStatus::Ok);
  CHECK((rig.model.peek(kDacCntl) & 0x8000) != 0);   // the DAC the CRTC drove before is off
  LegacyOutput o;
  CHECK(rig.modeset.output_of(0, &o) && o == LegacyOutput::InternalTmds);
}

void test_threads() {
  Rig rig(kR300);
  const LegacyOutputConfig config = default_config(rig.chip);
  std::thread a([&] {
    for (int i = 0; i < 20; ++i) {
      CHECK(rig.modeset.set_mode(0, LegacyOutput::PrimaryDac, vesa_1024x768(), scanout(), config).status == ModeSetStatus::Ok);
      CHECK(rig.modeset.dpms(0, i % 2 == 0, config));
    }
  });
  std::thread b([&] {
    for (int i = 0; i < 20; ++i) {
      CHECK(rig.modeset.set_mode(1, LegacyOutput::TvDacCrt, vesa_800x600(), scanout(0x400000), config).status == ModeSetStatus::Ok);
      if (i % 3 == 0) rig.modeset.disable(1, config);
    }
  });
  a.join();
  b.join();
  CHECK(rig.modeset.active(0));
}

}  // namespace

int main() {
  test_names_and_devices();
  test_crt_crtc1();
  test_tv_dac_crt_crtc2();
  test_lvds_bios_dividers_and_rmx();
  test_lvds_on_crtc2_has_no_scaler();
  test_tv_out();
  test_tmds_outputs();
  test_refusals_write_nothing();
  test_no_pll();
  test_bios_dividers_refused();
  test_centre_scaler_refused();
  test_bandwidth_refused();
  test_dpms_disable_scanout();
  test_switch_output_on_crtc();
  test_threads();
  if (g_failed != 0) {
    printf("AmdR300LegacyModeSetTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdR300LegacyModeSetTest: passed\n");
  return 0;
}
