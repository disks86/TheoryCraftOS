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
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisFirmware.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisRegisters.hpp"
#include "Utility/ByteStream.hpp"

namespace hardware::amd_polaris {
namespace {

using amd_fw::HeaderError;

// [offset, offset + size) inside `data`, without overflow.
[[nodiscard]] bool slice(ConstByteView data, uint64_t offset, uint64_t size, ConstByteView* out) {
  if (offset > data.size() || size > data.size() - offset) [[unlikely]] return false;
  *out = data.subview(offset, size);
  return true;
}

// A dword array of the file: inside it and a whole number of dwords.
[[nodiscard]] bool word_array(ConstByteView file, uint32_t offset, uint32_t size, ConstByteView* out) {
  if ((size & 3) != 0) [[unlikely]] return false;
  return slice(file, offset, size, out);
}

ByteReader after_common(ConstByteView file) {
  ByteReader reader(file);
  (void)reader.skip(amd_fw::kCommonHeaderBytes);
  return reader;
}

bool set_name(amd_fw::FirmwareName* name, const char* prefix, const char* suffix, bool second) {
  name->clear();
  bool ok = name->append(StringView("amdgpu/"));
  ok &= name->append(StringView(prefix));
  ok &= name->push_back('_');
  ok &= name->append(StringView(suffix));
  if (second) ok &= name->append(StringView("_2"));
  ok &= name->append(StringView(".bin"));
  return ok;
}

}  // namespace

const char* image_suffix(Image image) {
  switch (image) {
    case Image::Pfp: return "pfp";
    case Image::Me: return "me";
    case Image::Ce: return "ce";
    case Image::Mec: return "mec";
    case Image::Mec2: return "mec2";
    case Image::Rlc: return "rlc";
    case Image::Sdma0: return "sdma";
    case Image::Sdma1: return "sdma1";
    case Image::Mc: return "mc";
    case Image::Count: break;
  }
  return "?";
}

bool image_used(const ChipInfo& info, Image image) {
  switch (image) {
    case Image::Mec2: return info.mec2_image;
    case Image::Sdma1: return info.sdma_engines > 1;
    case Image::Mc: return info.mc_firmware;
    case Image::Count: return false;
    default: return true;
  }
}

bool needs_mc_io_debug_probe(const ChipInfo& info, const Variants& variants) { return info.chip == Chip::Polaris12 && !variants.p23; }

bool firmware_candidates(const ChipInfo& info, const Variants& variants, Image image, uint32_t mc_io_debug_up159, FirmwareCandidates* out) {
  if (!image_used(info, image)) [[unlikely]] return false;
  FirmwareCandidates c;
  if (image == Image::Mc) {
    const char* suffix = "mc";
    if ((info.chip == Chip::Polaris11 && (variants.p21 || variants.p31)) || (info.chip == Chip::Polaris10 && variants.p30) ||
        (info.chip == Chip::Polaris12 && variants.p23)) {
      suffix = "k_mc";
    } else if (needs_mc_io_debug_probe(info, variants) && mc_io_debug_up159 == kPolaris12Mc32Signature) {
      suffix = "32_mc";
    }
    if (!set_name(&c.names[0], info.firmware_prefix, suffix, false)) [[unlikely]] return false;
    c.count = 1;
    *out = c;
    return true;
  }
  const bool cp = image == Image::Pfp || image == Image::Me || image == Image::Ce || image == Image::Mec || image == Image::Mec2;
  if (cp && info.polaris_names) {
    if (!set_name(&c.names[c.count++], info.firmware_prefix, image_suffix(image), true)) [[unlikely]] return false;
  }
  if (!set_name(&c.names[c.count++], info.firmware_prefix, image_suffix(image), false)) [[unlikely]] return false;
  *out = c;
  return true;
}

HeaderError parse_rlc_v2(ConstByteView file, RlcV2* out) {
  RlcV2 r;
  HeaderError error = amd_fw::parse_common(file, &r.header, &r.payload);
  if (error != HeaderError::None) [[unlikely]] return error;
  if (r.header.header_major != 2) [[unlikely]] return HeaderError::BadVersion;
  ByteReader reader = after_common(file);
  uint32_t* const fields[] = {&r.feature_version, &r.jt_offset, &r.jt_size, &r.save_and_restore_offset, &r.clear_state_descriptor_offset,
                              &r.avail_scratch_ram_locations, &r.reg_restore_list_size, &r.reg_list_format_start,
                              &r.reg_list_format_separate_start, &r.starting_offsets_start, &r.reg_list_format_size_bytes,
                              &r.reg_list_format_array_offset_bytes, &r.reg_list_size_bytes, &r.reg_list_array_offset_bytes,
                              &r.reg_list_format_separate_size_bytes, &r.reg_list_format_separate_array_offset_bytes,
                              &r.reg_list_separate_size_bytes, &r.reg_list_separate_array_offset_bytes};
  for (uint32_t* field : fields) *field = reader.le32();
  if (!reader.ok()) [[unlikely]] return HeaderError::Truncated;
  if (!word_array(file, r.reg_list_format_array_offset_bytes, r.reg_list_format_size_bytes, &r.format) ||
      !word_array(file, r.reg_list_array_offset_bytes, r.reg_list_size_bytes, &r.restore) ||
      !word_array(file, r.reg_list_format_separate_array_offset_bytes, r.reg_list_format_separate_size_bytes, &r.format_separate) ||
      !word_array(file, r.reg_list_separate_array_offset_bytes, r.reg_list_separate_size_bytes, &r.restore_separate)) [[unlikely]] {
    return HeaderError::BadOffset;
  }
  if (r.jt_size != 0 && !slice(r.payload, uint64_t{r.jt_offset} * 4, uint64_t{r.jt_size} * 4, &r.jump_table)) [[unlikely]] {
    return HeaderError::BadOffset;
  }
  *out = r;
  return HeaderError::None;
}

HeaderError parse_sdma_v1(ConstByteView file, SdmaV1* out) {
  SdmaV1 s;
  HeaderError error = amd_fw::parse_common(file, &s.header, &s.payload);
  if (error != HeaderError::None) [[unlikely]] return error;
  if (s.header.header_major != 1 || s.header.header_minor > 1) [[unlikely]] return HeaderError::BadVersion;
  ByteReader reader = after_common(file);
  s.feature_version = reader.le32();
  s.change_version = reader.le32();
  s.jt_offset = reader.le32();
  s.jt_size = reader.le32();
  if (s.header.header_minor == 1) s.digest_size = reader.le32();
  if (!reader.ok()) [[unlikely]] return HeaderError::Truncated;
  if (s.jt_size != 0 && !slice(s.payload, uint64_t{s.jt_offset} * 4, uint64_t{s.jt_size} * 4, &s.jump_table)) [[unlikely]] {
    return HeaderError::BadOffset;
  }
  *out = s;
  return HeaderError::None;
}

HeaderError parse_mc_v1(ConstByteView file, McV1* out) {
  McV1 m;
  HeaderError error = amd_fw::parse_common(file, &m.header, &m.payload);
  if (error != HeaderError::None) [[unlikely]] return error;
  if (m.header.header_major != 1) [[unlikely]] return HeaderError::BadVersion;
  ByteReader reader = after_common(file);
  const uint32_t io_size = reader.le32(), io_offset = reader.le32();
  if (!reader.ok()) [[unlikely]] return HeaderError::Truncated;
  if ((io_size & 7) != 0 || (m.payload.size() & 3) != 0 || !slice(file, io_offset, io_size, &m.io_debug)) [[unlikely]] {
    return HeaderError::BadOffset;
  }
  m.io_debug_pairs = io_size / 8;
  *out = m;
  return HeaderError::None;
}

bool McV1::pair(uint32_t i, uint32_t* index, uint32_t* data) const {
  if (i >= io_debug_pairs) [[unlikely]] return false;
  *index = word_at(io_debug, uint64_t{i} * 2);
  *data = word_at(io_debug, uint64_t{i} * 2 + 1);
  return true;
}

uint32_t word_at(ConstByteView words, uint64_t i) {
  ConstByteView bytes;
  if (i >= words.size() / 4 || !slice(words, i * 4, 4, &bytes)) [[unlikely]] return 0;
  return uint32_t{bytes[0]} | (uint32_t{bytes[1]} << 8) | (uint32_t{bytes[2]} << 16) | (uint32_t{bytes[3]} << 24);
}

TocOrder toc_order(bool sriov) {
  TocOrder order;
  constexpr UcodeId kOrder[] = {UcodeId::RlcG, UcodeId::CpCe, UcodeId::CpPfp, UcodeId::CpMe, UcodeId::CpMec,
                                UcodeId::CpMecJt1, UcodeId::CpMecJt2, UcodeId::Sdma0, UcodeId::Sdma1};
  for (const UcodeId id : kOrder) order.ids[order.count++] = id;
  if (sriov) order.ids[order.count++] = UcodeId::MecStorage;
  return order;
}

uint32_t load_ucode_mask(Chip chip) {
  uint32_t mask = ucode_bit(UcodeId::RlcG) | ucode_bit(UcodeId::Sdma0) | ucode_bit(UcodeId::Sdma1) | ucode_bit(UcodeId::CpCe) |
                  ucode_bit(UcodeId::CpMe) | ucode_bit(UcodeId::CpPfp) | ucode_bit(UcodeId::CpMec);
  if (chip == Chip::Topaz) mask |= ucode_bit(UcodeId::CpMecJt1) | ucode_bit(UcodeId::CpMecJt2);
  return mask;
}

bool build_smu7_toc(ArrayView<const TocImage> images, bool sriov, ByteView out, uint32_t* bytes_written) {
  if (images.size() > kTocMaxEntries) [[unlikely]] return false;
  const uint64_t bytes = kTocHeaderBytes + images.size() * kTocEntryBytes;
  if (out.size() < bytes) [[unlikely]] return false;
  ByteWriter writer(out);
  writer.le32(1);
  writer.le32(static_cast<uint32_t>(images.size()));
  for (const TocImage& image : images) {
    if (sriov && image.size_bytes < kSriovDigestBytes) [[unlikely]] return false;
    const bool flagged = image.id == UcodeId::RlcG || image.id == UcodeId::CpMec;
    writer.le16(static_cast<uint16_t>(image.id));
    writer.le16(static_cast<uint16_t>(image.ucode_version));
    writer.le32(static_cast<uint32_t>(image.gpu_address >> 32));
    writer.le32(static_cast<uint32_t>(image.gpu_address));
    writer.le32(0);
    writer.le32(0);
    writer.le32(sriov ? image.size_bytes - kSriovDigestBytes : image.size_bytes);
    writer.le16(flagged ? 1 : 0);
    writer.le16(0);
  }
  if (!writer.ok()) [[unlikely]] return false;
  *bytes_written = static_cast<uint32_t>(bytes);
  return true;
}

const char* rlc_list_error_name(RlcListError error) {
  switch (error) {
    case RlcListError::None: return "none";
    case RlcListError::BadSize: return "bad size";
    case RlcListError::Truncated: return "truncated";
    case RlcListError::TooManySelectors: return "too many index selectors";
    case RlcListError::TooManyBlocks: return "too many indirect blocks";
  }
  return "?";
}

RlcListError process_register_list_format(ConstByteView format, ArrayView<uint32_t> out, RlcListLayout* layout) {
  const uint64_t n = word_count(format);
  if (out.size() != n || n < kRlcDirectListWords) [[unlikely]] return RlcListError::BadSize;
  for (uint64_t i = 0; i < n; ++i) out[i] = word_at(format, i);
  RlcListLayout l;
  uint64_t i = kRlcDirectListWords;
  while (i < n) {
    if (l.block_count + 1 >= kRlcBlockSlots) [[unlikely]] return RlcListError::TooManyBlocks;
    l.block_starts[l.block_count++] = static_cast<uint32_t>(i);
    while (true) {
      if (i >= n) [[unlikely]] return RlcListError::Truncated;   // no terminator
      if (out[i] == kRlcListTerminator) {
        ++i;
        break;
      }
      if (n - i < 3) [[unlikely]] return RlcListError::Truncated;
      const uint32_t selector = out[i + 2];
      uint32_t position = 0;
      while (position < l.selector_count && l.selectors[position] != selector) ++position;
      if (position == l.selector_count) {
        if (l.selector_count + 1 >= kRlcSelectorSlots) [[unlikely]] return RlcListError::TooManySelectors;
        l.selectors[l.selector_count++] = selector;
      }
      out[i + 2] = position;
      i += 3;
    }
  }
  *layout = l;
  return RlcListError::None;
}

void upload_rlc_lists(AmdPolarisAccess& access, const RlcV2& rlc, ArrayView<const uint32_t> format, const RlcListLayout& layout) {
  // Step 2: the restore list through the auto-incrementing SRM ARAM port.
  access.update(reg::kRlcSrmCntl, reg::kRlcSrmCntl_AutoIncrAddr.mask(), reg::kRlcSrmCntl_AutoIncrAddr.mask());
  access.write(reg::kRlcSrmAramAddr, 0);
  const uint64_t restore_words = word_count(rlc.restore);
  for (uint64_t i = 0; i < restore_words; ++i) access.write(reg::kRlcSrmAramData, word_at(rlc.restore, i));
  // Step 3: the processed format list.
  access.rlc_scratch_write(rlc.reg_list_format_start, format);
  // Step 4: the restore-list length in pairs.
  access.write(reg::kRlcGpmScratchAddr, rlc.reg_restore_list_size);
  access.write(reg::kRlcGpmScratchData, static_cast<uint32_t>(restore_words / 2));
  // Step 5: every slot of the block-start table, unused ones 0.
  access.rlc_scratch_write(rlc.starting_offsets_start, layout.block_starts);
  // Step 6: the selectors.
  for (uint32_t i = 0; i < layout.selector_count && i < kRlcSelectorSlots; ++i) {
    const uint32_t selector = layout.selectors[i];
    if (selector == 0) continue;
    access.write(reg::kRlcSrmIndexCntlAddr0 + i, selector & 0x3FFFF);
    access.write(reg::kRlcSrmIndexCntlData0 + i, selector >> 20);
  }
}

uint32_t cp_jump_table_buffer_bytes(Chip chip) {
  if (chip != Chip::Carrizo && chip != Chip::Stoney) return 0;
  constexpr uint32_t kTables = 96 * 5 * 4;
  return ((kTables + 2047) & ~2047u) + 64 * 1024;
}

uint32_t cp_jump_table_count(Chip chip) {
  if (chip == Chip::Carrizo) return 5;
  return chip == Chip::Stoney ? 4 : 0;
}

}  // namespace hardware::amd_polaris
