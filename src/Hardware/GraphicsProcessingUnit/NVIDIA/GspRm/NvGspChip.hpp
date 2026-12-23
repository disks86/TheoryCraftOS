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

// Which chips run GSP-RM, how each boots, and which firmware version the driver speaks (docs/Hardware/Nvidia/GspRm.md sections 1.1, 1.2, 8.1
// and 17.3). The chip is identified from NV_PMC_BOOT_42, not from the PCI device ID. The firmware version is bound once, when the images are
// loaded: the RPC and event numbers, several structures and several control numbers differ between 535.113.01 and 570.144, so everything
// that depends on the version takes a NvGspVersion.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/NVIDIA/GspRm/NvGspRpcNumbers.hpp"
#include "Utility/Optional.hpp"
#include "Utility/StringView.hpp"

namespace hardware::nv_gsp {

// The firmware family: one row of the table in 1.1 (chips that share a boot path, an RM signature section and a libos version).
enum class NvGspFamily : uint8_t { Tu10x, Tu11x, Ga100, Ga10x, Ad10x, Gh100, Gb10x, Gb20x };

// How GSP is started (3, "The boot chain").
enum class NvGspBootPath : uint8_t {
  FwsecBootloader,   // Turing: FWSEC-FRTS through the generic falcon bootloader, then the booter on SEC2
  BooterOnly,        // GA100: no FRTS (empty region), booter on SEC2
  FwsecBrom,         // GA10x, AD10x: FWSEC-FRTS through the boot ROM, then the booter on SEC2
  Fsp,               // GH100, GB10x, GB20x: FSP chain of trust and the FMC
};

enum class NvGspVersion : uint8_t { R535, R570 };

struct NvGspChip {
  uint16_t chip_id;        // NV_PMC_BOOT_42 bits 29:20
  const char* name;        // lower-case chip name: the linux-firmware directory nvidia/<name>/gsp/
  NvGspFamily family;
  uint8_t libos;           // libos version 2 or 3 (the heap carve-out of 8.5.1 depends on it)
  bool has_display;        // the family has a display engine (it may still be fused off: 4.3)
  bool supports_r535;      // 535.113.01 exists for it (Hopper and Blackwell: 570.144 only)

  NvGspBootPath boot_path() const;
  bool booter() const { return boot_path() != NvGspBootPath::Fsp; }   // Turing to Ada
  bool riscv_ga102() const;   // GA102 and later register layout of the RISC-V block (5.1)
  bool turing() const { return family == NvGspFamily::Tu10x || family == NvGspFamily::Tu11x; }
  bool has_frts() const { return family != NvGspFamily::Ga100; }      // FRTS region size 0 on GA100 (16)
  bool pre_scrub_limited() const;   // TU10x, TU11x, GA10x, AD10x: only the top 256 MiB is scrubbed before the driver loads (8.5.4)
  const char* signature_section() const;     // ".fwsignature_tu10x", ... (1.1)
  const char* cc_signature_section() const;  // the confidential-computing variant, or nullptr (8.4.1)
  uint32_t display_fuse_register() const;    // NV_FUSE_STATUS_OPT_DISPLAY of this generation (4.3)
};

// The chip of a NV_PMC_BOOT_42 value, or nullptr (not a GSP-RM chip, or a device answering all-ones).
[[nodiscard]] const NvGspChip* nv_gsp_find_chip(uint32_t boot42);
// The chip with this chip ID, or nullptr.
[[nodiscard]] const NvGspChip* nv_gsp_chip_by_id(uint16_t chip_id);
// The table, for tests and the boot log.
[[nodiscard]] ArrayView<const NvGspChip> nv_gsp_chips();

// --- version binding (17.3)

// The text of the RM image's .fwversion section, without its terminator ("535.113.01", "570.144").
[[nodiscard]] StringView nv_gsp_version_text(NvGspVersion version);
// The function number of an RPC in a version; kNoNumber when that version has no such RPC.
[[nodiscard]] uint16_t nv_gsp_rpc_number(NvGspVersion version, Rpc rpc);
// The event number in a version; kNoNumber when absent.
[[nodiscard]] uint16_t nv_gsp_event_number(NvGspVersion version, Event event);
// The event an incoming number means in a version (events are 0x1000 and up). Empty for an unknown number.
[[nodiscard]] Optional<Event> nv_gsp_event_from_number(NvGspVersion version, uint32_t number);
// The RPC an incoming reply number means in a version. Empty for an unknown number.
[[nodiscard]] Optional<Rpc> nv_gsp_rpc_from_number(NvGspVersion version, uint32_t number);

// The versions to try for a chip, preferred first (1.1: 570.144, then 535.113.01 where the chip has it). Returns the count (1 or 2).
uint32_t nv_gsp_versions_for(const NvGspChip& chip, NvGspVersion out[2]);

// --- firmware file names (8.1)

enum class NvGspImage : uint8_t { Gsp, Bootloader, BooterLoad, BooterUnload, Fmc, GenericBootloaderAcr, GenericBootloader570, Scrubber };

// A file name built in place ("nvidia/ga104/gsp/booter_load-570.144.bin").
struct NvGspFirmwareName {
  char text[64];
  uint32_t length = 0;
  StringView view() const { return StringView(text, length); }
};

// The linux-firmware name of an image for a chip and version. False when the chip does not use that image (booter on FSP chips, FMC on booter
// chips, the generic bootloader outside TU10x/TU11x/GA100, the scrubber outside AD10x, any image of 535.113.01 that linux-firmware does not
// ship: the scrubber and gen_bootloader exist for 570.144 only).
[[nodiscard]] bool nv_gsp_firmware_name(const NvGspChip& chip, NvGspVersion version, NvGspImage image, NvGspFirmwareName* out);

}  // namespace hardware::nv_gsp
