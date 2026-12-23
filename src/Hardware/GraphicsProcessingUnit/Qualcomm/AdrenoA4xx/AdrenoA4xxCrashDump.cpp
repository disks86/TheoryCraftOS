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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA4xx/AdrenoA4xxCrashDump.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA4xx/AdrenoA4xxRegisters.hpp"

namespace hardware::adreno_a4xx {

namespace {

template <typename T, uint64_t N>
constexpr ArrayView<const T> table(const T (&array)[N]) {
  return ArrayView<const T>(array, N);
}

uint64_t registers_in(ArrayView<const dump::DumpRange> ranges) {
  uint64_t n = 0;
  for (const dump::DumpRange& range : ranges) n += uint64_t{range.last} - range.first + 1;
  return n;
}

// The sections and dwords a capture of this part takes at most, so that the two lists are allocated once.
void planned_size(const ChipInfo& chip, bool shader_memory, uint64_t* sections, uint64_t* dwords) {
  const ArrayView<const dump::DumpRange> part = chip.dump_a405_ranges ? table(dump::kRangesA405) : table(dump::kRangesA4x0);
  uint64_t s = 1 + part.size() + table(dump::kRangesSpTpl1).size() + (chip.peak_power_detection ? table(dump::kRangesPpd).size() : 0);
  uint64_t d = 8 + registers_in(part) + registers_in(table(dump::kRangesSpTpl1)) + (chip.peak_power_detection ? registers_in(table(dump::kRangesPpd)) : 0);
  s += 2 + kDumpVpcBanks + 3;
  d += chip.cp_state_debug_entries + kDumpMeStatusEntries + kDumpVpcBanks * kDumpVpcEntries + kDumpMeqEntries + kDumpRoqEntries + kDumpMerciuEntries * 2;
  s += dump::kDebugBusBlockCount;
  d += uint64_t{dump::kDebugBusBlockCount} * kDebugBusEntries * 2 + kVbifTestBusDwords;
  if (shader_memory) {
    s += chip.sp_count;
    d += uint64_t{chip.sp_count} * kShaderBankDwords;
  }
  *sections = s;
  *dwords = d;
}

uint32_t read(driver::IRegisterSpace& registers, uint32_t dword) { return registers.read32(reg::byte(dword)); }
void write(driver::IRegisterSpace& registers, uint32_t dword, uint32_t value) { registers.write32(reg::byte(dword), value); }

}  // namespace

const char* dump_kind_name(DumpKind kind) {
  static constexpr const char* kNames[] = {"scratch", "registers", "CP state debug", "CP ME status", "VPC memory", "CP MEQ",
                                           "CP ROQ",  "CP MERCIU", "debug bus",      "VBIF test bus", "shader memory"};
  const uint8_t index = static_cast<uint8_t>(kind);
  return index < sizeof(kNames) / sizeof(kNames[0]) ? kNames[index] : "unknown";
}

ArrayView<uint32_t> CrashDump::add(DumpKind kind, uint32_t id, uint32_t count) {
  const uint64_t offset = data_.count();
  if (count > UINT32_MAX - offset) [[unlikely]] return ArrayView<uint32_t>();
  if (!data_.resize(offset + count)) [[unlikely]] return ArrayView<uint32_t>();
  DumpSection section;
  section.kind = kind;
  section.id = id;
  section.offset = static_cast<uint32_t>(offset);
  section.count = count;
  if (!sections_.push_back(section)) [[unlikely]] {
    (void)data_.resize(offset);
    return ArrayView<uint32_t>();
  }
  return data_.view().subview(offset, count);
}

bool CrashDump::read_ranges(driver::IRegisterSpace& registers, ArrayView<const dump::DumpRange> ranges) {
  const uint64_t window = registers.length();
  for (const dump::DumpRange& range : ranges) {
    // (a range the window does not reach is not read: the access would stop the OS)
    if (window < 4 || reg::byte(range.last) > window - 4) {
      ++skipped_ranges_;
      continue;
    }
    const uint32_t count = uint32_t{range.last} - range.first + 1;
    const ArrayView<uint32_t> out = add(DumpKind::Registers, range.first, count);
    if (out.empty()) [[unlikely]] return false;
    for (uint32_t i = 0; i < count; ++i) out[i] = read(registers, range.first + i);
  }
  return true;
}

bool CrashDump::read_indexed(driver::IRegisterSpace& registers, DumpKind kind, uint32_t index_register, uint32_t data_register, uint32_t first,
                             uint32_t count) {
  const ArrayView<uint32_t> out = add(kind, first, count);
  if (out.empty()) [[unlikely]] return false;
  for (uint32_t i = 0; i < count; ++i) {
    write(registers, index_register, first + i);
    out[i] = read(registers, data_register);
  }
  return true;
}

bool CrashDump::read_vbif_test_bus(driver::IRegisterSpace& registers) {
  const ArrayView<uint32_t> out = add(DumpKind::VbifTestBus, 0x03, kVbifTestBusDwords);
  if (out.empty()) [[unlikely]] return false;
  const uint32_t clocks = read(registers, reg::kVbifClkon);
  write(registers, reg::kVbifClkon, clocks | reg::kVbifClkon_ForceOnTestbus.mask());
  write(registers, reg::kVbifTestBus1Ctrl0, 0);
  write(registers, reg::kVbifTestBusOutCtrl, 1);
  uint32_t at = 0;
  // The two AXI arbiters (bits 16, 17 of TEST_BUS2_CTRL0), 16 values each.
  for (uint32_t arbiter = 0; arbiter < kVbifArbiters; ++arbiter) {
    write(registers, reg::kVbifTestBus2Ctrl0, 1u << (16 + arbiter));
    for (uint32_t j = 0; j < kVbifArbiterDwords; ++j) {
      write(registers, reg::kVbifTestBus2Ctrl1, j);
      out[at++] = read(registers, reg::kVbifTestBusOut);
    }
  }
  // The five XIN clients on the AXI side (TEST_BUS2), 4 values each, then on the core-clock side (TEST_BUS1), 5 values each.
  for (uint32_t client = 0; client < kVbifTestXinClients; ++client) {
    write(registers, reg::kVbifTestBus2Ctrl0, 1u << client);
    for (uint32_t j = 0; j < kVbifXinAxiDwords; ++j) {
      write(registers, reg::kVbifTestBus2Ctrl1, j);
      out[at++] = read(registers, reg::kVbifTestBusOut);
    }
  }
  for (uint32_t client = 0; client < kVbifTestXinClients; ++client) {
    write(registers, reg::kVbifTestBus1Ctrl0, 1u << client);
    for (uint32_t j = 0; j < kVbifXinCoreDwords; ++j) {
      write(registers, reg::kVbifTestBus1Ctrl1, j);
      out[at++] = read(registers, reg::kVbifTestBusOut);
    }
  }
  write(registers, reg::kVbifClkon, clocks);
  return true;
}

bool CrashDump::read_debug_bus(driver::IRegisterSpace& registers, const ChipInfo& chip) {
  // The debug bus does not work with clock gating on (15, 16).
  if (chip.dump_sp_gating_off) {
    for (uint32_t i = 0; i < 4; ++i) write(registers, reg::kRbbmClockCtlSp(i), 0);
    for (uint32_t i = 0; i < 4; ++i) write(registers, reg::kRbbmClockCtl2Sp(i), 0);
  }
  write(registers, reg::kRbbmClockCtl, 0);
  write(registers, reg::kRbbmClockCtl2, 0);
  write(registers, reg::kRbbmCfgDebbusCtlm, kDebugBusEnable);
  for (const dump::DebugBusBlock& block : table(dump::kDebugBusBlocks)) {
    // A405 has the instance-0 SP, TPL1, RB and MARB blocks only, and no CCU.
    if (block.ccu && !chip.has_ccu) continue;
    if (block.instance > 0 && static_cast<uint32_t>(block.instance) >= chip.sp_count) continue;
    if (block.vbif) {
      if (!read_vbif_test_bus(registers)) [[unlikely]] return false;
      continue;
    }
    const ArrayView<uint32_t> out = add(DumpKind::DebugBus, block.id, kDebugBusEntries * 2);
    if (out.empty()) [[unlikely]] return false;
    for (uint32_t entry = 0; entry < kDebugBusEntries; ++entry) {
      // The same select (block in PING_BLK_SEL, entry in PING_INDEX) to all four select registers.
      const uint32_t select = (uint32_t{block.id} << 8) | entry;
      write(registers, reg::kRbbmCfgDebbusSelA, select);
      write(registers, reg::kRbbmCfgDebbusSelB, select);
      write(registers, reg::kRbbmCfgDebbusSelC, select);
      write(registers, reg::kRbbmCfgDebbusSelD, select);
      write(registers, reg::kRbbmCfgDebbusIdx, kDebugBusIndexFirst);
      out[entry * 2] = read(registers, reg::kRbbmCfgDebbusTraceBuf4);
      write(registers, reg::kRbbmCfgDebbusIdx, kDebugBusIndexSecond);
      out[entry * 2 + 1] = read(registers, reg::kRbbmCfgDebbusTraceBuf4);
    }
  }
  return true;
}

bool CrashDump::capture(driver::IRegisterSpace& registers, const ChipInfo& chip, driver::IRegisterSpace* shader_memory) {
  sections_.clear();
  data_.clear();
  skipped_ranges_ = 0;
  complete_ = false;
  const bool with_shader = shader_memory && shader_memory->length() >= kShaderMemoryBytes;
  uint64_t planned_sections = 0, planned_dwords = 0;
  planned_size(chip, with_shader, &planned_sections, &planned_dwords);
  if (!sections_.reserve(planned_sections) || !data_.reserve(planned_dwords)) [[unlikely]] return false;
  // 1.
  ArrayView<uint32_t> scratch = add(DumpKind::Scratch, 0, 8);
  if (scratch.empty()) [[unlikely]] return false;
  for (uint32_t i = 0; i < 8; ++i) scratch[i] = read(registers, reg::kCpScratch(i));
  // 2.
  if (!read_ranges(registers, chip.dump_a405_ranges ? table(dump::kRangesA405) : table(dump::kRangesA4x0))) [[unlikely]] return false;
  if (chip.peak_power_detection && !read_ranges(registers, table(dump::kRangesPpd))) [[unlikely]] return false;
  if (!chip.dump_sp_after_reset && !read_ranges(registers, table(dump::kRangesSpTpl1))) [[unlikely]] return false;
  // 3.
  if (!read_indexed(registers, DumpKind::CpStateDebug, reg::kCpStateDebugIndex, reg::kCpStateDebugData, 0, chip.cp_state_debug_entries)) [[unlikely]]
    return false;
  if (!read_indexed(registers, DumpKind::CpMeStatus, reg::kCpMeCntl, reg::kCpMeStatus, kDumpMeStatusFirst, kDumpMeStatusEntries)) [[unlikely]]
    return false;
  // 4.
  for (uint32_t bank = 0; bank < kDumpVpcBanks; ++bank) {
    const ArrayView<uint32_t> out = add(DumpKind::VpcMemory, bank, kDumpVpcEntries);
    if (out.empty()) [[unlikely]] return false;
    for (uint32_t address = 0; address < kDumpVpcEntries; ++address) {
      write(registers, reg::kVpcDebugRamSel, bank | (address << 4));
      out[address] = read(registers, reg::kVpcDebugRamRead);
    }
  }
  const struct {
    DumpKind kind;
    uint32_t address, data, entries;
  } queues[] = {{DumpKind::CpMeq, reg::kCpMeqAddr, reg::kCpMeqData, kDumpMeqEntries}, {DumpKind::CpRoq, reg::kCpRoqAddr, reg::kCpRoqData, kDumpRoqEntries}};
  for (const auto& queue : queues) {
    const ArrayView<uint32_t> out = add(queue.kind, 0, queue.entries);
    if (out.empty()) [[unlikely]] return false;
    write(registers, queue.address, 0);
    for (uint32_t i = 0; i < queue.entries; ++i) out[i] = read(registers, queue.data);
  }
  {
    const ArrayView<uint32_t> out = add(DumpKind::CpMerciu, 0, kDumpMerciuEntries * 2);
    if (out.empty()) [[unlikely]] return false;
    write(registers, reg::kCpMerciuAddr, 0);
    for (uint32_t i = 0; i < kDumpMerciuEntries; ++i) {
      out[i * 2] = read(registers, reg::kCpMerciuData);
      out[i * 2 + 1] = read(registers, reg::kCpMerciuData2);
    }
  }
  // 5.
  if (!read_debug_bus(registers, chip)) [[unlikely]] return false;
  // 6.
  if (with_shader) {
    for (uint32_t bank = 0; bank < chip.sp_count; ++bank) {
      const ArrayView<uint32_t> out = add(DumpKind::ShaderMemory, bank, kShaderBankDwords);
      if (out.empty()) [[unlikely]] return false;
      write(registers, reg::kHlsqSptpRdsel, bank);
      for (uint32_t i = 0; i < kShaderBankDwords; ++i) out[i] = shader_memory->read32(uint64_t{i} * 4);
    }
  }
  // 7. The SP/TPL1 ranges after resetting the CP and the HLSQ, and the HLSQ timeout as the vendor kernel writes it: the old bits 28:24 with 26 ORed
  // in, every other bit cleared (15).
  if (chip.dump_sp_after_reset) {
    static constexpr uint32_t kResetSteps[] = {kBlockResetCp, kBlockResetHlsq, 0};
    for (const uint32_t value : kResetSteps) {
      write(registers, reg::kRbbmBlockSwResetCmd, value);
      (void)read(registers, reg::kRbbmBlockSwResetCmd);
    }
    const uint32_t timeout = read(registers, reg::kHlsqTimeoutThreshold);
    write(registers, reg::kHlsqTimeoutThreshold, (timeout & kHlsqSpTimeoutMask) | kHlsqSpTimeout);
    if (!read_ranges(registers, table(dump::kRangesSpTpl1))) [[unlikely]] return false;
  }
  complete_ = true;
  return true;
}

ArrayView<const uint32_t> CrashDump::section(DumpKind kind, uint32_t id) const {
  for (const DumpSection& s : sections_.view())
    if (s.kind == kind && s.id == id) return data_.view().subview(s.offset, s.count);
  return ArrayView<const uint32_t>();
}

Optional<uint32_t> CrashDump::register_value(uint32_t dword) const {
  const ArrayView<const DumpSection> all = sections_.view();
  for (uint64_t i = all.size(); i-- > 0;) {
    const DumpSection& s = all[i];
    if (s.kind == DumpKind::Registers && dword >= s.id && dword - s.id < s.count) return data_.view()[s.offset + (dword - s.id)];
  }
  return Optional<uint32_t>();
}

}  // namespace hardware::adreno_a4xx
