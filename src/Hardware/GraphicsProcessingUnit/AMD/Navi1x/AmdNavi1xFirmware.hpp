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

// The firmware of a Navi 1x chip (docs/Hardware/AMD/Navi1x.md section 8, FirmwarePspSmu.md 8.2 to 8.8, Navi1x.RlcAutoload.md section 5):
//   - which images a chip and load path need (the PSP path of every discrete chip and Cyan Skillfish 2, the direct path of the other Cyan
//     Skillfish parts; a Navi 12 virtual function leaves the RLC and SMU images to its host and adds the capability table);
//   - reading them through the IFirmwareSource the unit was lent and parsing their headers (the firmware unit's parsers for the common,
//     CP v1, PSP and TA containers and the SMC header; the RLC v2.0/v2.1 header here, for its three save/restore lists);
//   - the version requirements of section 8 (combined write-then-wait, 32-bit predication, cleaner shader) and the versions user mode is
//     told (17);
//   - the images the PSP loads as LOAD_IP_FW, in microcode-ID order with the bytes 8.6.1 copies of each (CE, PFP, ME whole; MEC without
//     its jump table, which autoload makes unnecessary; the RLC lists as types 22, 20, 21 each padded to a page; RLC_G; SDMA 0 and 1; SMC;
//     VCN), and their layout in one firmware buffer (each image 4 KiB aligned).
//
// Everything here is untrusted input checked before use: a header that leaves the file, a size that does not match, a list that overlaps
// nothing it should, an image larger than 4 GiB of buffer is refused with the image's name kept for status().
#pragma once
#include <stdint.h>
#include "Hardware/Driver/FirmwareSource.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwEnums.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwHeader.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xChip.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xKiq.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xRings.hpp"
#include "Allocators/IAllocator.hpp"
#include "Utility/ByteBuffer.hpp"

namespace hardware::amd_navi1x {

inline constexpr uint32_t kImageCount = static_cast<uint32_t>(Image::kGpuInfo) + 1;

// The RLC image (header 2.0 on Cyan Skillfish, 2.1 on Navi 10/12/14). The v2.1 list fields follow the 18 words of v2.0 after the common
// header; their positions are not in the document (FirmwarePspSmu.md 8.3 names them only) and are taken from the reference header as a
// fact (status file): byte 104 the direct register-list length, then for CNTL, GPM and SRM in turn version, feature version, size, offset.
struct RlcImage {
  amd_fw::CommonHeader header;
  ConstByteView ucode;                 // the payload: the RLC_G microcode
  uint32_t feature_version = 0;
  uint32_t jt_offset = 0, jt_size = 0;
  uint32_t restore_list_size = 0, format_start = 0, separate_start = 0, starting_offsets = 0;   // read, not used on GC 10 (section 8)
  struct List {
    ConstByteView bytes;               // empty: the image carries none
    uint32_t version = 0, feature = 0;
  };
  List cntl, gpm, srm;                 // v2.1 only
};
inline constexpr uint32_t kRlcV20Bytes = 32 + 18 * 4, kRlcV21Bytes = kRlcV20Bytes + 13 * 4;
[[nodiscard]] amd_fw::HeaderError parse_rlc(ConstByteView file, RlcImage* out);

enum class LoadPath : uint8_t { kPsp, kDirect };
// Section 8: the PSP path on the discrete chips and Cyan Skillfish 2, the direct path on the other Cyan Skillfish parts.
LoadPath load_path(uint16_t device);

enum class FirmwareStatus : uint8_t {
  kOk,
  kNoSource,     // the unit was lent no firmware source (no file system yet: section 12 of the contract)
  kMissing,      // a required image is not there
  kBadImage,     // an image's header is broken
  kNoMemory,
};
const char* firmware_status_name(FirmwareStatus status);

// What the bring-up needs to know to pick the images.
struct FirmwareRequest {
  const ChipInfo* chip = nullptr;
  uint16_t device = 0;
  uint8_t pci_revision = 0;
  bool virtual_function = false;
};

// Whether `image` is read for this request at all, and whether its absence stops the bring-up.
enum class ImageNeed : uint8_t { kNone, kOptional, kRequired };
ImageNeed image_need(const FirmwareRequest& request, Image image);

// The versions user mode is told (17) and the bring-up checks (8).
struct FirmwareVersions {
  uint32_t me = 0, me_feature = 0, pfp = 0, pfp_feature = 0, ce = 0, ce_feature = 0;
  uint32_t mec = 0, mec_feature = 0, mec2 = 0, mec2_feature = 0;
  uint32_t rlc = 0, rlc_feature = 0, rlc_srlc = 0, rlc_srlg = 0, rlc_srls = 0;
  uint32_t sdma = 0, sdma1 = 0, smc = 0, vcn = 0, sos = 0, asd = 0;
};

inline constexpr uint32_t kPredication32MeFeature = 32;                    // 8: 32-bit predication
// The cleaner-shader versions of section 8 (kCleanerMe, kCleanerPfp, kCleanerMec) are AmdNavi1xRings.hpp's, which applies them.

class AmdNavi1xFirmware {
 public:
  explicit AmdNavi1xFirmware(allocators::IAllocator& allocator);
  AmdNavi1xFirmware(const AmdNavi1xFirmware&) = delete;
  AmdNavi1xFirmware& operator=(const AmdNavi1xFirmware&) = delete;

  // Reads and parses every image the request needs. On failure `failed()` names the image (its linux-firmware name). Images read by an
  // earlier call are dropped first.
  [[nodiscard]] FirmwareStatus read(driver::IFirmwareSource* source, const FirmwareRequest& request);
  // Parses images already in the buffers (read() calls it; a test fills the buffers with set_image()).
  [[nodiscard]] FirmwareStatus parse(const FirmwareRequest& request);
  [[nodiscard]] bool set_image(Image image, ConstByteView bytes);

  const FirmwareName& failed() const { return failed_; }
  LoadPath path() const { return path_; }
  bool present(Image image) const { return present_[index(image)]; }
  ConstByteView file(Image image) const { return files_[index(image)].view(); }

  const amd_fw::GfxV1& cp(Image image) const;   // kPfp, kMe, kCe, kMec, kMec2 (an empty record for another image)
  const RlcImage& rlc() const { return rlc_; }
  const amd_fw::CommonHeader& sdma_header(uint32_t instance) const { return sdma_[instance & 1]; }
  ConstByteView sdma_code(uint32_t instance) const { return sdma_code_[instance & 1]; }
  const amd_fw::SmcHeader& smc() const { return smc_; }
  const amd_fw::PspContainer& sos() const { return sos_; }
  const amd_fw::TaContainer& ta() const { return ta_; }
  ConstByteView asd() const { return asd_; }
  ConstByteView vcn() const { return vcn_; }
  ConstByteView cap() const { return cap_; }

  CpFirmware cp_firmware() const;
  FirmwareVersions versions() const;
  bool predication32() const { return present(Image::kMe) && me_.feature_version >= kPredication32MeFeature; }

 private:
  static uint32_t index(Image image) { return static_cast<uint32_t>(image); }
  [[nodiscard]] FirmwareStatus fail(const FirmwareRequest& request, Image image, FirmwareStatus status);
  [[nodiscard]] FirmwareStatus parse_one(const FirmwareRequest& request, Image image);
  void clear_parsed();

  ByteBuffer files_[kImageCount];
  bool present_[kImageCount] = {};
  FirmwareName failed_;
  LoadPath path_ = LoadPath::kPsp;
  amd_fw::GfxV1 pfp_, me_, ce_, mec_, mec2_, empty_cp_;
  RlcImage rlc_;
  amd_fw::CommonHeader sdma_[2];
  ConstByteView sdma_code_[2];
  amd_fw::SmcHeader smc_;
  amd_fw::PspContainer sos_;
  amd_fw::TaContainer ta_;
  amd_fw::CommonHeader vcn_header_, asd_header_;
  ConstByteView asd_, vcn_, cap_;
};

// --- 8.6.1: the images the PSP loads ---------------------------------------------------------------------------------------------------

// One LOAD_IP_FW image: its microcode ID and the bytes copied into the firmware buffer (the PSP reads `bytes.size()` of them, or the
// page-padded size for the RLC lists).
struct PspImage {
  amd_fw::UcodeId id = amd_fw::UcodeId::Maximum;
  ConstByteView bytes;
  uint32_t load_bytes = 0;   // what the PSP is told to read
};
inline constexpr uint32_t kMaxPspImages = 16;

// The images in microcode-ID order (SDMA0, SDMA1, CP_CE, CP_PFP, CP_ME, CP_MEC1, CP_MEC2, the RLC lists CNTL/GPM/SRM, RLC_G, SMC, VCN; CAP
// first on a VF). A VF leaves out the RLC and SMC. MEC jump tables are not loaded (autoload, FirmwarePspSmu.md 7.2 step 10). Returns the
// count, 0 when `out` is too small or a required image is missing.
uint32_t psp_images(const AmdNavi1xFirmware& firmware, bool virtual_function, ArrayView<PspImage> out);

// The placement of each image in the firmware buffer (8.6.1: one after the other, each 4 KiB aligned) and the buffer's size. False on
// overflow or more than `offsets` holds.
[[nodiscard]] bool layout_psp_images(ArrayView<const PspImage> images, ArrayView<uint32_t> offsets, uint32_t* total_bytes);
// Copies the images into `buffer` (the CPU view of the firmware buffer, `total_bytes` long, zeroed by its allocator) at their offsets.
[[nodiscard]] bool fill_psp_buffer(ArrayView<const PspImage> images, ArrayView<const uint32_t> offsets, ByteView buffer);

}  // namespace hardware::amd_navi1x
