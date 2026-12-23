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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/Falcon/NvFalconDevinit.hpp"

namespace hardware::nv_falcon {
namespace {

// Descriptor fields (VideoBios.md "Application descriptor for PRE_OS and DEVINIT").
constexpr uint32_t kInit = 0x08, kArgs = 0x0c, kImemBase = 0x10, kBootStart = 0x18, kBootEnd = 0x1c, kCodeSize = 0x20, kDataOffset = 0x24,
                   kDataAddress = 0x28, kDataSize = 0x2c, kProgram = 0x30;
// BIT 'I' fields used by DEVINIT.
constexpr uint32_t kBitIOpcodeOffset = 0x14, kBitIOpcodeLength = 0x16, kBitIScriptOffset = 0x18, kBitIScriptLength = 0x1a, kBitIMinimum = 0x1c;
// The table pointers in DEVINIT's argument block (7.8 step 3).
constexpr uint32_t kArgsTable = 0x08, kSlotOpcodes = 0x08, kSlotScripts = 0x10;

[[nodiscard]] bool u32_at(ConstByteView bytes, uint64_t offset, uint32_t* out) {
  ConstByteView word;
  if (!bytes.try_subview(offset, 4, &word)) [[unlikely]] return false;
  *out = uint32_t{word[0]} | (uint32_t{word[1]} << 8) | (uint32_t{word[2]} << 16) | (uint32_t{word[3]} << 24);
  return true;
}
[[nodiscard]] bool u16_at(ConstByteView bytes, uint64_t offset, uint16_t* out) {
  ConstByteView half;
  if (!bytes.try_subview(offset, 2, &half)) [[unlikely]] return false;
  *out = static_cast<uint16_t>(half[0] | (half[1] << 8));
  return true;
}

[[nodiscard]] NvFalconStatus ensure_probed(NvFalcon& falcon) { return falcon.probed() ? NvFalconStatus::Ok : falcon.probe(); }

// A u32 from DMEM at a firmware-chosen address: BadImage when the firmware's pointer is not a word address.
[[nodiscard]] NvFalconStatus dmem_word(NvFalcon& pmu, uint32_t address, uint32_t* out) {
  if ((address & 3) != 0) [[unlikely]] return NvFalconStatus::BadImage;
  uint8_t bytes[4] = {};
  const NvFalconStatus status = pmu.dmem_read(address, ByteView(bytes, 4));
  if (status != NvFalconStatus::Ok) [[unlikely]] return status;
  *out = uint32_t{bytes[0]} | (uint32_t{bytes[1]} << 8) | (uint32_t{bytes[2]} << 16) | (uint32_t{bytes[3]} << 24);
  return NvFalconStatus::Ok;
}

// One BIT 'I' image into DMEM at the address in slot `slot` of table T.
[[nodiscard]] NvFalconStatus place_table(NvFalcon& pmu, uint32_t table, uint32_t slot, ConstByteView image) {
  if (table > UINT32_MAX - slot) [[unlikely]] return NvFalconStatus::BadImage;
  uint32_t destination = 0;
  NvFalconStatus status = dmem_word(pmu, table + slot, &destination);
  if (status != NvFalconStatus::Ok) [[unlikely]] return status;
  if ((destination & 3) != 0) [[unlikely]] return NvFalconStatus::BadImage;
  return pmu.dmem_write(destination, image);
}

// 7.8 step 4 / step 5: BOOTVEC, DMACTL = 0, CPUCTL = 2 (always CPUCTL: the PMU of these chips has no alias lock while a VBIOS image runs).
void start(NvFalcon& pmu, uint32_t init_address) {
  pmu.write(reg::kBootvec, init_address);
  pmu.write(reg::kDmactl, 0);
  pmu.start_cpu(true);
}

}  // namespace

NvFalconStatus nv_falcon_parse_pmu_application(ConstByteView rom, uint32_t descriptor, NvFalconPmuApplication* out) {
  if (!out) [[unlikely]] return NvFalconStatus::BadArgument;
  uint32_t init = 0, args = 0, imem_base = 0, boot_start = 0, boot_end = 0, code_size = 0, data_offset = 0, data_address = 0, data_size = 0;
  const uint64_t d = descriptor;
  if (!u32_at(rom, d + kInit, &init) || !u32_at(rom, d + kArgs, &args) || !u32_at(rom, d + kImemBase, &imem_base) ||
      !u32_at(rom, d + kBootStart, &boot_start) || !u32_at(rom, d + kBootEnd, &boot_end) || !u32_at(rom, d + kCodeSize, &code_size) ||
      !u32_at(rom, d + kDataOffset, &data_offset) || !u32_at(rom, d + kDataAddress, &data_address) || !u32_at(rom, d + kDataSize, &data_size))
    [[unlikely]] {
    return NvFalconStatus::BadImage;
  }
  if (boot_end < boot_start) [[unlikely]] return NvFalconStatus::BadImage;
  const uint32_t boot_size = boot_end - boot_start;
  NvFalconPmuApplication a;
  a.init_address = init;
  a.args_address = args;
  if (__builtin_add_overflow(imem_base, boot_start, &a.boot_imem_address) ||
      __builtin_add_overflow(a.boot_imem_address, boot_size, &a.code_imem_address)) [[unlikely]] {
    return NvFalconStatus::BadImage;
  }
  a.data_dmem_address = data_address;
  const uint64_t program = d + kProgram;
  if (!rom.try_subview(program, boot_size, &a.boot_code) || !rom.try_subview(program + boot_size, code_size, &a.code) ||
      !rom.try_subview(program + data_offset, data_size, &a.data)) [[unlikely]] {
    return NvFalconStatus::BadImage;
  }
  *out = a;
  return NvFalconStatus::Ok;
}

NvFalconStatus nv_falcon_find_pmu_application(ConstByteView rom, uint32_t table, uint32_t address_bias, uint8_t type, uint32_t* descriptor) {
  if (!descriptor) [[unlikely]] return NvFalconStatus::BadArgument;
  ConstByteView header;
  if (!rom.try_subview(table, 4, &header)) [[unlikely]] return NvFalconStatus::BadImage;
  const uint32_t header_length = header[1], entry_length = header[2], count = header[3];
  if (header_length < 4 || entry_length < 6) [[unlikely]] return NvFalconStatus::BadImage;   // {type, target, data u32}
  ConstByteView entries;
  if (!rom.try_subview(uint64_t{table} + header_length, uint64_t{entry_length} * count, &entries)) [[unlikely]] return NvFalconStatus::BadImage;
  for (uint32_t i = 0; i < count; ++i) {
    const uint64_t entry = uint64_t{i} * entry_length;
    if (entries[entry] != type) continue;
    uint32_t data = 0;
    if (!u32_at(entries, entry + 2, &data)) [[unlikely]] return NvFalconStatus::BadImage;
    if (data < address_bias || data - address_bias >= rom.size()) [[unlikely]] return NvFalconStatus::BadImage;
    *descriptor = data - address_bias;
    return NvFalconStatus::Ok;
  }
  return NvFalconStatus::NoFirmware;
}

NvFalconStatus nv_falcon_devinit_tables(ConstByteView rom, uint8_t version, ConstByteView bit_i, NvFalconDevinitTables* out) {
  if (!out) [[unlikely]] return NvFalconStatus::BadArgument;
  if (version != 1 || bit_i.size() < kBitIMinimum) [[unlikely]] return NvFalconStatus::Unsupported;
  uint16_t opcode_offset = 0, opcode_length = 0, script_offset = 0, script_length = 0;
  if (!u16_at(bit_i, kBitIOpcodeOffset, &opcode_offset) || !u16_at(bit_i, kBitIOpcodeLength, &opcode_length) ||
      !u16_at(bit_i, kBitIScriptOffset, &script_offset) || !u16_at(bit_i, kBitIScriptLength, &script_length)) [[unlikely]] {
    return NvFalconStatus::Unsupported;
  }
  NvFalconDevinitTables t;
  if (!rom.try_subview(opcode_offset, opcode_length, &t.opcode_tables) || !rom.try_subview(script_offset, script_length, &t.boot_scripts))
    [[unlikely]] {
    return NvFalconStatus::BadImage;
  }
  *out = t;
  return NvFalconStatus::Ok;
}

NvFalconStatus nv_falcon_load_pmu_application(NvFalcon& pmu, const NvFalconPmuApplication& application) {
  if (pmu.config().engine != NvFalconEngine::Pmu) [[unlikely]] return NvFalconStatus::BadArgument;
  // The tags are IMEM block numbers: both code parts must start on a block boundary (the boot part is padded to one).
  if (((application.boot_imem_address | application.code_imem_address) & (kBlockBytes - 1)) != 0) [[unlikely]] return NvFalconStatus::BadImage;
  if ((application.data_dmem_address & 3) != 0) [[unlikely]] return NvFalconStatus::BadImage;
  NvFalconStatus status = ensure_probed(pmu);
  if (status != NvFalconStatus::Ok) [[unlikely]] return status;
  status = pmu.reset();
  if (status != NvFalconStatus::Ok) [[unlikely]] return status;
  status = pmu.imem_write(application.boot_imem_address, application.boot_code, application.boot_imem_address / kBlockBytes, false);
  if (status != NvFalconStatus::Ok) [[unlikely]] return status;
  status = pmu.imem_write(application.code_imem_address, application.code, application.code_imem_address / kBlockBytes, true);
  if (status != NvFalconStatus::Ok) [[unlikely]] return status;
  return pmu.dmem_write(application.data_dmem_address, application.data);
}

NvFalconStatus nv_falcon_run_devinit(NvFalcon& pmu, const NvFalconPmuApplication& devinit, const NvFalconDevinitTables& tables) {
  NvFalconStatus status = nv_falcon_load_pmu_application(pmu, devinit);
  if (status != NvFalconStatus::Ok) [[unlikely]] return status;

  // The double indirection: args + 0x08 holds T; T + 0x08 and T + 0x10 hold the DMEM destinations of the two images.
  if (devinit.args_address > UINT32_MAX - kArgsTable) [[unlikely]] return NvFalconStatus::BadImage;
  uint32_t table = 0;
  status = dmem_word(pmu, devinit.args_address + kArgsTable, &table);
  if (status != NvFalconStatus::Ok) [[unlikely]] return status;
  status = place_table(pmu, table, kSlotOpcodes, tables.opcode_tables);
  if (status != NvFalconStatus::Ok) [[unlikely]] return status;
  status = place_table(pmu, table, kSlotScripts, tables.boot_scripts);
  if (status != NvFalconStatus::Ok) [[unlikely]] return status;

  pmu.write(reg::kMailbox0, kDevinitStart);
  start(pmu, devinit.init_address);
  return pmu.wait(reg::kMailbox0, kDevinitDone, kDevinitDone, kDevinitTimeoutUs, kLongPollUs);
}

NvFalconStatus nv_falcon_start_pre_os(NvFalcon& pmu, const NvFalconPmuApplication& pre_os) {
  const NvFalconStatus status = nv_falcon_load_pmu_application(pmu, pre_os);
  if (status != NvFalconStatus::Ok) [[unlikely]] return status;
  start(pmu, pre_os.init_address);
  return NvFalconStatus::Ok;
}

}  // namespace hardware::nv_falcon
