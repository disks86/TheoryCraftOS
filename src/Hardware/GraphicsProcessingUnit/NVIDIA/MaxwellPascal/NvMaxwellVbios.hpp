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

// The VBIOS of a Maxwell / Pascal board as the bring-up uses it (docs/Hardware/Nvidia/MaxwellPascal.md 7.2, 7.4 step 3 (GP100), 7.9 steps 6
// and 11, 15), through the VideoBios unit (docs/Hardware/Nvidia/VideoBios.md sections 6, 7, 13):
//
//   load():  the image from the sources of VideoBios section 6 in their order (PRAMIN copy, PROM window, ACPI _ROM, the PCI ROM BAR, the
//            platform copy), each scored and the best kept (only the chosen chain stays allocated); then BIT, the version, the small tokens,
//            the init table (BIT 'I', with the PMU images of GM200+), the falcon application table (BIT 'p'), BIT 'M', the DCB with its CCB,
//            GPIO and connector tables, and the PLL context.
//   devinit_inputs(): the NvMaxwellDevinitInputs of 7.2 for this chip, with the host interpreter's environment (VGA, GPIO, the bit-banged
//            I2C host over the CCB) kept in NvMaxwellScripts for as long as one devinit runs.
//
// Not synchronized: the device runs it during start() and resume(), while nothing else touches the GPU.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellChip.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellDevinit.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellStatus.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosDcb.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosDcbTables.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosDirectory.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosDisplayTables.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosFirmware.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosGpio.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosPerf.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosPll.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosRom.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosScript.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosShadow.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosTokens.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosVga.hpp"
#include "Utility/ByteBuffer.hpp"
#include "Utility/Optional.hpp"

namespace hardware::nv_maxwell {

// Copies of the image another layer already has (VideoBios section 6). Empty views and a null ACPI method mean "none".
struct NvMaxwellVbiosSources {
  ConstByteView pci_rom;                         // the mapped expansion ROM BAR (the PCI layer enables and maps it)
  ConstByteView platform;                        // the platform's copy of the option ROM
  nv_vbios::INvVbiosAcpiRom* acpi = nullptr;     // `_ROM` of the GPU's ACPI node
  nv_vbios::NvVbiosShadowKind only = nv_vbios::NvVbiosShadowKind::Count;   // a user override naming one source
};

class NvMaxwellVbios {
 public:
  explicit NvMaxwellVbios(allocators::IAllocator& allocator) : allocator_(allocator) {}
  NvMaxwellVbios(const NvMaxwellVbios&) = delete;
  NvMaxwellVbios& operator=(const NvMaxwellVbios&) = delete;

  // Shadows and parses the image. DeviceLost for a GPU that answers all-ones; NoFirmware when no source gives an image or it has no BIT
  // (every Maxwell / Pascal VBIOS is a BIT image); BadFirmware when the chosen image does not open; OutOfMemory for the working buffers.
  // A second load replaces the first. Nothing of the GPU is changed but the windows the sources open and close again.
  [[nodiscard]] NvMaxwellStatus load(driver::IRegisterSpace& bar0, const NvMaxwellChip& chip, uint32_t crystal_khz,
                                     const nv_vbios::NvVbiosPciIds& ids, const NvMaxwellVbiosSources& sources);
  void clear();

  bool loaded() const { return loaded_; }
  nv_vbios::NvVbiosShadowKind source() const { return source_; }
  const nv_vbios::NvVbiosRom& rom() const { return rom_; }
  const nv_vbios::NvVbiosBit& bit() const { return bit_; }
  const nv_vbios::NvVbiosVersion& version() const { return version_; }
  const nv_vbios::NvVbiosTokenInfo& tokens() const { return tokens_; }
  const nv_vbios::NvVbiosPllContext& pll_context() const { return pll_; }
  const nv_vbios::NvVbiosPerfPointers& perf_pointers() const { return perf_; }   // all 0 without BIT 'P'
  // Absent parts are null.
  const nv_vbios::NvVbiosInitTable* init() const { return has_init_ ? &init_ : nullptr; }
  const nv_vbios::NvVbiosFalconTable* falcons() const { return has_falcons_ ? &falcons_ : nullptr; }
  const nv_vbios::NvVbiosDcb* dcb() const { return has_dcb_ ? &dcb_ : nullptr; }
  const nv_vbios::NvVbiosCcbTable* ccb() const { return has_ccb_ ? &ccb_ : nullptr; }
  const nv_vbios::NvVbiosGpioTable* gpio_table() const { return has_gpio_ ? &gpio_ : nullptr; }
  const nv_vbios::NvVbiosConnectorTable* connectors() const { return has_connectors_ ? &connectors_ : nullptr; }
  const nv_vbios::NvVbiosMemoryToken* memory() const { return has_memory_ ? &memory_ : nullptr; }
  // BIT 'C' (the PLL limits table), 0 without it.
  uint32_t pll_limits_pointer() const { return tokens_.pll_limits_table.present ? tokens_.pll_limits_table.value : 0; }
  // The fan tachometer line of the GPIO table (function 0x3d), for the GM107 tachometer (15).
  Optional<uint8_t> fan_tach_line(const nv_vbios::NvVbiosPciIds& ids) const;

 private:
  void parse_tables(const NvMaxwellChip& chip, uint32_t crystal_khz, const nv_vbios::NvVbiosPciIds& ids);

  allocators::IAllocator& allocator_;
  Optional<ByteBuffer> image_;
  bool loaded_ = false;
  nv_vbios::NvVbiosShadowKind source_ = nv_vbios::NvVbiosShadowKind::Count;
  nv_vbios::NvVbiosRom rom_;
  nv_vbios::NvVbiosBit bit_;
  nv_vbios::NvVbiosVersion version_;
  nv_vbios::NvVbiosTokenInfo tokens_;
  nv_vbios::NvVbiosInitTable init_;
  nv_vbios::NvVbiosFalconTable falcons_;
  nv_vbios::NvVbiosDcb dcb_;
  nv_vbios::NvVbiosCcbTable ccb_;
  nv_vbios::NvVbiosGpioTable gpio_;
  nv_vbios::NvVbiosConnectorTable connectors_;
  nv_vbios::NvVbiosMemoryToken memory_;
  nv_vbios::NvVbiosPllContext pll_;
  nv_vbios::NvVbiosPerfPointers perf_;
  bool has_init_ = false, has_falcons_ = false, has_dcb_ = false, has_ccb_ = false, has_gpio_ = false, has_connectors_ = false;
  bool has_memory_ = false;
};

// The devinit inputs of one chip and the host interpreter's environment behind them (GM107/GM108). Lives as long as one devinit.
class NvMaxwellScripts {
 public:
  // `dp` (optional): the DisplayPort table, so that the display's scripts can test the DP flags (VideoBios.md "DisplayPort table").
  NvMaxwellScripts(const NvMaxwellChip& chip, driver::IRegisterSpace& bar0, driver::ITimeSource& time, const NvMaxwellVbios& vbios,
                   const nv_vbios::NvVbiosDpTable* dp = nullptr);
  NvMaxwellScripts(const NvMaxwellScripts&) = delete;
  NvMaxwellScripts& operator=(const NvMaxwellScripts&) = delete;

  nv_vbios::NvVbiosVga& vga() { return vga_; }
  // GM107/GM108: the environment (rom, bar0, time, VGA, GPIO, the CCB host, init table and the tables the scripts use); GM200..GP108: the
  // image, the init table and the falcon table. Nothing without a loaded image. Missing tables stay null (nvmaxwell_devinit then answers NoFirmware / BadArgument).
  const NvMaxwellDevinitInputs& inputs() const { return inputs_; }
  // The interpreter over the same environment (the GP100 RAM scripts of 7.4 step 3 run through it). Valid when the image is loaded.
  nv_vbios::NvVbiosScriptInterpreter& interpreter() { return interpreter_; }

 private:
  nv_vbios::NvVbiosVga vga_;
  nv_vbios::NvVbiosGpio gpio_;
  nv_vbios::NvVbiosCcbTable empty_ccb_;
  nv_vbios::NvVbiosBitBangScriptHost host_;
  nv_vbios::NvVbiosScriptEnvironment environment_;
  nv_vbios::NvVbiosScriptInterpreter interpreter_;
  NvMaxwellDevinitInputs inputs_;
};

}  // namespace hardware::nv_maxwell
