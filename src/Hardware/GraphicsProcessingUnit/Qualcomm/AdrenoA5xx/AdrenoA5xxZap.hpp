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

// The A5xx zap shader (docs/Hardware/Qualcomm/AdrenoA5xx.md 8 "Zap shader (secure world)"): the signed image that takes the GPU out of secure
// mode, loaded through the secure monitor's peripheral authentication (PAS, peripheral 13).
//
//   parse_mdt()            the MDT image: ELF32 headers, the loadable segments (with the `.bNN` split files next to it), the hash segment, the load
//                          range; every offset and size checked (the image is untrusted)
//   AdrenoA5xxZapShader    the load of section 8 (node, PAS available, reserved region, image name, parse, fit, copy, authenticate) the first time,
//                          PAS set_remote_state(0 "resume", 13) on later inits (nothing on A506, whose CPZ retention keeps the zap state), and what
//                          is remembered across inits ("not present", "not supported", "not available")
//
// The transport to the secure monitor (SCM calls) is not this unit's: IAdrenoA5xxSecureWorld is implemented by the platform (integration request
// in the status file). The reserved region comes from the devicetree (`memory-region` of the `zap-shader` child) and is mapped write-combined by
// the caller, which passes its CPU view and physical address.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/FirmwareSource.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA5xx/AdrenoA5xxChip.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoCommandStream/AdrenoCsCp.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/FixedString.hpp"
#include "Utility/StringView.hpp"

namespace hardware::adreno_a5xx {

inline constexpr uint32_t kGpuPasId = 13;            // GPU_PAS_ID
inline constexpr uint32_t kRemoteStateResume = 0;

enum class PasStatus : uint8_t {
  Ok,
  NotSupported,   // the platform does not use this (no zap shader on this platform)
  Failed,         // any other error the secure world returned
};

// The secure world as the zap shader needs it.
class IAdrenoA5xxSecureWorld {
 public:
  // The secure monitor offers peripheral authentication (step 2). False: not up yet, so the init is deferred.
  virtual bool pas_available() = 0;
  // The PAS steps around the copy (step 4 to 6): the image's metadata (ELF header, program headers and hash segment) for authentication, the
  // memory the segments are loaded into, then authenticate and start; set_remote_state on later inits.
  virtual PasStatus init_image(uint32_t pas_id, ConstByteView metadata) = 0;
  virtual PasStatus mem_setup(uint32_t pas_id, uint64_t physical, uint64_t bytes) = 0;
  virtual PasStatus auth_and_reset(uint32_t pas_id) = 0;
  virtual PasStatus set_remote_state(uint32_t state, uint32_t pas_id) = 0;

 protected:
  IAdrenoA5xxSecureWorld() = default;
  ~IAdrenoA5xxSecureWorld() = default;
};

// --- MDT (ELF32) ---
inline constexpr uint32_t kMdtMaxSegments = 64;
inline constexpr uint32_t kElf32HeaderBytes = 52, kElf32PhdrBytes = 32;
inline constexpr uint32_t kPtLoad = 1;
inline constexpr uint32_t kMdtTypeMask = 7u << 24, kMdtTypeHash = 2u << 24, kMdtRelocatable = 1u << 27;   // p_flags (status file: gap)

struct MdtSegment {
  uint32_t index = 0;          // its program-header index (the NN of `.bNN`)
  uint64_t physical = 0;       // p_paddr
  uint32_t file_offset = 0, file_bytes = 0, memory_bytes = 0;
};
struct MdtLayout {
  MdtSegment segments[kMdtMaxSegments];   // the loadable ones, in header order
  uint32_t count = 0;
  uint32_t phnum = 0;
  uint32_t headers_bytes = 0;   // ELF header and program headers: e_phoff + phnum * 32
  bool has_hash = false;
  MdtSegment hash;              // the hash segment (for the metadata)
  uint64_t min_address = 0, max_address = 0;   // the load range [min, max)
  bool relocatable = false;
  uint64_t load_bytes() const { return max_address - min_address; }
};
enum class MdtError : uint8_t {
  None,
  Truncated,     // shorter than its headers say
  NotElf32,      // magic, class (32-bit), data (little-endian) or header sizes wrong
  BadSegment,    // file size above memory size, or an address range that wraps
  NoSegments,    // nothing to load
  TooMany,       // more than kMdtMaxSegments loadable segments
};
const char* mdt_error_name(MdtError error);
// Parses the headers of an MDT image (or a whole ELF image).
[[nodiscard]] MdtError parse_mdt(ConstByteView image, MdtLayout* out);

// --- The zap-shader node and the load ---
struct ZapNode {
  bool present = false;           // an enabled `zap-shader` child of the GPU node
  bool region_resolved = false;   // its `memory-region` was found and mapped
  uint64_t region_physical = 0;
  ByteView region;                // the reserved region as the CPU sees it (write-combined)
  StringView firmware_name;       // `firmware-name` (empty: none): loaded from exactly that path
};

enum class ZapError : uint8_t {
  None,
  NotPresent,        // no zap-shader node, or the platform does not support zap shaders (remembered)
  PasUnavailable,    // the secure monitor's PAS is not up: defer
  NoRegion,          // the memory-region could not be resolved (remembered: "not available")
  NoImageName,       // A505/A510 without firmware-name: "no such file"
  NoSuchFile,        // the image or one of its segments is missing (missing() names it)
  BadImage,          // the MDT failed parse_mdt() or a segment file is shorter than its header says
  TooLarge,          // the load size does not fit the reserved region, or a fixed address lies outside it
  OutOfMemory,
  PasFailed,         // init_image, mem_setup or auth_and_reset failed
  NotSupported,      // auth_and_reset said "not supported": this init fails, later ones treat the zap shader as not present
  ResumeFailed,      // set_remote_state failed
};
const char* zap_error_name(ZapError error);

class AdrenoA5xxZapShader {
 public:
  static constexpr uint32_t kNameCapacity = 200;

  // The zap-shader step of the hardware init (section 7 step 37 reads the result). On the first success the image stays in place; later calls
  // resume it.
  [[nodiscard]] adreno_cs::ZapResult prepare(const ZapNode& node, const ChipInfo& chip, driver::IFirmwareSource* firmware,
                                             IAdrenoA5xxSecureWorld* secure, allocators::IAllocator& allocator);
  ZapError error() const { return error_; }
  // The file that was missing at the last NoSuchFile (as looked up), or empty.
  StringView missing() const { return missing_.view(); }
  bool loaded() const { return loaded_; }

 private:
  [[nodiscard]] ZapError load(const ZapNode& node, const ChipInfo& chip, driver::IFirmwareSource& firmware, IAdrenoA5xxSecureWorld& secure,
                              allocators::IAllocator& allocator);
  [[nodiscard]] bool segment_data(driver::IFirmwareSource& firmware, StringView mdt_name, ConstByteView mdt, const MdtSegment& segment,
                                  ByteBuffer& scratch, ConstByteView* out, ZapError* error);
  void set_missing(StringView name);
  adreno_cs::ZapResult fail(ZapError error);

  ZapError error_ = ZapError::None;
  bool loaded_ = false;
  bool not_present_ = false;    // no node, or "not supported": later inits use RBBM_SECVID_TRUST_CNTL
  bool unavailable_ = false;    // the region could not be resolved: every later init fails too
  FixedString<kNameCapacity> missing_;
};

}  // namespace hardware::adreno_a5xx
