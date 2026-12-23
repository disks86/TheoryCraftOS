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

// DisplayPort of R600 to Sea Islands (docs/Hardware/AMD/RadeonKmsCore.md 12.12), the parts that are not ATOM table calls:
//
// - the native AUX engine of DCE5 and later (six engines, AUX_CONTROL to AUX_SW_DATA), one message per transaction, with the
//   DisplayPort retry rules, DPCD reads and writes and I2C over AUX on top of it (AmdRadeonNativeAux);
// - the ATOM AUX path: the existing hardware::AmdAux runs ProcessAuxChannelTransaction; atom_aux_hpd() gives the hot-plug argument
//   the Radeon tables take (DCE4 and later only);
// - the link configuration (rate and lane count for a mode), the "DP 1.2 capable" source test, mode validation and the panel mode.
//
// Link training is the existing DpLinkTrainer behind the Radeon source of AmdRadeonDpTrain.hpp.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/AmdAux.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Dpcd.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/I2cEdid.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonRegisterAccess.hpp"
#include "Kernel/Sync.hpp"

namespace hardware::amd_radeon {

// 12.12: the ucHPD_ID argument of ProcessAuxChannelTransaction for hardware::AmdAux: the connector's hot-plug pin on DCE4 and later,
// 0 (the reserved byte of the older argument block) before.
inline uint8_t atom_aux_hpd(const AmdRadeonChip& chip, uint8_t hpd_pin) { return chip.dce4() ? hpd_pin : 0; }

// The DisplayPort AUX rules above one transaction: the DEFER and I2C DEFER retries, chunking, DPCD access and I2C over AUX (the
// DisplayPort 1.2 section 2.7 behaviour, as hardware::AmdAux applies it to the ATOM path). The transport is the derived class's.
class AmdRadeonDpAux : public II2cBus, public IDpcdAux {
 public:
  using Msg = AmdAux::Msg;
  static constexpr uint32_t kTries = AmdAux::kTries, kRetryIntervalUs = AmdAux::kRetryIntervalUs;

  // One message in one transaction: the bytes moved (the payload size for an acknowledged write), or a negative AmdAux result.
  // msg->reply is set when the sink answered.
  virtual int32_t aux_transfer(Msg* msg) = 0;
  // aux_transfer with the retries and reply checks.
  int32_t do_msg(Msg* msg);

  bool dpcd_read(uint32_t address, ByteView out) override;
  bool dpcd_write(uint32_t address, ConstByteView data) override;
  // I2C over AUX: each message opened by an address-only request with the MOT flag, its data in chunks, and the transaction closed by
  // an address-only request without it.
  bool transfer(ArrayView<Message> messages) override;

 protected:
  AmdRadeonDpAux(driver::ITimeSource& time, uint32_t max_read, uint32_t max_write)
      : time_(time), max_read_(max_read), max_write_(max_write) {}
  ~AmdRadeonDpAux() = default;

 private:
  int32_t drain_msg(Msg* msg);
  driver::ITimeSource& time_;
  uint32_t max_read_, max_write_;
};

// 12.12: the native AUX engine (DCE5 and later).
class AmdRadeonNativeAux final : public AmdRadeonDpAux {
 public:
  static constexpr uint32_t kMaxPayload = 16;
  static constexpr uint32_t kPolls = 1000, kPollUs = 100;
  static constexpr uint32_t kEngineOffsets[6] = {0x000, 0x050, 0x0a0, 0x100, 0x150, 0x1a0};
  static constexpr uint32_t kAuxControl = 0x6200, kAuxSwControl = 0x6204, kAuxSwInterruptControl = 0x620c, kAuxSwStatus = 0x6210,
                            kAuxSwData = 0x6218;

  // `aux_id`: the DDC record's AUX id (the engine is its low nibble); `clock_mask_reg`: the DDC record's clock mask register (bit 16
  // hands the pins to the engine); `hpd_pin`: the connector's hot-plug pin (0 to 5).
  AmdRadeonNativeAux(AmdRadeonRegisterAccess& access, uint8_t aux_id, uint32_t clock_mask_reg, uint8_t hpd_pin)
      : AmdRadeonDpAux(access.time(), kMaxPayload, kMaxPayload), access_(access), engine_(aux_id & 0xf), clock_mask_reg_(clock_mask_reg),
        hpd_(hpd_pin) {}

  // Whether the chip has the engines and the id names one.
  bool usable() const { return access_.chip().dce5() && engine_ < 6 && hpd_ < 8; }
  int32_t aux_transfer(Msg* msg) override;

  uint32_t timeouts() const { return timeouts_; }
  uint32_t io_errors() const { return io_errors_; }

 private:
  AmdRadeonRegisterAccess& access_;
  uint8_t engine_;
  uint32_t clock_mask_reg_;
  uint8_t hpd_;
  kernel::Mutex lock_;
  uint32_t timeouts_ = 0, io_errors_ = 0;
};

// 12.12: link configuration.
inline constexpr uint32_t kDpRates[3] = {162000, 270000, 540000};   // 10 kbit/s per lane
inline constexpr uint32_t kDpNutmegRate = 270000;
struct RadeonDpLink {
  uint32_t lanes = 0;       // 0: nothing fits
  uint32_t rate = 0;        // 162000, 270000 or 540000
  uint8_t bandwidth_code() const { return static_cast<uint8_t>(rate / 27000); }   // DPCD 0x100: 0x06, 0x0a, 0x14
};
// Bits per pixel of a colour depth (0: unknown → 24).
inline uint32_t dp_bits_per_pixel(uint32_t bits_per_colour) { return bits_per_colour == 0 ? 24 : 3 * bits_per_colour; }
// The largest pixel clock (kHz) a configuration carries.
inline uint64_t dp_max_pixel_clock(uint32_t lanes, uint32_t rate, uint32_t bits_per_pixel) {
  return bits_per_pixel == 0 ? 0 : uint64_t{lanes} * rate * 8 / bits_per_pixel;
}
// The sink's limits from its DPCD (0x001 rate code, 0x002 bits 4:0 lanes); the first configuration, rates low to high and lanes low
// to high, that carries `pixel_clock_khz`. A Nutmeg DP-to-VGA bridge is fixed at 2.7 Gbit/s.
RadeonDpLink dp_link_config(const Dpcd::Capabilities& sink, uint32_t pixel_clock_khz, uint32_t bits_per_colour, bool nutmeg);
// The source counts as DP 1.2 capable: DCE5 and later, a default display clock of at least 539 MHz (10 kHz units) and an encoder
// with HBR2.
inline bool dp12_capable(const AmdRadeonChip& chip, uint32_t default_display_clock, bool encoder_hbr2) {
  return chip.dce5() && default_display_clock >= 53900 && encoder_hbr2;
}
enum class DpModeStatus : uint8_t { Ok, ClockHigh, NoLink };
// Mode validation of a DP or eDP connector.
DpModeStatus dp_mode_valid(const Dpcd::Capabilities& sink, uint32_t pixel_clock_khz, uint32_t bits_per_colour, bool nutmeg, bool dp12);

// 12.12: the panel mode argument of the encoder SETUP_PANEL_MODE action.
enum class DpPanelMode : uint8_t { External = 0x00, InternalDp2 = 0x01, InternalDp1 = 0x11 };   // AtomBios.Constants DP_PANEL_MODE_*
enum class DpBridge : uint8_t { None, Nutmeg, Travis, Other };
// `edp_config_cap`: DPCD 0x00d. Before DCE4 the action does not exist: External.
DpPanelMode dp_panel_mode(const AmdRadeonChip& chip, bool edp_connector, DpBridge bridge, uint8_t edp_config_cap);

}  // namespace hardware::amd_radeon
