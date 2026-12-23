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

// The firmware images of an Adreno GPU with a GMU (docs/Hardware/Qualcomm/AdrenoGmu.md section 8, AdrenoGmu.Hfi.md sections 1 and 2):
//
// - lookup by the names of section 1.1, "qcom/<name>" first, then "<name>" (section 8.1);
// - the SQE (CP microcode) image: its version word, firmware id and the per-image version checks (section 8.2), and the AQE image of A8xx;
// - the GMU image: the legacy (A630 family) and RGMU raw ITCM images, and the block images of every other chip, with their metadata blocks
//   (memory requests, version words) and A8xx capability blobs (section 8.4).
//
// Images are untrusted: every parser here reads through ByteReader and views, checks every size and address before anything is used, and
// validates a whole image before the first word of it is loaded, so a bad image is rejected without having touched the device.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/FirmwareSource.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuCatalog.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/ByteBuffer.hpp"
#include "Utility/ByteStream.hpp"
#include "Utility/StringView.hpp"

namespace hardware::adreno_gmu {

// Reads `name` as Linux's loader would find it: "qcom/<name>", then "<name>" (a catalog name that already holds "qcom/" is found by the second).
// `used` (optional) gets 0 or 1. False if neither exists.
[[nodiscard]] bool read_firmware(driver::IFirmwareSource& source, StringView name, ByteBuffer& out, uint32_t* used = nullptr);

// --------------------------------------------------------------------------------------------------------------------------------- SQE

struct SqeImage {
  ConstByteView upload;        // the file from byte 4: what goes into the GPU buffer
  uint32_t version_word = 0;   // file word 1 (uploaded word 0, a NOP carrying the version)
  uint32_t firmware_id = 0;    // bits 23:12 of the version word
  uint32_t version = 0;        // bits 11:0
  uint32_t table_word = 0;     // file word 2 (a NOP whose payload holds the packet-table offset)
  uint32_t patch_word = 0;     // file word 3 (`p` of the a630 check)
};

enum class SqeStatus : uint8_t {
  Ok,
  Truncated,      // fewer than four words
  NotWords,       // the size is not a multiple of 4
  TooOld,         // the version check of section 8.2 failed
  NotForChip,     // an image the chip's generation does not accept at all (an unknown A6xx image)
};

// Splits a SQE or AQE file (section 8.2). Does not judge the version.
[[nodiscard]] SqeStatus parse_sqe(ConstByteView file, SqeImage* out);
// The version checks of section 8.2 for the chip's SQE image name.
[[nodiscard]] SqeStatus check_sqe_version(const ChipInfo& chip, const SqeImage& image);
// The A6xx read-pointer shadow (CP_WHERE_AM_I) is usable: the a630 image passed its check (always true for others that pass).
bool sqe_supports_where_am_i(const SqeImage& image);
// The firmware id of bits 23:12 as a known image, or nullptr.
const char* sqe_firmware_id_name(uint32_t firmware_id);

// --------------------------------------------------------------------------------------------------------------------------------- GMU

// Where things may be loaded in the GMU's address space: the two TCMs, the windows of Hfi.md section 2 (for checking memory requests), and the
// host buffers that back GMU ranges (section 9.1).
struct GmuAddressRange {
  uint32_t address = 0;
  uint32_t bytes = 0;
  bool contains(uint32_t start, uint32_t length) const {
    return start >= address && start - address <= bytes && length <= bytes - (start - address);
  }
};

struct GmuLayout {
  static constexpr uint32_t kMaxWindows = 6, kMaxBuffers = 12;
  GmuAddressRange itcm, dtcm;
  GmuAddressRange windows[kMaxWindows];   // ITCM, cache(s), DTCM, the non-cached windows
  bool window_needs_memory[kMaxWindows];  // false for ITCM, DTCM and the non-cached user window: a request there needs nothing
  uint32_t window_count = 0;
  GmuAddressRange buffers[kMaxBuffers];   // host buffers that back GMU addresses
  uint32_t buffer_count = 0;
  [[nodiscard]] bool add_buffer(uint32_t address, uint32_t bytes);
};
// The TCMs and windows of the chip (section 8.4, Hfi.md 2); no buffers yet.
GmuLayout gmu_layout(const ChipInfo& chip);

// The five version words (section 7.4 step 12, Hfi.md 1 and 3): MAJOR 31:28, MINOR 27:16, STEP 15:0.
struct GmuVersions {
  enum Index : uint8_t { kCore, kCoreDevice, kPower, kPowerDevice, kHfi, kCount };
  uint32_t value[kCount] = {};
  uint8_t present = 0;   // bit n: value[n] came from a metadata block
  static constexpr uint32_t major(uint32_t v) { return v >> 28; }
  static constexpr uint32_t minor(uint32_t v) { return (v >> 16) & 0xfff; }
  static constexpr uint32_t step(uint32_t v) { return v & 0xffff; }
};

// One validated block of a GMU block image.
struct GmuBlock {
  enum class Target : uint8_t { Itcm, Dtcm, Buffer };
  uint32_t address = 0, bytes = 0, type = 0, value = 0;
  ConstByteView payload;
  Target target = Target::Itcm;
  uint32_t buffer = 0;   // Target::Buffer: index into GmuLayout::buffers
  uint32_t offset = 0;   // bytes from the start of the TCM or buffer
};

enum class GmuImageStatus : uint8_t {
  Ok,
  Empty,             // no bytes at all
  Truncated,         // a header or a payload runs past the end
  TooLarge,          // a raw (legacy or RGMU) image above 32 KiB
  NotWords,          // a raw image, or a TCM block, whose size is not a multiple of 4
  Unplaced,          // a loadable block outside the ITCM, the DTCM and every host buffer
  RequestOutside,    // a memory request outside every window of the chip
  TooManyRequests,   // more memory requests than this unit keeps
};

// A parsed and validated GMU image. Raw images (legacy, RGMU) are one ITCM block; block images keep their file and are walked again to load.
class AdrenoGmuImage {
 public:
  static constexpr uint32_t kMaxRawBytes = 0x8000;
  static constexpr uint32_t kMaxRequests = 8;
  // Block metadata types (section 8.4, Hfi.md 1).
  enum MetadataType : uint32_t { kData = 0, kPrealloc = 1, kCoreVersion = 2, kCoreDeviceVersion = 3, kPowerVersion = 4, kPowerDeviceVersion = 5,
                                 kHfiVersion = 6, kPreallocPersist = 7 };
  // Loadable block types that carry capability blobs on A8xx.
  enum CapabilityType : uint32_t { kCommonCaps = 2, kPlatformCaps = 3 };

  // A memory request (PREALLOC / PREALLOC_PERSIST) that no TCM, buffer or memory-free window covers: the host must back [address,
  // address + bytes) with memory mapped at exactly that address, then add it to the layout before loading.
  struct Request {
    uint32_t address = 0, bytes = 0;
  };

  // A raw ITCM image (A630 family, A612 RGMU): at most 32 KiB, whole dwords.
  [[nodiscard]] GmuImageStatus parse_raw(ConstByteView file);
  // A block image. Checks every header and payload, the metadata, and that every loadable block lands in the ITCM, the DTCM or a buffer of
  // `layout` (the caller adds the buffers it already has; requests() then lists what it must still provide and pass to revalidate()).
  [[nodiscard]] GmuImageStatus parse_blocks(ConstByteView file, const GmuLayout& layout);
  // Checks the placement again once the requested memory was added to `layout`.
  [[nodiscard]] GmuImageStatus revalidate(const GmuLayout& layout);

  bool raw() const { return raw_; }
  const GmuVersions& versions() const { return versions_; }
  ArrayView<const Request> requests() const { return ArrayView<const Request>(requests_, request_count_); }
  // The first COMMON_CAPS / PLATFORM_CAPS payloads (empty when there was none).
  ConstByteView common_capabilities() const { return common_caps_; }
  ConstByteView platform_capabilities() const { return platform_caps_; }
  uint32_t loadable_blocks() const { return loadable_; }

  // Calls `visit(const GmuBlock&)` for every loadable block, in file order. Only valid after a successful parse; returns false (and stops) as
  // soon as `visit` does.
  template <class Visit>
  [[nodiscard]] bool for_each_block(const GmuLayout& layout, Visit&& visit) const {
    if (status_ != GmuImageStatus::Ok) [[unlikely]] return false;
    if (raw_) {
      GmuBlock block;
      block.address = layout.itcm.address;
      block.bytes = static_cast<uint32_t>(file_.size());
      block.payload = file_;
      block.target = GmuBlock::Target::Itcm;
      return visit(static_cast<const GmuBlock&>(block));
    }
    ByteReader reader(file_);
    while (!reader.at_end()) {
      GmuBlock block;
      if (!read_block(reader, &block)) [[unlikely]] return false;
      if (block.bytes == 0) continue;
      if (!place(layout, &block)) [[unlikely]] return false;
      if (!visit(static_cast<const GmuBlock&>(block))) return false;
    }
    return true;
  }

 private:
  [[nodiscard]] static bool read_block(ByteReader& reader, GmuBlock* block);
  [[nodiscard]] static bool place(const GmuLayout& layout, GmuBlock* block);
  [[nodiscard]] GmuImageStatus fail(GmuImageStatus status) {
    status_ = status;
    return status;
  }

  ConstByteView file_;
  GmuImageStatus status_ = GmuImageStatus::Empty;
  bool raw_ = false;
  GmuVersions versions_;
  Request requests_[kMaxRequests];
  uint32_t request_count_ = 0;
  ConstByteView common_caps_, platform_caps_;
  uint32_t loadable_ = 0;
};

// Capability `n` of a blob (Hfi.md 1): bit n % 8 of byte n / 8; a missing blob or a bit past its end is "not present".
bool gmu_capability(ConstByteView blob, uint32_t n);
inline constexpr uint32_t kCapabilityVersionInfo = 0;   // COMMON_CAPS bit 0: the version words come from the metadata, not the DTCM

// The boot handshake of section 7.4 step 12: "mask 0xffffffff, value 0xbabeface" when the core version is at most 0x20010004, else "mask 0x1ff,
// value 0x100". A8xx always uses the second (KGSL gen8 does; every A8xx firmware is newer than 0x20010004, so Linux's rule gives the same).
struct GmuBootHandshake {
  uint32_t mask, value;
};
GmuBootHandshake gmu_boot_handshake(const ChipInfo& chip, uint32_t core_version);

}  // namespace hardware::adreno_gmu
