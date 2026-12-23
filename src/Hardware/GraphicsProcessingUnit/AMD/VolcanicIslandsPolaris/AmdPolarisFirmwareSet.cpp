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
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisFirmwareSet.hpp"

namespace hardware::amd_polaris {

const char* firmware_set_status_name(FirmwareSetStatus status) {
  switch (status) {
    case FirmwareSetStatus::Done: return "loaded";
    case FirmwareSetStatus::Missing: return "firmware missing";
    case FirmwareSetStatus::BadImage: return "bad firmware image";
    case FirmwareSetStatus::NotUsed: return "not used";
  }
  return "unknown";
}

AmdPolarisFirmwareSet::AmdPolarisFirmwareSet(allocators::IAllocator& allocator)
    : files_{ByteBuffer(allocator), ByteBuffer(allocator), ByteBuffer(allocator), ByteBuffer(allocator), ByteBuffer(allocator),
             ByteBuffer(allocator), ByteBuffer(allocator), ByteBuffer(allocator), ByteBuffer(allocator)},
      smc_file_(allocator) {
  static_assert(kImageCount == 9, "one buffer per image");
}

void AmdPolarisFirmwareSet::clear() {
  for (ByteBuffer& file : files_) file.clear();
  smc_file_.clear();
  pfp_ = me_ = ce_ = mec_ = mec2_ = amd_fw::GfxV1();
  rlc_ = RlcV2();
  sdma0_ = sdma1_ = SdmaV1();
  mc_ = McV1();
  smc_ = amd_fw::SmcHeader();
  has_mec2_ = has_mc_ = has_smc_ = loaded_ = false;
}

FirmwareSetStatus AmdPolarisFirmwareSet::fail(FirmwareSetStatus status, StringView name) {
  amd_fw::FirmwareName copy;   // `name` may be a view of failed_ itself
  if (!copy.append(name)) [[unlikely]] (void)copy.assign(StringView("amdgpu/(name too long)"));
  clear();
  failed_ = copy;
  return status;
}

FirmwareSetStatus AmdPolarisFirmwareSet::read(driver::IFirmwareSource& source, const ChipInfo& info, const Variants& variants, Image image,
                                              uint32_t mc_io_debug_up159, ByteBuffer& out, bool* found) {
  *found = false;
  FirmwareCandidates candidates;
  if (!firmware_candidates(info, variants, image, mc_io_debug_up159, &candidates)) return FirmwareSetStatus::NotUsed;
  StringView names[2];
  for (uint32_t i = 0; i < candidates.count; ++i) names[i] = candidates.names[i].view();
  uint32_t used = 0;
  if (!source.read_first(ArrayView<const StringView>(names, candidates.count), out, &used)) {
    if (image_optional(image)) return FirmwareSetStatus::Done;   // MEC2 may be absent (8.1)
    return fail(FirmwareSetStatus::Missing, names[0]);
  }
  failed_.clear();
  (void)failed_.append(names[used]);   // named if it does not parse
  *found = true;
  return FirmwareSetStatus::Done;
}

FirmwareSetStatus AmdPolarisFirmwareSet::load(driver::IFirmwareSource& source, const ChipInfo& info, const Variants& variants,
                                              uint32_t mc_io_debug_up159) {
  clear();
  amd_fw::GfxV1* const gfx[] = {&pfp_, &me_, &ce_, &mec_, &mec2_};
  const Image gfx_images[] = {Image::Pfp, Image::Me, Image::Ce, Image::Mec, Image::Mec2};
  for (uint32_t i = 0; i < 5; ++i) {
    const Image image = gfx_images[i];
    ByteBuffer& file = files_[static_cast<uint32_t>(image)];
    bool found = false;
    const FirmwareSetStatus status = read(source, info, variants, image, mc_io_debug_up159, file, &found);
    if (status == FirmwareSetStatus::Missing) [[unlikely]] return status;
    if (!found) continue;   // MEC2 absent, or not used on this chip
    if (amd_fw::parse_gfx_v1(file.view(), gfx[i]) != amd_fw::HeaderError::None) [[unlikely]] {
      return fail(FirmwareSetStatus::BadImage, failed_.view());
    }
    if (image == Image::Mec2) has_mec2_ = true;
  }
  {
    ByteBuffer& file = files_[static_cast<uint32_t>(Image::Rlc)];
    bool found = false;
    if (read(source, info, variants, Image::Rlc, 0, file, &found) == FirmwareSetStatus::Missing) [[unlikely]] return FirmwareSetStatus::Missing;
    if (!found || parse_rlc_v2(file.view(), &rlc_) != amd_fw::HeaderError::None) [[unlikely]] return fail(FirmwareSetStatus::BadImage, failed_.view());
  }
  for (uint32_t engine = 0; engine < info.sdma_engines; ++engine) {
    const Image image = engine == 0 ? Image::Sdma0 : Image::Sdma1;
    ByteBuffer& file = files_[static_cast<uint32_t>(image)];
    bool found = false;
    if (read(source, info, variants, image, 0, file, &found) == FirmwareSetStatus::Missing) [[unlikely]] return FirmwareSetStatus::Missing;
    if (!found || parse_sdma_v1(file.view(), engine == 0 ? &sdma0_ : &sdma1_) != amd_fw::HeaderError::None) [[unlikely]] {
      return fail(FirmwareSetStatus::BadImage, failed_.view());
    }
  }
  if (info.mc_firmware) {
    ByteBuffer& file = files_[static_cast<uint32_t>(Image::Mc)];
    bool found = false;
    if (read(source, info, variants, Image::Mc, mc_io_debug_up159, file, &found) == FirmwareSetStatus::Missing) [[unlikely]] {
      return FirmwareSetStatus::Missing;
    }
    if (!found || parse_mc_v1(file.view(), &mc_) != amd_fw::HeaderError::None) [[unlikely]] return fail(FirmwareSetStatus::BadImage, failed_.view());
    has_mc_ = true;
  }
  // 8.3: the SMU load needs each CP image's payload, and the MEC its jump table.
  if (pfp_.payload.empty() || me_.payload.empty() || ce_.payload.empty() || mec_.payload.empty() || mec_.jump_table.empty()) [[unlikely]] {
    return fail(FirmwareSetStatus::BadImage, StringView("amdgpu/(CP image without payload or MEC jump table)"));
  }
  failed_.clear();
  loaded_ = true;
  return FirmwareSetStatus::Done;
}

FirmwareSetStatus AmdPolarisFirmwareSet::load_smc(driver::IFirmwareSource& source, const ChipInfo& info, StringView name) {
  if (info.apu) return FirmwareSetStatus::NotUsed;
  has_smc_ = false;
  smc_ = amd_fw::SmcHeader();
  if (!source.read(name, smc_file_)) {
    failed_.clear();
    (void)failed_.append(name);
    return FirmwareSetStatus::Missing;
  }
  if (amd_fw::parse_smc(smc_file_.view(), &smc_) != amd_fw::HeaderError::None || smc_.payload.empty()) [[unlikely]] {
    failed_.clear();
    (void)failed_.append(name);
    smc_file_.clear();
    smc_ = amd_fw::SmcHeader();
    return FirmwareSetStatus::BadImage;
  }
  has_smc_ = true;
  return FirmwareSetStatus::Done;
}

Smu7Images AmdPolarisFirmwareSet::smu7_images() const {
  Smu7Images images;
  images.rlc = Smu7Image{rlc_.payload, rlc_.header.ucode_version};
  images.ce = Smu7Image{ce_.payload, ce_.header.ucode_version};
  images.pfp = Smu7Image{pfp_.payload, pfp_.header.ucode_version};
  images.me = Smu7Image{me_.payload, me_.header.ucode_version};
  images.mec = Smu7Image{mec_.payload, mec_.header.ucode_version};
  images.sdma0 = Smu7Image{sdma0_.payload, sdma0_.header.ucode_version};
  images.sdma1 = Smu7Image{sdma1_.payload, sdma1_.header.ucode_version};
  images.mec_jt_offset = mec_.jt_offset;
  images.mec_jt_size = mec_.jt_size;
  return images;
}

Smu8Images AmdPolarisFirmwareSet::smu8_images() const {
  Smu8Images images;
  images.ce = Smu8Image{ce_.payload, ce_.jt_offset, ce_.jt_size};
  images.pfp = Smu8Image{pfp_.payload, pfp_.jt_offset, pfp_.jt_size};
  images.me = Smu8Image{me_.payload, me_.jt_offset, me_.jt_size};
  images.mec = Smu8Image{mec_.payload, mec_.jt_offset, mec_.jt_size};
  images.rlc = Smu8Image{rlc_.payload, rlc_.jt_offset, rlc_.jt_size};
  images.sdma0 = Smu8Image{sdma0_.payload, sdma0_.jt_offset, sdma0_.jt_size};
  images.sdma1 = Smu8Image{sdma1_.payload, sdma1_.jt_offset, sdma1_.jt_size};
  return images;
}

uint32_t AmdPolarisFirmwareSet::cp_jump_tables(Chip chip, ArrayView<ConstByteView> out) const {
  const uint32_t count = cp_jump_table_count(chip);
  if (count == 0 || out.size() < count) [[unlikely]] return 0;
  const ConstByteView tables[5] = {ce_.jump_table, pfp_.jump_table, me_.jump_table, mec_.jump_table, mec2_.jump_table};
  for (uint32_t i = 0; i < count; ++i) {
    if (tables[i].empty()) [[unlikely]] return 0;
    out[i] = tables[i];
  }
  return count;
}

}  // namespace hardware::amd_polaris
