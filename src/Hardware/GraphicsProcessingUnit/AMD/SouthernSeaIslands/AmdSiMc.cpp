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

#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiMc.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiGolden.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiRegisters.hpp"

namespace hardware::amd_si {
namespace {

namespace g6 = reg::gfx6;
constexpr uint32_t kRun = 1u << 0;
constexpr uint32_t kTrainDoneD0 = 1u << 30;
constexpr uint32_t kTrainDoneD1 = 1u << 31;

}  // namespace

const char* mc_load_status_name(McLoadStatus status) {
  switch (status) {
    case McLoadStatus::Loaded: return "loaded";
    case McLoadStatus::AlreadyRunning: return "already running";
    case McLoadStatus::NotPresent: return "no MC firmware";
    case McLoadStatus::Dead: return "not answering";
  }
  return "unknown";
}

bool mc_running(AmdSiRegisterAccess& access) { return (access.read(g6::kMcSeqSupCntl) & kRun) != 0; }

bool mc_bonaire_quirk(Chip chip, uint16_t device, uint32_t mc_seq_misc0) {
  return chip == Chip::Bonaire && device == 0x6649 && (mc_seq_misc0 & 0xFF00) == 0x5600;
}

McLoadResult load_mc_microcode(AmdSiRegisterAccess& access, Chip chip, uint16_t device, uint32_t mc_seq_misc0, const AmdSiFirmwareImage& image) {
  McLoadResult result;
  if (chip_info(chip).apu || !image.present() || image.kind() != FirmwareKind::Mc) [[unlikely]] return result;
  const uint32_t control = access.read(g6::kMcSeqSupCntl);
  if (control == 0xFFFFFFFFu) [[unlikely]] {
    result.status = McLoadStatus::Dead;
    return result;
  }
  if ((control & kRun) != 0) {
    result.status = McLoadStatus::AlreadyRunning;
    return result;
  }
  // 1. Reset the engine, then enable writing.
  access.write(g6::kMcSeqSupCntl, 0x00000008);
  access.write(g6::kMcSeqSupCntl, 0x00000010);
  // 2. The I/O table: the file's own (new format) or the driver's (legacy files carry none).
  if (image.mc_io_pairs() != 0) {
    for (uint32_t i = 0; i < image.mc_io_pairs(); ++i) {
      uint32_t index = 0, data = 0;
      image.mc_io_pair(i, &index, &data);
      access.write(g6::kMcSeqIoDebugIndex, index);
      access.write(g6::kMcSeqIoDebugData, data);
      ++result.io_pairs;
    }
  } else {
    for (const McIoEntry& entry : mc_io_table(chip)) {
      access.write(g6::kMcSeqIoDebugIndex, entry.index);
      access.write(g6::kMcSeqIoDebugData, entry.data);
      ++result.io_pairs;
    }
  }
  // 3. The Bonaire 0x6649 quirk.
  if (mc_bonaire_quirk(chip, device, mc_seq_misc0)) {
    access.write(g6::kMcSeqIoDebugIndex, 5);
    access.write(g6::kMcSeqIoDebugData, 0x00000023);
    access.write(g6::kMcSeqIoDebugIndex, 9);
    access.write(g6::kMcSeqIoDebugData, 0x000001F0);
    result.io_pairs += 2;
  }
  // 4. The microcode.
  const uint32_t words = image.word_count();
  for (uint32_t i = 0; i < words; ++i) access.write(g6::kMcSeqSupPgm, image.word(i));
  result.words = words;
  // 5. Reset, clear the halt, run.
  access.write(g6::kMcSeqSupCntl, 0x00000008);
  access.write(g6::kMcSeqSupCntl, 0x00000004);
  access.write(g6::kMcSeqSupCntl, 0x00000001);
  // 6. Training of both channels; the drivers continue when it does not complete.
  result.trained_d0 = access.wait(g6::kMcSeqTrainWakeupCntl, kTrainDoneD0, kTrainDoneD0);
  result.trained_d1 = access.wait(g6::kMcSeqTrainWakeupCntl, kTrainDoneD1, kTrainDoneD1);
  result.status = McLoadStatus::Loaded;
  return result;
}

}  // namespace hardware::amd_si
