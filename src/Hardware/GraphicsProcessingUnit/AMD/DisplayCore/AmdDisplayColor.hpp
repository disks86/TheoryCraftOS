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

// Colour management of the DCN pipe (docs/Hardware/AMD/DisplayCore.md section 11.2, DisplayCore.Sequences.md section 4,
// DisplayCore.Dcn60.md sections 10.3 and 11): the RAM curves with the DCN 3 register shape (DPP GAMCOR and blend gamma, MPCC output
// gamma, MCM 1D LUT), the shapers (DPP, MCM, RMCM), the 3D LUTs (DPP, MCM, RMCM) written through registers or fetched by a HUBP (fast
// load, DCN 4.0.1 and later), the 3x4 matrices (DPP gamut remap, input, pre and post CSC; MPC gamut remap and output CSC; MCM and RMCM
// gamut remap), their memory power, the MCM location and the RMCM attachment. Each LUT and matrix has two banks; the bank not in use is
// written and then selected, so the change takes effect at the next update without tearing.
//
// The DCN 1.0 and 2.x RAM curves (DGAM, RGAM, the older blend gamma and MPC output gamma registers) are in AmdDisplayLegacyColor; their
// matrices (input CSC with COMA as set B on DCN 1.0, gamut remap, DCN 1.0 output CSC) are here. No state is kept: each block instance must
// have one caller at a time.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayColorCurve.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayCommon.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::amd_display {

// In the order of the generated kAmdDisplay*Blocks tables. The instance is the DPP (Gamcor, Blndgam, the DPP shaper and 3D LUT, the DPP
// and CNVC matrices), the MPCC (Ogam, Mcm1dlut, MCM shaper and 3D LUT, MPC and MCM gamut remap), the OPP (MpcOcsc) or the RMCM.
enum class AmdDisplayPwlBlock : uint8_t { Gamcor, Blndgam, Ogam, Mcm1dlut };
enum class AmdDisplayShaperBlock : uint8_t { Dpp, Mcm, Rmcm };
enum class AmdDisplay3dLutBlock : uint8_t { Dpp, Mcm, Rmcm };
enum class AmdDisplayMatrixBlock : uint8_t {
  DppGamutRemap, DppPostCsc, DppIcsc, CnvcPreCsc, MpcGamutRemap, MpcOcsc, McmFirstGamutRemap, McmSecondGamutRemap, RmcmGamutRemap,
  DwbGamutRemap,   // the writeback's gamut remap (DCN 3.0 and later, Sequences 4.7; instance 0)
  DppOcsc,         // the DPP output CSC of DCN 1.0 (11.2): set A CM_OCSC, set B CM_COMB, modes 4 and 5
};
// A memory a LUT lives in (memory power, Sequences 4.1).
enum class AmdDisplayLutMemory : uint8_t { Gamcor, Blndgam, DppShaper, Dpp3dlut, Ogam, McmShaper, Mcm3dlut, Mcm1dlut, RmcmShaper, Rmcm3dlut };

// A 3x4 matrix, row major (C11 C12 C13 C14 C21 .. C34), signed 2.13 (8192 = 1.0); the fourth column is the offset.
struct AmdDisplayColorMatrix {
  int16_t c[12] = {};
};
inline constexpr AmdDisplayColorMatrix kAmdDisplayIdentityMatrix = {{8192, 0, 0, 0, 0, 8192, 0, 0, 0, 0, 8192, 0}};
// A matrix from signed 15.16 values (65536 = 1.0), rounded to 2.13; BadArgument when a value is outside [-4, 4).
[[nodiscard]] AmdDisplayStatus amd_display_matrix_from_s15_16(const int32_t (&values)[12], AmdDisplayColorMatrix* out);

// One 3D LUT entry: 12-bit components (0..4095), or 10-bit (0..1023) for a 10-bit LUT.
struct AmdDisplayLutColor {
  uint16_t red, green, blue;
};
// A host-loaded 3D LUT: 17 or 9 points per axis, the entries in the order index = r + n x (g + n x b) (red fastest; the DRM order, written
// unchanged, Sequences 4.4).
struct AmdDisplay3dLut {
  uint32_t size = 17;
  bool ten_bit = false;
  ArrayView<const AmdDisplayLutColor> entries;
};

// The HUBP fetch of a 3D LUT (Sequences 4.6, Dcn60.md 11.2).
enum class AmdDisplay3dLutFlMode : uint8_t { Disable = 0, NativeRgb = 1, NativeBgr = 2, Transform = 3 };
enum class AmdDisplay3dLutFlFormat : uint8_t { Unorm12Msb = 0, Unorm12Lsb = 1, Fp1510 = 2 };
struct AmdDisplay3dLutFastLoad {
  uint32_t hubp = 0;                 // the HUBP that fetches
  uint64_t address = 0;              // GPU address of the LUT
  uint32_t refcyc_per_group = 0;     // HUBP_3DLUT_DLG_PARAM, from the bandwidth model
  AmdDisplay3dLutFlMode mode = AmdDisplay3dLutFlMode::NativeRgb;
  AmdDisplay3dLutFlFormat format = AmdDisplay3dLutFlFormat::Unorm12Msb;
  uint16_t bias = 0, scale = 0;      // HUBP 3DLUT_FL_BIAS_SCALE
  uint32_t width = 17;               // HUBP_3DLUT_WIDTH: 9, 17, 33, or 4916 for the transformed 17^3 layout
  bool simple_linear = false;        // HUBP_3DLUT_ADDRESSING_MODE 1 (packed); 0 software linear
  bool tmz = false;
  bool red_in_low_slice = true;      // RGBA memory order (red in bits 0..15); false: BGRA (blue in the low slice)
  uint32_t size = 17;                // the cube the MPC expects: 17, 9, or 33 (RMCM only)
};
struct AmdDisplay3dLutFastLoadStatus {
  bool hubp_done, done, soft_underflow, hard_underflow;
};

class AmdDisplayColor {
 public:
  // `cm_low_power`: the driver runs with CM memory low power, so a LUT memory is powered up before it is written (Sequences 4.1).
  AmdDisplayColor(AmdDisplayRegisterMap& map, driver::ITimeSource& time, AmdDisplayVersion version, bool cm_low_power)
      : map_(map), time_(time), group_(amd_dcn_group(version)), low_power_(cm_low_power) {}

  // RAM curves (Sequences 4.2; GAMCOR per Dcn60.md 10.3). load_pwl writes the bank not in use and returns it (0 = A, 1 = B);
  // select_pwl switches the block to it (mode 2 = RAM); program_pwl does both. bypass_pwl sets mode 0. NotSupported on versions without
  // the DCN 3 register shape of the block.
  [[nodiscard]] AmdDisplayStatus load_pwl(AmdDisplayPwlBlock block, uint32_t instance, const AmdDisplayPwlProgram& program, uint32_t* bank);
  [[nodiscard]] AmdDisplayStatus select_pwl(AmdDisplayPwlBlock block, uint32_t instance, uint32_t bank);
  [[nodiscard]] AmdDisplayStatus program_pwl(AmdDisplayPwlBlock block, uint32_t instance, const AmdDisplayPwlProgram& program);
  [[nodiscard]] AmdDisplayStatus bypass_pwl(AmdDisplayPwlBlock block, uint32_t instance);

  // Shapers (Sequences 4.3): LUT mode 1 = RAM A, 2 = RAM B, 0 = bypass.
  [[nodiscard]] AmdDisplayStatus load_shaper(AmdDisplayShaperBlock block, uint32_t instance, const AmdDisplayShaperProgram& program,
                                             uint32_t* bank);
  [[nodiscard]] AmdDisplayStatus select_shaper(AmdDisplayShaperBlock block, uint32_t instance, uint32_t bank);
  [[nodiscard]] AmdDisplayStatus program_shaper(AmdDisplayShaperBlock block, uint32_t instance, const AmdDisplayShaperProgram& program);
  [[nodiscard]] AmdDisplayStatus bypass_shaper(AmdDisplayShaperBlock block, uint32_t instance);

  // 3D LUTs through registers (Sequences 4.4, 4.5): mode 1 = A, 2 = B, size 0 = 17^3, 1 = 9^3. The RMCM accepts only fast load
  // (Dcn60.md 11.2): NotSupported. On DCN 3.2 programming the MCM 3D LUT also sets the CM location before blending.
  [[nodiscard]] AmdDisplayStatus load_3dlut(AmdDisplay3dLutBlock block, uint32_t instance, const AmdDisplay3dLut& lut, uint32_t* bank);
  [[nodiscard]] AmdDisplayStatus select_3dlut(AmdDisplay3dLutBlock block, uint32_t instance, uint32_t bank, uint32_t size);
  [[nodiscard]] AmdDisplayStatus program_3dlut(AmdDisplay3dLutBlock block, uint32_t instance, const AmdDisplay3dLut& lut);
  [[nodiscard]] AmdDisplayStatus bypass_3dlut(AmdDisplay3dLutBlock block, uint32_t instance);

  // 3D LUT fast load (MCM from DCN 4.0.1, RMCM): FL select, the HUBP address, DLG parameter, FL configuration, bias and scale, control,
  // then the enable; status from HUBP_3DLUT_DONE and the MPC's FAST_LOAD_STATUS. disable: select none (0xF), HUBP configuration 0,
  // fast load off.
  [[nodiscard]] AmdDisplayStatus fast_load_3dlut(AmdDisplay3dLutBlock block, uint32_t instance, const AmdDisplay3dLutFastLoad& load);
  [[nodiscard]] AmdDisplayStatus fast_load_status(AmdDisplay3dLutBlock block, uint32_t instance, uint32_t hubp,
                                                  AmdDisplay3dLutFastLoadStatus* status);
  [[nodiscard]] AmdDisplayStatus disable_fast_load(AmdDisplay3dLutBlock block, uint32_t instance, uint32_t hubp);
  // Attach an RMCM to an MPCC: release it (0xF), then connect it (Dcn60.md 11.2 step 4).
  [[nodiscard]] AmdDisplayStatus attach_rmcm(uint32_t rmcm, uint32_t mpcc);
  [[nodiscard]] AmdDisplayStatus detach_rmcm(uint32_t rmcm);
  // MPCC_MOVABLE_CM_LOCATION_CNTL: 0 before blending, 1 after (DCN 3.2 and later).
  [[nodiscard]] AmdDisplayStatus set_mcm_location(uint32_t mpcc, bool after_blend);

  // Matrices: the set not in use (from MODE_CURRENT, or the programmed mode where the block has no current field; set A where the block
  // has no set B), coefficient format S2.13 where the block has a format register, then mode 1 (A) or 2 (B). bypass: mode 0.
  [[nodiscard]] AmdDisplayStatus program_matrix(AmdDisplayMatrixBlock block, uint32_t instance, const AmdDisplayColorMatrix& matrix);
  [[nodiscard]] AmdDisplayStatus bypass_matrix(AmdDisplayMatrixBlock block, uint32_t instance);

  // LUT memory power (Sequences 4.1): power_up forces the memory on (FORCE = 0; DCN 6.0 also DIS = 1) and waits for STATE = 0 (1 us x 5;
  // 1 us x 100 on DCN 6.0); nothing to do without CM low power. power_down (the next optimisation pass) forces it off (FORCE = 1).
  [[nodiscard]] AmdDisplayStatus power_up(AmdDisplayLutMemory memory, uint32_t instance);
  [[nodiscard]] AmdDisplayStatus power_down(AmdDisplayLutMemory memory, uint32_t instance);
  // The MCM memory low-power modes at init (Sequences 4.5): shaper, 3D LUT and 1D LUT and the MPCC output gamma low-power modes = 3.
  [[nodiscard]] AmdDisplayStatus init_mpc_memory_low_power(uint32_t mpcc);
  // CM_CONTROL.CM_BYPASS (or CM_BYPASS_EN): the DPP's colour-management block on or bypassed.
  [[nodiscard]] AmdDisplayStatus set_dpp_cm_bypass(uint32_t dpp, bool bypass);

 private:
  [[nodiscard]] bool has(AmdDisplayField f) const;
  [[nodiscard]] AmdDisplayStatus write_fields(AmdDisplayReg anchor, uint32_t instance, uint32_t dwords, AmdDisplayReg shape,
                                              const AmdFieldValue* fields, uint32_t count);
  [[nodiscard]] AmdDisplayStatus pwl_next_bank(AmdDisplayPwlBlock block, uint32_t instance, uint32_t* bank);
  [[nodiscard]] AmdDisplayStatus enable_dpp_cm(uint32_t dpp);

  AmdDisplayRegisterMap& map_;
  driver::ITimeSource& time_;
  AmdDcnGroup group_;
  bool low_power_;
};

}  // namespace hardware::amd_display
