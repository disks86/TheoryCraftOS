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

// The SR-IOV multimedia scheduler (MMSCH 1.0) of a Vega 10 virtual function, docs/Hardware/AMD/Vega.md 13.2a: the descriptor table
// that initialises UVD 7.0 and VCE 4.0 on the VF's behalf, and the mailbox start.
//
//   - AmdGfx9MmschTable writes the table into the CPU mapping of the GPU buffer that the MMSCH reads (little-endian dwords; every target
//     of this unit is little-endian): the 8-dword header, then the UVD 7.0 and VCE 4.0 command lists in the order the engines append them.
//     Each append rewrites the header's offset and size of that engine; the second engine starts where the first one ended.
//   - mmsch_start() hands the table to the MMSCH through the VCE_MMSCH_VF_* registers and polls the mailbox response.
//
// The register dword offsets of the commands are absolute (the block's segment base plus the register's offset), the form the table's
// header dword carries in bits 27:0. UVD 7.0 registers are in UVD segment 1, VCE 4.0 registers in VCE segment 0; on Vega 10 both bases
// are 0x7E00 (4.2). The register offsets are those of VideoCodecs.Registers.md (`uvd_7_0_offset.h`, `vce_4_0_offset.h`).
//
// Only Vega 10 has MMSCH 1.0 (13.2); on Vega 10 there is one UVD instance. Every method is for thread context; the caller serializes
// the two engines' starts (they run one after the other during the video bring-up, 18 step 9).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Vega/AmdGfx9Chip.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::amd_gfx9 {

namespace mmsch {
// The table header (13.2a): 8 dwords.
inline constexpr uint32_t kHeaderDwords = 8;
inline constexpr uint32_t kVersion = 1;
inline constexpr uint32_t kHeaderVersion = 0;
inline constexpr uint32_t kHeaderSize = 1;
inline constexpr uint32_t kHeaderVceInitStatus = 2;
inline constexpr uint32_t kHeaderUvdInitStatus = 3;
inline constexpr uint32_t kHeaderVceTableOffset = 4;
inline constexpr uint32_t kHeaderVceTableSize = 5;
inline constexpr uint32_t kHeaderUvdTableOffset = 6;
inline constexpr uint32_t kHeaderUvdTableSize = 7;

// Command header dword: register dword offset in bits 27:0, type in bits 31:28.
inline constexpr uint32_t kRegisterMask = 0x0FFFFFFFu;
inline constexpr uint32_t kIndirectRegisterMask = 0x000FFFFFu;   // indirect write: bits 19:0, index space in 27:20
inline constexpr uint32_t kIndexSpaceShift = 20;
inline constexpr uint32_t kIndexSpaceMask = 0xFFu;
inline constexpr uint32_t kTypeShift = 28;
enum class Command : uint8_t { kDirectWrite = 0x0, kDirectPoll = 0x2, kDirectReadModifyWrite = 0x3, kIndirectWrite = 0x8, kEnd = 0xF };
constexpr uint32_t command_header(Command type, uint32_t register_dword) {
  return (uint32_t{static_cast<uint8_t>(type)} << kTypeShift) | (register_dword & kRegisterMask);
}

// The mailbox (13.2a "Start").
inline constexpr uint32_t kMailboxHostStart = 0x10000001u;
inline constexpr uint32_t kMailboxRespDoneMask = 0x10000002u;
inline constexpr uint32_t kMailboxRespPolls = 1000;
inline constexpr uint32_t kMailboxRespPollUs = 10;
inline constexpr uint32_t kVfCtxVmidMask = 0xFu;              // VF_CTX_VMID [3:0]
inline constexpr uint32_t kCtxAddressAlignment = 64;          // VF_CTX_ADDR_LO [31:6]

// Vega 10 segment bases (4.2): UVD segment 1 and VCE segment 0.
inline constexpr uint32_t kVega10UvdSegment1 = 0x7E00;
inline constexpr uint32_t kVega10VceSegment0 = 0x7E00;
}  // namespace mmsch

// UVD 7.0 registers (segment 1), VideoCodecs.Registers.md `uvd_7_0_offset.h`.
namespace uvd7_reg {
inline constexpr uint32_t kLmiVcpuCache1BarLow = 0x03EC;
inline constexpr uint32_t kLmiVcpuCache1BarHigh = 0x03ED;
inline constexpr uint32_t kLmiVcpuCache2BarLow = 0x03F0;
inline constexpr uint32_t kLmiVcpuCache2BarHigh = 0x03F1;
inline constexpr uint32_t kRbBaseLo = 0x0426;
inline constexpr uint32_t kRbBaseHi = 0x0427;
inline constexpr uint32_t kRbSize = 0x0428;
inline constexpr uint32_t kRbWptr = 0x042A;
inline constexpr uint32_t kLmiVcpuCacheBarHigh = 0x045E;
inline constexpr uint32_t kLmiVcpuCacheBarLow = 0x045F;
inline constexpr uint32_t kCgcCtrl = 0x052C;
inline constexpr uint32_t kGpScratch4 = 0x0538;
inline constexpr uint32_t kLmiCtrl2 = 0x053D;
inline constexpr uint32_t kMastintEn = 0x0540;
inline constexpr uint32_t kLmiCtrl = 0x0566;
inline constexpr uint32_t kVcpuCacheOffset0 = 0x0582;
inline constexpr uint32_t kVcpuCacheSize0 = 0x0583;
inline constexpr uint32_t kVcpuCacheOffset1 = 0x0584;
inline constexpr uint32_t kVcpuCacheSize1 = 0x0585;
inline constexpr uint32_t kVcpuCacheOffset2 = 0x0586;
inline constexpr uint32_t kVcpuCacheSize2 = 0x0587;
inline constexpr uint32_t kVcpuCntl = 0x0598;
inline constexpr uint32_t kSoftReset = 0x05A0;
inline constexpr uint32_t kRbcRbCntl = 0x05A9;
inline constexpr uint32_t kStatus = 0x05AF;

inline constexpr uint32_t kCgcCtrlDynClockMode = 1u << 0;
inline constexpr uint32_t kMastintVcpuEn = 1u << 1;
inline constexpr uint32_t kMastintVcpuSysEn = (1u << 1) | (1u << 2);
inline constexpr uint32_t kLmiCtrl2StallArbUmc = 1u << 8;
inline constexpr uint32_t kSoftResetAllButUdec = 0x20EF;   // RBC, LBSI, LMI, VCPU, CSM, CXW, TAP, LMI_UMC
inline constexpr uint32_t kSoftResetVcpu = 0x8;
inline constexpr uint32_t kLmiCtrlValue = 0x302340;        // WRITE_CLEAN_TIMER 0x40 | _EN | REQ_MODE | DATA_COHERENCY_EN | VCPU_DATA_COHERENCY_EN | bit 20
inline constexpr uint32_t kVcpuCntlClkEn = 1u << 9;
inline constexpr uint32_t kRbcRbCntlBufSzMask = 0x1Fu;
inline constexpr uint32_t kRbcRbCntlNoFetch = 1u << 16;
inline constexpr uint32_t kStatusVcpuReportInit = 0x4;
inline constexpr uint32_t kStatusVcpuReportReady = 0x2;

// 13.2a step 2: the VCPU cache windows.
inline constexpr uint32_t kFirmwareOffset = 256;           // non-PSP firmware offset in the UVD buffer; OFFSET0 holds it >> 3
inline constexpr uint32_t kHeapBytes = 256 * 1024;
inline constexpr uint32_t kStackBytes = 200 * 1024;
inline constexpr uint32_t kSessionBytes = 50 * 1024;
inline constexpr uint32_t kMaxSessions = 40;
inline constexpr uint32_t kWindow1Offset = 1u << 21;
inline constexpr uint32_t kWindow2Offset = 2u << 21;
inline constexpr uint32_t kGpuPageBytes = 4096;
}  // namespace uvd7_reg

// VCE 4.0 registers (segment 0), VideoCodecs.Registers.md `vce_4_0_offset.h`.
namespace vce4_reg {
inline constexpr uint32_t kStatus = 0x0A01;
inline constexpr uint32_t kVcpuCntl = 0x0A05;
inline constexpr uint32_t kVcpuCacheOffset0 = 0x0A09;
inline constexpr uint32_t kVcpuCacheSize0 = 0x0A0A;
inline constexpr uint32_t kVcpuCacheOffset1 = 0x0A0B;
inline constexpr uint32_t kVcpuCacheSize1 = 0x0A0C;
inline constexpr uint32_t kVcpuCacheOffset2 = 0x0A0D;
inline constexpr uint32_t kVcpuCacheSize2 = 0x0A0E;
inline constexpr uint32_t kSoftReset = 0x0A48;
inline constexpr uint32_t kRbBaseLo = 0x0A60;
inline constexpr uint32_t kRbBaseHi = 0x0A61;
inline constexpr uint32_t kRbSize = 0x0A62;
inline constexpr uint32_t kSysIntEn = 0x0B00;
inline constexpr uint32_t kLmiCtrl2 = 0x0FCF;
inline constexpr uint32_t kLmiCtrl = 0x0FD6;
inline constexpr uint32_t kLmiVmCtrl = 0x0FD8;
inline constexpr uint32_t kLmiSwapCntl = 0x0FDD;
inline constexpr uint32_t kLmiSwapCntl1 = 0x0FDE;
inline constexpr uint32_t kLmiCacheCtrl = 0x0FEC;
inline constexpr uint32_t kLmiVcpuCache64BitBar0 = 0x1086;
inline constexpr uint32_t kLmiVcpuCache64BitBar1 = 0x1087;
inline constexpr uint32_t kLmiVcpuCache64BitBar2 = 0x1088;
inline constexpr uint32_t kLmiVcpuCache40BitBar0 = 0x1096;
inline constexpr uint32_t kLmiVcpuCache40BitBar1 = 0x1097;
inline constexpr uint32_t kLmiVcpuCache40BitBar2 = 0x1098;
inline constexpr uint32_t kMmschVfVmid = 0x10CB;
inline constexpr uint32_t kMmschVfCtxAddrLo = 0x10CC;
inline constexpr uint32_t kMmschVfCtxAddrHi = 0x10CD;
inline constexpr uint32_t kMmschVfCtxSize = 0x10CE;
inline constexpr uint32_t kMmschVfMailboxHost = 0x10D2;
inline constexpr uint32_t kMmschVfMailboxResp = 0x10D3;

inline constexpr uint32_t kStatusJobBusy = 1u << 0;
inline constexpr uint32_t kStatusFirmwareLoaded = 0x2;
inline constexpr uint32_t kVcpuCntlClkEn = 1u << 0;
inline constexpr uint32_t kVcpuCntlKeepMask = ~0x200001u;
inline constexpr uint32_t kSoftResetEcpu = 1u << 0;
inline constexpr uint32_t kSysIntTrapInterruptEn = 1u << 3;
inline constexpr uint32_t kLmiCtrl2StallArbUmc = 1u << 8;
inline constexpr uint32_t kLmiCacheCtrlVcpuEn = 1u << 0;
inline constexpr uint32_t kLmiCtrlValue = 0x398000;
inline constexpr uint32_t kOffsetWindowMask = 0x0F000000u;   // bits 27:24: the window number
inline constexpr uint32_t kWindowShift = 24;

// 13.2a step 3.
inline constexpr uint32_t kFirmwareOffset = 256;
inline constexpr uint32_t kFirmwareBytes = 384 * 1024;
inline constexpr uint32_t kStackBytes = 64 * 1024;
inline constexpr uint32_t kDataBytes = 16 * 1024 * 16 + 52 * 1024;   // 16 KiB per handle x 16 handles + 52 KiB = 308 KiB
}  // namespace vce4_reg

enum class MmschStatus : uint8_t {
  kOk,
  kUnsupportedChip,   // MMSCH 1.0 is the Vega 10 VF's (13.2)
  kNoSpace,           // the table buffer is too small for the commands
  kBadValue,          // a ring size that is not a power of two of at least 4 dwords, a misaligned table, a size over 32 bits
  kAlreadyAppended,   // the engine's table is already in the buffer
  kNotBuilt,          // mmsch_start() with no engine table in the buffer
  kTimeout,           // the mailbox response never showed 0x10000002
  kDeviceLost,        // the response read 0xFFFFFFFF: the device is gone (all-ones would otherwise look like the answer)
};

// The UVD 7.0 table's inputs (13.2a, UVD steps 1-8).
struct MmschUvdParams {
  bool harvested = false;            // UVD_PG0_CC_UVD_HARVESTING.UVD_DISABLE: no commands for the instance
  bool psp_loaded = false;           // firmware loaded by the PSP: window 0 points at the TMR copy
  uint64_t firmware_tmr_address = 0; // the PSP's copy of the UVD firmware (psp_loaded)
  uint64_t buffer_address = 0;       // the UVD buffer (firmware copy when not PSP-loaded, then heap, stack and sessions)
  uint32_t firmware_bytes = 0;       // size of the UVD firmware image
  uint64_t encode_ring_address = 0;  // encode ring 0
  uint32_t encode_ring_bytes = 0;    // a power of two
};

// The VCE 4.0 table's inputs (13.2a, VCE steps 1-6).
struct MmschVceParams {
  bool psp_loaded = false;
  uint64_t firmware_tmr_address = 0;
  uint64_t buffer_address = 0;       // the VCE buffer: firmware copy when not PSP-loaded, stack, data
  uint64_t ring_address = 0;         // ring 0
  uint32_t ring_bytes = 0;
};

// The table in the CPU view of the buffer the MMSCH reads. `storage` must stay mapped until the MMSCH has answered.
class AmdGfx9MmschTable {
 public:
  AmdGfx9MmschTable(Chip chip, ArrayView<uint32_t> storage) : chip_(chip), storage_(storage) {}
  AmdGfx9MmschTable(const AmdGfx9MmschTable&) = delete;
  AmdGfx9MmschTable& operator=(const AmdGfx9MmschTable&) = delete;

  // Writes the header (version 1, header size 8, both init statuses and every table offset and size 0) and forgets any table.
  [[nodiscard]] MmschStatus reset();
  // Appends the UVD 7.0 (instance 0) or the VCE 4.0 table after whatever is in the buffer and records its offset and size in the
  // header. On failure the buffer's header and the previously appended table are unchanged.
  [[nodiscard]] MmschStatus append_uvd(const MmschUvdParams& params);
  [[nodiscard]] MmschStatus append_vce(const MmschVceParams& params);

  // Header plus every appended table, in dwords: the VCE_MMSCH_VF_CTX_SIZE value.
  uint32_t total_dwords() const { return used_; }
  bool has_uvd() const { return uvd_appended_; }
  bool has_vce() const { return vce_appended_; }
  Chip chip() const { return chip_; }

 private:
  class Writer;
  ArrayView<uint32_t> header() const { return storage_.first(mmsch::kHeaderDwords); }

  Chip chip_;
  ArrayView<uint32_t> storage_;
  uint32_t used_ = 0;
  bool initialized_ = false;
  bool uvd_appended_ = false;
  bool vce_appended_ = false;
};

// Zeroes the ring's write pointer (its write-back slot and the driver's copy) and its doorbell, 13.2a "Start" step "zero the UVD
// encode-ring doorbell and write pointer". The ring owner implements it.
class IMmschRingReset {
 public:
  virtual void zero_ring_pointers() = 0;

 protected:
  constexpr IMmschRingReset() = default;
  ~IMmschRingReset() = default;
};

// 13.2a "Start": hands the table at `table_bus_address` (64-byte aligned) to the MMSCH and waits for its answer (1000 polls 10 us
// apart). The VCE_MMSCH_VF_* registers are addressed through the Vega 10 VCE segment 0 base. kTimeout when the MMSCH never answers;
// the caller then fails the engine's hw_init (the VF cannot start UVD/VCE without the MMSCH).
[[nodiscard]] MmschStatus mmsch_start(amd_core::AmdCoreMmio& mmio, const AmdGfx9MmschTable& table, uint64_t table_bus_address,
                                      IMmschRingReset& ring);

}  // namespace hardware::amd_gfx9
