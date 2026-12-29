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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA2xx/AdrenoA2xxSnapshot.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA2xx/AdrenoA2xxRegisters.hpp"

namespace hardware::adreno_a2xx {

namespace {
// MH_DEBUG_CTRL / MH_DEBUG_DATA (5): not in the Registers companion's database.
constexpr uint32_t kMhDebugCtrlRegister = 0x0a4e, kMhDebugDataRegister = 0x0a4f;

ArrayView<const reg::Range> dump_ranges(Model model) {
  switch (model) {
    case Model::A220: return ArrayView<const reg::Range>(reg::kDumpA220, sizeof(reg::kDumpA220) / sizeof(reg::kDumpA220[0]));
    case Model::A225: return ArrayView<const reg::Range>(reg::kDumpA225, sizeof(reg::kDumpA225) / sizeof(reg::kDumpA225[0]));
    default: return ArrayView<const reg::Range>(reg::kDumpA200, sizeof(reg::kDumpA200) / sizeof(reg::kDumpA200[0]));   // A200, A201, A203, A205
  }
}
}  // namespace

const char* snapshot_section_name(SnapshotSection section) {
  static constexpr const char* kNames[kSnapshotSections] = {
      "registers", "CP_STATE_DEBUG", "ME status", "SX debug", "PA_SU debug", "CP debug", "MH debug",
      "RB debug", "RB debug bank 2", "PC debug", "GRAS debug", "MIU debug", "instruction store",
      "SQ debug", "SQ debug bank 2",
  };
  const uint32_t index = static_cast<uint32_t>(section);
  return index < kSnapshotSections ? kNames[index] : "?";
}

void AdrenoA2xxSnapshot::clear() {
  values_.clear();
  parts_.clear();
  complete_ = true;
  taken_ = false;
}

ArrayView<const SnapshotValue> AdrenoA2xxSnapshot::section(SnapshotSection which) const {
  for (const SnapshotPart& part : parts_.view())
    if (part.section == which) return values_.view().subview(part.first, part.count);
  return ArrayView<const SnapshotValue>();
}

bool AdrenoA2xxSnapshot::register_value(uint32_t offset, uint32_t* value) const {
  for (const SnapshotValue& v : section(SnapshotSection::Registers)) {
    if (v.index == offset) {
      *value = v.value;
      return true;
    }
  }
  return false;
}

bool AdrenoA2xxSnapshot::copy_from(const AdrenoA2xxSnapshot& other) {
  clear();
  if (!values_.append(other.values_.view()) || !parts_.append(other.parts_.view())) [[unlikely]] {
    clear();
    return false;
  }
  complete_ = other.complete_;
  taken_ = other.taken_;
  return true;
}

void AdrenoA2xxSnapshot::begin(SnapshotSection section) { open_ = SnapshotPart{section, static_cast<uint32_t>(values_.count()), 0}; }

void AdrenoA2xxSnapshot::add(uint32_t index, uint32_t value) {
  if (!values_.push_back(SnapshotValue{index, value})) [[unlikely]] {
    complete_ = false;
    return;
  }
  ++open_.count;
}

void AdrenoA2xxSnapshot::end() {
  if (open_.count == 0) return;
  if (!parts_.push_back(open_)) [[unlikely]] {
    // The values stay but cannot be found by section: drop them.
    (void)values_.resize(open_.first);
    complete_ = false;
  }
}

bool AdrenoA2xxSnapshot::readable(driver::IRegisterSpace& registers, uint32_t dword) const {
  return reg::byte(dword) + 4 <= registers.length();
}

bool AdrenoA2xxSnapshot::capture(driver::IRegisterSpace& registers, const ChipInfo& chip, bool hung) {
  clear();
  taken_ = true;
  auto r = [&](uint32_t dword) { return registers.read32(reg::byte(dword)); };
  auto w = [&](uint32_t dword, uint32_t value) { registers.write32(reg::byte(dword), value); };
  // An index/data pair: write each index to `index_reg`, read `data_reg`.
  auto indexed = [&](SnapshotSection section, uint32_t index_reg, uint32_t data_reg, uint32_t first, uint32_t count) {
    if (!readable(registers, index_reg) || !readable(registers, data_reg)) [[unlikely]] {
      complete_ = false;
      return;
    }
    begin(section);
    for (uint32_t i = 0; i < count; ++i) {
      w(index_reg, first + i);
      add(first + i, r(data_reg));
    }
    end();
  };
  // An RBBM debug-bus selector: write it to RBBM_DEBUG_CNTL, read RBBM_DEBUG_OUT; CNTL back to 0 afterwards.
  auto debug_bus = [&](SnapshotSection section, uint32_t selector, uint32_t count, bool add_index) {
    begin(section);
    for (uint32_t i = 0; i < count; ++i) {
      const uint32_t value = add_index ? (selector | i) : selector;
      w(reg::kRbbmDebugCntl, value);
      add(value, r(reg::kRbbmDebugOut));
    }
    w(reg::kRbbmDebugCntl, 0);
    end();
  };

  // 1. The register ranges.
  begin(SnapshotSection::Registers);
  for (const reg::Range& range : dump_ranges(chip.model)) {
    for (uint32_t dword = range.first; dword <= range.last; ++dword) {
      if (!readable(registers, dword)) [[unlikely]] {
        complete_ = false;
        continue;
      }
      add(dword, r(dword));
    }
  }
  end();
  // 2-3.
  indexed(SnapshotSection::CpStateDebug, reg::kCpStateDebugIndex, reg::kCpStateDebugData, 0, kCpStateDebugCount);
  indexed(SnapshotSection::MeStatus, reg::kCpMeCntl, reg::kCpMeStatus, kMeStatusFirst, kMeStatusCount);
  // 4. The debug bus with the clocks forced on.
  const uint32_t pm_override2 = r(reg::kRbbmPmOverride2);
  w(reg::kRbbmPmOverride2, kDebugBusPmOverride2);
  debug_bus(SnapshotSection::SxDebug, kSxDebugSelector, kSxDebugCount, true);
  if (chip.a20x) indexed(SnapshotSection::PaSuDebug, reg::kPaSuDebugCntl, reg::kPaSuDebugData, 0, kPaSuDebugCount);
  debug_bus(SnapshotSection::CpDebug, kCpDebugSelector, kCpDebugCount, false);
  indexed(SnapshotSection::MhDebug, kMhDebugCtrlRegister, kMhDebugDataRegister, 0, kMhDebugCount);
  if (chip.a22x()) {
    indexed(SnapshotSection::RbDebug, reg::kRbDebugCntl, reg::kRbDebugData, 0, kRbDebugCount);
    indexed(SnapshotSection::RbDebugBank2, reg::kRbDebugCntl, reg::kRbDebugData + kRbDebugBank2Offset, 0, kRbDebugCount);
    indexed(SnapshotSection::PcDebug, reg::kPcDebugCntl, reg::kPcDebugData, 0, kPcDebugCount);
    indexed(SnapshotSection::GrasDebug, reg::kGrasDebugCntl, reg::kGrasDebugData, 0, kGrasDebugCount);
    debug_bus(SnapshotSection::MiuDebug, kMiuDebugSelector, kMiuDebugCount, true);
  }
  // 5. The SQ debug registers, then on A22x their second copy.
  auto plain = [&](uint32_t dword) {
    if (!readable(registers, dword)) [[unlikely]] {
      complete_ = false;
      return;
    }
    add(dword, r(dword));
  };
  begin(SnapshotSection::SqDebug);
  plain(kSqDebugMisc);
  for (uint32_t dword = kSqDebugFirst; dword <= kSqDebugLast; ++dword) plain(dword);
  plain(kSqDebugMisc0);
  plain(kSqDebugMisc1);
  end();
  if (chip.a22x()) {
    begin(SnapshotSection::SqDebugBank2);
    plain(kSqDebugMisc + kSqDebugBank2Offset);
    for (uint32_t dword = kSqDebugFirst; dword <= kSqDebugLast; ++dword) plain(dword + kSqDebugBank2Offset);
    end();
  }
  // 6. The instruction store, only on a hung GPU (reading it while the GPU runs can hang it).
  if (hung) {
    const uint32_t dwords = chip.istore_instructions * 3;
    begin(SnapshotSection::InstructionStore);
    for (uint32_t i = 0; i < dwords; ++i) {
      if (!readable(registers, kInstructionStoreWindow + i)) [[unlikely]] {
        complete_ = false;
        break;
      }
      add(i, r(kInstructionStoreWindow + i));
    }
    end();
  }
  w(reg::kRbbmPmOverride2, pm_override2);
  return !values_.empty();
}

}  // namespace hardware::adreno_a2xx
