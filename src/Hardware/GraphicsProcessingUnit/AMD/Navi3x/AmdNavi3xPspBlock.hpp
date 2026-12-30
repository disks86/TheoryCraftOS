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

// The fourth block of the GC 11 bring-up (Navi3x.md 7.1 step 4, 18 item 5) as amd_core::IAmdBlock for AmdCore's sequencer: the PSP loads
// every firmware image (FirmwarePspSmu.md 7.2), over amd_fw::AmdFwPsp and amd_fw::AmdFwPspLoader.
//
//   - sw_init: the images must be there (PspImages, from AmdNavi3xFirmwareSet); the PSP's variant, registers and four buffers (AmdFwPsp::init, GTT or VRAM
//     through the device); the image plan of AmdNavi3xPspLoad (GC, MES, RLC, IMU, SDMA) plus the SMU image on the discrete chips;
//   - the firmware buffer (AmdgpuCore.md 7.3 step 3, asked for by the platform after every block's software init): one GTT buffer of the
//     plan's size, every image at its 4 KiB place (allocate_buffer());
//   - hw_init (the sequencer's firmware step, 7.3 step 5): the images copied into the buffer and the 7.2 load (bootloader stages from
//     `_sos`, the KM ring, LOAD_TOC and the TMR, the SMU image first on the centralised-PMFW parts, LOAD_IP_FW in microcode-ID order,
//     AUTOLOAD_RLC, the ASD);
//   - suspend: the PSP's suspend (TAs, ASD, TMR, interrupt, ring); resume: the 7.2 load again with `resume`; hw_fini: the suspend
//     sequence (the TMR is given back with the loader at sw_fini); sw_fini: the loader, the PSP and the firmware buffer released;
//   - no clock or power gating belongs to the PSP.
//
// The TAs of step 14 are not started: RAS is off in this unit, and HDCP, DTM, RAP and secure display guard display functions that wait on
// the display unit (H1, status file). The memory training of step 1 is not asked for (status file).
//
// Not thread-safe: the device's bring-up thread runs the block (the PSP serialises its own ring).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreBringUp.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwPspLoad.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xFirmwareSet.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xPspLoad.hpp"
#include "Utility/Optional.hpp"

namespace hardware::amd_navi3x {

enum class PspBlockStatus : uint8_t {
  kOk,
  kNoFirmware,   // the firmware set is not loaded
  kPlan,         // the images do not form a plan (see plan_error)
  kPsp,          // AmdFwPsp::init or a load step failed (see psp_status, report().failed_step)
  kNoMemory,     // the firmware buffer
  kNotReady,     // a stage out of order (hw_init without the firmware buffer, resume without a load)
};
const char* psp_block_status_name(PspBlockStatus status);

// The images the block loads, as AmdNavi3xFirmwareSet parsed them (psp_images()); the views stay valid while the block lives.
struct PspImages {
  const Gc11Firmware* gc = nullptr;              // null: the firmware is not loaded
  const amd_fw::PspContainer* sos = nullptr;     // the `_sos` (or APU `_toc`) container; null without one
  const amd_fw::TaContainer* ta = nullptr;
  ConstByteView asd;
  ConstByteView smu;                             // the PMFW image (UcodeId::Smc); empty on the APUs
};

struct PspBlockConfig {
  const ChipInfo* chip = nullptr;
  IpVersion mp0;
  bool sriov = false;
  bool display_hardware = true;   // the ASD is loaded with display hardware (or below MP0 13.0.10)
};

class AmdNavi3xPspBlock final : public amd_core::IAmdBlock, private amd_fw::IPspLoadHooks {
 public:
  // One more than the GC plan: the SMU image.
  static constexpr uint32_t kMaxImages = kMaxPspImages + 1;

  AmdNavi3xPspBlock(amd_fw::IAmdFwDevice& device, driver::ITimeSource& time, const PspImages& images, const PspBlockConfig& config)
      : device_(device), time_(time), images_(images), config_(config) {}
  ~AmdNavi3xPspBlock() { sw_fini(); }
  AmdNavi3xPspBlock(const AmdNavi3xPspBlock&) = delete;
  AmdNavi3xPspBlock& operator=(const AmdNavi3xPspBlock&) = delete;

  amd_core::BlockGroup group() const override { return amd_core::BlockGroup::kPsp; }
  [[nodiscard]] bool sw_init() override;
  [[nodiscard]] bool hw_init() override;
  [[nodiscard]] bool late_init() override { return true; }   // nothing of 7.2 waits for late init
  void set_clock_gating(bool) override {}                    // the PSP has no clock gating of its own
  void set_power_gating(bool) override {}                    // nor power gating
  [[nodiscard]] bool suspend() override;
  [[nodiscard]] bool resume() override;
  void hw_fini() override;
  void sw_fini() override;

  // The firmware buffer of AmdgpuCore.md 7.3 step 3 (IBringUpPlatform::allocate_firmware_buffer). Needs sw_init.
  [[nodiscard]] bool allocate_buffer();
  void release_buffer();

  bool loaded() const { return loaded_; }
  PspBlockStatus status() const { return status_; }
  PspPlanError plan_error() const { return plan_error_; }
  amd_fw::PspStatus psp_status() const { return psp_status_; }
  const amd_fw::PspLoadReport& report() const { return report_; }
  const PspPlan& plan() const { return plan_; }
  const amd_fw::GpuBuffer& firmware_buffer() const { return buffer_; }
  amd_fw::AmdFwPsp* psp() { return psp_.has_value() ? &psp_.value() : nullptr; }
  uint32_t image_count() const { return ucode_count_; }
  const amd_fw::PspUcode& image(uint32_t i) const { return ucodes_[i < ucode_count_ ? i : 0]; }

 private:
  // --- IPspLoadHooks
  [[nodiscard]] amd_fw::PspStatus train_memory() override;
  [[nodiscard]] bool prepare_mp1_for_unload() override;
  [[nodiscard]] bool ta_started(amd_fw::TaImage ta, uint32_t session, const amd_fw::GpuBuffer& shared) override;

  [[nodiscard]] bool fail(PspBlockStatus status);
  [[nodiscard]] bool load(bool resume);
  [[nodiscard]] bool fill();

  amd_fw::IAmdFwDevice& device_;
  driver::ITimeSource& time_;
  const PspImages& images_;
  const PspBlockConfig& config_;
  Optional<amd_fw::AmdFwPsp> psp_;
  Optional<amd_fw::AmdFwPspLoader> loader_;
  PspPlan plan_;
  uint32_t smu_offset_ = 0;          // the SMU image's place in the buffer (after the plan)
  uint64_t buffer_bytes_ = 0;
  amd_fw::GpuBuffer buffer_;
  amd_fw::PspUcode ucodes_[kMaxImages];
  uint32_t ucode_count_ = 0;
  amd_fw::PspLoadReport report_;
  bool loaded_ = false;
  PspBlockStatus status_ = PspBlockStatus::kOk;
  PspPlanError plan_error_ = PspPlanError::kNone;
  amd_fw::PspStatus psp_status_ = amd_fw::PspStatus::Ok;
};

}  // namespace hardware::amd_navi3x
