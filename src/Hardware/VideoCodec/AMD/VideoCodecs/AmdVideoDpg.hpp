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

// Register writes while a VCN engine is in dynamic power gating (DPG) mode (docs/Hardware/AMD/VideoCodecs.md sections 6 and 7.7):
//
// - the VCPU-internal dword offset of a register (the SOC byte address of the register, base[segment] + offset, folded into the VCN's
//   video or always-on window by the generation's SOC_ADDRESS constants of the register companion);
// - the LMA window: UVD_DPG_LMA_DATA = value, then UVD_DPG_LMA_CTL = READ_WRITE | internal offset << READ_WRITE_ADDR (VCN 2.0 and
//   later), or on VCN 1.0 UVD_DPG_LMA_DATA, UVD_DPG_LMA_MASK = byte-lane mask, UVD_DPG_LMA_CTL = READ_WRITE | absolute offset |
//   SRAM_SEL;
// - the indirect SRAM recorder: (internal offset, value) dword pairs written in order into the buffer the PSP replays (ucode id
//   VCN0_RAM / VCN1_RAM) with the byte count recorded.
//
// DpgWriter chooses one of the two paths for a whole sequence. Neither path allocates; the SRAM buffer is the family unit's DMA memory,
// handed in as a CPU view and written with plain stores (the PSP reads it only after the load command, which the family unit orders with
// its own barrier). Not thread-safe: one writer per engine start, on the thread that runs the start.
#pragma once
#include <stdint.h>
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoCatalog.hpp"
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoEngine.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::amd_video {

// The SOC byte addresses of the VCN register windows of one generation (register companion, driver-local constants of vcn_v2_0.c,
// vcn_v4_0.c, vcn_v5_0_0.c and amdgpu_vcn.c). The IP addresses are 0 (video) and 0x30000 (always-on) on every generation.
struct DpgAddressMap {
  uint32_t video = 0, video1 = 0, aon = 0, aon1 = 0;
};
// VCN 2.0, 2.5, 3.0: 0x1FA00 / 0x48200 / 0x1F800 / 0x48000; VCN 4.0, 4.0.3, 4.0.5: 0x1FB00 / 0x48300; VCN 5.0.0, 5.0.1, 5.0.2:
// 0x1FC00 / 0x48300. False for VCN 1.0 (LMA by absolute offset, no internal offsets) and None.
[[nodiscard]] bool dpg_address_map(VcnModel model, DpgAddressMap* out);

// --- AID normalization of VCN 4.0.3, 5.0.1 and 5.0.2 (4.1, quirk 15)
//
// Inside the ring and in DPG writes these generations reduce a register's absolute dword offset to its AID-local offset (offset & 0x1FFFF)
// unless the register remap table is enabled (VCN_RRMT_CNTL bit 8). The driver runs with RRMT off; the family unit reads the bit once
// (vcn_rrmt_enabled, from VCN instance 0, which is also what the 4.0.3 SMU reset re-reads) and passes it to every writer.
inline constexpr uint32_t kAidLocalDwordMask = 0x1FFFF, kRrmtEnableBit = 0x100;
bool vcn_normalizes_offsets(VcnModel model);
// The dword a ring packet names for the register at absolute dword `dword`: normalized on 4.0.3 / 5.0.x with RRMT off, as it is otherwise.
uint32_t vcn_ring_register(VcnModel model, uint32_t dword, bool rrmt);
// Reads VCN_RRMT_CNTL (dword 0x0940 of segment 1) of the instance `regs` addresses. False on a version without normalization, a register
// fault or an all-ones read (a dead device).
[[nodiscard]] bool vcn_rrmt_enabled(AmdVideoRegisters& regs, VcnModel model, bool* enabled);
// The window sizes: video windows span 0x2600 bytes, always-on windows 0x600 (see the status file: resolved from the reference driver).
inline constexpr uint32_t kDpgVideoWindowBytes = 0x2600, kDpgAonWindowBytes = 0x600;
inline constexpr uint32_t kDpgVideoIpAddress = 0x0, kDpgAonIpAddress = 0x30000;
// The internal dword offset of the register at `byte_offset` in the GPU's register BAR: the low 20 bits of the byte address, moved
// from the first window that holds it (video, always-on, second video, second always-on, in that order) to its IP address, then / 4.
// An address in no window keeps its low 20 bits.
uint32_t dpg_internal_offset(const DpgAddressMap& map, uint64_t byte_offset);

// The indirect SRAM image: (offset, value) dword pairs in order. A record that would not fit is dropped and overflow() turns true.
class DpgSramRecorder {
 public:
  DpgSramRecorder() = default;
  explicit DpgSramRecorder(ArrayView<uint32_t> buffer) : buffer_(buffer) {}

  void record(uint32_t offset, uint32_t value);
  // Records and bytes written so far (the size the PSP load is given).
  uint32_t records() const { return used_ / 2; }
  uint32_t bytes() const { return used_ * 4; }
  bool overflow() const { return overflow_; }
  bool empty() const { return used_ == 0; }
  // Room for `count` more records.
  bool fits(uint32_t count) const { return count <= (buffer_.size() - used_) / 2; }
  void restart() { used_ = 0, overflow_ = false; }

 private:
  ArrayView<uint32_t> buffer_;
  uint32_t used_ = 0;
  bool overflow_ = false;
};

// One sequence's DPG writes. `sram` null: through the LMA window, at once; otherwise recorded. VCN 1.0 takes the LMA path only, with the
// full byte-lane mask and SRAM_SEL 0 (every write its driver makes). On 4.0.3 / 5.0.x the offset is normalized to the AID first unless
// `rrmt` (VCN_RRMT_CNTL bit 8) is set; the LMA registers themselves are reached through the instance's own bases.
class DpgWriter {
 public:
  DpgWriter(AmdVideoRegisters& regs, VcnModel model, DpgSramRecorder* sram, bool rrmt = false);

  // False when the model has no DPG writes (VCN 1.0 with a recorder, None) or the register cannot be reached.
  bool valid() const { return valid_; }
  void write(reg::Reg r, uint32_t value);
  // The internal offset `write` would use for `r` (tests and the MMSCH builder); false when unreachable.
  [[nodiscard]] bool internal_offset(reg::Reg r, uint32_t* out) const;
  // A register that could not be addressed, an offset wider than READ_WRITE_ADDR, or a full SRAM buffer.
  bool fault() const { return fault_ || (sram_ != nullptr && sram_->overflow()); }
  bool indirect() const { return sram_ != nullptr; }

 private:
  AmdVideoRegisters& regs_;
  VcnModel model_;
  DpgSramRecorder* sram_;
  DpgAddressMap map_;
  reg::Reg lma_ctl_{}, lma_data_{}, lma_mask_{};
  reg::Field address_field_{};
  bool normalize_ = false, valid_ = false, fault_ = false;
};

// The PSP side of an indirect DPG start: load `bytes` of SRAM records at MC address `address` for VCN instance `instance` (ucode id
// VCN0_RAM for instance 0, VCN1_RAM for 1). The family unit sends the PSP command and waits for its answer; false when the PSP refuses.
class AmdVideoPsp {
 public:
  [[nodiscard]] virtual bool load_dpg_sram(uint32_t instance, uint64_t address, uint32_t bytes) = 0;
  // The JPEG DPG image of JPEG 4.0.5, 5.0.0 and 5.3 (ucode id JPEG_RAM, VideoCodecs.Sequences.md 6.5): `bytes` of (offset, value) records
  // at MC address `address` for JPEG instance `instance`. False when the PSP refuses.
  [[nodiscard]] virtual bool load_jpeg_dpg_sram(uint32_t instance, uint64_t address, uint32_t bytes) = 0;
  // VCN / JPEG 5.3 with PSP-loaded firmware: GFX_CMD_ID_SET_MMHUB_ECO_SEC_LEVEL (0x5D) before the static start (Sequences 4.2, 6.6).
  // False when the PSP refuses.
  [[nodiscard]] virtual bool set_mmhub_eco_security_level() = 0;

 protected:
  AmdVideoPsp() = default;
  ~AmdVideoPsp() = default;
};

}  // namespace hardware::amd_video
