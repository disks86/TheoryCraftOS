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

// The DMCU, the PSR and ABM microcontroller of DCE 11 to DCN 2.0 (docs/Hardware/AMD/DisplayCore.md 8.3 and 7.2 step 11): its state, the
// MCP_INIT_DMCU sequence with the version block and fractional PWM, the MASTER_COMM command protocol, IRAM reads and writes (with
// MCP_INIT_IRAM after a write), the PSR configuration, enable and exit with the wait for the PSR state, the ABM level, pipe and backlight
// ramp commands, the PHY sync lock and the CRC window notifications.
//
// The DMCU has one mailbox. The object keeps no state besides what it read at init, and the caller serialises its use (one caller at a
// time: the display's worker, or the interrupt handler that exits PSR); every wait busy-waits through ITimeSource, so it may run in
// interrupt context, as 8.3 requires for the PSR exit.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayCommon.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::amd_display {

// DC_DMCU_SCRATCH (8.3).
enum class AmdDmcuState : uint8_t { Unloaded = 0, LoadedNotInitialised = 1, Running = 2, Unknown = 3 };

// MASTER_COMM_CMD_REG byte 0 (8.3).
enum class AmdDmcuCommand : uint8_t {
  PsrEnable = 0x20,
  PsrExit = 0x21,
  PsrSet = 0x23,
  PsrSetWaitLoop = 0x31,
  AbmLevelSet = 0x65,
  AbmPipeSet = 0x66,
  BacklightSet = 0x67,
  SetFractionalPwm = 0x6A,
  InitDmcu = 0x88,
  InitIram = 0x89,
  SyncPhyLock = 0x90,
  SyncPhyUnlock = 0x91,
  CrcWindowNotify = 0x92,
  CrcStopUpdate = 0x93,
};

inline constexpr uint32_t kAmdDmcuIramBytes = 1024;          // IRAM_WR_ADDR / IRAM_RD_ADDR are 10 bits
inline constexpr uint32_t kAmdDmcuIramPsrState = 0xF0;       // 0 = PSR inactive
inline constexpr uint32_t kAmdDmcuIramVersionBlock = 0xF1;   // interface, ABM, PSR, build high, build low
inline constexpr uint32_t kAmdDmcuAbmGainStepSize = 0x0060;  // MASTER_COMM_DATA_REG2 of MCP_INIT_DMCU
inline constexpr uint8_t kAmdDmcuAbmDisableImmediately = 255;

// The version block at IRAM 0xF1.
struct AmdDmcuVersions {
  uint8_t interface_version = 0, abm_version = 0, psr_version = 0;
  uint16_t build = 0;
};

// MCP PSR set (0x23): the three data registers of 8.3. Every field is checked against its width.
struct AmdDmcuPsrConfig {
  // MASTER_COMM_DATA_REG1
  uint32_t hysteresis_frames = 0;        // [7:0]
  uint32_t hysteresis_lines = 0;         // [14:8]
  bool rfb_update_auto_enable = false;   // [15]
  uint32_t phy_number = 0;               // [18:16] DP port (PHY)
  uint32_t dcp_select = 0;               // [21:19]
  uint32_t phy_type = 0;                 // [22]
  bool frame_capture_indication = false; // [23]
  uint32_t aux_channel = 0;              // [26:24]
  uint32_t aux_repeat = 0;               // [30:27]
  bool allow_smu_optimisations = false;  // [31]
  // MASTER_COMM_DATA_REG2
  uint32_t dig_front_end = 0;            // [2:0]
  uint32_t dig_back_end = 0;             // [5:3]
  bool skip_wait_for_pll_lock = false;   // [6]
  uint32_t frame_delay = 0;              // [23:16]
  uint32_t smu_phy_id = 0;               // [27:24]
  uint32_t controllers = 0;              // [31:28]
  // MASTER_COMM_DATA_REG3
  uint32_t psr_level = 0;                // [15:0]
  uint32_t link_rate = 0;                // [19:16]
};
// The data register values; false when a field does not fit its bits.
[[nodiscard]] bool amd_dmcu_psr_config_words(const AmdDmcuPsrConfig& config, uint32_t* reg1, uint32_t* reg2, uint32_t* reg3);

class AmdDisplayDmcu {
 public:
  AmdDisplayDmcu(AmdDisplayRegisterMap& registers, driver::ITimeSource& time, const AmdDisplayIdentity& identity)
      : registers_(registers), time_(time), identity_(identity) {}

  // NotSupported when the part has no DMCU in use (8.3: DCE 11 to 12.1, DCN 1.0 and Navi 12); MissingRegister when its table lacks it.
  [[nodiscard]] AmdDisplayStatus check_supported() const;
  [[nodiscard]] AmdDisplayStatus state(AmdDmcuState* out);

  // 8.3 Init: state 1 gets MCP_INIT_DMCU (ABM gain step, `usb_c_uniphy_mask` = UNIPHY A..F used for USB-C DP in bits 0..5) and must
  // then read 2; state 2 is left as it is. Then the version block is read and fractional PWM is set as asked. Failed when the
  // firmware is not loaded (state 0) or does not reach state 2.
  [[nodiscard]] AmdDisplayStatus init(uint32_t usb_c_uniphy_mask, bool fractional_pwm, AmdDmcuVersions* versions = nullptr);
  bool running() const { return running_; }
  const AmdDmcuVersions& versions() const { return versions_; }

  // The command protocol: wait until the DMCU took the previous command, write the data registers (`data` up to three, from
  // MASTER_COMM_DATA_REG1), the command and its parameter bytes 1 and 2, and raise MASTER_COMM_INTERRUPT; with `wait`, wait until the
  // DMCU acknowledged it. Each wait polls every 100 us up to 800 times.
  [[nodiscard]] AmdDisplayStatus send(AmdDmcuCommand command, uint8_t byte1, uint8_t byte2, ArrayView<const uint32_t> data, bool wait);

  // IRAM (8.3): a write enables host access with address auto-increment, waits for the IRAM to be powered, writes the bytes from
  // `offset`, ends host access and sends MCP_INIT_IRAM. A read does the same with the read address, without the command.
  [[nodiscard]] AmdDisplayStatus write_iram(uint32_t offset, ConstByteView bytes);
  [[nodiscard]] AmdDisplayStatus read_iram(uint32_t offset, ByteView out);
  [[nodiscard]] AmdDisplayStatus read_versions(AmdDmcuVersions* out);
  // IRAM 0xF0 (0 = PSR inactive).
  [[nodiscard]] AmdDisplayStatus psr_state(uint8_t* out);

  // PSR (8.3): set, enable/exit (with `wait`, poll the PSR state until it is non-zero / zero: every 500 us up to 1000 times on DCN 1.0
  // and 2.0, every 10 us up to 100 times on DCE), the PSR wait loop.
  [[nodiscard]] AmdDisplayStatus psr_set(const AmdDmcuPsrConfig& config);
  [[nodiscard]] AmdDisplayStatus psr_enable(bool enable, bool wait);
  [[nodiscard]] AmdDisplayStatus psr_set_wait_loop(uint32_t wait_loop);

  // ABM (8.3, 12.10.3): level in byte 2; the pipe as controller id OTG + 1 in byte 1 with the 0xFFFF ramping boundary; ABM off at once
  // (controller id 255); the backlight ramp of 0x67 (the caller wrote BL1_PWM_USER_LEVEL first).
  [[nodiscard]] AmdDisplayStatus abm_set_level(uint8_t level);
  [[nodiscard]] AmdDisplayStatus abm_set_pipe(uint32_t otg_instance);
  [[nodiscard]] AmdDisplayStatus abm_disable_immediately();
  [[nodiscard]] AmdDisplayStatus backlight_set(uint32_t frame_ramp);

  [[nodiscard]] AmdDisplayStatus set_fractional_pwm(bool enable);
  [[nodiscard]] AmdDisplayStatus phy_sync_lock(bool lock);
  // CRC window: start (x, y) and end (x + width, y + height) as x << 16 | y, and the OTG and PHY mux as otg << 16 | phy.
  [[nodiscard]] AmdDisplayStatus crc_window_notify(uint32_t x, uint32_t y, uint32_t width, uint32_t height, uint32_t otg_output, uint32_t phy_output);
  [[nodiscard]] AmdDisplayStatus crc_stop_update(uint32_t otg_output, uint32_t phy_output);

 private:
  [[nodiscard]] AmdDisplayStatus wait_ready();
  [[nodiscard]] AmdDisplayStatus iram_access(bool on, bool write);
  [[nodiscard]] AmdDisplayStatus require_running() const;
  [[nodiscard]] bool dcn() const { return amd_display_is_dcn(identity_.version); }

  AmdDisplayRegisterMap& registers_;
  driver::ITimeSource& time_;
  AmdDisplayIdentity identity_;
  AmdDmcuVersions versions_;
  bool running_ = false;
};

}  // namespace hardware::amd_display
