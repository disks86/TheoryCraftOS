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

// The video BIOS of a Radeon (docs/Hardware/AMD/RadeonKmsCore.md sections 7.2, 7.3 and 7.5): where the image is found, the checks it
// must pass and whether it is an ATOM BIOS or a COMBIOS, the "disabled ROM" register procedure of the five chip classes, the decision
// whether the card must be posted, and the BIOS scratch registers saved around suspend and reset.
//
// The platform sources (the ACPI ATRM method, the ACPI VFCT table, the PCI expansion ROM, the platform's ROM image, the frame-buffer
// aperture) are reached through IAmdRadeonBiosSources, which the family unit implements with what its bind context has (in the
// kernel: hardware::AmdVbios for ATRM, VFCT and the expansion ROM). This unit decides the order, runs the register procedure around the
// second expansion-ROM read, and checks the result. Images are untrusted: every read is bounds-checked.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonRegisterAccess.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/ByteBuffer.hpp"

namespace hardware::amd_radeon {

enum class BiosKind : uint8_t { Atom, Combios };

enum class BiosCheck : uint8_t {
  Ok,
  NoSignature,     // does not start with 0x55 0xaa
  Truncated,       // a pointer leads outside the image
  NotX86Code,      // the PCI data structure's code type is not 0 (x86)
  NoHeader,        // the BIOS header pointer at 0x48 is 0
};
const char* bios_check_name(BiosCheck check);

struct BiosImageInfo {
  BiosKind kind = BiosKind::Combios;
  uint16_t pci_data_offset = 0;   // the word at 0x18
  uint16_t header_offset = 0;     // the word at 0x48
};

// 7.2: the checks every image must pass, and its kind ("ATOM" or "MOTA" at header + 4 makes an ATOM BIOS).
[[nodiscard]] BiosCheck check_bios_image(ConstByteView image, BiosImageInfo* info);

// 7.2 step 2: the image of this device in the ACPI VFCT table (`table` is the whole table, its 36-byte ACPI header included). The records
// start at the table's VBIOSImageOffset (0x34); each is a 28-byte header (bus, device, function as 32-bit words, vendor, device, subsystem
// IDs, revision, image length; AtomBios.DataTables.md VFCT_IMAGE_HEADER) followed by the image. The view points into the table.
struct PciLocation {
  uint8_t bus = 0, device = 0, function = 0;
};
[[nodiscard]] bool find_in_vfct(ConstByteView table, PciLocation location, uint16_t device_id, ConstByteView* image);

// Where the images come from. Each call fills `out` with the whole image (or as much as the source has) and answers whether it found
// one; an implementation never needs to check the content (find_bios does). Calls may be made more than once.
class IAmdRadeonBiosSources {
 public:
  virtual bool atrm(ByteBuffer& out) = 0;             // the ACPI ATRM method of the display device (256 KiB in 4 KiB calls)
  virtual bool vfct(ByteBuffer& out) = 0;             // the VFCT record of this device (vendor, device, bus, device and function match)
  virtual bool expansion_rom(ByteBuffer& out) = 0;    // the PCI expansion ROM, switched on for the read and off again
  virtual bool platform_rom(ByteBuffer& out) = 0;     // a ROM image the platform provides
  // The first `out.size()` bytes of the frame-buffer aperture (BAR 0). False if the aperture is not mapped or too small.
  virtual bool read_aperture(ByteView out) = 0;

 protected:
  IAmdRadeonBiosSources() = default;
  ~IAmdRadeonBiosSources() = default;
};

enum class BiosSource : uint8_t { None, Atrm, Vfct, IgpAperture, ExpansionRom, DisabledRom, Platform };
const char* bios_source_name(BiosSource source);

struct BiosResult {
  BiosSource source = BiosSource::None;   // None: no source gave an image that starts with 0x55 0xaa
  BiosCheck check = BiosCheck::NoSignature;
  BiosImageInfo info;
  bool out_of_memory = false;
};

class AmdRadeonBios {
 public:
  static constexpr uint32_t kIgpReadBytes = 256 * 1024;   // 7.2 step 3
  static constexpr uint64_t kSpllTimeoutUs = 100'000;     // 7.2: the RV730 SPLL_CHG_STATUS waits, bounded like the DPM code's
  static constexpr uint64_t kSpllPollUs = 1;

  // 7.2: tries the sources in order and takes the first image that starts with 0x55 0xaa, then validates it. `out` holds the image
  // when the result's check is Ok. The disabled-ROM step changes registers through `access` and restores every one of them.
  [[nodiscard]] static BiosResult find(AmdRadeonRegisterAccess& access, IAmdRadeonBiosSources& sources, ByteBuffer& out);

  // The disabled-ROM procedure of 7.2 by itself: the registers of the chip's class are saved and changed, the expansion ROM is read,
  // and every register is put back (also when the read fails). For an IGP it is the aperture read of step 3. False if no image came.
  // `spll_timeouts` counts RV730 SPLL waits that ran out (the read goes on, as in the driver; see the status file).
  [[nodiscard]] static bool read_disabled_rom(AmdRadeonRegisterAccess& access, IAmdRadeonBiosSources& sources, ByteBuffer& out,
                                              uint32_t* spll_timeouts = nullptr);

  // 7.3: whether the card has been posted. `virtual_machine` and `apple_efi` are the platform facts of the exceptions.
  [[nodiscard]] static bool posted(AmdRadeonRegisterAccess& access, bool virtual_machine, bool apple_efi);

  // 5.1 / 7.5: the eight BIOS scratch registers (0x0010 to 0x002c before R600, 0x1724 to 0x1740 from R600).
  static constexpr uint32_t kScratchCount = 8;
  static uint32_t scratch_register(const AmdRadeonChip& chip, uint32_t index);
  static void save_scratch(AmdRadeonRegisterAccess& access, uint32_t (&saved)[kScratchCount]);
  static void restore_scratch(AmdRadeonRegisterAccess& access, const uint32_t (&saved)[kScratchCount]);

  // 7.3, 12.6: the CRTC_CONTROL register of DCE4 CRTC n, and the CRTC register offsets.
  static constexpr uint32_t kDce4CrtcControl = 0x6e70;
  static constexpr uint32_t kCrtcOffsets[6] = {0x0000, 0x0c00, 0x9800, 0xa400, 0xb000, 0xbc00};
};

}  // namespace hardware::amd_radeon
