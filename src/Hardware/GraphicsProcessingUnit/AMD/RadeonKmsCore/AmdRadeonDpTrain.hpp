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

// DisplayPort link training on R600 to Sea Islands (docs/Hardware/AMD/RadeonKmsCore.md 12.12, "Link training"): the source path of
// step 0 (DIG encoder actions on DCE4 and later and wherever DPEncoderService is newer than content revision 1, else
// DPEncoderService), pattern 3 only on DCE5 and later when the sink offers it, the alternate scrambler for the internal DP2 panel mode,
// and the retrain test of the hot-plug work. Steps 1 to 7 are the existing hardware::DpLinkTrainer (DpLinkTrain.hpp), whose order,
// waits and loop limits are those of 12.12; this file is the Radeon source behind its IDpSource.
//
// The ATOM table calls (the DIG encoder control with an action, DPEncoderService, the transmitter's SETUP_VSEMPH) are the family's
// display code (IAmdRadeonDpTables): this unit decides which call, with which action and value, in which order.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/DpLinkTrain.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonDp.hpp"

namespace hardware::amd_radeon {

namespace dp_train {
// ATOM_ENCODER_CMD_DP_LINK_TRAINING_* (AtomBios.Constants).
inline constexpr uint8_t kCmdTrainingStart = 0x08, kCmdPattern1 = 0x09, kCmdPattern2 = 0x0a, kCmdTrainingComplete = 0x0b,
                         kCmdPattern3 = 0x13;
inline constexpr uint8_t kMaxServiceRevision = 1;   // DPEncoderService content revisions that can program the pattern
}  // namespace dp_train

enum class DpTrainPath : uint8_t { DigEncoder, EncoderService };
// Step 0. `service_content_revision`: DPEncoderService's content revision in the BIOS (ignored on DCE4 and later).
DpTrainPath dp_train_path(const AmdRadeonChip& chip, uint8_t service_content_revision);
// Step 0: pattern 3 on DCE5 and later when the sink sets DPCD 0x002 bit 6.
inline bool dp_use_pattern3(const AmdRadeonChip& chip, bool sink_tps3) { return chip.dce5() && sink_tps3; }

// The DPEncoderService actions of training.
enum class DpServiceAction : uint8_t { TrainingStart, PatternSelect, TrainingComplete };

class IAmdRadeonDpTables {
 public:
  // The DIG encoder control of this connector's encoder with `command` as its action.
  [[nodiscard]] virtual bool dig_encoder_command(uint8_t command) = 0;
  // DPEncoderService: "training start" with `link_rate` (10 kbit/s per lane) and `lanes`, "pattern select" `pattern` (0 or 1),
  // "training complete".
  [[nodiscard]] virtual bool encoder_service(DpServiceAction action, uint32_t link_rate, uint32_t lanes, uint8_t pattern) = 0;
  // The transmitter's SETUP_VSEMPH with lane 0 and the lane-0 byte (it programs every lane).
  [[nodiscard]] virtual bool transmitter_vsemph(uint8_t lane, uint8_t lane_set) = 0;

 protected:
  IAmdRadeonDpTables() = default;
  ~IAmdRadeonDpTables() = default;
};

// The Radeon source for DpLinkTrainer.
class AmdRadeonDpSource final : public IDpSource {
 public:
  AmdRadeonDpSource(IAmdRadeonDpTables& tables, driver::ITimeSource& time, DpTrainPath path, const RadeonDpLink& link)
      : tables_(tables), time_(time), path_(path), link_(link) {}
  bool start_training() override;
  bool set_pattern(uint8_t pattern) override;
  bool complete_training() override;
  bool set_drive(uint8_t lane_set) override;
  void delay_us(uint32_t microseconds) override { time_.delay_us(microseconds); }

 private:
  IAmdRadeonDpTables& tables_;
  driver::ITimeSource& time_;
  DpTrainPath path_;
  RadeonDpLink link_;
};

struct DpTrainRequest {
  const AmdRadeonChip* chip = nullptr;
  Dpcd::Capabilities sink;          // read before training (Dpcd::read_capabilities)
  RadeonDpLink link;                // dp_link_config()
  DpPanelMode panel_mode = DpPanelMode::External;
  uint8_t service_content_revision = 0;
};

// Steps 0 to 7. A link without lanes is refused (SinkSetup, nothing done).
DpLinkTrainer::Outcome dp_train_link(const DpTrainRequest& request, IDpcdAux& aux, IAmdRadeonDpTables& tables, driver::ITimeSource& time);

// The hot-plug work's test: the link status read from the sink is no longer good (channel equalization lost on any active lane, or
// the read failed).
[[nodiscard]] bool dp_needs_retrain(IDpcdAux& aux, uint32_t lanes);

}  // namespace hardware::amd_radeon
