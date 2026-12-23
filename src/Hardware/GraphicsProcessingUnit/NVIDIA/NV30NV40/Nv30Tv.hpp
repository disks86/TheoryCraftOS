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

// The TV side of the NV30/NV40-family display (docs/Hardware/Nvidia/NV30NV40.md section 12, "Output routing and load detection", "TV
// encoder (PTV)" and the GPU half of "External I2C devices"; tables in NV30NV40.TvEncoder.md):
//   - Nv30DacLoad: the DAC load detection of section 12 (any DAC at RAMDAC offset 0 or 0x68, analog or TV), the TV pin decode, and the
//     NV42/NV43 TV sequence;
//   - nv30_tv_compute(): the full state of a TV standard on the integrated encoder: for a standard-definition standard the PTV registers,
//     the 64-byte encoder image with the connector, saturation and hue overrides and the flicker-filter banks of the companion's model;
//     for a component (CTV) standard the 38 CTV words, the flat-panel timing generator and the rescaler; and the head-state fields the
//     mode set loads (CR53, CR54, 0x680630, TV_SETUP, 0x6808c0, FP registers, pixel clock);
//   - Nv30TvEncoder: the register side of the integrated encoder: save and restore of the PTV block, DACCLK routing, the state load of
//     step 6 with the 0x3e pulse, the TEST_CONTROL commit and DPMS;
//   - Nv30ExternalTvHead: the GPU side of a CH7006 output (CR49 binding, TV_SETUP, the TV timing registers, the TV clock selects).
//
// The display owner serializes every call (the VGA ports are index/data pairs). Nothing allocates.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/KernelTimeSource.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoNv04Mode.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoNv04State.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoNv04Vga.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV30NV40/Nv30Chip.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV30NV40/Nv30DisplayTables.generated.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV30NV40/Nv30Gpio.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV30NV40/Nv30I2cDevices.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV30NV40/Nv30Status.hpp"

namespace hardware::nv_nv30 {

// Section 12 register addresses (head 0; + 0x2000 for head 1; the second DAC's TEST_CONTROL and DACCLK at + 0x68).
namespace tvreg {
inline constexpr uint32_t kHeadStride = 0x2000, kSecondDac = 0x68;
inline constexpr uint32_t kPllCoeffSelect = 0x68050c, kDacClk = 0x68052c, kTestControl = 0x680608, kTestPointData = 0x680610;
inline constexpr uint32_t k630 = 0x680630, kTvSetup = 0x680700, kTvVtotal = 0x680720, kTvVskew = 0x680724, kTvVsyncDelay = 0x680728,
                          kTvHtotal = 0x68072c, kTvHskew = 0x680730, kTvHsyncDelay = 0x680734, kTvHsyncDelay2 = 0x680738;
inline constexpr uint32_t kFpHoriz = 0x680820, kFpTgControl = 0x680848, kCtv = 0x680c00;
inline constexpr uint32_t kPowerCtrl2 = 0x001588, kPowerCtrl4 = 0x001590;
// PTV.
inline constexpr uint32_t kPtv200 = 0x00d200, kPtv204 = 0x00d204, kPtv208 = 0x00d208, kPtv20c = 0x00d20c, kPtvIndex = 0x00d220,
                          kPtvData = 0x00d224, kPtv304 = 0x00d304, kPtvHFilter = 0x00d310, kPtvHFilter2 = 0x00d390, kPtv500 = 0x00d500,
                          kPtv504 = 0x00d504, kPtv508 = 0x00d508, kPtvVFilter = 0x00d510, kPtv600 = 0x00d600;
inline constexpr uint32_t kFilterGroupOffset[4] = {0x00, 0x1c, 0x40, 0x5c};
// Fields.
inline constexpr uint32_t kTestTpInsEn = 1u << 12, kTestDacPowerDown = 1u << 16, kTestSenseAllHigh = 1u << 28;
inline constexpr uint32_t kFpTgDisabled = 0x20000022;   // display enable, hsync and vsync all disabled
inline constexpr uint32_t kFpTgVsyncPos = 1u << 0, kFpTgHsyncPos = 1u << 4, kFpTgReadProg = 1u << 20, kFpTgWidth12 = 1u << 24,
                          kFpTgDispenPos = 1u << 28;
inline constexpr uint32_t kFpDebug0XScale = 1u << 0, kFpDebug0YScale = 1u << 4, kFpDebug0Tmds = 1u << 7, kFpDebug0XBilinear = 1u << 8,
                          kFpDebug0YBilinear = 1u << 12, kFpDebug0XRound = 1u << 20, kFpDebug0YRound = 1u << 24;
inline constexpr uint32_t kFpDebug1XTest = 1u << 12, kFpDebug1YTest = 1u << 28;
inline constexpr uint32_t kFpMarginBlackYCbCr = 0x801080;
}  // namespace tvreg

// The RAMDAC offset of a DAC output from its DCB OR field (bit 0 = A at 0, bit 2 = C at 0x68). BadArgument for any other OR.
[[nodiscard]] Nv30Status nv30_dac_offset(uint8_t or_mask, uint32_t* offset);

// ---- Load detection ----

// The TV pin mask of a sample (TEST_CONTROL bits 31:29 as (sample >> 28) & 0xe) and its connector: 0x2 or 0x4 composite, 0xc S-Video,
// 0xe component when the DCB TV entry has component output, else SCART; anything else Unknown (disconnected).
constexpr uint8_t nv30_tv_pin_mask(uint32_t sample) { return static_cast<uint8_t>((sample >> 28) & 0xeu); }
Nv30TvConnector nv30_tv_connector_of_pins(uint8_t pins, bool component_output);

struct Nv30TvSense {
  Nv30TvConnector connector = Nv30TvConnector::Unknown;
  uint8_t pins = 0;       // the pin mask (composite needs it for PTV 0xd204)
  bool known = true;      // false when a board quirk fixed the pin mask: the connection state is then unknown
};

class Nv30DacLoad {
 public:
  static constexpr uint64_t kGpioSettleUs = 4000, kRouteSettleUs = 1000, kSampleSettleUs = 5000, kNv42SampleUs = 20000;
  static constexpr uint32_t kVgaTestValue = 0x140u | 0x140u << 10 | 0x140u << 20;
  static constexpr uint32_t kTvTestValue = 0xa0u | 0xa0u << 10 | 0xa0u << 20;
  static constexpr uint32_t kNv42TestValue = 0x82u | 0xebu << 10 | 0x82u << 20;

  // `gpio` may be null (a board without a GPIO table: no TV-DAC lines to drive).
  Nv30DacLoad(nv_evo::NvEvoNv04Vga& vga, const Nv30Chip& chip, INv30GpioFunctions* gpio) : vga_(vga), chip_(chip), gpio_(gpio) {}

  // Steps 1 to 5 for the DAC at `dac_offset` (0 or 0x68): the sample (dac TEST_CONTROL read twice, ANDed). `test_value` is the TESTPOINT
  // value (r | g << 10 | b << 20). Everything changed is restored. BadArgument for another offset; NoDevice when the DAC reads all-ones.
  [[nodiscard]] Nv30Status sample(uint32_t dac_offset, bool tv, uint32_t test_value, uint32_t* out);
  // A monitor on the DAC: sample bit 28. `vbios_value`: the VBIOS DAC test value, 0 for none (then 0x140 per channel).
  [[nodiscard]] Nv30Status detect_analog(uint32_t dac_offset, uint32_t vbios_value, bool* present);
  // A TV on the DAC: the generic sequence with the TV-DAC GPIOs at 1 and 0xa0 per channel (or the VBIOS TV value), or on chipsets 0x42 and
  // 0x43 their own sequence. `quirk_pins`: a pin mask a board quirk fixes (0 = none): then nothing is sampled and `known` is false.
  [[nodiscard]] Nv30Status detect_tv(uint32_t dac_offset, uint32_t vbios_tv_value, bool component_output, uint8_t quirk_pins, Nv30TvSense* out);

 private:
  [[nodiscard]] Nv30Status sample_nv42(uint32_t dac_offset, uint32_t test_value, uint32_t* out);
  void save_gpios(bool had[2], bool was[2]);
  [[nodiscard]] Nv30Status drive_gpios(const bool had[2], bool value);
  [[nodiscard]] Nv30Status restore_gpios(const bool had[2], const bool was[2]);

  nv_evo::NvEvoNv04Vga& vga_;
  Nv30Chip chip_;
  INv30GpioFunctions* gpio_;
};

// ---- Integrated encoder state ----

enum class Nv30TvStandard : uint8_t { Pal, PalM, PalN, PalNc, NtscM, NtscJ, Hd480i, Hd576i, Hd480p, Hd576p, Hd720p, Hd1080i };
inline constexpr uint32_t kNv30TvStandards = 12;
// hd480p, hd576p, hd720p and hd1080i drive the CTV block; the others the PTV encoder.
constexpr bool nv30_tv_is_ctv(Nv30TvStandard s) { return static_cast<uint32_t>(s) >= static_cast<uint32_t>(Nv30TvStandard::Hd480p); }
const char* nv30_tv_standard_name(Nv30TvStandard s);

inline constexpr uint32_t kNv30TvSdClockKhz = 90'000, kNv30TvSdMaxModeKhz = 70'000, kNv30TvCtvMaxModeKhz = 400'000;
inline constexpr uint32_t kNv30TvRefreshToleranceMhz = 600;

struct Nv30TvRequest {
  Nv30TvStandard standard = Nv30TvStandard::Pal;   // Linux's default
  uint32_t head = 0;
  uint32_t dac_offset = 0;           // 0 or 0x68 (nv30_dac_offset)
  Nv30TvConnector connector = Nv30TvConnector::Unknown;   // selected, or detected; Unknown drives composite on both pins
  uint8_t pins = 0;                  // the detected pin mask (composite pin choice)
  uint8_t overscan = 50, flicker = 50, saturation = 50, hue = 0;   // 0-100
  nv_evo::NvEvoNv04Mode crtc;        // the CRTC mode the head scans
};

// The mode limits of section 12 ("Mode limits"). BadArgument when the mode cannot be shown on the standard.
[[nodiscard]] Nv30Status nv30_tv_check_mode(Nv30TvStandard standard, const nv_evo::NvEvoNv04Mode& crtc);
// The SD mode list entry `index` (0 - 7) as a mode of `standard`, with the clock that gives the standard's field rate. BadArgument for a
// CTV standard or an index past the list. The component standards offer their own output mode (nv30_tv_output_mode).
[[nodiscard]] Nv30Status nv30_tv_sd_mode(Nv30TvStandard standard, uint32_t index, nv_evo::NvEvoNv04Mode* out);
// The output (component) mode of a CTV standard. BadArgument for an SD standard.
[[nodiscard]] Nv30Status nv30_tv_output_mode(Nv30TvStandard standard, nv_evo::NvEvoNv04Mode* out);

// The overscan value written to PTV 0xd208 bits 15:8: interpolate(0x100, 0xe1, 0xc1, overscan).
constexpr uint32_t nv30_tv_overscan_value(uint8_t overscan) { return static_cast<uint32_t>(nv30_interpolate(0x100, 0xe1, 0xc1, overscan)); }
// One filter bank (horizontal: 0, vertical: 1) of the companion's model: `mode_size` and `native_size` in pixels or lines.
void nv30_tv_filter_bank(uint32_t bank, uint32_t mode_size, uint32_t native_size, uint32_t overscan_value, uint8_t flicker, uint32_t out[4][7]);

struct Nv30PtvRegisters {
  uint32_t d200 = 0, d204 = 0, d208 = 0, d20c = 0, d304 = 0, d500 = 0, d504 = 0, d508 = 0;
  uint32_t d600[6] = {};   // 0xd600, 0xd604, 0xd608, 0xd60c, 0xd610, 0xd614
  uint32_t hfilter[4][7] = {}, hfilter2[4][7] = {}, vfilter[4][7] = {};
  uint8_t encoder[64] = {};
};

struct Nv30TvState {
  Nv30TvStandard standard = Nv30TvStandard::Pal;
  bool ctv = false;
  uint32_t head = 0, dac_offset = 0;
  uint32_t clock_khz = 0;           // the head's pixel clock: 90 MHz (SD) or the standard's
  Nv30PtvRegisters ptv;             // SD standards
  uint32_t ctv_words[kNv30CtvWords] = {};   // CTV standards
  // The flat-panel part of the head state (CTV: the timing generator and rescaler; SD: the generator off).
  uint32_t fp_horiz[7] = {}, fp_vert[7] = {};
  uint32_t fp_tg_control = tvreg::kFpTgDisabled, fp_debug0 = 0, fp_debug1 = 0, fp_debug2 = 0, fp_margin_color = 0;
};

// Steps 3 to 5 for `request` (the mode is checked against the standard's limits first). BadArgument for a setting above 100, a head
// above 1, a DAC offset other than 0 or 0x68, a component connector on a non-component standard, or a mode the standard refuses.
[[nodiscard]] Nv30Status nv30_tv_compute(const Nv30TvRequest& request, Nv30TvState* out);
// Step 3 and 4 into the head state the mode set loads: CR53 = 0x40, CR54 = 0, 0x680630 = 2, TV_SETUP = 1, 0x6808c0 = 0, the FP registers,
// CR33 bit 0 (and bit 3 on head 0) for a CTV standard, the pixel clock (vpll_khz).
void nv30_tv_head_state(const Nv30TvState& state, nv_evo::NvEvoNv04HeadState& head);
// Step 2: DACCLK from its current value.
uint32_t nv30_tv_dacclk(const Nv30Chip& chip, uint32_t current, bool ctv, uint32_t head);

class Nv30TvEncoder {
 public:
  Nv30TvEncoder(driver::IRegisterSpace& bar0, const Nv30Chip& chip, INv30GpioFunctions* gpio) : bar0_(bar0), chip_(chip), gpio_(gpio) {}

  // The PTV block as the VBIOS left it (registers, the three filter banks, the 64 encoder registers), for restore() at unload. NoDevice
  // when PTV reads all-ones.
  [[nodiscard]] Nv30Status save();
  bool saved() const { return saved_; }
  // Unsupported before save().
  [[nodiscard]] Nv30Status restore();

  // Step 1 (the part on this block): the encoder off (0xd200 bit 0 cleared) and the head's flat-panel generator "all disabled".
  [[nodiscard]] Nv30Status prepare(const Nv30TvState& state);
  // Step 2.
  [[nodiscard]] Nv30Status route_dac(const Nv30TvState& state);
  // Step 6: SD: the encoder registers, the three filter banks, then 0xd200 - 0xd614 in order and the 0x3e pulse. CTV: the 38 CTV words of
  // the head. Kept for DPMS and resume.
  [[nodiscard]] Nv30Status load(const Nv30TvState& state);
  // Step 7: TEST_CONTROL (+ DAC offset) = 0xf0000000 below chipset 0x44, else 0x00100000; then DPMS on.
  [[nodiscard]] Nv30Status commit();
  // DPMS. `dac_shared_on`: another output on the same DAC is still on (DACCLK bit 0 stays set). Unsupported before load().
  [[nodiscard]] Nv30Status set_dpms(bool on, bool dac_shared_on);
  // After a resume: the last loaded state again, then commit (when it was on).
  [[nodiscard]] Nv30Status resume();
  bool loaded() const { return loaded_; }
  bool on() const { return on_; }

 private:
  void write_bank(uint32_t base, const uint32_t bank[4][7]);
  void read_bank(uint32_t base, uint32_t bank[4][7]);
  void write_ptv(const Nv30PtvRegisters& ptv);
  [[nodiscard]] Nv30Status drive_tv_gpios(bool on);

  driver::IRegisterSpace& bar0_;
  Nv30Chip chip_;
  INv30GpioFunctions* gpio_;
  Nv30PtvRegisters saved_ptv_{};
  Nv30TvState current_{};
  bool saved_ = false, loaded_ = false, on_ = false;
};

// ---- External encoder: the GPU side ----

class Nv30ExternalTvHead {
 public:
  static constexpr uint64_t kPanelOffUs = 50'000;

  Nv30ExternalTvHead(nv_evo::NvEvoNv04Vga& vga) : vga_(vga) {}

  // Step 1 after the encoder's DPMS off: the head's panel off (FP_TG_CONTROL disabled, 50 ms, CR33 routing bits 0x3b cleared) when it
  // drives one; CR49 bit 4 set on the TV head and cleared on the other; TV_SETUP of the TV head = 0. BadArgument for a head the chip lacks.
  [[nodiscard]] Nv30Status bind(uint32_t head, bool head_drives_panel);
  // Step 2's TV timing registers (htotal, vtotal and the fixed skews and delays), into the head state the mode set loads.
  static void head_state(uint16_t htotal, uint16_t vtotal, nv_evo::NvEvoNv04HeadState& state);
  // Step 3: PLL_COEFF_SELECT bits 19:16 cleared, then for DPMS on the head's TV clock selects (3 << 16 head 0, 3 << 18 head 1) and CR1A
  // bit 7. The encoder's power register is the caller's (Nv30Ch7006::set_power), after this.
  [[nodiscard]] Nv30Status set_clock_select(uint32_t head, bool on);

 private:
  nv_evo::NvEvoNv04Vga& vga_;
};

}  // namespace hardware::nv_nv30
