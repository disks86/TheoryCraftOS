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

// The PSP of a Navi 1x chip (MP0 11.0.x, the firmware unit's AmdFwPsp) as far as the unit uses it here: created and initialised over the
// unit's IAmdFwDevice, and its mode-1 reset (FirmwarePspSmu.md 8.12), which Navi1x.md 15.1 needs because the Navi 1x SMU has no
// Mode1Reset message.
//
// AmdFwPsp.hpp cannot be included in a file that also includes AmdFwSmuPower.hpp (both define amd_fw::kMode1WaitUs: integration request R2
// in the status file), so this header names the PSP only by a forward declaration and keeps it behind a UniquePointer; only
// AmdNavi1xPsp.cpp includes AmdFwPsp.hpp.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwIdentify.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xIh.hpp"
#include "Allocators/IAllocator.hpp"
#include "Utility/UniquePointer.hpp"

namespace hardware::amd_fw {
class AmdFwPsp;
}

namespace hardware::amd_navi1x {

// The firmware unit's PspStatus, as far as this unit tells the outcomes apart.
enum class PspResult : uint8_t {
  kOk,
  kTimeout,        // the sOS was not ready (C2PMSG_64) or did not answer
  kNoMemory,       // the PSP's buffers could not be allocated
  kNotSupported,   // this MP0 version has no such service, or a register it needs is missing
  kNoRing,         // not initialised
  kFailed,         // any other refusal
};
const char* psp_result_name(PspResult result);

// The mode-1 reset of a PSP (the reset of 15.1 takes this, so a test can count calls without a PSP model).
class IAmdNavi1xPspReset {
 public:
  [[nodiscard]] virtual PspResult mode1_reset() = 0;

 protected:
  constexpr IAmdNavi1xPspReset() = default;
  ~IAmdNavi1xPspReset() = default;
};

class AmdNavi1xPsp final : public IAmdNavi1xPspReset {
 public:
  // Creates the PSP and runs its init(mp0, sriov) (variant, registers, the four buffers). Null when memory ran out or init refused;
  // `result` says which.
  [[nodiscard]] static UniquePointer<AmdNavi1xPsp> create(allocators::IAllocator& allocator, amd_fw::IAmdFwDevice& device,
                                                          driver::ITimeSource& time, amd_fw::IpVersion mp0, bool sriov, PspResult* result);

  explicit AmdNavi1xPsp(UniquePointer<amd_fw::AmdFwPsp> psp) : psp_(util::move(psp)) {}
  AmdNavi1xPsp(const AmdNavi1xPsp&) = delete;
  AmdNavi1xPsp& operator=(const AmdNavi1xPsp&) = delete;

  // FirmwarePspSmu.md 8.12: wait for the sOS, MODE1_RST, 500 ms.
  [[nodiscard]] PspResult mode1_reset() override;
  // Whether the sOS already runs (C2PMSG_81 non-zero, the 15.1 detection seen from the PSP).
  bool sos_alive();
  amd_fw::AmdFwPsp& psp() { return *psp_; }

 private:
  UniquePointer<amd_fw::AmdFwPsp> psp_;
};

// The register-programming command of the PSP (GFX_CMD_ID_PROG_REG, 0xB, through the KM ring; FirmwarePspSmu.Enums.md sections 1
// and 9): what a Navi 12 virtual function uses for the registers its host protects (Navi1x.md 6.8, 14.2; AmdgpuCore.md 6.7 feature bits
// 0 and 3). The command body is two dwords, the value then the register id (psp_gfx_cmd_reg_prog; the document names the command and the
// ids but not the body: see the status file). The PSP's KM ring must exist (ring_create()).
class AmdNavi1xPspRegisterWrite final : public IAmdNavi1xIhProtectedWrite {
 public:
  static constexpr uint32_t kIdIhRbCntl = 0x0, kIdIhRbCntlRing1 = 0x1, kIdIhRbCntlRing2 = 0x2, kIdMmhubL1TlbCntl = 0x19, kIdLast = 0x1A;
  static constexpr uint32_t kCommandProgReg = 0xB;

  explicit AmdNavi1xPspRegisterWrite(amd_fw::AmdFwPsp& psp) : psp_(psp) {}
  AmdNavi1xPspRegisterWrite(const AmdNavi1xPspRegisterWrite&) = delete;
  AmdNavi1xPspRegisterWrite& operator=(const AmdNavi1xPspRegisterWrite&) = delete;

  // One register by its PSP id (below kIdLast; kFailed otherwise, nothing sent).
  [[nodiscard]] PspResult program(uint32_t id, uint32_t value);
  // 14.2: IH_RB_CNTL of ring 0.
  [[nodiscard]] bool write_ih_rb_cntl(uint32_t value) override { return program(kIdIhRbCntl, value) == PspResult::kOk; }
  // AmdgpuCore.md 6.7 feature bit 3: MC_VM_MX_L1_TLB_CNTL (9.3 step 3 on the MMHUB).
  [[nodiscard]] bool write_mmhub_l1_tlb_cntl(uint32_t value) { return program(kIdMmhubL1TlbCntl, value) == PspResult::kOk; }

 private:
  amd_fw::AmdFwPsp& psp_;
};

}  // namespace hardware::amd_navi1x
