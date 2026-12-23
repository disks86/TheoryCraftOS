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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/Falcon/NvFalconFirmwareNames.hpp"

namespace hardware::nv_falcon {
namespace {

using F = NvFalconFirmwareFile;
using G = NvFalconGeneration;

struct FileRow {
  F file;
  const char* path;      // below nvidia/<chip>/
  const char* variant;   // the newer `-1` name tried first on GP102..GP107, or null
};

// Indexed by NvFalconFirmwareFile.
constexpr FileRow kFiles[] = {
    {F::AcrBootloader, "acr/bl.bin", nullptr},
    {F::AcrLoad, "acr/ucode_load.bin", nullptr},
    {F::AcrUnloadBootloader, "acr/unload_bl.bin", nullptr},
    {F::AcrUnload, "acr/ucode_unload.bin", nullptr},
    {F::AcrAhesasc, "acr/ucode_ahesasc.bin", nullptr},
    {F::AcrAsb, "acr/ucode_asb.bin", nullptr},
    {F::PmuDesc, "pmu/desc.bin", nullptr},
    {F::PmuImage, "pmu/image.bin", nullptr},
    {F::PmuSig, "pmu/sig.bin", nullptr},
    {F::Sec2Desc, "sec2/desc.bin", "sec2/desc-1.bin"},
    {F::Sec2Image, "sec2/image.bin", "sec2/image-1.bin"},
    {F::Sec2Sig, "sec2/sig.bin", "sec2/sig-1.bin"},
    {F::Sec2HsBootloaderSig, "sec2/hs_bl_sig.bin", nullptr},
    {F::FecsBootloader, "gr/fecs_bl.bin", nullptr},
    {F::FecsInst, "gr/fecs_inst.bin", nullptr},
    {F::FecsData, "gr/fecs_data.bin", nullptr},
    {F::FecsSig, "gr/fecs_sig.bin", nullptr},
    {F::GpccsBootloader, "gr/gpccs_bl.bin", nullptr},
    {F::GpccsInst, "gr/gpccs_inst.bin", nullptr},
    {F::GpccsData, "gr/gpccs_data.bin", nullptr},
    {F::GpccsSig, "gr/gpccs_sig.bin", nullptr},
    {F::GrNetlist, "gr/NET_img.bin", nullptr},
    {F::NvdecScrubber, "nvdec/scrubber.bin", nullptr},
};
static_assert(sizeof(kFiles) / sizeof(kFiles[0]) == static_cast<uint32_t>(F::NvdecScrubber) + 1, "one row per file");

constexpr bool gm20b(uint32_t c) { return c == 0x12b; }
constexpr bool gp10b(uint32_t c) { return c == 0x13b; }
constexpr bool sec2_variant_chip(uint32_t c) { return c >= 0x132 && c <= 0x137; }   // GP102, GP104, GP106, GP107 (16)

// Whether `chip` loads `file` (8.1 table and the HS images by chip of 8.4).
bool loads(const NvFalconChip& chip, F file) {
  const uint32_t c = chip.chipset;
  const G g = chip.generation;
  const bool pmu_acr = g == G::SecureBootPmu;
  const bool sec2_acr = g == G::SecureBootSec2;
  const bool turing = g == G::TuringAcr;
  const bool ampere = g == G::AmperePkc;
  const bool secure_gr = pmu_acr || sec2_acr || turing || ampere;
  switch (file) {
    case F::AcrBootloader: return pmu_acr || sec2_acr || turing;
    case F::AcrLoad: return pmu_acr || sec2_acr;
    case F::AcrUnloadBootloader: return sec2_acr || turing;
    case F::AcrUnload: return (pmu_acr && !chip.tegra) || sec2_acr || turing || ampere;
    case F::AcrAhesasc:
    case F::AcrAsb: return turing || ampere;
    case F::PmuDesc:
    case F::PmuImage:
    case F::PmuSig: return gm20b(c) || gp10b(c);
    case F::Sec2Desc:
    case F::Sec2Image:
    case F::Sec2Sig: return sec2_acr || turing || ampere;
    case F::Sec2HsBootloaderSig: return ampere;
    case F::FecsBootloader:
    case F::FecsSig: return secure_gr;
    case F::FecsInst:
    case F::FecsData: return secure_gr && !ampere;
    case F::GpccsBootloader:
    case F::GpccsSig: return secure_gr && !gm20b(c);   // GM20B: only FECS is LS (8.1)
    case F::GpccsInst:
    case F::GpccsData: return secure_gr && !ampere;    // (GM20B loads them itself, as plain blobs)
    case F::GrNetlist: return ampere;
    case F::NvdecScrubber: return sec2_acr || turing || ampere;
  }
  return false;
}

[[nodiscard]] bool append_hex(FixedString<64>* out, uint32_t value, uint32_t min_digits) {
  static constexpr char kDigits[] = "0123456789abcdef";
  char digits[8];
  uint32_t n = 0;
  do {
    digits[n++] = kDigits[value & 0xf];
    value >>= 4;
  } while (value != 0 && n < 8);
  while (n < min_digits && n < 8) digits[n++] = '0';
  for (uint32_t i = n; i > 0; --i) {
    if (!out->push_back(digits[i - 1])) [[unlikely]] return false;
  }
  return true;
}

[[nodiscard]] bool signed_name(const NvFalconChip& chip, const char* path, FixedString<64>* out) {
  out->clear();
  return out->append("nvidia/") && out->append(chip.name) && out->push_back('/') && out->append(path);
}

}  // namespace

NvFalconStatus nv_falcon_firmware_names(const NvFalconChip& chip, NvFalconFirmwareFile file, NvFalconFirmwareNames* out) {
  if (!out || chip.chipset == 0 || chip.name == nullptr || chip.name[0] == 0) [[unlikely]] return NvFalconStatus::BadArgument;
  const uint32_t index = static_cast<uint32_t>(file);
  if (index >= sizeof(kFiles) / sizeof(kFiles[0])) [[unlikely]] return NvFalconStatus::BadArgument;
  out->count = 0;
  if (!loads(chip, file)) return NvFalconStatus::Unsupported;
  const FileRow& row = kFiles[index];
  if (row.variant && sec2_variant_chip(chip.chipset)) {
    if (!signed_name(chip, row.variant, &out->text[out->count])) [[unlikely]] return NvFalconStatus::BadArgument;
    out->names[out->count] = out->text[out->count].view();
    ++out->count;
  }
  if (!signed_name(chip, row.path, &out->text[out->count])) [[unlikely]] return NvFalconStatus::BadArgument;
  out->names[out->count] = out->text[out->count].view();
  ++out->count;
  return NvFalconStatus::Ok;
}

NvFalconStatus nv_falcon_external_gr_names(const NvFalconChip& chip, NvFalconFirmwareFile file, NvFalconFirmwareNames* out) {
  if (!out || chip.chipset == 0 || chip.name == nullptr || chip.name[0] == 0) [[unlikely]] return NvFalconStatus::BadArgument;
  out->count = 0;
  if (file != F::FecsInst && file != F::FecsData && file != F::GpccsInst && file != F::GpccsData) [[unlikely]] return NvFalconStatus::BadArgument;
  // FECS/GPCCS exist from GF100 on; from GM200 on they are LS falcons booted from signed images instead.
  if (chip.chipset < 0x0c0 || chip.generation != G::Unsecured) return NvFalconStatus::Unsupported;
  if (!signed_name(chip, kFiles[static_cast<uint32_t>(file)].path, &out->text[0])) [[unlikely]] return NvFalconStatus::BadArgument;
  out->names[0] = out->text[0].view();
  out->count = 1;
  return NvFalconStatus::Ok;
}

NvFalconStatus nv_falcon_read_firmware(driver::IFirmwareSource* source, const NvFalconChip& chip, NvFalconFirmwareFile file, ByteBuffer& out,
                                       uint32_t* variant) {
  NvFalconFirmwareNames names;
  const NvFalconStatus status = nv_falcon_firmware_names(chip, file, &names);
  if (status != NvFalconStatus::Ok) return status;
  // A missing source or file is an ordinary outcome (no file system yet, firmware not installed): the caller reports the name.
  if (source == nullptr) return NvFalconStatus::NoFirmware;
  uint32_t used = 0;
  if (!source->read_first(names.view(), out, &used)) return NvFalconStatus::NoFirmware;
  if (variant) *variant = used;
  return NvFalconStatus::Ok;
}

bool nv_falcon_legacy_firmware_name(uint32_t chipset, uint32_t falcon_base, char suffix, FixedString<64>* out) {
  if (!out || (suffix != 0 && suffix != 'd' && suffix != 'c')) [[unlikely]] return false;
  if (chipset == 0 || chipset > 0x1ff || (falcon_base & 0xfff) != 0 || (falcon_base >> 12) > 0xfff) [[unlikely]] return false;
  out->clear();
  if (!out->append("nouveau/nv") || !append_hex(out, chipset, 2) || !out->append("_fuc") || !append_hex(out, falcon_base >> 12, 3)) [[unlikely]] {
    return false;
  }
  return suffix == 0 || out->push_back(suffix);
}

bool nv_falcon_vuc_name(uint32_t chipset, NvFalconVucCodec codec, FixedString<64>* out) {
  if (!out) [[unlikely]] return false;
  static constexpr const char* kCodec[3] = {"mpeg12", "vc1", "h264"};
  const uint32_t index = static_cast<uint32_t>(codec);
  if (index >= 3) [[unlikely]] return false;
  const bool vp3 = chipset < 0x0a3 || chipset == 0x0aa || chipset == 0x0ac;
  out->clear();
  return out->append(vp3 ? "nouveau/vuc-vp3-" : "nouveau/vuc-") && out->append(kCodec[index]) && out->append("-0");
}

}  // namespace hardware::nv_falcon
