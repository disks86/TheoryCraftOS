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

// Firmware loading of GC 10.3 through the PSP (docs/Hardware/AMD/Navi2x.md section 8; FirmwarePspSmu.md 7.2, 8.1 to 8.6):
//   - the files of the chip's row of 8: SOS and TA on the four discrete chips, TOC (and TA, or the ASD file on Van Gogh) on the APUs,
//     CAP on a Navi 21 virtual function, the SMU image on the discrete chips, the six graphics images (MEC2 optional), SDMA, VCN by the
//     reported VCN version and DMCUB by the DCN version;
//   - the parse of every file (untrusted input: AmdFwHeader's parsers and the RLC v2.1-v2.4 and DMCUB v1.0 extensions below, every offset
//     checked against the file) and the part of each the PSP is given (8.6.1);
//   - the firmware buffer: every image at its own 4 KiB boundary in one GTT buffer (VRAM on a virtual function), flushed through HDP;
//   - the PSP bring-up and load order of FirmwarePspSmu 7.2 through AmdFwPspLoader, with this chip's options (the Navi 21 virtual-function
//     skips and autoload image, the TAs that apply), and its suspend;
//   - the PSP's mode-1 command for the reset path (AmdNavi2xReset falls back to it when the SMU does not offer Mode1Reset).
// The versions read from the files are kept for the INFO path (17) and the firmware-version gates of 8.
//
// One AmdNavi2xPsp serves one device from its single init / resume / suspend path; it is not shared between threads.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/FirmwareSource.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwAutoload.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwPsp.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwPspLoad.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xChip.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xFirmwareFiles.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xPspReset.hpp"
#include "Utility/ByteBuffer.hpp"
#include "Utility/Optional.hpp"
#include "Utility/FixedString.hpp"

namespace hardware::amd_navi2x {

// The files of 8 one device may read.
enum class FwFile : uint8_t { kSos, kToc, kTa, kAsd, kCap, kSmc, kPfp, kMe, kCe, kMec, kMec2, kRlc, kSdma, kVcn, kDmcub, kCount };
inline constexpr uint32_t kFwFileCount = static_cast<uint32_t>(FwFile::kCount);
const char* fw_file_label(FwFile file);

enum class PspFwStatus : uint8_t {
  kOk,
  kMissingFile,    // a file the chip needs is not in the firmware folder (missing_name() says which)
  kBadFile,        // a file does not parse (header_error() says why)
  kNoMemory,       // the firmware buffer or a file copy could not be allocated
  kPspFailed,      // the PSP refused or did not answer (psp_status() and the load report say where)
  kNotReady,       // load() or suspend() before a successful init()
  kBadArgument,    // a request the chip cannot have (an unknown VCN or DCN version, more VCN instances than VCN 3.x has)
};
const char* psp_fw_status_name(PspFwStatus status);

// What the device knows when it loads firmware.
struct PspFirmwareRequest {
  IpVersion mp0;                  // the PSP version of the discovery table
  IpVersion gc;                   // selects the DMCUB image of DCN 3.0.0 (8)
  IpVersion vcn;                  // instance 0's VCN version (selects the image on GC 10.3.7)
  IpVersion dcn;                  // the display version
  bool virtual_function = false;
  bool display = true;            // a DCN block is present (DMCUB image, the HDCP and DTM TAs)
  uint8_t vcn_instances = 0;      // VCN instances of the discovery table (0: no VCN)
  uint8_t vcn_harvest = 0;        // bit i: VCN instance i harvested (its image is not loaded)
  bool memory_training = false;   // a GDDR6 board with a long-training request (FirmwarePspSmu 8.11)
  bool ras = false;               // RAS is enabled: the RAS TA is started
};

struct FirmwareVersion {
  bool present = false;
  uint32_t version = 0;   // ucode_version of the common header
  uint32_t feature = 0;   // the header extension's feature version, where it has one
};

// One image of the firmware buffer before it is placed.
struct StagedImage {
  amd_fw::UcodeId id = amd_fw::UcodeId::Maximum;
  ConstByteView bytes;
};
inline constexpr uint32_t kMaxStagedImages = 32;

// The Navi 21 virtual function (MP0 11.0.7): the images the host loads, and the image after which AUTOLOAD_RLC is sent (FirmwarePspSmu 7.2
// step 10; facts of the reference driver, see the status file).
amd_fw::UcodeMask vf_skipped_images(IpVersion mp0);
amd_fw::UcodeId vf_autoload_image(IpVersion mp0);

class AmdNavi2xPsp final : public IPspMode1Reset {
 public:
  AmdNavi2xPsp(driver::IFirmwareSource& source, amd_fw::IAmdFwDevice& device, driver::ITimeSource& time, allocators::IAllocator& allocator,
               amd_fw::IPspLoadHooks& hooks);
  ~AmdNavi2xPsp();
  AmdNavi2xPsp(const AmdNavi2xPsp&) = delete;
  AmdNavi2xPsp& operator=(const AmdNavi2xPsp&) = delete;

  // Prepares the PSP (its ring memory), reads and parses the chip's files and copies the images into the firmware buffer. A failure
  // leaves nothing allocated except what AmdFwPsp keeps; a second call starts over.
  [[nodiscard]] PspFwStatus init(const ChipInfo& chip, const PspFirmwareRequest& request);
  // FirmwarePspSmu 7.2 at hardware init (`in_reset` false, `resume` false), after a reset or at resume. `report` receives the loader's
  // report in every case.
  [[nodiscard]] PspFwStatus load(bool in_reset, bool resume, amd_fw::PspLoadReport* report);
  // The suspend of 7.2: TAs, ASD and TMR given back, the ring stopped. The firmware buffer stays for the resume.
  [[nodiscard]] PspFwStatus suspend();
  // The teardown of init(): the firmware buffer and the file copies given back, the versions forgotten (ready() false). The PSP ring's
  // own memory stays with AmdFwPsp until the next init() or the destructor. Call suspend() first if the PSP was loaded.
  void release() { reset_state(); }
  // The PSP's mode-1 reset (FirmwarePspSmu 8.12, 15.9).
  [[nodiscard]] amd_fw::PspStatus mode1_reset() { return psp_status_ = psp_.mode1_reset(); }
  bool psp_mode1_reset() override { return mode1_reset() == amd_fw::PspStatus::Ok; }

  amd_fw::AmdFwPsp& psp() { return psp_; }
  amd_fw::AmdFwPspLoader& loader() { return loader_; }
  bool ready() const { return ready_; }
  amd_fw::PspStatus psp_status() const { return psp_status_; }
  amd_fw::HeaderError header_error() const { return header_error_; }
  FwFile failed_file() const { return failed_file_; }
  StringView missing_name() const { return missing_name_.view(); }
  FirmwareVersion version(FwFile file) const { return versions_[static_cast<uint32_t>(file)]; }
  const RlcImages& rlc() const { return rlc_; }
  CpFirmwareVersions cp_versions() const;
  // What init() placed: the images in microcode-ID order of staging, and their buffer.
  ArrayView<const amd_fw::PspUcode> ucodes() const { return ArrayView<const amd_fw::PspUcode>(ucodes_, ucode_count_); }
  const amd_fw::GpuBuffer& firmware_buffer() const { return buffer_; }
  const amd_fw::PspLoadOptions& options() const { return options_; }
  const amd_fw::PspLoadInputs& inputs() const { return inputs_; }

 private:
  [[nodiscard]] PspFwStatus init_files(const ChipInfo& chip, const PspFirmwareRequest& request);
  [[nodiscard]] PspFwStatus read(FwFile file, const char* name, bool required, bool* found);
  [[nodiscard]] PspFwStatus parse(const ChipInfo& chip, const PspFirmwareRequest& request);
  [[nodiscard]] PspFwStatus stage(bool virtual_function);
  [[nodiscard]] bool add(amd_fw::UcodeId id, ConstByteView bytes);
  ConstByteView file(FwFile f) const {
    const ByteBuffer* b = files_[static_cast<uint32_t>(f)].get();
    return b ? b->view() : ConstByteView();
  }
  // The host-side buffer of a file, created on first use; free_files() gives every one back to the allocator.
  ByteBuffer& file_buffer(FwFile f);
  void free_files();
  bool have(FwFile f) const { return file(f).size() != 0; }
  void reset_state();

  driver::IFirmwareSource& source_;
  amd_fw::IAmdFwDevice& device_;
  amd_fw::AmdFwPsp psp_;
  amd_fw::AmdFwPspLoader loader_;
  allocators::IAllocator& allocator_;
  Optional<ByteBuffer> files_[kFwFileCount];   // engaged only while a file is held (freed when init() fails)
  FirmwareVersion versions_[kFwFileCount];
  amd_fw::PspContainer sos_;
  amd_fw::TaContainer ta_;
  RlcImages rlc_;
  StagedImage staged_[kMaxStagedImages];
  uint32_t staged_count_ = 0;
  amd_fw::PspUcode ucodes_[kMaxStagedImages];
  uint32_t ucode_count_ = 0;
  amd_fw::GpuBuffer buffer_;
  amd_fw::PspLoadInputs inputs_;
  amd_fw::PspLoadOptions options_;
  amd_fw::IpVersion mp0_;
  bool sriov_ = false;
  bool ready_ = false;
  amd_fw::PspStatus psp_status_ = amd_fw::PspStatus::Ok;
  amd_fw::HeaderError header_error_ = amd_fw::HeaderError::None;
  FwFile failed_file_ = FwFile::kCount;
  FixedString<64> missing_name_;
};

}  // namespace hardware::amd_navi2x
