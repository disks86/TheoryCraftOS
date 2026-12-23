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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosFirmware.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosChip.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosTableReader.hpp"

namespace hardware {
namespace nv_vbios {

namespace {

constexpr uint32_t kBlock = 256;

uint32_t round_up_256(uint32_t value) { return (value + (kBlock - 1)) & ~(kBlock - 1); }
bool round_up_256_checked(uint32_t value, uint32_t* out) {
  if (value > 0xffffffffu - (kBlock - 1)) [[unlikely]] return false;
  *out = round_up_256(value);
  return true;
}

uint32_t le32(ConstByteView bytes, uint64_t at) {
  return uint32_t{bytes[at]} | uint32_t{bytes[at + 1]} << 8 | uint32_t{bytes[at + 2]} << 16 | uint32_t{bytes[at + 3]} << 24;
}
bool try_le32(ConstByteView bytes, uint64_t at, uint32_t* out) {
  ConstByteView part;
  if (!bytes.try_subview(at, 4, &part)) [[unlikely]] return false;
  *out = le32(part, 0);
  return true;
}
bool try_put32(ByteView bytes, uint64_t at, uint32_t value) {
  ByteView part;
  if (!bytes.try_subview(at, 4, &part)) [[unlikely]] return false;
  for (uint32_t i = 0; i < 4; ++i) part[i] = static_cast<uint8_t>(value >> (8 * i));
  return true;
}

// The word at byte `i` of `bytes`, zero-padded past the end.
uint32_t word_at(ConstByteView bytes, uint64_t i) {
  uint32_t word = 0;
  for (uint32_t b = 0; b < 4 && i + b < bytes.size(); ++b) word |= uint32_t{bytes[i + b]} << (8 * b);
  return word;
}

}  // namespace

// --- Falcon application table ------------------------------------------------------------------------------------------------------------

NvVbiosTableStatus parse_falcon_table(const NvVbiosRom& rom, uint32_t address, NvVbiosFalconTable* out) {
  if (address == 0) return NvVbiosTableStatus::Absent;
  if (rom.fwsec_address() != 0 && address < rom.image0_size()) [[unlikely]] return NvVbiosTableStatus::Invalid;
  NvVbiosFalconTable t;
  t.address = address;
  const TableReader r(rom, address);
  if (!r.u8(0, &t.version) || !r.u8(1, &t.header_length) || !r.u8(2, &t.entry_length) || !r.u8(3, &t.entry_count)) [[unlikely]] {
    return NvVbiosTableStatus::Truncated;
  }
  if (t.header_length < 4 || t.entry_length < 6) [[unlikely]] return NvVbiosTableStatus::Invalid;
  if (t.header_length >= 6) {
    if (!r.u8(4, &t.descriptor_version) || !r.u8(5, &t.descriptor_size)) [[unlikely]] return NvVbiosTableStatus::Truncated;
    t.has_descriptor_info = true;
  }
  *out = t;
  return NvVbiosTableStatus::Ok;
}

NvVbiosTableStatus read_falcon_app(const NvVbiosRom& rom, const NvVbiosFalconTable& table, uint8_t index, NvVbiosFalconApp* out) {
  if (index >= table.entry_count) return NvVbiosTableStatus::Absent;
  NvVbiosFalconApp a;
  a.index = index;
  const TableReader r(rom, uint64_t{table.address} + table.header_length + uint64_t{index} * table.entry_length);
  if (!r.u8(0, &a.type) || !r.u8(1, &a.target) || !r.u32(2, &a.descriptor)) [[unlikely]] return NvVbiosTableStatus::Truncated;
  *out = a;
  return NvVbiosTableStatus::Ok;
}

NvVbiosTableStatus find_falcon_app(const NvVbiosRom& rom, const NvVbiosFalconTable& table, uint8_t type, NvVbiosFalconApp* out) {
  for (uint32_t i = 0; i < table.entry_count; ++i) {
    NvVbiosFalconApp a;
    const NvVbiosTableStatus status = read_falcon_app(rom, table, static_cast<uint8_t>(i), &a);
    if (status != NvVbiosTableStatus::Ok) [[unlikely]] return status;
    if (a.type == type) {
      *out = a;
      return NvVbiosTableStatus::Ok;
    }
  }
  return NvVbiosTableStatus::Absent;
}

// --- PMU applications --------------------------------------------------------------------------------------------------------------------

NvVbiosTableStatus read_pmu_app(const NvVbiosRom& rom, uint32_t descriptor, NvVbiosPmuApp* out) {
  if (descriptor == 0) [[unlikely]] return NvVbiosTableStatus::Absent;
  NvVbiosPmuApp a;
  a.descriptor = descriptor;
  const TableReader r(rom, descriptor);
  if (!r.u32(0x08, &a.init_address) || !r.u32(0x0c, &a.args_address) || !r.u32(0x10, &a.imem_base) || !r.u32(0x18, &a.boot_start) ||
      !r.u32(0x1c, &a.boot_end) || !r.u32(0x20, &a.code_size) || !r.u32(0x24, &a.data_offset) || !r.u32(0x28, &a.data_dmem) ||
      !r.u32(0x2c, &a.data_size)) [[unlikely]] {
    return NvVbiosTableStatus::Truncated;
  }
  if (a.boot_end < a.boot_start) [[unlikely]] return NvVbiosTableStatus::Invalid;
  const uint64_t program = uint64_t{descriptor} + 0x30;
  const uint64_t boot_size = uint64_t{a.boot_end} - a.boot_start;
  const uint64_t boot_imem = uint64_t{a.imem_base} + a.boot_start;
  if (boot_imem + boot_size > 0xffffffffu) [[unlikely]] return NvVbiosTableStatus::Invalid;
  if (!rom.view(program, boot_size, &a.boot) || !rom.view(program + boot_size, a.code_size, &a.code) ||
      !rom.view(program + a.data_offset, a.data_size, &a.data)) [[unlikely]] {
    return NvVbiosTableStatus::Truncated;
  }
  a.boot_imem = static_cast<uint32_t>(boot_imem);
  a.code_imem = static_cast<uint32_t>(boot_imem + boot_size);
  *out = a;
  return NvVbiosTableStatus::Ok;
}

const char* devinit_status_name(NvVbiosDevinitStatus status) {
  switch (status) {
    case NvVbiosDevinitStatus::Done: return "done";
    case NvVbiosDevinitStatus::NoInitTable: return "no BIT 'I' v1 init table";
    case NvVbiosDevinitStatus::NoApplication: return "no DEVINIT application";
    case NvVbiosDevinitStatus::ResetFailed: return "PMU reset failed";
    case NvVbiosDevinitStatus::Truncated: return "truncated";
    case NvVbiosDevinitStatus::Invalid: return "invalid";
    case NvVbiosDevinitStatus::Timeout: return "timed out";
  }
  return "?";
}

void pmu_imem_upload(driver::IRegisterSpace& bar0, uint32_t address, ConstByteView bytes, bool secure) {
  bar0.write32(kPmuImemCtl, (secure ? 0x11000000u : 0x01000000u) | address);
  const uint64_t padded = (bytes.size() + (kBlock - 1)) & ~uint64_t{kBlock - 1};
  for (uint64_t i = 0; i < padded; i += 4) {
    if ((i & 0xff) == 0) bar0.write32(kPmuImemTag, static_cast<uint32_t>((address + i) >> 8));
    bar0.write32(kPmuImemData, word_at(bytes, i));
  }
}

void pmu_dmem_upload(driver::IRegisterSpace& bar0, uint32_t address, ConstByteView bytes) {
  bar0.write32(kPmuDmemCtl, 0x01000000u | address);
  for (uint64_t i = 0; i < bytes.size(); i += 4) bar0.write32(kPmuDmemData, word_at(bytes, i));
}

namespace {

uint32_t pmu_dmem_read(driver::IRegisterSpace& bar0, uint32_t address) {
  bar0.write32(kPmuDmemCtl, address);
  return bar0.read32(kPmuDmemData);
}

NvVbiosDevinitStatus load_app(driver::IRegisterSpace& bar0, INvVbiosFalconControl& falcon, const NvVbiosPmuApp& app) {
  if (!falcon.reset_pmu()) [[unlikely]] return NvVbiosDevinitStatus::ResetFailed;
  pmu_imem_upload(bar0, app.boot_imem, app.boot, false);
  pmu_imem_upload(bar0, app.code_imem, app.code, true);
  pmu_dmem_upload(bar0, app.data_dmem, app.data);
  return NvVbiosDevinitStatus::Done;
}

void start_app(driver::IRegisterSpace& bar0, const NvVbiosPmuApp& app) {
  bar0.write32(kPmuBootVector, app.init_address);
  bar0.write32(kPmuDmaCtl, 0);
  bar0.write32(kPmuCpuCtl, 2);
}

NvVbiosDevinitStatus table_status(NvVbiosTableStatus status) {
  switch (status) {
    case NvVbiosTableStatus::Ok: return NvVbiosDevinitStatus::Done;
    case NvVbiosTableStatus::Absent: return NvVbiosDevinitStatus::NoApplication;
    case NvVbiosTableStatus::Truncated: return NvVbiosDevinitStatus::Truncated;
    default: return NvVbiosDevinitStatus::Invalid;
  }
}

}  // namespace

NvVbiosDevinitResult run_pmu_devinit(const NvVbiosRom& rom, const NvVbiosInitTable& init, const NvVbiosFalconTable& falcons,
                                     driver::IRegisterSpace& bar0, driver::ITimeSource& time, INvVbiosFalconControl& falcon,
                                     bool start_pre_os) {
  NvVbiosDevinitResult result;
  if (!init.has_pmu_images || !init.devinit_image.present || !init.devinit_image_size.present || !init.boot_scripts.present ||
      !init.boot_scripts_size.present) [[unlikely]] {
    result.status = NvVbiosDevinitStatus::NoInitTable;
    return result;
  }
  NvVbiosFalconApp entry;
  NvVbiosPmuApp app;
  NvVbiosTableStatus status = find_falcon_app(rom, falcons, kFalconAppDevinit, &entry);
  if (status == NvVbiosTableStatus::Ok) status = read_pmu_app(rom, entry.descriptor, &app);
  if (status != NvVbiosTableStatus::Ok) [[unlikely]] {
    result.status = table_status(status);
    return result;
  }
  ConstByteView tables, scripts;
  if (!rom.view(init.devinit_image.value, init.devinit_image_size.value, &tables) ||
      !rom.view(init.boot_scripts.value, init.boot_scripts_size.value, &scripts)) [[unlikely]] {
    result.status = NvVbiosDevinitStatus::Truncated;
    return result;
  }

  result.status = load_app(bar0, falcon, app);
  if (result.status != NvVbiosDevinitStatus::Done) [[unlikely]] return result;
  // The argument block: its pointer at args + 8, then one slot per offset.
  const uint32_t args = pmu_dmem_read(bar0, app.args_address + 8);
  result.opcode_tables_dmem = pmu_dmem_read(bar0, args + 0x08);
  pmu_dmem_upload(bar0, result.opcode_tables_dmem, tables);
  result.boot_scripts_dmem = pmu_dmem_read(bar0, args + 0x10);
  pmu_dmem_upload(bar0, result.boot_scripts_dmem, scripts);

  bar0.write32(kPmuMailbox, 0x00005000);
  start_app(bar0, app);
  if (!bar0.poll32(kPmuMailbox, kPmuDevinitDone, kPmuDevinitDone, time, kPmuDevinitTimeoutUs, kPmuPollIntervalUs)) [[unlikely]] {
    // Do not leave a devinit program that never finished running on the PMU: reset the falcon again (its result does not change the
    // status: the run has failed either way).
    (void)falcon.reset_pmu();
    result.status = NvVbiosDevinitStatus::Timeout;
    return result;
  }

  if (start_pre_os) {
    NvVbiosFalconApp pre_entry;
    NvVbiosPmuApp pre_os;
    NvVbiosTableStatus pre_status = find_falcon_app(rom, falcons, kFalconAppPreOs, &pre_entry);
    if (pre_status == NvVbiosTableStatus::Ok) pre_status = read_pmu_app(rom, pre_entry.descriptor, &pre_os);
    if (pre_status == NvVbiosTableStatus::Ok) {
      result.status = load_app(bar0, falcon, pre_os);
      if (result.status != NvVbiosDevinitStatus::Done) [[unlikely]] return result;
      start_app(bar0, pre_os);
      result.pre_os_started = true;
    } else if (pre_status != NvVbiosTableStatus::Absent) [[unlikely]] {
      result.status = table_status(pre_status);
      return result;
    }
  }
  result.status = NvVbiosDevinitStatus::Done;
  return result;
}

// --- FWSEC -------------------------------------------------------------------------------------------------------------------------------

bool fwsec_debug_mode(driver::IRegisterSpace& bar0, uint16_t chipset) {
  if (!chip_is_turing_or_later(chipset)) return false;
  const uint32_t fuse = bar0.read32(chip_is_ampere_or_later(chipset) ? kFuseGspDebugDisGa100 : kFuseGspDebugDisTu10x);
  return (fuse & 0x1) == 0;
}

NvVbiosTableStatus find_fwsec_app(const NvVbiosRom& rom, const NvVbiosFalconTable& table, bool debug_mode, NvVbiosFalconApp* out) {
  const uint8_t signed_type = debug_mode ? kFalconAppFwsecDebug : kFalconAppFwsecProduction;
  for (uint32_t i = 0; i < table.entry_count; ++i) {
    NvVbiosFalconApp a;
    const NvVbiosTableStatus status = read_falcon_app(rom, table, static_cast<uint8_t>(i), &a);
    if (status != NvVbiosTableStatus::Ok) [[unlikely]] return status;
    if (a.type == kFalconAppFwsecLic || a.type == signed_type) {
      if (rom.fwsec_address() != 0 && a.descriptor < rom.image0_size()) [[unlikely]] return NvVbiosTableStatus::Invalid;
      *out = a;
      return NvVbiosTableStatus::Ok;
    }
  }
  return NvVbiosTableStatus::Absent;
}

NvVbiosTableStatus parse_fwsec_descriptor(const NvVbiosRom& rom, uint32_t address, NvVbiosFwsecDescriptor* out) {
  NvVbiosFwsecDescriptor d;
  d.address = address;
  const TableReader r(rom, address);
  if (!r.u32(0, &d.header)) [[unlikely]] return NvVbiosTableStatus::Truncated;
  if ((d.header & 0x1) == 0) [[unlikely]] return NvVbiosTableStatus::Invalid;   // the version field is not valid
  d.version = static_cast<uint8_t>(d.header >> 8);
  d.encrypted = (d.header & 0x4) != 0;
  d.size = d.header >> 16;
  if (d.version == 2) {
    if (d.size < kFwsecV2Bytes) [[unlikely]] return NvVbiosTableStatus::Invalid;
    uint32_t f[15] = {};
    for (uint32_t i = 1; i < 15; ++i) {
      if (!r.u32(4 * i, &f[i])) [[unlikely]] return NvVbiosTableStatus::Truncated;
    }
    d.stored_size = f[1];
    d.uncompressed_size = f[2];
    d.virtual_entry = f[3];
    d.interface_offset = f[4];
    d.imem_phys_base = f[5];
    d.imem_load_size = f[6];
    d.imem_virt_base = f[7];
    d.imem_sec_base = f[8];
    d.imem_sec_size = f[9];
    d.dmem_offset = f[10];
    d.dmem_phys_base = f[11];
    d.dmem_load_size = f[12];
    d.alt_imem_load_size = f[13];
    d.alt_dmem_load_size = f[14];
  } else if (d.version == 3) {
    if (d.size < kFwsecV3Bytes) [[unlikely]] return NvVbiosTableStatus::Invalid;
    if (!r.u32(0x04, &d.stored_size) || !r.u32(0x08, &d.pkc_data_offset) || !r.u32(0x0c, &d.interface_offset) ||
        !r.u32(0x10, &d.imem_phys_base) || !r.u32(0x14, &d.imem_load_size) || !r.u32(0x18, &d.imem_virt_base) ||
        !r.u32(0x1c, &d.dmem_phys_base) || !r.u32(0x20, &d.dmem_load_size) || !r.u16(0x24, &d.engine_id_mask) ||
        !r.u8(0x26, &d.ucode_id) || !r.u8(0x27, &d.signature_count) || !r.u16(0x28, &d.signature_versions)) [[unlikely]] {
      return NvVbiosTableStatus::Truncated;
    }
    // Open RM: the signatures fill the descriptor after its fixed part.
    if (uint64_t{d.signature_count} * kFwsecSignatureBytes > d.size - kFwsecV3Bytes) [[unlikely]] return NvVbiosTableStatus::Invalid;
  } else {
    return NvVbiosTableStatus::UnknownVersion;
  }
  *out = d;
  return NvVbiosTableStatus::Ok;
}

NvVbiosTableStatus fwsec_load_layout(const NvVbiosRom& rom, const NvVbiosFwsecDescriptor& d, NvVbiosFwsecLoad* out) {
  NvVbiosFwsecLoad l;
  uint64_t image_bytes = 0;
  if (d.version == 2) {
    if (d.imem_sec_size > d.imem_load_size) [[unlikely]] return NvVbiosTableStatus::Invalid;
    l.imem = {0, d.imem_load_size - d.imem_sec_size, d.imem_phys_base};
    if (d.imem_sec_size != 0) {
      // The image maps IMEM virtual addresses from IMEMVirtBase on: the secure part sits at its virtual offset, loaded to
      // IMEMSecBase - IMEMVirtBase + IMEMPhysBase (open RM).
      if (d.imem_sec_base < d.imem_virt_base) [[unlikely]] return NvVbiosTableStatus::Invalid;
      const uint64_t offset = uint64_t{d.imem_sec_base} - d.imem_virt_base;
      const uint64_t destination = offset + d.imem_phys_base;
      if (offset + d.imem_sec_size > d.imem_load_size || destination > 0xffffffffu) [[unlikely]] return NvVbiosTableStatus::Invalid;
      l.imem_secure = {static_cast<uint32_t>(offset), d.imem_sec_size, static_cast<uint32_t>(destination)};
      if (!round_up_256_checked(d.imem_sec_size, &l.imem_secure_padded)) [[unlikely]] return NvVbiosTableStatus::Invalid;
    }
    l.dmem = {d.dmem_offset, d.dmem_load_size, d.dmem_phys_base};
    l.dmem_padded = d.dmem_load_size;
    l.boot_address = d.virtual_entry;
    image_bytes = uint64_t{d.imem_load_size};
    if (uint64_t{d.dmem_offset} + d.dmem_load_size > image_bytes) image_bytes = uint64_t{d.dmem_offset} + d.dmem_load_size;
  } else {
    l.imem = {0, d.imem_load_size, d.imem_phys_base};
    l.dmem = {d.imem_load_size, d.dmem_load_size, d.dmem_phys_base};
    if (!round_up_256_checked(d.dmem_load_size, &l.dmem_padded)) [[unlikely]] return NvVbiosTableStatus::Invalid;
    l.boot_address = 0;
    image_bytes = uint64_t{d.imem_load_size} + d.dmem_load_size;
    if (image_bytes > d.stored_size) [[unlikely]] return NvVbiosTableStatus::Invalid;
  }
  if (d.interface_offset >= d.dmem_load_size) [[unlikely]] return NvVbiosTableStatus::Invalid;
  l.interface_offset = d.interface_offset;
  if (!rom.view(uint64_t{d.address} + d.size, image_bytes, &l.image)) [[unlikely]] return NvVbiosTableStatus::Truncated;
  *out = l;
  return NvVbiosTableStatus::Ok;
}

NvVbiosTableStatus fwsec_signature(const NvVbiosRom& rom, const NvVbiosFwsecDescriptor& d, uint32_t fuse_version, uint32_t* index,
                                   ConstByteView* signature) {
  if (d.version != 3 || d.signature_count == 0) return NvVbiosTableStatus::Absent;
  if (fuse_version >= 16 || (d.signature_versions & (1u << fuse_version)) == 0) [[unlikely]] return NvVbiosTableStatus::Invalid;
  // The number of set bits below `fuse_version` (a 16-bit mask: a plain loop, so that no popcount library call is needed).
  uint32_t i = 0;
  for (uint32_t below = d.signature_versions & ((1u << fuse_version) - 1); below != 0; below &= below - 1) ++i;
  if (i >= d.signature_count) [[unlikely]] return NvVbiosTableStatus::Invalid;
  if (!rom.view(uint64_t{d.address} + kFwsecV3Bytes + uint64_t{i} * kFwsecSignatureBytes, kFwsecSignatureBytes, signature)) [[unlikely]] {
    return NvVbiosTableStatus::Truncated;
  }
  *index = i;
  return NvVbiosTableStatus::Ok;
}

NvVbiosTableStatus prepare_fwsec_dmem(const NvVbiosRom& rom, const NvVbiosFwsecDescriptor& d, const NvVbiosFwsecLoad& load,
                                      uint32_t fuse_version, uint32_t command, uint64_t frts_offset, uint64_t frts_bytes, ByteView dmem,
                                      NvVbiosFwsecDmem* out) {
  if (command != kFwsecCommandFrts && command != kFwsecCommandSb) [[unlikely]] return NvVbiosTableStatus::Invalid;
  NvVbiosFwsecDmem r;
  ConstByteView part;
  ByteView target;
  if (!load.image.try_subview(load.dmem.image_offset, load.dmem.bytes, &part)) [[unlikely]] return NvVbiosTableStatus::Truncated;
  if (!dmem.try_subview(0, load.dmem_padded, &target)) [[unlikely]] return NvVbiosTableStatus::Invalid;
  target.fill(0);
  if (!target.first(part.size()).copy_from(part)) [[unlikely]] return NvVbiosTableStatus::Invalid;
  r.bytes = load.dmem_padded;
  const ConstByteView image(target.data(), target.size());

  uint32_t index = 0;
  ConstByteView signature;
  const NvVbiosTableStatus sig = fwsec_signature(rom, d, fuse_version, &index, &signature);
  if (sig == NvVbiosTableStatus::Ok) {
    ByteView slot;
    if (!target.try_subview(d.pkc_data_offset, kFwsecSignatureBytes, &slot) || !slot.copy_from(signature)) [[unlikely]] {
      return NvVbiosTableStatus::Invalid;
    }
    r.signature_patched = true;
    r.signature_index = index;
  } else if (sig != NvVbiosTableStatus::Absent) [[unlikely]] {
    return sig;
  }

  // Application interface table: version 1, at least 2 entries (open RM), entries {u32 id, u32 dmem offset}.
  ConstByteView header;
  if (!image.try_subview(load.interface_offset, 4, &header)) [[unlikely]] return NvVbiosTableStatus::Invalid;
  const uint8_t version = header[0], header_size = header[1], entry_size = header[2], entry_count = header[3];
  if (version != 1 || header_size < 4 || entry_size < 8 || entry_count < 2) [[unlikely]] return NvVbiosTableStatus::Invalid;
  bool found = false;
  for (uint32_t i = 0; i < entry_count && !found; ++i) {
    const uint64_t at = uint64_t{load.interface_offset} + header_size + uint64_t{i} * entry_size;
    uint32_t id = 0, offset = 0;
    if (!try_le32(image, at, &id) || !try_le32(image, at + 4, &offset)) [[unlikely]] return NvVbiosTableStatus::Invalid;
    if (id == kFwsecMapperId) {
      r.mapper_offset = offset;
      found = true;
    }
  }
  if (!found) [[unlikely]] return NvVbiosTableStatus::Invalid;

  // DMEM mapper (version 3 layout): command-in buffer at +8/+12, init command at +44.
  if (!try_le32(image, uint64_t{r.mapper_offset} + 8, &r.command_in_offset) ||
      !try_le32(image, uint64_t{r.mapper_offset} + 12, &r.command_in_size)) [[unlikely]] {
    return NvVbiosTableStatus::Invalid;
  }
  const uint32_t needed = command == kFwsecCommandFrts ? 44u : 24u;
  ByteView buffer;
  if (r.command_in_size < needed || !target.try_subview(r.command_in_offset, needed, &buffer)) [[unlikely]] {
    return NvVbiosTableStatus::Invalid;
  }
  if (command == kFwsecCommandFrts) {
    if (frts_bytes == 0 || ((frts_offset | frts_bytes) & 0xfff) != 0 || (frts_offset >> 12) > 0xffffffffu ||
        (frts_bytes >> 12) > 0xffffffffu) [[unlikely]] {
      return NvVbiosTableStatus::Invalid;
    }
  }
  if (!try_put32(target, uint64_t{r.mapper_offset} + 44, command)) [[unlikely]] return NvVbiosTableStatus::Invalid;
  // read_vbios: ver 1, hdr 24, addr u64 0, size 0, flags 2.
  const uint32_t read_vbios[6] = {1, 24, 0, 0, 0, 2};
  for (uint32_t i = 0; i < 6; ++i) (void)try_put32(buffer, 4 * i, read_vbios[i]);
  if (command == kFwsecCommandFrts) {
    // frts_region: ver 1, hdr 20, addr and size in 4 KiB pages, type 2 (framebuffer).
    const uint32_t region[5] = {1, 20, static_cast<uint32_t>(frts_offset >> 12), static_cast<uint32_t>(frts_bytes >> 12), 2};
    for (uint32_t i = 0; i < 5; ++i) (void)try_put32(buffer, 24 + 4 * i, region[i]);
  }
  *out = r;
  return NvVbiosTableStatus::Ok;
}

// --- After FWSEC -------------------------------------------------------------------------------------------------------------------------

const char* fwsec_check_name(NvVbiosFwsecCheck check) {
  switch (check) {
    case NvVbiosFwsecCheck::Ok: return "ok";
    case NvVbiosFwsecCheck::CommandError: return "command error";
    case NvVbiosFwsecCheck::NoWpr2: return "no WPR2";
    case NvVbiosFwsecCheck::Wpr2Mismatch: return "WPR2 not at the FRTS address";
    case NvVbiosFwsecCheck::BootIncomplete: return "GPU firmware boot not complete";
  }
  return "?";
}

NvVbiosFwsecStatus check_fwsec_frts(driver::IRegisterSpace& bar0, uint64_t frts_offset) {
  NvVbiosFwsecStatus s;
  s.error = static_cast<uint16_t>(bar0.read32(kSwScratch + 0x0e * 4) >> 16);
  if (s.error != 0) {
    s.check = NvVbiosFwsecCheck::CommandError;
    return s;
  }
  s.wpr2_low = uint64_t{bar0.read32(kWpr2Low) >> 4} << 12;
  s.wpr2_high = uint64_t{bar0.read32(kWpr2High) >> 4} << 12;
  if (s.wpr2_high == 0) s.check = NvVbiosFwsecCheck::NoWpr2;
  else if (s.wpr2_low != (frts_offset & ~uint64_t{0xfff})) s.check = NvVbiosFwsecCheck::Wpr2Mismatch;
  return s;
}

NvVbiosFwsecStatus check_fwsec_sb(driver::IRegisterSpace& bar0) {
  NvVbiosFwsecStatus s;
  s.error = static_cast<uint16_t>(bar0.read32(kSwScratch + 0x15 * 4) & 0xffff);
  if (s.error != 0) s.check = NvVbiosFwsecCheck::CommandError;
  else if ((bar0.read32(0x118234) & 0xff) != 0xff) s.check = NvVbiosFwsecCheck::BootIncomplete;
  return s;
}

}  // namespace nv_vbios
}  // namespace hardware
