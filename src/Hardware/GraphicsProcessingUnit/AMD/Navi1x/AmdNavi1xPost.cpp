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

#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xPost.hpp"
#include "Utility/UniquePointer.hpp"

namespace hardware::amd_navi1x {
namespace {

constexpr uint32_t kAllOnes = 0xFFFFFFFFu;
constexpr uint32_t kCommandDword = 0x04;

// True for an access of 1, 2 or 4 bytes that stays inside one dword of the configuration space.
constexpr bool config_access_valid(uint32_t offset, uint8_t bytes) {
  const bool width = bytes == 1 || bytes == 2 || bytes == 4;
  return width && offset < kPciConfigBytes && (offset & 3u) + bytes <= 4;
}

constexpr uint32_t width_mask(uint8_t bytes) { return bytes == 4 ? kAllOnes : (1u << (8 * bytes)) - 1; }

}  // namespace

const char* post_step_name(PostStep step) {
  switch (step) {
    case PostStep::kNone: return "ok";
    case PostStep::kScratch: return "no scratch registers in the video BIOS";
    case PostStep::kOutOfMemory: return "out of memory";
    case PostStep::kInterpreter: return "interpreter";
    case PostStep::kAsicInit: return "ASIC_Init";
  }
  return "unknown";
}

bool AmdNavi1xAtomHost::read_config(uint32_t offset, uint8_t bytes, uint32_t* value) {
  *value = 0;
  if (pci_ == nullptr || !config_access_valid(offset, bytes)) [[unlikely]] return false;
  const uint32_t word = pci_->read32(function_, static_cast<uint16_t>(offset & ~3u));
  *value = (word >> ((offset & 3u) * 8)) & width_mask(bytes);
  return true;
}

bool AmdNavi1xAtomHost::write_config(uint32_t offset, uint8_t bytes, uint32_t value) {
  if (pci_ == nullptr || !config_access_valid(offset, bytes)) [[unlikely]] return false;
  const uint16_t at = static_cast<uint16_t>(offset & ~3u);
  uint32_t word = value;
  if (bytes != 4) {
    const uint32_t shift = (offset & 3u) * 8;
    word = pci_->read32(function_, at);
    // The upper half of the command dword is the status register: its error bits clear on a 1, so they are written as 0.
    if (at == kCommandDword && shift < 16) word &= 0xFFFFu;
    const uint32_t mask = width_mask(bytes) << shift;
    word = (word & ~mask) | ((value << shift) & mask);
  }
  pci_->write32(function_, at, word);
  return true;
}

PostReport post_card(const amd_atom::AmdAtomImage& image, amd_atom::IAmdAtomHost& host, driver::ITimeSource& time, allocators::IAllocator& allocator,
                     bool after_reset) {
  PostReport report;
  amd_atom::AtomScratchPlan scratch;
  report.error = amd_atom::plan_scratch(image, amd_atom::kAmdgpuLegacyScratchBase, false, &scratch);
  if (report.error != amd_atom::AtomError::None) [[unlikely]] {
    report.step = PostStep::kScratch;
    return report;
  }
  report.scratch_base = scratch.scratch_base;
  // 7.4 rule 5 (the driver has just reset the chip), else rule 6.
  report.needed = after_reset || amd_atom::needs_post_scratch(host, scratch.scratch_base);
  if (!report.needed) return report;

  UniquePointer<amd_atom::AmdAtomInterpreter> interpreter =
      UniquePointer<amd_atom::AmdAtomInterpreter>::make(allocator, image, host, time, allocator);
  if (!interpreter) [[unlikely]] {
    report.step = PostStep::kOutOfMemory;
    report.error = amd_atom::AtomError::OutOfMemory;
    return report;
  }
  amd_atom::AmdAtomInterpreter::Config config;
  config.scratch_bytes = scratch.scratch_bytes;
  report.error = interpreter->initialize(config);
  if (report.error != amd_atom::AtomError::None) [[unlikely]] {
    report.step = report.error == amd_atom::AtomError::OutOfMemory ? PostStep::kOutOfMemory : PostStep::kInterpreter;
    return report;
  }
  if (after_reset) {
    amd_atom::AtomPostPlan plan;
    plan.form = amd_atom::AtomPostForm::Legacy;   // 7.6: GC 10.1
    plan.test = amd_atom::AtomPostTest::Scratch7;
    plan.scratch_base = scratch.scratch_base;
    const amd_atom::AtomPostResult result = amd_atom::post_after_reset(*interpreter, image, host, plan);
    report.error = result.error;
    report.run = result.run;
  } else {
    report.error = amd_atom::asic_init_legacy(*interpreter, image, false, &report.run);
  }
  if (report.error != amd_atom::AtomError::None) [[unlikely]] {
    report.step = PostStep::kAsicInit;
    return report;
  }
  report.posted = true;
  return report;
}

}  // namespace hardware::amd_navi1x
