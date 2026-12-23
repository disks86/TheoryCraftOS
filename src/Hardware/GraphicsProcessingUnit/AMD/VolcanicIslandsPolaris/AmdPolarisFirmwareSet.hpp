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
// The firmware files of one GFX8 chip (docs/Hardware/AMD/VolcanicIslandsPolaris.md 8.1, 8.2): every image the chip uses read through
// driver::IFirmwareSource by the names of 8.1 (the Polaris `_2` names first, MEC2 optional, the MC selection), parsed with the
// containers of 8.2, and kept for the life of the device (the SMU load, the RLC lists and the jump tables point into them). The SMC's own
// image is read separately, once the SMC's key is known (FirmwarePspSmu.md 7.4 steps 1 and 2).
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/FirmwareSource.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwHeader.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisFirmware.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisSmu7Load.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisSmu8Load.hpp"
#include "Utility/ByteBuffer.hpp"

namespace hardware::amd_polaris {

enum class FirmwareSetStatus : uint8_t {
  Done,
  Missing,     // a required image is in none of its names (failed_name() names the first candidate)
  BadImage,    // an image did not parse (failed_name() names the file that was read)
  NotUsed,     // the chip has no such image (load_smc on an APU)
};
const char* firmware_set_status_name(FirmwareSetStatus status);

class AmdPolarisFirmwareSet {
 public:
  explicit AmdPolarisFirmwareSet(allocators::IAllocator& allocator);
  AmdPolarisFirmwareSet(const AmdPolarisFirmwareSet&) = delete;
  AmdPolarisFirmwareSet& operator=(const AmdPolarisFirmwareSet&) = delete;

  // Every image the chip uses but the SMC's. `mc_io_debug_up159` is read by the caller when needs_mc_io_debug_probe(). The earlier
  // contents are dropped first; on a failure nothing is kept.
  [[nodiscard]] FirmwareSetStatus load(driver::IFirmwareSource& source, const ChipInfo& info, const Variants& variants, uint32_t mc_io_debug_up159);
  // The SMC image `name` (smu_file_name()), parsed (smc v1.0). NotUsed on an APU.
  [[nodiscard]] FirmwareSetStatus load_smc(driver::IFirmwareSource& source, const ChipInfo& info, StringView name);
  void clear();

  bool loaded() const { return loaded_; }
  const char* failed_name() const { return failed_.c_str(); }

  // The parsed images (views into the kept files).
  const amd_fw::GfxV1& pfp() const { return pfp_; }
  const amd_fw::GfxV1& me() const { return me_; }
  const amd_fw::GfxV1& ce() const { return ce_; }
  const amd_fw::GfxV1& mec() const { return mec_; }
  bool has_mec2() const { return has_mec2_; }
  const amd_fw::GfxV1& mec2() const { return mec2_; }
  const RlcV2& rlc() const { return rlc_; }
  const SdmaV1& sdma(uint32_t engine) const { return engine == 0 ? sdma0_ : sdma1_; }
  bool has_mc() const { return has_mc_; }
  const McV1& mc() const { return mc_; }
  bool has_smc() const { return has_smc_; }
  const amd_fw::SmcHeader& smc() const { return smc_; }

  // The inputs of the two firmware loads (8.3).
  Smu7Images smu7_images() const;
  Smu8Images smu8_images() const;
  // The jump tables of the CP jump-table buffer (7.4.5: CE, PFP, ME, MEC, and MEC2 on Carrizo) into `out` (at least 5 entries). Returns
  // the count (cp_jump_table_count(chip)), 0 when an image lacks its table or `out` is short.
  uint32_t cp_jump_tables(Chip chip, ArrayView<ConstByteView> out) const;

 private:
  [[nodiscard]] FirmwareSetStatus read(driver::IFirmwareSource& source, const ChipInfo& info, const Variants& variants, Image image,
                                       uint32_t mc_io_debug_up159, ByteBuffer& out, bool* found);
  FirmwareSetStatus fail(FirmwareSetStatus status, StringView name);

  ByteBuffer files_[kImageCount];
  ByteBuffer smc_file_;
  amd_fw::GfxV1 pfp_, me_, ce_, mec_, mec2_;
  RlcV2 rlc_;
  SdmaV1 sdma0_, sdma1_;
  McV1 mc_;
  amd_fw::SmcHeader smc_;
  bool has_mec2_ = false, has_mc_ = false, has_smc_ = false, loaded_ = false;
  amd_fw::FirmwareName failed_;
};

}  // namespace hardware::amd_polaris
