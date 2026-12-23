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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoCommandStream/AdrenoCsFirmware.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/FixedString.hpp"

namespace hardware::adreno_cs {

namespace {

uint32_t le32(ConstByteView bytes, uint64_t offset) {
  const ConstByteView word = bytes.subview(offset, 4);
  return uint32_t{word[0]} | (uint32_t{word[1]} << 8) | (uint32_t{word[2]} << 16) | (uint32_t{word[3]} << 24);
}

bool upload_port(driver::IRegisterSpace& registers, uint32_t address_register, uint32_t data_register, uint32_t ram_address,
                 const FirmwareImage& image, uint32_t first_file_dword, uint32_t count) {
  if (first_file_dword == 0 || first_file_dword > image.file_dwords() || count > image.file_dwords() - first_file_dword) [[unlikely]] return false;
  registers.write32(reg_byte(address_register), ram_address);
  for (uint32_t i = 0; i < count; ++i) registers.write32(reg_byte(data_register), image.file_dword(first_file_dword + i).value_or(0));
  return true;
}

StringView base_name(StringView name) { return name.starts_with(StringView("qcom/")) ? name.substr(5) : name; }

}  // namespace

const char* image_error_name(ImageError error) {
  static constexpr const char* kNames[] = {"none", "empty or header only", "not whole dwords", "too large"};
  const uint8_t index = static_cast<uint8_t>(error);
  return index < 4 ? kNames[index] : "unknown";
}

const char* load_error_name(LoadError error) {
  static constexpr const char* kNames[] = {"none", "not in this generation", "bad image", "out of memory", "too large", "not supported"};
  const uint8_t index = static_cast<uint8_t>(error);
  return index < 6 ? kNames[index] : "unknown";
}

// --- FirmwareImage ---

bool FirmwareImage::parse(ConstByteView file) {
  file_ = ConstByteView();
  if (file.size() < 8) [[unlikely]] {
    error_ = ImageError::Empty;
    return false;
  }
  if ((file.size() & 3) != 0) [[unlikely]] {
    error_ = ImageError::NotDwords;
    return false;
  }
  if (file.size() > kMaxImageBytes) [[unlikely]] {
    error_ = ImageError::TooLarge;
    return false;
  }
  file_ = file;
  error_ = ImageError::None;
  return true;
}

Optional<uint32_t> FirmwareImage::file_dword(uint32_t index) const {
  if (index >= file_dwords()) return Optional<uint32_t>();
  return le32(file_, uint64_t{index} * 4);
}

Optional<uint32_t> pm4_version(const FirmwareImage& image) { return image.file_dword(1); }
Optional<uint32_t> pfp_version(const FirmwareImage& image) { return image.file_dword(5); }

Optional<uint32_t> ucode_version(const FirmwareImage& image) {
  const Optional<uint32_t> first = image.file_dword(1);
  if (!first) [[unlikely]] return Optional<uint32_t>();
  if ((*first & 0xF) != 0xA) return first;
  const Optional<uint32_t> third = image.file_dword(3);
  if (!third) [[unlikely]] return Optional<uint32_t>();
  return (*first & ~0xFFFu) | ((*third >> 12) & 0xFFFu);
}

// --- Acceptance ---

namespace {

// The patched-image test: loaded dword 0 bits 3:0 = 0xa and loaded dword 2 bits 3:0 >= 1.
bool patched_with_where_am_i(const FirmwareImage& image) {
  const Optional<uint32_t> d0 = image.loaded_dword(0);
  const Optional<uint32_t> d2 = image.loaded_dword(2);
  return d0 && d2 && (*d0 & 0xF) == 0xA && (*d2 & 0xF) >= 1;
}

}  // namespace

SqeImage classify_sqe(Generation generation, StringView name) {
  const StringView base = base_name(name);
  if (base == StringView("a702_sqe.fw")) return SqeImage::A702;
  if (generation >= Generation::A7xx) return SqeImage::A7xxOrLater;
  if (base == StringView("a630_sqe.fw")) return SqeImage::A630;
  if (base == StringView("a650_sqe.fw")) return SqeImage::A650;
  if (base == StringView("a660_sqe.fw")) return SqeImage::A660;
  return SqeImage::OtherA6xx;
}

FirmwareCheck check_a5xx_pfp(const FirmwareImage& pfp) {
  FirmwareCheck check;
  check.verdict = FirmwareVerdict::Accepted;
  check.where_am_i = patched_with_where_am_i(pfp);
  return check;
}

FirmwareCheck check_sqe(Generation generation, StringView name, const FirmwareImage& sqe) {
  FirmwareCheck check;
  if (generation < Generation::A6xx || sqe.loaded_dwords() == 0) [[unlikely]] return check;
  const uint32_t d0 = sqe.loaded_dword(0).value_or(0);
  const bool patched = patched_with_where_am_i(sqe);
  switch (classify_sqe(generation, name)) {
    case SqeImage::A630:
      if (patched || (d0 & 0xFFF) >= 0x190) {
        check.verdict = FirmwareVerdict::Accepted;
        check.where_am_i = true;
      }
      return check;
    case SqeImage::A650:
      if ((d0 & 0xFFF) >= 0x095) check.verdict = FirmwareVerdict::Accepted;
      check.where_am_i = check.ok() && patched;
      return check;
    case SqeImage::A660:
    case SqeImage::A702:
    case SqeImage::A7xxOrLater:
      check.verdict = FirmwareVerdict::Accepted;
      check.where_am_i = patched;
      return check;
    case SqeImage::OtherA6xx:
      return check;
  }
  return check;
}

// --- A8xx preemption-record table ---

PreemptTableStatus read_preempt_table(const FirmwareImage& sqe, PreemptTable* table) {
  const Optional<uint32_t> magic = sqe.loaded_dword(5);
  if (!magic || (*magic & 0xFFFFFF) != kPreemptTableMagic) return PreemptTableStatus::NoTable;
  const Optional<uint32_t> where = sqe.loaded_dword(6);
  if (!where) [[unlikely]] return PreemptTableStatus::Truncated;
  const uint32_t header = *where & 0xFFFFFF;
  const uint32_t loaded = sqe.loaded_dwords();
  if (header > loaded || loaded - header < 4) [[unlikely]] return PreemptTableStatus::Truncated;
  const uint32_t version = sqe.loaded_dword(header).value_or(0);
  const uint32_t shape = sqe.loaded_dword(header + 1).value_or(0);
  const uint32_t per_gpu = shape & 0xFFFF;
  const uint32_t count = shape >> 16;
  if (per_gpu < 3) [[unlikely]] return PreemptTableStatus::BadLayout;
  const uint64_t entries = uint64_t{per_gpu} * count;
  if (entries > loaded - header - 4) [[unlikely]] return PreemptTableStatus::Truncated;
  table->version_major = version >> 12;
  table->version_minor = version & 0xFFF;
  table->count = count;
  table->dwords_per_gpu = per_gpu;
  table->header_dword = header;
  return PreemptTableStatus::Found;
}

PreemptTableEntry preempt_table_entry(const FirmwareImage& sqe, const PreemptTable& table, uint32_t index) {
  PreemptTableEntry entry;
  if (index >= table.count) [[unlikely]] return entry;
  const uint32_t at = table.header_dword + 4 + index * table.dwords_per_gpu;   // inside the image: checked by read_preempt_table
  const uint32_t hw = sqe.loaded_dword(at).value_or(0);
  entry.major = static_cast<uint8_t>(hw >> 28);
  entry.minor = static_cast<uint16_t>((hw >> 16) & 0xFFF);
  entry.record_kib = sqe.loaded_dword(at + 1).value_or(0);
  entry.aqe_kib = sqe.loaded_dword(at + 2).value_or(0);
  return entry;
}

PreemptTableStatus preempt_record_from_table(const FirmwareImage& sqe, uint8_t major, uint16_t minor, uint64_t gmem_bytes, uint64_t* record_bytes,
                                             uint64_t* aqe_bytes) {
  PreemptTable table;
  const PreemptTableStatus status = read_preempt_table(sqe, &table);
  if (status != PreemptTableStatus::Found) return status;
  for (uint32_t i = 0; i < table.count; ++i) {
    const PreemptTableEntry entry = preempt_table_entry(sqe, table, i);
    if (entry.major != major || entry.minor != minor) continue;
    const bool add_gmem = table.version_major > 0 || table.version_minor >= 2;
    *record_bytes = uint64_t{entry.record_kib} * 1024 + (add_gmem ? gmem_bytes : 0);
    *aqe_bytes = uint64_t{entry.aqe_kib} * 1024;
    return PreemptTableStatus::Found;
  }
  return PreemptTableStatus::NoEntry;
}

// --- Upload ports ---

Optional<uint32_t> cp_debug_value(Generation generation) {
  if (generation == Generation::A2xx) return kCpDebugMiu128BitWriteEnable;
  if (generation == Generation::A3xx) return kCpDebugDynamicClkDisable | kCpDebugMiu128BitWriteEnable;
  return Optional<uint32_t>();
}

LoadError halt_me(driver::IRegisterSpace& registers, Generation generation) {
  if (uses_pkt4_pkt7(generation)) [[unlikely]] return LoadError::NotInGeneration;
  registers.write32(reg_byte(cp_registers(generation).me_cntl), kMeCntlHalt);
  return LoadError::None;
}

LoadError start_me(driver::IRegisterSpace& registers, Generation generation) {
  if (uses_pkt4_pkt7(generation)) [[unlikely]] return LoadError::NotInGeneration;
  registers.write32(reg_byte(cp_registers(generation).me_cntl), 0);
  return LoadError::None;
}

LoadError upload_through_ports(driver::IRegisterSpace& registers, Generation generation, const FirmwareImage& pm4, const FirmwareImage& pfp) {
  if (uses_pkt4_pkt7(generation)) [[unlikely]] return LoadError::NotInGeneration;
  if (pm4.loaded_dwords() == 0 || pfp.loaded_dwords() == 0) [[unlikely]] return LoadError::BadImage;
  const CpRegisters& cp = cp_registers(generation);
  const Optional<uint32_t> debug = cp_debug_value(generation);
  if (debug) registers.write32(reg_byte(cp.debug), *debug);
  if (!upload_port(registers, cp.me_ram_waddr, cp.me_ram_data, 0, pm4, 1, pm4.loaded_dwords())) [[unlikely]] return LoadError::BadImage;
  if (!upload_port(registers, cp.pfp_ucode_addr, cp.pfp_ucode_data, 0, pfp, 1, pfp.loaded_dwords())) [[unlikely]] return LoadError::BadImage;
  return LoadError::None;
}

// --- A3xx bootstrap ---

bool bootstrap_usable(const BootstrapParams& params, const FirmwareImage& pm4, const FirmwareImage& pfp) {
  const Optional<uint32_t> version = pfp_version(pfp);
  return version && *version >= params.pfp_min_version && pm4.loaded_dwords() >= params.pm4_bootstrap_dwords &&
         pfp.loaded_dwords() >= params.pfp_bootstrap_dwords && params.pm4_jt_index >= 1 && params.pm4_jt_index < pm4.file_dwords() &&
         params.pfp_jt_index >= 1 && params.pfp_jt_index < pfp.file_dwords();
}

LoadError upload_bootstrap_loaders(driver::IRegisterSpace& registers, const BootstrapParams& params, const FirmwareImage& pm4, const FirmwareImage& pfp) {
  if (!bootstrap_usable(params, pm4, pfp)) [[unlikely]] return LoadError::NotSupported;
  const CpRegisters& cp = cp_registers(Generation::A3xx);
  if (!upload_port(registers, cp.me_ram_waddr, cp.me_ram_data, 0, pm4, 1, params.pm4_bootstrap_dwords)) [[unlikely]] return LoadError::BadImage;
  if (!upload_port(registers, cp.pfp_ucode_addr, cp.pfp_ucode_data, 0, pfp, 1, params.pfp_bootstrap_dwords)) [[unlikely]] return LoadError::BadImage;
  registers.write32(reg_byte(cp.pfp_ucode_addr), kPfpBootstrapOpcodeAddress);
  registers.write32(reg_byte(cp.pfp_ucode_data), kPfpBootstrapRegistration);
  registers.write32(reg_byte(cp.me_cntl), 0);
  return LoadError::None;
}

LoadError upload_jump_tables(driver::IRegisterSpace& registers, const BootstrapParams& params, const FirmwareImage& pm4, const FirmwareImage& pfp) {
  if (!bootstrap_usable(params, pm4, pfp)) [[unlikely]] return LoadError::NotSupported;
  const CpRegisters& cp = cp_registers(Generation::A3xx);
  if (!upload_port(registers, cp.me_ram_waddr, cp.me_ram_data, params.pm4_jt_address, pm4, params.pm4_jt_index, pm4.file_dwords() - params.pm4_jt_index))
      [[unlikely]]
    return LoadError::BadImage;
  if (!upload_port(registers, cp.pfp_ucode_addr, cp.pfp_ucode_data, params.pfp_jt_address, pfp, params.pfp_jt_index,
                   pfp.file_dwords() - params.pfp_jt_index)) [[unlikely]]
    return LoadError::BadImage;
  return LoadError::None;
}

LoadError write_bootstrap_packet(StreamWriter& writer, allocators::IAllocator& allocator, const BootstrapParams& params, const FirmwareImage& pm4,
                                 const FirmwareImage& pfp, bool jump_tables_only) {
  if (writer.generation() != Generation::A3xx) [[unlikely]] return LoadError::NotInGeneration;
  if (!bootstrap_usable(params, pm4, pfp)) [[unlikely]] return LoadError::NotSupported;
  const uint32_t pfp_first = jump_tables_only ? params.pfp_jt_index : 1;
  const uint32_t pm4_first = jump_tables_only ? params.pm4_jt_index : 1;
  const uint32_t pfp_count = pfp.file_dwords() - pfp_first;
  const uint32_t pm4_count = pm4.file_dwords() - pm4_first;
  const uint64_t payload_dwords = 4ull + pfp_count + pm4_count;
  if (payload_dwords > kPkt3MaxCount) [[unlikely]] return LoadError::TooLarge;
  List<uint32_t> payload(allocator);
  if (!payload.resize(payload_dwords)) [[unlikely]] return LoadError::OutOfMemory;
  payload[0] = pfp_count;
  payload[1] = jump_tables_only ? params.pfp_jt_address : 0;
  payload[2] = pm4_count;
  payload[3] = jump_tables_only ? params.pm4_jt_address : 0;
  for (uint32_t i = 0; i < pfp_count; ++i) payload[4 + i] = pfp.file_dword(pfp_first + i).value_or(0);
  for (uint32_t i = 0; i < pm4_count; ++i) payload[4 + pfp_count + i] = pm4.file_dword(pm4_first + i).value_or(0);
  writer.packet(op::kCpBootstrapUcode, payload.view());
  if (!writer.ok()) [[unlikely]] return writer.error() == WriterError::OutOfMemory ? LoadError::OutOfMemory : LoadError::TooLarge;
  return LoadError::None;
}

// --- GPU memory ---

LoadError copy_to_buffer(allocators::IAllocator& allocator, const FirmwareImage& image, driver::DmaBuffer& out) {
  const ConstByteView loaded = image.loaded_bytes();
  if (loaded.empty()) [[unlikely]] return LoadError::BadImage;
  if (!out.allocate(allocator, loaded.size())) [[unlikely]] return LoadError::OutOfMemory;
  out.view().first(loaded.size()).copy_from(loaded);
  driver::dma_clean(out.view());
  return LoadError::None;
}

LoadError program_instruction_bases(driver::IRegisterSpace& registers, Generation generation, uint64_t pm4_or_sqe_address, uint64_t pfp_address,
                                    uint64_t aqe_address, bool lpac_enabled) {
  if (!uses_pkt4_pkt7(generation)) [[unlikely]] return LoadError::NotInGeneration;
  if (pm4_or_sqe_address == 0) [[unlikely]] return LoadError::BadImage;
  const CpRegisters& cp = cp_registers(generation);
  if (generation == Generation::A5xx) {
    if (pfp_address == 0 || aqe_address != 0 || lpac_enabled) [[unlikely]] return LoadError::BadImage;
    registers.write64_split(reg_byte(cp.pfp_instr_base), pfp_address);
    registers.write64_split(reg_byte(cp.me_instr_base), pm4_or_sqe_address);
    return LoadError::None;
  }
  if (aqe_address != 0 && cp.aqe_instr_base_0 == kNoRegister) [[unlikely]] return LoadError::NotInGeneration;
  if (lpac_enabled && aqe_address == 0) [[unlikely]] return LoadError::BadImage;
  registers.write64_split(reg_byte(cp.sqe_instr_base), pm4_or_sqe_address);
  if (aqe_address == 0) return LoadError::None;
  registers.write64_split(reg_byte(cp.aqe_instr_base_0), aqe_address);
  if (lpac_enabled) registers.write64_split(reg_byte(cp.aqe_instr_base_1), aqe_address);
  if (cp.aqe_apriv_cntl != kNoRegister) {
    const uint64_t apriv = reg_byte(cp.aqe_apriv_cntl);
    registers.write32(apriv, registers.read32(apriv) | 1u);
  }
  return LoadError::None;
}

// --- Lookup ---

bool read_firmware(driver::IFirmwareSource& source, StringView name, ByteBuffer& out, uint32_t* used) {
  FixedString<128> prefixed;
  if (!prefixed.append(StringView("qcom/")) || !prefixed.append(name)) [[unlikely]] return false;
  const StringView names[2] = {prefixed.view(), name};
  return source.read_first(ArrayView<const StringView>(names, 2), out, used);
}

}  // namespace hardware::adreno_cs
