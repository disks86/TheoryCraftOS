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

// The words the AMD video engines read from their rings and IBs (docs/Hardware/AMD/VideoCodecs.md section 10): type-0 register-write
// packets of the UVD/VCN 1-3 decode ring, the command words of VCE-style rings (VCE, UVD-ENC, VCN encode, VCN 4+ unified), PACKETJ of the
// JPEG ring, the unified-queue IB header with its signature checksum, NOP padding per ring, and the ring-test packets of section 18.
//
// Everything is written through DwordWriter into a caller's view: a short view sets the writer's error and nothing past its end is touched.
// Register numbers are passed in (DecodeRingRegs, JpegRingRegs) so that one encoder serves every version; the presets below give the
// numbers of each version from the generated register header.
#pragma once
#include <stdint.h>
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoCatalog.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::amd_video {

// Writes dwords into a view; once a write does not fit, every later write is dropped and ok() is false.
class DwordWriter {
 public:
  explicit DwordWriter(ArrayView<uint32_t> out) : out_(out) {}
  void put(uint32_t value) {
    if (failed_ || position_ >= out_.size()) [[unlikely]] {
      failed_ = true;
      return;
    }
    out_[position_++] = value;
  }
  bool ok() const { return !failed_; }
  uint64_t position() const { return position_; }
  ArrayView<uint32_t> written() const { return out_.first(position_); }
  // Rewrites an already written dword (sizes and checksums filled in afterwards).
  [[nodiscard]] bool patch(uint64_t index, uint32_t value) {
    if (index >= position_) [[unlikely]] return false;
    out_[index] = value;
    return true;
  }

 private:
  ArrayView<uint32_t> out_;
  uint64_t position_ = 0;
  bool failed_ = false;
};

// --- 10.2 type-0 packets

constexpr uint32_t packet0(uint32_t reg, uint32_t count_minus_one = 0) { return (reg & 0xFFFFu) | ((count_minus_one & 0x3FFFu) << 16); }
inline constexpr uint32_t kPacket2 = 0x80000000u;   // one-dword filler

// The registers a decode ring names, as PACKET0 takes them (UVD: MMIO dwords; UVD 7 / VCN 1.0: segment-1 base + offset; VCN 2.0: VCPU
// dwords; VCN 2.5+: VCPU-internal offsets).
struct DecodeRingRegs {
  uint32_t cmd = 0, data0 = 0, data1 = 0, context_id = 0, no_op = 0, gp_scratch8 = 0;
  uint32_t ib_vmid = 0, ib_low = 0, ib_high = 0, ib_size = 0;
  bool has_ib_vmid = false;   // UVD 5.0 writes no IB VMID
  bool vcn_commands = false;  // GPCOM values are VCN_DEC_KMD_CMD | (cmd << 1), and submissions are wrapped in packet start / end
  bool ib_base32 = false;     // UVD 3.1/4.2: the IB is UVD_RBC_IB_BASE (32 bits, 64-byte aligned) and UVD_RBC_IB_SIZE; no BAR high, no VMID
  // With vcn_commands: whether the GPCOM values carry VCN_DEC_KMD_CMD. VCN 2.0 and later do; VCN 1.0 writes the bare cmd << 1 (status file,
  // open gaps: the document's 10.2 names only the KMD form).
  bool kmd_command = true;
};
// UVD 5.0 and 6.x (MMIO dwords), UVD 7 and VCN 1.0 (segment-1 base `base1` + offset), VCN 2.0, VCN 2.5/2.6/3.x (internal offsets).
// UVD 3.1/4.2 (MMIO dwords) have no 64-bit IB BAR, no IB VMID and no GP_SCRATCH8 (no register wait).
[[nodiscard]] bool decode_ring_regs(UvdModel uvd, uint32_t base1, DecodeRingRegs* out);
[[nodiscard]] bool decode_ring_regs(VcnModel vcn, uint32_t base1, DecodeRingRegs* out);

inline constexpr uint32_t kVcnDecKmdCmd = 0x80000000u;
enum class DecodeCommand : uint8_t { Fence, Trap, WriteReg, RegWait, PacketStart, PacketEnd };
// The GPCOM value of a command (UVD: 0, 2, 8, 0xC; VCN: KMD | (0, 1, 4, 6, 0xa, 0xb) << 1). PacketStart/End exist on VCN only (false on UVD).
[[nodiscard]] bool gpcom_value(bool vcn, DecodeCommand command, uint32_t* out);
// The value of a command on the ring `r` describes (UVD, VCN 1.0 without the KMD bit, VCN 2.0+ with it).
[[nodiscard]] bool gpcom_value(const DecodeRingRegs& r, DecodeCommand command, uint32_t* out);

void decode_begin(DwordWriter& w, const DecodeRingRegs& r);   // VCN only: DATA0 = 0, CMD = packet start
void decode_end(DwordWriter& w, const DecodeRingRegs& r);     // VCN only: CMD = packet end
// False (nothing written) for an IB UVD 3.1/4.2 cannot fetch: not 64-byte aligned or not below 4 GiB (UVD_RBC_IB_BASE is IB_BASE[31:6] and the
// ring command carries no upper bits; status file, open gaps).
[[nodiscard]] bool decode_ib(DwordWriter& w, const DecodeRingRegs& r, uint32_t vmid, uint64_t address, uint32_t dwords);
// The 40-bit fence (DATA1 = address bits 39:32) and the trap; false (nothing written) for an address the engine cannot reach.
[[nodiscard]] bool decode_fence(DwordWriter& w, const DecodeRingRegs& r, uint64_t address, uint32_t sequence);
void decode_reg_write(DwordWriter& w, const DecodeRingRegs& r, uint32_t reg, uint32_t value);
// False on a ring without GP_SCRATCH8 (UVD 5.0).
[[nodiscard]] bool decode_reg_wait(DwordWriter& w, const DecodeRingRegs& r, uint32_t reg, uint32_t value, uint32_t mask);

// --- 10.5 VCE-style command words

namespace enc {
inline constexpr uint32_t kNoOp = 0, kEnd = 1, kIb = 2, kFence = 3, kTrap = 4, kIbAuto = 5, kSemaphore = 6, kIbVm = 0x102, kWaitGe = 0x106,
                          kUpdatePtb = 0x107, kFlushTlb = 0x108, kVce4RegWrite = 0x109, kVce4RegWait = 0x10a, kVcnRegWrite = 0xb,
                          kVcnRegWait = 0xc;
}
void vce_ib(DwordWriter& w, uint64_t address, uint32_t dwords);                        // VCE physical mode
void vce_ib_vm(DwordWriter& w, uint32_t vmid, uint64_t address, uint32_t dwords);      // VCE 3/4 VM mode, UVD-ENC
void vcn_enc_ib(DwordWriter& w, uint32_t vmid, uint64_t address, uint32_t dwords);     // VCN encode and unified rings
// FENCE, lo, hi, seq, TRAP, and END after it on VCE.
void enc_fence(DwordWriter& w, uint64_t address, uint32_t sequence, bool vce_end);
void enc_reg_write(DwordWriter& w, bool vce4, uint32_t reg, uint32_t value);           // reg is a dword offset; the packet takes reg << 2
void enc_reg_wait(DwordWriter& w, bool vce4, uint32_t reg, uint32_t mask, uint32_t value);
void enc_update_ptb(DwordWriter& w, uint32_t vmid, uint64_t page_directory);
void enc_flush_tlb(DwordWriter& w, uint32_t vmid);

// --- 10.8 PACKETJ

namespace pj {
inline constexpr uint32_t kType0 = 0, kType2 = 2, kType3 = 3, kType4 = 4, kType6 = 6, kType7 = 7;
inline constexpr uint32_t kCondAlways = 0, kCondReadCompare = 3;
inline constexpr uint32_t kNop = 0x60000000u;
}  // namespace pj
constexpr uint32_t packetj(uint32_t reg, uint32_t res, uint32_t cond, uint32_t type) {
  return (reg & 0x3FFFFu) | ((res & 0x3Fu) << 18) | ((cond & 0xFu) << 24) | ((type & 0xFu) << 28);
}

// The JRBC registers a JPEG ring names (internal offsets).
struct JpegRingRegs {
  uint32_t external_reg = 0, external_write = 0, gpcom_cmd = 0, gpcom_data0 = 0, gpcom_data1 = 0, mem_wr_low = 0, mem_wr_high = 0;
  uint32_t ib_vmid = 0, jpeg_vmid = 0, ib_low = 0, ib_high = 0, ib_size = 0, mem_rd_low = 0, mem_rd_high = 0, cond_rd_timer = 0;
  uint32_t ref_data = 0, jrbc_status = 0, jpeg_pitch = 0, ih_ctrl = 0;
  bool fence_external_write = true;   // the 0x3fbc write of the JPEG 2.0 fence form; false: two NOPs (the JPEG 4.0.3 form)
};
// JPEG 2.0, 2.5, 2.6, 3.0, 4.0, 4.0.5 (the 2.0 numbers and fence form) and JPEG 4.0.3, 5.0.0, 5.0.1, 5.0.2, 5.3 (the 4.0.3 numbers and
// fence form, as 10.8.2 says). JPEG 1.0 is refused here: its ring names absolute registers (AmdVideoJpeg10Ring.hpp).
[[nodiscard]] bool jpeg_ring_regs(JpegModel model, JpegRingRegs* out);

void jpeg_fence(DwordWriter& w, const JpegRingRegs& r, uint64_t address, uint32_t sequence);
// The IB: IH_CTRL, IB_VMID (0: every JPEG ring has a CS checker, the IB is fetched in VMID 0), JPEG_VMID = vmid | vmid << 4 | vmid << 8,
// the IB address and size, the ring address as a harmless read target, the wait for job done. Only VMID 0 is accepted: the position of
// IH_CTRL's IH_VMID field is not in the document (status file, open gaps), and for VMID 0 the value is 0 wherever the field lies.
[[nodiscard]] bool jpeg_ib(DwordWriter& w, const JpegRingRegs& r, uint32_t vmid, uint64_t ib_address, uint32_t dwords, uint64_t ring_address);
// `reg` is a dword offset: inside the JPEG block (byte 0x10000-0x105ff) written directly, elsewhere through EXTERNAL_REG.
void jpeg_reg_write(DwordWriter& w, const JpegRingRegs& r, uint32_t reg, uint32_t value);
// COND_RD_TIMER, REF_DATA = value, then a TYPE3 cond-3 packet on the register whose value dword is `mask`.
void jpeg_reg_wait(DwordWriter& w, const JpegRingRegs& r, uint32_t reg, uint32_t value, uint32_t mask);
void jpeg_submission_start(DwordWriter& w, const JpegRingRegs& r);
void jpeg_submission_end(DwordWriter& w, const JpegRingRegs& r);

// --- 10.3 VM flush, emitted in each ring's own register-write format

// The memory hub's registers a flush names (dword offsets as the ring's register writes take them; on SOC15 the absolute MMHUB offsets),
// from the hub description of the GPU core unit (AmdgpuCore.md 9.7).
struct VmHubRegs {
  uint32_t ptb_lo32 = 0, ptb_hi32 = 0;   // CONTEXT0_PAGE_TABLE_BASE_ADDR_LO32 / HI32
  uint32_t ctx_distance = 0;             // dwords between the registers of two contexts
  uint32_t req = 0, ack = 0, sem = 0;    // the ring's invalidation engine: VM_INVALIDATE_ENGn_REQ / ACK / SEM
  bool semaphore = false;                // MMHUB of the versions that take the engine semaphore
  uint32_t flush_type = 0;               // 0 legacy, 1 lightweight, 2 heavyweight
};
// VM_INVALIDATE_ENGn_REQ: PER_VMID_INVALIDATE_REQ = 1 << vmid, FLUSH_TYPE, INVALIDATE_L2_PTES/PDE0/PDE1/PDE2 and INVALIDATE_L1_PTES.
constexpr uint32_t vm_invalidate_request(uint32_t vmid, uint32_t flush_type) {
  return (1u << (vmid & 15)) | ((flush_type & 3) << 16) | (0x1Fu << 18);
}
// The ring flush: (semaphore: wait SEM == 1), the VMID's PTB address low and high, REQ, wait for ACK bit vmid, (release SEM), then wait
// until the PTB low register reads back the new address (mask 0xffffffff). False (nothing usable written) for a VMID above 15, a decode
// ring without a register wait (UVD 5.0), or a JPEG ring without its registers.
// The flush sequence of 10.3 over a ring's own register write and wait: (semaphore) wait SEM, PTB low and high, REQ, wait ACK, (release
// SEM), wait for the PTB low register to read back. `write(reg, value)` and `wait(reg, value, mask)` emit the ring's own forms.
template <class Write, class Wait>
void vm_flush_sequence(const VmHubRegs& hub, uint32_t vmid, uint64_t page_directory, Write write, Wait wait) {
  const uint32_t ptb_lo = hub.ptb_lo32 + hub.ctx_distance * vmid, ptb_hi = hub.ptb_hi32 + hub.ctx_distance * vmid;
  const uint32_t pd_lo = static_cast<uint32_t>(page_directory), pd_hi = static_cast<uint32_t>(page_directory >> 32);
  if (hub.semaphore) wait(hub.sem, 1u, 1u);
  write(ptb_lo, pd_lo);
  write(ptb_hi, pd_hi);
  write(hub.req, vm_invalidate_request(vmid, hub.flush_type));
  wait(hub.ack, 1u << vmid, 1u << vmid);
  if (hub.semaphore) write(hub.sem, 0u);
  wait(ptb_lo, pd_lo, 0xFFFFFFFFu);
}
[[nodiscard]] bool vm_flush_decode(DwordWriter& w, const DecodeRingRegs& r, const VmHubRegs& hub, uint32_t vmid, uint64_t page_directory);
[[nodiscard]] bool vm_flush_encode(DwordWriter& w, bool vce4, const VmHubRegs& hub, uint32_t vmid, uint64_t page_directory);
[[nodiscard]] bool vm_flush_jpeg(DwordWriter& w, const JpegRingRegs& r, const VmHubRegs& hub, uint32_t vmid, uint64_t page_directory);
// UVD 6 encode rings and VCE 3 VM mode: the dedicated commands UPDATE_PTB (vmid, pd >> 12) and FLUSH_TLB (vmid).
[[nodiscard]] bool vm_flush_ptb(DwordWriter& w, uint32_t vmid, uint64_t page_directory);

// --- 10.1 padding

enum class RingFormat : uint8_t { Decode, EncodeVcn, EncodeVce, EncodeVceVm, Jpeg };
// The ring's write-pointer alignment mask in dwords: decode 0xf, VCN / VCE 4 / UVD-ENC 0x3f, VCE 1-3 physical 0xf, VCE 3 VM mode 0x1f,
// JPEG 0xf.
constexpr uint32_t ring_align_mask(RingFormat format, bool vce4 = false) {
  switch (format) {
    case RingFormat::Decode:
    case RingFormat::Jpeg: return 0xF;
    case RingFormat::EncodeVcn: return 0x3F;
    case RingFormat::EncodeVce: return vce4 ? 0x3F : 0xF;
    case RingFormat::EncodeVceVm: return vce4 ? 0x3F : 0x1F;
  }
  return 0xF;
}
// Pads from `ring_position` (the write pointer in dwords) to the next aligned position: decode with PACKET0(NO_OP), 0 pairs (a type-2
// filler for an odd count), encode with NO_OP, JPEG with PACKETJ NOP pairs (an odd count cannot be padded on JPEG: false).
[[nodiscard]] bool pad_ring(DwordWriter& w, RingFormat format, uint32_t align_mask, uint64_t ring_position, uint32_t decode_no_op_reg);

// --- 10.7 unified-queue IB

inline constexpr uint32_t kVcnEngineInfo = 0x30000001u, kVcnSignature = 0x30000002u;
enum class UnifiedEngine : uint32_t { Common = 1, Encode = 2, Decode = 3 };
struct UnifiedIb {
  uint64_t signature_at = ~uint64_t{0};   // where the signature packet starts, if emitted
  uint64_t engine_info_at = 0;
};
// Starts an IB: the signature packet (when asked) then the engine-info packet; sizes and checksum are filled by finish_unified_ib().
UnifiedIb begin_unified_ib(DwordWriter& w, UnifiedEngine engine, bool signature);
// With a signature: n = dwords from the engine-info packet to the end; signature dword 3 = n, engine-info dword 3 = n x 4, signature dword
// 2 = the wrapping sum of those n dwords. Without: engine-info dword 3 = bytes from the engine-info packet to the end.
[[nodiscard]] bool finish_unified_ib(DwordWriter& w, const UnifiedIb& ib);

// --- 18.6 ring tests

inline constexpr uint32_t kRingTestSeed = 0xCAFEDEADu, kDecodeRingTestValue = 0xDEADBEEFu, kJpegRingTestValue = 0xABADCAFEu;
void decode_ring_test(DwordWriter& w, uint32_t scratch9_reg);                           // PACKET0(scratch9), 0xDEADBEEF
void encode_ring_test(DwordWriter& w);                                                  // END
void jpeg_ring_test(DwordWriter& w, const JpegRingRegs& r);                             // PACKETJ(JPEG_PITCH), 0xABADCAFE
// The scratch9 register a decode ring test names: VCN 2.0+ the internal 0xc01d; VCN 1.0 the segment-1 MMIO offset.
[[nodiscard]] bool decode_scratch9(VcnModel vcn, uint32_t base1, uint32_t* reg);

}  // namespace hardware::amd_video
