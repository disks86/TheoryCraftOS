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

// The firmware files of one GC 11 device (Navi3x.md 7.1 step 4, 8.1, 8.2; FirmwarePspSmu.md 8.1 to 8.5), read from the system's firmware
// folder and parsed once, for the PSP block (and the direct and backdoor loads):
//
//   - GC: PFP, ME, MEC (RS64 gfx v2.0 or F32 gfx v1.0, chosen by the PFP header, 8.2), RLC v2.x, IMU v1.0 (optional on an APU whose PSP
//     loads firmware, 8.1), the MES scheduler (`_mes_2`, then `_mes`) and the MES KIQ (`_mes1`, optional: without it the KIQ is the legacy
//     one), SDMA 6 v2.0; the GC TOC (Navi 31 only) when the RLC backdoor auto-load is the load type;
//   - PSP (when it loads firmware): the `_sos` container (discrete chips; the v13 APUs have none), else the `_toc` file, whose table of
//     contents LOAD_TOC sends; the `_ta` container (optional) with the ASD inside;
//   - SMU: `smu_13_0_x.bin` on the discrete chips (the APUs' PMFW is part of the platform firmware), its payload the image the PSP loads.
//
// Every file is untrusted input: the parsers check every offset; a view handed out lies inside its file. The views stay valid until clear()
// or the next load(). Not thread-safe: the device's bring-up thread loads it.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/FirmwareSource.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwHeader.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwIdentify.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xPspLoad.hpp"
#include "Utility/ByteBuffer.hpp"

namespace hardware::amd_navi3x {

// amd_fw's version type from amd_core's (the two units keep their own).
constexpr amd_fw::IpVersion fw_version(IpVersion v) { return amd_fw::ip(v.major, v.minor, v.revision); }

enum class FirmwareFile : uint8_t { kPfp, kMe, kMec, kRlc, kImu, kMes, kMesKiq, kSdma, kGcToc, kSos, kToc, kTa, kSmu, kCount };
inline constexpr uint32_t kFirmwareFileCount = static_cast<uint32_t>(FirmwareFile::kCount);
const char* firmware_file_name(FirmwareFile file);

enum class FirmwareSetError : uint8_t {
  kNone,
  kNoName,      // the part has no file name (an unknown version or signing variant: every request is refused, 8.1)
  kMissing,     // a file every load of this kind needs is not in the firmware folder (failed_name() says which)
  kBadImage,    // a file that does not parse (header_error() says why), or an RS64 / F32 mix
  kNoMemory,
};
const char* firmware_set_error_name(FirmwareSetError error);

struct FirmwareSetInputs {
  const ChipInfo* chip = nullptr;
  IpVersion gc, sdma, mp0, mp1;
  FirmwareBoard board;
  amd_core::FirmwareVariant variant = amd_core::FirmwareVariant::kPlain;   // GC file names (amd_core::firmware_variant)
  amd_fw::SigningSuffix signing = amd_fw::SigningSuffix::None;              // PSP and SMU names (amd_fw::signing_suffix)
  amd_core::FirmwareLoadMethod load = amd_core::FirmwareLoadMethod::kPsp;
};

class AmdNavi3xFirmwareSet {
 public:
  explicit AmdNavi3xFirmwareSet(allocators::IAllocator& allocator);
  AmdNavi3xFirmwareSet(const AmdNavi3xFirmwareSet&) = delete;
  AmdNavi3xFirmwareSet& operator=(const AmdNavi3xFirmwareSet&) = delete;

  // Reads and parses every file the load type needs. On failure nothing stays loaded and failed_file() / failed_name() / header_error()
  // say which file and why.
  [[nodiscard]] FirmwareSetError load(driver::IFirmwareSource& source, const FirmwareSetInputs& inputs);
  void clear();
  bool loaded() const { return loaded_; }

  const Gc11Firmware& gc() const { return gc_; }
  // The container whose images the PSP loader takes (the `_sos` file, or the `_toc` file on an APU without one); null without PSP load.
  const amd_fw::PspContainer* psp_container() const { return has_container_ ? &container_ : nullptr; }
  const amd_fw::TaContainer* ta() const { return has_ta_ ? &ta_ : nullptr; }
  ConstByteView asd() const;
  // The SMU image the PSP loads (UcodeId::Smc); empty on the APUs and without PSP load.
  ConstByteView smu_image() const { return smu_.payload; }
  const amd_fw::SmcHeader& smu_header() const { return smu_; }
  ConstByteView smu_file() const { return file(FirmwareFile::kSmu); }
  ConstByteView gc_toc() const { return file(FirmwareFile::kGcToc); }
  ConstByteView file(FirmwareFile which) const;

  FirmwareFile failed_file() const { return failed_file_; }
  const amd_core::FirmwareName& failed_name() const { return failed_name_; }
  HeaderError header_error() const { return header_error_; }

 private:
  [[nodiscard]] FirmwareSetError fail(FirmwareSetError error, FirmwareFile file, HeaderError header = HeaderError::None);
  // Reads the first of `names` that exists into the file's buffer. kMissing when none does (`optional`: kNone with the buffer empty).
  [[nodiscard]] FirmwareSetError read(driver::IFirmwareSource& source, FirmwareFile file, ArrayView<const amd_core::FirmwareName> names,
                                      bool optional);
  [[nodiscard]] FirmwareSetError read_gc(driver::IFirmwareSource& source, FirmwareFile file, FirmwareEngine engine, bool optional);
  [[nodiscard]] FirmwareSetError read_psp(driver::IFirmwareSource& source, FirmwareFile file, amd_fw::PspFile kind, bool optional);
  [[nodiscard]] FirmwareSetError parse_gc();
  [[nodiscard]] FirmwareSetError parse_psp();

  ByteBuffer files_[kFirmwareFileCount];
  FirmwareSetInputs inputs_;
  Gc11Firmware gc_;
  amd_fw::PspContainer container_;
  amd_fw::TaContainer ta_;
  amd_fw::SmcHeader smu_;
  bool has_container_ = false, has_ta_ = false, loaded_ = false;
  FirmwareFile failed_file_ = FirmwareFile::kCount;
  amd_core::FirmwareName failed_name_;
  HeaderError header_error_ = HeaderError::None;
};

}  // namespace hardware::amd_navi3x
