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

// Getting firmware into the microcontroller (docs/Hardware/Intel/GuCHuC.md 7.4, and the DMA load of 7.5): the GuC reset, the shim
// preparation, the RSA signature, the DMA copy into the WOPCM and the wait for the boot ROM and the firmware to report.
//
// The order a caller follows (7.1): reset_guc(), then upload_huc() if there is a HuC to load by DMA (the GuC is held in reset), then
// load_guc() (boot parameters, shim, signature, DMA, boot wait). load_guc() does not reset the GuC itself, so a HuC copied just before stays
// in the WOPCM. The caller holds all forcewake domains and has raised the GT frequency (D7 in the status file).
//
// Not synchronized: one loader per GT, used by the thread that brings the GT up.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcBootParams.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcFirmwareImage.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcPlatform.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::intel_uc {

// GDRST
inline constexpr uint32_t kGdrstGucGen11 = 1u << 3;
inline constexpr uint32_t kGdrstGucGen9 = 1u << 5;
// DMA address spaces (DMA_ADDR_x_HIGH bits 20:16)
inline constexpr uint32_t kDmaSpaceGgtt = 8;
inline constexpr uint32_t kDmaSpaceWopcm = 7;
inline constexpr uint32_t kGucWopcmDestination = 0x2000;   // where the GuC image goes inside the GuC part of the WOPCM
inline constexpr uint32_t kHucWopcmDestination = 0;
// GUC_SHIM_CONTROL values (7.4 step 3)
inline constexpr uint32_t kShimControlBase = 0x8602;      // READ_CACHE_LOGIC | READ_CACHE_FOR_SRAM_DATA | READ_CACHE_FOR_WOPCM_DATA | MIA_CLOCK_GATING
inline constexpr uint32_t kShimControlPre1250 = 0x5;      // DISABLE_SRAM_INIT_TO_ZEROES | ENABLE_MIA_CACHING
inline constexpr uint32_t kGtPmConfigGen9Lp = 0x138140;
inline constexpr uint32_t kGucAratC6disGen9 = 0x1FF;
// Ukernel and boot ROM values
inline constexpr uint8_t kUkernelReady = 0xF0;
inline constexpr uint8_t kBootRomJumpPassed = 0x76;
inline constexpr uint8_t kAuthGood = 2, kAuthBad = 1;

// Timeouts of 6.5, in microseconds.
inline constexpr uint64_t kGucResetTimeoutUs = 5'000;
inline constexpr uint64_t kDmaTimeoutUs = 100'000;
inline constexpr uint64_t kBootTimeoutUs = 3'000'000;
inline constexpr uint64_t kBootPollUs = 10'000;
inline constexpr uint64_t kIdleFlowReadyTimeoutUs = 100'000;   // Wa_14025883347
inline constexpr uint64_t kSramIdleTimeoutUs = 5'000;

enum class UcLoadError : uint8_t {
  None,
  ResetTimeout,      // GDRST's GuC bit did not clear within 5 ms
  NotInReset,        // after the reset GUC_STATUS did not show MIA_IN_RESET
  DmaTimeout,        // START_DMA did not clear within 100 ms
  BootFailed,        // the boot ROM or the firmware reported a failure value
  BootTimeout,       // no ready or failure value within 3 s
  BadImage,          // the upload's image or addresses do not describe a loadable firmware
};
const char* uc_load_error_name(UcLoadError error);

// GUC_STATUS taken apart.
struct UcGucStatus {
  uint32_t raw = 0;
  uint8_t ukernel = 0;    // 15:8, Abi section 3
  uint8_t bootrom = 0;    // 7:1, Abi section 4
  uint8_t auth = 0;       // 31:30: 1 bad signature, 2 good
  uint8_t mia = 0;        // 18:16
  bool in_reset = false;  // 0
};
UcGucStatus uc_decode_guc_status(uint32_t value);
// Whether a value ends the boot wait with a failure (7.4 step 6).
bool uc_ukernel_is_failure(uint8_t ukernel);
bool uc_bootrom_is_failure(uint8_t bootrom);

// A firmware image as the DMA engine sees it: the whole file copied into one GGTT-mapped buffer at `ggtt`.
struct UcUpload {
  uint64_t ggtt = 0;          // GGTT address of the first byte of the file
  ConstByteView image;        // the file (to read a 256-byte signature from)
  UcCssImage css;             // the parsed CSS header (css_offset is from the start of the file)
};

class UcLoader {
 public:
  UcLoader(driver::IRegisterSpace& gt, driver::ITimeSource& time, const UcPlatform& platform) : gt_(gt), time_(time), platform_(platform) {}

  // 7.4 step 1, with Wa_14025883347 where it applies.
  [[nodiscard]] UcLoadError reset_guc();
  // 7.5: the HuC image by DMA to WOPCM offset 0 (after reset_guc(), before load_guc()).
  [[nodiscard]] UcLoadError upload_huc(const UcUpload& huc);
  // 7.4 steps 2 to 6. `status` gets GUC_STATUS as last read.
  [[nodiscard]] UcLoadError load_guc(const UcUpload& guc, const uint32_t (&params)[kBootParamCount], UcGucStatus* status);

  // The single steps, for callers that need them apart (and tests).
  void write_boot_params(const uint32_t (&params)[kBootParamCount]);
  void prepare_shim();
  [[nodiscard]] UcLoadError write_signature(const UcUpload& guc);
  [[nodiscard]] UcLoadError dma_copy(uint64_t source_ggtt, uint32_t destination, uint32_t bytes, uint32_t move_flag);
  [[nodiscard]] UcLoadError wait_for_boot(UcGucStatus* status);

  // The GuC reset bit of GDRST on this platform.
  uint32_t gdrst_guc_bit() const { return uc_is_gen9(platform_) ? kGdrstGucGen9 : kGdrstGucGen11; }
  // The GUC_SHIM_CONTROL value of step 3.
  uint32_t shim_control_value() const;

 private:
  driver::IRegisterSpace& gt_;
  driver::ITimeSource& time_;
  UcPlatform platform_;
};

}  // namespace hardware::intel_uc
