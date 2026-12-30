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

// The PSP as a block of the bring-up (docs/Hardware/AMD/Navi2x.md 7.1 step 4, 8, 15.7, 18 item 5; AmdgpuCore.md 7.3 steps 1, 3, 5):
//   software init  the chip's files read, parsed and staged in the firmware buffer (AmdNavi2xPsp::init; the buffer of 7.3 step 3);
//   hardware init  FirmwarePspSmu.md 7.2 (sOS, TMR, every image, the TAs), which the sequencer runs as its firmware step (phase 1 on a
//                  virtual function);
//   suspend        the suspend of 7.2 (TAs, ASD and TMR given back, the ring stopped), not for S0ix (15.7 step 3);
//   resume         7.2 again with the resume flag, not after S0ix;
//   hardware fini  the suspend of 7.2; software fini gives the firmware buffer and the file copies back.
// The PSP has no clock or power gating of its own in 15.3.
//
// Threads: driven by the bring-up's sequencer, one call at a time.
#pragma once
#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xFirmwareBlock.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xPsp.hpp"

namespace hardware::amd_navi2x {

class AmdNavi2xPspBlock final : public IAmdNavi2xPspBlock {
 public:
  // `psp` and `chip` must outlive the block; the request is copied.
  AmdNavi2xPspBlock(AmdNavi2xPsp& psp, const ChipInfo& chip, const PspFirmwareRequest& request)
      : psp_(psp), chip_(chip), request_(request) {}
  AmdNavi2xPspBlock(const AmdNavi2xPspBlock&) = delete;
  AmdNavi2xPspBlock& operator=(const AmdNavi2xPspBlock&) = delete;
  ~AmdNavi2xPspBlock() = default;

  // --- IAmdBlock
  amd_core::BlockGroup group() const override { return amd_core::BlockGroup::kPsp; }
  [[nodiscard]] bool sw_init() override;
  [[nodiscard]] bool hw_init() override { return load(false); }
  [[nodiscard]] bool late_init() override { return true; }
  void set_clock_gating(bool enable) override { (void)enable; }
  void set_power_gating(bool enable) override { (void)enable; }
  [[nodiscard]] bool suspend() override;
  [[nodiscard]] bool resume() override;
  void hw_fini() override;
  void sw_fini() override { psp_.release(); }

  // --- IAmdNavi2xPspBlock
  void set_s0ix(bool s0ix) override { s0ix_ = s0ix; }
  bool loaded() const override { return loaded_; }
  bool smu_image_loaded() const override { return report_.smu_loaded; }
  bool for_virtual_function() const override { return request_.virtual_function; }
  uint64_t vcn_tmr_address(uint32_t instance) const override;
  [[nodiscard]] bool vcn_image(uint32_t* ucode_bytes, uint32_t* ucode_version) const override;
  [[nodiscard]] bool load_vcn_sram(uint32_t instance, uint64_t address, uint32_t bytes) override;
  ConstByteView dmcub_file() const override { return psp_.file_bytes(FwFile::kDmcub); }
  uint32_t psp_version() const override;

  // The last outcome: kOk before anything ran; the loader's report of the last load (or the suspend's status).
  PspFwStatus status() const { return status_; }
  const amd_fw::PspLoadReport& report() const { return report_; }
  AmdNavi2xPsp& psp() { return psp_; }

 private:
  [[nodiscard]] bool load(bool resume);

  AmdNavi2xPsp& psp_;
  const ChipInfo& chip_;
  PspFirmwareRequest request_;
  PspFwStatus status_ = PspFwStatus::kOk;
  amd_fw::PspLoadReport report_;
  bool loaded_ = false;
  bool s0ix_ = false;
};

}  // namespace hardware::amd_navi2x
