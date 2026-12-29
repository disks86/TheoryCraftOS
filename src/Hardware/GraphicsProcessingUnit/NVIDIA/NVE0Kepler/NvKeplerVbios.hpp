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

// The VBIOS side of a Kepler bring-up (docs/Hardware/Nvidia/NVE0Kepler.md 7.2 and 7.4 step 3.1), carried out through the VideoBios unit
// (docs/Hardware/Nvidia/VideoBios.md sections 6, 7 and 13):
//
//   1. NvKeplerVbios::load (7.2 step 1): the image from the sources of VideoBios section 6 in their order (PRAMIN copy, PROM window
//      through BAR0 0x300000, ACPI _ROM fast and slow, PCI ROM BAR, platform copy), each scored, the best kept. Only the chosen chain
//      stays allocated. Then the tables of 7.2 step 3: BIT, version, the token pointers, the init table, BIT 'M' (memory), BIT 'P'
//      (performance, rammap, timing, voltage, thermal, fan ...), the DCB with its CCB, GPIO and connector tables, the PLL context, and
//      the RAM configuration of the board's strap (ramcfg index and memory type).
//   2. nvk_devinit (7.2 step 2): the gf100 posted test (0x02240c bit 1, then CRTC 0x00 / 0x1a when a display exists); on a board that
//      needs posting (or when forced: a resume after suspend, VideoBios section 15 "resume_action Post") the boot scripts, the IED
//      script 0 of every DCB output, and every GPIO function back to its default (GK104 GPIO generation).
//   3. nvk_ram_init (7.4 step 3.1): the gk104 rammap scripts with 0x10f65c bits 7:4 selecting each script other than the current one, the
//      closing writes 0x10f584 &= ~0x11000000, 0x10ecc0 = 0xffffffff, 0x10f160 |= 0x10, and for GDDR5 the M0205/M0209 training upload
//      (mask 0x3d3 required; 0x10f968/0x10f920/0x10f918/0x10f900). DDR3 skips the upload; so does a board whose memory type the VBIOS
//      does not name (the reference's "unknown" type, which also uploads nothing).
//
// The scripts reach I2C devices through the GPU's bit-banged buses (CCB) and PLLs through NvVbios' programming; an opcode that needs a
// service the board has no host for (AUX, the PMU) stops the script with the interpreter's Unsupported, and the run fails.
//
// Not synchronized: the device runs these during start(), while nothing else touches the GPU.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerChip.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerStatus.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosBoot.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosDcb.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosDcbTables.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosDirectory.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosDisplayTables.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosPerf.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosPll.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosRom.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosScript.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosShadow.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosTokens.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/ByteBuffer.hpp"
#include "Utility/Optional.hpp"

namespace hardware::nv_kepler {

// Copies of the image another layer already has (VideoBios section 6). Empty views and a null ACPI method mean "none"; the PRAMIN and
// PROM sources read BAR0 and need nothing here.
struct NvKeplerVbiosSources {
  ConstByteView pci_rom;                         // the mapped expansion ROM BAR (the PCI layer enables and maps it)
  ConstByteView platform;                        // the platform's copy of the option ROM
  nv_vbios::INvVbiosAcpiRom* acpi = nullptr;     // `_ROM` of the GPU's ACPI node
  nv_vbios::NvVbiosShadowKind only = nv_vbios::NvVbiosShadowKind::Count;   // a user override naming one source
};

// 7.4 step 2.7: the memory type from the VBIOS RAM configuration.
enum class NvKeplerMemoryType : uint8_t { Unknown, Ddr3, Gddr5, Other };
const char* nvk_memory_type_name(NvKeplerMemoryType type);

class NvKeplerVbios {
 public:
  explicit NvKeplerVbios(allocators::IAllocator& allocator) : allocator_(allocator) {}
  NvKeplerVbios(const NvKeplerVbios&) = delete;
  NvKeplerVbios& operator=(const NvKeplerVbios&) = delete;

  // Shadows and parses the image (steps 1 and 3 of 7.2). DeviceLost for a GPU that answers all ones; NoFirmware when no source gives
  // an image or the image has no BIT (every Kepler VBIOS has one); BadFirmware when the chosen image does not open; OutOfMemory when
  // the working buffers cannot be had. A second load replaces the first.
  [[nodiscard]] NvKeplerStatus load(driver::IRegisterSpace& bar0, const NvKeplerChip& chip, uint32_t crystal_khz,
                                    const nv_vbios::NvVbiosPciIds& ids, const NvKeplerVbiosSources& sources);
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
  const nv_vbios::NvVbiosPerfPointers& perf_pointers() const { return perf_; }   // all 0 without BIT 'P'
  // The board's RAM configuration (VideoBios PerfTables 13): only meaningful when has_ramcfg().
  bool has_ramcfg() const { return has_ramcfg_; }
  const nv_vbios::NvVbiosRamcfg& ramcfg() const { return ramcfg_; }
  NvKeplerMemoryType memory_type() const;
  // Absent parts are null.
  const nv_vbios::NvVbiosInitTable* init() const { return has_init_ ? &init_ : nullptr; }
  const nv_vbios::NvVbiosDcb* dcb() const { return has_dcb_ ? &dcb_ : nullptr; }
  const nv_vbios::NvVbiosCcbTable* ccb() const { return has_ccb_ ? &ccb_ : nullptr; }
  const nv_vbios::NvVbiosGpioTable* gpio_table() const { return has_gpio_ ? &gpio_ : nullptr; }
  const nv_vbios::NvVbiosConnectorTable* connectors() const { return has_connectors_ ? &connectors_ : nullptr; }
  const nv_vbios::NvVbiosMemoryToken* memory() const { return has_memory_ ? &memory_ : nullptr; }

 private:
  void parse_tables(driver::IRegisterSpace& bar0, const NvKeplerChip& chip, uint32_t crystal_khz, const nv_vbios::NvVbiosPciIds& ids);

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
  nv_vbios::NvVbiosPerfPointers perf_;
  nv_vbios::NvVbiosRamcfg ramcfg_;
  bool has_init_ = false, has_dcb_ = false, has_ccb_ = false, has_gpio_ = false, has_connectors_ = false, has_memory_ = false;
  bool has_ramcfg_ = false;
};

// The script environment of a loaded image on this board: VGA, GPIO (GK104 generation), the bit-banged I2C host and the interpreter.
// Lives as long as one devinit or RAM init.
class NvKeplerScripts {
 public:
  // `dp_table`: the parsed BIT 'd' table for scripts that test the output's DP flags (the display side); null for devinit and RAM init.
  NvKeplerScripts(const NvKeplerChip& chip, driver::IRegisterSpace& bar0, driver::ITimeSource& time, const NvKeplerVbios& vbios,
                  const nv_vbios::NvVbiosDpTable* dp_table = nullptr);
  NvKeplerScripts(const NvKeplerScripts&) = delete;
  NvKeplerScripts& operator=(const NvKeplerScripts&) = delete;

  nv_vbios::NvVbiosScriptInterpreter& interpreter() { return interpreter_; }
  nv_vbios::NvVbiosVga& vga() { return vga_; }
  nv_vbios::NvVbiosGpio& gpio() { return gpio_; }

 private:
  static nv_vbios::NvVbiosScriptEnvironment environment(const NvKeplerChip& chip, driver::IRegisterSpace& bar0, driver::ITimeSource& time,
                                                        const NvKeplerVbios& vbios, nv_vbios::NvVbiosVga& vga, nv_vbios::NvVbiosGpio& gpio,
                                                        nv_vbios::INvVbiosScriptHost* host, const nv_vbios::NvVbiosDpTable* dp_table);

  nv_vbios::NvVbiosCcbTable empty_ccb_;
  nv_vbios::NvVbiosVga vga_;
  nv_vbios::NvVbiosGpio gpio_;
  nv_vbios::NvVbiosBitBangScriptHost host_;
  nv_vbios::NvVbiosScriptInterpreter interpreter_;
};

enum class NvKeplerDevinitStep : uint8_t { None, Posted, NoImage, NoInitTable, BootScripts, OutputScripts, GpioReset, Done };
const char* nvk_devinit_step_name(NvKeplerDevinitStep step);

struct NvKeplerDevinitReport {
  NvKeplerDevinitStep step = NvKeplerDevinitStep::None;   // where it ended (Done after a run, Posted when nothing had to run)
  nv_vbios::NvVbiosPostState state = nv_vbios::NvVbiosPostState::Posted;
  bool forced = false;
  nv_vbios::NvVbiosScriptResult boot;                     // the boot scripts
  bool ran_outputs = false;
  nv_vbios::NvVbiosIedPostResult outputs;                 // the IED script 0 of every output
  bool gpio_reset = false;
  nv_vbios::NvVbiosGpioStatus gpio = nv_vbios::NvVbiosGpioStatus::Ok;
};

// 7.2 step 2. Ok when the board was posted (only the CRTC unlock and lock written) or the run finished; NoFirmware when the board needs
// posting and there is no image or no init table with a script table; BadFirmware when a script, an output script or the GPIO reset
// failed (`report` says which and where); DeviceLost for a GPU that answers all ones. `force` turns a posted board into one that needs
// posting (a resume after suspend).
[[nodiscard]] NvKeplerStatus nvk_devinit(const NvKeplerChip& chip, driver::IRegisterSpace& bar0, driver::ITimeSource& time,
                                         const NvKeplerVbios& vbios, bool force, NvKeplerDevinitReport* report);

enum class NvKeplerTraining : uint8_t { NotRun, Uploaded, SkippedDdr3, SkippedOtherType, SkippedUnknownType };
const char* nvk_training_name(NvKeplerTraining training);

struct NvKeplerRamInitReport {
  bool rammap = false;            // the rammap table was found
  bool scripts = false;           // its header carries scripts and they ran
  uint8_t script_count = 0;
  uint8_t current = 0;            // 0x10f65c bits 7:4 before the run (restored after)
  NvKeplerMemoryType type = NvKeplerMemoryType::Unknown;
  NvKeplerTraining training = NvKeplerTraining::NotRun;
  nv_vbios::NvVbiosTableStatus table = nv_vbios::NvVbiosTableStatus::Ok;   // the failing table step, if any
  nv_vbios::NvVbiosScriptResult script;                                    // the failing script, if any
};

// 7.4 step 3.1 (gk104 RAM init). Ok when done; NoFirmware when the image has no BIT 'P' rammap pointer (a Kepler VBIOS always has one)
// or no memory token / RAM configuration for the GDDR5 upload; BadFirmware for a rammap table, script list or training table that
// breaks its rules, or a script that fails; DeviceLost for all ones in 0x10f65c.
[[nodiscard]] NvKeplerStatus nvk_ram_init(const NvKeplerChip& chip, driver::IRegisterSpace& bar0, driver::ITimeSource& time,
                                          const NvKeplerVbios& vbios, NvKeplerRamInitReport* report);

}  // namespace hardware::nv_kepler
