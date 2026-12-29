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

// DEVINIT on a Fermi board that was not POSTed (docs/Hardware/Nvidia/NVC0Fermi.md 7.1 step 2 and 7.2, carried out through
// docs/Hardware/Nvidia/VideoBios.md sections 6 and 7):
//
//   1. The image: the sources of VideoBios section 6 in their order (PRAMIN copy, PROM window, ACPI _ROM fast and slow, PCI ROM BAR,
//      platform copy), each scored, the best kept (NvFermiVbios::load). Only the chosen chain stays allocated.
//   2. Its directory (BIT), version, init table, the 'U' and 'M' tokens, the DCB with its CCB, GPIO and connector tables, the PLL context.
//   3. The run (nvf_devinit): unlock the extended CRTC registers, the boot scripts (VideoBios.InitOpcodes section 4), then for every DCB
//      output its IED script 0 with the output's OR and link mask (VideoBios section 7 step 4), lock the CRTC registers again, and put
//      every GPIO function into its default state (VideoBios section 6, GPIO reset "at driver start").
//
// The scripts reach I2C devices through the GPU's own bit-banged buses (CCB) with the Fermi GPIO generation of 15.7, and video PLLs
// through NvVbios' GF100 programming, which is the VPLL sequence of 7.2. A script that asks for anything else outside BAR0 (an AUX
// channel, another PLL, the PMU) stops with the interpreter's Unsupported: the run fails and the board is not driven (status file).
//
// Not synchronized: the device runs it during start() and resume(), while nothing else touches the GPU.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiChip.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiStatus.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosDcb.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosDcbTables.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosDirectory.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosPll.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosRom.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosScript.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosShadow.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosTokens.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/ByteBuffer.hpp"
#include "Utility/Optional.hpp"

namespace hardware::nv_fermi {

// Copies of the image that another layer already has (VideoBios section 6). Empty views and a null ACPI method mean "none".
struct NvFermiVbiosSources {
  ConstByteView pci_rom;                         // the mapped expansion ROM BAR (the PCI layer enables and maps it)
  ConstByteView platform;                        // the platform's copy of the option ROM
  nv_vbios::INvVbiosAcpiRom* acpi = nullptr;     // the `_ROM` method of the GPU's ACPI node
  nv_vbios::NvVbiosShadowKind only = nv_vbios::NvVbiosShadowKind::Count;   // a user override naming one source
  nv_vbios::NvVbiosPciIds ids;                   // the board's PCI identity (the DCB quirks)
};

class NvFermiVbios {
 public:
  explicit NvFermiVbios(allocators::IAllocator& allocator) : allocator_(allocator) {}
  NvFermiVbios(const NvFermiVbios&) = delete;
  NvFermiVbios& operator=(const NvFermiVbios&) = delete;

  // Shadows and parses the image. NoDevice for a GPU that answers all-ones; NoFirmware when no source gives an image or the image has no
  // BIT (every Fermi VBIOS has one); DeviceError when the chosen image does not parse; NoSpace when the working buffers cannot be
  // allocated. A second load replaces the first.
  [[nodiscard]] NvFermiStatus load(driver::IRegisterSpace& bar0, const NvFermiChip& chip, uint32_t crystal_khz,
                                   const NvFermiVbiosSources& sources);
  void clear();

  bool loaded() const { return loaded_; }
  nv_vbios::NvVbiosShadowKind source() const { return source_; }
  uint32_t score() const { return score_; }
  const nv_vbios::NvVbiosRom& rom() const { return rom_; }
  const nv_vbios::NvVbiosBit& bit() const { return bit_; }
  const nv_vbios::NvVbiosVersion& version() const { return version_; }
  const nv_vbios::NvVbiosTokenInfo& tokens() const { return tokens_; }
  const nv_vbios::NvVbiosPllContext& pll_context() const { return pll_; }
  uint32_t pll_limits_pointer() const { return tokens_.pll_limits_table.present ? tokens_.pll_limits_table.value : 0; }
  // Absent parts are null.
  const nv_vbios::NvVbiosInitTable* init() const { return has_init_ ? &init_ : nullptr; }
  const nv_vbios::NvVbiosDcb* dcb() const { return has_dcb_ ? &dcb_ : nullptr; }
  const nv_vbios::NvVbiosCcbTable* ccb() const { return has_ccb_ ? &ccb_ : nullptr; }
  const nv_vbios::NvVbiosGpioTable* gpio_table() const { return has_gpio_ ? &gpio_ : nullptr; }
  const nv_vbios::NvVbiosConnectorTable* connectors() const { return has_connectors_ ? &connectors_ : nullptr; }
  const nv_vbios::NvVbiosMemoryToken* memory() const { return has_memory_ ? &memory_ : nullptr; }

 private:
  void parse_tables(const NvFermiChip& chip, uint32_t crystal_khz, const nv_vbios::NvVbiosPciIds& ids);

  allocators::IAllocator& allocator_;
  Optional<ByteBuffer> image_;   // only the chosen chain
  bool loaded_ = false;
  nv_vbios::NvVbiosShadowKind source_ = nv_vbios::NvVbiosShadowKind::Count;
  uint32_t score_ = 0;
  nv_vbios::NvVbiosRom rom_;
  nv_vbios::NvVbiosBit bit_;
  nv_vbios::NvVbiosVersion version_;
  nv_vbios::NvVbiosTokenInfo tokens_;
  nv_vbios::NvVbiosInitTable init_;
  nv_vbios::NvVbiosDcb dcb_;
  nv_vbios::NvVbiosCcbTable ccb_;
  nv_vbios::NvVbiosGpioTable gpio_;
  nv_vbios::NvVbiosConnectorTable connectors_;
  nv_vbios::NvVbiosMemoryToken memory_;
  nv_vbios::NvVbiosPllContext pll_;
  bool has_init_ = false, has_dcb_ = false, has_ccb_ = false, has_gpio_ = false, has_connectors_ = false, has_memory_ = false;
};

enum class NvFermiDevinitStep : uint8_t { None, Posted, NoInitTable, BootScripts, OutputScripts, GpioReset, Done };
const char* nvf_devinit_step_name(NvFermiDevinitStep step);

struct NvFermiDevinitReport {
  NvFermiDevinitStep step = NvFermiDevinitStep::None;   // where it ended (Done on success, Posted when nothing had to run)
  nv_vbios::NvVbiosPostState state = nv_vbios::NvVbiosPostState::Posted;
  bool forced = false;
  nv_vbios::NvVbiosScriptResult boot;                   // the boot scripts
  bool ran_outputs = false;
  nv_vbios::NvVbiosIedPostResult outputs;               // the IED script 0 of every output
  bool gpio_reset = false;
  nv_vbios::NvVbiosGpioStatus gpio = nv_vbios::NvVbiosGpioStatus::Ok;
};

// The run of the file comment, when the POST test (VideoBios section 7, the GF100 form) says it is needed or `force` is set (a resume:
// "resume from suspend always requires a new POST"). Ok when the board was already POSTed (nothing written but the CRTC unlock and
// lock) or the run finished; NoFirmware without a loaded image or without an init table; DeviceError when a script or the GPIO reset
// failed (`report` says which and where); NoDevice for a GPU that answers all-ones.
[[nodiscard]] NvFermiStatus nvf_devinit(const NvFermiChip& chip, driver::IRegisterSpace& bar0, driver::ITimeSource& time,
                                        const NvFermiVbios& vbios, bool force, NvFermiDevinitReport* report);

}  // namespace hardware::nv_fermi
