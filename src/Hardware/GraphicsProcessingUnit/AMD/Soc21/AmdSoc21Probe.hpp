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

#pragma once
#include <stdint.h>
#include "Hardware/VideoCodec/AMD/AmdIpDiscovery.hpp"
#include "Hardware/VideoCodec/AMD/AmdVcn1.hpp"

namespace hardware {

// What the firmware left running on a SOC21 Radeon (RDNA 3 and 3.5: graphics 11.x, PSP 13/14, SMU 13/14), read without writing anything: the state the
// driver's bring-up starts from. Every register is found as the amdgpu driver finds it: the block's base from the IP discovery table plus the register's
// offset from AMD's register headers (gc_11_5_0, mp_14_0_2, mmhub_3_3_0, osssys_6_1_0), in dwords of the register BAR (BAR 5).
struct AmdSoc21Register {
  bool read = false;    // false: the block is not in the table, or the register lies outside the mapped BAR
  uint32_t value = 0;
};

struct AmdSoc21State {
  bool valid = false;   // the table had the blocks and at least one register was read
  AmdIpVersion gc, psp, smu, sdma, ih, mmhub, dcn, nbio;
  // PSP (MP0): the trusted OS's mailbox. C2PMSG_64 bit 31: the trusted OS answers ring commands (MBOX_TOS_READY_FLAG); C2PMSG_81: the trusted OS's
  // version (non-zero once it runs); C2PMSG_35 bit 31: the bootloader takes commands.
  AmdSoc21Register psp_c2pmsg_64, psp_c2pmsg_81, psp_c2pmsg_35;
  // SMU (MP1): C2PMSG_90 is the answer to the last message (1 = OK).
  AmdSoc21Register smu_c2pmsg_90;
  // The memory hub's view of video memory (MMMC_VM_FB_LOCATION_BASE/TOP in 16 MiB units, FB_OFFSET: where it is in system memory, also 16 MiB units).
  AmdSoc21Register fb_location_base, fb_location_top, fb_offset, agp_base, agp_bottom, agp_top;
  // Graphics: GRBM_STATUS (bit 31 GUI_ACTIVE), CP_STAT, CP_ME_CNTL (bits 24/26/28: PFP/ME/CE halted), MEC and MES control (bit 30: halted),
  // RLC_CNTL (bit 0: the RLC runs), RLC_STAT, the IMU's core control.
  AmdSoc21Register grbm_status, grbm_status2, cp_stat, cp_me_cntl, cp_mec_rs64_cntl, cp_mes_cntl, rlc_cntl, rlc_stat, imu_core_ctrl;
  // SDMA 0: SDMA0_F32_CNTL (bit 0: halted), the first queue's ring control (bit 0: enabled).
  AmdSoc21Register sdma0_f32_cntl, sdma0_queue0_rb_cntl;
  // Interrupt handler: IH_RB_CNTL (bit 0: the ring is enabled).
  AmdSoc21Register ih_rb_cntl;
};

// Reads the state; `bar_dwords` is the size of the mapped register BAR in dwords (registers past it are not read).
AmdSoc21State amd_soc21_probe(const AmdIpDiscoveryInfo& discovery, IVcnRegisters& registers, uint64_t bar_dwords);

}  // namespace hardware
