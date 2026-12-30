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

// The PSP firmware load of a Navi 1x chip (Navi1x.md 7.1 step 4 "PSP (loads all firmware)", section 8 "Load paths"; FirmwarePspSmu.md
// 7.2 and 8.6.1): the images of AmdNavi1xFirmware placed in one firmware buffer (GTT on bare metal, VRAM under SR-IOV; each image 4 KiB
// aligned), the loader options of the chip, and amd_fw::AmdFwPspLoader run over them (bootloader stages from `_sos`, the KM ring, LOAD_TOC and
// the TMR, the centralised SMU image first on MP0 11.0.0/5/9, every other image by LOAD_IP_FW in microcode-ID order, AUTOLOAD_RLC after
// RLC_G, the ASD, the HDCP and DTM TAs when the chip has a display).
//
// The class keeps the firmware buffer and the loader (which owns the TMR) between load() and the destructor, so a resume loads the same
// images again into the same TMR; suspend() is the loader's. Every PSP answer is checked by the loader; this class only decides what it is
// given and what the result means for the bring-up.
//
// Things the document leaves open are kept honest rather than guessed:
//   - Memory training (FirmwarePspSmu.md 8.11, GDDR6 dGPUs): Navi1x.md does not place the training data area, so the option stays off and
//     the hook answers NotSupported (an open gap in the status file).
//   - PrepareMp1ForUnload (7.2 step 10) is sent only on MP0 11.0.2/11.0.4, which no Navi 1x chip has: the hook refuses.
//   - The RAS, XGMI, RAP and secure-display TAs are not asked for (Navi 1x has no RAS or XGMI; Navi1x.md names no RAP or secure-display use);
//     HDCP and DTM need no initialisation of their own (8.9: they serve the display driver).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwPspLoad.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xChip.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xFirmware.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xPspFirmware.hpp"

namespace hardware::amd_navi1x {

// The loader options of a Navi 1x chip (FirmwarePspSmu.md 7.2): never an APU on the PSP path (Cyan Skillfish 2's PSP is MP0 11.0.8, a
// discrete-style PSP), no RAS, no XGMI hive, no memory training (see the header comment), HDCP and DTM only when the chip has display pipes.
amd_fw::PspLoadOptions psp_load_options(const ChipInfo& chip, const PspLoadContext& context);

// The firmware unit's PspStatus as this unit tells the outcomes apart (AmdNavi1xPsp.hpp's PspResult).
inline PspResult psp_result_of(amd_fw::PspStatus status) {
  switch (status) {
    case amd_fw::PspStatus::Ok: return PspResult::kOk;
    case amd_fw::PspStatus::Timeout: return PspResult::kTimeout;
    case amd_fw::PspStatus::NoMemory: return PspResult::kNoMemory;
    case amd_fw::PspStatus::NotSupported: return PspResult::kNotSupported;
    case amd_fw::PspStatus::NoRing: return PspResult::kNoRing;
    default: break;
  }
  return PspResult::kFailed;
}

class AmdNavi1xPspLoad final : public IAmdNavi1xPspFirmware, private amd_fw::IPspLoadHooks {
 public:
  // `psp` must have been initialised (AmdNavi1xPsp::create) with `mp0` and the same SR-IOV flag the context gives.
  AmdNavi1xPspLoad(amd_fw::IAmdFwDevice& device, amd_fw::AmdFwPsp& psp, amd_fw::IpVersion mp0)
      : device_(device), psp_(psp), mp0_(mp0), loader_(device, psp, *this) {}
  ~AmdNavi1xPspLoad() override;
  AmdNavi1xPspLoad(const AmdNavi1xPspLoad&) = delete;
  AmdNavi1xPspLoad& operator=(const AmdNavi1xPspLoad&) = delete;

  // Places every image of `firmware` the PSP loads in the firmware buffer (allocated at the first call, kept for a resume; a larger set
  // gets a new buffer) and runs the PSP load. kOk only when the load succeeded and, on bare metal, the SMC (when the set has it), RLC_G and
  // (where the PSP variant autoloads) AUTOLOAD_RLC went through: what the RLC bring-up of 7.6 then waits for.
  [[nodiscard]] PspLoadStatus load(const ChipInfo& chip, const AmdNavi1xFirmware& firmware, const PspLoadContext& context) override;
  // Suspend (FirmwarePspSmu.md 7.2): the TAs, the ASD and the TMR set-up are taken down and the ring stopped; the buffers stay.
  [[nodiscard]] amd_fw::PspStatus suspend() { return loader_.suspend(); }

  // --- IAmdNavi1xPspFirmware
  [[nodiscard]] PspResult suspend_firmware() override { return psp_result_of(suspend()); }
  const char* failed_step() const override { return amd_fw::psp_load_step_name(report_.failed_step); }
  PspResult psp_result() const override { return psp_result_of(psp_status_); }
  uint64_t image_address(amd_fw::UcodeId id) const override {
    return report_.loaded.has(id) ? report_.tmr_address[static_cast<uint32_t>(id)] : 0;
  }

  const amd_fw::PspLoadReport& report() const { return report_; }
  amd_fw::PspStatus psp_status() const { return psp_status_; }
  const amd_fw::GpuBuffer& firmware_buffer() const { return buffer_; }
  uint32_t image_count() const { return count_; }
  const amd_fw::PspUcode& image(uint32_t index) const { return ucodes_[index < count_ ? index : 0]; }
  const amd_fw::AmdFwPspLoader& loader() const { return loader_; }

 private:
  // amd_fw::IPspLoadHooks
  [[nodiscard]] amd_fw::PspStatus train_memory() override;
  [[nodiscard]] bool prepare_mp1_for_unload() override;
  [[nodiscard]] bool ta_started(amd_fw::TaImage ta, uint32_t session, const amd_fw::GpuBuffer& shared) override;

  [[nodiscard]] PspLoadStatus place(const AmdNavi1xFirmware& firmware, bool virtual_function);

  amd_fw::IAmdFwDevice& device_;
  amd_fw::AmdFwPsp& psp_;
  amd_fw::IpVersion mp0_;
  amd_fw::AmdFwPspLoader loader_;
  amd_fw::GpuBuffer buffer_;
  PspImage images_[kMaxPspImages];
  uint32_t offsets_[kMaxPspImages] = {};
  amd_fw::PspUcode ucodes_[kMaxPspImages];
  uint32_t count_ = 0;
  amd_fw::PspLoadReport report_;
  amd_fw::PspStatus psp_status_ = amd_fw::PspStatus::Ok;
};

}  // namespace hardware::amd_navi1x
