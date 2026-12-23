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

// Copying the VBIOS out of the board (docs/Hardware/Nvidia/VideoBios.md sections 4, 5 and 6 "Shadowing: choosing a source", "PROM
// window", "PRAMIN copy", "ACPI"): the sources, the score of the image chain each one gives, and the choice of the best.
//
// The unit owns no memory: the caller lends a working buffer and a result buffer (each at least as large as the biggest image chain it
// accepts; 1 MiB covers every source), the sources write into the working buffer and the best copy is kept in the result buffer. The
// PROM and PRAMIN sources read BAR0; ACPI `_ROM`, the PCI ROM BAR and the platform copy come from the platform layer through the
// interfaces below (the PCI layer, not the unit, enables and maps the ROM BAR).
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware {
namespace nv_vbios {

// The sources in the order they are tried (section 6). The order is also the tie-break: an earlier source wins a tie.
enum class NvVbiosShadowKind : uint8_t { OpenFirmware, Pramin, Prom, AcpiFast, AcpiSlow, PciRom, Platform, Count };
const char* shadow_kind_name(NvVbiosShadowKind kind);

struct NvVbiosShadowPolicy {
  uint8_t threshold;        // tried only while the best score so far is below it (0 = always tried)
  bool read_write;          // a bad PC-AT checksum still scores 2 instead of 1
  bool require_checksum;    // a bad PC-AT checksum rejects the source
  bool ignore_checksum;     // the PC-AT checksum is not looked at (scores as if right)
};
NvVbiosShadowPolicy shadow_policy(NvVbiosShadowKind kind);

// A place the image can be read from.
class INvVbiosRomSource {
 public:
  virtual NvVbiosShadowKind kind() const = 0;
  // Makes the source readable (clears the ROM shadow bit, moves the PRAMIN window ...). False: the source does not exist on this board.
  [[nodiscard]] virtual bool begin() = 0;
  // The bytes the source can give (0 = unknown, bounded by the scan limit).
  virtual uint32_t size() const = 0;
  // Fills `out` with the image bytes from `offset`. False when any of them cannot be read.
  [[nodiscard]] virtual bool read(uint32_t offset, ByteView out) = 0;
  // Undoes begin(). Called once after every successful begin().
  virtual void end() = 0;
 protected:
  INvVbiosRomSource() = default;
  INvVbiosRomSource(const INvVbiosRomSource&) = default;
  INvVbiosRomSource& operator=(const INvVbiosRomSource&) = default;
  ~INvVbiosRomSource() = default;
};

inline constexpr uint32_t kShadowScanLimit = 0x100000;   // the PROM and PRAMIN windows are 1 MiB; nova stops the chain there
inline constexpr uint32_t kShadowHeaderBytes = 0x1000;   // read first, to parse an image's header

// --- PROM window (section 6) -------------------------------------------------------------------------------------------------------------

inline constexpr uint32_t kPromWindow = 0x300000;
inline constexpr uint32_t kIfrSignature = 0x4947564e, kRfrdSignature = 0x44524652;
// Base of the PCI configuration mirror in BAR0: 0x001800 (NV04/NV05), 0x088000 (NV10 and later), 0x092000 (GH100). +0x50 bit 0 = ROM
// shadow enable.
uint32_t pci_config_mirror(uint16_t chipset);

class NvVbiosPromSource final : public INvVbiosRomSource {
 public:
  NvVbiosPromSource(driver::IRegisterSpace& bar0, uint16_t chipset) : bar0_(bar0), chipset_(chipset) {}
  NvVbiosShadowKind kind() const override { return NvVbiosShadowKind::Prom; }
  // Refused on NV4x IGPs (NV40 family, chipset 0x4c and later). Clears the shadow bit, then finds the ROM behind an IFR header (Turing+:
  // "NVGI" at 0x300000, versions 1 - 3); false when the IFR leads nowhere valid.
  [[nodiscard]] bool begin() override;
  uint32_t size() const override { return kShadowScanLimit - rom_offset_; }
  [[nodiscard]] bool read(uint32_t offset, ByteView out) override;
  void end() override;

  uint32_t rom_offset() const { return rom_offset_; }   // where the ROM starts inside the flash (0 without an IFR)
  uint8_t ifr_version() const { return ifr_version_; }  // 0 = no IFR header

 private:
  [[nodiscard]] bool locate_rom();
  uint32_t word(uint32_t flash_offset) { return bar0_.read32(kPromWindow + flash_offset); }

  driver::IRegisterSpace& bar0_;
  uint16_t chipset_;
  uint32_t rom_offset_ = 0;
  uint8_t ifr_version_ = 0;
  bool shadow_cleared_ = false;
};

// --- PRAMIN copy (section 6, NV50 and later) ---------------------------------------------------------------------------------------------

inline constexpr uint32_t kPraminWindow = 0x700000, kPraminBase = 0x001700, kVgaWindowNv50 = 0x619f04, kVgaWindowGv100 = 0x625f04;

class NvVbiosPraminSource final : public INvVbiosRomSource {
 public:
  NvVbiosPraminSource(driver::IRegisterSpace& bar0, uint16_t chipset) : bar0_(bar0), chipset_(chipset) {}
  NvVbiosShadowKind kind() const override { return NvVbiosShadowKind::Pramin; }
  // Refused before NV50, with the display fused off, or when the VGA window is disabled or not in VRAM. Saves 0x001700 and points the
  // PRAMIN window at the copy (the window address, or nouveau's fall-back `(0x001700 << 16) + 0xf0000` when it is 0).
  [[nodiscard]] bool begin() override;
  uint32_t size() const override { return kShadowScanLimit; }
  [[nodiscard]] bool read(uint32_t offset, ByteView out) override;
  void end() override;   // restores 0x001700

  uint64_t vram_address() const { return address_; }
  bool used_fallback() const { return fallback_; }

 private:
  driver::IRegisterSpace& bar0_;
  uint16_t chipset_;
  uint64_t address_ = 0;
  uint32_t saved_base_ = 0;
  bool fallback_ = false, active_ = false;
};

// --- ACPI _ROM (section 6) ---------------------------------------------------------------------------------------------------------------

// The `_ROM` method of the GPU's ACPI node, evaluated by the platform's ACPI layer.
class INvVbiosAcpiRom {
 public:
  // Whether the GPU's node has a `_ROM` method.
  virtual bool available() = 0;
  // `_ROM(offset, out.size())`: the bytes returned (the method may return fewer, or refuse a large request with 0).
  virtual uint32_t call(uint32_t offset, ByteView out) = 0;
 protected:
  INvVbiosAcpiRom() = default;
  INvVbiosAcpiRom(const INvVbiosAcpiRom&) = default;
  INvVbiosAcpiRom& operator=(const INvVbiosAcpiRom&) = default;
  ~INvVbiosAcpiRom() = default;
};
inline constexpr uint32_t kAcpiRomChunk = 4096;

class NvVbiosAcpiSource final : public INvVbiosRomSource {
 public:
  // `fast`: one call for each whole read (requires a correct checksum); otherwise 4 KiB calls.
  NvVbiosAcpiSource(INvVbiosAcpiRom& acpi, bool fast) : acpi_(acpi), fast_(fast) {}
  NvVbiosShadowKind kind() const override { return fast_ ? NvVbiosShadowKind::AcpiFast : NvVbiosShadowKind::AcpiSlow; }
  [[nodiscard]] bool begin() override { return acpi_.available(); }
  uint32_t size() const override { return kShadowScanLimit; }
  [[nodiscard]] bool read(uint32_t offset, ByteView out) override;
  void end() override {}

 private:
  INvVbiosAcpiRom& acpi_;
  bool fast_;
};

// --- Copies the platform gives (PCI ROM BAR, platform ROM copy, OpenFirmware property, a user's file) ---------------------------------

// A source over bytes another layer already has: the mapped PCI ROM BAR (the PCI layer enables and maps it), the platform's copy of the
// option ROM, the OpenFirmware `NVDA,BMP` property, or a file named by the user. An empty view means "this board has none".
class NvVbiosViewSource final : public INvVbiosRomSource {
 public:
  NvVbiosViewSource(NvVbiosShadowKind kind, ConstByteView bytes) : kind_(kind), bytes_(bytes) {}
  NvVbiosShadowKind kind() const override { return kind_; }
  [[nodiscard]] bool begin() override { return !bytes_.empty(); }
  uint32_t size() const override;
  [[nodiscard]] bool read(uint32_t offset, ByteView out) override;
  void end() override {}

 private:
  NvVbiosShadowKind kind_;
  ConstByteView bytes_;
};

// --- Scoring and choosing (section 6) ----------------------------------------------------------------------------------------------------

struct NvVbiosShadowScore {
  uint32_t score = 0;      // 0 = no usable image
  uint32_t bytes = 0;      // length of the image chain read into the buffer
  uint32_t images = 0;     // images that scored
  bool bad_checksum = false;   // a PC-AT image failed its checksum
};
// Reads the chain of `source` into `buffer` (from offset 0) and scores it with the source's policy: per image +1, then for a PC-AT
// image +3 when its byte sum is 0, else +1 (+2 read-write) unless the source requires the checksum (score 0); other types +3. Stops at
// the last image, at the first position that is not an image, at the scan limit, or when the buffer is full. Calls begin()/end().
NvVbiosShadowScore score_source(INvVbiosRomSource& source, ByteView buffer);

struct NvVbiosShadowResult {
  bool found = false;
  NvVbiosShadowKind kind = NvVbiosShadowKind::Count;
  NvVbiosShadowScore score;
  uint32_t scores[static_cast<uint32_t>(NvVbiosShadowKind::Count)] = {};   // every source's score (0 also for one not tried)
  bool tried[static_cast<uint32_t>(NvVbiosShadowKind::Count)] = {};
  ConstByteView image() const { return image_; }
  ConstByteView image_;
};
// Tries `sources` in the document's order (whatever order the array has; a kind given twice uses the first), skipping a source with a
// non-zero threshold once the best score has reached it, and keeps the best copy in `result_buffer`; ties go to the earlier source. With
// `only` set (a user override naming a source) just that source is read. `work` and `result_buffer` must not overlap.
NvVbiosShadowResult choose_shadow(ArrayView<INvVbiosRomSource* const> sources, ByteView work, ByteView result_buffer,
                                  NvVbiosShadowKind only = NvVbiosShadowKind::Count);

}  // namespace nv_vbios
}  // namespace hardware
