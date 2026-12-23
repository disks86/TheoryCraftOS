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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/GspRm/NvGspFirmware.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/GspRm/NvGspLayouts.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/GspRm/NvGspRegisters.hpp"
#include "Utility/ByteStream.hpp"
#include "Utility/Crc32.hpp"

namespace hardware::nv_gsp {
namespace {

using E = NvGspFirmwareError;

// Little-endian reads at an absolute offset of a view; false when the value does not lie inside.
bool le16_at(ConstByteView view, uint64_t offset, uint16_t* out) {
  ByteReader reader(view);
  if (!reader.seek(offset)) [[unlikely]] return false;
  *out = reader.le16();
  return reader.ok();
}
bool le32_at(ConstByteView view, uint64_t offset, uint32_t* out) {
  ByteReader reader(view);
  if (!reader.seek(offset)) [[unlikely]] return false;
  *out = reader.le32();
  return reader.ok();
}

// The region [offset, offset + bytes) of `view`, false when it does not lie inside (no wrap-around).
bool slice(ConstByteView view, uint64_t offset, uint64_t bytes, ConstByteView* out) {
  if (offset > view.size() || bytes > view.size() - offset) [[unlikely]] return false;
  *out = view.subview(offset, bytes);
  return true;
}

// The NUL-terminated name at `offset` of a string table, as a view without the terminator; false when no terminator follows inside the table.
bool string_at(ConstByteView table, uint64_t offset, StringView* out) {
  if (offset >= table.size()) [[unlikely]] return false;
  for (uint64_t end = offset; end < table.size(); ++end) {
    if (table[end] == 0) {
      *out = StringView(table.subview(offset, end - offset));
      return true;
    }
  }
  return false;
}

constexpr uint8_t kElfMagic[4] = {0x7f, 'E', 'L', 'F'};
constexpr uint32_t kShtProgbits = 1, kShtStrtab = 3, kShtNote = 7, kShtNobits = 8;

bool elf_ident_ok(ConstByteView file, uint8_t elf_class) {
  if (file.size() < 16) return false;
  for (uint32_t i = 0; i < 4; ++i) {
    if (file[i] != kElfMagic[i]) return false;
  }
  return file[4] == elf_class && file[5] == 1;   // class, little-endian
}

// One section of an ELF file as the parsers below need it.
struct Section {
  StringView name;
  uint32_t type = 0, info = 0;
  uint64_t flags = 0, offset = 0, size = 0;
  ConstByteView bytes;   // empty for NOBITS
};

// The section table of an ELF64 file: up to kMax sections with their names resolved and their contents checked to lie inside the file.
struct Elf64Sections {
  static constexpr uint32_t kMax = 64;
  Section sections[kMax];
  uint32_t count = 0;

  const Section* find(StringView name) const {
    for (uint32_t i = 0; i < count; ++i) {
      if (sections[i].name.equals(name)) return &sections[i];
    }
    return nullptr;
  }
};

E read_elf64_sections(ConstByteView file, Elf64Sections* out) {
  if (file.size() < 64) [[unlikely]] return E::Truncated;
  if (!elf_ident_ok(file, 2)) [[unlikely]] return E::BadMagic;
  ByteReader header(file);
  (void)header.seek(16);
  const uint16_t type = header.le16(), machine = header.le16();
  (void)header.le32();   // e_version
  (void)header.le64();   // e_entry
  (void)header.le64();   // e_phoff
  const uint64_t shoff = header.le64();
  (void)header.le32();   // e_flags
  (void)header.le16();   // e_ehsize
  (void)header.le16();   // e_phentsize
  (void)header.le16();   // e_phnum
  const uint16_t shentsize = header.le16(), shnum = header.le16(), shstrndx = header.le16();
  if (!header.ok()) [[unlikely]] return E::Truncated;
  // 8.4.1: relocatable, RISC-V (243), a section table of 64-byte entries.
  if (type != 1 || machine != 243 || shentsize != 64 || shnum == 0 || shnum > Elf64Sections::kMax || shstrndx >= shnum) [[unlikely]] return E::BadHeader;
  ConstByteView table;
  if (!slice(file, shoff, uint64_t{shnum} * 64, &table)) [[unlikely]] return E::Truncated;
  struct Raw {
    uint32_t name, type, info;
    uint64_t flags, offset, size;
  };
  Raw raw[Elf64Sections::kMax];
  for (uint32_t i = 0; i < shnum; ++i) {
    ByteReader entry(table.subview(uint64_t{i} * 64, 64));
    raw[i].name = entry.le32();
    raw[i].type = entry.le32();
    raw[i].flags = entry.le64();
    (void)entry.le64();   // sh_addr
    raw[i].offset = entry.le64();
    raw[i].size = entry.le64();
    (void)entry.le32();   // sh_link
    raw[i].info = entry.le32();
  }
  ConstByteView strings;
  if (raw[shstrndx].type != kShtStrtab || !slice(file, raw[shstrndx].offset, raw[shstrndx].size, &strings)) [[unlikely]] return E::BadHeader;
  for (uint32_t i = 0; i < shnum; ++i) {
    Section& section = out->sections[i];
    section = Section{};
    section.type = raw[i].type;
    section.info = raw[i].info;
    section.flags = raw[i].flags;
    section.offset = raw[i].offset;
    section.size = raw[i].size;
    if (i == 0) continue;   // the null section
    if (!string_at(strings, raw[i].name, &section.name)) [[unlikely]] return E::BadHeader;
    if (section.type != kShtNobits && !slice(file, section.offset, section.size, &section.bytes)) [[unlikely]] return E::Truncated;
  }
  out->count = shnum;
  return E::None;
}

}  // namespace

const char* nv_gsp_firmware_error_name(NvGspFirmwareError error) {
  switch (error) {
    case E::None: return "ok";
    case E::Truncated: return "truncated";
    case E::BadMagic: return "bad magic";
    case E::BadHeader: return "bad header";
    case E::MissingSection: return "missing section";
    case E::VersionMismatch: return "firmware version mismatch";
    case E::BadCrc: return "bad CRC";
    case E::NoSignature: return "no matching signature";
    case E::OutOfMemory: return "out of memory";
  }
  return "unknown";
}

// --- nvfw_bin_hdr

NvGspFirmwareError nv_gsp_parse_bin_header(ConstByteView file, NvGspBinHeader* out) {
  *out = NvGspBinHeader{};
  ByteReader reader(file);
  const uint32_t magic = reader.le32();
  out->version = reader.le32();
  out->size = reader.le32();
  out->header_offset = reader.le32();
  out->data_offset = reader.le32();
  out->data_size = reader.le32();
  if (!reader.ok()) [[unlikely]] return E::Truncated;
  if (magic != NvGspBinHeader::kMagic) [[unlikely]] return E::BadMagic;
  if (out->header_offset < NvGspBinHeader::kBytes || out->header_offset >= file.size()) [[unlikely]] return E::Truncated;
  if (!slice(file, out->data_offset, out->data_size, &out->data)) [[unlikely]] return E::Truncated;
  out->header = file.subview(out->header_offset);
  return E::None;
}

// --- gsp-<ver>.bin

NvGspFirmwareError nv_gsp_parse_rm_image(ConstByteView file, const NvGspChip& chip, NvGspVersion version, NvGspRmImage* out) {
  *out = NvGspRmImage{};
  Elf64Sections sections;
  const E error = read_elf64_sections(file, &sections);
  if (error != E::None) [[unlikely]] return error;

  const Section* image = sections.find(".fwimage");
  if (!image || image->type != kShtProgbits || image->bytes.empty()) [[unlikely]] return E::MissingSection;
  const Section* fwversion = sections.find(".fwversion");
  if (!fwversion) [[unlikely]] return E::MissingSection;
  // 8.4.1: exactly the version string and its terminator.
  const StringView want = nv_gsp_version_text(version);
  if (fwversion->bytes.size() != want.size() + 1 || fwversion->bytes[want.size()] != 0 || !StringView(fwversion->bytes.first(want.size())).equals(want)) [[unlikely]] {
    return E::VersionMismatch;
  }
  const Section* signature = sections.find(chip.signature_section());
  if (!signature || signature->bytes.empty()) [[unlikely]] return E::MissingSection;
  out->image = image->bytes;
  out->signature = signature->bytes;
  if (const char* cc = chip.cc_signature_section()) {
    if (const Section* cc_signature = sections.find(cc)) out->cc_signature = cc_signature->bytes;
  }
  if (const Section* note = sections.find(".note.gnu.build-id")) {
    // name size 4, descriptor size 20, type 3 (NT_GNU_BUILD_ID), "GNU\0", then the ID.
    ByteReader reader(note->bytes);
    const uint32_t name_size = reader.le32(), descriptor_size = reader.le32(), type = reader.le32();
    const ConstByteView name = reader.take(4);
    const ConstByteView id = reader.take(20);
    constexpr uint8_t kGnu[4] = {'G', 'N', 'U', 0};
    if (note->type != kShtNote || !reader.ok() || name_size != 4 || descriptor_size != 20 || type != 3 || !name.equals(ConstByteView(kGnu))) [[unlikely]] {
      return E::BadHeader;
    }
    out->build_id = id;
  }
  return E::None;
}

// --- bootloader-<ver>.bin

NvGspFirmwareError nv_gsp_parse_bootloader(ConstByteView file, NvGspBootloader* out) {
  *out = NvGspBootloader{};
  NvGspBinHeader bin;
  const E error = nv_gsp_parse_bin_header(file, &bin);
  if (error != E::None) [[unlikely]] return error;
  namespace D = r535::RM_RISCV_UCODE_DESC;
  if (bin.header.size() < D::kBytes) [[unlikely]] return E::Truncated;
  const ConstByteView desc = bin.header.first(D::kBytes);
  bool ok = le32_at(desc, D::kAppVersion, &out->app_version);
  ok = ok && le32_at(desc, D::kManifestOffset, &out->manifest_offset) && le32_at(desc, D::kManifestSize, &out->manifest_size);
  ok = ok && le32_at(desc, D::kMonitorCodeOffset, &out->monitor_code_offset) && le32_at(desc, D::kMonitorCodeSize, &out->monitor_code_size);
  ok = ok && le32_at(desc, D::kMonitorDataOffset, &out->monitor_data_offset) && le32_at(desc, D::kMonitorDataSize, &out->monitor_data_size);
  if (!ok) [[unlikely]] return E::Truncated;
  if (bin.data.empty()) [[unlikely]] return E::BadHeader;
  // The three offsets go into the WPR metadata as offsets inside the bootloader image (8.5.2): they must point into it.
  ConstByteView unused;
  if (!slice(bin.data, out->monitor_code_offset, out->monitor_code_size, &unused) || !slice(bin.data, out->monitor_data_offset, out->monitor_data_size, &unused) ||
      !slice(bin.data, out->manifest_offset, out->manifest_size, &unused)) [[unlikely]] {
    return E::BadHeader;
  }
  out->image = bin.data;
  return E::None;
}

// --- heavy-secure images

NvGspFirmwareError nv_gsp_parse_hs_image(ConstByteView file, NvGspHsImage* out) {
  *out = NvGspHsImage{};
  NvGspBinHeader bin;
  E error = nv_gsp_parse_bin_header(file, &bin);
  if (error != E::None) [[unlikely]] return error;
  // hs_header_v2: nine u32.
  ByteReader header(bin.header);
  const uint32_t sig_prod_offset = header.le32(), sig_prod_size = header.le32(), patch_loc = header.le32(), patch_sig = header.le32();
  const uint32_t meta_offset = header.le32(), meta_size = header.le32(), num_sig = header.le32(), load_offset = header.le32(), load_size = header.le32();
  if (!header.ok()) [[unlikely]] return E::Truncated;
  // patch_loc, patch_sig and num_sig are file offsets of u32 values.
  uint32_t location = 0, signature_start = 0, count = 0;
  if (!le32_at(file, patch_loc, &location) || !le32_at(file, patch_sig, &signature_start) || !le32_at(file, num_sig, &count)) [[unlikely]] return E::Truncated;
  if (count == 0 || sig_prod_size == 0 || sig_prod_size % count != 0) [[unlikely]] return E::BadHeader;
  if (!slice(file, uint64_t{sig_prod_offset} + signature_start, sig_prod_size, &out->signatures)) [[unlikely]] return E::Truncated;
  out->signature_count = count;
  out->signature_bytes = sig_prod_size / count;
  out->patch_location = location;

  // hs_load_header_v2: os code offset/size, os data offset/size, num_apps, then num_apps records of four u32.
  ConstByteView load;
  if (!slice(file, load_offset, load_size, &load)) [[unlikely]] return E::Truncated;
  ByteReader loader(load);
  out->os_code_offset = loader.le32();
  out->os_code_size = loader.le32();
  out->os_data_offset = loader.le32();
  out->os_data_size = loader.le32();
  out->app_count = loader.le32();
  out->app0_offset = loader.le32();
  out->app0_size = loader.le32();
  out->app0_data_offset = loader.le32();
  out->app0_data_size = loader.le32();
  if (!loader.ok()) [[unlikely]] return E::Truncated;
  if (out->app_count == 0 || uint64_t{out->app_count} * 16 > load.size() - 20) [[unlikely]] return E::BadHeader;

  // The image and the regions the load layout takes from it.
  out->image = bin.data;
  ConstByteView unused;
  if (!slice(out->image, out->os_data_offset, out->os_data_size, &unused) || !slice(out->image, 0, out->os_code_size, &unused) ||
      !slice(out->image, out->app0_offset, out->app0_size, &unused) || !slice(out->image, out->os_code_size, out->app0_size, &unused)) [[unlikely]] {
    return E::BadHeader;
  }
  // The signature lands inside the DMEM image.
  if (location < out->os_data_offset || location - out->os_data_offset > out->os_data_size ||
      out->signature_bytes > out->os_data_size - (location - out->os_data_offset)) [[unlikely]] {
    return E::BadHeader;
  }
  if (meta_size != 0) {
    ConstByteView meta;
    if (meta_size < 12 || !slice(file, meta_offset, meta_size, &meta)) [[unlikely]] return E::Truncated;
    ByteReader m(meta);
    out->fuse_version = m.le32();
    out->engine_mask = m.le32();
    out->ucode_id = m.le32();
    out->has_metadata = true;
  }
  return E::None;
}

uint32_t nv_gsp_fuse_version(uint32_t fuse_register) {
  const uint32_t value = fuse_register & 0xffffu;
  return value == 0 ? 0 : 32 - static_cast<uint32_t>(__builtin_clz(value));
}

uint32_t nv_gsp_fuse_register(uint32_t engine_mask, uint32_t ucode_id) {
  if (ucode_id < 1 || ucode_id > 16) [[unlikely]] return 0;
  const uint32_t index = 4 * (ucode_id - 1);
  if (engine_mask & 1u) return reg::kFuseSec2Ucode1Version + index;           // bit 0 SEC2
  if (engine_mask & (1u << 2)) return reg::kFuseNvdecUcode1Version + index;   // bit 2 NVDEC
  if (engine_mask & (1u << 10)) return reg::kFuseGspUcode1Version + index;    // bit 10 GSP
  return 0;
}

bool nv_gsp_hs_signature_index(const NvGspHsImage& image, bool by_fuse, uint32_t fuse_register, uint32_t* index) {
  if (image.signature_count == 0) [[unlikely]] return false;
  if (!by_fuse) {
    *index = 0;
    return true;
  }
  const uint32_t fuse = nv_gsp_fuse_version(fuse_register);
  if (fuse == 0) {
    *index = image.signature_count - 1;
    return true;
  }
  if (fuse > image.fuse_version) [[unlikely]] return false;   // the image is older than the fuse
  const uint32_t chosen = image.fuse_version - fuse;
  if (chosen >= image.signature_count) [[unlikely]] return false;
  *index = chosen;
  return true;
}

NvGspFirmwareError nv_gsp_prepare_hs_load(const NvGspHsImage& image, uint32_t index, bool brom_layout, ByteBuffer& patched, NvGspFalconLoad* out) {
  *out = NvGspFalconLoad{};
  if (index >= image.signature_count) [[unlikely]] return E::NoSignature;
  if (brom_layout && !image.has_metadata) [[unlikely]] return E::BadHeader;
  patched.clear();
  if (!patched.append(image.image)) [[unlikely]] return E::OutOfMemory;
  // The image may come from a caller rather than the parser, so every region is checked again here.
  ByteView signature_slot;
  ConstByteView signature;
  if (!patched.writable_view().try_subview(image.patch_location, image.signature_bytes, &signature_slot) ||
      !image.signatures.try_subview(uint64_t{index} * image.signature_bytes, image.signature_bytes, &signature) || !signature_slot.copy_from(signature)) [[unlikely]] {
    return E::BadHeader;
  }
  const ConstByteView bytes = patched.view();
  if (!bytes.try_subview(image.os_data_offset, image.os_data_size, &out->dmem.bytes)) [[unlikely]] return E::BadHeader;
  out->dmem.target = 0;
  if (!brom_layout) {
    // Turing, GA100: non-secure OS code, then app 0 from the end of the OS code.
    ConstByteView os_code, app0;
    if (!bytes.try_subview(0, image.os_code_size, &os_code) || !bytes.try_subview(image.os_code_size, image.app0_size, &app0)) [[unlikely]] {
      return E::BadHeader;
    }
    out->imem[0] = {os_code, image.os_code_offset, false};
    out->imem[1] = {app0, image.app0_offset, true};
    out->imem_count = 2;
    out->boot_vector = image.os_code_offset;
  } else {
    // GA10x, AD10x: app 0 to IMEM 0, boot through the BROM with the PKC signature where it was patched.
    ConstByteView app0;
    if (!bytes.try_subview(image.app0_offset, image.app0_size, &app0) || image.patch_location < image.os_data_offset) [[unlikely]] return E::BadHeader;
    out->imem[0] = {app0, 0, true};
    out->imem_count = 1;
    out->boot_vector = image.app0_offset;
    out->brom = true;
    out->pkc_offset = image.patch_location - image.os_data_offset;
    out->engine_mask = image.engine_mask;
    out->ucode_id = image.ucode_id;
  }
  return E::None;
}

// --- generic falcon bootloader

NvGspFirmwareError nv_gsp_parse_generic_bootloader(ConstByteView file, NvGspGenericBootloader* out) {
  *out = NvGspGenericBootloader{};
  NvGspBinHeader bin;
  const E error = nv_gsp_parse_bin_header(file, &bin);
  if (error != E::None) [[unlikely]] return error;
  ByteReader desc(bin.header);
  out->start_tag = desc.le32();
  out->dmem_load_offset = desc.le32();
  const uint32_t code_offset = desc.le32(), code_size = desc.le32(), data_offset = desc.le32(), data_size = desc.le32();
  if (!desc.ok()) [[unlikely]] return E::Truncated;
  if (code_size == 0 || !slice(bin.data, code_offset, code_size, &out->code) || !slice(bin.data, data_offset, data_size, &out->data)) [[unlikely]] {
    return E::BadHeader;
  }
  // The code is loaded to end at 64 KiB of IMEM and its boot vector is start_tag << 8 (8.2.4): both must stay inside IMEM.
  if (code_size > 0x10000 || out->start_tag > 0xff) [[unlikely]] return E::BadHeader;
  return E::None;
}

// --- FMC

NvGspFirmwareError nv_gsp_parse_fmc(ConstByteView file, const NvGspChip& chip, NvGspFmcImage* out) {
  *out = NvGspFmcImage{};
  constexpr uint32_t kEhsize = 52, kShentsize = 40, kShnum = 6, kShstrndx = 1, kShoff = 52;
  constexpr uint32_t kTableEnd = kShoff + kShnum * kShentsize;
  constexpr uint32_t kStringsFlags = 0x20;          // SHF_STRINGS
  constexpr uint32_t kDataFlags = 0xfff00102;       // ALLOC | MASKOS | MASKPROC | OS_NONCONFORMING
  if (file.size() < kTableEnd) [[unlikely]] return E::Truncated;
  if (!elf_ident_ok(file, 1)) [[unlikely]] return E::BadMagic;
  uint16_t type = 0, machine = 0, ehsize = 0, shentsize = 0, shnum = 0, shstrndx = 0;
  uint32_t version = 0, shoff = 0;
  if (!le16_at(file, 16, &type) || !le16_at(file, 18, &machine) || !le32_at(file, 20, &version) || !le32_at(file, 32, &shoff) || !le16_at(file, 40, &ehsize) ||
      !le16_at(file, 46, &shentsize) || !le16_at(file, 48, &shnum) || !le16_at(file, 50, &shstrndx)) [[unlikely]] {
    return E::Truncated;
  }
  if (ehsize != kEhsize || shentsize != kShentsize || shnum != kShnum || shstrndx != kShstrndx || type != 0 || machine != 0 || version != 1 || shoff != kShoff) [[unlikely]] {
    return E::BadHeader;
  }
  Section sections[kShnum];
  uint32_t name_offsets[kShnum] = {};
  for (uint32_t i = 0; i < kShnum; ++i) {
    ByteReader entry(file.subview(kShoff + i * kShentsize, kShentsize));
    name_offsets[i] = entry.le32();
    sections[i].type = entry.le32();
    sections[i].flags = entry.le32();
    (void)entry.le32();   // sh_addr
    sections[i].offset = entry.le32();
    sections[i].size = entry.le32();
    (void)entry.le32();   // sh_link
    sections[i].info = entry.le32();
    if (i == 0) continue;
    if (sections[i].offset < kTableEnd || !slice(file, sections[i].offset, sections[i].size, &sections[i].bytes)) [[unlikely]] return E::Truncated;
    const bool strings = i == kShstrndx;
    if (strings ? (sections[i].type != kShtStrtab || sections[i].flags != kStringsFlags) : (sections[i].type != kShtProgbits || sections[i].flags != kDataFlags)) [[unlikely]] {
      return E::BadHeader;
    }
    if (sections[i].info != 0 && crc32(sections[i].bytes) != sections[i].info) [[unlikely]] return E::BadCrc;
  }
  const ConstByteView strings = sections[kShstrndx].bytes;
  ConstByteView* targets[4] = {&out->hash, &out->signature, &out->public_key, &out->image};
  constexpr const char* kNames[4] = {"hash", "signature", "publickey", "image"};
  for (uint32_t i = 2; i < kShnum; ++i) {
    StringView name;
    if (!string_at(strings, name_offsets[i], &name)) [[unlikely]] return E::BadHeader;
    for (uint32_t n = 0; n < 4; ++n) {
      if (name.equals(StringView(kNames[n]))) {
        if (!targets[n]->empty()) [[unlikely]] return E::BadHeader;   // a section named twice
        *targets[n] = sections[i].bytes;
      }
    }
  }
  if (out->hash.empty() || out->signature.empty() || out->public_key.empty() || out->image.empty()) [[unlikely]] return E::MissingSection;
  out->cot_version = chip.family == NvGspFamily::Gh100 ? 1 : 2;
  const uint64_t key_bytes = out->cot_version == 1 ? 384 : 97, signature_bytes = out->cot_version == 1 ? 384 : 96;
  if (out->hash.size() != 48 || out->public_key.size() != key_bytes || out->signature.size() != signature_bytes) [[unlikely]] return E::BadHeader;
  if (out->cot_version == 2 && out->public_key[0] != 0x04) [[unlikely]] return E::BadHeader;   // uncompressed P-384 point
  return E::None;
}

// --- TLV

bool NvGspTlv::find(uint32_t wanted, ConstByteView* out) const {
  for (uint32_t i = 0; i < count; ++i) {
    if (blocks[i].tag == wanted) {
      *out = blocks[i].value;
      return true;
    }
  }
  *out = ConstByteView();
  return false;
}

bool NvGspTlv::u32(uint32_t wanted, uint32_t* out) const {
  ConstByteView value;
  if (!find(wanted, &value) || value.size() != 4) return false;
  return le32_at(value, 0, out);
}

NvGspFirmwareError nv_gsp_parse_tlv(ConstByteView file, NvGspTlv* out) {
  out->count = 0;
  ByteReader reader(file);
  const uint32_t magic = reader.le32();
  if (!reader.ok()) [[unlikely]] return E::Truncated;
  if (magic != NvGspTlv::tag("NVFW")) [[unlikely]] return E::BadMagic;
  while (!reader.at_end()) {
    const uint32_t tag = reader.le32();
    const uint32_t length = reader.le32();
    const ConstByteView value = reader.take(length);
    const uint32_t padding = (4 - (length & 3)) & 3;
    (void)reader.take(padding);
    if (!reader.ok()) [[unlikely]] return E::Truncated;
    if (out->count == NvGspTlv::kMaxBlocks) [[unlikely]] return E::BadHeader;
    out->blocks[out->count++] = {tag, value};
  }
  ConstByteView version;
  if (!out->find(NvGspTlv::tag("VERS"), &version)) [[unlikely]] return E::MissingSection;
  return E::None;
}

}  // namespace hardware::nv_gsp
