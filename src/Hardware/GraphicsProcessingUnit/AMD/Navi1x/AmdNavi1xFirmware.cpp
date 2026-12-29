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

#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xFirmware.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwAutoload.hpp"
#include "Utility/ByteStream.hpp"

namespace hardware::amd_navi1x {
namespace {

using amd_fw::HeaderError;
using amd_fw::UcodeId;

constexpr uint32_t kPage = 4096;

// The list of an RLC v2.1 header: version, feature version, size, offset (from the file start). A size of 0 means no list.
[[nodiscard]] HeaderError read_list(ConstByteView file, ByteReader& reader, RlcImage::List* out) {
  RlcImage::List list;
  list.version = reader.le32();
  list.feature = reader.le32();
  const uint32_t size = reader.le32(), offset = reader.le32();
  if (!reader.ok()) [[unlikely]] return HeaderError::Truncated;
  if (size != 0 && !driver::firmware_slice(file, offset, size, &list.bytes)) [[unlikely]] return HeaderError::BadOffset;
  *out = list;
  return HeaderError::None;
}

constexpr uint32_t page_round(uint32_t bytes) { return (bytes + (kPage - 1)) & ~(kPage - 1); }

}  // namespace

HeaderError parse_rlc(ConstByteView file, RlcImage* out) {
  RlcImage image;
  HeaderError error = amd_fw::parse_common(file, &image.header, &image.ucode);
  if (error != HeaderError::None) [[unlikely]] return error;
  if (image.header.header_major != 2 || image.header.header_minor > 1) [[unlikely]] return HeaderError::BadVersion;
  ByteReader reader(file);
  (void)reader.take(32);
  image.feature_version = reader.le32();
  image.jt_offset = reader.le32();
  image.jt_size = reader.le32();
  (void)reader.take(3 * 4);   // save_and_restore_offset, clear_state_descriptor_offset, avail_scratch_ram_locations
  image.restore_list_size = reader.le32();
  image.format_start = reader.le32();
  image.separate_start = reader.le32();
  image.starting_offsets = reader.le32();
  (void)reader.take(8 * 4);   // the four register-list arrays (size, offset): empty on these images (Navi1x.RlcAutoload.md 5)
  if (!reader.ok()) [[unlikely]] return HeaderError::Truncated;
  if (image.header.header_minor == 1) {
    (void)reader.le32();      // reg_list_format_direct_reg_list_length
    if ((error = read_list(file, reader, &image.cntl)) != HeaderError::None) [[unlikely]] return error;
    if ((error = read_list(file, reader, &image.gpm)) != HeaderError::None) [[unlikely]] return error;
    if ((error = read_list(file, reader, &image.srm)) != HeaderError::None) [[unlikely]] return error;
  }
  if (image.header.header_size_bytes < (image.header.header_minor == 1 ? kRlcV21Bytes : kRlcV20Bytes)) [[unlikely]] {
    return HeaderError::Truncated;   // the header claims to end before its own fields
  }
  *out = image;
  return HeaderError::None;
}

LoadPath load_path(uint16_t device) { return firmware_through_psp(device) ? LoadPath::kPsp : LoadPath::kDirect; }

const char* firmware_status_name(FirmwareStatus status) {
  switch (status) {
    case FirmwareStatus::kOk: return "ok";
    case FirmwareStatus::kNoSource: return "no firmware source";
    case FirmwareStatus::kMissing: return "missing";
    case FirmwareStatus::kBadImage: return "bad image";
    case FirmwareStatus::kNoMemory: return "out of memory";
  }
  return "unknown";
}

ImageNeed image_need(const FirmwareRequest& request, Image image) {
  if (request.chip == nullptr) [[unlikely]] return ImageNeed::kNone;
  FirmwareName name;
  if (!firmware_name(*request.chip, image, request.device, request.pci_revision, &name)) return ImageNeed::kNone;
  const bool psp = load_path(request.device) == LoadPath::kPsp;
  const bool vf = request.virtual_function;
  switch (image) {
    case Image::kPfp: case Image::kMe: case Image::kCe: case Image::kMec: case Image::kSdma: case Image::kSdma1:
      return ImageNeed::kRequired;
    case Image::kMec2:
      return ImageNeed::kOptional;                       // 8: "if it is missing the second MEC is simply not loaded"
    case Image::kRlc:
      return vf ? ImageNeed::kNone : ImageNeed::kRequired;   // 8: the host owns a VF's RLC
    case Image::kSos: case Image::kAsd: case Image::kSmc:
      if (!psp || vf) return ImageNeed::kNone;            // a VF runs no bootloader stage, ASD or SMU of its own
      return ImageNeed::kRequired;
    case Image::kTa:
      return psp && !vf ? ImageNeed::kOptional : ImageNeed::kNone;
    case Image::kCap:
      return psp && vf ? ImageNeed::kOptional : ImageNeed::kNone;
    case Image::kVcn:
      return psp ? ImageNeed::kOptional : ImageNeed::kNone;   // loaded when there; the video engine (13) works without the graphics core
    case Image::kDmcu: case Image::kGpuInfo:
      return ImageNeed::kNone;                           // the display unit's (12), and the discovery table's values instead (7.5)
  }
  return ImageNeed::kNone;
}

AmdNavi1xFirmware::AmdNavi1xFirmware(allocators::IAllocator& allocator)
    : files_{ByteBuffer(allocator), ByteBuffer(allocator), ByteBuffer(allocator), ByteBuffer(allocator), ByteBuffer(allocator),
             ByteBuffer(allocator), ByteBuffer(allocator), ByteBuffer(allocator), ByteBuffer(allocator), ByteBuffer(allocator),
             ByteBuffer(allocator), ByteBuffer(allocator), ByteBuffer(allocator), ByteBuffer(allocator), ByteBuffer(allocator),
             ByteBuffer(allocator)} {}
static_assert(kImageCount == 16, "the ByteBuffer list of the constructor");

bool AmdNavi1xFirmware::set_image(Image image, ConstByteView bytes) {
  ByteBuffer& file = files_[index(image)];
  file.clear();
  present_[index(image)] = false;
  if (bytes.empty()) return true;
  if (!file.append(bytes)) [[unlikely]] return false;
  present_[index(image)] = true;
  return true;
}

void AmdNavi1xFirmware::clear_parsed() {
  pfp_ = me_ = ce_ = mec_ = mec2_ = amd_fw::GfxV1{};
  rlc_ = RlcImage{};
  sdma_[0] = sdma_[1] = amd_fw::CommonHeader{};
  sdma_code_[0] = sdma_code_[1] = ConstByteView();
  smc_ = amd_fw::SmcHeader{};
  sos_ = amd_fw::PspContainer{};
  ta_ = amd_fw::TaContainer{};
  asd_header_ = vcn_header_ = amd_fw::CommonHeader{};
  asd_ = vcn_ = cap_ = ConstByteView();
}

FirmwareStatus AmdNavi1xFirmware::fail(const FirmwareRequest& request, Image image, FirmwareStatus status) {
  failed_ = FirmwareName{};
  if (request.chip != nullptr) (void)firmware_name(*request.chip, image, request.device, request.pci_revision, &failed_);
  return status;
}

FirmwareStatus AmdNavi1xFirmware::read(driver::IFirmwareSource* source, const FirmwareRequest& request) {
  failed_ = FirmwareName{};
  for (uint32_t i = 0; i < kImageCount; ++i) {
    files_[i].clear();
    present_[i] = false;
  }
  clear_parsed();
  if (request.chip == nullptr) [[unlikely]] return FirmwareStatus::kMissing;
  if (source == nullptr) [[unlikely]] return FirmwareStatus::kNoSource;
  for (uint32_t i = 0; i < kImageCount; ++i) {
    const Image image = static_cast<Image>(i);
    const ImageNeed need = image_need(request, image);
    if (need == ImageNeed::kNone) continue;
    FirmwareName name;
    if (!firmware_name(*request.chip, image, request.device, request.pci_revision, &name)) [[unlikely]] return fail(request, image, FirmwareStatus::kMissing);
    if (!source->read(name.view(), files_[i]) || files_[i].size() == 0) {
      files_[i].clear();
      if (need == ImageNeed::kRequired) return fail(request, image, FirmwareStatus::kMissing);   // ordinary before the mount
      continue;
    }
    present_[i] = true;
  }
  return parse(request);
}

FirmwareStatus AmdNavi1xFirmware::parse_one(const FirmwareRequest& request, Image image) {
  const ConstByteView bytes = files_[index(image)].view();
  HeaderError error = HeaderError::None;
  switch (image) {
    case Image::kPfp: error = amd_fw::parse_gfx_v1(bytes, &pfp_); break;
    case Image::kMe: error = amd_fw::parse_gfx_v1(bytes, &me_); break;
    case Image::kCe: error = amd_fw::parse_gfx_v1(bytes, &ce_); break;
    case Image::kMec: error = amd_fw::parse_gfx_v1(bytes, &mec_); break;
    case Image::kMec2: error = amd_fw::parse_gfx_v1(bytes, &mec2_); break;
    case Image::kRlc: error = parse_rlc(bytes, &rlc_); break;
    case Image::kSdma: error = amd_fw::parse_common(bytes, &sdma_[0], &sdma_code_[0]); break;
    case Image::kSdma1: error = amd_fw::parse_common(bytes, &sdma_[1], &sdma_code_[1]); break;
    case Image::kSmc: error = amd_fw::parse_smc(bytes, &smc_); break;
    case Image::kSos: error = amd_fw::parse_psp_container(bytes, amd_fw::PspContainerOptions{}, &sos_); break;
    case Image::kTa: error = amd_fw::parse_ta_container(bytes, &ta_); break;
    case Image::kAsd: error = amd_fw::parse_common(bytes, &asd_header_, &asd_); break;
    case Image::kVcn: error = amd_fw::parse_common(bytes, &vcn_header_, &vcn_); break;
    case Image::kCap: {
      amd_fw::CommonHeader header;
      error = amd_fw::parse_common(bytes, &header, &cap_);
      break;
    }
    case Image::kDmcu: case Image::kGpuInfo:
      return FirmwareStatus::kOk;   // kept as files: their readers are elsewhere
  }
  if (error != HeaderError::None) [[unlikely]] return fail(request, image, FirmwareStatus::kBadImage);
  // A CP image's jump table lies inside its payload (checked by the parser); MEC's code part must be non-empty once the table is cut off.
  if ((image == Image::kMec || image == Image::kMec2)) {
    const amd_fw::GfxV1& mec = image == Image::kMec ? mec_ : mec2_;
    if (uint64_t{mec.jt_size} * 4 >= mec.payload.size()) [[unlikely]] return fail(request, image, FirmwareStatus::kBadImage);
  }
  if (image == Image::kSmc && smc_.payload.empty()) [[unlikely]] return fail(request, image, FirmwareStatus::kBadImage);
  return FirmwareStatus::kOk;
}

FirmwareStatus AmdNavi1xFirmware::parse(const FirmwareRequest& request) {
  failed_ = FirmwareName{};
  clear_parsed();
  if (request.chip == nullptr) [[unlikely]] return FirmwareStatus::kMissing;
  path_ = load_path(request.device);
  for (uint32_t i = 0; i < kImageCount; ++i) {
    const Image image = static_cast<Image>(i);
    const ImageNeed need = image_need(request, image);
    if (!present_[i]) {
      if (need == ImageNeed::kRequired) [[unlikely]] return fail(request, image, FirmwareStatus::kMissing);
      continue;
    }
    if (need == ImageNeed::kNone) continue;   // set by a test or left from another request: not this chip's
    const FirmwareStatus status = parse_one(request, image);
    if (status != FirmwareStatus::kOk) [[unlikely]] return status;
  }
  // 8: Cyan Skillfish's RLC image (header 2.0) has no lists; Navi 10/12/14 carry all three (header 2.1).
  return FirmwareStatus::kOk;
}

const amd_fw::GfxV1& AmdNavi1xFirmware::cp(Image image) const {
  switch (image) {
    case Image::kPfp: return pfp_;
    case Image::kMe: return me_;
    case Image::kCe: return ce_;
    case Image::kMec: return mec_;
    case Image::kMec2: return mec2_;
    default: return empty_cp_;
  }
}

CpFirmware AmdNavi1xFirmware::cp_firmware() const {
  CpFirmware fw;
  fw.me = me_.header.ucode_version;
  fw.me_feature = me_.feature_version;
  fw.pfp = pfp_.header.ucode_version;
  fw.pfp_feature = pfp_.feature_version;
  fw.mec = mec_.header.ucode_version;
  fw.mec_feature = mec_.feature_version;
  return fw;
}

FirmwareVersions AmdNavi1xFirmware::versions() const {
  FirmwareVersions v;
  v.me = me_.header.ucode_version;
  v.me_feature = me_.feature_version;
  v.pfp = pfp_.header.ucode_version;
  v.pfp_feature = pfp_.feature_version;
  v.ce = ce_.header.ucode_version;
  v.ce_feature = ce_.feature_version;
  v.mec = mec_.header.ucode_version;
  v.mec_feature = mec_.feature_version;
  v.mec2 = mec2_.header.ucode_version;
  v.mec2_feature = mec2_.feature_version;
  v.rlc = rlc_.header.ucode_version;
  v.rlc_feature = rlc_.feature_version;
  v.rlc_srlc = rlc_.cntl.version;
  v.rlc_srlg = rlc_.gpm.version;
  v.rlc_srls = rlc_.srm.version;
  v.sdma = sdma_[0].ucode_version;
  v.sdma1 = sdma_[1].ucode_version;
  v.smc = smc_.header.ucode_version;
  v.vcn = vcn_header_.ucode_version;
  v.sos = sos_.image(amd_fw::PspImage::Sos).version;
  v.asd = asd_header_.ucode_version;
  return v;
}

uint32_t psp_images(const AmdNavi1xFirmware& firmware, bool virtual_function, ArrayView<PspImage> out) {
  uint32_t count = 0;
  bool ok = true;
  auto add = [&](UcodeId id, ConstByteView bytes, uint32_t load_bytes) {
    if (bytes.empty()) return;
    if (count >= out.size()) [[unlikely]] {
      ok = false;
      return;
    }
    out[count++] = PspImage{id, bytes, load_bytes};
  };
  auto whole = [&](UcodeId id, ConstByteView bytes) {
    if (bytes.size() > UINT32_MAX) [[unlikely]] {
      ok = false;
      return;
    }
    add(id, bytes, static_cast<uint32_t>(bytes.size()));
  };
  if (virtual_function && firmware.present(Image::kCap)) whole(UcodeId::Cap, firmware.cap());
  if (!firmware.present(Image::kSdma) || !firmware.present(Image::kSdma1)) [[unlikely]] return 0;
  whole(UcodeId::Sdma0, firmware.sdma_code(0));
  whole(UcodeId::Sdma1, firmware.sdma_code(1));
  if (!firmware.present(Image::kCe) || !firmware.present(Image::kPfp) || !firmware.present(Image::kMe) || !firmware.present(Image::kMec))
      [[unlikely]] {
    return 0;
  }
  whole(UcodeId::CpCe, firmware.cp(Image::kCe).payload);
  whole(UcodeId::CpPfp, firmware.cp(Image::kPfp).payload);
  whole(UcodeId::CpMe, firmware.cp(Image::kMe).payload);
  auto mec_code = [](const amd_fw::GfxV1& mec) { return mec.payload.first(mec.payload.size() - uint64_t{mec.jt_size} * 4); };
  whole(UcodeId::CpMec1, mec_code(firmware.cp(Image::kMec)));
  if (firmware.present(Image::kMec2)) whole(UcodeId::CpMec2, mec_code(firmware.cp(Image::kMec2)));
  if (!virtual_function) {
    if (!firmware.present(Image::kRlc)) [[unlikely]] return 0;
    const RlcImage& rlc = firmware.rlc();
    // Section 8: each non-empty list as its own image, padded to a page.
    add(UcodeId::RlcRestoreListCntl, rlc.cntl.bytes, page_round(static_cast<uint32_t>(rlc.cntl.bytes.size())));
    add(UcodeId::RlcRestoreListGpmMem, rlc.gpm.bytes, page_round(static_cast<uint32_t>(rlc.gpm.bytes.size())));
    add(UcodeId::RlcRestoreListSrmMem, rlc.srm.bytes, page_round(static_cast<uint32_t>(rlc.srm.bytes.size())));
    whole(UcodeId::RlcG, rlc.ucode);
    if (firmware.present(Image::kSmc)) whole(UcodeId::Smc, firmware.smc().payload);
  }
  if (firmware.present(Image::kVcn)) whole(UcodeId::Vcn, firmware.vcn());
  return ok ? count : 0;
}

bool layout_psp_images(ArrayView<const PspImage> images, ArrayView<uint32_t> offsets, uint32_t* total_bytes) {
  if (images.size() > offsets.size()) [[unlikely]] return false;
  amd_fw::FirmwareBufferLayout layout;
  for (uint64_t i = 0; i < images.size(); ++i) {
    const uint32_t bytes = images[i].load_bytes > images[i].bytes.size() ? images[i].load_bytes : static_cast<uint32_t>(images[i].bytes.size());
    amd_fw::FirmwareBufferLayout::Placement placement;
    if (layout.add(bytes, &placement) != amd_fw::LayoutError::None) [[unlikely]] return false;
    offsets[i] = placement.offset;
  }
  *total_bytes = layout.total_bytes();
  return true;
}

bool fill_psp_buffer(ArrayView<const PspImage> images, ArrayView<const uint32_t> offsets, ByteView buffer) {
  if (images.size() > offsets.size()) [[unlikely]] return false;
  for (uint64_t i = 0; i < images.size(); ++i) {
    ByteView target;
    if (!buffer.try_subview(offsets[i], images[i].bytes.size(), &target)) [[unlikely]] return false;
    target.copy_from(images[i].bytes);
  }
  return true;
}

}  // namespace hardware::amd_navi1x
