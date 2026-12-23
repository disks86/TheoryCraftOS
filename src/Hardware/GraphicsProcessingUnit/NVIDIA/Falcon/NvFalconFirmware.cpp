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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/Falcon/NvFalconFirmware.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Falcon/NvFalconRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Falcon/NvFalconStructures.hpp"

namespace hardware::nv_falcon {
namespace {

constexpr uint32_t kAlign = 256;
constexpr uint32_t kLsfSignatureV2Bytes = 2248;
constexpr uint32_t kNetBootloaderHeaderBytes = 20;
constexpr uint32_t kVbiosV2Bytes = 60, kVbiosV3Bytes = 44;

// The little-endian u32 at `offset` of `bytes`; false if it does not lie inside.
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

// Reads a fixed list of u32 fields at the given offsets of `bytes`. False if any lies outside.
template <uint32_t N>
[[nodiscard]] bool fields(ConstByteView bytes, const uint32_t (&offsets)[N], uint32_t* const (&outs)[N]) {
  for (uint32_t i = 0; i < N; ++i)
    if (!u32_at(bytes, offsets[i], outs[i])) [[unlikely]] return false;
  return true;
}

constexpr bool inside(uint64_t offset, uint64_t size, uint64_t limit) { return offset <= limit && size <= limit - offset; }

// ALIGN(value, 256) without wrapping past 32 bits.
[[nodiscard]] bool align_256(uint32_t value, uint32_t* out) {
  if (value > UINT32_MAX - (kAlign - 1)) [[unlikely]] return false;
  *out = (value + kAlign - 1) & ~(kAlign - 1);
  return true;
}

// The v2-style signature block shared by HS v2 images and hs_bl_sig.bin: patch_loc, patch_sig and num_sig are file offsets of u32 values;
// the signatures start at sig_prod_offset + (u32 at patch_sig); there are (u32 at num_sig) of them, sig_prod_size / count bytes each; the
// metadata is {fuse_ver, engine_id, ucode_id}.
struct V2Signatures {
  uint32_t patch_location = 0, signature_size = 0, signature_count = 0, fuse_version = 0, engine_id = 0, ucode_id = 0;
  ConstByteView production;
};
[[nodiscard]] NvFalconStatus v2_signatures(ConstByteView file, uint32_t sig_prod_offset, uint32_t sig_prod_size, uint32_t patch_loc,
                                           uint32_t patch_sig, uint32_t meta_offset, uint32_t meta_size, uint32_t num_sig, V2Signatures* out) {
  V2Signatures s;
  uint32_t signature_shift = 0;
  if (!u32_at(file, patch_loc, &s.patch_location) || !u32_at(file, patch_sig, &signature_shift) || !u32_at(file, num_sig, &s.signature_count))
    [[unlikely]] {
    return NvFalconStatus::BadImage;
  }
  if (s.signature_count == 0 || sig_prod_size % s.signature_count != 0) [[unlikely]] return NvFalconStatus::BadImage;
  s.signature_size = sig_prod_size / s.signature_count;
  if (s.signature_size == 0) [[unlikely]] return NvFalconStatus::BadImage;
  const uint64_t start = uint64_t{sig_prod_offset} + signature_shift;
  if (!file.try_subview(start, sig_prod_size, &s.production)) [[unlikely]] return NvFalconStatus::BadImage;
  ConstByteView meta;
  if (meta_size < layout::HsV2Metadata::kSize || !file.try_subview(meta_offset, meta_size, &meta)) [[unlikely]] return NvFalconStatus::BadImage;
  if (!fields(meta, {layout::HsV2Metadata::kFuseVer, layout::HsV2Metadata::kEngineId, layout::HsV2Metadata::kUcodeId},
              {&s.fuse_version, &s.engine_id, &s.ucode_id})) [[unlikely]] {
    return NvFalconStatus::BadImage;
  }
  *out = s;
  return NvFalconStatus::Ok;
}

}  // namespace

// --- nvfw_bin_hdr

NvFalconStatus nv_falcon_parse_bin_header(ConstByteView file, NvFalconBinHeader* out) {
  if (!out) [[unlikely]] return NvFalconStatus::BadArgument;
  namespace L = layout::NvfwBinHdr;
  NvFalconBinHeader h;
  if (!fields(file, {L::kBinMagic, L::kBinVer, L::kBinSize, L::kHeaderOffset, L::kDataOffset, L::kDataSize},
              {&h.magic, &h.version, &h.size, &h.header_offset, &h.data_offset, &h.data_size})) [[unlikely]] {
    return NvFalconStatus::BadImage;
  }
  if (h.magic != kBinMagicIndirect && h.magic != kBinMagicDirect) [[unlikely]] return NvFalconStatus::BadImage;
  if (h.header_offset >= file.size()) [[unlikely]] return NvFalconStatus::BadImage;
  if (!file.try_subview(h.data_offset, h.data_size, &h.data)) [[unlikely]] return NvFalconStatus::BadImage;
  *out = h;
  return NvFalconStatus::Ok;
}

// --- HS v1

NvFalconStatus nv_falcon_parse_hs_v1(ConstByteView file, NvFalconHsImage* out) {
  if (!out) [[unlikely]] return NvFalconStatus::BadArgument;
  NvFalconHsImage image;
  NvFalconStatus status = nv_falcon_parse_bin_header(file, &image.bin);
  if (status != NvFalconStatus::Ok) [[unlikely]] return status;
  image.version = 1;
  image.image = image.bin.data;

  namespace H = layout::NvfwHsHeader;
  ConstByteView header;
  if (!file.try_subview(image.bin.header_offset, H::kSize, &header)) [[unlikely]] return NvFalconStatus::BadImage;
  uint32_t sig_dbg_offset = 0, sig_dbg_size = 0, sig_prod_offset = 0, sig_prod_size = 0, patch_loc = 0, patch_sig = 0, load_offset = 0,
           load_size = 0;
  if (!fields(header, {H::kSigDbgOffset, H::kSigDbgSize, H::kSigProdOffset, H::kSigProdSize, H::kPatchLoc, H::kPatchSig, H::kHdrOffset, H::kHdrSize},
              {&sig_dbg_offset, &sig_dbg_size, &sig_prod_offset, &sig_prod_size, &patch_loc, &patch_sig, &load_offset, &load_size}))
    [[unlikely]] {
    return NvFalconStatus::BadImage;
  }
  // Magic 0x10de: the fields name file offsets of the real values; the u32 at patch_sig is a byte offset into the signature areas.
  uint32_t location = patch_loc, shift = patch_sig;
  if (image.bin.magic == kBinMagicIndirect) {
    if (!u32_at(file, patch_loc, &location) || !u32_at(file, patch_sig, &shift)) [[unlikely]] return NvFalconStatus::BadImage;
  }
  if (sig_prod_size == 0 || sig_dbg_size != sig_prod_size) [[unlikely]] return NvFalconStatus::BadImage;
  if (!file.try_subview(uint64_t{sig_prod_offset} + shift, sig_prod_size, &image.production) ||
      !file.try_subview(uint64_t{sig_dbg_offset} + shift, sig_dbg_size, &image.debug)) [[unlikely]] {
    return NvFalconStatus::BadImage;
  }
  image.signature_size = sig_prod_size;
  image.signature_count = 1;

  // nvfw_hs_load_header: non-secure code, data, num_apps, then num_apps offsets followed by num_apps sizes.
  namespace LH = layout::NvfwHsLoadHeader;
  ConstByteView load;
  if (!file.try_subview(load_offset, load_size, &load)) [[unlikely]] return NvFalconStatus::BadImage;
  uint32_t num_apps = 0;
  if (!fields(load, {LH::kNonSecCodeOff, LH::kNonSecCodeSize, LH::kDataDmaBase, LH::kDataSize, LH::kNumApps},
              {&image.non_secure.offset, &image.non_secure.size, &image.data.offset, &image.data.size, &num_apps})) [[unlikely]] {
    return NvFalconStatus::BadImage;
  }
  // The app arrays must lie inside the load header (this also bounds num_apps).
  if (num_apps == 0 || num_apps > (load.size() - LH::kApps) / 8) [[unlikely]] return NvFalconStatus::BadImage;
  if (!u32_at(load, LH::kApps, &image.secure.offset) || !u32_at(load, LH::kApps + uint64_t{num_apps} * 4, &image.secure.size)) [[unlikely]] {
    return NvFalconStatus::BadImage;
  }
  if (!align_256(image.secure.offset, &image.secure_imem_offset)) [[unlikely]] return NvFalconStatus::BadImage;

  const uint64_t limit = image.image.size();
  if (!inside(image.non_secure.offset, image.non_secure.size, limit) || !inside(image.secure.offset, image.secure.size, limit) ||
      !inside(image.data.offset, image.data.size, limit)) [[unlikely]] {
    return NvFalconStatus::BadImage;
  }
  // The signature goes into the data section.
  if (location < image.data.offset || !inside(location - image.data.offset, image.signature_size, image.data.size)) [[unlikely]] {
    return NvFalconStatus::BadImage;
  }
  image.patch_location = location;
  image.signature_dmem_offset = location - image.data.offset;
  *out = image;
  return NvFalconStatus::Ok;
}

// --- HS v2

NvFalconStatus nv_falcon_parse_hs_v2(ConstByteView file, NvFalconHsImage* out) {
  if (!out) [[unlikely]] return NvFalconStatus::BadArgument;
  NvFalconHsImage image;
  NvFalconStatus status = nv_falcon_parse_bin_header(file, &image.bin);
  if (status != NvFalconStatus::Ok) [[unlikely]] return status;
  if (image.bin.magic != kBinMagicIndirect) [[unlikely]] return NvFalconStatus::BadImage;   // v2 always uses the indirection
  image.version = 2;
  image.image = image.bin.data;

  namespace H = layout::NvfwHsHeaderV2;
  ConstByteView header;
  if (!file.try_subview(image.bin.header_offset, H::kSize, &header)) [[unlikely]] return NvFalconStatus::BadImage;
  uint32_t sig_prod_offset = 0, sig_prod_size = 0, patch_loc = 0, patch_sig = 0, meta_offset = 0, meta_size = 0, num_sig = 0, load_offset = 0,
           load_size = 0;
  if (!fields(header, {H::kSigProdOffset, H::kSigProdSize, H::kPatchLoc, H::kPatchSig, H::kMetaDataOffset, H::kMetaDataSize, H::kNumSig,
                       H::kHeaderOffset, H::kHeaderSize},
              {&sig_prod_offset, &sig_prod_size, &patch_loc, &patch_sig, &meta_offset, &meta_size, &num_sig, &load_offset, &load_size}))
    [[unlikely]] {
    return NvFalconStatus::BadImage;
  }
  V2Signatures signatures;
  status = v2_signatures(file, sig_prod_offset, sig_prod_size, patch_loc, patch_sig, meta_offset, meta_size, num_sig, &signatures);
  if (status != NvFalconStatus::Ok) [[unlikely]] return status;
  image.production = signatures.production;
  image.signature_size = signatures.signature_size;
  image.signature_count = signatures.signature_count;
  image.fuse_version = signatures.fuse_version;
  image.engine_id = signatures.engine_id;
  image.ucode_id = signatures.ucode_id;

  // nvfw_hs_load_header_v2: OS code, OS data, num_apps, then 16-byte app records. Secure code = app 0.
  namespace LH = layout::NvfwHsLoadHeaderV2;
  ConstByteView load;
  if (!file.try_subview(load_offset, load_size, &load)) [[unlikely]] return NvFalconStatus::BadImage;
  uint32_t num_apps = 0;
  if (!fields(load, {LH::kOsCodeOffset, LH::kOsCodeSize, LH::kOsDataOffset, LH::kOsDataSize, LH::kNumApps},
              {&image.non_secure.offset, &image.non_secure.size, &image.data.offset, &image.data.size, &num_apps})) [[unlikely]] {
    return NvFalconStatus::BadImage;
  }
  if (num_apps == 0 || num_apps > (load.size() - LH::kAppOffset) / LH::kAppOffsetStride) [[unlikely]] return NvFalconStatus::BadImage;
  if (!u32_at(load, LH::kAppOffset, &image.secure.offset) || !u32_at(load, LH::kAppSize, &image.secure.size)) [[unlikely]] {
    return NvFalconStatus::BadImage;
  }
  image.secure_imem_offset = image.secure.offset;
  const uint64_t limit = image.image.size();
  if (!inside(image.non_secure.offset, image.non_secure.size, limit) || !inside(image.secure.offset, image.secure.size, limit) ||
      !inside(image.data.offset, image.data.size, limit)) [[unlikely]] {
    return NvFalconStatus::BadImage;
  }
  const uint32_t location = signatures.patch_location;
  if (location < image.data.offset || !inside(location - image.data.offset, image.signature_size, image.data.size)) [[unlikely]] {
    return NvFalconStatus::BadImage;
  }
  image.patch_location = location;
  image.signature_dmem_offset = location - image.data.offset;
  *out = image;
  return NvFalconStatus::Ok;
}

// --- HS bootloader

NvFalconStatus nv_falcon_parse_hs_bootloader(ConstByteView file, NvFalconHsBootloader* out) {
  if (!out) [[unlikely]] return NvFalconStatus::BadArgument;
  NvFalconBinHeader bin;
  const NvFalconStatus status = nv_falcon_parse_bin_header(file, &bin);
  if (status != NvFalconStatus::Ok) [[unlikely]] return status;
  namespace D = layout::NvfwBlDesc;
  ConstByteView desc;
  if (!file.try_subview(bin.header_offset, D::kSize, &desc)) [[unlikely]] return NvFalconStatus::BadImage;
  NvFalconHsBootloader bl;
  uint32_t code_off = 0, code_size = 0, data_off = 0, data_size = 0;
  if (!fields(desc, {D::kStartTag, D::kDmemLoadOff, D::kCodeOff, D::kCodeSize, D::kDataOff, D::kDataSize},
              {&bl.start_tag, &bl.dmem_load_offset, &code_off, &code_size, &data_off, &data_size})) [[unlikely]] {
    return NvFalconStatus::BadImage;
  }
  if (bl.start_tag > 0xffffu || code_size == 0) [[unlikely]] return NvFalconStatus::BadImage;   // IMEM tags are 16 bits
  if (!bin.data.try_subview(code_off, code_size, &bl.code) || !bin.data.try_subview(data_off, data_size, &bl.data)) [[unlikely]] {
    return NvFalconStatus::BadImage;
  }
  bl.boot_address = bl.start_tag << 8;
  *out = bl;
  return NvFalconStatus::Ok;
}

NvFalconStatus nv_falcon_parse_net_bootloader(ConstByteView file, ConstByteView* code) {
  if (!code) [[unlikely]] return NvFalconStatus::BadArgument;
  uint32_t size = 0, header_offset = 0, header_size = 0;
  if (file.size() < kNetBootloaderHeaderBytes || !fields(file, {8u, 12u, 16u}, {&size, &header_offset, &header_size})) [[unlikely]] {
    return NvFalconStatus::BadImage;
  }
  if (header_size == 0 || !file.try_subview(header_offset, header_size, code)) [[unlikely]] return NvFalconStatus::BadImage;
  return NvFalconStatus::Ok;
}

// --- LS descriptors

NvFalconStatus nv_falcon_parse_ls_desc(ConstByteView desc, uint8_t version, uint64_t image_bytes, NvFalconLsDesc* out) {
  if (!out || version > 2) [[unlikely]] return NvFalconStatus::BadArgument;
  NvFalconLsDesc d;
  d.version = version;
  // v0 and v1 share the head (bootloader start at 0x50); v2 inserts secure_bootloader at 0x50 and shifts the rest by 4.
  namespace H = layout::NvfwLsDescHead;
  namespace V2 = layout::NvfwLsDescV2;
  const uint32_t size = version == 0 ? layout::NvfwLsDesc::kSize : version == 1 ? layout::NvfwLsDescV1::kSize : V2::kSize;
  if (desc.size() < size) [[unlikely]] return NvFalconStatus::BadImage;
  const uint32_t shift = version == 2 ? V2::kBootloaderStartOffset - H::kBootloaderStartOffset : 0;
  static_assert(V2::kAppResidentDataSize - H::kAppResidentDataSize == 4, "v2 shifts the head by one word");
  if (!fields(desc,
              {H::kBootloaderStartOffset + shift, H::kBootloaderSize + shift, H::kBootloaderImemOffset + shift, H::kBootloaderEntryPoint + shift,
               H::kAppStartOffset + shift, H::kAppSize + shift, H::kAppImemOffset + shift, H::kAppImemEntry + shift, H::kAppDmemOffset + shift,
               H::kAppResidentCodeOffset + shift, H::kAppResidentCodeSize + shift, H::kAppResidentDataOffset + shift,
               H::kAppResidentDataSize + shift},
              {&d.bootloader_start_offset, &d.bootloader_size, &d.bootloader_imem_offset, &d.bootloader_entry_point, &d.app_start_offset,
               &d.app_size, &d.app_imem_offset, &d.app_imem_entry, &d.app_dmem_offset, &d.app_resident_code_offset, &d.app_resident_code_size,
               &d.app_resident_data_offset, &d.app_resident_data_size})) [[unlikely]] {
    return NvFalconStatus::BadImage;
  }
  if (version == 2 && !u32_at(desc, V2::kSecureBootloader, &d.secure_bootloader)) [[unlikely]] return NvFalconStatus::BadImage;
  if (!inside(d.bootloader_start_offset, d.bootloader_size, image_bytes) || !inside(d.app_start_offset, d.app_size, image_bytes)) [[unlikely]] {
    return NvFalconStatus::BadImage;
  }
  // Derived (8.2): ucode = ALIGN(resident data offset) + bootloader; data = app + bootloader - ucode.
  uint32_t resident = 0;
  if (!align_256(d.bootloader_size, &d.bootloader_size_aligned) || !align_256(d.app_size, &d.app_size_aligned) ||
      !align_256(d.app_resident_data_offset, &resident)) [[unlikely]] {
    return NvFalconStatus::BadImage;
  }
  if (__builtin_add_overflow(resident, d.bootloader_size_aligned, &d.ucode_size)) [[unlikely]] return NvFalconStatus::BadImage;
  uint32_t total = 0;
  if (__builtin_add_overflow(d.app_size_aligned, d.bootloader_size_aligned, &total) || total < d.ucode_size) [[unlikely]] {
    return NvFalconStatus::BadImage;
  }
  d.data_size = total - d.ucode_size;
  *out = d;
  return NvFalconStatus::Ok;
}

NvFalconStatus nv_falcon_ls_split_layout(uint32_t bootloader_bytes, uint32_t start_tag, uint32_t inst_bytes, uint32_t data_bytes,
                                         NvFalconLsSplitLayout* out) {
  if (!out || bootloader_bytes == 0 || start_tag > 0xffffu) [[unlikely]] return NvFalconStatus::BadArgument;
  NvFalconLsSplitLayout l;
  uint32_t bl = 0, inst = 0, data = 0;
  if (!align_256(bootloader_bytes, &bl) || !align_256(inst_bytes, &inst) || !align_256(data_bytes, &data)) [[unlikely]] {
    return NvFalconStatus::BadArgument;
  }
  uint32_t app = 0;
  if (__builtin_add_overflow(inst, data, &app) || __builtin_add_overflow(bl, app, &l.total_size)) [[unlikely]] return NvFalconStatus::BadArgument;
  l.bootloader_offset = 0;
  l.inst_offset = bl;
  l.data_offset = bl + inst;
  NvFalconLsDesc& d = l.desc;
  d.bootloader_start_offset = 0;
  d.bootloader_size = bl;
  d.bootloader_imem_offset = start_tag << 8;
  d.bootloader_entry_point = start_tag << 8;
  d.app_start_offset = bl;
  d.app_size = app;
  d.app_imem_offset = 0;
  d.app_imem_entry = 0;
  d.app_dmem_offset = 0;
  d.app_resident_code_offset = 0;
  d.app_resident_code_size = inst;
  d.app_resident_data_offset = inst;
  d.app_resident_data_size = data;
  d.bootloader_size_aligned = bl;
  d.app_size_aligned = app;
  d.ucode_size = inst + bl;                // ALIGN(resident data offset) + bootloader
  d.data_size = app + bl - d.ucode_size;   // == data
  *out = l;
  return NvFalconStatus::Ok;
}

NvFalconStatus nv_falcon_parse_lsf_signature(ConstByteView sig, NvFalconLsfSignature* out) {
  if (!out) [[unlikely]] return NvFalconStatus::BadArgument;
  NvFalconLsfSignature s;
  s.bytes = sig;
  if (sig.size() == layout::LsfSignatureV1::kSize) {
    s.version = 1;
  } else if (sig.size() == layout::LsfSignature::kSize) {
    s.version = 0;
  } else if (sig.size() == kLsfSignatureV2Bytes) {
    // lsf_signature_v2 is the `signature` member of lsb_header_v2 (Falcon.Structures.md): its field offsets are those of the LSB header
    // less the 8-byte generic header in front of it. It is still copied into the LSB header whole.
    namespace L2 = layout::LsbHeaderV2;
    constexpr uint32_t kBase = L2::kSignatureHdrIdentifier;
    static_assert(L2::kUcodeOff - kBase == kLsfSignatureV2Bytes, "lsf_signature_v2 fills the LSB header up to ucode_off");
    s.version = 2;
    uint8_t prd = 0, dbg = 0;
    if (!u32_at(sig, L2::kSignatureFalconId - kBase, &s.falcon_id) || !sig.try_get(L2::kSignaturePrdPresent - kBase, &prd) ||
        !sig.try_get(L2::kSignatureDbgPresent - kBase, &dbg) || !u32_at(sig, L2::kSignatureLsUcodeVersion - kBase, &s.lsf_version) ||
        !u32_at(sig, L2::kSignatureDepmapCount - kBase, &s.depmap_count)) [[unlikely]] {
      return NvFalconStatus::BadImage;
    }
    s.production_present = prd != 0;
    s.debug_present = dbg != 0;
    if (s.depmap_count > L2::kSignatureDepmapBytes / 8) [[unlikely]] return NvFalconStatus::BadImage;
    *out = s;
    return NvFalconStatus::Ok;
  } else [[unlikely]] {
    return NvFalconStatus::BadImage;
  }
  namespace L = layout::LsfSignature;
  uint32_t prd = 0, dbg = 0;
  if (!fields(sig, {L::kBPrdPresent, L::kBDbgPresent, L::kFalconId}, {&prd, &dbg, &s.falcon_id})) [[unlikely]] return NvFalconStatus::BadImage;
  s.production_present = prd != 0;
  s.debug_present = dbg != 0;
  if (s.version == 1) {
    namespace L1 = layout::LsfSignatureV1;
    if (!fields(sig, {L1::kVersion, L1::kDepmapCount}, {&s.lsf_version, &s.depmap_count})) [[unlikely]] return NvFalconStatus::BadImage;
    // The dependency map holds 11 {falcon id, version} pairs of 8 bytes.
    if (s.depmap_count > L1::kDepmapBytes / 8) [[unlikely]] return NvFalconStatus::BadImage;
  }
  *out = s;
  return NvFalconStatus::Ok;
}

NvFalconStatus nv_falcon_parse_hsbl_signature(ConstByteView file, NvFalconHsblSignature* out) {
  if (!out) [[unlikely]] return NvFalconStatus::BadArgument;
  namespace B = layout::NvfwLsHsblBinHdr;
  namespace H = layout::NvfwLsHsblHdr;
  uint32_t magic = 0, header_offset = 0;
  if (!fields(file, {B::kBinMagic, B::kHeaderOffset}, {&magic, &header_offset})) [[unlikely]] return NvFalconStatus::BadImage;
  if (magic != kBinMagicIndirect) [[unlikely]] return NvFalconStatus::BadImage;
  ConstByteView header;
  if (!file.try_subview(header_offset, H::kSize, &header)) [[unlikely]] return NvFalconStatus::BadImage;
  uint32_t sig_prod_offset = 0, sig_prod_size = 0, patch_loc = 0, patch_sig = 0, meta_offset = 0, meta_size = 0, num_sig = 0;
  if (!fields(header, {H::kSigProdOffset, H::kSigProdSize, H::kPatchLoc, H::kPatchSig, H::kMetaDataOffset, H::kMetaDataSize, H::kNumSig},
              {&sig_prod_offset, &sig_prod_size, &patch_loc, &patch_sig, &meta_offset, &meta_size, &num_sig})) [[unlikely]] {
    return NvFalconStatus::BadImage;
  }
  V2Signatures s;
  const NvFalconStatus status = v2_signatures(file, sig_prod_offset, sig_prod_size, patch_loc, patch_sig, meta_offset, meta_size, num_sig, &s);
  if (status != NvFalconStatus::Ok) [[unlikely]] return status;
  out->patch_location = s.patch_location;
  out->signature_size = s.signature_size;
  out->signature_count = s.signature_count;
  out->production = s.production;
  out->fuse_version = s.fuse_version;
  out->engine_id = s.engine_id;
  out->ucode_id = s.ucode_id;
  return NvFalconStatus::Ok;
}

// --- VBIOS ucode descriptors

NvFalconStatus nv_falcon_parse_vbios_ucode_desc(ConstByteView bytes, NvFalconVbiosUcodeDesc* out) {
  if (!out) [[unlikely]] return NvFalconStatus::BadArgument;
  uint32_t header = 0;
  if (!u32_at(bytes, 0, &header)) [[unlikely]] return NvFalconStatus::BadImage;
  NvFalconVbiosUcodeDesc d;
  // NV_BIT_FALCON_UCODE_DESC_HEADER_VDESC (GspRm.md 8.2.1): bit 0 = a versioned descriptor is present, bits 15:8 the version, bits 31:16
  // the descriptor size.
  if ((header & 1u) == 0) [[unlikely]] return NvFalconStatus::BadImage;
  d.descriptor_size = header >> 16;
  d.version = static_cast<uint8_t>((header >> 8) & 0xff);
  if (d.version == 2) {
    if (d.descriptor_size < kVbiosV2Bytes || bytes.size() < d.descriptor_size) [[unlikely]] return NvFalconStatus::BadImage;
    if (!fields(bytes, {0x04u, 0x08u, 0x0cu, 0x10u, 0x14u, 0x18u, 0x1cu, 0x20u, 0x24u, 0x28u, 0x2cu, 0x30u, 0x34u, 0x38u},
                {&d.stored_size, &d.uncompressed_size, &d.virtual_entry, &d.interface_offset, &d.imem_phys_base, &d.imem_load_size,
                 &d.imem_virt_base, &d.imem_sec_base, &d.imem_sec_size, &d.dmem_offset, &d.dmem_phys_base, &d.dmem_load_size,
                 &d.alt_imem_load_size, &d.alt_dmem_load_size})) [[unlikely]] {
      return NvFalconStatus::BadImage;
    }
  } else if (d.version == 3) {
    if (d.descriptor_size < kVbiosV3Bytes || bytes.size() < d.descriptor_size) [[unlikely]] return NvFalconStatus::BadImage;
    if (!fields(bytes, {0x04u, 0x08u, 0x0cu, 0x10u, 0x14u, 0x18u, 0x1cu, 0x20u},
                {&d.stored_size, &d.pkc_data_offset, &d.interface_offset, &d.imem_phys_base, &d.imem_load_size, &d.imem_virt_base,
                 &d.dmem_phys_base, &d.dmem_load_size})) [[unlikely]] {
      return NvFalconStatus::BadImage;
    }
    if (!u16_at(bytes, 0x24, &d.engine_id_mask) || !u16_at(bytes, 0x28, &d.signature_versions)) [[unlikely]] return NvFalconStatus::BadImage;
    d.ucode_id = bytes[0x26];
    d.signature_count = bytes[0x27];
  } else [[unlikely]] {
    return NvFalconStatus::Unsupported;
  }
  *out = d;
  return NvFalconStatus::Ok;
}

// --- TLV

NvFalconStatus NvFalconTlv::parse(ConstByteView file) {
  file_ = ConstByteView();
  if (file.size() < 4 || file[0] != 'N' || file[1] != 'V' || file[2] != 'F' || file[3] != 'W') [[unlikely]] return NvFalconStatus::BadImage;
  bool vers = false;
  uint64_t at = 4;
  while (at < file.size()) {
    uint32_t length = 0;
    if (file.size() - at < 8 || !u32_at(file, at + 4, &length)) [[unlikely]] return NvFalconStatus::BadImage;
    const uint64_t payload = at + 8;
    if (length > file.size() - payload) [[unlikely]] return NvFalconStatus::BadImage;
    // A later block with the same tag would make find() ambiguous.
    for (uint64_t other = 4; other < at;) {
      uint32_t other_length = 0;
      (void)u32_at(file, other + 4, &other_length);   // (validated when it was walked)
      if (file[other] == file[at] && file[other + 1] == file[at + 1] && file[other + 2] == file[at + 2] && file[other + 3] == file[at + 3])
        [[unlikely]] {
        return NvFalconStatus::BadImage;
      }
      other += 8 + ((uint64_t{other_length} + 3) & ~uint64_t{3});
    }
    vers |= file[at] == 'V' && file[at + 1] == 'E' && file[at + 2] == 'R' && file[at + 3] == 'S';
    const uint64_t padded = (uint64_t{length} + 3) & ~uint64_t{3};
    // The last block may end the file without its padding.
    at = padded <= file.size() - payload ? payload + padded : file.size();
  }
  if (!vers) [[unlikely]] return NvFalconStatus::BadImage;
  file_ = file;
  return NvFalconStatus::Ok;
}

bool NvFalconTlv::find(const char (&tag)[5], ConstByteView* payload) const {
  if (!payload) [[unlikely]] return false;
  for (uint64_t at = 4; at + 8 <= file_.size();) {
    uint32_t length = 0;
    if (!u32_at(file_, at + 4, &length)) [[unlikely]] return false;
    if (file_[at] == uint8_t(tag[0]) && file_[at + 1] == uint8_t(tag[1]) && file_[at + 2] == uint8_t(tag[2]) && file_[at + 3] == uint8_t(tag[3])) {
      return file_.try_subview(at + 8, length, payload);
    }
    at += 8 + ((uint64_t{length} + 3) & ~uint64_t{3});
  }
  return false;
}

bool NvFalconTlv::u32(const char (&tag)[5], uint32_t* value) const {
  ConstByteView payload;
  if (!value || !find(tag, &payload) || payload.size() != 4) return false;
  return u32_at(payload, 0, value);
}

// --- Signature selection and patching

NvFalconStatus nv_falcon_fuse_register(uint32_t engine_id, uint32_t ucode_id, uint32_t* offset) {
  if (!offset) [[unlikely]] return NvFalconStatus::BadArgument;
  if (ucode_id == 0 || ucode_id > kFuseRegistersPerEngine) [[unlikely]] return NvFalconStatus::BadImage;
  uint32_t base = 0;
  if (engine_id & (1u << reg::kFuseSec2EngineBit)) {
    base = reg::kFuseSec2Base;
  } else if (engine_id & (1u << reg::kFuseNvdecEngineBit)) {
    base = reg::kFuseNvdecBase;
  } else if (engine_id & (1u << reg::kFuseGspEngineBit)) {
    base = reg::kFuseGspBase;
  } else [[unlikely]] {
    return NvFalconStatus::Unsupported;
  }
  *offset = base + (ucode_id - 1) * 4;
  return NvFalconStatus::Ok;
}

NvFalconStatus nv_falcon_read_fuse_version(driver::IRegisterSpace& bar0, uint32_t engine_id, uint32_t ucode_id, uint32_t* version) {
  if (!version) [[unlikely]] return NvFalconStatus::BadArgument;
  uint32_t offset = 0;
  const NvFalconStatus status = nv_falcon_fuse_register(engine_id, ucode_id, &offset);
  if (status != NvFalconStatus::Ok) [[unlikely]] return status;
  const uint32_t value = bar0.read32(offset);
  if (value == 0xffffffffu) [[unlikely]] return NvFalconStatus::DeviceLost;
  if (nv_falcon_priv_error(value)) [[unlikely]] return NvFalconStatus::PrivBlocked;
  *version = nv_falcon_fuse_version(value);
  return NvFalconStatus::Ok;
}

NvFalconStatus nv_falcon_select_hs_v2_signature(uint32_t image_fuse_version, uint32_t fuse_version, uint32_t count, uint32_t* index) {
  if (!index || count == 0) [[unlikely]] return NvFalconStatus::BadArgument;
  if (fuse_version == 0) {
    *index = count - 1;
    return NvFalconStatus::Ok;
  }
  if (image_fuse_version < fuse_version) [[unlikely]] return NvFalconStatus::NoSignature;   // the image is older than the fuse
  const uint32_t selected = image_fuse_version - fuse_version;
  if (selected >= count) [[unlikely]] return NvFalconStatus::NoSignature;
  *index = selected;
  return NvFalconStatus::Ok;
}

NvFalconStatus nv_falcon_select_fwsec_signature(uint16_t signature_versions, uint32_t fuse_version, uint32_t* index) {
  if (!index) [[unlikely]] return NvFalconStatus::BadArgument;
  if (fuse_version >= 16) [[unlikely]] return NvFalconStatus::NoSignature;
  const uint32_t bit = 1u << fuse_version;
  if ((signature_versions & bit) == 0) [[unlikely]] return NvFalconStatus::NoSignature;
  *index = static_cast<uint32_t>(__builtin_popcount(signature_versions & (bit - 1)));
  return NvFalconStatus::Ok;
}

NvFalconStatus nv_falcon_hs_signature(const NvFalconHsImage& image, bool debug_mode, uint32_t index, ConstByteView* out) {
  if (!out) [[unlikely]] return NvFalconStatus::BadArgument;
  if (image.version == 1) {
    if (index != 0) [[unlikely]] return NvFalconStatus::BadArgument;
    *out = debug_mode ? image.debug : image.production;
    return NvFalconStatus::Ok;
  }
  if (image.version != 2) [[unlikely]] return NvFalconStatus::BadArgument;
  if (index >= image.signature_count) [[unlikely]] return NvFalconStatus::NoSignature;
  if (!image.production.try_subview(uint64_t{index} * image.signature_size, image.signature_size, out)) [[unlikely]] {
    return NvFalconStatus::BadImage;
  }
  return NvFalconStatus::Ok;
}

NvFalconStatus nv_falcon_patch_signature(ByteView image, uint32_t location, ConstByteView signature) {
  ByteView target;
  if (!image.try_subview(location, signature.size(), &target)) [[unlikely]] return NvFalconStatus::OutOfRange;
  (void)target.copy_from(signature);   // (the sizes are equal)
  return NvFalconStatus::Ok;
}

}  // namespace hardware::nv_falcon
