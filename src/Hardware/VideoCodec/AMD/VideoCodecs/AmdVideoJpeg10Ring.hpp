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

// The JPEG 1.0 (Raven) decode ring: its packets and the patch area the ring re-executes on wrap (docs/Hardware/AMD/VideoCodecs.md sections
// 10.8.1, 10.8.4 and VideoCodecs.Sequences.md section 7). JPEG 1.0 names its registers by their absolute dword offset in the GPU's register
// BAR (the VCN 1.0 header's segment-1 registers plus the instance's segment base), not by JPEG-internal offsets. A register outside the
// JPEG block is written through UVD_JRBC_EXTERNAL_REG_BASE: its byte address follows as data, except for byte addresses 0x1F800-0x21FFF
// and 0x1E000-0x1E1FF, which go as 0 followed by a packet header naming the register's dword.
//
// The fence, IB, submission markers and register wait follow the JPEG 1.0 forms, which differ from JPEG 2.0's (10.8.2): the fence waits
// for its own memory write (MEM_RD = fence address, a TYPE2 cond-3 read compared with REF_DATA = sequence) before the dword-0x3fbc write
// and the trap; the IB sets JPEG_VMID = vmid | vmid << 4. These were resolved from the reference driver (status file).
//
// Every function writes through a DwordWriter: a full buffer is reported by the writer's ok(), never by a write outside it.
#pragma once
#include <stdint.h>
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoEngine.hpp"
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoPackets.hpp"

namespace hardware::amd_video {

// The absolute dword offsets the JPEG 1.0 ring names.
struct Jpeg10RingRegs {
  uint32_t external_reg_base = 0, rb_cntl = 0, rb_rptr = 0, mem_rd_low = 0, mem_rd_high = 0, mem_wr_low = 0, mem_wr_high = 0;
  uint32_t ref_data = 0, cond_rd_timer = 0, gpcom_cmd = 0, gpcom_data0 = 0, gpcom_data1 = 0, ib_vmid = 0, jpeg_vmid = 0, ib_low = 0;
  uint32_t ib_high = 0, ib_size = 0, jrbc_status = 0, jpeg_pitch = 0;
};
// From the VCN 1.0 header through `regs` (the instance's segment bases). False when a register lies outside the space or past PACKETJ's
// 18-bit register field.
[[nodiscard]] bool jpeg10_ring_regs(const AmdVideoRegisters& regs, Jpeg10RingRegs* out);

// The patch area: exactly 64 dwords (Sequences 7). `ring_address` is the ring's MC address (MEM_RD target).
inline constexpr uint32_t kJpeg10PatchDwords = 64;
void jpeg10_patch(DwordWriter& w, const Jpeg10RingRegs& r, uint64_t ring_address);

// Register write and wait from the ring, by absolute dword offset (the external-register rule above).
void jpeg10_reg_write(DwordWriter& w, const Jpeg10RingRegs& r, uint32_t reg, uint32_t value);
void jpeg10_reg_wait(DwordWriter& w, const Jpeg10RingRegs& r, uint32_t reg, uint32_t value, uint32_t mask);
// 28 dwords: DATA0/DATA1 = sequence, MEM_WR = address, GPCOM_CMD = 8 and the TYPE4 memory write, the wait for the written value, the
// dword-0x3fbc write and the trap.
inline constexpr uint32_t kJpeg10FenceDwords = 28;
void jpeg10_fence(DwordWriter& w, const Jpeg10RingRegs& r, uint64_t address, uint32_t sequence);
// 22 dwords. IB_VMID = 0 (the ring has a CS checker: the copied IB is fetched in VMID 0), JPEG_VMID = vmid | vmid << 4, the IB address and
// size, the ring address as a harmless read target, then the wait for job done. False (nothing written) for a VMID above 15 or a size
// that does not fit IB_SIZE's 20 bits.
inline constexpr uint32_t kJpeg10IbDwords = 22;
[[nodiscard]] bool jpeg10_ib(DwordWriter& w, const Jpeg10RingRegs& r, uint32_t vmid, uint64_t ib_address, uint32_t dwords,
                             uint64_t ring_address);
// The VM flush of 10.3 in this ring's register write and wait forms (hub registers by absolute dword offset). False for a VMID above 15.
[[nodiscard]] bool vm_flush_jpeg10(DwordWriter& w, const Jpeg10RingRegs& r, const VmHubRegs& hub, uint32_t vmid, uint64_t page_directory);
// EXTERNAL_REG_BASE = 0x68e04 then 0x80010000 (start) or 0x00010000 (end), around every submission.
void jpeg10_submission_start(DwordWriter& w, const Jpeg10RingRegs& r);
void jpeg10_submission_end(DwordWriter& w, const Jpeg10RingRegs& r);
// PACKETJ(UVD_JPEG_PITCH), 0xABADCAFE (18.6); the test then reads UVD_JPEG_PITCH through MMIO.
void jpeg10_ring_test(DwordWriter& w, const Jpeg10RingRegs& r);

}  // namespace hardware::amd_video
