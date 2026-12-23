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

// The output engine under GSP-RM (DisplayEvo.md 3.3, 14.4; GspRm.md 12.4): what NvEvoOutputEngine does with registers, done through RM's
// display controls. The core channel stays the host's (the commit's OR, head and window methods are the same); RM runs the supervisor.
//
// - prepare(): the SOR RM assigns to the display (DFP_ASSIGN_SOR, the SORs of the other heads excluded, audio asked for when the monitor
//   has it); for DP the sink's capabilities over RM's AUX channel (NvEvoRmAux: DP_AUXCH_CTRL, a DEFER retried up to 3 times), then each
//   link configuration that carries the mode (nv_evo_dp_link_configs, fastest first) trained by RM (DP_CTRL: lane count, rate, enhanced
//   framing; with LTTPRs from the farthest repeater down to the sink, TRAIN_PHY_REPEATER; each training tried 3 times), and the stream
//   (DP_CONFIG_STREAM: the SST watermark and blanking symbols of nv_evo_dp_sst with RM's increased-watermark capability, TU size 64); for
//   TMDS to an HDMI sink SET_HDMI_ENABLE, then the AVI infoframe in the SOR's registers (still the host's under GSP-RM, NvEvoHdmi).
// - finish(): audio (SET_ELD_AUDIO_CAPS with the ELD, SET_AUDIO_ENABLE).
// - release(): audio off, HDMI off, the DP link down (DP_CTRL lane count 0).
// - service(): nothing: RM runs the supervisor and the device's commit only waits for the core notifier.
//
// DAC and PIOR outputs (none on NVDisplay) answer Unsupported, MST is not offered (no MST topology on this path), and the eDP panel
// power and backlight are RM's (RM backlight, NvEvoRmDisplay::rm_backlight()).
//
// Locking: the display device calls it under its mutex; RM calls may sleep.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/Dpcd.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoGsp.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoModeset.hpp"

namespace hardware::nv_evo {

// The DPCD of one display through RM's AUX channel (native AUX transfers of at most 16 bytes; a DEFER tried again up to 3 times).
class NvEvoRmAux final : public IDpcdAux {
 public:
  NvEvoRmAux(INvEvoRmDisplay& rm, uint32_t display) : rm_(rm), display_(display) {}
  bool dpcd_read(uint32_t address, ByteView out) override;
  bool dpcd_write(uint32_t address, ConstByteView data) override;

 private:
  // One transfer of `data.size()` (1 to 16) bytes; true when RM acknowledged all of them.
  bool transfer(uint32_t cmd, uint32_t address, ByteView data);

  INvEvoRmDisplay& rm_;
  uint32_t display_;
};

struct NvEvoRmOutputParts {
  driver::IRegisterSpace* bar0 = nullptr;   // the AVI infoframe registers (12.8: the host's under GSP-RM)
  driver::ITimeSource* time = nullptr;
};

class NvEvoRmOutputEngine final : public INvEvoOutputEngine {
 public:
  // `displays`: the brought-up RM display (its display list is the device's output list: config.dcb_index is the display's index).
  NvEvoRmOutputEngine(INvEvoRmDisplay& rm, const NvEvoRmDisplay& displays, const NvEvoChip& chip, const NvEvoRmOutputParts& parts)
      : rm_(rm), displays_(displays), chip_(chip), parts_(parts) {}

  uint32_t head_mask() const override { return displays_.head_mask(); }
  [[nodiscard]] NvEvoStatus prepare(const NvEvoOutputConfig& config, NvEvoOutputRoute& route) override;
  [[nodiscard]] NvEvoStatus finish(const NvEvoOutputConfig& config, NvEvoOutputRoute& route) override;
  [[nodiscard]] NvEvoStatus release(const NvEvoOutputConfig& config, NvEvoOutputRoute& route) override;
  void service() override {}

 private:
  // The display ID of output `index`, or 0.
  uint32_t display_id(uint32_t index) const;
  // DP: the sink's capabilities, training, the stream.
  [[nodiscard]] NvEvoStatus attach_dp(const NvEvoOutputConfig& config, uint32_t display, NvEvoOutputRoute& route);
  // One link configuration, every hop from the farthest LTTPR down to the sink, each training tried 3 times. TrainingFailed when a hop
  // did not train.
  [[nodiscard]] NvEvoStatus train(uint32_t display, uint32_t lttprs, uint32_t bw, uint32_t lanes, bool enhanced_framing);

  INvEvoRmDisplay& rm_;
  const NvEvoRmDisplay& displays_;
  NvEvoChip chip_;
  NvEvoRmOutputParts parts_;
};

}  // namespace hardware::nv_evo
