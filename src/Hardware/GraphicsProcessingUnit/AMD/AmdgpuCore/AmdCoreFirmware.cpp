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

#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreFirmware.hpp"
#include "Utility/ByteStream.hpp"

namespace hardware::amd_core {

namespace {

constexpr StringView kBin(".bin", 4);

// "amdgpu/gc_<major>_<minor>_<revision>" into `out`.
bool gc_prefix(IpVersion gc, FirmwareName* out) {
  return out->assign("amdgpu/gc_") && out->append_uint(gc.major) && out->push_back('_') && out->append_uint(gc.minor) &&
         out->push_back('_') && out->append_uint(gc.revision);
}

bool is_vi(Chip chip) { return family_of_chip(chip) == Family::kVi; }
bool vega10_or_later(Chip chip) {
  const Family f = family_of_chip(chip);
  return chip == Chip::kIpDiscovery || (f != Family::kUnknown && !family_is_legacy(f));
}

}  // namespace

// --- 8.1 -------------------------------------------------------------------------------------------------------------------------------------

bool firmware_variant_applies(IpVersion mp0, bool psp_loads, bool virtual_function) {
  const uint32_t v = mp0.base();
  return psp_loads && !virtual_function && (v == ip_version(15, 0, 0) || v == ip_version(15, 0, 9));
}

FirmwareVariant firmware_variant(IpVersion mp0, bool psp_loads, bool virtual_function, uint32_t c2pmsg63) {
  if (!firmware_variant_applies(mp0, psp_loads, virtual_function) || c2pmsg63 == 0xFFFFFFFFu) return FirmwareVariant::kPlain;
  const bool alternative = (c2pmsg63 & kVariantAlternativeBit) != 0;
  const bool preproduction = (c2pmsg63 & kVariantPreproductionBit) != 0;
  if (alternative && preproduction) [[unlikely]] return FirmwareVariant::kUnknown;
  if (preproduction) return FirmwareVariant::kPreproduction;
  if (alternative) return FirmwareVariant::kAlternative;
  return FirmwareVariant::kPlain;
}

const char* firmware_variant_suffix(FirmwareVariant variant) {
  switch (variant) {
    case FirmwareVariant::kPlain: return "";
    case FirmwareVariant::kAlternative: return "_l";
    case FirmwareVariant::kPreproduction: return "_p";
    case FirmwareVariant::kUnknown: return nullptr;
  }
  return nullptr;
}

bool firmware_name_with_variant(StringView name, FirmwareVariant variant, FirmwareName* out) {
  const char* suffix = firmware_variant_suffix(variant);
  if (!suffix) [[unlikely]] return false;
  if (name.size() < kBin.size() || !name.ends_with(kBin)) [[unlikely]] return false;
  FirmwareName result;
  if (!result.assign(name.substr(0, name.size() - kBin.size())) || !result.append(StringView(suffix)) || !result.append(kBin)) [[unlikely]] {
    return false;
  }
  *out = result;
  return true;
}

bool imu_image_optional(IpVersion gc, bool psp_loads) {
  const uint32_t v = gc.base();
  return psp_loads && (v == ip_version(11, 7, 0) || v == ip_version(11, 7, 1));
}

// --- 8 names -----------------------------------------------------------------------------------------------------------------------------------

bool gpu_info_firmware_name(Chip chip, const PciIdentity& identity, FirmwareName* out) {
  const char* name = nullptr;
  switch (chip) {
    case Chip::kVega10: name = "vega10"; break;
    case Chip::kVega12: name = "vega12"; break;
    case Chip::kRaven: name = raven_is_raven2(identity) ? "raven2" : raven_is_picasso(identity) ? "picasso" : "raven"; break;
    case Chip::kRenoir: name = "renoir"; break;
    case Chip::kArcturus: name = "arcturus"; break;
    case Chip::kNavi12: name = "navi12"; break;
    default: return false;
  }
  FirmwareName result;
  if (!result.assign("amdgpu/") || !result.append(StringView(name)) || !result.append("_gpu_info.bin")) [[unlikely]] return false;
  *out = result;
  return true;
}

bool mes_unified(IpVersion gc, bool unified_option) {
  const uint32_t v = gc.base();
  if (v >= ip_version(12, 1, 0)) return true;
  return v >= ip_version(12, 0, 0) && unified_option;
}

bool mes_scheduler_firmware_names(IpVersion gc, bool unified, MesFirmwareNames* out) {
  MesFirmwareNames result;
  if (gc.major < 11) [[unlikely]] return false;
  if (gc.major >= 12 && (unified || gc.base() >= ip_version(12, 1, 0))) {
    const uint32_t v = gc.base();
    if (v != ip_version(12, 0, 0) && v != ip_version(12, 0, 1) && v != ip_version(12, 1, 0)) [[unlikely]] return false;
    if (!gc_prefix(gc, &result.names[0]) || !result.names[0].append("_uni_mes.bin")) [[unlikely]] return false;
    result.count = 1;
  } else if (gc.major == 11) {
    if (!gc_prefix(gc, &result.names[0]) || !result.names[0].append("_mes_2.bin")) [[unlikely]] return false;
    if (!gc_prefix(gc, &result.names[1]) || !result.names[1].append("_mes.bin")) [[unlikely]] return false;
    result.count = 2;
  } else {
    if (!gc_prefix(gc, &result.names[0]) || !result.names[0].append("_mes.bin")) [[unlikely]] return false;
    result.count = 1;
  }
  *out = result;
  return true;
}

bool mes_kiq_firmware_name(IpVersion gc, bool unified, FirmwareName* out) {
  if (gc.major < 11 || unified || gc.base() >= ip_version(12, 1, 0)) [[unlikely]] return false;
  FirmwareName result;
  if (!gc_prefix(gc, &result) || !result.append("_mes1.bin")) [[unlikely]] return false;
  *out = result;
  return true;
}

// --- load method -----------------------------------------------------------------------------------------------------------------------------

FirmwareLoadMethod default_load_method(Chip chip) {
  if (is_vi(chip)) return FirmwareLoadMethod::kSmu;
  if (vega10_or_later(chip)) return FirmwareLoadMethod::kPsp;
  return FirmwareLoadMethod::kDirect;
}

FirmwareLoadMethod choose_load_method(Chip chip, IpVersion gc, Optional<FirmwareLoadMethod> requested) {
  const FirmwareLoadMethod fallback = default_load_method(chip);
  if (!requested) return fallback;
  switch (requested.value()) {
    case FirmwareLoadMethod::kDirect: return FirmwareLoadMethod::kDirect;
    case FirmwareLoadMethod::kPsp: return vega10_or_later(chip) ? FirmwareLoadMethod::kPsp : fallback;
    case FirmwareLoadMethod::kSmu: return is_vi(chip) ? FirmwareLoadMethod::kSmu : fallback;
    case FirmwareLoadMethod::kRlcBackdoorAuto: return gc.major >= 11 ? FirmwareLoadMethod::kRlcBackdoorAuto : fallback;
  }
  return fallback;
}

// --- MES version --------------------------------------------------------------------------------------------------------------------------------

uint32_t read_running_mes_version(AmdCoreMmio& mmio, IGrbmSelect& grbm, uint32_t gp3_lo_word, MesPipe pipe) {
  grbm.select(3, uint32_t(pipe), 0, 0);
  const uint32_t value = mmio.read(gp3_lo_word);
  grbm.select(0, 0, 0, 0);
  return value;
}

// --- images ----------------------------------------------------------------------------------------------------------------------------------------

FirmwareImageError parse_common_header(ConstByteView file, CommonFirmwareHeader* out) {
  ByteReader in(file);
  CommonFirmwareHeader h;
  h.size_bytes = in.le32();
  h.header_size_bytes = in.le32();
  h.header_major = in.le16();
  h.header_minor = in.le16();
  h.ip_major = in.le16();
  h.ip_minor = in.le16();
  h.ucode_version = in.le32();
  h.ucode_size_bytes = in.le32();
  h.ucode_array_offset_bytes = in.le32();
  h.crc32 = in.le32();
  if (!in.ok()) [[unlikely]] return FirmwareImageError::kTruncated;
  if (h.size_bytes != file.size()) [[unlikely]] return FirmwareImageError::kSizeMismatch;
  if (h.header_size_bytes < kCommonHeaderBytes || h.header_size_bytes > file.size()) [[unlikely]] return FirmwareImageError::kBadHeader;
  *out = h;
  return FirmwareImageError::kNone;
}

FirmwareImageError parse_mes_image(ConstByteView file, MesImage* out) {
  MesImage image;
  const FirmwareImageError e = parse_common_header(file, &image.common);
  if (e != FirmwareImageError::kNone) [[unlikely]] return e;
  if (image.common.header_major != 1 || image.common.header_size_bytes < kMesHeaderBytes) [[unlikely]] return FirmwareImageError::kBadHeader;
  ByteReader in(file);
  if (!in.seek(kCommonHeaderBytes)) [[unlikely]] return FirmwareImageError::kTruncated;
  image.ucode_version = in.le32();
  const uint32_t ucode_size = in.le32();
  const uint32_t ucode_offset = in.le32();
  image.data_version = in.le32();
  const uint32_t data_size = in.le32();
  const uint32_t data_offset = in.le32();
  const uint32_t uc_lo = in.le32();
  const uint32_t uc_hi = in.le32();
  const uint32_t data_lo = in.le32();
  const uint32_t data_hi = in.le32();
  if (!in.ok()) [[unlikely]] return FirmwareImageError::kTruncated;
  image.ucode_start_address = uint64_t{uc_hi} << 32 | uc_lo;
  image.data_start_address = uint64_t{data_hi} << 32 | data_lo;
  if (ucode_size == 0 || !file.try_subview(ucode_offset, ucode_size, &image.ucode) ||
      !file.try_subview(data_offset, data_size, &image.data)) [[unlikely]] {
    return FirmwareImageError::kBadSection;
  }
  // The image's own version: dword 24 of the payload at ucode_array_offset_bytes.
  ConstByteView payload;
  if (!file.try_subview(image.common.ucode_array_offset_bytes, 25 * 4, &payload) ||
      image.common.ucode_array_offset_bytes < image.common.header_size_bytes) [[unlikely]] {
    return FirmwareImageError::kBadSection;
  }
  ByteReader word(payload);
  if (!word.seek(24 * 4)) [[unlikely]] return FirmwareImageError::kBadSection;
  image.image_version = word.le32() & 0xFFF;
  *out = image;
  return FirmwareImageError::kNone;
}

}  // namespace hardware::amd_core
