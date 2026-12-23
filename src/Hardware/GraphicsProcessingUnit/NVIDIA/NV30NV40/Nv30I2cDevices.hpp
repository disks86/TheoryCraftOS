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

// The external I2C display devices of an NV30/NV40-family board (docs/Hardware/Nvidia/NV30NV40.md section 12, "External I2C devices",
// and NV30NV40.I2cDevices.md sections 1 to 4):
//   - Nv30Sil164: the Silicon Image SiI 164 TMDS transmitter of a DCB TMDS entry with location 1, its address rule, identification, the
//     dual-link partner at 0x39, the register programming after the output's VBIOS TMDS script, and the power-on rule;
//   - Nv30Ch7006: the Chrontel CH7006 TV encoder of a DCB TV entry with location 1: probe, the VBIOS state saved at load and given back at
//     unload, connection detection, the mode list of each norm, the full register image of a mode (PLL, subcarrier, black level, flicker
//     filter, contrast, position) and the power register.
//
// The GPU side of an external TV output (CR49, TV_SETUP, the TV timing registers and the TV clock selects) is in Nv30Tv.hpp. Nothing
// here is synchronized: the display owner serializes calls. Nothing allocates.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV30NV40/Nv30DisplayTables.generated.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV30NV40/Nv30Status.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV30NV40/Nv30Therm.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosDcb.hpp"

namespace hardware::nv_nv30 {

// The I2C result of a display-device transfer as the unit's status: a NACK is a missing device, a hung clock a timeout.
constexpr Nv30Status nv30_from_i2c(nv_vbios::NvVbiosI2cStatus status) {
  switch (status) {
    case nv_vbios::NvVbiosI2cStatus::Ok: return Nv30Status::Ok;
    case nv_vbios::NvVbiosI2cStatus::Nack: return Nv30Status::NoDevice;
    case nv_vbios::NvVbiosI2cStatus::Timeout:
    case nv_vbios::NvVbiosI2cStatus::Busy: return Nv30Status::Timeout;
    case nv_vbios::NvVbiosI2cStatus::Unsupported: return Nv30Status::Unsupported;
  }
  return Nv30Status::Unsupported;
}

// Section 12: a 0-100 user setting mapped through three points (y0 at 0, y1 at 50, y2 at 100), integer arithmetic truncating.
constexpr int32_t nv30_interpolate(int32_t y0, int32_t y1, int32_t y2, int32_t x) {
  return y1 + (x < 50 ? y1 - y0 : y2 - y1) * (x - 50) / 50;
}

// The connector of a TV output: selected by the user or detected. Component exists on the integrated encoder only.
enum class Nv30TvConnector : uint8_t { Unknown, Composite, SVideo, Component, Scart };

// ---- SiI 164 ----

inline constexpr uint8_t kNv30Sil164Address = 0x38, kNv30Sil164AlternateAddress = 0x3a, kNv30Sil164PartnerAddress = 0x39;
inline constexpr uint32_t kNv30Sil164MinKhz = 32'000, kNv30Sil164SingleLinkMaxKhz = 165'000, kNv30Sil164DualLinkMaxKhz = 330'000;

// Section 12 step 1: 0x3a when the DCB 2.2-3.x slave-address field is 7, or (DCB 4.0 and later) the external link type is 7; else 0x38.
uint8_t nv30_sil164_address(const nv_vbios::NvVbiosDcbOutput& output, uint8_t dcb_version);

// Section 12 step 4: two DCB TMDS entries on the same bus with the same address share one transmitter (program the one that answers).
constexpr bool nv30_sil164_shared(uint8_t bus_a, uint8_t address_a, uint8_t bus_b, uint8_t address_b) {
  return bus_a == bus_b && address_a == address_b;
}

class Nv30Sil164 {
 public:
  // `bus`: the primary I2C port of the CCB table (not the entry's DDC port).
  Nv30Sil164(INv30I2cBus& bus, uint8_t address) : bus_(bus), address_(address) {}

  // Identifies the transmitter (vendor 0x0001 at 0x01:0x00, device 0x0006 at 0x03:0x02) and looks for the dual-link partner at 0x39
  // (an address-only write acknowledged). NoDevice when nothing answers or the IDs differ; Timeout for a hung bus.
  [[nodiscard]] Nv30Status probe();
  bool present() const { return present_; }
  bool has_partner() const { return partner_; }
  uint8_t address() const { return address_; }
  // 32-165 MHz, or up to 330 MHz with a partner.
  uint32_t max_clock_khz() const { return partner_ ? kNv30Sil164DualLinkMaxKhz : kNv30Sil164SingleLinkMaxKhz; }
  // BadArgument for a clock outside the range.
  [[nodiscard]] Nv30Status check_clock(uint32_t khz) const;

  // After the output's VBIOS TMDS script and the TEST_CONTROL write: 0x08 = 0x32, 0x09 = 0x21, 0x0a = 0x80, 0x0c = 0x89, 0x0e = 0,
  // 0x0d = 0x90 above 165 MHz else 0, on the transmitter and then on the partner; then 0x08 bit 0 set on the transmitter, and on the
  // partner set above 165 MHz and cleared otherwise. Unsupported before a successful probe(); BadArgument for a clock out of range.
  // Linux never powers the transmitter down on DPMS off, so neither does this unit (only the timing generator is switched off).
  [[nodiscard]] Nv30Status program(uint32_t clock_khz);

  // Register values of the programming (section 12 table).
  static constexpr uint8_t kControl0 = 0x32, kDetect = 0x21, kControl1 = 0x80, kControl2 = 0x89, kPllZone = 0x00, kDualLink = 0x90;
  static constexpr uint8_t kPowerOn = 0x01;

 private:
  [[nodiscard]] Nv30Status write_settings(uint8_t address, uint32_t clock_khz);
  [[nodiscard]] Nv30Status set_power(uint8_t address, bool on);

  INv30I2cBus& bus_;
  uint8_t address_;
  bool present_ = false;
  bool partner_ = false;
};

// ---- CH7006 ----

inline constexpr uint8_t kNv30Ch7006Address = 0x75;
inline constexpr uint32_t kNv30Ch7006ImageRegisters = 0x22;   // 0x00 - 0x21: the registers a mode programs
inline constexpr uint32_t kNv30Ch7006CrystalKhz = 14318;
inline constexpr uint16_t kNv30Ch7006MaxN = 649, kNv30Ch7006MaxM = 314;

namespace ch7006 {
inline constexpr uint8_t kDispMode = 0x00, kFlicker = 0x01, kBandwidth = 0x03, kInputFormat = 0x04, kClockMode = 0x06, kStartActive = 0x07,
                         kPositionOverflow = 0x08, kBlackLevel = 0x09, kHpos = 0x0a, kVpos = 0x0b, kInputSync = 0x0d, kPower = 0x0e,
                         kDetect = 0x10, kContrast = 0x11, kPllOverflow = 0x13, kPllM = 0x14, kPllN = 0x15, kBufferedClock = 0x17,
                         kSubcarrier0 = 0x18, kPllControl = 0x20, kCalcSubcarrier = 0x21, kVersion = 0x25, kUndocumented3d = 0x3d;
inline constexpr uint8_t kPowerNotReset = 0x08, kPowerScart = 0x10;
inline constexpr uint8_t kPdCvbsOff = 0, kPdPowerOff = 1, kPdSvideoOff = 2, kPdNormal = 3, kPdFullPowerOff = 4;
inline constexpr uint8_t kInputFormatI = 5, kDacGain76 = 0x40;
inline constexpr uint8_t kClockModeNvidia = 0xc0;   // subcarrier locked, master, XCM = PCM = 1x
inline constexpr uint8_t kPout33V = 0x20;           // register 0x1b bit 5
inline constexpr uint8_t kPllCap = 0x10;            // register 0x20 bit 4
}  // namespace ch7006

// The norms of section 12 (DISPMODE output standard code, subcarrier, black level).
enum class Nv30Ch7006Norm : uint8_t { Pal, PalM, PalN, PalNc, Pal60, NtscM, NtscJ };
inline constexpr uint32_t kNv30Ch7006Norms = 7;

struct Nv30Ch7006NormInfo {
  const char* name;
  uint8_t output_standard;   // DISPMODE bits 4:3
  bool pal_like;             // PAL, PAL-N, PAL-Nc: 625 lines, the PAL-family modes
  uint16_t black_level_milli;   // 339, 286 or 300 (thousandths)
  uint16_t vtotal, vdisplay, hvirtual;
  uint16_t voffset;          // 16 for PAL-M and PAL-60
};
const Nv30Ch7006NormInfo& nv30_ch7006_norm(Nv30Ch7006Norm norm);

// The user settings of a CH7006 output (each 0-100 unless stated).
struct Nv30Ch7006Settings {
  Nv30Ch7006Norm norm = Nv30Ch7006Norm::Pal;   // Linux's default
  uint8_t scale = 1;          // 0 more blanking, 1 the default, 2 less blanking: which modes are offered
  uint8_t flicker = 50, contrast = 50, brightness = 50, hmargin = 50, vmargin = 50;
};
// BadArgument for a setting out of range (scale above 2, a value above 100, a norm outside the list).
[[nodiscard]] Nv30Status nv30_ch7006_check_settings(const Nv30Ch7006Settings& settings);

// The mode the head must produce for an encoder mode: the companion's timings, horizontal sync 16 pixels after the encoder's input
// width for 64 pixels, vertical sync 10 lines after the active height for 16 lines.
struct Nv30Ch7006HeadMode {
  uint32_t clock_khz = 0;
  uint16_t hdisplay = 0, hsync_start = 0, hsync_end = 0, htotal = 0;
  uint16_t vdisplay = 0, vsync_start = 0, vsync_end = 0, vtotal = 0;
  bool positive_sync = false;   // both syncs positive, else both negative
};
// The encoder's input frame of DISPMODE input-resolution code 0-4 (512x384, 720x400, 640x400, 640x480, 800x600).
[[nodiscard]] bool nv30_ch7006_input_frame(uint8_t input_resolution, uint16_t* width, uint16_t* height);
[[nodiscard]] Nv30Status nv30_ch7006_head_mode(const Nv30Ch7006ModeRow& row, Nv30Ch7006HeadMode* out);

// Whether a mode is listed for a norm (its family) and scale setting (its scale mask).
bool nv30_ch7006_mode_offered(const Nv30Ch7006ModeRow& row, Nv30Ch7006Norm norm, uint8_t scale);
// The mode list entry the head mode belongs to: same norm family, active size, totals and clock (the "refuse any other mode" rule).
const Nv30Ch7006ModeRow* nv30_ch7006_find_mode(Nv30Ch7006Norm norm, uint32_t clock_khz, uint16_t hdisplay, uint16_t vdisplay, uint16_t htotal,
                                               uint16_t vtotal);
// The subcarrier increment of a mode under a norm; 0 when the mode is not of the norm's family.
uint32_t nv30_ch7006_fsci(const Nv30Ch7006ModeRow& row, Nv30Ch7006Norm norm);

// Step 11: the first (N 0-649 outer, M 0-314 inner) pair whose 14318 * (N + 2) / (M + 2) kHz is nearest `clock_khz`. BadArgument for 0.
[[nodiscard]] Nv30Status nv30_ch7006_pll(uint32_t clock_khz, uint16_t* n, uint16_t* m);
// Step 9: the black-level register for a norm and brightness.
uint8_t nv30_ch7006_black_level(Nv30Ch7006Norm norm, uint8_t brightness);
// Step 13: the position registers, HP and VP (9 bits each).
void nv30_ch7006_position(const Nv30Ch7006ModeRow& row, Nv30Ch7006Norm norm, uint8_t hmargin, uint8_t vmargin, uint16_t* hpos, uint16_t* vpos);
// Step 12: the power register (bit 3 set): on by connector, off by the version ID.
uint8_t nv30_ch7006_power(bool on, Nv30TvConnector connector, uint8_t version_id);

// The register image of one mode: registers 0x00-0x21 (0x02, 0x05, 0x0c, 0x0f, 0x12, 0x16 unused, kept 0).
struct Nv30Ch7006State {
  uint8_t regs[kNv30Ch7006ImageRegisters] = {};
};
// Steps 2 to 13. `pll_control` is register 0x20 as saved at load; `version_id` register 0x25; `on` and `connector` select the power level.
[[nodiscard]] Nv30Status nv30_ch7006_compute(const Nv30Ch7006ModeRow& row, const Nv30Ch7006Settings& settings, Nv30TvConnector connector,
                                             bool on, uint8_t pll_control, uint8_t version_id, Nv30Ch7006State* out);

// Step 14's order (0x0e first). The save and restore of the VBIOS state use the same order.
inline constexpr uint8_t kNv30Ch7006RegisterOrder[] = {0x0e, 0x00, 0x01, 0x03, 0x04, 0x06, 0x07, 0x08, 0x09, 0x0a, 0x0b, 0x0d, 0x10, 0x11,
                                                       0x13, 0x14, 0x15, 0x17, 0x18, 0x19, 0x1a, 0x1b, 0x1c, 0x1d, 0x1e, 0x1f, 0x20, 0x21};

// Connection detection's decode of register 0x10 (bits 3, 2, 1 = Y, C, CVBS unloaded).
Nv30TvConnector nv30_ch7006_decode_detect(uint8_t detect);

class Nv30Ch7006 {
 public:
  explicit Nv30Ch7006(INv30I2cBus& bus) : bus_(bus) {}

  // Present when a read of 0x25 is acknowledged; then the VBIOS-programmed state is saved (for unload and for 0x20) and 0x3d = 0 written.
  // NoDevice when nothing answers at 0x75; Timeout for a hung bus.
  [[nodiscard]] Nv30Status probe();
  bool present() const { return present_; }
  uint8_t version_id() const { return version_; }
  const Nv30Ch7006State& saved() const { return saved_; }
  const Nv30Ch7006State& current() const { return current_; }

  // Sense cycle: save 0x10, 0x0e, 0x06; 0x0e = 0x0b, 0x06 = 0x40, 0x10 = 1, 0x10 = 0; read 0x10; restore 0x06, 0x0e, 0x10 (also after a
  // failed read). `out` is Unknown when nothing is connected.
  [[nodiscard]] Nv30Status detect(Nv30TvConnector* out);

  // Looks up the mode (BadArgument when the head mode is not an encoder mode of the norm or a setting is out of range), computes the image
  // and writes it in step 14's order. `connector`: the selected one, or the detected one, or Unknown.
  [[nodiscard]] Nv30Status mode_set(const Nv30Ch7006HeadMode& mode, const Nv30Ch7006Settings& settings, Nv30TvConnector connector, bool on);
  // DPMS: the power register only. Unsupported before a mode set.
  [[nodiscard]] Nv30Status set_power(bool on, Nv30TvConnector connector);
  // After a resume: 0x3d = 0, then the current image again (when a mode was set).
  [[nodiscard]] Nv30Status resume();
  // Gives the encoder back to the VBIOS: the saved registers in the save order. Unsupported before a probe.
  [[nodiscard]] Nv30Status restore();

 private:
  [[nodiscard]] Nv30Status read(uint8_t reg, uint8_t* value);
  [[nodiscard]] Nv30Status write(uint8_t reg, uint8_t value);
  [[nodiscard]] Nv30Status load(const Nv30Ch7006State& state);

  INv30I2cBus& bus_;
  Nv30Ch7006State saved_{};
  Nv30Ch7006State current_{};
  uint8_t version_ = 0;
  bool present_ = false;
  bool mode_set_ = false;
};

}  // namespace hardware::nv_nv30
