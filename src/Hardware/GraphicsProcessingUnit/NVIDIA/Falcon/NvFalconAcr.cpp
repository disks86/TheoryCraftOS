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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/Falcon/NvFalconAcr.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Falcon/NvFalconRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Falcon/NvFalconStructures.hpp"

namespace hardware::nv_falcon {
namespace {

constexpr uint32_t kAlignLsb = 256, kAlignImage = 4096, kAlignDescriptor = 256;
constexpr uint32_t kSubWprBytes = 0x100;
constexpr uint32_t kGenericWprHeader = 2, kGenericSubWpr = 3, kGenericLsbHeader = 4, kGenericVersion = 2;
constexpr uint32_t kSec2DmaUcode = 6;            // SEC2_UCODE DMA index (8.5)
constexpr uint32_t kSec2Argv = 0x01000000;       // the start of EMEM
constexpr uint32_t kWprQueryStart = 2, kWprQueryEnd = 3;
constexpr uint64_t kWprEndGranule = 0x20000;

// Bounds-checked little-endian stores: false (nothing written) when the field does not lie inside `out`.
[[nodiscard]] bool store(ByteView out, uint64_t at, uint64_t value, uint32_t bytes) {
  ByteView field;
  if (!out.try_subview(at, bytes, &field)) [[unlikely]] return false;
  for (uint32_t i = 0; i < bytes; ++i) field[i] = static_cast<uint8_t>(value >> (8 * i));
  return true;
}
[[nodiscard]] bool store32(ByteView out, uint64_t at, uint32_t value) { return store(out, at, value, 4); }
[[nodiscard]] bool store16(ByteView out, uint64_t at, uint16_t value) { return store(out, at, value, 2); }
[[nodiscard]] bool store64(ByteView out, uint64_t at, uint64_t value) { return store(out, at, value, 8); }
[[nodiscard]] bool copy_at(ByteView out, uint64_t at, ConstByteView bytes) {
  ByteView field;
  if (!out.try_subview(at, bytes.size(), &field)) [[unlikely]] return false;
  return field.copy_from(bytes);
}

// ALIGN(value, a) for a power of two, false if it wraps 32 bits.
[[nodiscard]] bool align_up(uint32_t value, uint32_t a, uint32_t* out) {
  if (value > UINT32_MAX - (a - 1)) [[unlikely]] return false;
  *out = (value + a - 1) & ~(a - 1);
  return true;
}

bool is_gr(uint32_t id) { return id == kLsfFecs || id == kLsfGpccs; }

uint32_t descriptor_size(NvFalconLsLoader loader) {
  switch (loader) {
    case NvFalconLsLoader::GrBlDmemV1: return layout::FlcnBlDmemDescV1::kSize;
    case NvFalconLsLoader::GrBlDmemOriginal: return layout::FlcnBlDmemDesc::kSize;
    case NvFalconLsLoader::GrBlDmemV2: return layout::FlcnBlDmemDescV2::kSize;
    case NvFalconLsLoader::PmuLoaderConfig: return layout::LoaderConfig::kSize;
    case NvFalconLsLoader::Sec2LoaderConfigV1: return layout::LoaderConfigV1::kSize;
    case NvFalconLsLoader::Sec2BlDmemV2: return layout::FlcnBlDmemDescV2::kSize;
  }
  return 0;
}

NvFalconAcrHsStep step(NvFalconEngine falcon, bool bootloader, NvFalconFirmwareFile bl, NvFalconFirmwareFile image, bool v2, uint32_t ok,
                       uint32_t irqsclr) {
  NvFalconAcrHsStep s;
  s.falcon = falcon;
  s.has_bootloader = bootloader;
  s.bootloader = bl;
  s.image = image;
  s.hs_v2 = v2;
  s.mailbox0_ok = ok;
  s.irqsclr = irqsclr;
  return s;
}

[[nodiscard]] NvFalconStatus read_checked(driver::IRegisterSpace& bar0, uint32_t offset, uint32_t* out) {
  const uint32_t value = bar0.read32(offset);
  if (value == 0xffffffffu) [[unlikely]] return NvFalconStatus::DeviceLost;
  if (nv_falcon_priv_error(value)) [[unlikely]] return NvFalconStatus::PrivBlocked;
  *out = value;
  return NvFalconStatus::Ok;
}

// One HS image of the table on its falcon; `region`, if given, is written as the ACR descriptor into the image's data first.
[[nodiscard]] NvFalconStatus run_step(const NvFalconChip& chip, const NvFalconAcrChip& acr, const NvFalconAcrHsStep& s, NvFalcon& falcon,
                                      const NvFalconAcrHsImage& hs, const NvFalconAcrRegion* region) {
  if (falcon.config().engine != s.falcon || !hs.image) [[unlikely]] return NvFalconStatus::BadArgument;
  if (hs.image->version != (s.hs_v2 ? 2 : 1)) [[unlikely]] return NvFalconStatus::BadImage;
  if (s.has_bootloader && !hs.bootloader) [[unlikely]] return NvFalconStatus::BadArgument;
  if (region) {
    ByteView data;
    if (!hs.image_bytes.try_subview(hs.image->data.offset, hs.image->data.size, &data)) [[unlikely]] return NvFalconStatus::BadArgument;
    const NvFalconStatus status = nv_falcon_write_acr_desc(acr, *region, data);
    if (status != NvFalconStatus::Ok) [[unlikely]] return status;
  }
  NvFalconBoot boot;
  boot.check_mailbox0 = true;
  boot.expected_mailbox0 = s.mailbox0_ok;
  boot.irqsclr = s.irqsclr;
  if (s.hs_v2) {
    NvFalconHsV2Run run;
    run.image = hs.image;
    run.image_bytes = hs.image_bytes;
    run.target = hs.dma_target;
    run.fuse_version_known = hs.fuse_version_known;
    run.fuse_version = hs.fuse_version;
    run.boot = boot;
    return nv_falcon_run_hs_v2(falcon, run);
  }
  NvFalconHsV1Run run;
  run.image = hs.image;
  run.image_bytes = hs.image_bytes;
  run.bootloader = s.has_bootloader ? hs.bootloader : nullptr;
  run.desc_kind = nv_falcon_bl_desc_kind(chip);
  run.image_address = hs.image_address;
  run.bind = hs.bind;
  run.instance_target = hs.instance_target;
  run.instance_address = hs.instance_address;
  run.physical_target = hs.dma_target;
  run.force_debug_signature = hs.force_debug_signature;
  run.force_production_signature = hs.force_production_signature;
  run.boot = boot;
  return nv_falcon_run_hs_v1(falcon, run);
}

}  // namespace

// --- The chip table

NvFalconStatus nv_falcon_acr_chip(const NvFalconChip& chip, NvFalconAcrChip* out) {
  if (!out || chip.chipset == 0) [[unlikely]] return NvFalconStatus::BadArgument;
  using F = NvFalconFirmwareFile;
  using E = NvFalconEngine;
  NvFalconAcrChip a;
  switch (chip.generation) {
    case NvFalconGeneration::SecureBootPmu:
      a.format = NvFalconWprFormat::V0;
      a.load[0] = step(E::Pmu, true, F::AcrBootloader, F::AcrLoad, false, 0, 0x10);
      a.load_steps = 1;
      a.bootstrap_owner = kLsfPmu;
      a.tegra = chip.tegra;
      a.has_unload = !chip.tegra;
      a.unload = step(E::Pmu, true, F::AcrBootloader, F::AcrUnload, false, 0, 0x10);
      a.direct_gr_boot = !chip.tegra;
      break;
    case NvFalconGeneration::SecureBootSec2: {
      const bool gv100 = chip.chipset == 0x140;
      a.format = NvFalconWprFormat::V1;
      a.load[0] = step(E::Sec2, true, F::AcrBootloader, F::AcrLoad, false, 0, 0x10);
      a.load_steps = 1;
      a.has_unload = true;
      a.unload = gv100 ? step(E::Pmu, true, F::AcrUnloadBootloader, F::AcrUnload, false, 0, 0)
                       : step(E::Pmu, true, F::AcrUnloadBootloader, F::AcrUnload, false, 0x1d, 0x10);
      a.bootstrap_owner = kLsfSec2;
      a.acr_desc_v1 = true;
      a.shadow = true;
      break;
    }
    case NvFalconGeneration::TuringAcr:
      a.format = NvFalconWprFormat::V1;
      a.load[0] = step(E::Sec2, true, F::AcrBootloader, F::AcrAhesasc, false, 0, 0);
      a.load[1] = step(E::Gsp, true, F::AcrBootloader, F::AcrAsb, false, 0, 0);
      a.load_steps = 2;
      a.has_unload = true;
      a.unload = step(E::Pmu, true, F::AcrUnloadBootloader, F::AcrUnload, false, 0, 0);
      a.bootstrap_owner = kLsfGspLite;
      a.lazy_bootstrap = true;
      a.acr_desc_v1 = true;
      a.shadow = true;
      break;
    case NvFalconGeneration::AmperePkc:
      a.format = NvFalconWprFormat::V2;
      a.load[0] = step(E::Sec2, false, F::AcrBootloader, F::AcrAhesasc, true, 0, 0);
      a.load[1] = step(E::Gsp, false, F::AcrBootloader, F::AcrAsb, true, 0, 0);
      a.load_steps = 2;
      a.has_unload = true;
      a.unload = step(E::Sec2, false, F::AcrBootloader, F::AcrUnload, true, 0, 0);
      a.bootstrap_owner = kLsfGspLite;
      a.lazy_bootstrap = true;
      a.acr_desc_v1 = true;
      a.shadow = true;
      a.wpr2_registers = true;
      break;
    default:
      return NvFalconStatus::Unsupported;
  }
  *out = a;
  return NvFalconStatus::Ok;
}

NvFalconStatus nv_falcon_ls_loader(const NvFalconChip& chip, uint32_t falcon_id, uint32_t sec2_variant, NvFalconLsLoader* out) {
  if (!out) [[unlikely]] return NvFalconStatus::BadArgument;
  NvFalconAcrChip acr;
  const NvFalconStatus status = nv_falcon_acr_chip(chip, &acr);
  if (status != NvFalconStatus::Ok) [[unlikely]] return status;
  if (is_gr(falcon_id)) {
    *out = chip.tegra ? NvFalconLsLoader::GrBlDmemOriginal : nv_falcon_bl_desc_kind(chip) == NvFalconBlDescKind::V2 ? NvFalconLsLoader::GrBlDmemV2
                                                                                                                       : NvFalconLsLoader::GrBlDmemV1;
    return NvFalconStatus::Ok;
  }
  if (falcon_id == kLsfPmu && acr.tegra) {
    *out = NvFalconLsLoader::PmuLoaderConfig;
    return NvFalconStatus::Ok;
  }
  if (falcon_id == kLsfSec2 && chip.generation != NvFalconGeneration::SecureBootPmu) {
    // The original GP102..GP107 SEC2 images (the plain file name, variant 1) take loader_config_v1 (acr_0); the `-1` images and every later
    // chip flcn_bl_dmem_desc_v2 (acr_1).
    const bool original = chip.chipset >= 0x132 && chip.chipset <= 0x137 && sec2_variant == 1;
    *out = original ? NvFalconLsLoader::Sec2LoaderConfigV1 : NvFalconLsLoader::Sec2BlDmemV2;
    return NvFalconStatus::Ok;
  }
  return NvFalconStatus::Unsupported;
}

uint32_t nv_falcon_lsb_flags(const NvFalconChip& chip, uint32_t falcon_id) {
  if (falcon_id == kLsfGpccs) return kLsbForcePrivLoad;
  if (falcon_id == kLsfPmu && chip.tegra) return kLsbDmactlReqCtx;
  return 0;
}

NvFalconStatus nv_falcon_select_hsbl_signature(const NvFalconHsblSignature& file, uint32_t fuse_version, ConstByteView* out) {
  if (!out) [[unlikely]] return NvFalconStatus::BadArgument;
  uint32_t index = 0;
  const NvFalconStatus status = nv_falcon_select_hs_v2_signature(file.fuse_version, fuse_version, file.signature_count, &index);
  if (status != NvFalconStatus::Ok) [[unlikely]] return status;
  if (!file.production.try_subview(uint64_t{index} * file.signature_size, file.signature_size, out)) [[unlikely]] return NvFalconStatus::BadImage;
  return NvFalconStatus::Ok;
}

// --- The WPR builder

NvFalconStatus NvFalconWprBuilder::begin(const NvFalconChip& chip) {
  begun_ = laid_out_ = false;
  count_ = size_ = 0;
  const NvFalconStatus status = nv_falcon_acr_chip(chip, &chip_);
  if (status != NvFalconStatus::Ok) [[unlikely]] return status;
  begun_ = true;
  return NvFalconStatus::Ok;
}

uint32_t NvFalconWprBuilder::header_slots() const { return chip_.format == NvFalconWprFormat::V2 ? 21 : 11; }

uint32_t NvFalconWprBuilder::header_bytes() const {
  switch (chip_.format) {
    case NvFalconWprFormat::V0: return layout::WprHeader::kSize;
    case NvFalconWprFormat::V1: return layout::WprHeaderV1::kSize;
    case NvFalconWprFormat::V2: return layout::WprHeaderV2::kSize;
  }
  return 0;
}

NvFalconStatus NvFalconWprBuilder::add(const NvFalconLsImage& image) {
  if (!begun_) [[unlikely]] return NvFalconStatus::BadArgument;
  if (image.falcon_id >= kLsfIdEnd) [[unlikely]] return NvFalconStatus::BadArgument;
  for (uint32_t i = 0; i < count_; ++i)
    if (entries_[i].image.falcon_id == image.falcon_id) [[unlikely]] return NvFalconStatus::BadArgument;
  if (count_ + 1 >= header_slots()) [[unlikely]] return NvFalconStatus::OutOfRange;   // one slot stays for the terminator
  if (descriptor_size(image.loader) == 0) [[unlikely]] return NvFalconStatus::BadArgument;
  // The signature layout belongs to the format: lsf_signature (V0), _v1 (V1), _v2 (V2).
  const uint8_t wanted = static_cast<uint8_t>(chip_.format);
  if (image.signature.version != wanted || image.signature.falcon_id != image.falcon_id) [[unlikely]] return NvFalconStatus::BadImage;
  const NvFalconLsDesc& d = image.desc;
  if (uint64_t{d.app_start_offset} + d.app_size > image.image.size() || d.app_resident_code_offset > d.app_size ||
      d.app_resident_data_offset > d.app_size || image.image.empty()) [[unlikely]] {
    return NvFalconStatus::BadImage;
  }
  if (chip_.format == NvFalconWprFormat::V2 && d.secure_bootloader != 0 &&
      (image.pkc_signature.empty() || image.pkc_signature.size() > layout::LsbHeaderV2::kHsFmcParamsPkcSignatureBytes)) [[unlikely]] {
    return NvFalconStatus::BadImage;
  }
  if (image.loader == NvFalconLsLoader::PmuLoaderConfig && image.dmem_bytes < layout::NvPmuArgs::kSize) [[unlikely]] return NvFalconStatus::BadArgument;
  entries_[count_].image = image;
  ++count_;
  laid_out_ = false;
  return NvFalconStatus::Ok;
}

NvFalconStatus NvFalconWprBuilder::layout(uint32_t* size) {
  if (!size || !begun_) [[unlikely]] return NvFalconStatus::BadArgument;
  uint32_t at = 0;
  if (!align_up(header_slots() * header_bytes(), 256, &at)) [[unlikely]] return NvFalconStatus::OutOfRange;
  if (chip_.format != NvFalconWprFormat::V0) at += kSubWprBytes;
  const uint32_t lsb_size = chip_.format == NvFalconWprFormat::V0   ? layout::LsbHeader::kSize
                            : chip_.format == NvFalconWprFormat::V1 ? layout::LsbHeaderV1::kSize
                                                                    : layout::LsbHeaderV2::kSize;
  for (uint32_t i = 0; i < count_; ++i) {
    Entry& e = entries_[i];
    if (!align_up(at, kAlignLsb, &e.lsb) || e.lsb > UINT32_MAX - lsb_size) [[unlikely]] return NvFalconStatus::OutOfRange;
    if (!align_up(e.lsb + lsb_size, kAlignImage, &e.img) || e.image.image.size() > UINT32_MAX - e.img) [[unlikely]] return NvFalconStatus::OutOfRange;
    if (!align_up(e.img + static_cast<uint32_t>(e.image.image.size()), kAlignDescriptor, &e.bld)) [[unlikely]] return NvFalconStatus::OutOfRange;
    if (!align_up(descriptor_size(e.image.loader), kAlignDescriptor, &e.bld_size) || e.bld_size > UINT32_MAX - e.bld) [[unlikely]] {
      return NvFalconStatus::OutOfRange;
    }
    at = e.bld + e.bld_size;
  }
  size_ = at;
  laid_out_ = true;
  *size = at;
  return NvFalconStatus::Ok;
}

NvFalconStatus NvFalconWprBuilder::write_lsb(const Entry& e, ByteView blob) const {
  const NvFalconLsImage& image = e.image;
  const NvFalconLsDesc& d = image.desc;
  const uint32_t app_code_off = d.app_start_offset + d.app_resident_code_offset;
  const uint32_t app_data_off = d.app_start_offset + d.app_resident_data_offset;
  bool ok = true;
  if (chip_.format == NvFalconWprFormat::V2) {
    namespace L = layout::LsbHeaderV2;
    uint32_t code_size = 0, data_size = 0;
    if (!align_up(d.app_resident_code_size, 256, &code_size) || !align_up(d.app_resident_data_size, 256, &data_size)) [[unlikely]] {
      return NvFalconStatus::BadImage;
    }
    const uint64_t h = e.lsb;
    ok &= store16(blob, h + L::kHdrIdentifier, kGenericLsbHeader);
    ok &= store16(blob, h + L::kHdrVersion, kGenericVersion);
    ok &= store32(blob, h + L::kHdrSize, L::kSize);
    if (image.signature.bytes.size() != L::kUcodeOff - L::kSignatureHdrIdentifier) [[unlikely]] return NvFalconStatus::BadImage;
    ok &= copy_at(blob, h + L::kSignatureHdrIdentifier, image.signature.bytes);
    ok &= store32(blob, h + L::kUcodeOff, e.img);
    ok &= store32(blob, h + L::kUcodeSize, d.ucode_size);
    ok &= store32(blob, h + L::kDataSize, d.data_size);
    ok &= store32(blob, h + L::kBlCodeSize, d.bootloader_size_aligned);
    ok &= store32(blob, h + L::kBlImemOff, d.bootloader_imem_offset);
    ok &= store32(blob, h + L::kBlDataOff, e.bld);
    ok &= store32(blob, h + L::kBlDataSize, e.bld_size);
    ok &= store32(blob, h + L::kAppCodeOff, app_code_off);
    ok &= store32(blob, h + L::kAppCodeSize, code_size);
    ok &= store32(blob, h + L::kAppDataOff, app_data_off);
    ok &= store32(blob, h + L::kAppDataSize, data_size);
    ok &= store32(blob, h + L::kAppImemOffset, d.app_imem_offset);
    ok &= store32(blob, h + L::kAppDmemOffset, d.app_dmem_offset);
    ok &= store32(blob, h + L::kFlags, image.flags);
    if (d.secure_bootloader != 0) {
      // hs_fmc_params (8.5): hs_fmc 1, pkc_algo 0, pkc_algo_version 1, the engine mask, ucode ID, fuse version and the PKC signature.
      ok &= store(blob, h + L::kHsFmcParamsHsFmc, 1, 1);
      ok &= store16(blob, h + L::kHsFmcParamsPkcAlgo, 0);
      ok &= store16(blob, h + L::kHsFmcParamsPkcAlgoVersion, 1);
      ok &= store32(blob, h + L::kHsFmcParamsEngidMask, image.engid_mask);
      ok &= store32(blob, h + L::kHsFmcParamsUcodeId, image.ucode_id);
      ok &= store32(blob, h + L::kHsFmcParamsFuseVer, image.fuse_version);
      ok &= copy_at(blob, h + L::kHsFmcParamsPkcSignature, image.pkc_signature);
    }
    return ok ? NvFalconStatus::Ok : NvFalconStatus::OutOfRange;
  }
  // V0 / V1: the signature, then the common tail.
  const uint32_t signature_bytes = chip_.format == NvFalconWprFormat::V0 ? layout::LsfSignature::kSize : layout::LsfSignatureV1::kSize;
  if (image.signature.bytes.size() != signature_bytes) [[unlikely]] return NvFalconStatus::BadImage;
  namespace T = layout::LsbHeaderTail;
  const uint64_t t = uint64_t{e.lsb} + signature_bytes;
  ok &= copy_at(blob, e.lsb, image.signature.bytes);
  ok &= store32(blob, t + T::kUcodeOff, e.img);
  ok &= store32(blob, t + T::kUcodeSize, d.ucode_size);
  ok &= store32(blob, t + T::kDataSize, d.data_size);
  ok &= store32(blob, t + T::kBlCodeSize, d.bootloader_size_aligned);
  ok &= store32(blob, t + T::kBlImemOff, d.bootloader_imem_offset);
  ok &= store32(blob, t + T::kBlDataOff, e.bld);
  ok &= store32(blob, t + T::kBlDataSize, e.bld_size);
  ok &= store32(blob, t + T::kAppCodeOff, app_code_off);
  ok &= store32(blob, t + T::kAppCodeSize, d.app_resident_code_size);
  ok &= store32(blob, t + T::kAppDataOff, app_data_off);
  ok &= store32(blob, t + T::kAppDataSize, d.app_resident_data_size);
  ok &= store32(blob, t + T::kFlags, image.flags);
  return ok ? NvFalconStatus::Ok : NvFalconStatus::OutOfRange;
}

NvFalconStatus NvFalconWprBuilder::write_descriptor(const Entry& e, ByteView blob, uint64_t wpr_start) const {
  const NvFalconLsImage& image = e.image;
  const NvFalconLsDesc& d = image.desc;
  ByteView out;
  if (!blob.try_subview(e.bld, e.bld_size, &out)) [[unlikely]] return NvFalconStatus::OutOfRange;
  out.fill(0);
  if (wpr_start > UINT64_MAX - (uint64_t{e.img} + d.app_start_offset + d.app_size)) [[unlikely]] return NvFalconStatus::BadArgument;
  const uint64_t app = wpr_start + e.img + d.app_start_offset;
  const uint64_t code = app + d.app_resident_code_offset;
  const uint64_t data = app + d.app_resident_data_offset;
  switch (image.loader) {
    case NvFalconLsLoader::GrBlDmemV1:
    case NvFalconLsLoader::GrBlDmemOriginal:
    case NvFalconLsLoader::GrBlDmemV2: {
      NvFalconBlDesc b;
      b.ctx_dma = 0;   // UCODE
      b.code_dma_base = code;
      b.non_sec_code_off = d.app_resident_code_offset;
      b.non_sec_code_size = d.app_resident_code_size;
      b.code_entry_point = d.app_imem_entry;
      b.data_dma_base = data;
      b.data_size = d.app_resident_data_size;
      const NvFalconBlDescKind kind = image.loader == NvFalconLsLoader::GrBlDmemV1         ? NvFalconBlDescKind::V1
                                      : image.loader == NvFalconLsLoader::GrBlDmemOriginal ? NvFalconBlDescKind::Original
                                                                                           : NvFalconBlDescKind::V2;
      return nv_falcon_encode_bl_desc(kind, b, out) != 0 ? NvFalconStatus::Ok : NvFalconStatus::BadImage;
    }
    case NvFalconLsLoader::Sec2BlDmemV2: {
      NvFalconBlDesc b;
      b.ctx_dma = kSec2DmaUcode;
      b.code_dma_base = app;
      b.non_sec_code_off = d.app_resident_code_offset;
      b.non_sec_code_size = d.app_resident_code_size;
      b.code_entry_point = d.app_imem_entry;
      b.data_dma_base = data;
      b.data_size = d.app_resident_data_size;
      b.argc = 1;
      b.argv = kSec2Argv;
      return nv_falcon_encode_bl_desc(NvFalconBlDescKind::V2, b, out) != 0 ? NvFalconStatus::Ok : NvFalconStatus::BadImage;
    }
    case NvFalconLsLoader::Sec2LoaderConfigV1: {
      namespace L = layout::LoaderConfigV1;
      bool ok = store32(out, L::kDmaIdx, kSec2DmaUcode);
      ok &= store64(out, L::kCodeDmaBase, app);
      ok &= store32(out, L::kCodeSizeTotal, d.app_size);
      ok &= store32(out, L::kCodeSizeToLoad, d.app_resident_code_size);
      ok &= store32(out, L::kCodeEntryPoint, d.app_imem_entry);
      ok &= store64(out, L::kDataDmaBase, data);
      ok &= store32(out, L::kDataSize, d.app_resident_data_size);
      ok &= store64(out, L::kOverlayDmaBase, app);
      ok &= store32(out, L::kArgc, 1);
      ok &= store32(out, L::kArgv, kSec2Argv);
      return ok ? NvFalconStatus::Ok : NvFalconStatus::OutOfRange;
    }
    case NvFalconLsLoader::PmuLoaderConfig: {
      // Bases are address >> 8 with bits 63:40 in the *1 words: the addresses must be 256-byte aligned.
      if (((code | data) & 0xff) != 0) [[unlikely]] return NvFalconStatus::BadImage;
      namespace L = layout::LoaderConfig;
      const uint64_t code_base = code >> 8, data_base = data >> 8;
      bool ok = store32(out, L::kDmaIdx, 0);   // UCODE
      ok &= store32(out, L::kCodeDmaBase, static_cast<uint32_t>(code_base));
      ok &= store32(out, L::kCodeSizeTotal, d.app_size);
      ok &= store32(out, L::kCodeSizeToLoad, d.app_resident_code_size);
      ok &= store32(out, L::kCodeEntryPoint, d.app_imem_entry);
      ok &= store32(out, L::kDataDmaBase, static_cast<uint32_t>(data_base));
      ok &= store32(out, L::kDataSize, d.app_resident_data_size);
      ok &= store32(out, L::kOverlayDmaBase, static_cast<uint32_t>(code_base));
      ok &= store32(out, L::kArgc, 1);
      ok &= store32(out, L::kArgv, image.dmem_bytes - layout::NvPmuArgs::kSize);
      ok &= store32(out, L::kCodeDmaBase1, static_cast<uint32_t>(code_base >> 32));
      ok &= store32(out, L::kDataDmaBase1, static_cast<uint32_t>(data_base >> 32));
      ok &= store32(out, L::kOverlayDmaBase1, static_cast<uint32_t>(code_base >> 32));
      return ok ? NvFalconStatus::Ok : NvFalconStatus::OutOfRange;
    }
  }
  return NvFalconStatus::BadArgument;
}

NvFalconStatus NvFalconWprBuilder::write(ByteView blob, uint64_t wpr_start) const {
  if (!laid_out_) [[unlikely]] return NvFalconStatus::BadArgument;
  if (blob.size() < size_) [[unlikely]] return NvFalconStatus::OutOfRange;
  blob.fill(0);
  bool ok = true;
  const uint32_t header = header_bytes();
  // 1. The header list in the order the images were added, then the terminator.
  for (uint32_t i = 0; i <= count_; ++i) {
    const uint64_t h = uint64_t{i} * header;
    const bool terminator = i == count_;
    const uint32_t falcon_id = terminator ? kLsfInvalid : entries_[i].image.falcon_id;
    switch (chip_.format) {
      case NvFalconWprFormat::V0: {
        namespace W = layout::WprHeader;
        ok &= store32(blob, h + W::kFalconId, falcon_id);
        if (terminator) break;
        ok &= store32(blob, h + W::kLsbOffset, entries_[i].lsb);
        ok &= store32(blob, h + W::kBootstrapOwner, chip_.bootstrap_owner);
        ok &= store32(blob, h + W::kLazyBootstrap, chip_.lazy_bootstrap ? 1 : 0);
        ok &= store32(blob, h + W::kStatus, static_cast<uint32_t>(NvFalconWprStatus::Copy));
        break;
      }
      case NvFalconWprFormat::V1: {
        namespace W = layout::WprHeaderV1;
        ok &= store32(blob, h + W::kFalconId, falcon_id);
        if (terminator) break;
        ok &= store32(blob, h + W::kLsbOffset, entries_[i].lsb);
        ok &= store32(blob, h + W::kBootstrapOwner, chip_.bootstrap_owner);
        ok &= store32(blob, h + W::kLazyBootstrap, chip_.lazy_bootstrap ? 1 : 0);
        ok &= store32(blob, h + W::kBinVersion, entries_[i].image.signature.lsf_version);
        ok &= store32(blob, h + W::kStatus, static_cast<uint32_t>(NvFalconWprStatus::Copy));
        break;
      }
      case NvFalconWprFormat::V2: {
        // On GA102 the terminator is a full header, generic part included.
        namespace W = layout::WprHeaderV2;
        ok &= store16(blob, h + W::kHdrIdentifier, kGenericWprHeader);
        ok &= store16(blob, h + W::kHdrVersion, kGenericVersion);
        ok &= store32(blob, h + W::kHdrSize, W::kSize);
        ok &= store32(blob, h + W::kWprFalconId, falcon_id);
        if (terminator) break;
        ok &= store32(blob, h + W::kWprLsbOffset, entries_[i].lsb);
        ok &= store32(blob, h + W::kWprBootstrapOwner, chip_.bootstrap_owner);
        ok &= store32(blob, h + W::kWprLazyBootstrap, chip_.lazy_bootstrap ? 1 : 0);
        ok &= store32(blob, h + W::kWprBinVersion, entries_[i].image.signature.lsf_version);
        ok &= store32(blob, h + W::kWprStatus, static_cast<uint32_t>(NvFalconWprStatus::Copy));
        break;
      }
    }
  }
  // 2. The shared sub-WPR area right after the aligned header list.
  uint32_t sub_wpr = 0;
  if (!align_up(header_slots() * header, 256, &sub_wpr)) [[unlikely]] return NvFalconStatus::OutOfRange;
  if (chip_.format == NvFalconWprFormat::V1 && chip_.lazy_bootstrap) {
    ok &= store32(blob, sub_wpr, kLsfInvalid);   // TU102: an empty sub-WPR list
  } else if (chip_.format == NvFalconWprFormat::V2) {
    ok &= store32(blob, sub_wpr, (kGenericVersion << 16) | kGenericSubWpr);
    ok &= store32(blob, sub_wpr + 4, 0x14);
    ok &= store32(blob, sub_wpr + 8, kLsfInvalid);
  }
  if (!ok) [[unlikely]] return NvFalconStatus::OutOfRange;
  // 3. Per falcon: LSB header, LS image, bootloader descriptor.
  for (uint32_t i = 0; i < count_; ++i) {
    const Entry& e = entries_[i];
    NvFalconStatus status = write_lsb(e, blob);
    if (status != NvFalconStatus::Ok) [[unlikely]] return status;
    if (!copy_at(blob, e.img, e.image.image)) [[unlikely]] return NvFalconStatus::OutOfRange;
    status = write_descriptor(e, blob, wpr_start);
    if (status != NvFalconStatus::Ok) [[unlikely]] return status;
  }
  return NvFalconStatus::Ok;
}

NvFalconStatus NvFalconWprBuilder::patch(ByteView blob, uint64_t wpr_start) const {
  if (!laid_out_) [[unlikely]] return NvFalconStatus::BadArgument;
  if (blob.size() < size_) [[unlikely]] return NvFalconStatus::OutOfRange;
  for (uint32_t i = 0; i < count_; ++i) {
    const NvFalconStatus status = write_descriptor(entries_[i], blob, wpr_start);
    if (status != NvFalconStatus::Ok) [[unlikely]] return status;
  }
  return NvFalconStatus::Ok;
}

// --- The ACR descriptor

NvFalconStatus nv_falcon_write_acr_desc(const NvFalconAcrChip& acr, const NvFalconAcrRegion& region, ByteView data) {
  const uint32_t size = acr.acr_desc_v1 ? layout::FlcnAcrDescV1::kSize : layout::FlcnAcrDesc::kSize;
  if (data.size() < size) [[unlikely]] return NvFalconStatus::BadArgument;
  if (acr.tegra) {
    namespace D = layout::FlcnAcrDesc;
    bool ok = store32(data, D::kUcodeBlobSize, region.blob_size);
    ok &= store64(data, D::kUcodeBlobBase, region.blob_base);
    return ok ? NvFalconStatus::Ok : NvFalconStatus::BadArgument;
  }
  // The region fields hold address >> 8 in 32 bits.
  constexpr uint64_t kLimit = uint64_t{1} << 40;
  if (((region.wpr_start | region.wpr_end | region.shadow_start) & 0xff) != 0 || region.wpr_end <= region.wpr_start || region.wpr_end > kLimit ||
      region.shadow_start >= kLimit) [[unlikely]] {
    return NvFalconStatus::BadArgument;
  }
  const uint32_t start = static_cast<uint32_t>(region.wpr_start >> 8), end = static_cast<uint32_t>(region.wpr_end >> 8);
  bool ok = true;
  if (acr.acr_desc_v1) {
    namespace D = layout::FlcnAcrDescV1;
    ok &= store32(data, D::kWprRegionId, kAcrWprRegionId);
    ok &= store32(data, D::kWprOffset, 0);
    ok &= store32(data, D::kRegionsNoRegions, kAcrRegionCount);
    ok &= store32(data, D::kRegionsRegionPropsStartAddr, start);
    ok &= store32(data, D::kRegionsRegionPropsEndAddr, end);
    ok &= store32(data, D::kRegionsRegionPropsRegionId, kAcrWprRegionId);
    ok &= store32(data, D::kRegionsRegionPropsReadMask, kAcrReadMask);
    ok &= store32(data, D::kRegionsRegionPropsWriteMask, kAcrWriteMask);
    ok &= store32(data, D::kRegionsRegionPropsClientMask, kAcrClientMask);
    ok &= store32(data, D::kRegionsRegionPropsShadowMemStartAddr, static_cast<uint32_t>(region.shadow_start >> 8));
  } else {
    namespace D = layout::FlcnAcrDesc;
    ok &= store32(data, D::kWprRegionId, kAcrWprRegionId);
    ok &= store32(data, D::kWprOffset, 0);
    ok &= store32(data, D::kRegionsNoRegions, kAcrRegionCount);
    ok &= store32(data, D::kRegionsRegionPropsStartAddr, start);
    ok &= store32(data, D::kRegionsRegionPropsEndAddr, end);
    ok &= store32(data, D::kRegionsRegionPropsRegionId, kAcrWprRegionId);
    ok &= store32(data, D::kRegionsRegionPropsReadMask, kAcrReadMask);
    ok &= store32(data, D::kRegionsRegionPropsWriteMask, kAcrWriteMask);
    ok &= store32(data, D::kRegionsRegionPropsClientMask, kAcrClientMask);
  }
  return ok ? NvFalconStatus::Ok : NvFalconStatus::BadArgument;
}

// --- Allocation and the location check

NvFalconStatus nv_falcon_wpr_allocation(const NvFalconAcrChip& acr, uint32_t blob_bytes, NvFalconWprAllocation* out) {
  if (!out || blob_bytes == 0) [[unlikely]] return NvFalconStatus::BadArgument;
  NvFalconWprAllocation a;
  if (acr.tegra) {
    a.video_memory = false;
    a.bytes = (uint64_t{blob_bytes} + 4095) & ~uint64_t{4095};
    a.alignment = 4096;
    *out = a;
    return NvFalconStatus::Ok;
  }
  const uint64_t granules = (uint64_t{blob_bytes} + kWprGranule - 1) & ~(kWprGranule - 1);
  a.alignment = kWprGranule;
  a.bytes = acr.shadow ? 2 * granules : granules;
  a.wpr_offset = acr.shadow ? granules : 0;
  *out = a;
  return NvFalconStatus::Ok;
}

NvFalconStatus nv_falcon_acr_region(const NvFalconAcrChip& acr, const NvFalconWprAllocation& allocation, uint64_t base, uint32_t blob_bytes,
                                    NvFalconAcrRegion* out) {
  if (!out || allocation.bytes == 0 || base > UINT64_MAX - allocation.bytes) [[unlikely]] return NvFalconStatus::BadArgument;
  if (allocation.alignment != 0 && (base & (allocation.alignment - 1)) != 0) [[unlikely]] return NvFalconStatus::BadArgument;
  NvFalconAcrRegion r;
  if (acr.tegra) {
    r.blob_base = base;
    r.blob_size = blob_bytes;
  } else {
    r.shadow_start = acr.shadow ? base : 0;
    r.wpr_start = base + allocation.wpr_offset;
    r.wpr_end = base + allocation.bytes;
  }
  *out = r;
  return NvFalconStatus::Ok;
}

NvFalconStatus nv_falcon_read_wpr_bounds(driver::IRegisterSpace& bar0, const NvFalconAcrChip& acr, NvFalconWprBounds* out) {
  if (!out) [[unlikely]] return NvFalconStatus::BadArgument;
  uint32_t start = 0, end = 0;
  NvFalconStatus status;
  if (acr.wpr2_registers) {
    status = read_checked(bar0, reg::kWpr2Start, &start);
    if (status == NvFalconStatus::Ok) status = read_checked(bar0, reg::kWpr2End, &end);
  } else {
    bar0.write32(reg::kWprQuery, kWprQueryStart);
    status = read_checked(bar0, reg::kWprQuery, &start);
    if (status == NvFalconStatus::Ok) {
      bar0.write32(reg::kWprQuery, kWprQueryEnd);
      status = read_checked(bar0, reg::kWprQuery, &end);
    }
  }
  if (status != NvFalconStatus::Ok) [[unlikely]] return status;
  out->start = uint64_t{start & 0xffffff00u} << 8;
  out->end = (uint64_t{end & 0xffffff00u} << 8) + kWprEndGranule;
  return NvFalconStatus::Ok;
}

NvFalconStatus nv_falcon_acr_tegra_carveout(driver::IRegisterSpace& bar0, const NvFalconAcrChip& acr, uint32_t blob_bytes, NvFalconWprBounds* out) {
  if (!out || !acr.tegra) [[unlikely]] return NvFalconStatus::BadArgument;
  NvFalconWprBounds bounds;
  const NvFalconStatus status = nv_falcon_read_wpr_bounds(bar0, acr, &bounds);
  if (status != NvFalconStatus::Ok) [[unlikely]] return status;
  if (bounds.end < bounds.start || bounds.end - bounds.start < blob_bytes) [[unlikely]] return NvFalconStatus::OutOfRange;
  *out = bounds;
  return NvFalconStatus::Ok;
}

// --- The HS runs

NvFalconStatus nv_falcon_acr_load(const NvFalconChip& chip, const NvFalconAcrChip& acr, NvFalcon* const* falcons, const NvFalconAcrHsImage* images,
                                  const NvFalconAcrRegion& region, NvFalconWprBounds* bounds) {
  if (!falcons || !images || !bounds) [[unlikely]] return NvFalconStatus::BadArgument;
  if (acr.load_steps == 0 || acr.load_steps > 2) [[unlikely]] return NvFalconStatus::Unsupported;
  for (uint32_t i = 0; i < acr.load_steps; ++i)
    if (!falcons[i]) [[unlikely]] return NvFalconStatus::BadArgument;
  driver::IRegisterSpace& bar0 = falcons[0]->bar0();
  NvFalconStatus status;
  if (acr.tegra) {
    NvFalconWprBounds carveout;
    status = nv_falcon_acr_tegra_carveout(bar0, acr, region.blob_size, &carveout);
    if (status != NvFalconStatus::Ok) [[unlikely]] return status;
  }
  for (uint32_t i = 0; i < acr.load_steps; ++i) {
    status = run_step(chip, acr, acr.load[i], *falcons[i], images[i], i == 0 ? &region : nullptr);
    if (status != NvFalconStatus::Ok) [[unlikely]] return status;
  }
  NvFalconWprBounds read;
  status = nv_falcon_read_wpr_bounds(bar0, acr, &read);
  if (status != NvFalconStatus::Ok) [[unlikely]] return status;
  if (!acr.tegra && (read.start != region.wpr_start || read.end != region.wpr_end)) [[unlikely]] return NvFalconStatus::FirmwareError;
  *bounds = read;
  return NvFalconStatus::Ok;
}

NvFalconStatus nv_falcon_acr_unload(const NvFalconChip& chip, const NvFalconAcrChip& acr, NvFalcon& falcon, const NvFalconAcrHsImage& image) {
  if (!acr.has_unload) [[unlikely]] return NvFalconStatus::Unsupported;
  return run_step(chip, acr, acr.unload, falcon, image, nullptr);
}

}  // namespace hardware::nv_falcon
