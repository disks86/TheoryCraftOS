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

// The video BIOS of an NV30/NV40 board and the POST (docs/Hardware/Nvidia/NV30NV40.md section 7 step 6, "Memory probing on NV30-family
// POST", section 15 "Writing a PLL"; the VideoBios unit reads the image and interprets the scripts, docs/Hardware/Nvidia/VideoBios.md).
//
// Nv30Vbios::load shadows the image from the sources these boards have, in the VideoBios order (the PRAMIN copy, the PROM window at BAR0
// + 0x300000, ACPI _ROM, the PCI ROM BAR and the platform's copy, the last three when the owner supplies them), keeps the best copy in a
// buffer of its own size and reads the directory: BIT (or the BMP of an old image), the version and chip byte, the init table, the small
// tokens, the perf pointers, the DCB with its CCB, GPIO and connector tables, BIT 'M' (the Curie memory reset script) and the PLL context.
//
// nv30_post runs the boot scripts when the pre-POST check (section 7 step 5, nv30_pre_post_check) found the board not POSTed, or when the
// caller forces it (a resume from suspend: VideoBios resume rule). The parts of a script that need the family go through Nv30ScriptHost:
//   - PLLs the VideoBios unit leaves to the family (its program_pll answers Unsupported for NV04-NV4x two-stage PLLs): the VBIOS limits
//     (or the VideoBios fall-back limits), the NV04 search, then Nv30PllWriter's register procedure (section 15);
//   - COMPUTE_MEM: the VideoBios unit's NV20 (NV30, NV31, NV35, NV36) and NV10 (NV34) sizing routines through the framebuffer the caller
//     lends (BAR1); on Curie the opcode does nothing (section 7 step 6);
//   - I2C: the GPU's own bit-banged buses of the CCB.
//
// Not synchronized: the device calls both under its lock while it brings the GPU up; afterwards the image is only read.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoNv04Vga.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV30NV40/Nv30Boot.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV30NV40/Nv30Pll.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosBoot.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosDcb.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosDcbTables.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosDirectory.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosGpio.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosPerf.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosPll.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosRom.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosScript.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosShadow.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosTokens.hpp"
#include "Utility/ByteBuffer.hpp"
#include "Utility/Optional.hpp"

namespace hardware::nv_nv30 {

// Copies of the image that other layers have (all optional).
struct Nv30VbiosSources {
  ConstByteView pci_rom;                         // the PCI ROM BAR, enabled and mapped by the PCI layer
  ConstByteView platform;                        // the platform's copy of the option ROM
  nv_vbios::INvVbiosAcpiRom* acpi = nullptr;     // the _ROM method of the GPU's ACPI node
  nv_vbios::NvVbiosShadowKind only = nv_vbios::NvVbiosShadowKind::Count;   // a user override naming one source (Count: all)
};

enum class Nv30VbiosStatus : uint8_t {
  Ok,
  OutOfMemory,    // the shadow buffers could not be allocated
  NoImage,        // no source gave an image that scored
  BadImage,       // the chosen copy is not a valid image chain
  NoDirectory,    // neither a BIT nor a usable BMP
  DeviceLost,     // BAR0 reads all-ones
};
const char* nv30_vbios_status_name(Nv30VbiosStatus status);

class Nv30Vbios {
 public:
  explicit Nv30Vbios(allocators::IAllocator& allocator) : allocator_(allocator) {}
  Nv30Vbios(const Nv30Vbios&) = delete;
  Nv30Vbios& operator=(const Nv30Vbios&) = delete;

  // Replaces whatever an earlier load read. `pci` gives the DCB quirks their board identity.
  [[nodiscard]] Nv30VbiosStatus load(driver::IRegisterSpace& bar0, const Nv30Chip& chip, const Nv30Identity& identity,
                                     const Nv30VbiosSources& sources, const nv_vbios::NvVbiosPciIds& pci);
  // Drops the image and frees its memory.
  void clear();

  bool loaded() const { return loaded_; }
  nv_vbios::NvVbiosShadowKind source() const { return source_; }
  ConstByteView image() const { return image_.has_value() ? image_.value().view() : ConstByteView(); }
  const nv_vbios::NvVbiosRom& rom() const { return rom_; }
  const nv_vbios::NvVbiosBit* bit() const { return has_bit_ ? &bit_ : nullptr; }
  const nv_vbios::NvVbiosBmp* bmp() const { return has_bmp_ ? &bmp_ : nullptr; }
  const nv_vbios::NvVbiosVersion& version() const { return version_; }
  const nv_vbios::NvVbiosInitTable* init() const { return has_init_ ? &init_ : nullptr; }
  const nv_vbios::NvVbiosTokenInfo& tokens() const { return tokens_; }
  const nv_vbios::NvVbiosPerfPointers& perf() const { return perf_; }
  const nv_vbios::NvVbiosDcb* dcb() const { return has_dcb_ ? &dcb_ : nullptr; }
  const nv_vbios::NvVbiosCcbTable* ccb() const { return has_ccb_ ? &ccb_ : nullptr; }
  const nv_vbios::NvVbiosGpioTable* gpio_table() const { return has_gpio_ ? &gpio_ : nullptr; }
  const nv_vbios::NvVbiosConnectorTable* connectors() const { return has_connectors_ ? &connectors_ : nullptr; }
  const nv_vbios::NvVbiosMemoryToken* memory() const { return has_memory_ ? &memory_ : nullptr; }
  const nv_vbios::NvVbiosPllContext& pll_context() const { return pll_; }
  // BIT 'C' (0 = none; the BMP's +142 is then used by the PLL lookups).
  uint32_t pll_limits_pointer() const { return tokens_.pll_limits_table.present ? tokens_.pll_limits_table.value : 0; }
  // The VBIOS chip byte (BIT 'i' +2 or BMP +12) that the PLL write procedure is chosen by; the chipset when no image was read.
  uint8_t bios_chip() const { return pll_.chip != 0 ? pll_.chip : static_cast<uint8_t>(pll_.chipset); }
  // The Curie memory reset script (section 9 step 6: the first 16-bit pointer of BIT 'M', version 1); 0 when the image has none.
  uint16_t memory_reset_script() const { return has_memory_ && memory_.version == 1 ? memory_.reset_script : 0; }
  // The limits of a PLL (by limits-table type or by register): the VBIOS table, else the VideoBios fall-back limits when the image has
  // no table. False when neither knows it, or the table is there and broken.
  [[nodiscard]] bool pll_limits(bool by_type, uint32_t key, nv_vbios::NvVbiosPllLimits* out) const;

 private:
  void parse_tables(uint16_t chipset, uint32_t crystal_khz, const nv_vbios::NvVbiosPciIds& pci);

  allocators::IAllocator& allocator_;
  Optional<ByteBuffer> image_;
  bool loaded_ = false;
  nv_vbios::NvVbiosShadowKind source_ = nv_vbios::NvVbiosShadowKind::Count;
  nv_vbios::NvVbiosRom rom_;
  nv_vbios::NvVbiosBit bit_;
  nv_vbios::NvVbiosBmp bmp_;
  nv_vbios::NvVbiosVersion version_;
  nv_vbios::NvVbiosInitTable init_;
  nv_vbios::NvVbiosTokenInfo tokens_;
  nv_vbios::NvVbiosPerfPointers perf_;
  nv_vbios::NvVbiosDcb dcb_;
  nv_vbios::NvVbiosCcbTable ccb_;
  nv_vbios::NvVbiosGpioTable gpio_;
  nv_vbios::NvVbiosConnectorTable connectors_;
  nv_vbios::NvVbiosMemoryToken memory_;
  nv_vbios::NvVbiosPllContext pll_;
  bool has_bit_ = false, has_bmp_ = false, has_init_ = false, has_dcb_ = false, has_ccb_ = false, has_gpio_ = false,
       has_connectors_ = false, has_memory_ = false;
};

// The family's half of the script services.
class Nv30ScriptHost final : public nv_vbios::INvVbiosScriptHost {
 public:
  // `framebuffer` (BAR1) may be null: COMPUTE_MEM then stops the script with Unsupported.
  Nv30ScriptHost(const Nv30Vbios& vbios, driver::IRegisterSpace& bar0, driver::ITimeSource& time, const nv_evo::NvEvoNv04Config& display,
                 nv_vbios::INvVbiosFramebuffer* framebuffer);

  nv_vbios::NvVbiosHostStatus i2c_transfer(uint8_t bus, uint8_t address, ConstByteView out, ByteView in) override;
  nv_vbios::INvVbiosFramebuffer* framebuffer() override { return framebuffer_; }
  // The limits, the NV04 search (one stage on the single-register chips), then Nv30PllWriter. A Curie control register (0x4000, 0x4008,
  // 0x4020, 0x4058) names the PLL whose coefficient register follows it. Failed when no limits, no coefficients or no write procedure fit.
  nv_vbios::NvVbiosHostStatus program_pll(bool by_type, uint32_t key, uint32_t khz) override;

  uint32_t plls_programmed() const { return plls_; }

 private:
  const Nv30Vbios& vbios_;
  driver::IRegisterSpace& bar0_;
  nv_evo::NvEvoNv04Config display_;
  nv_vbios::INvVbiosFramebuffer* framebuffer_;
  nv_vbios::NvVbiosCcbTable empty_ccb_;
  nv_vbios::NvVbiosBitBangScriptHost i2c_;
  uint32_t plls_ = 0;
};

// The coefficient register a PLL key names (see program_pll).
uint32_t nv30_pll_coefficient_register(uint32_t reg);

enum class Nv30PostStatus : uint8_t {
  Ok,               // POSTed already, or the scripts ran
  NoVbios,          // the board needs a POST and no image was read
  NoInitTable,      // the board needs a POST and the image has no boot scripts
  ScriptFailed,     // a boot script stopped (report.boot says where and why)
};
const char* nv30_post_status_name(Nv30PostStatus status);

struct Nv30PostReport {
  bool ran_scripts = false;
  nv_vbios::NvVbiosScriptResult boot;
  uint32_t plls = 0;                // PLLs programmed through the family's write procedure
};

// Section 7 step 6. `posted` is the pre-POST check's answer; `force_post` runs the scripts anyway (resume from suspend).
[[nodiscard]] Nv30PostStatus nv30_post(const Nv30Chip& chip, driver::IRegisterSpace& bar0, driver::ITimeSource& time, const Nv30Vbios& vbios,
                                       const nv_evo::NvEvoNv04Config& display, nv_vbios::INvVbiosFramebuffer* framebuffer, bool posted,
                                       bool force_post, Nv30PostReport* report);

}  // namespace hardware::nv_nv30
