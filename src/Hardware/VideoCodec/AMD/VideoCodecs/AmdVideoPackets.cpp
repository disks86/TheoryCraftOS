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
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoPackets.hpp"
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoRegisters.hpp"

namespace hardware::amd_video {
namespace {

void reg_pair(DwordWriter& w, uint32_t reg, uint32_t value) {
  w.put(packet0(reg));
  w.put(value);
}
uint32_t lo32(uint64_t value) { return static_cast<uint32_t>(value); }
uint32_t hi32(uint64_t value) { return static_cast<uint32_t>(value >> 32); }
void jpair(DwordWriter& w, uint32_t reg, uint32_t value) {
  w.put(packetj(reg, 0, pj::kCondAlways, pj::kType0));
  w.put(value);
}
void jnop(DwordWriter& w) {
  w.put(pj::kNop);
  w.put(0);
}
uint32_t gpcom(const DecodeRingRegs& r, DecodeCommand command) {
  uint32_t value = 0;
  (void)gpcom_value(r, command, &value);   // every caller passes a command that exists for the ring
  return value;
}

}  // namespace

bool decode_ring_regs(UvdModel uvd, uint32_t base1, DecodeRingRegs* out) {
  DecodeRingRegs r;
  switch (uvd) {
    case UvdModel::Uvd31:
    case UvdModel::Uvd42: {
      namespace u = reg::uvd42;
      static_assert(reg::uvd31::kUvdGpcomVcpuCmd.dword == u::kUvdGpcomVcpuCmd.dword && reg::uvd31::kUvdRbcIbBase.dword == u::kUvdRbcIbBase.dword &&
                    reg::uvd31::kUvdRbcIbSize.dword == u::kUvdRbcIbSize.dword && reg::uvd31::kUvdContextId.dword == u::kUvdContextId.dword &&
                    reg::uvd31::kUvdNoOp.dword == u::kUvdNoOp.dword && reg::uvd31::kUvdGpcomVcpuData1.dword == u::kUvdGpcomVcpuData1.dword);
      r = DecodeRingRegs{u::kUvdGpcomVcpuCmd.dword, u::kUvdGpcomVcpuData0.dword, u::kUvdGpcomVcpuData1.dword, u::kUvdContextId.dword,
                         u::kUvdNoOp.dword,         0,                          0,                          u::kUvdRbcIbBase.dword,
                         0,                         u::kUvdRbcIbSize.dword,     false,                      false,
                         true};
      break;
    }
    case UvdModel::Uvd50:
      r = DecodeRingRegs{reg::uvd50::kUvdGpcomVcpuCmd.dword, reg::uvd50::kUvdGpcomVcpuData0.dword, reg::uvd50::kUvdGpcomVcpuData1.dword,
                         reg::uvd50::kUvdContextId.dword, reg::uvd50::kUvdNoOp.dword, 0, 0, reg::uvd50::kUvdLmiRbcIb64bitBarLow.dword,
                         reg::uvd50::kUvdLmiRbcIb64bitBarHigh.dword, reg::uvd50::kUvdRbcIbSize.dword, false, false};
      break;
    case UvdModel::Uvd60:
      r = DecodeRingRegs{reg::uvd60::kUvdGpcomVcpuCmd.dword, reg::uvd60::kUvdGpcomVcpuData0.dword, reg::uvd60::kUvdGpcomVcpuData1.dword,
                         reg::uvd60::kUvdContextId.dword, reg::uvd60::kUvdNoOp.dword, reg::uvd60::kUvdGpScratch8.dword,
                         reg::uvd60::kUvdLmiRbcIbVmid.dword, reg::uvd60::kUvdLmiRbcIb64bitBarLow.dword,
                         reg::uvd60::kUvdLmiRbcIb64bitBarHigh.dword, reg::uvd60::kUvdRbcIbSize.dword, true, false};
      break;
    case UvdModel::Uvd70:
      r = DecodeRingRegs{base1 + reg::uvd70::kUvdGpcomVcpuCmd.dword,          base1 + reg::uvd70::kUvdGpcomVcpuData0.dword,
                         base1 + reg::uvd70::kUvdGpcomVcpuData1.dword,        base1 + reg::uvd70::kUvdContextId.dword,
                         base1 + reg::uvd70::kUvdNoOp.dword,                  base1 + reg::uvd70::kUvdGpScratch8.dword,
                         base1 + reg::uvd70::kUvdLmiRbcIbVmid.dword,          base1 + reg::uvd70::kUvdLmiRbcIb64bitBarLow.dword,
                         base1 + reg::uvd70::kUvdLmiRbcIb64bitBarHigh.dword,  base1 + reg::uvd70::kUvdRbcIbSize.dword,
                         true,                                                false};
      break;
    default: return false;
  }
  *out = r;
  return true;
}

bool decode_ring_regs(VcnModel vcn, uint32_t base1, DecodeRingRegs* out) {
  DecodeRingRegs r;
  switch (vcn) {
    case VcnModel::Vcn10:
      r = DecodeRingRegs{base1 + reg::vcn10::kUvdGpcomVcpuCmd.dword,         base1 + reg::vcn10::kUvdGpcomVcpuData0.dword,
                         base1 + reg::vcn10::kUvdGpcomVcpuData1.dword,       base1 + reg::vcn10::kUvdContextId.dword,
                         base1 + reg::vcn10::kUvdNoOp.dword,                 base1 + reg::vcn10::kUvdGpScratch8.dword,
                         base1 + reg::vcn10::kUvdLmiRbcIbVmid.dword,         base1 + reg::vcn10::kUvdLmiRbcIb64bitBarLow.dword,
                         base1 + reg::vcn10::kUvdLmiRbcIb64bitBarHigh.dword, base1 + reg::vcn10::kUvdRbcIbSize.dword,
                         true,                                               true};
      r.kmd_command = false;   // vcn_v1_0: VCN_DEC_CMD_* << 1 without VCN_DEC_KMD_CMD
      break;
    case VcnModel::Vcn20: {
      namespace l = reg::local::vcn_v2_0;
      r = DecodeRingRegs{l::kUvdGpcomVcpuCmdInternalOffset,        l::kUvdGpcomVcpuData0InternalOffset,
                         l::kUvdGpcomVcpuData1InternalOffset,      l::kUvdContextIdInternalOffset,
                         l::kUvdNoOpInternalOffset,                l::kUvdGpScratch8InternalOffset,
                         l::kUvdLmiRbcIbVmidInternalOffset,        l::kUvdLmiRbcIb64bitBarLowInternalOffset,
                         l::kUvdLmiRbcIb64bitBarHighInternalOffset, l::kUvdRbcIbSizeInternalOffset,
                         true,                                     true};
      break;
    }
    case VcnModel::Vcn25:
    case VcnModel::Vcn30: {
      namespace l = reg::local::vcn_v2_5;
      static_assert(l::kUvdGpcomVcpuCmdInternalOffset == reg::local::vcn_v3_0::kUvdGpcomVcpuCmdInternalOffset);
      static_assert(l::kUvdRbcIbSizeInternalOffset == reg::local::vcn_v3_0::kUvdRbcIbSizeInternalOffset);
      r = DecodeRingRegs{l::kUvdGpcomVcpuCmdInternalOffset,        l::kUvdGpcomVcpuData0InternalOffset,
                         l::kUvdGpcomVcpuData1InternalOffset,      l::kUvdContextIdInternalOffset,
                         l::kUvdNoOpInternalOffset,                l::kUvdGpScratch8InternalOffset,
                         l::kUvdLmiRbcIbVmidInternalOffset,        l::kUvdLmiRbcIb64bitBarLowInternalOffset,
                         l::kUvdLmiRbcIb64bitBarHighInternalOffset, l::kUvdRbcIbSizeInternalOffset,
                         true,                                     true};
      break;
    }
    default: return false;   // VCN 4+ have no decode ring
  }
  *out = r;
  return true;
}

bool gpcom_value(bool vcn, DecodeCommand command, uint32_t* out) {
  constexpr uint32_t kUvd[] = {0x0, 0x2, 0x8, 0xC};
  constexpr uint32_t kVcn[] = {0x0, 0x1, 0x4, 0x6, 0xA, 0xB};
  const uint32_t index = static_cast<uint32_t>(command);
  if (vcn) {
    *out = kVcnDecKmdCmd | (kVcn[index] << 1);
    return true;
  }
  if (index >= sizeof(kUvd) / sizeof(kUvd[0])) [[unlikely]] return false;
  *out = kUvd[index];
  return true;
}

bool gpcom_value(const DecodeRingRegs& r, DecodeCommand command, uint32_t* out) {
  uint32_t value = 0;
  if (!gpcom_value(r.vcn_commands, command, &value)) [[unlikely]] return false;
  *out = r.vcn_commands && !r.kmd_command ? value & ~kVcnDecKmdCmd : value;
  return true;
}

void decode_begin(DwordWriter& w, const DecodeRingRegs& r) {
  if (!r.vcn_commands) return;
  reg_pair(w, r.data0, 0);
  reg_pair(w, r.cmd, gpcom(r, DecodeCommand::PacketStart));
}

void decode_end(DwordWriter& w, const DecodeRingRegs& r) {
  if (!r.vcn_commands) return;
  reg_pair(w, r.cmd, gpcom(r, DecodeCommand::PacketEnd));
}

bool decode_ib(DwordWriter& w, const DecodeRingRegs& r, uint32_t vmid, uint64_t address, uint32_t dwords) {
  if (r.ib_base32) {
    if ((address & 63) != 0 || hi32(address) != 0) [[unlikely]] return false;
    reg_pair(w, r.ib_low, lo32(address));
    reg_pair(w, r.ib_size, dwords);
    return true;
  }
  if (r.has_ib_vmid) reg_pair(w, r.ib_vmid, vmid);
  reg_pair(w, r.ib_low, lo32(address));
  reg_pair(w, r.ib_high, hi32(address));
  reg_pair(w, r.ib_size, dwords);
  return true;
}

bool decode_fence(DwordWriter& w, const DecodeRingRegs& r, uint64_t address, uint32_t sequence) {
  if (address >= (uint64_t{1} << 40) || (address & 3) != 0) [[unlikely]] return false;
  reg_pair(w, r.context_id, sequence);
  reg_pair(w, r.data0, lo32(address));
  reg_pair(w, r.data1, hi32(address) & 0xFF);
  reg_pair(w, r.cmd, gpcom(r, DecodeCommand::Fence));
  reg_pair(w, r.data0, 0);
  reg_pair(w, r.data1, 0);
  reg_pair(w, r.cmd, gpcom(r, DecodeCommand::Trap));
  return true;
}

void decode_reg_write(DwordWriter& w, const DecodeRingRegs& r, uint32_t reg, uint32_t value) {
  reg_pair(w, r.data0, reg << 2);
  reg_pair(w, r.data1, value);
  reg_pair(w, r.cmd, gpcom(r, DecodeCommand::WriteReg));
}

bool decode_reg_wait(DwordWriter& w, const DecodeRingRegs& r, uint32_t reg, uint32_t value, uint32_t mask) {
  if (r.gp_scratch8 == 0) [[unlikely]] return false;   // UVD 5.0: no GP_SCRATCH8 in its register table
  reg_pair(w, r.data0, reg << 2);
  reg_pair(w, r.data1, value);
  reg_pair(w, r.gp_scratch8, mask);
  reg_pair(w, r.cmd, gpcom(r, DecodeCommand::RegWait));
  return true;
}

void vce_ib(DwordWriter& w, uint64_t address, uint32_t dwords) {
  w.put(enc::kIb);
  w.put(lo32(address));
  w.put(hi32(address));
  w.put(dwords);
}

void vce_ib_vm(DwordWriter& w, uint32_t vmid, uint64_t address, uint32_t dwords) {
  w.put(enc::kIbVm);
  w.put(vmid);
  w.put(lo32(address));
  w.put(hi32(address));
  w.put(dwords);
}

void vcn_enc_ib(DwordWriter& w, uint32_t vmid, uint64_t address, uint32_t dwords) {
  w.put(enc::kIb);
  w.put(vmid);
  w.put(lo32(address));
  w.put(hi32(address));
  w.put(dwords);
}

void enc_fence(DwordWriter& w, uint64_t address, uint32_t sequence, bool vce_end) {
  w.put(enc::kFence);
  w.put(lo32(address));
  w.put(hi32(address));
  w.put(sequence);
  w.put(enc::kTrap);
  if (vce_end) w.put(enc::kEnd);
}

void enc_reg_write(DwordWriter& w, bool vce4, uint32_t reg, uint32_t value) {
  w.put(vce4 ? enc::kVce4RegWrite : enc::kVcnRegWrite);
  w.put(reg << 2);
  w.put(value);
}

void enc_reg_wait(DwordWriter& w, bool vce4, uint32_t reg, uint32_t mask, uint32_t value) {
  w.put(vce4 ? enc::kVce4RegWait : enc::kVcnRegWait);
  w.put(reg << 2);
  w.put(mask);
  w.put(value);
}

void enc_update_ptb(DwordWriter& w, uint32_t vmid, uint64_t page_directory) {
  w.put(enc::kUpdatePtb);
  w.put(vmid);
  w.put(static_cast<uint32_t>(page_directory >> 12));
}

void enc_flush_tlb(DwordWriter& w, uint32_t vmid) {
  w.put(enc::kFlushTlb);
  w.put(vmid);
}

bool vm_flush_decode(DwordWriter& w, const DecodeRingRegs& r, const VmHubRegs& hub, uint32_t vmid, uint64_t page_directory) {
  if (vmid > 15 || r.gp_scratch8 == 0) [[unlikely]] return false;
  bool ok = true;
  vm_flush_sequence(
      hub, vmid, page_directory, [&](uint32_t reg, uint32_t value) { decode_reg_write(w, r, reg, value); },
      [&](uint32_t reg, uint32_t value, uint32_t mask) { ok &= decode_reg_wait(w, r, reg, value, mask); });
  return ok && w.ok();
}

bool vm_flush_encode(DwordWriter& w, bool vce4, const VmHubRegs& hub, uint32_t vmid, uint64_t page_directory) {
  if (vmid > 15) [[unlikely]] return false;
  vm_flush_sequence(
      hub, vmid, page_directory, [&](uint32_t reg, uint32_t value) { enc_reg_write(w, vce4, reg, value); },
      [&](uint32_t reg, uint32_t value, uint32_t mask) { enc_reg_wait(w, vce4, reg, mask, value); });
  return w.ok();
}

bool vm_flush_jpeg(DwordWriter& w, const JpegRingRegs& r, const VmHubRegs& hub, uint32_t vmid, uint64_t page_directory) {
  if (vmid > 15 || r.external_reg == 0) [[unlikely]] return false;
  vm_flush_sequence(
      hub, vmid, page_directory, [&](uint32_t reg, uint32_t value) { jpeg_reg_write(w, r, reg, value); },
      [&](uint32_t reg, uint32_t value, uint32_t mask) { jpeg_reg_wait(w, r, reg, value, mask); });
  return w.ok();
}

bool vm_flush_ptb(DwordWriter& w, uint32_t vmid, uint64_t page_directory) {
  if (vmid > 15) [[unlikely]] return false;
  enc_update_ptb(w, vmid, page_directory);
  enc_flush_tlb(w, vmid);
  return w.ok();
}

bool jpeg_ring_regs(JpegModel model, JpegRingRegs* out) {
  JpegRingRegs r;
  switch (model) {
    case JpegModel::Jpeg20:
    case JpegModel::Jpeg25:
    case JpegModel::Jpeg30:
    case JpegModel::Jpeg40:
    case JpegModel::Jpeg405: {
      namespace l = reg::local::jpeg_v2_0;
      r.external_reg = l::kUvdJrbcExternalRegInternalOffset, r.external_write = l::kJrbcDecExternalRegWriteAddr;
      r.gpcom_cmd = l::kUvdJpegGpcomCmdInternalOffset, r.gpcom_data0 = l::kUvdJpegGpcomData0InternalOffset;
      r.gpcom_data1 = l::kUvdJpegGpcomData1InternalOffset, r.mem_wr_low = l::kUvdLmiJrbcRbMemWr64bitBarLowInternalOffset;
      r.mem_wr_high = l::kUvdLmiJrbcRbMemWr64bitBarHighInternalOffset, r.ib_vmid = l::kUvdLmiJrbcIbVmidInternalOffset;
      r.jpeg_vmid = l::kUvdLmiJpegVmidInternalOffset, r.ib_low = l::kUvdLmiJrbcIb64bitBarLowInternalOffset;
      r.ib_high = l::kUvdLmiJrbcIb64bitBarHighInternalOffset, r.ib_size = l::kUvdJrbcIbSizeInternalOffset;
      r.mem_rd_low = l::kUvdLmiJrbcRbMemRd64bitBarLowInternalOffset, r.mem_rd_high = l::kUvdLmiJrbcRbMemRd64bitBarHighInternalOffset;
      r.cond_rd_timer = l::kUvdJrbcRbCondRdTimerInternalOffset, r.ref_data = l::kUvdJrbcRbRefDataInternalOffset;
      r.jrbc_status = l::kUvdJrbcStatusInternalOffset, r.jpeg_pitch = l::kUvdJpegPitchInternalOffset;
      r.ih_ctrl = l::kUvdJpegIhCtrlInternalOffset;
      r.fence_external_write = true;
      break;
    }
    case JpegModel::Jpeg403:
    case JpegModel::Jpeg50:
    case JpegModel::Jpeg501:
    case JpegModel::Jpeg53: {
      namespace l = reg::local::jpeg_v4_0_3;
      r.external_reg = l::kUvdJrbcExternalRegInternalOffset, r.external_write = l::kJrbcDecExternalRegWriteAddr;
      r.gpcom_cmd = l::kUvdJpegGpcomCmdInternalOffset, r.gpcom_data0 = l::kUvdJpegGpcomData0InternalOffset;
      r.gpcom_data1 = l::kUvdJpegGpcomData1InternalOffset, r.mem_wr_low = l::kUvdLmiJrbcRbMemWr64bitBarLowInternalOffset;
      r.mem_wr_high = l::kUvdLmiJrbcRbMemWr64bitBarHighInternalOffset, r.ib_vmid = l::kUvdLmiJrbcIbVmidInternalOffset;
      r.jpeg_vmid = l::kUvdLmiJpegVmidInternalOffset, r.ib_low = l::kUvdLmiJrbcIb64bitBarLowInternalOffset;
      r.ib_high = l::kUvdLmiJrbcIb64bitBarHighInternalOffset, r.ib_size = l::kUvdJrbcIbSizeInternalOffset;
      r.mem_rd_low = l::kUvdLmiJrbcRbMemRd64bitBarLowInternalOffset, r.mem_rd_high = l::kUvdLmiJrbcRbMemRd64bitBarHighInternalOffset;
      r.cond_rd_timer = l::kUvdJrbcRbCondRdTimerInternalOffset, r.ref_data = l::kUvdJrbcRbRefDataInternalOffset;
      r.jrbc_status = l::kUvdJrbcStatusInternalOffset, r.jpeg_pitch = l::kUvdJpegPitchInternalOffset;
      r.ih_ctrl = 0;   // no IH_CTRL offset for these versions in the document
      r.fence_external_write = false;
      break;
    }
    case JpegModel::Jpeg10:
    case JpegModel::None: return false;
  }
  *out = r;
  return true;
}

void jpeg_fence(DwordWriter& w, const JpegRingRegs& r, uint64_t address, uint32_t sequence) {
  jpair(w, r.gpcom_data0, sequence);
  jpair(w, r.gpcom_data1, sequence);
  jpair(w, r.mem_wr_low, lo32(address));
  jpair(w, r.mem_wr_high, hi32(address));
  jpair(w, r.gpcom_cmd, 0x8);
  w.put(packetj(r.gpcom_cmd, 0, pj::kCondAlways, pj::kType4));
  w.put(0);
  if (r.fence_external_write) {
    jpair(w, r.external_reg, 0x3fbc);   // dword 0x3fbc: unnamed in every header (document 10.8.2; status file, open gaps)
    jpair(w, r.external_write, 0x1);
  } else {
    jnop(w);
    jnop(w);
  }
  w.put(packetj(0, 0, pj::kCondAlways, pj::kType7));
  w.put(0);
}

bool jpeg_ib(DwordWriter& w, const JpegRingRegs& r, uint32_t vmid, uint64_t ib_address, uint32_t dwords, uint64_t ring_address) {
  if (vmid != 0) [[unlikely]] return false;
  if (r.ih_ctrl != 0) jpair(w, r.ih_ctrl, 0);   // vmid << IH_VMID with vmid 0
  jpair(w, r.ib_vmid, 0);
  jpair(w, r.jpeg_vmid, vmid | (vmid << 4) | (vmid << 8));
  jpair(w, r.ib_low, lo32(ib_address));
  jpair(w, r.ib_high, hi32(ib_address));
  jpair(w, r.ib_size, dwords);
  jpair(w, r.mem_rd_low, lo32(ring_address));
  jpair(w, r.mem_rd_high, hi32(ring_address));
  w.put(packetj(0, 0, pj::kCondAlways, pj::kType2));
  w.put(0);
  jpair(w, r.cond_rd_timer, 0x01400200);
  jpair(w, r.ref_data, 0x2);
  w.put(packetj(r.jrbc_status, 0, pj::kCondReadCompare, pj::kType3));
  w.put(0x2);
  return true;
}

void jpeg_reg_write(DwordWriter& w, const JpegRingRegs& r, uint32_t reg, uint32_t value) {
  const uint32_t byte = reg << 2;
  if (byte >= 0x10000 && byte <= 0x105FF) {
    jpair(w, reg, value);
    return;
  }
  jpair(w, r.external_reg, byte);
  jpair(w, r.external_write, value);
}

void jpeg_reg_wait(DwordWriter& w, const JpegRingRegs& r, uint32_t reg, uint32_t value, uint32_t mask) {
  jpair(w, r.cond_rd_timer, 0x01400200);
  jpair(w, r.ref_data, value);
  const uint32_t byte = reg << 2;
  if (byte >= 0x10000 && byte <= 0x105FF) {
    w.put(packetj(reg, 0, pj::kCondReadCompare, pj::kType3));
    w.put(mask);
    return;
  }
  jpair(w, r.external_reg, byte);
  w.put(packetj(r.external_write, 0, pj::kCondReadCompare, pj::kType3));
  w.put(mask);
}

void jpeg_submission_start(DwordWriter& w, const JpegRingRegs& r) {
  jpair(w, r.external_reg, 0x68e04);
  jpair(w, r.external_write, 0x80010000);
}

void jpeg_submission_end(DwordWriter& w, const JpegRingRegs& r) {
  jpair(w, r.external_reg, 0x68e04);
  jpair(w, r.external_write, 0x00010000);
}

bool pad_ring(DwordWriter& w, RingFormat format, uint32_t align_mask, uint64_t ring_position, uint32_t decode_no_op_reg) {
  uint64_t count = (uint64_t{0} - ring_position) & align_mask;
  switch (format) {
    case RingFormat::Decode:
      if ((count & 1) != 0) {
        w.put(kPacket2);
        --count;
      }
      for (; count != 0; count -= 2) reg_pair(w, decode_no_op_reg, 0);
      return w.ok();
    case RingFormat::Jpeg:
      if ((count & 1) != 0) [[unlikely]] return false;
      for (; count != 0; count -= 2) jnop(w);
      return w.ok();
    case RingFormat::EncodeVcn:
    case RingFormat::EncodeVce:
    case RingFormat::EncodeVceVm:
      for (; count != 0; --count) w.put(enc::kNoOp);
      return w.ok();
  }
  return false;
}

UnifiedIb begin_unified_ib(DwordWriter& w, UnifiedEngine engine, bool signature) {
  UnifiedIb ib;
  if (signature) {
    ib.signature_at = w.position();
    w.put(0x10);
    w.put(kVcnSignature);
    w.put(0);   // checksum
    w.put(0);   // dwords
  }
  ib.engine_info_at = w.position();
  w.put(0x10);
  w.put(kVcnEngineInfo);
  w.put(static_cast<uint32_t>(engine));
  w.put(0);   // size
  return ib;
}

bool finish_unified_ib(DwordWriter& w, const UnifiedIb& ib) {
  if (!w.ok() || w.position() < ib.engine_info_at + 4) [[unlikely]] return false;
  const uint64_t n = w.position() - ib.engine_info_at;
  if (n > UINT32_MAX / 4) [[unlikely]] return false;
  const uint32_t bytes = static_cast<uint32_t>(n * 4);
  if (!w.patch(ib.engine_info_at + 3, bytes)) [[unlikely]] return false;
  if (ib.signature_at == ~uint64_t{0}) return true;
  if (ib.signature_at + 4 != ib.engine_info_at) [[unlikely]] return false;
  uint32_t sum = 0;
  const ArrayView<uint32_t> words = w.written().subview(ib.engine_info_at);
  for (const uint32_t word : words) sum += word;
  return w.patch(ib.signature_at + 2, sum) && w.patch(ib.signature_at + 3, static_cast<uint32_t>(n));
}

void decode_ring_test(DwordWriter& w, uint32_t scratch9_reg) { reg_pair(w, scratch9_reg, kDecodeRingTestValue); }
void encode_ring_test(DwordWriter& w) { w.put(enc::kEnd); }
void jpeg_ring_test(DwordWriter& w, const JpegRingRegs& r) { jpair(w, r.jpeg_pitch, kJpegRingTestValue); }

bool decode_scratch9(VcnModel vcn, uint32_t base1, uint32_t* out) {
  switch (vcn) {
    case VcnModel::Vcn10: *out = base1 + reg::vcn10::kUvdScratch9.dword; return true;
    case VcnModel::Vcn20: *out = reg::local::vcn_v2_0::kUvdScratch9InternalOffset; return true;
    case VcnModel::Vcn25:
    case VcnModel::Vcn30: *out = reg::local::vcn_v2_5::kUvdScratch9InternalOffset; return true;
    default: return false;
  }
}

}  // namespace hardware::amd_video
