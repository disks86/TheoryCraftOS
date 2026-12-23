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
// Loading the CP, MEC, RLC and SDMA firmware through the SMU 7 of the discrete GFX8 chips (docs/Hardware/AMD/VolcanicIslandsPolaris.md
// 8.3; Topaz, Tonga, Fiji, Polaris 10/11/12, VegaM): the entries of the table of contents from the parsed images (the MEC jump table as a
// separate entry), the firmware buffer with every image page aligned, the table of contents and the SMC's scratch buffer in GPU memory
// (through the GART), and steps 3 to 7: UcodeLoadStatus cleared, the DRAM-address messages, LoadUcodes and the status poll.
//
// The SMC's own image is uploaded and started before this by the FirmwarePspSmu unit (smu7_start); the soft-register base is read from
// the firmware header it leaves at SMC 0x20000.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisAccess.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisFirmware.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisGartBuffer.hpp"

namespace hardware::amd_polaris {

// The SMC address of the firmware header's SoftRegisters field (header at 0x20000: a 20-byte digest, then version, header size, flags,
// entry point, code size, image size, RTOS, SoftRegisters: FirmwarePspSmu.md 7.4).
inline constexpr uint32_t kSmu7SoftRegistersField = 0x20030;
// Sizes the document leaves open (status file): the SMC's scratch buffer of step 4 and, under SR-IOV, the MEC storage area.
inline constexpr uint64_t kSmu7ScratchBytes = 200 * 4096;
inline constexpr uint64_t kSmu7MecStorageBytes = 64 * 4096;

// One TOC entry: the bytes copied into the firmware buffer (an entry whose view is the same as an earlier one's, pointer and size, shares
// its copy: JT2 is JT1), or, with `data` empty, `reserve` zeroed bytes (MEC_STORAGE). `size_bytes`, when not 0, is the entry's
// data_size_byte instead of data.size().
struct Smu7Ucode {
  UcodeId id = UcodeId::Smu;
  uint32_t ucode_version = 0;
  ConstByteView data;
  uint64_t reserve = 0;
  uint32_t size_bytes = 0;
};
struct Smu7UcodeSet {
  Smu7Ucode entries[kTocMaxEntries];
  uint32_t count = 0;
};

// The parsed images (payloads and the common header's ucode_version) and the MEC's jump table (gfx v1.0 jt_offset, jt_size in dwords).
struct Smu7Image {
  ConstByteView payload;
  uint32_t ucode_version = 0;
};
struct Smu7Images {
  Smu7Image rlc, ce, pfp, me, mec, sdma0, sdma1;
  uint32_t mec_jt_offset = 0, mec_jt_size = 0;
};
// The entries in the order of 8.3 step 2: RLC_G, CP_CE, CP_PFP, CP_ME, CP_MEC (the payload up to the jump table), CP_MEC_JT1 (the jump
// table), CP_MEC_JT2 (the same jump table: MEC1 and MEC2 run one image, status file), SDMA0, SDMA1; under SR-IOV MEC_STORAGE
// (kSmu7MecStorageBytes, data_size_byte the MEC payload's size). False for a missing image, an empty or out-of-payload jump table, or
// an image larger than 4 GiB.
[[nodiscard]] bool smu7_ucode_set(const Smu7Images& images, bool sriov, Smu7UcodeSet* out);

enum class Smu7LoadStatus : uint8_t {
  Done,
  BadImages,       // an empty or over-long entry list, an empty entry, an SR-IOV image shorter than its digest
  OutOfMemory,     // no DMA memory
  NoSpace,         // the GART window is full (or the mapping failed)
  NotPrepared,     // load() before prepare()
  NotSmu7,         // the chip has no SMU 7 (Carrizo and Stoney load through SMU 8)
  NoSoftRegisters, // the firmware header names no soft registers: the SMC firmware is not running
  MessageFailed,   // the SMC refused or did not answer a message
  Timeout,         // UcodeLoadStatus never showed every image of the mask
};
const char* smu7_load_status_name(Smu7LoadStatus status);

class AmdPolarisSmu7Loader {
 public:
  AmdPolarisSmu7Loader() = default;
  AmdPolarisSmu7Loader(const AmdPolarisSmu7Loader&) = delete;
  AmdPolarisSmu7Loader& operator=(const AmdPolarisSmu7Loader&) = delete;

  // Steps 1 and 2: the firmware buffer, the table of contents and (when step 4 applies) the scratch buffer. Nothing is kept on failure.
  [[nodiscard]] Smu7LoadStatus prepare(allocators::IAllocator& allocator, AmdPolarisGart& gart, const Smu7UcodeSet& set, Chip chip,
                                       bool sriov);
  // Steps 3 to 7. `mask` 0 takes load_ucode_mask(chip). The last UcodeLoadStatus value read is kept.
  [[nodiscard]] Smu7LoadStatus load(AmdPolarisAccess& access, uint32_t mask = 0);
  void release();

  bool prepared() const { return firmware_.valid(); }
  // The GPU address of an entry's copy (0 if the set has no such entry).
  uint64_t entry_address(UcodeId id) const;
  ConstByteView toc() const { return toc_.view().first(toc_bytes_); }
  uint64_t toc_address() const { return toc_.gpu_address(); }
  uint64_t scratch_address() const { return scratch_.gpu_address(); }
  ConstByteView firmware() const { return firmware_.view(); }
  uint32_t load_status() const { return load_status_; }

 private:
  AmdPolarisGartBuffer firmware_, toc_, scratch_;
  uint32_t toc_bytes_ = 0;
  UcodeId ids_[kTocMaxEntries] = {};
  uint64_t addresses_[kTocMaxEntries] = {};
  uint32_t count_ = 0;
  Chip chip_ = Chip::Count;
  bool sriov_ = false;
  uint32_t load_status_ = 0;
};

}  // namespace hardware::amd_polaris
