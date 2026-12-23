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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/GspRm/NvGspChip.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/GspRm/NvGspRegisters.hpp"

namespace hardware::nv_gsp {
namespace {

using F = NvGspFamily;

// GspRm.md 1.1; the chip IDs inside each range are those of TuringAndLater.md 1.1.
constexpr NvGspChip kChips[] = {
    {0x162, "tu102", F::Tu10x, 2, true, true},  {0x164, "tu104", F::Tu10x, 2, true, true},  {0x166, "tu106", F::Tu10x, 2, true, true},
    {0x167, "tu117", F::Tu11x, 2, true, true},  {0x168, "tu116", F::Tu11x, 2, true, true},  {0x170, "ga100", F::Ga100, 2, false, true},
    {0x172, "ga102", F::Ga10x, 3, true, true},  {0x173, "ga103", F::Ga10x, 3, true, true},  {0x174, "ga104", F::Ga10x, 3, true, true},
    {0x176, "ga106", F::Ga10x, 3, true, true},  {0x177, "ga107", F::Ga10x, 3, true, true},  {0x180, "gh100", F::Gh100, 3, false, false},
    {0x192, "ad102", F::Ad10x, 3, true, true},  {0x193, "ad103", F::Ad10x, 3, true, true},  {0x194, "ad104", F::Ad10x, 3, true, true},
    {0x196, "ad106", F::Ad10x, 3, true, true},  {0x197, "ad107", F::Ad10x, 3, true, true},  {0x1a0, "gb100", F::Gb10x, 3, false, false},
    {0x1a2, "gb102", F::Gb10x, 3, false, false}, {0x1b2, "gb202", F::Gb20x, 3, true, false}, {0x1b3, "gb203", F::Gb20x, 3, true, false},
    {0x1b5, "gb205", F::Gb20x, 3, true, false}, {0x1b6, "gb206", F::Gb20x, 3, true, false}, {0x1b7, "gb207", F::Gb20x, 3, true, false},
};

constexpr const char* kSignatureSections[] = {".fwsignature_tu10x", ".fwsignature_tu11x", ".fwsignature_ga100", ".fwsignature_ga10x",
                                              ".fwsignature_ad10x", ".fwsignature_gh100", ".fwsignature_gb10x", ".fwsignature_gb20x"};
static_assert(sizeof(kSignatureSections) / sizeof(kSignatureSections[0]) == static_cast<uint32_t>(F::Gb20x) + 1);

// Appends `text` to a name; false when it does not fit.
bool append(NvGspFirmwareName* name, StringView text) {
  if (text.size() > sizeof(name->text) - name->length) [[unlikely]] return false;
  for (const char c : text.chars()) name->text[name->length++] = c;
  return true;
}

}  // namespace

NvGspBootPath NvGspChip::boot_path() const {
  switch (family) {
    case F::Tu10x:
    case F::Tu11x: return NvGspBootPath::FwsecBootloader;
    case F::Ga100: return NvGspBootPath::BooterOnly;
    case F::Ga10x:
    case F::Ad10x: return NvGspBootPath::FwsecBrom;
    case F::Gh100:
    case F::Gb10x:
    case F::Gb20x: return NvGspBootPath::Fsp;
  }
  return NvGspBootPath::Fsp;
}

bool NvGspChip::riscv_ga102() const { return family != F::Tu10x && family != F::Tu11x && family != F::Ga100; }

bool NvGspChip::pre_scrub_limited() const {
  return family == F::Tu10x || family == F::Tu11x || family == F::Ga10x || family == F::Ad10x;
}

const char* NvGspChip::signature_section() const { return kSignatureSections[static_cast<uint32_t>(family)]; }

const char* NvGspChip::cc_signature_section() const {
  // 8.4.1: the ga10x image carries .fwsignature_cc_gh100 and (570.144) .fwsignature_cc_gb10x; GB20x has none (19, "Settled").
  if (family == F::Gh100) return ".fwsignature_cc_gh100";
  if (family == F::Gb10x) return ".fwsignature_cc_gb10x";
  return nullptr;
}

uint32_t NvGspChip::display_fuse_register() const {
  return turing() ? reg::kFuseStatusOptDisplayTu102 : reg::kFuseStatusOptDisplayGa100;
}

const NvGspChip* nv_gsp_chip_by_id(uint16_t chip_id) {
  for (const NvGspChip& chip : kChips) {
    if (chip.chip_id == chip_id) return &chip;
  }
  return nullptr;
}

const NvGspChip* nv_gsp_find_chip(uint32_t boot42) {
  if (boot42 == 0xffffffffu) [[unlikely]] return nullptr;   // the device does not answer
  return nv_gsp_chip_by_id(static_cast<uint16_t>(reg::kBoot42ChipId.take(boot42)));
}

ArrayView<const NvGspChip> nv_gsp_chips() { return ArrayView<const NvGspChip>(kChips); }

StringView nv_gsp_version_text(NvGspVersion version) { return version == NvGspVersion::R535 ? StringView("535.113.01") : StringView("570.144"); }

uint16_t nv_gsp_rpc_number(NvGspVersion version, Rpc rpc) {
  const uint32_t index = static_cast<uint32_t>(rpc);
  if (index >= static_cast<uint32_t>(Rpc::Count)) [[unlikely]] return kNoNumber;
  return version == NvGspVersion::R535 ? kRpcNumbers535[index] : kRpcNumbers570[index];
}

uint16_t nv_gsp_event_number(NvGspVersion version, Event event) {
  const uint32_t index = static_cast<uint32_t>(event);
  if (index >= static_cast<uint32_t>(Event::Count)) [[unlikely]] return kNoNumber;
  return version == NvGspVersion::R535 ? kEventNumbers535[index] : kEventNumbers570[index];
}

Optional<Event> nv_gsp_event_from_number(NvGspVersion version, uint32_t number) {
  if (number == kNoNumber) return {};   // the "absent in this version" marker is not a number
  const ArrayView<const uint16_t> table = version == NvGspVersion::R535 ? ArrayView<const uint16_t>(kEventNumbers535) : ArrayView<const uint16_t>(kEventNumbers570);
  // FIRST_EVENT and NUM_EVENTS are bounds, not events.
  for (uint32_t i = 0; i < table.size(); ++i) {
    const Event event = static_cast<Event>(i);
    if (table[i] == number && event != Event::FirstEvent && event != Event::NumEvents) return event;
  }
  return {};
}

Optional<Rpc> nv_gsp_rpc_from_number(NvGspVersion version, uint32_t number) {
  if (number == kNoNumber) return {};   // the "absent in this version" marker is not a number
  const ArrayView<const uint16_t> table = version == NvGspVersion::R535 ? ArrayView<const uint16_t>(kRpcNumbers535) : ArrayView<const uint16_t>(kRpcNumbers570);
  // NUM_FUNCTIONS is the bound of the table, not a function.
  for (uint32_t i = 0; i < table.size(); ++i) {
    if (table[i] == number && static_cast<Rpc>(i) != Rpc::NumFunctions) return static_cast<Rpc>(i);
  }
  return {};
}

uint32_t nv_gsp_versions_for(const NvGspChip& chip, NvGspVersion out[2]) {
  out[0] = NvGspVersion::R570;
  if (!chip.supports_r535) return 1;
  out[1] = NvGspVersion::R535;
  return 2;
}

bool nv_gsp_firmware_name(const NvGspChip& chip, NvGspVersion version, NvGspImage image, NvGspFirmwareName* out) {
  *out = NvGspFirmwareName{};
  if (version == NvGspVersion::R535 && !chip.supports_r535) [[unlikely]] return false;
  const StringView version_text = nv_gsp_version_text(version);
  StringView stem;
  bool versioned = true;
  StringView folder = "/gsp/";
  switch (image) {
    case NvGspImage::Gsp: stem = "gsp-"; break;
    case NvGspImage::Bootloader: stem = "bootloader-"; break;
    case NvGspImage::BooterLoad:
      if (!chip.booter()) return false;
      stem = "booter_load-";
      break;
    case NvGspImage::BooterUnload:
      if (!chip.booter()) return false;
      stem = "booter_unload-";
      break;
    case NvGspImage::Fmc:
      if (chip.booter()) return false;
      stem = "fmc-";
      break;
    case NvGspImage::GenericBootloaderAcr:   // TU10x, TU11x only
      if (!chip.turing()) return false;
      folder = "/acr/";
      stem = "bl.bin";
      versioned = false;
      break;
    case NvGspImage::GenericBootloader570:   // TU10x, TU11x, GA100; 570.144 only
      if (!(chip.turing() || chip.family == F::Ga100) || version != NvGspVersion::R570) return false;
      stem = "gen_bootloader-";
      break;
    case NvGspImage::Scrubber:               // AD10x; 570.144 only (8.5.4)
      if (chip.family != F::Ad10x || version != NvGspVersion::R570) return false;
      stem = "scrubber-";
      break;
  }
  bool ok = append(out, "nvidia/") && append(out, StringView(chip.name)) && append(out, folder) && append(out, stem);
  if (versioned) ok = ok && append(out, version_text) && append(out, ".bin");
  if (!ok) [[unlikely]] {
    *out = NvGspFirmwareName{};
    return false;
  }
  return true;
}

}  // namespace hardware::nv_gsp
