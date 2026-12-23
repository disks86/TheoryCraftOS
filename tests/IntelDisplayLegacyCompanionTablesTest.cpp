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

// The generated companion headers (SDVO, overlay, TV, DVO, SoC GPIO) checked against the prose of DisplayLegacy.md and against the
// structure rules of the companion files themselves: every byte layout stays inside its total size and has no overlapping fields, the
// TV filter table splits as section 12.13.4 says, every Cherryview pad offset follows the community formula.
#include <stdint.h>
#include <stdio.h>
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyDvoTables.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyGpioTables.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyOverlayTables.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacySdvoTables.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyTvTables.hpp"

using namespace hardware::intel_display_legacy;

static int g_failed = 0;
#define CHECK(...)                                                     \
  do {                                                                 \
    if (!(__VA_ARGS__)) {                                              \
      printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__);          \
      __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED);              \
    }                                                                  \
  } while (0)

template <typename T, uint32_t N>
static constexpr uint32_t count_of(const T (&)[N]) {
  return N;
}

// Marks the bits of a field in a byte image; reports a field outside the image or overlapping another.
static bool place(uint8_t* used, uint32_t size, ByteField field) {
  const uint32_t first = uint32_t(field.byte) * 8u + field.bit;
  if (field.bits == 0 || first + field.bits > size * 8u) {
    return false;
  }
  for (uint32_t bit = first; bit < first + field.bits; ++bit) {
    const uint8_t mask = uint8_t(1u << (bit % 8u));
    if (used[bit / 8u] & mask) {
      return false;
    }
    used[bit / 8u] |= mask;
  }
  return true;
}

template <uint32_t N>
static bool layout_ok(uint32_t size, const ByteField (&fields)[N], bool must_cover) {
  uint8_t used[4096] = {};
  if (size > sizeof(used)) {
    return false;
  }
  for (const ByteField& field : fields) {
    if (!place(used, size, field)) {
      return false;
    }
  }
  if (!must_cover) {
    return true;
  }
  for (uint32_t i = 0; i < size; ++i) {
    if (used[i] != 0xFF) {
      return false;
    }
  }
  return true;
}

static void test_sdvo() {
  // Command protocol registers and status codes (section 12.13).
  CHECK(sdvo::kI2cArg0 == 0x07 && sdvo::kI2cArg7 == 0x00 && sdvo::kI2cOpcode == 0x08 && sdvo::kI2cCmdStatus == 0x09);
  CHECK(sdvo::kI2cReturn0 == 0x0A && sdvo::kI2cReturn7 == 0x11);
  CHECK(sdvo::kCmdStatusSuccess == 1 && sdvo::kCmdStatusPending == 4 && sdvo::kCmdStatusTargetNotSpecified == 5);
  CHECK(sdvo::kCmdStatusNotsupp == 2 && sdvo::kCmdStatusScalingNotSupp == 6);
  CHECK(sdvo::kCmdGetDeviceCaps == 0x02 && sdvo::kCmdSetInOutMap == 0x07 && sdvo::kCmdSetTargetOutput == 0x11);
  CHECK(sdvo::kCmdSetOutputTimingsPart1 == 0x16 && sdvo::kCmdSetInputTimingsPart2 == 0x15 && sdvo::kCmdSetClockRateMult == 0x21);
  CHECK(sdvo::kCmdSetControlBusSwitch == 0x7A && sdvo::kCmdSetActiveOutputs == 0x05 && sdvo::kCmdGetTrainedInputs == 0x03);
  CHECK(sdvo::kCmdSetHbufData == 0x98 && sdvo::kCmdSetEncode == 0x9F && sdvo::kCmdSetTvFormat == 0x29);
  CHECK(sdvo::kClockRateMult1X == 1 && sdvo::kClockRateMult2X == 2 && sdvo::kClockRateMult4X == 8);
  // A field whose value names another constant takes its value.
  CHECK(sdvo::kDeviceFirmwareMajor == sdvo::kI2cReturn1 && sdvo::kDtdVsyncOffHigh == sdvo::kI2cArg6);
  CHECK(sdvo::kOutputTmds0 == 0x1 && sdvo::kOutputLvds1 == 0x4000 && sdvo::kOutputLast == 14);
  CHECK(sdvo::kConstantCount == 230);
  // Byte images: the DTD has the 8 + 8 byte layout of section 12.13.
  CHECK(sdvo::layout_dtd::kSize == 16 && sdvo::layout_dtd::kPart1Clock.byte == 0 && sdvo::layout_dtd::kPart1Clock.bits == 16);
  CHECK(sdvo::layout_dtd::kPart2HSyncOff.byte == 8 && sdvo::layout_dtd::kPart2VSyncOffHigh.byte == 14);
  CHECK(sdvo::layout_caps::kSize == 8 && sdvo::layout_caps::kSdvoNumInputs.byte == 5 && sdvo::layout_caps::kSdvoNumInputs.bits == 2);
  CHECK(sdvo::layout_caps::kStallSupport.byte == 5 && sdvo::layout_caps::kStallSupport.bit == 6);
  CHECK(sdvo::layout_caps::kOutputFlags.byte == 6 && sdvo::layout_caps::kOutputFlags.bits == 16);
  CHECK(sdvo::layout_tv_format::kSize == 6 && sdvo::layout_tv_format::kPalM.byte == 1 && sdvo::layout_tv_format::kPalM.bit == 0);
  CHECK(sdvo::kLayoutCount == 21);
  const ByteField caps[] = {sdvo::layout_caps::kVendorId,     sdvo::layout_caps::kDeviceId,       sdvo::layout_caps::kDeviceRevId,
                            sdvo::layout_caps::kSdvoVersionMajor, sdvo::layout_caps::kSdvoVersionMinor,
                            sdvo::layout_caps::kSdvoNumInputs, sdvo::layout_caps::kSmoothScaling, sdvo::layout_caps::kSharpScaling,
                            sdvo::layout_caps::kUpScaling,    sdvo::layout_caps::kDownScaling,    sdvo::layout_caps::kStallSupport,
                            sdvo::layout_caps::kPad,          sdvo::layout_caps::kOutputFlags};
  CHECK(layout_ok(sdvo::layout_caps::kSize, caps, true));
  const ByteField dtd[] = {sdvo::layout_dtd::kPart1Clock,          sdvo::layout_dtd::kPart1HActive,   sdvo::layout_dtd::kPart1HBlank,
                           sdvo::layout_dtd::kPart1HHigh,          sdvo::layout_dtd::kPart1VActive,   sdvo::layout_dtd::kPart1VBlank,
                           sdvo::layout_dtd::kPart1VHigh,          sdvo::layout_dtd::kPart2HSyncOff,  sdvo::layout_dtd::kPart2HSyncWidth,
                           sdvo::layout_dtd::kPart2VSyncOffWidth,  sdvo::layout_dtd::kPart2SyncOffWidthHigh,
                           sdvo::layout_dtd::kPart2DtdFlags,       sdvo::layout_dtd::kPart2SdvoFlags, sdvo::layout_dtd::kPart2VSyncOffHigh,
                           sdvo::layout_dtd::kPart2Reserved};
  CHECK(layout_ok(sdvo::layout_dtd::kSize, dtd, true));
  // The checker itself refuses an overlap and an overrun.
  const ByteField overlap[] = {ByteField{0, 0, 8}, ByteField{0, 7, 1}};
  const ByteField overrun[] = {ByteField{1, 4, 8}};
  CHECK(!layout_ok(2, overlap, false) && !layout_ok(2, overrun, false));
}

static void test_overlay() {
  // Section 5.3.1: the register image, its coefficient tables and the command bits.
  CHECK(overlay::image::kObuf0Y.byte == 0x00 && overlay::image::kOclrc0.byte == 0x48);
  CHECK(overlay::image::kYVcoefs.byte == 0x200 && overlay::image::kYHcoefs.byte == 0x300 && overlay::image::kYHcoefs.bits == 85 * 16);
  CHECK(overlay::image::kUvVcoefs.byte == 0x500 && overlay::image::kUvHcoefs.byte == 0x600 && overlay::image::kUvHcoefs.bits == 51 * 16);
  CHECK(overlay::image::kSize == 1792);
  const ByteField image[] = {overlay::image::kObuf0Y,  overlay::image::kObuf1Y,   overlay::image::kObuf0U,    overlay::image::kObuf0V,
                             overlay::image::kObuf1U,  overlay::image::kObuf1V,   overlay::image::kOstride,   overlay::image::kYrgbVph,
                             overlay::image::kUvVph,   overlay::image::kHorzPh,   overlay::image::kInitPhs,   overlay::image::kDwinpos,
                             overlay::image::kDwinsz,  overlay::image::kSwidth,   overlay::image::kSwidthsw,  overlay::image::kSheight,
                             overlay::image::kYrgbscale, overlay::image::kUvscale, overlay::image::kOclrc0,   overlay::image::kYVcoefs,
                             overlay::image::kReservedd, overlay::image::kYHcoefs, overlay::image::kReservede, overlay::image::kUvVcoefs,
                             overlay::image::kReservedf, overlay::image::kUvHcoefs, overlay::image::kReservedg};
  CHECK(layout_ok(overlay::image::kSize, image, false));
  CHECK(count_of(overlay::kYStaticHorizontalCoefficients) == overlay::kNPhases);
  CHECK(overlay::kNPhases * overlay::kNHorizYTaps == 85 && overlay::kNPhases * overlay::kNHorizUvTaps == 51);
  CHECK(overlay::kYStaticHorizontalCoefficients[0][0] == 0x3000 && overlay::kYStaticHorizontalCoefficients[16][2] == 0x0800);
  CHECK(overlay::kUvStaticHorizontalCoefficients[16][1] == 0x0800 && overlay::kUvStaticHorizontalCoefficients[1][2] == 0x2E60);
  CHECK(overlay::kOcmdEnable == 1 && overlay::kOcmdYuv420Planar == (0xCu << 10) && overlay::kOconfPipeB == (1u << 18));
  CHECK(overlay::kDstKeyEnable == 0x80000000u && overlay::kClkRgb16Mask == 0x070307 && overlay::kFpShift == 12);
  CHECK(overlay::kImageMaxWidth == 2048 && overlay::kImageMaxHeightLegacy == 1088);
}

static void test_tv() {
  // Section 12.13.4 register addresses and the filter split 60/60/43/43.
  CHECK(tv::kDac == 0x68004 && tv::kCscY == 0x68010 && tv::kClrLevel == 0x6802C && tv::kScCtl1 == 0x68060);
  CHECK(tv::kEncEnable == 0x80000000u && tv::kOversample8X == (3u << 18) && tv::kCtlSave == ((1u << 11) | (3u << 9) | (7u << 6) | 0xF));
  CHECK(count_of(tv::kFilterTable) == 206);
  CHECK(tv::kFilterHorizontalLuma == 60 && tv::kFilterHorizontalChroma == 60 && tv::kFilterVerticalLuma == 43 && tv::kFilterVerticalChroma == 43);
  CHECK(tv::kFilterTable[0] == 0xB1403000 && tv::kFilterTable[205] == 0x00003100);
  // The horizontal chroma table repeats the luma one.
  bool same = true;
  for (uint32_t i = 0; i < 60; ++i) {
    same = same && tv::kFilterTable[i] == tv::kFilterTable[60 + i];
  }
  CHECK(same);
  CHECK(count_of(tv::kTvModes) == 15);
  const tv::TvMode& ntsc = tv::kTvModes[0];
  CHECK(ntsc.clock == 108000 && ntsc.refresh == 59940 && ntsc.oversample == 8 && ntsc.htotal == 857 && !ntsc.progressive);
  CHECK(ntsc.composite_levels == &tv::kNtscMLevelsComposite && ntsc.composite_color == &tv::kNtscMCscComposite);
  CHECK(ntsc.sc_reset == 1 && ntsc.burst_ena && ntsc.filter_table == tv::kFilterTable);
  CHECK(tv::kNtscMLevelsComposite.blank == 225 && tv::kNtscMLevelsComposite.black == 267 && tv::kNtscMLevelsComposite.burst == 113);
  CHECK(tv::kHdtvCscYprpb.ry == 0x05B3 && tv::kHdtvCscYprpb.av == 0x0200);
  // Every component-only (HD) mode has no composite tables and no subcarrier; every SD mode has them.
  for (const tv::TvMode& mode : tv::kTvModes) {
    const bool sd = mode.composite_levels != nullptr;
    CHECK(sd == (mode.dda1_inc != 0));
    CHECK(sd == (mode.svideo_color != nullptr));
    CHECK(mode.filter_table == tv::kFilterTable);
    CHECK(mode.clock != 0 && mode.htotal > mode.hblank_start && mode.hblank_start > mode.hblank_end);
  }
}

static void test_dvo() {
  CHECK(dvo::port::kDvob == 0x61140 && dvo::port::kDvoc == 0x61160 && dvo::port::kDvoEnable == 0x80000000u);
  CHECK(dvo::port::kDvoPipeStallTv == (2u << 28) && dvo::port::kDvoPipeStallMask == (3u << 28));
  CHECK(dvo::ivch::kVr01 == 0x01 && dvo::ivch::kVr01LcdEnable == 4 && dvo::ivch::kVr10 == 0x10);
  CHECK(count_of(dvo::ivch::kBackupAddresses) == 24 && dvo::ivch::kBackupAddresses[23] == 0x10);
  CHECK(count_of(dvo::ns2501::kModes) == 3 && dvo::ns2501::kModes[1].width == 800 && dvo::ns2501::kModes[1].pll_b == 612);
  CHECK(dvo::ns2501::kModes[1].sync == (dvo::ns2501::kNs2501C0Enable | dvo::ns2501::kNs2501C0Hsync | dvo::ns2501::kNs2501C0Vsync));
  CHECK(count_of(dvo::ns2501::kInitialWrites) == 3 && dvo::ns2501::kInitialWrites[0][0] == 0x35 && dvo::ns2501::kInitialWrites[0][1] == 0xFF);
  CHECK(count_of(dvo::ns2501::kModeAgnosticWrites) == 61 && dvo::ns2501::kModeAgnosticWrites[60][0] == 0xF9);
}

static void test_gpio() {
  CHECK(count_of(gpio::kValleyviewNorthCore) == 28 && gpio::kValleyviewNorthCoreUid == 2);
  CHECK(gpio::kValleyviewNorthCore[3].pad == 20 && gpio::kValleyviewNorthCore[4].pad == 21);
  CHECK(count_of(gpio::kCherryviewCommunities) == 4);
  uint32_t previous_base = 0;
  bool formula = true;
  for (const gpio::CherryviewCommunity& community : gpio::kCherryviewCommunities) {
    CHECK(community.vbt_base >= previous_base);
    previous_base = community.vbt_base;
    for (uint32_t i = 0; i < community.pad_count; ++i) {
      const gpio::CherryviewPad& pad = community.pads[i];
      formula = formula && pad.vbt_index == community.vbt_base + pad.pin &&
                pad.padctrl0 == 0x4400u + 0x400u * (pad.pin / 15u) + 8u * (pad.pin % 15u);
    }
  }
  CHECK(formula);
  CHECK(gpio::kCherryviewCommunities[0].vbt_base == 0 && gpio::kCherryviewCommunities[0].acpi_uid == 2);
  CHECK(gpio::kCherryviewCommunities[1].vbt_base == 73 && gpio::kCherryviewCommunities[2].vbt_base == 100 &&
        gpio::kCherryviewCommunities[3].vbt_base == 198);
}

int main() {
  test_sdvo();
  test_overlay();
  test_tv();
  test_dvo();
  test_gpio();
  if (g_failed) {
    printf("IntelDisplayLegacyCompanionTablesTest: %d FAILED\n", g_failed);
    return 1;
  }
  printf("IntelDisplayLegacyCompanionTablesTest: all passed\n");
  return 0;
}
