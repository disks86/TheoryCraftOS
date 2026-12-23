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

#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xPsp.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwPsp.hpp"

namespace hardware::amd_navi1x {
namespace {

PspResult result_of(amd_fw::PspStatus status) {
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

}  // namespace

const char* psp_result_name(PspResult result) {
  switch (result) {
    case PspResult::kOk: return "ok";
    case PspResult::kTimeout: return "PSP not ready";
    case PspResult::kNoMemory: return "no memory for the PSP";
    case PspResult::kNotSupported: return "not supported by this PSP";
    case PspResult::kNoRing: return "PSP not initialised";
    case PspResult::kFailed: return "PSP refused";
  }
  return "unknown";
}

UniquePointer<AmdNavi1xPsp> AmdNavi1xPsp::create(allocators::IAllocator& allocator, amd_fw::IAmdFwDevice& device, driver::ITimeSource& time,
                                                  amd_fw::IpVersion mp0, bool sriov, PspResult* result) {
  UniquePointer<amd_fw::AmdFwPsp> psp = UniquePointer<amd_fw::AmdFwPsp>::make(allocator, device, time);
  if (!psp) [[unlikely]] {
    *result = PspResult::kNoMemory;
    return UniquePointer<AmdNavi1xPsp>();
  }
  *result = result_of(psp->init(mp0, sriov));
  if (*result != PspResult::kOk) [[unlikely]] return UniquePointer<AmdNavi1xPsp>();
  UniquePointer<AmdNavi1xPsp> holder = UniquePointer<AmdNavi1xPsp>::make(allocator, util::move(psp));
  if (!holder) [[unlikely]] *result = PspResult::kNoMemory;
  return holder;
}

PspResult AmdNavi1xPsp::mode1_reset() { return result_of(psp_->mode1_reset()); }

bool AmdNavi1xPsp::sos_alive() { return psp_->sos_alive(); }

static_assert(AmdNavi1xPspRegisterWrite::kCommandProgReg == static_cast<uint32_t>(amd_fw::PspCommand::ProgReg), "GFX_CMD_ID_PROG_REG");
static_assert(AmdNavi1xPspRegisterWrite::kIdIhRbCntl == static_cast<uint32_t>(amd_fw::PspRegProgId::IhRbCntl) &&
                  AmdNavi1xPspRegisterWrite::kIdIhRbCntlRing1 == static_cast<uint32_t>(amd_fw::PspRegProgId::IhRbCntlRing1) &&
                  AmdNavi1xPspRegisterWrite::kIdIhRbCntlRing2 == static_cast<uint32_t>(amd_fw::PspRegProgId::IhRbCntlRing2) &&
                  AmdNavi1xPspRegisterWrite::kIdMmhubL1TlbCntl == static_cast<uint32_t>(amd_fw::PspRegProgId::MmhubL1TlbCntl) &&
                  AmdNavi1xPspRegisterWrite::kIdLast == static_cast<uint32_t>(amd_fw::PspRegProgId::Last),
              "psp_reg_prog_id");

PspResult AmdNavi1xPspRegisterWrite::program(uint32_t id, uint32_t value) {
  if (id >= kIdLast) [[unlikely]] return PspResult::kFailed;
  // psp_gfx_cmd_reg_prog: reg_value, reg_id (little-endian dwords).
  uint8_t body[8];
  for (uint32_t i = 0; i < 4; ++i) {
    body[i] = static_cast<uint8_t>(value >> (8 * i));
    body[4 + i] = static_cast<uint8_t>(id >> (8 * i));
  }
  return result_of(psp_.submit(amd_fw::PspCommand::ProgReg, ConstByteView(body, sizeof(body))));
}

}  // namespace hardware::amd_navi1x
