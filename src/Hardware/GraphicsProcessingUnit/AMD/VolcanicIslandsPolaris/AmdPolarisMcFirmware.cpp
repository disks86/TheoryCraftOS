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
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisMcFirmware.hpp"

namespace hardware::amd_polaris {
namespace {

// Steps "IO debug pairs" and "program" of both forms.
void write_io_debug(AmdPolarisAccess& access, const McV1& image) {
  for (uint32_t i = 0; i < image.io_debug_pairs; ++i) {
    uint32_t index = 0, data = 0;
    if (!image.pair(i, &index, &data)) [[unlikely]] break;
    access.indirect_write(IndirectSpace::McIoDebug, index, data);
  }
}

void write_program(AmdPolarisAccess& access, const McV1& image) {
  access.write(reg::kMcSeqSupCntl, kMcSeqSupCntlReset);
  access.write(reg::kMcSeqSupCntl, kMcSeqSupCntlWritable);
  const uint64_t words = word_count(image.payload);
  for (uint64_t i = 0; i < words; ++i) access.write(reg::kMcSeqSupPgm, word_at(image.payload, i));
}

void start_sequencer(AmdPolarisAccess& access) {
  access.write(reg::kMcSeqSupCntl, kMcSeqSupCntlReset);
  access.write(reg::kMcSeqSupCntl, kMcSeqSupCntlRelease);
  access.write(reg::kMcSeqSupCntl, kMcSeqSupCntlRun);
}

}  // namespace

McFirmwareForm mc_firmware_form(Chip chip) {
  switch (chip) {
    case Chip::Topaz: case Chip::Tonga: return McFirmwareForm::Tonga;
    case Chip::Polaris10: case Chip::Polaris11: case Chip::Polaris12: return McFirmwareForm::Polaris;
    default: return McFirmwareForm::None;
  }
}

const char* mc_firmware_result_name(McFirmwareResult result) {
  switch (result) {
    case McFirmwareResult::Loaded: return "loaded";
    case McFirmwareResult::AlreadyRunning: return "already running";
    case McFirmwareResult::SkippedSriov: return "skipped (SR-IOV)";
    case McFirmwareResult::NotNeeded: return "not needed";
    case McFirmwareResult::BadImage: return "bad image";
    case McFirmwareResult::TrainingTimeout: return "training timed out";
  }
  return "?";
}

McFirmwareResult load_mc_firmware(AmdPolarisAccess& access, const McV1& image, bool sriov_capable_bios) {
  const McFirmwareForm form = mc_firmware_form(access.info().chip);
  if (form == McFirmwareForm::None) return McFirmwareResult::NotNeeded;
  if (sriov_capable_bios) return McFirmwareResult::SkippedSriov;
  if (word_count(image.payload) == 0 || image.io_debug.size() != uint64_t{image.io_debug_pairs} * 8) [[unlikely]] {
    return McFirmwareResult::BadImage;
  }
  if (form == McFirmwareForm::Tonga) {
    // 1: the BIOS already started the sequencer.
    if (access.read(reg::kMcSeqSupCntl) & reg::kMcSeqSupCntl_Run.mask()) return McFirmwareResult::AlreadyRunning;
    // 2 to 5.
    access.write(reg::kMcSeqSupCntl, kMcSeqSupCntlReset);
    access.write(reg::kMcSeqSupCntl, kMcSeqSupCntlWritable);
    write_io_debug(access, image);
    const uint64_t words = word_count(image.payload);
    for (uint64_t i = 0; i < words; ++i) access.write(reg::kMcSeqSupPgm, word_at(image.payload, i));
    start_sequencer(access);
    // 6: both channels' training, each with its own timeout.
    const uint32_t d0 = reg::kMcSeqTrainWakeupCntl_TrainDoneD0.mask(), d1 = reg::kMcSeqTrainWakeupCntl_TrainDoneD1.mask();
    const bool done0 = access.wait(reg::kMcSeqTrainWakeupCntl, d0, d0);
    const bool done1 = access.wait(reg::kMcSeqTrainWakeupCntl, d1, d1);
    return done0 && done1 ? McFirmwareResult::Loaded : McFirmwareResult::TrainingTimeout;
  }
  // Polaris: 1 to 4, always.
  access.update(reg::kMcSeqMisc0, kMcSeqMisc0Reload, 0);
  write_io_debug(access, image);
  write_program(access, image);
  start_sequencer(access);
  return access.wait(reg::kMcSeqMisc0, kMcSeqMisc0TrainDone, kMcSeqMisc0TrainDone) ? McFirmwareResult::Loaded
                                                                                    : McFirmwareResult::TrainingTimeout;
}

}  // namespace hardware::amd_polaris
