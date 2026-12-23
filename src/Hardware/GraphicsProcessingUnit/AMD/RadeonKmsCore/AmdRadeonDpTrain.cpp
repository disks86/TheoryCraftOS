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

#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonDpTrain.hpp"

namespace hardware::amd_radeon {

DpTrainPath dp_train_path(const AmdRadeonChip& chip, uint8_t service_content_revision) {
  if (chip.dce4()) return DpTrainPath::DigEncoder;
  return service_content_revision <= dp_train::kMaxServiceRevision ? DpTrainPath::EncoderService : DpTrainPath::DigEncoder;
}

bool AmdRadeonDpSource::start_training() {
  if (path_ == DpTrainPath::DigEncoder) return tables_.dig_encoder_command(dp_train::kCmdTrainingStart);
  return tables_.encoder_service(DpServiceAction::TrainingStart, link_.rate, link_.lanes, 0);
}

bool AmdRadeonDpSource::set_pattern(uint8_t pattern) {
  if (path_ == DpTrainPath::DigEncoder) {
    switch (pattern) {
      case 1: return tables_.dig_encoder_command(dp_train::kCmdPattern1);
      case 2: return tables_.dig_encoder_command(dp_train::kCmdPattern2);
      case 3: return tables_.dig_encoder_command(dp_train::kCmdPattern3);
      default: return false;
    }
  }
  // DPEncoderService selects 0 for pattern 1 and 1 for pattern 2; it has no pattern 3 (pre-DCE4 chips never use it).
  if (pattern != 1 && pattern != 2) [[unlikely]] return false;
  return tables_.encoder_service(DpServiceAction::PatternSelect, link_.rate, link_.lanes, static_cast<uint8_t>(pattern - 1));
}

bool AmdRadeonDpSource::complete_training() {
  if (path_ == DpTrainPath::DigEncoder) return tables_.dig_encoder_command(dp_train::kCmdTrainingComplete);
  return tables_.encoder_service(DpServiceAction::TrainingComplete, link_.rate, link_.lanes, 0);
}

bool AmdRadeonDpSource::set_drive(uint8_t lane_set) { return tables_.transmitter_vsemph(0, lane_set); }

DpLinkTrainer::Outcome dp_train_link(const DpTrainRequest& request, IDpcdAux& aux, IAmdRadeonDpTables& tables, driver::ITimeSource& time) {
  if (request.chip == nullptr || request.link.lanes == 0) [[unlikely]] {
    DpLinkTrainer::Outcome refused;
    refused.result = DpLinkTrainer::Result::SinkSetup;
    return refused;
  }
  const AmdRadeonChip& chip = *request.chip;
  Dpcd::Capabilities sink = request.sink;
  sink.tps3 = dp_use_pattern3(chip, sink.tps3);
  AmdRadeonDpSource source(tables, time, dp_train_path(chip, request.service_content_revision), request.link);
  return DpLinkTrainer::train(aux, source, sink, request.link.bandwidth_code(), request.link.lanes, DpLinkConfig::kNoRateIndex,
                              request.panel_mode == DpPanelMode::InternalDp2);
}

bool dp_needs_retrain(IDpcdAux& aux, uint32_t lanes) {
  Dpcd::LinkStatus status;
  if (!Dpcd::read_link_status(aux, &status)) return true;
  return !status.channel_eq_ok(lanes);
}

}  // namespace hardware::amd_radeon
