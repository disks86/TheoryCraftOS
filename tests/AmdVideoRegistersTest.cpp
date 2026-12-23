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

// Host test of the generated register header of the AMD video unit (src/Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoRegisters.hpp)
// against values read by hand from docs/Hardware/AMD/VideoCodecs.Registers.md and VideoCodecs.md, so that a generator change that drops or
// shifts entries is caught.
#include <stdio.h>
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoRegisters.hpp"

using namespace hardware::amd_video;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

int main() {
  // SI/CIK/VI: MMIO dwords, no segment.
  CHECK(reg::uvd31::kUvdStatus.dword == 0x3DAF && reg::uvd31::kUvdStatus.segment == 0);
  CHECK(reg::uvd31::kUvdStatus_RbcBusy.shift == 0 && reg::uvd31::kUvdStatus_RbcBusy.bits == 1);
  CHECK(reg::uvd31::kUvdStatus_VcpuReport.shift == 1 && reg::uvd31::kUvdStatus_VcpuReport.bits == 7);
  CHECK(reg::uvd31::kUvdLmiExt40Addr.dword == 0x3D26);
  CHECK(reg::uvd31::kUvdLmiExt40Addr_Addr.shift == 0 && reg::uvd31::kUvdLmiExt40Addr_Addr.bits == 8);
  CHECK(reg::uvd31::kUvdLmiExt40Addr_Index.shift == 16 && reg::uvd31::kUvdLmiExt40Addr_Index.bits == 5);
  CHECK(reg::uvd31::kUvdLmiExt40Addr_WriteAddr.shift == 31 && reg::uvd31::kUvdLmiExt40Addr_WriteAddr.bits == 1);
  CHECK(reg::uvd31::kUvdGpcomVcpuCmd.dword == 0x3BC3 && reg::uvd31::kUvdGpcomVcpuCmd.dword * 4 == 0xEF0C);   // 10.4: byte 0xEF0C
  CHECK(reg::uvd31::kUvdLmiCacheCtrl.indirect && reg::uvd31::kUvdLmiCacheCtrl.dword == 0x9B);
  CHECK(reg::uvd31::kUvdCgcCtrl2.indirect && reg::uvd31::kUvdCgcCtrl2.dword == 0xC1);
  CHECK(reg::uvd31::kUvdCgcCtrl_ClkOffDelay.shift == 6 && reg::uvd31::kUvdCgcCtrl_ClkOffDelay.bits == 5);
  CHECK(reg::uvd42::kUvdPgfsmConfig.dword == 0x38F8);
  CHECK(reg::uvd50::kUvdPowerStatus.dword == 0x38C4);
  CHECK(reg::uvd60::kUvdPowerStatus_UvdPgEn.shift == 8);
  CHECK(reg::vce10::kVceStatus.dword == 0x8001);
  CHECK(reg::vce20::kVceStatus_JobBusy.shift == 0 && reg::vce20::kVceStatus_JobBusy.bits == 1);
  CHECK(reg::vce30::kVceStatus_VceInstanceId.shift == 24 && reg::vce30::kVceStatus_VceInstanceId.bits == 2);
  // SOC15: dword offset plus segment.
  CHECK(reg::uvd70::kUvdPowerStatus.dword == 0x00C4 && reg::uvd70::kUvdPowerStatus.segment == 1);
  CHECK(reg::uvd70::kUvdStatus.dword == 0x05AF && reg::uvd70::kUvdStatus.segment == 1);
  CHECK(reg::vcn10::kUvdScratch9.dword == 0x00DD && reg::vcn10::kUvdScratch9.segment == 1);
  CHECK(reg::vcn20::kUvdStatus.dword == 0x026F);
  CHECK(reg::vcn25::kUvdStatus.dword == 0x0080 && reg::vcn30::kUvdStatus.dword == 0x0080);
  CHECK(reg::vcn40::kUvdStatus.dword == 0x0143 && reg::vcn405::kUvdStatus.dword == 0x0143);
  CHECK(reg::vcn50::kUvdStatus.dword == 0x0183);
  // MMSCH VF registers (section 7.10): VCN 2.5 segment 0 at 0x000B..0x0013, VCN 4.0 segment 1 at 0x054B..0x0553.
  CHECK(reg::vcn25::kMmschVfVmid.dword == 0x000B && reg::vcn25::kMmschVfVmid.segment == 0);
  CHECK(reg::vcn25::kMmschVfMailboxResp.dword == 0x0013);
  CHECK(reg::vcn40::kMmschVfMailboxHost.dword == 0x0552 && reg::vcn40::kMmschVfMailboxHost.segment == 1);
  CHECK(reg::vcn40::kMmschVfCtxAddrLo.dword == 0x054C);
  // Driver-local constants.
  CHECK(reg::local::amdgpu_vcn::kVcnDecKmdCmd == 0x80000000u);
  CHECK(reg::local::amdgpu_vcn::kVcnBlockQueueDisableMask == 0xC0);
  CHECK(reg::local::amdgpu_jpeg::kJpegRegRangeStart == 0x4000 && reg::local::amdgpu_jpeg::kJpegRegRangeEnd == 0x41C2);
  CHECK(reg::local::amdgpu_jpeg::kJpegAtomicRangeStart == 0x4120 && reg::local::amdgpu_jpeg::kJpegAtomicRangeEnd == 0x412A);
  CHECK(reg::local::jpeg_v2_0::kUvdJrbcExternalRegInternalOffset == 0x1BFFF);
  CHECK(reg::local::jpeg_v2_0::kJrbcDecExternalRegWriteAddr == 0x18000);
  CHECK(reg::local::jpeg_v2_0::kUvdJpegPitchInternalOffset == 0x401F);
  CHECK(reg::local::jpeg_v4_0_3::kUvdJpegGpcomCmdInternalOffset == 0x404D);
  CHECK(reg::local::vcn_v2_5::kUvdGpcomVcpuCmdInternalOffset == 0x0F && reg::local::vcn_v2_5::kUvdNoOpInternalOffset == 0x29);
  CHECK(reg::local::vcn_v2_0::kUvdContextIdInternalOffset == 0x1FD && reg::local::vcn_v2_0::kUvdNoOpInternalOffset == 0x53F);
  CHECK(reg::local::vcn_v1_0::kUvdRegXxMask10 == 0x5AC && reg::local::vcn_v1_0::kUvdRbcXxIbRegCheck10 == 0x5AB);
  CHECK(reg::local::vce_v3_0::kGrbmGfxIndexDefault == 0xE0000000u);
  CHECK(reg::local::vcn_v5_0_1::kVcnRrmtCntl == 0x940);
  CHECK(reg::local::mmsch_v2_0::kMmschVfMailboxHost == 0x12);
  // Every header made it (18 tables), and the totals the generator printed.
  CHECK(reg::kTotalRegisters > 1000 && reg::kTotalFields > 5000);
  CHECK(reg::uvd31::kRegisterCount == 51);   // "Register count in header: 70; listed: 51"
  if (g_failed == 0) printf("AmdVideoRegistersTest: all passed\n");
  return g_failed == 0 ? 0 : 1;
}
