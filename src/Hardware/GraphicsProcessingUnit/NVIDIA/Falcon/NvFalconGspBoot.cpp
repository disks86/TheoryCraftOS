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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/Falcon/NvFalconGspBoot.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Falcon/NvFalconStructures.hpp"

namespace hardware::nv_falcon {

namespace {

constexpr uint64_t round_up_256(uint64_t value) { return (value + (kBlockBytes - 1)) & ~uint64_t{kBlockBytes - 1}; }

[[nodiscard]] bool get32(ConstByteView bytes, uint64_t at, uint32_t* value) {
  ConstByteView word;
  if (!bytes.try_subview(at, 4, &word)) [[unlikely]] return false;
  *value = uint32_t{word[0]} | (uint32_t{word[1]} << 8) | (uint32_t{word[2]} << 16) | (uint32_t{word[3]} << 24);
  return true;
}
// (The caller has checked the range.)
void put32(ByteView bytes, uint64_t at, uint32_t value) {
  for (uint32_t i = 0; i < 4; ++i) bytes[at + i] = static_cast<uint8_t>(value >> (8 * i));
}

[[nodiscard]] NvFalconStatus ensure_probed(NvFalcon& falcon) { return falcon.probed() ? NvFalconStatus::Ok : falcon.probe(); }

// TU10x/TU11x and GA100 load FWSEC through the generic bootloader and the Booter by PIO; GA102..AD10x use the boot ROM for both.
bool bootloader_path(const NvFalconChip& chip) { return chip.generation == NvFalconGeneration::TuringAcr || chip.chipset == 0x170; }
bool boot_rom_path(const NvFalconChip& chip) {
  return chip.ga102_or_later && chip.generation != NvFalconGeneration::Fsp && !chip.tegra;
}

// The mirror image of the generic bootloader path: each code part at its IMEM address, the DMEM image after the code.
struct MirrorLayout {
  uint64_t data_at = 0, total = 0;
};
[[nodiscard]] bool mirror_layout(const NvFalconFwsec& fwsec, MirrorLayout* out) {
  const NvFalconVbiosUcodeDesc& d = fwsec.desc;
  const uint64_t ns_size = d.imem_load_size - d.imem_sec_size;   // (the parser checked imem_sec_size <= imem_load_size)
  const uint64_t ns_end = uint64_t{d.imem_phys_base} + ns_size;
  const uint64_t sec_end = uint64_t{d.imem_sec_base} + d.imem_sec_size;
  // The two parts must not overlap, or one would overwrite the other in the mirror (and in IMEM).
  const bool apart = ns_size == 0 || d.imem_sec_size == 0 || ns_end <= d.imem_sec_base || sec_end <= d.imem_phys_base;
  if (!apart) [[unlikely]] return false;
  const uint64_t code_end = ns_end > sec_end ? ns_end : sec_end;
  out->data_at = round_up_256(code_end);
  out->total = out->data_at + round_up_256(d.dmem_load_size);
  return true;
}

}  // namespace

// --- FWSEC

NvFalconStatus nv_falcon_parse_fwsec(ConstByteView bytes, NvFalconFwsec* out) {
  if (!out) [[unlikely]] return NvFalconStatus::BadArgument;
  NvFalconFwsec fwsec;
  NvFalconStatus status = nv_falcon_parse_vbios_ucode_desc(bytes, &fwsec.desc);
  if (status != NvFalconStatus::Ok) [[unlikely]] return status;
  const NvFalconVbiosUcodeDesc& d = fwsec.desc;
  if (!bytes.try_subview(d.descriptor_size, d.stored_size, &fwsec.image)) [[unlikely]] return NvFalconStatus::BadImage;
  if (d.imem_load_size > d.stored_size || d.dmem_load_size > d.stored_size - d.imem_load_size) [[unlikely]] return NvFalconStatus::BadImage;
  fwsec.dmem_offset = d.imem_load_size;
  if (d.interface_offset >= d.dmem_load_size) [[unlikely]] return NvFalconStatus::BadImage;
  if (d.version == 2) {
    if (d.imem_sec_size > d.imem_load_size) [[unlikely]] return NvFalconStatus::BadImage;
    fwsec.secure_offset = d.imem_load_size - d.imem_sec_size;
  } else {
    constexpr uint32_t kSignaturesAt = 0x2c;
    const uint64_t signature_bytes = uint64_t{d.signature_count} * kFwsecSignatureBytes;
    if (d.signature_count == 0 || d.descriptor_size < kSignaturesAt || signature_bytes > d.descriptor_size - kSignaturesAt) [[unlikely]] {
      return NvFalconStatus::BadImage;
    }
    fwsec.signatures = bytes.subview(kSignaturesAt, signature_bytes);
    if (d.pkc_data_offset > d.dmem_load_size || kFwsecSignatureBytes > d.dmem_load_size - d.pkc_data_offset) [[unlikely]] {
      return NvFalconStatus::BadImage;
    }
  }
  *out = fwsec;
  return NvFalconStatus::Ok;
}

NvFalconStatus nv_falcon_fwsec_patch_command(const NvFalconFwsec& fwsec, ByteView dmem, NvFalconFwsecCommand command, uint64_t frts_address,
                                             uint64_t frts_bytes) {
  if (dmem.size() < fwsec.desc.dmem_load_size) [[unlikely]] return NvFalconStatus::BadArgument;
  if (command == NvFalconFwsecCommand::Frts) {
    if (((frts_address | frts_bytes) & 0xfff) != 0 || frts_bytes == 0 || (frts_address >> 12) > 0xffffffffu || (frts_bytes >> 12) > 0xffffffffu)
        [[unlikely]] {
      return NvFalconStatus::BadArgument;
    }
  }
  const ByteView image = dmem.first(fwsec.desc.dmem_load_size);

  // The application interface table: {version 1, header_size, entry_size, entry_count}, then entries {id, dmem_base}.
  const uint64_t table = fwsec.desc.interface_offset;
  uint32_t header = 0;
  if (!get32(image, table, &header)) [[unlikely]] return NvFalconStatus::BadImage;
  const uint32_t version = header & 0xff, header_size = (header >> 8) & 0xff, entry_size = (header >> 16) & 0xff, entries = header >> 24;
  if (version != 1 || header_size < 4 || entry_size < 8) [[unlikely]] return NvFalconStatus::BadImage;
  bool found = false;
  uint32_t mapper = 0;
  for (uint32_t i = 0; i < entries && !found; ++i) {
    const uint64_t at = table + header_size + uint64_t{i} * entry_size;
    uint32_t id = 0, base = 0;
    if (!get32(image, at, &id) || !get32(image, at + 4, &base)) [[unlikely]] return NvFalconStatus::BadImage;
    if (id == kFwsecDmemMapperId) {
      found = true;
      mapper = base;
    }
  }
  if (!found) [[unlikely]] return NvFalconStatus::BadImage;

  // DMEMMAPPER (64 bytes): cmd_in_buffer_offset at 8, its size at 12, init_cmd at 44.
  constexpr uint32_t kMapperBytes = 64, kCmdInOffset = 8, kCmdInSize = 12, kInitCmd = 44;
  ByteView map;
  if (!image.try_subview(mapper, kMapperBytes, &map)) [[unlikely]] return NvFalconStatus::BadImage;
  uint32_t cmd_offset = 0, cmd_size = 0;
  (void)get32(map, kCmdInOffset, &cmd_offset);
  (void)get32(map, kCmdInSize, &cmd_size);
  const uint32_t bytes = command == NvFalconFwsecCommand::Frts ? kFwsecFrtsCommandBytes : kFwsecSbCommandBytes;
  if (bytes > cmd_size) [[unlikely]] return NvFalconStatus::OutOfRange;
  ByteView cmd;
  if (!image.try_subview(cmd_offset, bytes, &cmd)) [[unlikely]] return NvFalconStatus::BadImage;

  put32(map, kInitCmd, static_cast<uint32_t>(command));
  // READ_VBIOS {ver 1, hdr 24, u64 addr 0, size 0, flags 2}.
  put32(cmd, 0x00, 1);
  put32(cmd, 0x04, 24);
  put32(cmd, 0x08, 0);
  put32(cmd, 0x0c, 0);
  put32(cmd, 0x10, 0);
  put32(cmd, 0x14, 2);
  if (command == NvFalconFwsecCommand::Frts) {
    // FRTS_REGION {ver 1, hdr 20, addr >> 12, size >> 12, type 2 (FB)}.
    put32(cmd, 0x18, 1);
    put32(cmd, 0x1c, 20);
    put32(cmd, 0x20, static_cast<uint32_t>(frts_address >> 12));
    put32(cmd, 0x24, static_cast<uint32_t>(frts_bytes >> 12));
    put32(cmd, 0x28, 2);
  }
  return NvFalconStatus::Ok;
}

uint64_t nv_falcon_fwsec_dma_bytes(const NvFalconFwsec& fwsec, const NvFalconChip& chip) {
  if (bootloader_path(chip) && fwsec.desc.version == 2) {
    MirrorLayout mirror;
    return mirror_layout(fwsec, &mirror) ? mirror.total : 0;
  }
  if (boot_rom_path(chip) && fwsec.desc.version == 3) return round_up_256(fwsec.desc.imem_load_size) + round_up_256(fwsec.desc.dmem_load_size);
  return 0;
}

NvFalconStatus nv_falcon_run_fwsec(NvFalcon& gsp, const NvFalconChip& chip, const NvFalconFwsecRun& run, NvFalconFwsecResult* result) {
  const NvFalconFwsec* fwsec = run.fwsec;
  if (!fwsec || gsp.config().engine != NvFalconEngine::Gsp) [[unlikely]] return NvFalconStatus::BadArgument;
  const bool turing = bootloader_path(chip), ampere = boot_rom_path(chip);
  if (!turing && !ampere) [[unlikely]] return NvFalconStatus::Unsupported;
  const uint64_t bytes = nv_falcon_fwsec_dma_bytes(*fwsec, chip);
  if (bytes == 0) [[unlikely]] return NvFalconStatus::BadImage;   // a V3 descriptor on Turing, V2 on GA102+, or overlapping code parts
  if (run.dma.size() < bytes) [[unlikely]] return NvFalconStatus::BadArgument;
  if (turing && (!run.bootloader || run.bootloader->code.empty() || run.bootloader->start_tag > 0xffffu)) [[unlikely]] return NvFalconStatus::BadArgument;
  const NvFalconVbiosUcodeDesc& d = fwsec->desc;

  // 1. The image in device memory, in the layout of the load path.
  const ByteView dma = run.dma.first(bytes);
  dma.fill(0);
  uint64_t data_at = 0;
  if (turing) {
    MirrorLayout mirror;
    (void)mirror_layout(*fwsec, &mirror);
    data_at = mirror.data_at;
    (void)dma.subview(d.imem_phys_base, fwsec->secure_offset).copy_from(fwsec->image.first(fwsec->secure_offset));
    (void)dma.subview(d.imem_sec_base, d.imem_sec_size).copy_from(fwsec->image.subview(fwsec->secure_offset, d.imem_sec_size));
  } else {
    data_at = round_up_256(d.imem_load_size);
    (void)dma.first(d.imem_load_size).copy_from(fwsec->image.first(d.imem_load_size));
  }
  const ByteView dmem = dma.subview(data_at, d.dmem_load_size);
  (void)dmem.copy_from(fwsec->image.subview(fwsec->dmem_offset, d.dmem_load_size));

  // 2. The command, and on GA102+ the signature the GSP fuse selects (8.3 step 3).
  NvFalconStatus status = nv_falcon_fwsec_patch_command(*fwsec, dmem, run.command, run.frts_address, run.frts_bytes);
  if (status != NvFalconStatus::Ok) [[unlikely]] return status;
  if (ampere) {
    uint32_t fuse = run.fuse_version;
    if (!run.fuse_version_known) {
      status = nv_falcon_read_fuse_version(gsp.bar0(), d.engine_id_mask, d.ucode_id, &fuse);
      if (status != NvFalconStatus::Ok) [[unlikely]] return status;
    }
    uint32_t index = 0;
    status = nv_falcon_select_fwsec_signature(d.signature_versions, fuse, &index);
    if (status != NvFalconStatus::Ok) [[unlikely]] return status;
    if (index >= d.signature_count) [[unlikely]] return NvFalconStatus::NoSignature;
    status = nv_falcon_patch_signature(dmem, d.pkc_data_offset, fwsec->signatures.subview(uint64_t{index} * kFwsecSignatureBytes, kFwsecSignatureBytes));
    if (status != NvFalconStatus::Ok) [[unlikely]] return status;
  }
  driver::dma_clean(dma);

  // 3. Reset (with the core select on GA102+) and load.
  status = ensure_probed(gsp);
  if (status != NvFalconStatus::Ok) [[unlikely]] return status;
  status = gsp.reset();
  if (status != NvFalconStatus::Ok) [[unlikely]] return status;
  NvFalconBoot boot;
  boot.has_mailbox0 = true;
  boot.mailbox0 = 0;
  boot.timeout_us = run.timeout_us;
  const uint64_t address = driver::dma_bus_address(dma.data());
  if (turing) {
    const NvFalconHsBootloader& bl = *run.bootloader;
    const uint64_t padded = round_up_256(bl.code.size());
    const uint32_t imem_bytes = gsp.capabilities().imem_bytes;
    if (padded > imem_bytes) [[unlikely]] return NvFalconStatus::OutOfRange;
    status = gsp.imem_write(static_cast<uint32_t>(imem_bytes - padded), bl.code, bl.start_tag, false);
    if (status != NvFalconStatus::Ok) [[unlikely]] return status;
    NvFalconBlDesc desc;
    desc.ctx_dma = 4;
    desc.code_dma_base = address;
    desc.non_sec_code_off = d.imem_phys_base;
    desc.non_sec_code_size = fwsec->secure_offset;
    desc.sec_code_off = d.imem_sec_base;
    desc.sec_code_size = d.imem_sec_size;
    desc.code_entry_point = 0;
    desc.data_dma_base = address + data_at;
    desc.data_size = d.dmem_load_size;
    uint8_t buffer[layout::FlcnBlDmemDescV2::kSize];
    const uint32_t size = nv_falcon_encode_bl_desc(NvFalconBlDescKind::V2, desc, ByteView(buffer, sizeof(buffer)));
    if (size == 0) [[unlikely]] return NvFalconStatus::BadArgument;
    status = gsp.dmem_write(0, ConstByteView(buffer, size));
    if (status != NvFalconStatus::Ok) [[unlikely]] return status;
    gsp.enable_physical_dma(4, NvFalconDmaTarget::CoherentSystem);
    boot.boot_vector = bl.start_tag << 8;
  } else {
    if ((d.imem_virt_base & (kBlockBytes - 1)) != 0) [[unlikely]] return NvFalconStatus::BadImage;   // the IMEM tag is FBOFFS (6)
    gsp.enable_physical_dma(0, NvFalconDmaTarget::CoherentSystem);
    NvFalconDmaLoad code;
    code.source = dma;
    code.source_offset = 0;
    code.bytes = d.imem_load_size;
    code.falcon_address = d.imem_phys_base;
    code.tag = d.imem_virt_base;
    code.imem = true;
    code.secure = true;
    status = gsp.dma_load(code);
    if (status != NvFalconStatus::Ok) [[unlikely]] return status;
    NvFalconDmaLoad data;
    data.source = dma;
    data.source_offset = data_at;
    data.bytes = static_cast<uint32_t>(round_up_256(d.dmem_load_size));
    data.falcon_address = d.dmem_phys_base;
    data.tag = static_cast<uint32_t>(data_at);
    status = gsp.dma_load(data);
    if (status != NvFalconStatus::Ok) [[unlikely]] return status;
    gsp.write2(reg::kP2BromParaaddr, d.pkc_data_offset);
    gsp.write2(reg::kP2BromEngidmask, d.engine_id_mask);
    gsp.write2(reg::kP2BromCurrUcodeId, d.ucode_id);
    gsp.write2(reg::kP2BromModSel, 1);   // RSA-3K
    boot.boot_vector = 0;
  }

  // 4. Boot, then the command's status.
  NvFalconBootResult booted;
  status = gsp.boot(boot, &booted);
  if (status != NvFalconStatus::Ok) [[unlikely]] return status;
  driver::IRegisterSpace& bar0 = gsp.bar0();
  const uint32_t scratch = bar0.read32(run.command == NvFalconFwsecCommand::Frts ? kFwsecFrtsStatus : kFwsecSbStatus);
  if (scratch == 0xffffffffu) [[unlikely]] return NvFalconStatus::DeviceLost;
  NvFalconFwsecResult out;
  out.mailbox0 = booted.mailbox0;
  out.error = run.command == NvFalconFwsecCommand::Frts ? scratch >> 16 : scratch & 0xffff;
  if (result) *result = out;
  if (out.mailbox0 != 0 || out.error != 0) [[unlikely]] return NvFalconStatus::FirmwareError;
  if (run.command == NvFalconFwsecCommand::Frts) {
    const uint32_t lower = bar0.read32(kWpr2Lower), upper = bar0.read32(kWpr2Upper);
    if (lower == 0xffffffffu || upper == 0xffffffffu) [[unlikely]] return NvFalconStatus::DeviceLost;
    // FRTS succeeded only if WPR2 now exists where it was asked to be.
    if (upper == 0 || (uint64_t{lower >> 4} << 12) != run.frts_address) [[unlikely]] return NvFalconStatus::FirmwareError;
  }
  return NvFalconStatus::Ok;
}

// --- Generic bootloader and Booter

NvFalconStatus nv_falcon_parse_gen_bootloader_tlv(ConstByteView file, NvFalconHsBootloader* out) {
  if (!out) [[unlikely]] return NvFalconStatus::BadArgument;
  NvFalconTlv tlv;
  NvFalconStatus status = tlv.parse(file);
  if (status != NvFalconStatus::Ok) [[unlikely]] return status;
  ConstByteView blob;
  uint32_t code_size = 0, start = 0;
  if (!tlv.find("BLOB", &blob) || !tlv.u32("CDSZ", &code_size) || !tlv.u32("STRT", &start)) [[unlikely]] return NvFalconStatus::BadImage;
  if (code_size == 0 || code_size > blob.size() || start > 0xffffu) [[unlikely]] return NvFalconStatus::BadImage;
  NvFalconHsBootloader bl;
  bl.start_tag = start;
  bl.boot_address = start << 8;
  bl.dmem_load_offset = 0;
  bl.code = blob.first(code_size);
  *out = bl;
  return NvFalconStatus::Ok;
}

NvFalconStatus nv_falcon_parse_booter_tlv(ConstByteView file, NvFalconHsImage* out) {
  if (!out) [[unlikely]] return NvFalconStatus::BadArgument;
  NvFalconTlv tlv;
  NvFalconStatus status = tlv.parse(file);
  if (status != NvFalconStatus::Ok) [[unlikely]] return status;
  NvFalconHsImage image;
  ConstByteView signatures;
  uint32_t count = 0;
  const bool complete = tlv.find("BLOB", &image.image) && tlv.find("SIGN", &signatures) && tlv.u32("NSIG", &count) &&
                        tlv.u32("DAOF", &image.data.offset) && tlv.u32("DASZ", &image.data.size) && tlv.u32("CDOF", &image.non_secure.offset) &&
                        tlv.u32("CDSZ", &image.non_secure.size) && tlv.u32("A0CO", &image.secure.offset) && tlv.u32("A0CS", &image.secure.size) &&
                        tlv.u32("PLOC", &image.patch_location);
  if (!complete) [[unlikely]] return NvFalconStatus::BadImage;
  // The metadata is needed only where the boot ROM reads the fuse (GA102+); a file without it runs where a single signature is used.
  (void)tlv.u32("FUSE", &image.fuse_version);
  (void)tlv.u32("ENID", &image.engine_id);
  (void)tlv.u32("UCID", &image.ucode_id);
  const uint64_t limit = image.image.size();
  const auto inside = [limit](const NvFalconRange& r) { return r.offset <= limit && r.size <= limit - r.offset; };
  if (!inside(image.data) || !inside(image.non_secure) || !inside(image.secure)) [[unlikely]] return NvFalconStatus::BadImage;
  if (count == 0 || signatures.size() == 0 || signatures.size() % count != 0 || signatures.size() / count > 0xffffffffu) [[unlikely]] {
    return NvFalconStatus::BadImage;
  }
  image.signature_count = count;
  image.signature_size = static_cast<uint32_t>(signatures.size() / count);
  image.production = signatures;
  if (image.patch_location < image.data.offset || image.patch_location - image.data.offset > image.data.size ||
      image.signature_size > image.data.size - (image.patch_location - image.data.offset)) [[unlikely]] {
    return NvFalconStatus::BadImage;
  }
  image.signature_dmem_offset = image.patch_location - image.data.offset;   // BROM_PARAADDR = PLOC - DAOF
  image.secure_imem_offset = image.secure.offset;
  image.version = 2;
  image.bin.data = image.image;
  image.bin.data_size = static_cast<uint32_t>(limit);
  *out = image;
  return NvFalconStatus::Ok;
}

NvFalconStatus nv_falcon_run_booter(NvFalcon& sec2, const NvFalconChip& chip, const NvFalconBooterRun& run, NvFalconBootResult* result) {
  const NvFalconHsImage* image = run.image;
  if (!image || image->version != 2 || sec2.config().engine != NvFalconEngine::Sec2) [[unlikely]] return NvFalconStatus::BadArgument;
  NvFalconBoot boot;
  boot.has_mailbox0 = true;
  boot.mailbox0 = static_cast<uint32_t>(run.argument);
  boot.has_mailbox1 = true;
  boot.mailbox1 = static_cast<uint32_t>(run.argument >> 32);
  boot.check_mailbox0 = true;
  boot.expected_mailbox0 = 0;
  boot.timeout_us = run.timeout_us;
  if (boot_rom_path(chip)) {
    NvFalconHsV2Run v2;
    v2.image = image;
    v2.image_bytes = run.image_bytes;
    v2.fuse_version_known = run.fuse_version_known;
    v2.fuse_version = run.fuse_version;
    v2.boot = boot;
    return nv_falcon_run_hs_v2(sec2, v2, result);
  }
  if (!bootloader_path(chip)) [[unlikely]] return NvFalconStatus::Unsupported;

  // TU10x..GA100: PIO. IMEM tags are block numbers, so both code parts must start on a block.
  if (run.image_bytes.size() < image->image.size()) [[unlikely]] return NvFalconStatus::BadArgument;
  if (((image->non_secure.offset | image->secure_imem_offset) & (kBlockBytes - 1)) != 0) [[unlikely]] return NvFalconStatus::BadImage;
  NvFalconStatus status = ensure_probed(sec2);
  if (status != NvFalconStatus::Ok) [[unlikely]] return status;
  status = sec2.reset();
  if (status != NvFalconStatus::Ok) [[unlikely]] return status;
  ConstByteView signature;
  status = nv_falcon_hs_signature(*image, false, 0, &signature);   // one production signature (GspRm.md 8.3)
  if (status != NvFalconStatus::Ok) [[unlikely]] return status;
  status = nv_falcon_patch_signature(run.image_bytes, image->patch_location, signature);
  if (status != NvFalconStatus::Ok) [[unlikely]] return status;
  const ConstByteView bytes = run.image_bytes;
  ConstByteView non_secure, secure, data;
  if (!bytes.try_subview(image->non_secure.offset, image->non_secure.size, &non_secure) ||
      !bytes.try_subview(image->secure.offset, image->secure.size, &secure) || !bytes.try_subview(image->data.offset, image->data.size, &data))
      [[unlikely]] {
    return NvFalconStatus::BadImage;
  }
  status = sec2.imem_write(image->non_secure.offset, non_secure, image->non_secure.offset >> 8, false);
  if (status != NvFalconStatus::Ok) [[unlikely]] return status;
  status = sec2.imem_write(image->secure_imem_offset, secure, image->secure_imem_offset >> 8, true);
  if (status != NvFalconStatus::Ok) [[unlikely]] return status;
  status = sec2.dmem_write(0, data);
  if (status != NvFalconStatus::Ok) [[unlikely]] return status;
  boot.boot_vector = image->non_secure.offset;
  return sec2.boot(boot, result);
}

}  // namespace hardware::nv_falcon
