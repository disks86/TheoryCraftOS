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

// SR-IOV start of the AMD video engines through the MMSCH (docs/Hardware/AMD/VideoCodecs.md section 7.10, VideoCodecs.Sequences.md
// sections 1 and 2): a virtual function does not program the engine registers itself; it writes an init table into the engine's MM table
// memory (a header, then one command list per engine or instance) and hands its address to the MMSCH firmware through the MMSCH_VF
// mailbox registers.
//
// - The command encoding (1.1) and the seven header layouts (1.2), with their sizes in dwords.
// - Table builders for every version: UVD 7 and VCE 4 (v1.0, one shared table), VCN 2.0 (v2), VCN 2.5/2.6 (v1.1), VCN 3.0 (v3), VCN 4.0
//   (v4) with the JPEG 4.0 list appended to it, VCN 4.0.3 (v4.0.3 struct) and 5.0.1/5.0.2 (v5) with one table per instance, and the JPEG
//   4.0.3 / 5.0.1 / 5.0.2 per-ring tables.
// - The hand-off (1.3) with each version's mailbox value, success test and poll budget.
//
// Every register in a table is named by its absolute dword offset: the segment bases of the instance (from IP discovery) plus the
// header's offset, which must fit the 28-bit field. The table memory is the CPU view of GPU memory the MMSCH reads; the builders write
// it with plain stores (nothing reads it before the hand-off), the hand-off orders them before the mailbox write and reads init_status
// back with an atomic load. Ring set-up of VCN 4+ goes through fw_shared rb_setup instead (FwShared::set_ring / set_decoupled_ring).
// The table memory must start zeroed (the caller clears it once when it allocates it): an all-zero v1.0 header means "no list yet".
#pragma once
#include <stdint.h>
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoCatalog.hpp"
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoEngine.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::amd_video {

// --- 1.1 Commands

enum class MmschCommand : uint8_t { DirectWrite = 0, Poll = 2, ReadModifyWrite = 3, IndirectWrite = 8, End = 0xF };
constexpr uint32_t mmsch_header(uint32_t reg_offset, MmschCommand type) {
  return (reg_offset & 0x0FFFFFFFu) | (static_cast<uint32_t>(type) << 28);
}
// Indirect write header: offset in bits 19:0, index space in bits 27:20 (defined by the headers, used by no table).
constexpr uint32_t mmsch_indirect_header(uint32_t offset, uint32_t index_space) {
  return (offset & 0xFFFFFu) | ((index_space & 0xFFu) << 20) | (static_cast<uint32_t>(MmschCommand::IndirectWrite) << 28);
}
inline constexpr uint32_t kMmschMaxRegOffset = 0x0FFFFFFFu;

// Writes one engine's command list into the table from dword `start`. A register whose absolute offset cannot be formed (segment without
// a base, more than 28 bits) or a command that does not fit the table stops the list: every later command is dropped and ok() is false.
class MmschList {
 public:
  MmschList(ArrayView<uint32_t> table, ArrayView<const uint32_t> bases, uint32_t start) : table_(table), bases_(bases), position_(start), start_(start) {}

  // The segment bases the following commands are resolved against (another instance of the same list).
  void select(ArrayView<const uint32_t> bases) { bases_ = bases; }
  void write(reg::Reg r, uint32_t value);
  // RMW(mask, data): register = (register & mask) | data, as Sequences 1.1 reads the command (stored as header, data, mask).
  void read_modify_write(reg::Reg r, uint32_t mask, uint32_t data);
  // P(mask, value): wait until (register & mask) == value.
  void poll(reg::Reg r, uint32_t mask, uint32_t value);
  void indirect_write(uint32_t offset, uint32_t index_space, uint32_t value);
  void end();

  bool ok() const { return !failed_; }
  uint32_t position() const { return position_; }
  uint32_t size() const { return position_ - start_; }   // dwords written since start (END included)

 private:
  void command(reg::Reg r, MmschCommand type);
  void put(uint32_t value);

  ArrayView<uint32_t> table_;
  ArrayView<const uint32_t> bases_;
  uint32_t position_, start_;
  bool failed_ = false;
};

// --- 1.2 Headers

uint32_t mmsch_version_word(MmschVersion version);   // 1, 1, 2 << 16, 3 << 16, 4 << 16, 4 << 16, 5 << 16; 0 for None
uint32_t mmsch_header_dwords(MmschVersion version);  // 8, 8, 5, 8, 11, 29, 35; 0 for None
// The dword of the header that holds an engine's init_status (written 0 by the driver, filled by the MMSCH: 1 = pass on v4 and later):
// v1.0 slot 0 = VCE, 1 = UVD; v1.1 / v3 / v4 slot = instance (v4 slot 2 = jpegdec); v2 slot 0; v4.0.3 / v5 slot 0 = vcn0, then the
// mjpegdec0 entries, then the mjpegdec1 entries. False for a slot the version does not have.
[[nodiscard]] bool mmsch_init_status_dword(MmschVersion version, uint32_t slot, uint32_t* out);
inline constexpr uint32_t kMmschPass = 1;   // MMSCH_VF_ENGINE_STATUS__PASS

// The total table size (dwords) the hand-off reports: header + both lists on v1.0, header_size + vcn_table_size on v2, total_size on the
// others. False when the header does not fit the view or is not of this version.
[[nodiscard]] bool mmsch_total_dwords(ArrayView<const uint32_t> table, MmschVersion version, uint32_t* out);

// --- 2. Table contents

struct MmschRing {
  uint64_t address = 0;
  uint32_t bytes = 0;   // a multiple of 4; the decode rings of UVD 7 and VCN 2.x/3.0 a power of two (RB_BUFSZ)
};

// UVD 7 (2.1). One list covers every non-harvested instance in order; one END closes it.
struct MmschUvd7Instance {
  ArrayView<const uint32_t> bases;  // the instance's UVD segment bases
  uint64_t buffer = 0;              // the instance's VCPU buffer
  uint64_t psp_tmr = 0;             // PSP load: the TMR address of the instance's image (UVD or UVD1)
  MmschRing encode0;                // encode ring 0 (a VF has no decode ring and uses encode ring 0 only)
};
struct MmschUvd7Config {
  bool psp_load = false;
  uint32_t firmware_bytes = 0;      // image size from the firmware header: window 0 = page_align(size + 4)
  uint32_t max_handles = 0;         // UVD_GP_SCRATCH4 (10 or 40)
  uint32_t decode_ring_bytes = 0;   // the decode ring's size, for RB_BUFSZ of UVD_RBC_RB_CNTL (a power of two, ring_order())
  uint32_t instances = 1;           // 1, or 2 on Vega 20
  uint32_t harvest = 0;             // bit i: instance i harvested
  MmschUvd7Instance inst[2];
};
[[nodiscard]] EngineStatus mmsch_add_uvd7(ArrayView<uint32_t> table, const MmschUvd7Config& config);

// VCE 4 (2.2): ring 0 only, placed after the header or after the UVD list.
struct MmschVce4Config {
  ArrayView<const uint32_t> bases;  // the VCE segment bases
  bool psp_load = false;
  uint64_t psp_tmr = 0;             // PSP load: the TMR address of the VCE image
  uint64_t buffer = 0;              // the VCE BO (firmware at 256 with driver load, then stack and data)
  MmschRing ring0;
};
[[nodiscard]] EngineStatus mmsch_add_vce4(ArrayView<uint32_t> table, const MmschVce4Config& config);

// VCN 2.0 (2.3), 2.5/2.6 (2.4), 3.0 (2.5), 4.0 (2.6), 4.0.3 / 5.0.1 / 5.0.2 (2.7).
struct MmschVcnInstance {
  ArrayView<const uint32_t> bases;  // the instance's VCN segment bases (4.0.3 / 5.0.x: instance 0's, the offsets are AID-local)
  uint64_t buffer = 0;              // the instance's VCPU buffer
  uint64_t psp_tmr = 0;             // PSP load: the TMR address of the instance's image (ucode id VCN + instance)
  uint64_t fw_shared = 0;           // VCN 4.0, 4.0.3, 5.0.x: the NC0 window (fw_shared)
  MmschRing decode;                 // VCN 2.0, 2.5, 3.0: the decode ring
  uint32_t encode_rings = 0;        // VCN 2.0, 2.5, 3.0: 1 to 3 (2.5 writes ring 0 only; 2.0 and 3.0 every ring, all to ring 0's registers)
  MmschRing encode[3];
};
struct MmschVcnConfig {
  VcnModel model = VcnModel::None;  // Vcn20, Vcn25, Vcn30, Vcn40, Vcn403, Vcn501, Vcn502
  bool psp_load = false;
  uint32_t firmware_bytes = 0;      // image size from the firmware header: window 0 = page_align(size + 4)
  uint32_t instances = 1;           // VCN 2.0: 1; 2.5 / 3.0 / 4.0: 1 or 2; 4.0.3 / 5.0.x: 1 (one table per instance)
  uint32_t harvest = 0;             // bit i: instance i harvested (3.0 and 4.0 skip it; 2.5 does not check, as the driver)
  MmschVcnInstance inst[2];
};
// Writes the header and the instance lists from dword 0; `total` receives the hand-off size.
[[nodiscard]] EngineStatus mmsch_build_vcn(ArrayView<uint32_t> table, const MmschVcnConfig& config, uint32_t* total);

// JPEG 4.0 (2.8): appended after the VCN 4.0 table. The header's total_size is taken from MMSCH_VF_CTX_SIZE read back through `vcn0`
// (VCN instance 0, which the VCN hand-off programmed), the list (JRBC BAR, RB_SIZE, END) goes there and jpegdec describes it.
[[nodiscard]] EngineStatus mmsch_append_jpeg40(ArrayView<uint32_t> table, AmdVideoRegisters& vcn0, ArrayView<const uint32_t> jpeg_bases,
                                               MmschRing ring, uint32_t* total);
// JPEG 4.0.3 (Jpeg403, up to 8 rings) and 5.0.1 / 5.0.2 (Jpeg501, up to 10 rings) (2.8): one table per JPEG instance, each ring its own
// six-dword list naming ring 0's registers, rings 0-3 (0-4) in mjpegdec0 and the rest in mjpegdec1; one END after the last ring that
// total_size does not count.
[[nodiscard]] EngineStatus mmsch_build_jpeg_rings(ArrayView<uint32_t> table, JpegModel model, ArrayView<const uint32_t> bases,
                                                  ArrayView<const MmschRing> rings, uint32_t* total);

// --- 1.3 Hand-off

struct MmschHandoff {
  ArrayView<uint32_t> table;        // the table (init_status is read back from it on v4 and later)
  uint64_t address = 0;             // its MC address: 64-byte aligned (MMSCH_VF_CTX_ADDR_LO holds bits 31:6)
  uint32_t total_dwords = 0;        // mmsch_total_dwords() or the builder's total
  uint32_t status_slot = 0;         // v4 and later: the init_status slot (mmsch_init_status_dword) the result is checked against
};
struct MmschResult {
  uint32_t response = 0;            // MMSCH_VF_MAILBOX_RESP as last read
  bool accepted = false;            // v1-v3: the success pattern; v4+: OK, INCOMPLETE or the slot's init_status PASS
};
inline constexpr uint32_t kMmschRespOk = 1, kMmschRespIncomplete = 2, kMmschRespFailed = 3, kMmschRespSmallContext = 4,
                          kMmschRespUnknownCommand = 5;

// VCN 2.0, 2.5, 3.0, 4.0, 4.0.3, 5.0.x (and JPEG 4.0 / 4.0.3 / 5.0.x, which use their VCN instance's mailbox): CTX_ADDR_LO/HI, VF_CTX_VMID
// = 0 (other fields kept), CTX_SIZE, MAILBOX_RESP = 0, MAILBOX_HOST, then the version's wait. `regs` is the owning VCN instance's.
// FirmwareTimeout when no answer comes in the budget (the start fails). A v4+ answer that is neither OK nor INCOMPLETE with an init_status
// other than PASS is reported as Ok with accepted = false: the driver only logs it and carries on, and the caller decides the same way.
// BadConfig (nothing written) for a misaligned address, a zero size or a slot outside the header; V1_0 goes through mmsch_handoff_v1.
[[nodiscard]] EngineStatus mmsch_handoff(MmschVersion version, AmdVideoRegisters& regs, driver::ITimeSource& time,
                                         const MmschHandoff& handoff, MmschResult* out);
// UVD 7 / VCE 4 (v1.0) through the VCE block's VCE_MMSCH_VF_* registers (one MMSCH serves both): as above, and before the mailbox the
// ring's doorbell and its write-pointer shadow (`wptr_shadow`, one dword, may be empty) are written 0: ring 0 of VCE, or encode ring 0 of
// UVD instance 0.
[[nodiscard]] EngineStatus mmsch_handoff_v1(AmdVideoRegisters& vce, driver::ITimeSource& time, AmdVideoDoorbells& doorbells,
                                            uint32_t doorbell_index, ArrayView<uint32_t> wptr_shadow, const MmschHandoff& handoff,
                                            MmschResult* out);

}  // namespace hardware::amd_video
