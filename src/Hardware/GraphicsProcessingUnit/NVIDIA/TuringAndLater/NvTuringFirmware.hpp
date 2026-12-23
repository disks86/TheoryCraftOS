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

// Firmware of the Turing-and-later family (docs/Hardware/Nvidia/TuringAndLater.md sections 7.3 and 8):
//
//   - the file names each chip needs on each path (8): the GSP-RM set per version (booter chips: booter_load, booter_unload, bootloader,
//     gsp; FSP chips: fmc, bootloader, gsp) and the non-GSP sets of TU10x/TU11x and GA102 to GA107 (SEC2, ACR, the graphics images and
//     register lists, the VPR scrubber);
//   - the graphics register lists (7.3, 8; their formats from MaxwellPascal.md 8.1): sw_nonctx, sw_ctx, sw_bundle_init,
//     sw_method_init and sw_veid_bundle_init on Turing, the regions of NET_img.bin on GA102 to GA107, parsed and checked before anything
//     is written to the GPU;
//   - loading the whole graphics set from an IFirmwareSource.
//
// Every image is untrusted input: the parsers use ByteReader and firmware_slice only, and refuse what breaks a rule they check.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/FirmwareSource.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/GspRm/NvGspChip.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringChip.hpp"
#include "Utility/ByteBuffer.hpp"
#include "Utility/FixedString.hpp"
#include "Utility/Optional.hpp"

namespace hardware::nv_turing {

enum class NvTuringFirmwareStatus : uint8_t {
  Ok,
  Missing,       // the source has no file of that name (an ordinary outcome before the file system is mounted)
  BadImage,      // the file breaks a rule of its format
  Unsupported,   // the chip does not use this path or version
  OutOfMemory,
};
[[nodiscard]] const char* nv_turing_firmware_status_name(NvTuringFirmwareStatus status);

// ---- 8: file names ----

enum class NvTuringFirmwarePath : uint8_t { Gsp, NonGsp };

enum class NvTuringFirmwareRole : uint8_t {
  GspBooterLoad, GspBooterUnload, GspBootloader, GspImage, GspFmc,
  Sec2Desc, Sec2Image, Sec2Sig, Sec2HsBootloaderSig,
  AcrBootloader, AcrAhesasc, AcrAsb, AcrUnloadBootloader, AcrUnload,
  FecsBootloader, FecsInst, FecsData, FecsSig, GpccsBootloader, GpccsInst, GpccsData, GpccsSig,
  SwCtx, SwNonctx, SwBundleInit, SwMethodInit, SwVeidBundleInit, NetImage,
  Scrubber,
};
[[nodiscard]] const char* nv_turing_firmware_role_name(NvTuringFirmwareRole role);

struct NvTuringFirmwareFile {
  NvTuringFirmwareRole role = NvTuringFirmwareRole::GspImage;
  FixedString<64> name;          // "nvidia/tu102/gsp/gsp-570.144.bin"
  bool optional = false;         // the VPR scrubber: nouveau warns and goes on without it (7.2 step 2)
};

struct NvTuringFirmwareList {
  static constexpr uint32_t kMaxFiles = 32;
  NvTuringFirmwareFile files[kMaxFiles];
  uint32_t count = 0;
  const NvTuringFirmwareFile* find(NvTuringFirmwareRole role) const;
};

// The version string of a GSP-RM release: "570.144" or "535.113.01".
[[nodiscard]] StringView nv_turing_gsp_version_name(nv_gsp::NvGspVersion version);

// The files of section 8 for `chip` on `path` (`version` is used by the GSP path only). Unsupported for the non-GSP path of a chip that
// has none (1.4), and for 535.113.01 on Hopper and Blackwell (8: 570.144 only).
[[nodiscard]] NvTuringFirmwareStatus nv_turing_firmware_files(const NvTuringChip& chip, NvTuringFirmwarePath path, nv_gsp::NvGspVersion version,
                                                              NvTuringFirmwareList* out);

// ---- 7.3, 8: register lists ----

// What a list's entries are sent to, which decides the checks:
//   Registers: BAR0 writes (sw_nonctx, sw_ctx, NET_img regions 5 and 48 to 51): the address must be 4-byte aligned and below 16 MiB.
//   Bundles: the bundle port (sw_bundle_init, sw_veid_bundle_init, regions 4, 28 and 34): any address.
//   Methods: the method-default port (sw_method_init, region 7): bits 15:0 the class (not 0), bits 31:16 the method index, which must fit
//            the port's 12-bit field (MaxwellPascal.md 11.1: bits 27:16 of 0x404488).
enum class NvTuringListUse : uint8_t { Registers, Bundles, Methods };
// The entry layout (MaxwellPascal.md 8.1, TuringAndLater.md 7.3): {address, value}, {address, index, value}, or the 64-bit bundle list's
// {address, value bits 63:32, value bits 31:0}.
enum class NvTuringListLayout : uint8_t { AddressValue, AddressIndexValue, AddressValue64 };

struct NvTuringListEntry {
  uint32_t address = 0;
  uint32_t index = 0;    // sw_ctx only; no driver uses it (MaxwellPascal.md 8.1)
  uint64_t value = 0;
};

class NvTuringRegisterList {
 public:
  NvTuringRegisterList() = default;
  // A view of `bytes` (which must outlive the list). BadImage when the size is not a whole number of entries or an entry breaks the rule
  // of `use`; an empty list is valid (nothing to send).
  [[nodiscard]] static NvTuringFirmwareStatus parse(ConstByteView bytes, NvTuringListLayout layout, NvTuringListUse use, NvTuringRegisterList* out);

  uint32_t count() const { return count_; }
  bool empty() const { return count_ == 0; }
  NvTuringListUse use() const { return use_; }
  // Entry `i` (< count()); an index past the end gives an empty entry.
  NvTuringListEntry at(uint32_t i) const;

 private:
  ConstByteView bytes_;
  NvTuringListLayout layout_ = NvTuringListLayout::AddressValue;
  NvTuringListUse use_ = NvTuringListUse::Registers;
  uint32_t count_ = 0;
};
[[nodiscard]] uint32_t nv_turing_list_entry_bytes(NvTuringListLayout layout);

// ---- 7.3: NET_img.bin ----

// Region IDs of 7.3.
inline constexpr uint32_t kNvTuringNetFecsData = 0, kNvTuringNetFecsCode = 1, kNvTuringNetGpccsData = 2, kNvTuringNetGpccsCode = 3,
                          kNvTuringNetBundleInit = 4, kNvTuringNetCtx = 5, kNvTuringNetMethodInit = 7, kNvTuringNetVeidBundleInit = 28,
                          kNvTuringNetBundle64 = 34, kNvTuringNetNonCtxFirst = 48, kNvTuringNetNonCtxLast = 51;

// A header of two words (version, region count) and `count` descriptors of three words (ID, size, offset from the start of the file).
// Refused: a short header or descriptor table, a region outside the file, two descriptors with one ID, more than kMaxRegions regions.
class NvTuringNetImage {
 public:
  static constexpr uint32_t kMaxRegions = 64;
  [[nodiscard]] NvTuringFirmwareStatus parse(ConstByteView file);
  uint32_t version() const { return version_; }
  uint32_t region_count() const { return count_; }
  // The bytes of region `id`, or false when the file has none.
  [[nodiscard]] bool region(uint32_t id, ConstByteView* out) const;

 private:
  struct Region {
    uint32_t id;
    ConstByteView bytes;
  };
  Region regions_[kMaxRegions] = {};
  uint32_t count_ = 0;
  uint32_t version_ = 0;
};

// ---- the graphics set (7.3 register lists and, on GA10x, the FECS/GPCCS images) ----

// The register lists of the non-GSP graphics bring-up, in the order 7.3 applies them, and the FECS/GPCCS code and data (from NET_img.bin
// on GA102 to GA107; on Turing they are separate LS files that the ACR flow loads, and these views stay empty). The views point into the
// files the object owns.
class NvTuringGrFirmware {
 public:
  explicit NvTuringGrFirmware(allocators::IAllocator& allocator);
  NvTuringGrFirmware(const NvTuringGrFirmware&) = delete;
  NvTuringGrFirmware& operator=(const NvTuringGrFirmware&) = delete;

  // Reads and parses every list `chip` needs (TU10x/TU11x: the five sw_*.bin files; GA102 to GA107: NET_img.bin with regions 0 to 5, 7,
  // 28, 34 and 48 to 51). `missing` (may be null) gets the first file that was absent or bad. Unsupported on chips without a non-GSP path.
  // Nothing stays loaded on failure.
  [[nodiscard]] NvTuringFirmwareStatus load(driver::IFirmwareSource& source, const NvTuringChip& chip, FixedString<64>* missing);
  // The same from file contents already in memory (`net_image` for GA10x; the five lists for Turing, in the order nonctx, ctx, bundle,
  // method, veid). The bytes are copied.
  [[nodiscard]] NvTuringFirmwareStatus load_turing(ConstByteView nonctx, ConstByteView ctx, ConstByteView bundle, ConstByteView method,
                                                   ConstByteView veid);
  [[nodiscard]] NvTuringFirmwareStatus load_net_image(ConstByteView net_image);
  void release();
  bool loaded() const { return loaded_; }

  // sw_nonctx (Turing) or regions 48, 49, 50, 51 (GA10x), applied in that order (7.3).
  uint32_t nonctx_count() const { return nonctx_count_; }
  const NvTuringRegisterList& nonctx(uint32_t i) const { return nonctx_[i < nonctx_count_ ? i : 0]; }
  const NvTuringRegisterList& ctx() const { return ctx_; }
  const NvTuringRegisterList& bundles() const { return bundles_; }
  const NvTuringRegisterList& methods() const { return methods_; }
  const NvTuringRegisterList& veid_bundles() const { return veid_; }
  const NvTuringRegisterList& bundles64() const { return bundles64_; }   // GA10x only (region 34); empty on Turing
  ConstByteView fecs_code() const { return fecs_code_; }
  ConstByteView fecs_data() const { return fecs_data_; }
  ConstByteView gpccs_code() const { return gpccs_code_; }
  ConstByteView gpccs_data() const { return gpccs_data_; }

 private:
  [[nodiscard]] NvTuringFirmwareStatus parse_turing(uint32_t* failed);
  [[nodiscard]] NvTuringFirmwareStatus parse_net_image();

  ByteBuffer files_[5];   // Turing: nonctx, ctx, bundle, method, veid; GA10x: files_[0] holds NET_img.bin
  NvTuringRegisterList nonctx_[4];
  uint32_t nonctx_count_ = 0;
  NvTuringRegisterList ctx_, bundles_, methods_, veid_, bundles64_;
  ConstByteView fecs_code_, fecs_data_, gpccs_code_, gpccs_data_;
  bool loaded_ = false;
};

}  // namespace hardware::nv_turing
