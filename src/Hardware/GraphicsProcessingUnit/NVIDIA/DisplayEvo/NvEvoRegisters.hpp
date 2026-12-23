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

// The display control registers of docs/Hardware/Nvidia/DisplayEvo.md section 5 that have no companion table: NV04 PCRTC interrupts
// (14.1), the EVO1 map of 5.4, the EVO2 map of 5.6 and the NVDisplay control registers of 5.7 as the init, channel and interrupt
// sequences use them. All are BAR0 byte offsets. The full NVDisplay register file with every field is generated into NvEvoRegsNvd.hpp.
#pragma once
#include <stdint.h>

namespace hardware::nv_evo {

namespace common {
inline constexpr uint32_t kBoot0 = 0x000000;
inline constexpr uint32_t kBar1Flush = 0x070000;            // write 1, poll bit 1 clear (6.4)
inline constexpr uint32_t kBar1FlushBusy = 0x2;
}  // namespace common

namespace nv04 {
constexpr uint32_t intr(uint32_t head) { return 0x600100u + head * 0x2000u; }      // bit 0 vblank, write 1 to clear
constexpr uint32_t intr_en(uint32_t head) { return 0x600140u + head * 0x2000u; }   // bit 0 vblank enable
inline constexpr uint32_t kPvideoIntr = 0x8100;   // chipsets 0x10 to 0x40: read and write back (14.1)

// The per-head stride of PCRTC, PRMCIO, PRAMDAC and PRMDIO (and of PRMVIO from NV40, 6.1).
inline constexpr uint32_t kHeadStride = 0x2000;

// PCRTC (5.1), + head * kHeadStride.
inline constexpr uint32_t kStart = 0x600800, kConfig = 0x600804, kCursorConfig = 0x600810, kGpioExt = 0x60081c;
inline constexpr uint32_t k830 = 0x600830, k834 = 0x600834, k850 = 0x600850, kEngineCtrl = 0x600860;
namespace config {
inline constexpr uint32_t kStartFromRegister = 1, kNv04HsyncLatch = 4, kNv10HsyncLatch = 2;
}
namespace engine_ctrl {
inline constexpr uint32_t kI2c = 0x10, kVideo = 0x1000;
}
namespace cursor_config {
inline constexpr uint32_t kEnable = 0x1, kDoubleScan = 0x10, kVram = 0x100, kArgb = 0x1000, kWidth64 = 0x10000, kLines64 = 0x04000000;
}

// PRMCIO byte ports (5.2), + head * kHeadStride.
inline constexpr uint32_t kAttrIndex = 0x6013c0, kAttrRead = 0x6013c1, kInputStatus0 = 0x6013c2, kCrtcIndex = 0x6013d4, kCrtcData = 0x6013d5,
                          kInputStatus1 = 0x6013da;
namespace input_status1 {
inline constexpr uint8_t kDisplayDisabled = 0x01, kVerticalRetrace = 0x08;
}
inline constexpr uint8_t kInputStatus0Sense = 0x10;
// PRMVIO byte ports (5.2), + head * kHeadStride from NV40 only.
inline constexpr uint32_t kMiscWrite = 0x0c03c2, kSeqIndex = 0x0c03c4, kSeqData = 0x0c03c5, kMiscRead = 0x0c03cc, kGrIndex = 0x0c03ce,
                          kGrData = 0x0c03cf;
// PRMDIO palette ports (5.2), + head * kHeadStride.
inline constexpr uint32_t kPixelMask = 0x6813c6, kPaletteReadIndex = 0x6813c7, kPaletteWriteIndex = 0x6813c8, kPaletteData = 0x6813c9;

// Extended CRTC register indexes (5.2).
namespace cr {
inline constexpr uint8_t kHTotal = 0x00, kVSyncEnd = 0x11, kModeControl = 0x17;
inline constexpr uint8_t kRepaint0 = 0x19, kRepaint1 = 0x1a, kFifoBurst = 0x1b, kEnhancement = 0x1c, kLock = 0x1f, kFifoLowWatermark = 0x20,
                         k21 = 0x21, kLsr = 0x25, kRevision = 0x27, kPixel = 0x28, kHeb = 0x2d, kOwnerDummy = 0x2e, kCursorAddr2 = 0x2f,
                         kCursorAddr0 = 0x30, kCursorAddr1 = 0x31, kLcd = 0x33, kInterlace = 0x39, kScratch3 = 0x3b, kScratch4 = 0x3c,
                         kExtraBits = 0x41, k42 = 0x42, kOwner = 0x44, kSaturationBoost = 0x45, kRcr = 0x46, kFifoWatermarkHigh = 0x47,
                         k49 = 0x49, k4b = 0x4b, kTvOutLatency = 0x52, kFpHTiming = 0x53, kFpVTiming = 0x54, kSubIndex = 0x57,
                         kSubData = 0x58, k59 = 0x59, kSaturation = 0x5b, k85 = 0x85, k86 = 0x86, k9f = 0x9f;
inline constexpr uint8_t kUnlockValue = 0x57, kLockValue = 0x99;
inline constexpr uint8_t kOwnerHeadA = 0, kOwnerHeadB = 3, kOwnerTied = 4;
}  // namespace cr
// The tied-heads flag of NV11 (6.1): 0x1084 bit 28.
inline constexpr uint32_t kNv11Tied = 0x001084;
inline constexpr uint32_t kNv11TiedBit = 1u << 28;

// PRAMDAC (5.3), + head * kHeadStride (the PLL registers are those of head 0's block only).
inline constexpr uint32_t kCursorPosition = 0x680300, kCurSync = 0x680404, kNvPll = 0x680500, kMPll = 0x680504, kVPll = 0x680508,
                          kPllCoeffSelect = 0x68050c, kVPll2 = 0x680520, kSelClk = 0x680524, kDitherNv11 = 0x680528, kDacClk = 0x68052c,
                          kNvPllB = 0x680570, kMPllB = 0x680574, kVPllB = 0x680578, kVPll2B = 0x68057c, k580 = 0x680580,
                          kGeneralControl = 0x680600, kTestControl = 0x680608, kTestPointData = 0x680610, k630 = 0x680630, k634 = 0x680634,
                          kTvSetup = 0x680700, kTvFirst = 0x680720, kFpVertFirst = 0x680800, kFpHorizFirst = 0x680820, kFpDither = 0x68083c,
                          kFpTgControl = 0x680848, kFpMarginColor = 0x68084c, kFpDitherTables = 0x680850, kFpDebug0 = 0x680880,
                          k8c0 = 0x6808c0, k900 = 0x680900, kA20 = 0x680a20, kA24 = 0x680a24, kA34 = 0x680a34;
inline constexpr uint32_t kSecondDac = 0x68;   // TEST_CONTROL of the second DAC: + 0x68 (12.1.8)
namespace general_control {
inline constexpr uint32_t kPixelMix = 0x30, kVgaState = 0x100, kAlternate = 0x1000, kTermination75 = 0x20000, kPalette8 = 0x100000,
                          kLongPipe = 0x20000000;
}
namespace test_control {
inline constexpr uint32_t kTestPoint = 1u << 12, kDacPowerDown = 1u << 16, kSenseAllHigh = 1u << 28;
}
namespace pll_select {
inline constexpr uint32_t kUseVpll2 = 1u << 2, kMpll = 1u << 8, kVpll = 1u << 9, kNvpll = 1u << 10, kVpll2Source = 1u << 11,
                          kTvMask = 0xfu << 16, kVclkRatio = 1u << 28, kVclk2Ratio = 1u << 29;
}
// PBUS power controls used by the NV17 load detection (12.1.8 step 2).
inline constexpr uint32_t kPowerCtrl2 = 0x001588, kPowerCtrl4 = 0x001590;
// Memory configuration for the FIFO arbitration inputs (12.1.5).
inline constexpr uint32_t kPfbCfg0 = 0x100200, kPfbCfg1 = 0x100204, kPextdevBoot0 = 0x101000;

// PVIDEO, the NV10 to NV4x overlay (13.1).
namespace pvideo {
inline constexpr uint32_t kIntr = 0x008100, kIntrEn = 0x008140, kBuffer = 0x008700, kStop = 0x008704, kUvBase = 0x008800, kUvLimit = 0x008808,
                          kUvOffset = 0x008820, kBase = 0x008900, kLimit = 0x008908, kLuminance = 0x008910, kChrominance = 0x008918,
                          kOffset = 0x008920, kSizeIn = 0x008928, kPointIn = 0x008930, kDsDx = 0x008938, kDtDy = 0x008940,
                          kPointOut = 0x008948, kSizeOut = 0x008950, kFormat = 0x008958, kColorKey = 0x008b00;
inline constexpr uint32_t kFormatPlanar = 1u << 0, kFormatYuyv = 1u << 16, kFormatColorKey = 1u << 20, kFormatBt709 = 1u << 24;
}  // namespace pvideo
// The NV04 overlay in PRAMDAC (13.2).
namespace ov04 {
inline constexpr uint32_t kIntrEn = 0x680140, kStepSize = 0x680200, kControlY = 0x680204, kControlX = 0x680208, kBuff0Start = 0x68020c,
                          kBuff1Start = 0x680210, kBuff0Pitch = 0x680214, kBuff1Pitch = 0x680218, kBuff0Offset = 0x68021c,
                          kBuff1Offset = 0x680220, kOeState = 0x680224, kSuState = 0x680228, kRmState = 0x68022c, kWindowStart = 0x680230,
                          kWindowSize = 0x680234, kFifoThreshold = 0x680238, kFifoBurst = 0x68023c, kKey = 0x680240, kOverlay = 0x680244,
                          kRedCsc = 0x680280, kGreenCsc = 0x680284, kBlueCsc = 0x680288, kCscAdjust = 0x68028c;
inline constexpr uint32_t kOverlayEnable = 1u << 0, kOverlayColorKey = 1u << 4, kOverlayYuyv = 1u << 8, kSuStateToggle = 1u << 16;
}  // namespace ov04
}  // namespace nv04

namespace evo1 {
inline constexpr uint32_t kInst = 0x610010;
inline constexpr uint32_t kIntr0 = 0x610020;      // 20:16 channel error (W1C 0x10000 << chid), 4:0 awaken
inline constexpr uint32_t kIntr1 = 0x610024;      // 2/3 vblank, 6:4 supervisor, 8 VBIOS release
inline constexpr uint32_t kIntrEn0 = 0x610028;
inline constexpr uint32_t kIntrEn1 = 0x61002c;
inline constexpr uint32_t kSupervisor = 0x610030;
constexpr uint32_t error_addr(uint32_t chid) { return 0x610080u + chid * 8u; }
constexpr uint32_t error_data(uint32_t chid) { return 0x610084u + chid * 8u; }
inline constexpr uint32_t kCaps = 0x610184;
constexpr uint32_t head_caps(uint32_t head, uint32_t word) { return 0x610190u + head * 0x10u + word * 4u; }
constexpr uint32_t dac_caps(uint32_t i) { return 0x6101d0u + i * 4u; }
constexpr uint32_t sor_caps(uint32_t i) { return 0x6101e0u + i * 4u; }
constexpr uint32_t pior_caps(uint32_t i) { return 0x6101f0u + i * 4u; }
constexpr uint32_t chan_ctrl(uint32_t ctrl) { return 0x610200u + ctrl * 0x10u; }
constexpr uint32_t chan_push(uint32_t ctrl) { return 0x610204u + ctrl * 0x10u; }
constexpr uint32_t chan_push2(uint32_t ctrl) { return 0x610208u + ctrl * 0x10u; }
constexpr uint32_t chan_push3(uint32_t ctrl) { return 0x61020cu + ctrl * 0x10u; }
inline constexpr uint32_t kCapsSource = 0x614004;
constexpr uint32_t head_caps_source(uint32_t head, uint32_t word) { return 0x616100u + head * 0x800u + word * 4u; }
inline constexpr uint32_t kVbiosOwner = 0x6194e8;
constexpr uint32_t dac_caps_source(uint32_t i) { return 0x61a000u + i * 0x800u; }
constexpr uint32_t sor_caps_source(uint32_t i) { return 0x61c000u + i * 0x800u; }
constexpr uint32_t pior_caps_source(uint32_t i) { return 0x61e000u + i * 0x800u; }
inline constexpr uint32_t kMaxDacs = 3, kMaxSors = 4, kMaxPiors = 3, kMaxHeads = 2, kChannels = 9;   // ctrl 0 to 8 (5.5)
}  // namespace evo1

namespace evo2 {
inline constexpr uint32_t kInst = 0x610010;
inline constexpr uint32_t kIntr = 0x610088;       // 0 awaken, 1 exception, 20 supervisor, 24 + h head
inline constexpr uint32_t kIntrAwaken = 0x61008c;
inline constexpr uint32_t kIntrEnAwaken = 0x610090;
inline constexpr uint32_t kIntrExc = 0x61009c;
inline constexpr uint32_t kIntrEnExc = 0x6100a0;
inline constexpr uint32_t kIntrSuper = 0x6100ac;
inline constexpr uint32_t kIntrEnSuper = 0x6100b0;
constexpr uint32_t head_intr(uint32_t head) { return 0x6100bcu + head * 0x800u; }
constexpr uint32_t head_intr_en(uint32_t head) { return 0x6100c0u + head * 0x800u; }
constexpr uint32_t head_caps(uint32_t head, uint32_t word) { return 0x6101b4u + head * 0x800u + word * 4u; }   // words 0 to 2
constexpr uint32_t head_caps_source(uint32_t head, uint32_t word) { return 0x616104u + head * 0x800u + word * 4u; }
constexpr uint32_t dac_caps(uint32_t i) { return 0x6101c0u + i * 0x800u; }
inline constexpr uint32_t kSupervisor = 0x6101d0;
constexpr uint32_t super_head(uint32_t head) { return 0x6101d4u + head * 0x800u; }
constexpr uint32_t exc_stat(uint32_t chid, bool gp102) { return (gp102 ? 0x6111f0u : 0x6101f0u) + chid * 12u; }
constexpr uint32_t exc_data(uint32_t chid, bool gp102) { return exc_stat(chid, gp102) + 4u; }
constexpr uint32_t exc_code(uint32_t chid, bool gp102) { return exc_stat(chid, gp102) + 8u; }
constexpr uint32_t chan_ctrl(uint32_t ctrl) { return 0x610490u + ctrl * 0x10u; }
constexpr uint32_t chan_push(uint32_t ctrl, bool gp102) { return (gp102 ? 0x611494u : 0x610494u) + ctrl * 0x10u; }
constexpr uint32_t chan_push2(uint32_t ctrl, bool gp102) { return chan_push(ctrl, gp102) + 4u; }
constexpr uint32_t chan_push3(uint32_t ctrl, bool gp102) { return chan_push(ctrl, gp102) + 8u; }
inline constexpr uint32_t kCaps = 0x612004;
inline constexpr uint32_t kHeadCount = 0x022448;
constexpr uint32_t head_underflow(uint32_t head) { return 0x616308u + head * 0x800u; }
constexpr uint32_t sor_caps(uint32_t i) { return 0x6301c4u + i * 0x800u; }
inline constexpr uint32_t kVbiosOwner = 0x6194e8;
inline constexpr uint32_t kMaxDacs = 4, kMaxSors = 8, kMaxHeads = 4, kChannels = 17;   // ctrl 0 to 16 (5.5)
}  // namespace evo2

namespace nvd {
inline constexpr uint32_t kInst = 0x610010;       // 8 | target
inline constexpr uint32_t kInstHi = 0x610014;     // inst >> 16
inline constexpr uint32_t kHeadSorMask = 0x610060;
inline constexpr uint32_t kWindowMask = 0x610064;
inline constexpr uint32_t kLockPinCaps = 0x610068;
inline constexpr uint32_t kCounts = 0x610074;
inline constexpr uint32_t kLockCaps = 0x610078;
constexpr uint32_t chan_ctrl(uint32_t ctrl) { return 0x6104e0u + ctrl * 4u; }
inline constexpr uint32_t kCoreState = 0x610630;
constexpr uint32_t channel_state(uint32_t ctrl) { return 0x610664u + (ctrl - 1u) * 4u; }   // windows, window-imms, cursors (ctrl >= 1)
inline constexpr uint32_t kSupervisor = 0x6107a8;
constexpr uint32_t super_head(uint32_t head) { return 0x6107acu + head * 4u; }
constexpr uint32_t chan_push_hi(uint32_t ctrl) { return 0x610b20u + ctrl * 0x10u; }
constexpr uint32_t chan_push_lo(uint32_t ctrl) { return 0x610b24u + ctrl * 0x10u; }
constexpr uint32_t chan_subdevice(uint32_t ctrl) { return 0x610b28u + ctrl * 0x10u; }
constexpr uint32_t chan_client(uint32_t ctrl) { return 0x610b2cu + ctrl * 0x10u; }
constexpr uint32_t exc_stat(uint32_t chid) { return 0x611020u + chid * 12u; }
constexpr uint32_t exc_data(uint32_t chid) { return 0x611024u + chid * 12u; }
constexpr uint32_t exc_code(uint32_t chid) { return 0x611028u + chid * 12u; }
constexpr uint32_t head_timing(uint32_t head) { return 0x611800u + head * 4u; }
inline constexpr uint32_t kCtrlError = 0x611848;
inline constexpr uint32_t kExcWindow = 0x61184c;
inline constexpr uint32_t kExcWindowImm = 0x611850;
inline constexpr uint32_t kExcOther = 0x611854;
inline constexpr uint32_t kAwakenWindow = 0x611858;
inline constexpr uint32_t kAwakenOther = 0x61185c;
inline constexpr uint32_t kSuperStat = 0x611860;
constexpr uint32_t gsp_head_timing(uint32_t head) { return 0x611c00u + head * 4u; }
inline constexpr uint32_t kCtrlDisp = 0x611c30;
constexpr uint32_t head_timing_mask(uint32_t head) { return 0x611cc0u + head * 4u; }
inline constexpr uint32_t kExcWindowMask = 0x611ce4;
inline constexpr uint32_t kExcWindowImmMask = 0x611ce8;
inline constexpr uint32_t kExcOtherMask = 0x611cec;
inline constexpr uint32_t kCtrlDispMask = 0x611cf0;
inline constexpr uint32_t kOrMask = 0x611cf4;
constexpr uint32_t head_timing_en(uint32_t head) { return 0x611d80u + head * 4u; }
inline constexpr uint32_t kExcWindowEn = 0x611da4;
inline constexpr uint32_t kExcWindowImmEn = 0x611da8;
inline constexpr uint32_t kExcOtherEn = 0x611dac;
inline constexpr uint32_t kCtrlDispEn = 0x611db0;
inline constexpr uint32_t kOrEn = 0x611db4;
inline constexpr uint32_t kIntr = 0x611ec0;
constexpr uint32_t gb202_head_timing_en(uint32_t head) { return 0x611ef0u + head * 4u; }
inline constexpr uint32_t kGb202Rearm = 0x611f34;
inline constexpr uint32_t kVbiosOwner = 0x6254e8;
constexpr uint32_t ihub_caps_source(uint32_t i) { return 0x62e000u + i * 4u; }
constexpr uint32_t window_caps_source(uint32_t n, uint32_t word, bool tu102) { return (tu102 ? 0x630100u : 0x630050u) + n * 0x800u + word * 4u; }
constexpr uint32_t postcomp_caps_source(uint32_t h, uint32_t word, bool tu102) { return (tu102 ? 0x616140u : 0x616100u) + h * 0x800u + word * 4u; }
constexpr uint32_t rg_caps_source(uint32_t h) { return 0x616300u + h * 0x800u; }
constexpr uint32_t sor_caps_source(uint32_t i) { return 0x61c000u + i * 0x800u; }
// The capability area (5.10).
inline constexpr uint32_t kCapSys = 0x640000;
inline constexpr uint32_t kCapSysB = 0x640004;
inline constexpr uint32_t kCapLockPins = 0x640008;
inline constexpr uint32_t kCapMisc = 0x64000c;
constexpr uint32_t cap_ihub(uint32_t i) { return 0x640010u + i * 4u; }
constexpr uint32_t cap_postcomp(uint32_t h, uint32_t word, bool tu102) { return (tu102 ? 0x640680u : 0x640030u) + h * 0x20u + word * 4u; }
constexpr uint32_t cap_rg(uint32_t h) { return 0x640048u + h * 0x20u; }
constexpr uint32_t cap_sor(uint32_t i) { return 0x640144u + i * 8u; }
constexpr uint32_t cap_window(uint32_t n, uint32_t word, bool tu102) { return (tu102 ? 0x640780u : 0x6401e4u) + n * 0x20u + word * 4u; }
inline constexpr uint32_t kMaxHeads = 8, kMaxSors = 8, kMaxWindows = 32, kChannels = 81;   // ctrl 0 to 80 (5.5)
}  // namespace nvd

// Bits used by the sequences.
namespace bits {
inline constexpr uint32_t kChanEnable = 0x1, kChanDma = 0x2, kChanPutEnable = 0x10, kChanErrCheck = 0x1000, kChanCore = 0x01000000;
inline constexpr uint32_t kChanBusy = 0x80000000u;
inline constexpr uint32_t kVbiosOwns = 0x1, kVbiosStatus = 0x2;
inline constexpr uint32_t kVbiosRelease = 0x100;            // INTR_1 / INTR_SUPER bit 8
inline constexpr uint32_t kSuperRelease = 0x80000000u;
inline constexpr uint32_t kExcAcknowledge = 0x90000000u;    // RESTART | RESTART_MODE = skip
}  // namespace bits

// GPIO (5.9, 12.13.1).
namespace gpio {
inline constexpr uint32_t kNv10Lines01 = 0x600818;     // lines 0 and 1, 16 bits per line
inline constexpr uint32_t kNv10Lines2to9 = 0x60081c;   // 4 bits per line
inline constexpr uint32_t kNv10Lines10to13 = 0x600850; // 4 bits per line
inline constexpr uint32_t kNv10IntrStatus = 0x001104, kNv10IntrEnable = 0x001144;
// NV50/G94: lines 0-7, 8-15, 16-23, 24-31, a nibble per line.
constexpr uint32_t nv50_line_register(uint32_t line) {
  constexpr uint32_t kRegs[4] = {0xe104, 0xe108, 0xe280, 0xe284};
  return kRegs[(line >> 3) & 3];
}
inline constexpr uint32_t kNv50Special0 = 0xe100, kNv50Special1 = 0xe28c;   // GPIO_MODE_0 (lines 0-15), GPIO_MODE_1 (16-31, G94)
inline constexpr uint32_t kNv50IntrStatus0 = 0xe054, kNv50IntrEnable0 = 0xe050;
inline constexpr uint32_t kG94IntrStatus1 = 0xe074, kG94IntrEnable1 = 0xe070;
constexpr uint32_t gf119_line(uint32_t line) { return 0xd610u + line * 4u; }
constexpr uint32_t ga102_line(uint32_t line) { return 0x021200u + line * 4u; }
inline constexpr uint32_t kGf119Trigger = 0xd604;     // bit 0: apply OUT/OE/OUT_NEG
constexpr uint32_t gf119_special_in(uint32_t k) { return 0xd740u + k * 4u; }
inline constexpr uint32_t kGf119SpecialInputs = 24;
inline constexpr uint32_t kGk104IntrStatus0 = 0xdc00, kGk104IntrEnable0 = 0xdc08, kGk104IntrStatus1 = 0xdc80, kGk104IntrEnable1 = 0xdc88;
inline constexpr uint32_t kGa102IntrStatus0 = 0x021640, kGa102IntrEnable0 = 0x021648, kGa102IntrStatus1 = 0x02164c,
                          kGa102IntrEnable1 = 0x021654;
}  // namespace gpio

// Bit-banged I2C (12.10).
namespace i2c {
inline constexpr uint32_t kCrtcIndex = 0x6013d4, kCrtcData = 0x6013d5;   // head 0's VGA CRTC index and data ports (6.1)
constexpr uint32_t nv4e_line(uint32_t offset) { return 0x600800u + offset; }
inline constexpr uint32_t kNv50Ports = 10;
constexpr uint32_t nv50_port(uint32_t port) {
  constexpr uint32_t kRegs[kNv50Ports] = {0xe138, 0xe150, 0xe168, 0xe180, 0xe254, 0xe274, 0xe764, 0xe780, 0xe79c, 0xe7b8};
  return kRegs[port < kNv50Ports ? port : 0];
}
constexpr uint32_t gf119_port(uint32_t port) { return 0xd014u + port * 0x20u; }
inline constexpr uint32_t kGf119Ports = 16;            // the CCB's 4-bit port (5-bit in version 0x41, 0x1f = none)
inline constexpr uint32_t kBitBangInit = 7;            // SCL and SDA released, bit-bang mode (bit 2)
}  // namespace i2c

// DP AUX channels (12.11).
namespace aux {
constexpr uint32_t g94_base(uint32_t ch) { return 0xe4c0u + ch * 0x50u; }
constexpr uint32_t gm200_base(uint32_t ch) { return 0xd930u + ch * 0x50u; }
inline constexpr uint32_t kWriteData = 0x00, kReadData = 0x10, kAddress = 0x20, kControl = 0x24, kStatus = 0x28, kAutoDpcd = 0x38;
inline constexpr uint32_t kPadControl = 0x40, kPadEnable = 0x4c;   // the pad registers 0xe500/0xe50c (0xd970/0xd97c) are aux base + these
inline constexpr uint32_t kG94IntrEnable = 0xe068, kG94IntrStatus = 0xe06c;
inline constexpr uint32_t kGk104IntrEnable = 0xdc68, kGk104IntrStatus = 0xdc60;
}  // namespace aux

}  // namespace hardware::nv_evo
