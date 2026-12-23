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

// The PLLs of the NV30/NV40 families (docs/Hardware/Nvidia/NV30NV40.md section 15, "PLLs", "Writing a PLL"):
//   - clock read-back: the Curie single- and two-register PLLs with the 0x00c040 source select, the Rankine NVPLL and MPLL through the
//     NV04 register decode of the DisplayEvo unit;
//   - Curie core and shader clock programming (the three steps of "Programming a Curie core/shader clock"), with the coefficients from the
//     VideoBios unit's search and the single-stage rule below the first VCO's maximum;
//   - Nv30PllWriter: the register-level write procedure the VBIOS init scripts and the mode set use, chosen by the VBIOS chip version: the
//     high registers (0x680500-0x680520, through DisplayEvo's encode and write, which follow this document's order), the Curie low
//     registers (0x4000/0x4004, 0x4008/0x400c, 0x4020/0x4024 with the MPLL extras, 0x4058/0x405c), and the NV34 single register with its
//     two-step change. This is the part of a PLL change the VideoBios unit leaves to the family (its program_pll answers Unsupported for
//     NV04-NV4x two-stage PLLs).
//
// The VBIOS chip version is the chip byte of the BIT 'i' table or BMP header (NvVbiosPllContext::chip). On these boards it is the chipset
// (0x30-0x4e, 0x63-0x68), so the "above 0x70" bits 30/31 rule of the high registers never applies here.
//
// Threads: PLL changes run under the device's clock lock; nothing here runs in an interrupt routine (program_curie_clocks sleeps 5 ms).
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoNv04Pll.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV30NV40/Nv30Chip.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV30NV40/Nv30Status.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosPll.hpp"

namespace hardware::nv_nv30 {

// Curie clock registers (section 15).
inline constexpr uint32_t kNv30CoreControl = 0x004000;
inline constexpr uint32_t kNv30CoreCoefficients = 0x004004;
inline constexpr uint32_t kNv30ShaderControl = 0x004008;
inline constexpr uint32_t kNv30ShaderCoefficients = 0x00400c;
inline constexpr uint32_t kNv30MemoryControl = 0x004020;
inline constexpr uint32_t kNv30MemoryCoefficients = 0x004024;
inline constexpr uint32_t kNv30MemoryControl2 = 0x004038;
inline constexpr uint32_t kNv30MemoryCoefficients2 = 0x00403c;
inline constexpr uint32_t kNv30Pll4058 = 0x004058;
inline constexpr uint32_t kNv30Pll405c = 0x00405c;
inline constexpr uint32_t kNv30Mpll4600 = 0x004600;
inline constexpr uint32_t kNv30ClockSource = 0x00c040;
inline constexpr uint32_t kNv30PowerCtrl1 = 0x001584;
inline constexpr uint32_t kNv30CurieClockWaitUs = 5000;   // step 3: 5 ms before the source switch

// ---- Read-back (J1) ----

// A single-register Curie PLL (0x4008): 0 when bit 31 is clear or M is 0; else ref * N / M >> P.
uint32_t nv30_curie_single_khz(uint32_t control, uint32_t ref_khz);
// A two-register Curie PLL (0x4000, 0x4020): 0 when bit 31 is clear or an M is 0; ref * N1 / M1, times N2 / M2 when
// (control & 0x40000100) == 0x40000000, then >> P.
uint32_t nv30_curie_double_khz(uint32_t control, uint32_t coefficients, uint32_t ref_khz);

struct Nv30Clocks {
  uint32_t core_khz = 0;
  uint32_t shader_khz = 0;    // Rankine: the core clock (no shader PLL)
  uint32_t memory_khz = 0;
  bool core_source_known = true;     // Curie: 0x00c040 bits 1:0 were 2 or 3
  bool shader_source_known = true;   // bits 5:4
};
// The clocks as the chip runs them now. `ref_khz` 0 takes the crystal from the straps (the Curie read-back of the reference driver
// assumes 27 MHz; this unit uses the board's crystal, status file). `display` is the NV04 display configuration of the chip
// (nv_evo_nv04_config), used for the Rankine PLL register forms.
Nv30Clocks nv30_read_clocks(const Nv30Chip& chip, driver::IRegisterSpace& bar0, const nv_evo::NvEvoNv04Config& display, uint32_t ref_khz);

// ---- Curie core and shader clocks ----

// The register values of steps 1-2.
struct Nv30CurieClockPlan {
  uint32_t core_control = 0;
  uint32_t core_coefficients = 0;
  uint32_t shader_control = 0;
  uint32_t select = 0;          // 0x223 (core from 0x4000, shader from 0x4008) or 0x333
};
// From the core coefficients and, when the shader clock differs from the core clock, the shader's (single stage: N2 = M2). BadArgument
// for a coefficient outside its field (N, M 1..255, log2 P up to 7) or a two-stage shader setting.
[[nodiscard]] Nv30Status nv30_curie_clock_plan(const nv_vbios::NvVbiosPllCoefficients& core, const nv_vbios::NvVbiosPllCoefficients* shader,
                                               Nv30CurieClockPlan* out);
// The core coefficients for `khz` with the VBIOS limits: one stage when the target is below the first VCO's maximum (the second VCO is
// treated as absent), else the search the limits allow. 0 when no setting fits; else the frequency reached.
[[nodiscard]] uint32_t nv30_curie_core_coefficients(const nv_vbios::NvVbiosPllLimits& limits, const nv_vbios::NvVbiosPllContext& context,
                                                    uint32_t khz, nv_vbios::NvVbiosPllCoefficients* out);
// Step 3: the sources to bypass, the coefficients, both controls (masked), 5 ms, then the source select.
void nv30_curie_program_clocks(driver::IRegisterSpace& bar0, driver::ITimeSource& time, const Nv30CurieClockPlan& plan);

// ---- Register-level PLL writes ("Writing a PLL") ----

enum class Nv30PllPath : uint8_t { High, Low, Single };

class Nv30PllWriter {
 public:
  // `bios_chip` the VBIOS chip version; `display` the chip's NV04 display configuration (nv_evo_nv04_config).
  Nv30PllWriter(driver::IRegisterSpace& bar0, const nv_evo::NvEvoNv04Config& display, uint8_t bios_chip)
      : bar0_(bar0), display_(display), bios_chip_(bios_chip) {}

  // Which procedure a coefficient register takes on this chip. Empty for a register that is no PLL of the chip.
  [[nodiscard]] Optional<Nv30PllPath> path(uint32_t coefficient_register) const;
  // Whether the chip's PLLs have one stage (the single-register chips: NV34 here).
  bool single_register() const { return !two_register_chip(); }

  // Writes `c` (log2 P in `c.p`) into the PLL whose coefficient register is `coefficient_register`. `limits` gives the MPLL post-divider
  // bias and maximum (the VBIOS PLL entry of 0x4020) and may be null for every other PLL. Nothing is written when the PLL already holds
  // the setting. BadArgument for a register that is no PLL of the chip, a coefficient outside its field, a two-stage setting on a
  // single-register chip, or MPLL without limits.
  [[nodiscard]] Nv30Status write(uint32_t coefficient_register, const nv_vbios::NvVbiosPllCoefficients& c, const nv_vbios::NvVbiosPllLimits* limits);

 private:
  bool two_register_chip() const;
  [[nodiscard]] Nv30Status write_high(nv_evo::NvEvoNv04PllId id, const nv_vbios::NvVbiosPllCoefficients& c);
  [[nodiscard]] Nv30Status write_low(uint32_t coefficient_register, const nv_vbios::NvVbiosPllCoefficients& c, const nv_vbios::NvVbiosPllLimits* limits);
  [[nodiscard]] Nv30Status write_single(uint32_t reg, nv_evo::NvEvoNv04PllId id, const nv_vbios::NvVbiosPllCoefficients& c);

  driver::IRegisterSpace& bar0_;
  nv_evo::NvEvoNv04Config display_;
  uint8_t bios_chip_;
};

}  // namespace hardware::nv_nv30
