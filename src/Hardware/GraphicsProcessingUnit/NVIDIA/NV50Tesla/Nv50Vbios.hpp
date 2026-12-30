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

// The VBIOS of an NV50-family board and the POST (docs/Hardware/Nvidia/NV50Tesla.md 7.1 steps 2-3, 15.4 "GPIO reset", 15.5, 16; the
// VideoBios unit does the reading and the interpreting, docs/Hardware/Nvidia/VideoBios.md sections 4-7).
//
// C1 (Nv50Vbios::load): the image is shadowed from the sources this family has, in the VideoBios order (the PRAMIN copy the x86 VBIOS
// left at the top of VRAM, the PROM window at BAR0 + 0x300000, ACPI _ROM, the mapped PCI ROM BAR and the platform's copy, the last
// three when the owner supplies them), the best-scoring copy kept in a buffer of its own size, and the directory read: BIT (or the BMP
// of an old image), the version, the init table, the small tokens, the perf pointers (thermal and fan tables for I5), the DCB with its
// CCB, GPIO and connector tables, BIT 'M' and the PLL-limits context (crystal from the strap).
//
// C2 (nv50_devinit): the posted test of 7.1 step 3 (CR00/CR1A and the display fuse, through NvVbiosPreInit), forced by a resume after
// a suspend (15.5, VideoBios resume rule); when the board needs it, the boot scripts (init table script list, then the private boot
// script) and, after them, script 0 of the IED entry of every DCB output (7.1 step 3, VideoBios section 7 step 4). The GT215/GT216/GT218
// absent-partition write filter of section 16 is applied by the interpreter itself (chipset 0xa3/0xa5/0xa8, popcount of 0x1540 bits
// 23:16). Then, POSTed or not, every GPIO table entry is put into its default state (15.4).
//
// Not synchronized: the device calls both under its lock while it brings the GPU up; afterwards the image is only read.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV50Tesla/Nv50Chip.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV50Tesla/Nv50Clock.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV50Tesla/Nv50ClockGt215.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV50Tesla/Nv50Therm.hpp"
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

namespace hardware::nv_nv50 {

// Copies of the image that other layers have (all optional).
struct Nv50VbiosSources {
  ConstByteView pci_rom;                         // the PCI ROM BAR, enabled and mapped by the PCI layer; empty: not given
  ConstByteView platform;                        // the platform's copy of the option ROM (or a file the user named); empty: none
  nv_vbios::INvVbiosAcpiRom* acpi = nullptr;     // the _ROM method of the GPU's ACPI node; null: none
  nv_vbios::NvVbiosShadowKind only = nv_vbios::NvVbiosShadowKind::Count;   // a user override naming one source (Count: all)
};

enum class Nv50VbiosStatus : uint8_t {
  Ok,
  OutOfMemory,    // the shadow buffers could not be allocated
  NoImage,        // no source gave an image that scored
  BadImage,       // the chosen copy is not a valid image chain
  NoDirectory,    // neither a BIT nor a usable BMP in the image
  DeviceLost,     // BAR0 reads all-ones
};
const char* nv50_vbios_status_name(Nv50VbiosStatus status);

class Nv50Vbios {
 public:
  explicit Nv50Vbios(allocators::IAllocator& allocator) : allocator_(allocator) {}
  Nv50Vbios(const Nv50Vbios&) = delete;
  Nv50Vbios& operator=(const Nv50Vbios&) = delete;

  // C1. Replaces whatever an earlier load read. `pci` gives the DCB quirks their board identity.
  [[nodiscard]] Nv50VbiosStatus load(driver::IRegisterSpace& bar0, const Nv50Chip& chip, const Nv50Identity& identity,
                                     const Nv50VbiosSources& sources, const nv_vbios::NvVbiosPciIds& pci);
  // Drops the image and frees its memory (the device's stop).
  void clear();

  bool loaded() const { return loaded_; }
  nv_vbios::NvVbiosShadowKind source() const { return source_; }
  uint32_t score() const { return score_; }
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
  // The PLL limits of the PLL at register `reg` for the 15.1 search: the VBIOS PLL table (BIT 'C' or BMP +142), or the VideoBios unit's
  // fall-back limits when the image has none (also when no image was read). False when neither knows the register. `ref_khz` gets the
  // table's reference frequency (0: the PLL's reference is read from the clock tree).
  [[nodiscard]] bool pll_limits(uint32_t reg, Nv50PllLimits* out, uint32_t* ref_khz = nullptr) const;
  // The same for the GT215 family's core (0x4200) and shader (0x4220) PLLs in the form the 15.3 search takes: the table's reference (the
  // frequency the PLL's input source is set to), VCO maximum, input range and M, N, P ranges. False without a table entry with a
  // reference, or with ranges that are empty.
  [[nodiscard]] bool gt215_pll_limits(uint32_t reg, Nv50Gt215PllLimits* out) const;
  // I5: the sensor calibration and thresholds of the VBIOS thermal table (the VideoBios defaults without one), and the fan: the GPIO of
  // function 0x09 (no fan when it is an input on a line other than 16), its inversion, the PWM frequency of the thermal and fan tables,
  // and the tachometer GPIO (function 0x3d) on chips with the counter.
  void thermal_config(const Nv50Chip& chip, const nv_vbios::NvVbiosPciIds& pci, nv_vbios::NvVbiosThermalSensor* sensor,
                      Nv50FanConfig* fan) const;
  // Why the DCB is missing (Ok when it is there).
  nv_vbios::NvVbiosTableStatus dcb_status() const { return dcb_status_; }

 private:
  void parse_tables(uint16_t chipset, uint32_t crystal_khz, const nv_vbios::NvVbiosPciIds& pci);

  allocators::IAllocator& allocator_;
  Optional<ByteBuffer> image_;   // the chosen chain, exactly its length; freed by clear()
  bool loaded_ = false;
  nv_vbios::NvVbiosShadowKind source_ = nv_vbios::NvVbiosShadowKind::Count;
  uint32_t score_ = 0;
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
  nv_vbios::NvVbiosTableStatus dcb_status_ = nv_vbios::NvVbiosTableStatus::Absent;
  bool has_bit_ = false, has_bmp_ = false, has_init_ = false, has_dcb_ = false, has_ccb_ = false, has_gpio_ = false,
       has_connectors_ = false, has_memory_ = false;
};

// ---- C2: devinit ----

enum class Nv50DevinitStatus : uint8_t {
  Ok,               // posted already, or the scripts ran
  NoVbios,          // the board needs a POST and no image was read
  NoInitTable,      // the board needs a POST and the image has no init table (or no boot script)
  ScriptFailed,     // a boot script stopped (report.boot says where and why)
  OutputFailed,     // an IED output script or its table failed (report.outputs)
  GpioFailed,       // the GPIO reset found a table it cannot use
};
const char* nv50_devinit_status_name(Nv50DevinitStatus status);

struct Nv50DevinitReport {
  nv_vbios::NvVbiosPostState state = nv_vbios::NvVbiosPostState::Posted;   // the posted test's answer (after force_post)
  bool forced = false;              // force_post turned a posted board into one that is POSTed again
  bool ran_scripts = false;         // the boot scripts were run
  nv_vbios::NvVbiosScriptResult boot;
  bool ran_outputs = false;         // the IED pass ran (a DCB and an IED table were there)
  nv_vbios::NvVbiosIedPostResult outputs;
  bool gpio_reset = false;          // the GPIO table entries were put into their default states
  nv_vbios::NvVbiosGpioStatus gpio = nv_vbios::NvVbiosGpioStatus::Ok;
};

// C2 on a board whose chip and identity nv50_identify gave. `vbios` may be unloaded (then a posted board only skips the GPIO reset).
// `force_post`: run the scripts even when the board looks posted (resume after a suspend, or a user option).
[[nodiscard]] Nv50DevinitStatus nv50_devinit(const Nv50Chip& chip, driver::IRegisterSpace& bar0, driver::ITimeSource& time,
                                             const Nv50Vbios& vbios, bool force_post, Nv50DevinitReport* report);

}  // namespace hardware::nv_nv50
