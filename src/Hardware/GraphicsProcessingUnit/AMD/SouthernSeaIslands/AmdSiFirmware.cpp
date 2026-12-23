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

#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiFirmware.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwHeader.hpp"
#include "Utility/ByteStream.hpp"

namespace hardware::amd_si {
namespace {

constexpr const char* kKindNames[kFirmwareKindCount] = {"pfp", "me", "ce", "mec", "mec2", "rlc", "mc", "sdma", "sdma1", "smc"};
constexpr const char* kSetNames[kFirmwareSetCount] = {"amdgpu", "radeon", "radeon legacy"};

// 8.1: legacy CP images of GFX7 carry 96-word jump tables at word 2048 (PFP, ME, CE) and 4096 (MEC).
constexpr uint32_t kLegacyJumpTableWords = 96;
constexpr uint32_t kLegacyCpJumpTable = 2048;
constexpr uint32_t kLegacyMecJumpTable = 4096;

FirmwareError from_header(amd_fw::HeaderError error) {
  switch (error) {
    case amd_fw::HeaderError::None: return FirmwareError::None;
    case amd_fw::HeaderError::Truncated: return FirmwareError::Truncated;
    case amd_fw::HeaderError::SizeMismatch: return FirmwareError::SizeMismatch;
    case amd_fw::HeaderError::BadVersion: return FirmwareError::BadVersion;
    default: return FirmwareError::BadOffset;
  }
}

bool is_cp(FirmwareKind kind) {
  return kind == FirmwareKind::Pfp || kind == FirmwareKind::Me || kind == FirmwareKind::Ce || kind == FirmwareKind::Mec ||
         kind == FirmwareKind::Mec2;
}

template <uint32_t N>
bool any_of(uint16_t value, const uint16_t (&values)[N]) {
  for (uint16_t v : values) {
    if (v == value) return true;
  }
  return false;
}
constexpr uint16_t kPitcairnK[] = {0x6810, 0x6811};
constexpr uint16_t kVerdeK87[] = {0x6823, 0x682B};
constexpr uint16_t kOlandK81[] = {0x6600, 0x6604, 0x6605, 0x6610};
constexpr uint16_t kHainanK83[] = {0x6660, 0x6663, 0x6665, 0x6667};

}  // namespace

const char* firmware_kind_name(FirmwareKind kind) {
  const uint32_t i = static_cast<uint32_t>(kind);
  return i < kFirmwareKindCount ? kKindNames[i] : "unknown";
}

const char* firmware_set_name(FirmwareSet set) {
  const uint32_t i = static_cast<uint32_t>(set);
  return i < kFirmwareSetCount ? kSetNames[i] : "unknown";
}

const char* firmware_error_name(FirmwareError error) {
  switch (error) {
    case FirmwareError::None: return "ok";
    case FirmwareError::NotFound: return "not found";
    case FirmwareError::Truncated: return "truncated";
    case FirmwareError::SizeMismatch: return "size mismatch";
    case FirmwareError::BadVersion: return "bad header version";
    case FirmwareError::BadOffset: return "bad offset";
    case FirmwareError::BadLegacySize: return "bad legacy size";
    case FirmwareError::NotApplicable: return "not applicable";
    case FirmwareError::OutOfMemory: return "out of memory";
  }
  return "unknown";
}

bool firmware_applies(Chip chip, FirmwareKind kind) {
  const ChipInfo& info = chip_info(chip);
  switch (kind) {
    case FirmwareKind::Pfp:
    case FirmwareKind::Me:
    case FirmwareKind::Ce:
    case FirmwareKind::Rlc: return chip != Chip::Count;
    case FirmwareKind::Mec:
    case FirmwareKind::Sdma:
    case FirmwareKind::Sdma1: return is_gfx7(info);
    case FirmwareKind::Mec2: return chip == Chip::Kaveri;
    case FirmwareKind::Mc:
    case FirmwareKind::Smc: return !info.apu;
    case FirmwareKind::Count: break;
  }
  return false;
}

bool uses_si58_mc(Chip chip, uint32_t mc_seq_misc0) {
  return !is_gfx7(chip_info(chip)) && ((mc_seq_misc0 & 0xFF000000u) >> 24) == 0x58;
}

const char* smc_stem(const FirmwareSelection& s, bool radeon_rules) {
  const uint16_t d = s.device;
  const uint8_t r = s.revision;
  switch (s.chip) {
    case Chip::Tahiti: return "tahiti";
    case Chip::Pitcairn: return r == 0x81 && any_of(d, kPitcairnK) ? "pitcairn_k" : "pitcairn";
    case Chip::CapeVerde: {
      const bool k = (d == 0x6820 && (r == 0x81 || r == 0x83)) || (d == 0x6821 && (r == 0x83 || r == 0x87)) ||
                     (r == 0x87 && any_of(d, kVerdeK87));
      return k ? "verde_k" : "verde";
    }
    case Chip::Oland: {
      const bool k = (r == 0x81 && any_of(d, kOlandK81)) || (r == 0x83 && d == 0x6610);
      return k ? "oland_k" : "oland";
    }
    case Chip::Hainan:
      if (r == 0xC3 && d == 0x6665) return "banks_k_2";
      if ((r == 0x81 && d == 0x6660) || (r == 0x83 && any_of(d, kHainanK83))) return "hainan_k";
      return "hainan";
    case Chip::Bonaire: return radeon_rules && (r == 0x80 || r == 0x81 || d == 0x665F) ? "bonaire_k" : "bonaire";
    case Chip::Hawaii: return radeon_rules && r == 0x80 ? "hawaii_k" : "hawaii";
    default: return nullptr;   // the APUs have no SMC image
  }
}

FirmwareNames firmware_names(const FirmwareSelection& selection, FirmwareSet set, FirmwareKind kind) {
  FirmwareNames out;
  if (!firmware_applies(selection.chip, kind)) return out;
  const ChipInfo& info = chip_info(selection.chip);
  auto add = [&out](StringView directory, StringView stem, StringView suffix) {
    if (out.count >= kMaxFirmwareNames) return;
    FirmwareName& name = out.names[out.count];
    name.clear();
    if (name.append(directory) && name.append(stem) && name.append(suffix) && name.append(".bin")) ++out.count;
  };
  const StringView directory = set == FirmwareSet::Amdgpu ? StringView("amdgpu/") : StringView("radeon/");
  if (set == FirmwareSet::RadeonLegacy) {
    // Upper-case chip prefix, lower-case image; mc2 before mc; no mec2, no sdma1, no si58, no _k_ SMC (8.1 gives the variants as new files).
    switch (kind) {
      case FirmwareKind::Mec2:
      case FirmwareKind::Sdma1: return out;
      case FirmwareKind::Mc:
        add(directory, info.legacy_firmware, "_mc2");
        add(directory, info.legacy_firmware, "_mc");
        return out;
      default: break;
    }
    FirmwareName suffix;
    (void)suffix.append("_");
    (void)suffix.append(firmware_kind_name(kind));
    add(directory, info.legacy_firmware, suffix);
    return out;
  }
  switch (kind) {
    case FirmwareKind::Sdma1:
      if (set == FirmwareSet::Amdgpu) add(directory, info.firmware, "_sdma1");   // radeon uses one image for both engines
      return out;
    case FirmwareKind::Mc:
      if (uses_si58_mc(selection.chip, selection.mc_seq_misc0)) {
        add(directory, "si58", "_mc");
      } else {
        add(directory, info.firmware, "_mc");
      }
      return out;
    case FirmwareKind::Smc: {
      const char* stem = smc_stem(selection, set == FirmwareSet::Radeon);
      if (stem) add(directory, stem, "_smc");
      return out;
    }
    default: break;
  }
  FirmwareName suffix;
  (void)suffix.append("_");
  (void)suffix.append(firmware_kind_name(kind));
  add(directory, info.firmware, suffix);
  return out;
}

uint32_t legacy_words(Chip chip, FirmwareKind kind) {
  if (!firmware_applies(chip, kind)) return 0;
  const ChipInfo& info = chip_info(chip);
  switch (kind) {
    case FirmwareKind::Pfp:
    case FirmwareKind::Me:
    case FirmwareKind::Ce: return 2144;
    case FirmwareKind::Mec:
    case FirmwareKind::Mec2: return 4192;
    case FirmwareKind::Rlc: return info.apu ? 2560 : 2048;
    case FirmwareKind::Mc: return chip == Chip::Bonaire ? 7866 : chip == Chip::Hawaii ? 7933 : 7769;
    case FirmwareKind::Sdma:
    case FirmwareKind::Sdma1: return 1050;
    default: return 0;
  }
}

uint32_t legacy_mc2_words(Chip chip) {
  switch (chip) {
    case Chip::Tahiti: return 7808;
    case Chip::Pitcairn: return 7775;
    case Chip::CapeVerde: return 7875;
    case Chip::Oland:
    case Chip::Hainan: return 7863;
    case Chip::Bonaire: return 7948;
    case Chip::Hawaii: return 8091;
    default: return 0;
  }
}

uint32_t legacy_smc_bytes(Chip chip) {
  switch (chip) {
    case Chip::Tahiti: return 0xF458;
    case Chip::Pitcairn: return 0xE9F4;
    case Chip::CapeVerde: return 0xEBE4;
    case Chip::Oland: return 0xE7B4;
    case Chip::Hainan: return 0xE67C;
    case Chip::Bonaire:
    case Chip::Hawaii: return 0x1FDEC;
    default: return 0;
  }
}

uint32_t legacy_smc_start(Generation generation) { return generation == Generation::Gfx6 ? 0x10000 : 0x20000; }

// --- AmdSiFirmwareImage

void AmdSiFirmwareImage::clear() {
  file_.clear();
  present_ = false;
  kind_ = FirmwareKind::Count;
  set_ = FirmwareSet::Count;
  payload_ = ConstByteView();
  mc_io_ = ConstByteView();
  ucode_version_ = feature_version_ = jt_offset_ = jt_words_ = smc_start_ = rlc_save_restore_ = rlc_clear_state_ = 0;
}

uint32_t AmdSiFirmwareImage::word(uint32_t index) const {
  ConstByteView bytes;
  if (!payload_.try_subview(uint64_t{index} * 4, 4, &bytes)) [[unlikely]] return 0;
  if (legacy()) return (uint32_t{bytes[0]} << 24) | (uint32_t{bytes[1]} << 16) | (uint32_t{bytes[2]} << 8) | bytes[3];
  return uint32_t{bytes[0]} | (uint32_t{bytes[1]} << 8) | (uint32_t{bytes[2]} << 16) | (uint32_t{bytes[3]} << 24);
}

void AmdSiFirmwareImage::mc_io_pair(uint32_t index, uint32_t* register_index, uint32_t* data) const {
  ConstByteView pair;
  if (!mc_io_.try_subview(uint64_t{index} * 8, 8, &pair)) [[unlikely]] {
    *register_index = *data = 0;
    return;
  }
  ByteReader reader(pair);
  *register_index = reader.le32();
  *data = reader.le32();
}

FirmwareError AmdSiFirmwareImage::parse(Chip chip, FirmwareKind kind, FirmwareSet set, ConstByteView file) {
  clear();
  if (!firmware_applies(chip, kind) || set == FirmwareSet::Count) [[unlikely]] return FirmwareError::NotApplicable;
  if (!file_.append(file)) [[unlikely]] {
    clear();
    return FirmwareError::OutOfMemory;
  }
  set_ = set;
  kind_ = kind;
  const FirmwareError error = legacy_format(set) ? parse_legacy(chip, kind) : parse_new(chip, kind);
  if (error != FirmwareError::None) [[unlikely]] {
    clear();
    return error;
  }
  present_ = true;
  return FirmwareError::None;
}

FirmwareError AmdSiFirmwareImage::parse_legacy(Chip chip, FirmwareKind kind) {
  const ConstByteView file = file_.view();
  if (kind == FirmwareKind::Smc) {
    if (file.size() != legacy_smc_bytes(chip)) [[unlikely]] return FirmwareError::BadLegacySize;
    payload_ = file;
    smc_start_ = legacy_smc_start(chip_info(chip).generation);
    return FirmwareError::None;
  }
  const uint64_t words = file.size() / 4;
  bool size_ok = (file.size() & 3) == 0 && words == legacy_words(chip, kind);
  if (kind == FirmwareKind::Mc) size_ok = (file.size() & 3) == 0 && (words == legacy_words(chip, kind) || words == legacy_mc2_words(chip));
  if (!size_ok) [[unlikely]] return FirmwareError::BadLegacySize;
  payload_ = file;
  if (is_gfx7(chip_info(chip)) && is_cp(kind)) {
    jt_offset_ = kind == FirmwareKind::Mec || kind == FirmwareKind::Mec2 ? kLegacyMecJumpTable : kLegacyCpJumpTable;
    jt_words_ = kLegacyJumpTableWords;
    if (uint64_t{jt_offset_} + jt_words_ > words) [[unlikely]] return FirmwareError::BadLegacySize;
  }
  return FirmwareError::None;
}

FirmwareError AmdSiFirmwareImage::parse_new(Chip chip, FirmwareKind kind) {
  const ConstByteView file = file_.view();
  switch (kind) {
    case FirmwareKind::Pfp:
    case FirmwareKind::Me:
    case FirmwareKind::Ce:
    case FirmwareKind::Mec:
    case FirmwareKind::Mec2: {
      amd_fw::GfxV1 gfx;
      const FirmwareError error = from_header(amd_fw::parse_gfx_v1(file, &gfx));
      if (error != FirmwareError::None) [[unlikely]] return error;
      payload_ = gfx.payload;
      ucode_version_ = gfx.header.ucode_version;
      feature_version_ = gfx.feature_version;
      jt_offset_ = gfx.jt_offset;
      jt_words_ = gfx.jt_size;
      break;
    }
    case FirmwareKind::Rlc: {
      amd_fw::RlcV1 rlc;
      const FirmwareError error = from_header(amd_fw::parse_rlc_v1(file, &rlc));
      if (error != FirmwareError::None) [[unlikely]] return error;
      payload_ = rlc.payload;
      ucode_version_ = rlc.header.ucode_version;
      feature_version_ = rlc.feature_version;
      rlc_save_restore_ = rlc.save_and_restore_offset;
      rlc_clear_state_ = rlc.clear_state_descriptor_offset;
      break;
    }
    case FirmwareKind::Smc: {
      amd_fw::SmcHeader smc;
      const FirmwareError error = from_header(amd_fw::parse_smc(file, &smc));
      if (error != FirmwareError::None) [[unlikely]] return error;
      if (smc.header.header_major != 1) [[unlikely]] return FirmwareError::BadVersion;   // 8.2: SMC v1.0 on these chips
      payload_ = smc.payload;
      ucode_version_ = smc.header.ucode_version;
      smc_start_ = smc.ucode_start_addr;
      break;
    }
    case FirmwareKind::Mc:
    case FirmwareKind::Sdma:
    case FirmwareKind::Sdma1: {
      amd_fw::CommonHeader header;
      ConstByteView payload;
      const FirmwareError error = from_header(amd_fw::parse_common(file, &header, &payload));
      if (error != FirmwareError::None) [[unlikely]] return error;
      if (header.header_major != 1) [[unlikely]] return FirmwareError::BadVersion;
      ByteReader reader(file);
      if (!reader.skip(amd_fw::kCommonHeaderBytes)) [[unlikely]] return FirmwareError::Truncated;
      payload_ = payload;
      ucode_version_ = header.ucode_version;
      if (kind == FirmwareKind::Mc) {
        const uint32_t io_bytes = reader.le32(), io_offset = reader.le32();
        if (!reader.ok()) [[unlikely]] return FirmwareError::Truncated;
        if ((io_bytes & 7) != 0 || !driver::firmware_slice(file, io_offset, io_bytes, &mc_io_)) [[unlikely]] return FirmwareError::BadOffset;
      } else {
        feature_version_ = reader.le32();
        (void)reader.le32();   // ucode_change_version
        jt_offset_ = reader.le32();
        jt_words_ = reader.le32();
        if (!reader.ok()) [[unlikely]] return FirmwareError::Truncated;
      }
      break;
    }
    case FirmwareKind::Count: return FirmwareError::NotApplicable;
  }
  (void)chip;
  if ((payload_.size() & 3) != 0 || payload_.empty()) [[unlikely]] return FirmwareError::BadOffset;
  if (uint64_t{jt_offset_} + jt_words_ > payload_.size() / 4) [[unlikely]] return FirmwareError::BadOffset;
  return FirmwareError::None;
}

// --- AmdSiFirmware

AmdSiFirmware::AmdSiFirmware(allocators::IAllocator& allocator)
    : scratch_(allocator),
      images_{AmdSiFirmwareImage(allocator), AmdSiFirmwareImage(allocator), AmdSiFirmwareImage(allocator), AmdSiFirmwareImage(allocator),
              AmdSiFirmwareImage(allocator), AmdSiFirmwareImage(allocator), AmdSiFirmwareImage(allocator), AmdSiFirmwareImage(allocator),
              AmdSiFirmwareImage(allocator), AmdSiFirmwareImage(allocator)} {}

void AmdSiFirmware::clear() {
  for (AmdSiFirmwareImage& image : images_) image.clear();
  scratch_.clear();
  loaded_ = false;
  set_ = FirmwareSet::Count;
}

const AmdSiFirmwareImage& AmdSiFirmware::image(FirmwareKind kind) const {
  const uint32_t i = static_cast<uint32_t>(kind);
  if (i >= kFirmwareKindCount) return images_[0];
  if (kind == FirmwareKind::Mec2 && !images_[i].present()) return images_[static_cast<uint32_t>(FirmwareKind::Mec)];
  if (kind == FirmwareKind::Sdma1 && !images_[i].present()) return images_[static_cast<uint32_t>(FirmwareKind::Sdma)];
  return images_[i];
}

uint8_t AmdSiFirmware::indirect_buffer_opcode(Generation generation) const {
  if (generation == Generation::Gfx7) return 0x3F;
  return set_ == FirmwareSet::Amdgpu ? 0x3F : 0x32;
}

FirmwareError AmdSiFirmware::load_one(driver::IFirmwareSource& source, const FirmwareSelection& selection, FirmwareKind kind, FirmwareSet set,
                                      AmdSiFirmwareImage& image, FirmwareName* first_name) {
  const FirmwareNames names = firmware_names(selection, set, kind);
  if (first_name) {
    first_name->clear();
    if (names.count > 0) (void)first_name->assign(names.names[0].view());
  }
  if (names.count == 0) return FirmwareError::NotFound;
  StringView views[kMaxFirmwareNames];
  for (uint32_t i = 0; i < names.count; ++i) views[i] = names.names[i].view();
  if (!source.read_first(ArrayView<const StringView>(views, names.count), scratch_)) return FirmwareError::NotFound;
  const FirmwareError error = image.parse(selection.chip, kind, set, scratch_.view());
  scratch_.clear();
  return error;
}

AmdSiFirmware::Result AmdSiFirmware::load(driver::IFirmwareSource& source, const FirmwareSelection& selection, bool mc_running) {
  clear();
  Result result;
  if (selection.chip == Chip::Count) [[unlikely]] {
    result.error = FirmwareError::NotApplicable;
    return result;
  }
  // The set is the first one whose PFP image is there and parses (8.1: one format per device).
  FirmwareSet chosen = FirmwareSet::Count;
  FirmwareError pfp_error = FirmwareError::NotFound;
  for (uint32_t s = 0; s < kFirmwareSetCount && chosen == FirmwareSet::Count; ++s) {
    const FirmwareSet set = static_cast<FirmwareSet>(s);
    FirmwareName name;
    const FirmwareError error = load_one(source, selection, FirmwareKind::Pfp, set, images_[0], s == 0 ? &result.name : &name);
    if (error == FirmwareError::None) {
      chosen = set;
    } else if (error != FirmwareError::NotFound && pfp_error == FirmwareError::NotFound) {
      pfp_error = error;   // a file that is there but broken is the more useful report
    }
  }
  if (chosen == FirmwareSet::Count) [[unlikely]] {
    result.error = pfp_error;
    result.failed = FirmwareKind::Pfp;
    clear();
    return result;
  }
  for (uint32_t k = 1; k < kFirmwareKindCount; ++k) {
    const FirmwareKind kind = static_cast<FirmwareKind>(k);
    if (!firmware_applies(selection.chip, kind)) continue;
    FirmwareName name;
    const FirmwareError error = load_one(source, selection, kind, chosen, images_[k], &name);
    if (error == FirmwareError::None) continue;
    const bool optional_missing = error == FirmwareError::NotFound &&
                                  (kind == FirmwareKind::Mec2 || kind == FirmwareKind::Sdma1 || kind == FirmwareKind::Smc ||
                                   (kind == FirmwareKind::Mc && mc_running));
    if (optional_missing) {
      result.smc_missing |= kind == FirmwareKind::Smc;
      result.mc_missing |= kind == FirmwareKind::Mc;
      continue;
    }
    result.error = error;
    result.failed = kind;
    result.name = name;
    result.mc_missing = kind == FirmwareKind::Mc && error == FirmwareError::NotFound;
    clear();
    return result;
  }
  set_ = chosen;
  loaded_ = true;
  return result;
}

}  // namespace hardware::amd_si
