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

#include "Hardware/GraphicsProcessingUnit/AMD/Vega/AmdGfx9Mmsch.hpp"

namespace hardware::amd_gfx9 {

namespace {

constexpr uint32_t lower_32(uint64_t v) { return static_cast<uint32_t>(v); }
constexpr uint32_t upper_32(uint64_t v) { return static_cast<uint32_t>(v >> 32); }

// A ring of `bytes` fits the RB_BUFSZ / RB_SIZE encoding: a power of two, at least 64 bytes (RB_SIZE [22:4] counts dwords in units
// of 16) and at most 2^24 bytes (RB_SIZE's top bit).
bool ring_size_valid(uint32_t bytes) {
  const bool power_of_two = bytes != 0 && (bytes & (bytes - 1)) == 0;
  return power_of_two && bytes >= 64 && bytes <= (1u << 24);
}

// RB_BASE_LO [31:6]: the ring is 64-byte aligned.
bool ring_address_valid(uint64_t address) { return (address & 63) == 0; }

}  // namespace

// Writes commands after `start` in the storage, checking every dword against the end. A write past the end sets the failure flag;
// the commands already written stay in the buffer beyond the committed part and are not counted.
class AmdGfx9MmschTable::Writer {
 public:
  Writer(ArrayView<uint32_t> storage, uint32_t start) : storage_(storage), position_(start), start_(start) {}

  void write(uint32_t reg, uint32_t value) {
    put(mmsch::command_header(mmsch::Command::kDirectWrite, reg));
    put(value);
  }
  // The MMSCH computes (old & keep) | data; the body holds data, then the mask (13.2a).
  void read_modify_write(uint32_t reg, uint32_t keep, uint32_t data) {
    put(mmsch::command_header(mmsch::Command::kDirectReadModifyWrite, reg));
    put(data);
    put(keep);
  }
  // Waits until (register & mask) == value.
  void poll(uint32_t reg, uint32_t mask, uint32_t value) {
    put(mmsch::command_header(mmsch::Command::kDirectPoll, reg));
    put(mask);
    put(value);
  }
  void end() { put(mmsch::command_header(mmsch::Command::kEnd, 0)); }

  bool failed() const { return failed_; }
  uint32_t position() const { return position_; }
  uint32_t written() const { return position_ - start_; }

 private:
  void put(uint32_t value) {
    if (failed_ || position_ >= storage_.size()) [[unlikely]] {
      failed_ = true;
      return;
    }
    storage_[position_] = value;
    ++position_;
  }

  ArrayView<uint32_t> storage_;
  uint32_t position_;
  uint32_t start_;
  bool failed_ = false;
};

MmschStatus AmdGfx9MmschTable::reset() {
  if (chip_ != Chip::kVega10) [[unlikely]] return MmschStatus::kUnsupportedChip;
  // The table's size goes into a 32-bit register; a view the class cannot index with 32 bits is refused.
  if (storage_.size() < mmsch::kHeaderDwords || storage_.size() > 0xFFFFFFFFu) [[unlikely]] return MmschStatus::kNoSpace;
  ArrayView<uint32_t> h = header();
  h.fill(0);
  h[mmsch::kHeaderVersion] = mmsch::kVersion;
  h[mmsch::kHeaderSize] = mmsch::kHeaderDwords;
  used_ = mmsch::kHeaderDwords;
  initialized_ = true;
  uvd_appended_ = false;
  vce_appended_ = false;
  return MmschStatus::kOk;
}

MmschStatus AmdGfx9MmschTable::append_uvd(const MmschUvdParams& p) {
  if (!initialized_) {
    const MmschStatus status = reset();
    if (status != MmschStatus::kOk) [[unlikely]] return status;
  }
  if (uvd_appended_) [[unlikely]] return MmschStatus::kAlreadyAppended;
  const uint32_t offset = used_;
  if (p.harvested) {
    // The instance is skipped whole, end command included: the header names an empty UVD table.
    ArrayView<uint32_t> h = header();
    h[mmsch::kHeaderUvdTableOffset] = offset;
    h[mmsch::kHeaderUvdTableSize] = 0;
    uvd_appended_ = true;
    return MmschStatus::kOk;
  }
  if (!ring_size_valid(p.encode_ring_bytes) || !ring_address_valid(p.encode_ring_address)) [[unlikely]] {
    return MmschStatus::kBadValue;
  }
  // fw = firmware size + 4 rounded up to a GPU page; it must fit UVD_VCPU_CACHE_SIZE0 [20:0].
  constexpr uint32_t kSize0Limit = 0x1FFFFF;
  if (p.firmware_bytes == 0 || p.firmware_bytes > kSize0Limit - 4) [[unlikely]] return MmschStatus::kBadValue;
  const uint32_t fw = (p.firmware_bytes + 4 + uvd7_reg::kGpuPageBytes - 1) & ~(uvd7_reg::kGpuPageBytes - 1);
  if (fw > kSize0Limit) [[unlikely]] return MmschStatus::kBadValue;

  // Instance 0, the only UVD of Vega 10.
  constexpr uint32_t instance0_base = mmsch::kVega10UvdSegment1;
  auto r = [](uint32_t reg) { return mmsch::kVega10UvdSegment1 + reg; };
  Writer w(storage_, offset);

  // 1.
  w.read_modify_write(r(uvd7_reg::kStatus), 0xFFFFFFFFu, uvd7_reg::kStatusVcpuReportInit);
  // 2. The cache windows.
  uint32_t window_offset = 0;
  if (p.psp_loaded) {
    w.write(r(uvd7_reg::kLmiVcpuCacheBarLow), lower_32(p.firmware_tmr_address));
    w.write(r(uvd7_reg::kLmiVcpuCacheBarHigh), upper_32(p.firmware_tmr_address));
    // 13.2a: OFFSET0 is written through instance 0's register even for another instance.
    w.write(instance0_base + uvd7_reg::kVcpuCacheOffset0, 0);
  } else {
    w.write(r(uvd7_reg::kLmiVcpuCacheBarLow), lower_32(p.buffer_address));
    w.write(r(uvd7_reg::kLmiVcpuCacheBarHigh), upper_32(p.buffer_address));
    w.write(r(uvd7_reg::kVcpuCacheOffset0), uvd7_reg::kFirmwareOffset >> 3);
    window_offset = fw;
  }
  w.write(r(uvd7_reg::kVcpuCacheSize0), fw);
  const uint64_t heap = p.buffer_address + window_offset;
  const uint64_t stack = heap + uvd7_reg::kHeapBytes;
  w.write(r(uvd7_reg::kLmiVcpuCache1BarLow), lower_32(heap));
  w.write(r(uvd7_reg::kLmiVcpuCache1BarHigh), upper_32(heap));
  w.write(r(uvd7_reg::kVcpuCacheOffset1), uvd7_reg::kWindow1Offset);
  w.write(r(uvd7_reg::kVcpuCacheSize1), uvd7_reg::kHeapBytes);
  w.write(r(uvd7_reg::kLmiVcpuCache2BarLow), lower_32(stack));
  w.write(r(uvd7_reg::kLmiVcpuCache2BarHigh), upper_32(stack));
  w.write(r(uvd7_reg::kVcpuCacheOffset2), uvd7_reg::kWindow2Offset);
  w.write(r(uvd7_reg::kVcpuCacheSize2), uvd7_reg::kStackBytes + uvd7_reg::kSessionBytes * uvd7_reg::kMaxSessions);
  w.write(r(uvd7_reg::kGpScratch4), uvd7_reg::kMaxSessions);
  // 3.
  w.read_modify_write(r(uvd7_reg::kCgcCtrl), ~uvd7_reg::kCgcCtrlDynClockMode, 0);
  w.read_modify_write(r(uvd7_reg::kMastintEn), ~uvd7_reg::kMastintVcpuEn, 0);
  w.read_modify_write(r(uvd7_reg::kLmiCtrl2), ~uvd7_reg::kLmiCtrl2StallArbUmc, uvd7_reg::kLmiCtrl2StallArbUmc);
  // 4.
  w.write(r(uvd7_reg::kSoftReset), uvd7_reg::kSoftResetAllButUdec);
  w.write(r(uvd7_reg::kLmiCtrl), uvd7_reg::kLmiCtrlValue);
  w.write(r(uvd7_reg::kSoftReset), uvd7_reg::kSoftResetVcpu);
  w.write(r(uvd7_reg::kVcpuCntl), uvd7_reg::kVcpuCntlClkEn);
  // 5.
  w.read_modify_write(r(uvd7_reg::kMastintEn), ~uvd7_reg::kMastintVcpuSysEn, uvd7_reg::kMastintVcpuSysEn);
  w.read_modify_write(r(uvd7_reg::kStatus), ~uvd7_reg::kStatusVcpuReportInit, 0);
  // 6. RB_BUFSZ = log2(ring bytes); the ring size is a power of two, so ctz is that log (and the value is not zero).
  const uint32_t log2_bytes = static_cast<uint32_t>(__builtin_ctz(p.encode_ring_bytes));
  w.write(r(uvd7_reg::kRbcRbCntl), (log2_bytes & uvd7_reg::kRbcRbCntlBufSzMask) | uvd7_reg::kRbcRbCntlNoFetch);
  w.write(r(uvd7_reg::kRbBaseLo), lower_32(p.encode_ring_address));
  w.write(r(uvd7_reg::kRbBaseHi), upper_32(p.encode_ring_address));
  w.write(r(uvd7_reg::kRbSize), p.encode_ring_bytes / 4);
  // 7.
  w.write(r(uvd7_reg::kSoftReset), 0);
  w.read_modify_write(r(uvd7_reg::kLmiCtrl2), ~uvd7_reg::kLmiCtrl2StallArbUmc, 0);
  w.poll(r(uvd7_reg::kStatus), uvd7_reg::kStatusVcpuReportReady, uvd7_reg::kStatusVcpuReportReady);
  // 8.
  w.end();
  if (w.failed()) [[unlikely]] return MmschStatus::kNoSpace;

  ArrayView<uint32_t> h = header();
  h[mmsch::kHeaderUvdTableOffset] = offset;
  h[mmsch::kHeaderUvdTableSize] = w.written();
  used_ = w.position();
  uvd_appended_ = true;
  return MmschStatus::kOk;
}

MmschStatus AmdGfx9MmschTable::append_vce(const MmschVceParams& p) {
  if (!initialized_) {
    const MmschStatus status = reset();
    if (status != MmschStatus::kOk) [[unlikely]] return status;
  }
  if (vce_appended_) [[unlikely]] return MmschStatus::kAlreadyAppended;
  if (!ring_size_valid(p.ring_bytes) || !ring_address_valid(p.ring_address)) [[unlikely]] return MmschStatus::kBadValue;

  auto r = [](uint32_t reg) { return mmsch::kVega10VceSegment0 + reg; };
  const uint32_t offset = used_;
  Writer w(storage_, offset);
  auto bar40 = [](uint64_t address) { return lower_32(address >> 8); };
  auto bar64 = [](uint64_t address) { return static_cast<uint32_t>((address >> 40) & 0xFF); };

  // 1.
  w.write(r(vce4_reg::kRbBaseLo), lower_32(p.ring_address));
  w.write(r(vce4_reg::kRbBaseHi), upper_32(p.ring_address));
  w.write(r(vce4_reg::kRbSize), p.ring_bytes / 4);
  // 2.
  w.write(r(vce4_reg::kLmiCtrl), vce4_reg::kLmiCtrlValue);
  w.read_modify_write(r(vce4_reg::kLmiCacheCtrl), ~vce4_reg::kLmiCacheCtrlVcpuEn, 0);
  w.write(r(vce4_reg::kLmiSwapCntl), 0);
  w.write(r(vce4_reg::kLmiSwapCntl1), 0);
  w.write(r(vce4_reg::kLmiVmCtrl), 0);
  // 3. Window 0, then BAR1 and BAR2 at the VCE buffer, then the sizes and offsets.
  const uint64_t window0 = p.psp_loaded ? p.firmware_tmr_address : p.buffer_address;
  w.write(r(vce4_reg::kLmiVcpuCache40BitBar0), bar40(window0));
  w.write(r(vce4_reg::kLmiVcpuCache64BitBar0), bar64(window0));
  w.write(r(vce4_reg::kVcpuCacheOffset0), p.psp_loaded ? 0 : (vce4_reg::kFirmwareOffset & ~vce4_reg::kOffsetWindowMask));
  w.write(r(vce4_reg::kLmiVcpuCache40BitBar1), bar40(p.buffer_address));
  w.write(r(vce4_reg::kLmiVcpuCache64BitBar1), bar64(p.buffer_address));
  w.write(r(vce4_reg::kLmiVcpuCache40BitBar2), bar40(p.buffer_address));
  w.write(r(vce4_reg::kLmiVcpuCache64BitBar2), bar64(p.buffer_address));
  w.write(r(vce4_reg::kVcpuCacheSize0), vce4_reg::kFirmwareBytes);
  uint32_t window_offset = p.psp_loaded ? 0 : vce4_reg::kFirmwareOffset + vce4_reg::kFirmwareBytes;
  w.write(r(vce4_reg::kVcpuCacheOffset1), (window_offset & ~vce4_reg::kOffsetWindowMask) | (1u << vce4_reg::kWindowShift));
  w.write(r(vce4_reg::kVcpuCacheSize1), vce4_reg::kStackBytes);
  window_offset += vce4_reg::kStackBytes;
  w.write(r(vce4_reg::kVcpuCacheOffset2), (window_offset & ~vce4_reg::kOffsetWindowMask) | (2u << vce4_reg::kWindowShift));
  w.write(r(vce4_reg::kVcpuCacheSize2), vce4_reg::kDataBytes);
  // 4.
  w.read_modify_write(r(vce4_reg::kLmiCtrl2), ~vce4_reg::kLmiCtrl2StallArbUmc, 0);
  w.read_modify_write(r(vce4_reg::kSysIntEn), vce4_reg::kSysIntTrapInterruptEn, vce4_reg::kSysIntTrapInterruptEn);
  // 5. The first VCE_STATUS entry carries mask JOB_BUSY, data ~JOB_BUSY, the words of 13.2a (whose effect is open, gap G-MMSCHVCE).
  w.read_modify_write(r(vce4_reg::kStatus), vce4_reg::kStatusJobBusy, ~vce4_reg::kStatusJobBusy);
  w.read_modify_write(r(vce4_reg::kVcpuCntl), vce4_reg::kVcpuCntlKeepMask, vce4_reg::kVcpuCntlClkEn);
  w.read_modify_write(r(vce4_reg::kSoftReset), ~vce4_reg::kSoftResetEcpu, 0);
  // 6.
  w.poll(r(vce4_reg::kStatus), vce4_reg::kStatusFirmwareLoaded, vce4_reg::kStatusFirmwareLoaded);
  w.read_modify_write(r(vce4_reg::kStatus), ~vce4_reg::kStatusJobBusy, 0);
  w.end();
  if (w.failed()) [[unlikely]] return MmschStatus::kNoSpace;

  ArrayView<uint32_t> h = header();
  h[mmsch::kHeaderVceTableOffset] = offset;
  h[mmsch::kHeaderVceTableSize] = w.written();
  used_ = w.position();
  vce_appended_ = true;
  return MmschStatus::kOk;
}

MmschStatus mmsch_start(amd_core::AmdCoreMmio& mmio, const AmdGfx9MmschTable& table, uint64_t table_bus_address,
                        IMmschRingReset& ring) {
  if (table.chip() != Chip::kVega10) [[unlikely]] return MmschStatus::kUnsupportedChip;
  if (!table.has_uvd() && !table.has_vce()) [[unlikely]] return MmschStatus::kNotBuilt;
  if ((table_bus_address & (mmsch::kCtxAddressAlignment - 1)) != 0) [[unlikely]] return MmschStatus::kBadValue;

  const uint32_t base = mmsch::kVega10VceSegment0;
  mmio.write(base + vce4_reg::kMmschVfCtxAddrLo, lower_32(table_bus_address));
  mmio.write(base + vce4_reg::kMmschVfCtxAddrHi, upper_32(table_bus_address));
  mmio.update(base + vce4_reg::kMmschVfVmid, mmsch::kVfCtxVmidMask, 0);   // VMID 0
  mmio.write(base + vce4_reg::kMmschVfCtxSize, table.total_dwords());
  mmio.write(base + vce4_reg::kMmschVfMailboxResp, 0);
  ring.zero_ring_pointers();
  mmio.write(base + vce4_reg::kMmschVfMailboxHost, mmsch::kMailboxHostStart);

  for (uint32_t attempt = 0; attempt < mmsch::kMailboxRespPolls; ++attempt) {
    const uint32_t resp = mmio.read(base + vce4_reg::kMmschVfMailboxResp);
    if (resp == 0xFFFFFFFFu) [[unlikely]] return MmschStatus::kDeviceLost;
    if ((resp & mmsch::kMailboxRespDoneMask) == mmsch::kMailboxRespDoneMask) return MmschStatus::kOk;
    mmio.time().delay_us(mmsch::kMailboxRespPollUs);
  }
  return MmschStatus::kTimeout;
}

}  // namespace hardware::amd_gfx9
