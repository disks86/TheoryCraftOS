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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA4xx/AdrenoA4xxMicrocode.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA4xx/AdrenoA4xxRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoCommandStream/AdrenoCsTables.hpp"
#include "ObjectContainer/List.hpp"

namespace hardware::adreno_a4xx {

namespace {

constexpr uint32_t kMaxType3Payload = 0x4000;   // the 14-bit count field holds count - 1

// `count` file dwords from `first` to a RAM port starting at `address`. The caller has checked that they exist.
void upload(driver::IRegisterSpace& registers, uint32_t address_register, uint32_t data_register, uint32_t address,
            const adreno_cs::FirmwareImage& image, uint32_t first, uint32_t count) {
  registers.write32(reg::byte(address_register), address);
  for (uint32_t i = 0; i < count; ++i) registers.write32(reg::byte(data_register), image.file_dword(first + i).value_or(0));
}

bool holds_loaders(const adreno_cs::FirmwareImage& pm4, const adreno_cs::FirmwareImage& pfp) {
  return pm4.loaded_dwords() >= kPm4BootstrapDwords && pfp.loaded_dwords() >= kPfpBootstrapDwords;
}

bool holds_jump_tables(const adreno_cs::FirmwareImage& pm4, const adreno_cs::FirmwareImage& pfp) {
  return pm4.file_dwords() > kPm4JumpTableIndex && pfp.file_dwords() > kPfpJumpTableIndex;
}

}  // namespace

const char* microcode_load_name(MicrocodeLoad load) {
  static constexpr const char* kNames[] = {"registers", "bootstrap", "warm start"};
  const uint8_t index = static_cast<uint8_t>(load);
  return index < sizeof(kNames) / sizeof(kNames[0]) ? kNames[index] : "unknown";
}

bool bootstrap_usable(const ChipInfo& chip, const adreno_cs::FirmwareImage& pm4, const adreno_cs::FirmwareImage& pfp) {
  if (!chip.microcode_bootstrap) return false;
  const Optional<uint32_t> version = adreno_cs::pfp_version(pfp);
  return version && *version >= kPfpBootstrapMinVersion && holds_loaders(pm4, pfp) && holds_jump_tables(pm4, pfp);
}

bool warm_start_usable(const ChipInfo& chip, const adreno_cs::FirmwareImage& pm4, const adreno_cs::FirmwareImage& pfp) {
  return chip.warm_start && holds_jump_tables(pm4, pfp);
}

MicrocodeLoad choose_microcode_load(const ChipInfo& chip, const adreno_cs::FirmwareImage& pm4, const adreno_cs::FirmwareImage& pfp, bool rams_kept) {
  if (rams_kept && warm_start_usable(chip, pm4, pfp)) return MicrocodeLoad::Warm;
  return bootstrap_usable(chip, pm4, pfp) ? MicrocodeLoad::Bootstrap : MicrocodeLoad::Registers;
}

bool upload_bootstrap_loaders(driver::IRegisterSpace& registers, const adreno_cs::FirmwareImage& pm4, const adreno_cs::FirmwareImage& pfp) {
  if (!holds_loaders(pm4, pfp)) [[unlikely]] return false;
  upload(registers, reg::kCpMeRamWaddr, reg::kCpMeRamData, 0, pm4, 1, kPm4BootstrapDwords);
  upload(registers, reg::kCpPfpUcodeAddr, reg::kCpPfpUcodeData, 0, pfp, 1, kPfpBootstrapDwords);
  registers.write32(reg::byte(reg::kCpPfpUcodeAddr), kPfpBootstrapOpcodeAddress);
  registers.write32(reg::byte(reg::kCpPfpUcodeData), kPfpBootstrapRegistration);
  return true;
}

void write_bootstrap_packet(adreno_cs::StreamWriter& writer, allocators::IAllocator& allocator, const adreno_cs::FirmwareImage& pm4,
                            const adreno_cs::FirmwareImage& pfp) {
  if (!holds_loaders(pm4, pfp)) [[unlikely]] {
    writer.reject(adreno_cs::WriterError::BadArgument);
    return;
  }
  const uint32_t pm4_count = pm4.loaded_dwords(), pfp_count = pfp.loaded_dwords();
  // (each count is below 4 Mi dwords: the images are at most 16 MiB)
  const uint64_t payload_dwords = 4ull + pm4_count + pfp_count;
  if (payload_dwords > kMaxType3Payload) [[unlikely]] {
    writer.reject(adreno_cs::WriterError::BadArgument);
    return;
  }
  List<uint32_t> payload(allocator);
  if (!payload.resize(payload_dwords)) [[unlikely]] {
    writer.reject(adreno_cs::WriterError::OutOfMemory);
    return;
  }
  const ArrayView<uint32_t> out = payload.view();
  out[0] = pfp_count;
  out[1] = 0;
  out[2] = pm4_count;
  out[3] = 0;
  for (uint32_t i = 0; i < pm4_count; ++i) out[4 + i] = pm4.file_dword(1 + i).value_or(0);
  for (uint32_t i = 0; i < pfp_count; ++i) out[4 + uint64_t{pm4_count} + i] = pfp.file_dword(1 + i).value_or(0);
  writer.packet(adreno_cs::op::kCpBootstrapUcode, ArrayView<const uint32_t>(out.data(), out.size()));
}

void write_wptr_step(adreno_cs::StreamWriter& writer) {
  writer.packet(adreno_cs::op::kCpRegRmw, {kRmwSrc1Add | reg::kCpRbWptr, kRmwAndMask, kRmwWptrStep});
}

void write_trailer_interrupt(adreno_cs::StreamWriter& writer) { writer.packet(adreno_cs::op::kCpInterrupt, {0u}); }

bool upload_jump_tables(driver::IRegisterSpace& registers, const adreno_cs::FirmwareImage& pm4, const adreno_cs::FirmwareImage& pfp) {
  if (!holds_jump_tables(pm4, pfp)) [[unlikely]] return false;
  upload(registers, reg::kCpMeRamWaddr, reg::kCpMeRamData, kPm4JumpTableAddress, pm4, kPm4JumpTableIndex, pm4.file_dwords() - kPm4JumpTableIndex);
  upload(registers, reg::kCpPfpUcodeAddr, reg::kCpPfpUcodeData, kPfpJumpTableAddress, pfp, kPfpJumpTableIndex, pfp.file_dwords() - kPfpJumpTableIndex);
  return true;
}

}  // namespace hardware::adreno_a4xx
