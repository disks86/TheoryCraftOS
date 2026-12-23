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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA5xx/AdrenoA5xxCrashDump.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA5xx/AdrenoA5xxHwInit.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA5xx/AdrenoA5xxRegisters.hpp"
#include "Utility/ByteStream.hpp"

namespace hardware::adreno_a5xx {

bool CrashScriptWriter::put(uint64_t word0, uint64_t word1) {
  if (position_ > script_.size() || script_.size() - position_ < crash::kEntryBytes) [[unlikely]] return false;
  ByteWriter writer(script_.subview(position_, crash::kEntryBytes));
  writer.le64(word0);
  writer.le64(word1);
  if (!writer.ok()) [[unlikely]] return false;
  position_ += crash::kEntryBytes;
  return true;
}

bool CrashScriptWriter::write_register(uint32_t reg, uint32_t value) {
  if (reg > crash::kMaxRegister) [[unlikely]] return false;
  return put(value, (uint64_t{reg} << crash::kRegisterShift) | crash::kWriteFlags);
}

bool CrashScriptWriter::read_registers(uint32_t reg, uint32_t count, uint64_t destination) {
  if (reg > crash::kMaxRegister || count == 0 || count > crash::kMaxReadCount || (destination & 3) != 0) [[unlikely]] return false;
  return put(destination, (uint64_t{reg} << crash::kRegisterShift) | count);
}

bool CrashScriptWriter::end() { return put(0, 0); }

bool build_aperture_script(ByteView script, uint64_t data_address, ApertureLayout* layout) {
  CrashScriptWriter writer(script);
  ApertureLayout result;
  uint64_t offset = 0;
  for (uint32_t i = 0; i < kApertureBlockCount; ++i) {
    const ApertureBlock& block = kApertureBlocks[i];
    result.offset[i] = offset;
    if (!writer.write_register(reg::kHlsqDbgReadSel, block.type << 8)) [[unlikely]] return false;
    if (!writer.read_registers(reg::kHlsqDbgAhbReadAperture, block.count, data_address + offset)) [[unlikely]] return false;
    offset += uint64_t{block.count} * 4;
  }
  if (!writer.end()) [[unlikely]] return false;
  result.data_bytes = offset;
  if (layout) *layout = result;
  return true;
}

const char* dump_status_name(DumpStatus status) {
  switch (status) {
    case DumpStatus::Ok: return "ok";
    case DumpStatus::SmmuStalled: return "GPU stalled on an SMMU fault";
    case DumpStatus::Timeout: return "crash dumper timed out";
    case DumpStatus::NotPrepared: return "no crash-dump buffer";
    case DumpStatus::TooSmall: return "dump buffer too small";
  }
  return "unknown";
}

DumpStatus run_crash_script(driver::IRegisterSpace& gpu, driver::ITimeSource& time, uint64_t script_address) {
  if ((gpu.read32(reg::byte(reg::kRbbmStatus3)) & crash::kStatus3SmmuStall) != 0) [[unlikely]] return DumpStatus::SmmuStalled;
  gpu.write64_split(reg::byte(reg::kCpCrashScriptBaseLo), script_address);
  gpu.write32(reg::byte(reg::kCpCrashDumpCntl), crash::kCntlRun);
  if (!gpu.poll32(reg::byte(reg::kCpCrashDumpCntl), crash::kCntlDone, crash::kCntlDone, time, crash::kTimeoutUs, crash::kPollUs)) [[unlikely]]
    return DumpStatus::Timeout;
  return DumpStatus::Ok;
}

uint32_t read_ahb_ranges(driver::IRegisterSpace& gpu, const ChipInfo& chip, ArrayView<uint32_t> out) {
  if (out.size() < ahb_dump_dwords(chip)) [[unlikely]] return 0;
  uint32_t n = 0;
  for (const RegisterRange& range : kAhbDumpRanges)
    for (uint32_t r = range.first; r <= range.last; ++r) out[n++] = gpu.read32(reg::byte(r));
  if (chip.has_gpmu())
    for (const RegisterRange& range : kGpmuDumpRanges)
      for (uint32_t r = range.first; r <= range.last; ++r) out[n++] = gpu.read32(reg::byte(r));
  return n;
}

uint32_t ahb_dump_register(const ChipInfo& chip, uint32_t index) {
  for (const RegisterRange& range : kAhbDumpRanges) {
    const uint32_t count = range.last - range.first + 1;
    if (index < count) return range.first + index;
    index -= count;
  }
  if (!chip.has_gpmu()) return kNoDumpRegister;
  for (const RegisterRange& range : kGpmuDumpRanges) {
    const uint32_t count = range.last - range.first + 1;
    if (index < count) return range.first + index;
    index -= count;
  }
  return kNoDumpRegister;
}

bool AdrenoA5xxCrashDumper::prepare(allocators::IAllocator& allocator, IAdrenoA5xxGpuMap& map) {
  if (buffer_.ready()) return true;
  if (!buffer_.create(allocator, map, crash::kBufferBytes, kMapReadWrite)) [[unlikely]] return false;
  if (!build_aperture_script(buffer_.view().first(crash::kDataOffset), buffer_.gpu_address() + crash::kDataOffset, &layout_)) [[unlikely]] {
    (void)buffer_.release(map);
    return false;
  }
  buffer_.clean();
  data_valid_ = false;
  return true;
}

AdrenoA5xxCrashDumper::Capture AdrenoA5xxCrashDumper::capture(driver::IRegisterSpace& gpu, const ChipInfo& chip, driver::ITimeSource& time,
                                                              ArrayView<uint32_t> ahb_out) {
  Capture result;
  if (ahb_out.size() < ahb_dump_dwords(chip)) [[unlikely]] {
    result.script = DumpStatus::TooSmall;
    return result;
  }
  data_valid_ = false;
  write_clock_gating(gpu, chip, false);
  result.ahb_dwords = read_ahb_ranges(gpu, chip, ahb_out);
  if (buffer_.ready()) {
    result.script = run_crash_script(gpu, time, buffer_.gpu_address());
    if (result.script == DumpStatus::Ok) {
      buffer_.invalidate();   // the CP wrote the data area
      data_valid_ = true;
    }
  }
  write_clock_gating(gpu, chip, true);
  return result;
}

ConstByteView AdrenoA5xxCrashDumper::aperture_block(uint32_t index) const {
  if (!data_valid_ || index >= kApertureBlockCount) return ConstByteView();
  const uint64_t offset = crash::kDataOffset + layout_.offset[index];
  const uint64_t bytes = uint64_t{kApertureBlocks[index].count} * 4;
  if (offset > buffer_.size() || buffer_.size() - offset < bytes) [[unlikely]] return ConstByteView();
  return ConstByteView(buffer_.view().subview(offset, bytes));
}

}  // namespace hardware::adreno_a5xx
