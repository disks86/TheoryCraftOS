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

#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoJpeg10Ring.hpp"

namespace hardware::amd_video {

namespace {

namespace v1 = reg::vcn10;

constexpr uint32_t lo32(uint64_t v) { return static_cast<uint32_t>(v); }
constexpr uint32_t hi32(uint64_t v) { return static_cast<uint32_t>(v >> 32); }
constexpr uint32_t kRegField = 0x3FFFF;          // PACKETJ's register field
constexpr uint32_t kCondRdTimer = 0x01400200u;   // the conditional-read timer every JPEG wait programs
constexpr uint32_t kIbSizeMax = 0xFFFFF;         // UVD_JRBC_IB_SIZE: 20 bits of dwords

void jpair(DwordWriter& w, uint32_t reg, uint32_t value) {
  w.put(packetj(reg, 0, pj::kCondAlways, pj::kType0));
  w.put(value);
}

// The register field of a register reached through EXTERNAL_REG_BASE: byte addresses in the two direct ranges go as (0, header naming
// the dword), the others as (byte address, header naming nothing).
bool direct_range(uint32_t byte_address) {
  return (byte_address - 0x1F800u <= 0x21FFFu - 0x1F800u) | (byte_address - 0x1E000u <= 0x1E1FFu - 0x1E000u);
}
void external(DwordWriter& w, const Jpeg10RingRegs& r, uint32_t reg, uint32_t type, uint32_t value) {
  const uint32_t byte_address = reg << 2;
  w.put(packetj(r.external_reg_base, 0, pj::kCondAlways, pj::kType0));
  if (direct_range(byte_address)) {
    w.put(0);
    w.put(packetj(byte_address >> 2, 0, pj::kCondAlways, type));
  } else {
    w.put(byte_address);
    w.put(packetj(0, 0, pj::kCondAlways, type));
  }
  w.put(value);
}

void submission_marker(DwordWriter& w, const Jpeg10RingRegs& r, uint32_t value) {
  jpair(w, r.external_reg_base, 0x68e04);
  jpair(w, 0, value);
}

}  // namespace

bool jpeg10_ring_regs(const AmdVideoRegisters& regs, Jpeg10RingRegs* out) {
  Jpeg10RingRegs r;
  struct Item {
    reg::Reg reg;
    uint32_t* field;
  };
  const Item items[] = {
      {v1::kUvdJrbcExternalRegBase, &r.external_reg_base}, {v1::kUvdJrbcRbCntl, &r.rb_cntl},
      {v1::kUvdJrbcRbRptr, &r.rb_rptr},                     {v1::kUvdLmiJrbcRbMemRd64bitBarLow, &r.mem_rd_low},
      {v1::kUvdLmiJrbcRbMemRd64bitBarHigh, &r.mem_rd_high}, {v1::kUvdLmiJrbcRbMemWr64bitBarLow, &r.mem_wr_low},
      {v1::kUvdLmiJrbcRbMemWr64bitBarHigh, &r.mem_wr_high}, {v1::kUvdJrbcRbRefData, &r.ref_data},
      {v1::kUvdJrbcRbCondRdTimer, &r.cond_rd_timer},        {v1::kUvdJpegGpcomCmd, &r.gpcom_cmd},
      {v1::kUvdJpegGpcomData0, &r.gpcom_data0},             {v1::kUvdJpegGpcomData1, &r.gpcom_data1},
      {v1::kUvdLmiJrbcIbVmid, &r.ib_vmid},                  {v1::kUvdLmiJpegVmid, &r.jpeg_vmid},
      {v1::kUvdLmiJrbcIb64bitBarLow, &r.ib_low},            {v1::kUvdLmiJrbcIb64bitBarHigh, &r.ib_high},
      {v1::kUvdJrbcIbSize, &r.ib_size},                     {v1::kUvdJrbcStatus, &r.jrbc_status},
      {v1::kUvdJpegPitch, &r.jpeg_pitch},
  };
  for (const Item& item : items) {
    uint64_t byte = 0;
    if (!regs.byte_offset(item.reg, &byte) || (byte >> 2) > kRegField) [[unlikely]] return false;
    *item.field = static_cast<uint32_t>(byte >> 2);
  }
  *out = r;
  return true;
}

void jpeg10_reg_write(DwordWriter& w, const Jpeg10RingRegs& r, uint32_t reg, uint32_t value) { external(w, r, reg, pj::kType0, value); }

void jpeg10_reg_wait(DwordWriter& w, const Jpeg10RingRegs& r, uint32_t reg, uint32_t value, uint32_t mask) {
  jpair(w, r.cond_rd_timer, kCondRdTimer);
  jpair(w, r.ref_data, value);
  external(w, r, reg, pj::kType3, mask);
}

bool vm_flush_jpeg10(DwordWriter& w, const Jpeg10RingRegs& r, const VmHubRegs& hub, uint32_t vmid, uint64_t page_directory) {
  if (vmid > 15) [[unlikely]] return false;
  vm_flush_sequence(
      hub, vmid, page_directory, [&](uint32_t reg, uint32_t value) { jpeg10_reg_write(w, r, reg, value); },
      [&](uint32_t reg, uint32_t value, uint32_t mask) { jpeg10_reg_wait(w, r, reg, value, mask); });
  return w.ok();
}

void jpeg10_patch(DwordWriter& w, const Jpeg10RingRegs& r, uint64_t ring_address) {
  jpeg10_reg_write(w, r, r.mem_rd_low, lo32(ring_address));    // 1-2
  jpeg10_reg_write(w, r, r.mem_rd_high, hi32(ring_address));
  for (int i = 0; i < 3; ++i) {                                // 3-5: three memory reads
    w.put(packetj(0, 0, pj::kCondAlways, pj::kType2));
    w.put(0);
  }
  jpeg10_reg_write(w, r, r.rb_cntl, 0x13);                     // 6: no fetch, rptr writable
  jpeg10_reg_write(w, r, r.ref_data, 1);                       // 7
  jpeg10_reg_wait(w, r, r.rb_cntl, 1, 1);                      // 8: the conditional read of RB_CNTL
  for (int i = 0; i < 13; ++i) {                               // 9-21
    w.put(pj::kNop);
    w.put(0);
  }
  jpeg10_reg_write(w, r, r.rb_rptr, 0);                        // 22
  jpeg10_reg_write(w, r, r.rb_cntl, 0x12);                     // 23: fetch again
}

void jpeg10_fence(DwordWriter& w, const Jpeg10RingRegs& r, uint64_t address, uint32_t sequence) {
  jpair(w, r.gpcom_data0, sequence);
  jpair(w, r.gpcom_data1, sequence);
  jpair(w, r.mem_wr_low, lo32(address));
  jpair(w, r.mem_wr_high, hi32(address));
  jpair(w, r.gpcom_cmd, 0x8);
  w.put(packetj(r.gpcom_cmd, 0, pj::kCondAlways, pj::kType4));   // perform the memory write
  w.put(0);
  jpair(w, r.cond_rd_timer, kCondRdTimer);                       // wait until the fence reads back
  jpair(w, r.ref_data, sequence);
  jpair(w, r.mem_rd_low, lo32(address));
  jpair(w, r.mem_rd_high, hi32(address));
  w.put(packetj(0, 0, pj::kCondReadCompare, pj::kType2));
  w.put(0xFFFFFFFFu);
  jpair(w, r.external_reg_base, 0x3fbc);                         // dword 0x3fbc: unnamed (document 10.8.2; status file)
  jpair(w, 0, 0x1);
  w.put(packetj(0, 0, pj::kCondAlways, pj::kType7));             // trap
  w.put(0);
}

bool jpeg10_ib(DwordWriter& w, const Jpeg10RingRegs& r, uint32_t vmid, uint64_t ib_address, uint32_t dwords, uint64_t ring_address) {
  if (vmid > 15 || dwords > kIbSizeMax) [[unlikely]] return false;
  jpair(w, r.ib_vmid, 0);
  jpair(w, r.jpeg_vmid, vmid | (vmid << 4));
  jpair(w, r.ib_low, lo32(ib_address));
  jpair(w, r.ib_high, hi32(ib_address));
  jpair(w, r.ib_size, dwords);
  jpair(w, r.mem_rd_low, lo32(ring_address));
  jpair(w, r.mem_rd_high, hi32(ring_address));
  w.put(packetj(0, 0, pj::kCondAlways, pj::kType2));
  w.put(0);
  jpair(w, r.cond_rd_timer, kCondRdTimer);
  jpair(w, r.ref_data, 0x2);
  w.put(packetj(r.jrbc_status, 0, pj::kCondReadCompare, pj::kType3));   // wait for job done
  w.put(0x2);
  return true;
}

void jpeg10_submission_start(DwordWriter& w, const Jpeg10RingRegs& r) { submission_marker(w, r, 0x80010000u); }
void jpeg10_submission_end(DwordWriter& w, const Jpeg10RingRegs& r) { submission_marker(w, r, 0x00010000u); }

void jpeg10_ring_test(DwordWriter& w, const Jpeg10RingRegs& r) { jpair(w, r.jpeg_pitch, kJpegRingTestValue); }

}  // namespace hardware::amd_video
