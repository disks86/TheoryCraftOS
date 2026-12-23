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

#include "Hardware/GraphicsProcessingUnit/AMD/R300/AmdR300Cp.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R300/AmdR300Registers3d.hpp"

namespace hardware::amd_r300 {

using namespace cp_reg;
namespace wb = amd_radeon::writeback;

namespace {

constexpr uint32_t kRingAlign = 16;
constexpr uint32_t kMaxRingWords = 1u << 23;
constexpr uint32_t kTestValue = 0xDEADBEEFu, kTestStart = 0xCAFEDEADu;
constexpr uint64_t kPageBytes = 4096, kFourGiB = 1ull << 32;
constexpr uint32_t kBlitMaxPages = 8191, kBlitPitch = 4096 / 64, kBlitStridePixels = 1024;
constexpr uint32_t kBlitControl = 0x52CC36FFu, kBlitClipBr = 0x1FFFu | (0x1FFFu << 16);
constexpr uint32_t kDmaMaxBytes = 0x1FFFFF, kDmaFlags = (1u << 31) | (1u << 30);

uint32_t be32(ConstByteView bytes, uint64_t offset) {
  return uint32_t{bytes[offset]} << 24 | uint32_t{bytes[offset + 1]} << 16 | uint32_t{bytes[offset + 2]} << 8 | uint32_t{bytes[offset + 3]};
}

CpStatus status_of(amd_radeon::RingStatus status) {
  switch (status) {
    case amd_radeon::RingStatus::Ok: return CpStatus::Ok;
    case amd_radeon::RingStatus::NoRoom: return CpStatus::RingFull;
    case amd_radeon::RingStatus::TooBig: return CpStatus::BadRing;
    default: return CpStatus::NotRunning;
  }
}

bool scratch_index(uint32_t reg, uint32_t* index) {
  if (reg < kScratchReg0 || (reg & 3u) != 0) [[unlikely]] return false;
  *index = (reg - kScratchReg0) / 4;
  return *index < 8;
}

}  // namespace

uint32_t AmdR300Cp::ring_bufsz(uint32_t ring_bytes) {
  const uint32_t qwords = ring_bytes / 8;
  if (qwords <= 1) return 0;
  return 32u - static_cast<uint32_t>(__builtin_clz(qwords - 1));   // ceil(log2(qwords))
}

CpStatus AmdR300Cp::load_microcode(ConstByteView image, bool* gui_idle_timeout) {
  if (image.size() == 0 || image.size() % 8 != 0 || image.size() > 0x10000) [[unlikely]] return CpStatus::BadMicrocode;
  const bool timeout = access_.wait_gui_idle() != Wait::Ok;
  if (gui_idle_timeout) *gui_idle_timeout = timeout;
  access_.write(kCpMeRamAddr, 0);
  for (uint64_t offset = 0; offset < image.size(); offset += 8) {
    access_.write(kCpMeRamDatah, be32(image, offset));
    access_.write(kCpMeRamDatal, be32(image, offset + 4));
  }
  return CpStatus::Ok;
}

CpStatus AmdR300Cp::start(ArrayView<uint32_t> ring, uint64_t ring_gpu, ByteView writeback, uint64_t writeback_gpu) {
  const uint64_t words = ring.size();
  if (words < 16 || words > kMaxRingWords || (words & (words - 1)) != 0 || ring_gpu >= kFourGiB || (ring_gpu & 0xFFFu) != 0) [[unlikely]]
    return CpStatus::BadRing;
  const bool use_writeback = writeback.size() != 0;
  if (use_writeback && (writeback.size() < wb::kPageBytes || writeback_gpu >= kFourGiB || (writeback_gpu & 0xFFFu) != 0)) [[unlikely]]
    return CpStatus::BadRing;
  if (!ring_.init(ring, packet::kType2, kRingAlign)) [[unlikely]] return CpStatus::BadRing;
  writeback_ = use_writeback ? writeback : ByteView();

  uint32_t cntl = ring_bufsz(static_cast<uint32_t>(words * 4)) | kRbBlockSize | kRbMaxFetch;
#if __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__
  cntl |= kRbBufSwap32;
#endif
  access_.write(kCpRbWptrDelay, 64);
  access_.write(kCpRbCntl, cntl | kRbNoUpdate);
  access_.write(kCpRbBase, static_cast<uint32_t>(ring_gpu));
  access_.write(kCpRbCntl, cntl | kRbRptrWrEna | kRbNoUpdate);
  access_.write(kCpRbRptrWr, 0);
  access_.write(kCpRbWptr, 0);
  access_.write(kCpRbRptrAddr, static_cast<uint32_t>((writeback_gpu + wb::kCpRptr) >> 2));
  access_.write(kScratchAddr, static_cast<uint32_t>(writeback_gpu + wb::kScratch));
  if (use_writeback) {
    access_.write(kScratchUmsk, 0xFF);
  } else {
    cntl |= kRbNoUpdate;
    access_.write(kScratchUmsk, 0);
  }
  access_.write(kCpRbCntl, cntl);
  access_.time().delay_us(10);
  access_.write(kCpCsqMode, (16u << 8) | 80u);
  access_.write(kCpRbWptrDelay, 0);
  access_.write(kCpCsqMode, 0x00004D4Du);
  access_.write(kCpCsqCntl, 4u << 28);
  rb_cntl_ = cntl;
  running_ = true;
  return CpStatus::Ok;
}

Wait AmdR300Cp::stop() {
  const Wait cp = access_.wait_cp_idle();
  access_.write(kCpCsqMode, 0);
  access_.write(kCpCsqCntl, 0);
  access_.write(kScratchUmsk, 0);
  const Wait gui = access_.wait_gui_idle();
  running_ = false;
  return cp == Wait::Ok && gui == Wait::Ok ? Wait::Ok : Wait::Timeout;
}

uint32_t AmdR300Cp::read_rptr() {
  uint32_t value = 0;
  if (writeback_.size() != 0 && wb::read(ConstByteView(writeback_), wb::kCpRptr, &value)) return value;
  return access_.read(kCpRbRptr);
}

void AmdR300Cp::write_wptr(uint32_t wptr) {
  access_.write(kCpRbWptr, wptr);
  (void)access_.read(kCpRbWptr);   // posts the write
}

uint32_t AmdR300Cp::read_scratch(uint32_t scratch_reg) {
  uint32_t index = 0, value = 0;
  if (writeback_.size() != 0 && scratch_index(scratch_reg, &index) && wb::read(ConstByteView(writeback_), wb::kScratch + 4 * index, &value))
    return value;
  return access_.read(scratch_reg);
}

CpStatus AmdR300Cp::reserve(uint32_t words) {
  if (!running_) [[unlikely]] return CpStatus::NotRunning;
  return status_of(ring_.try_allocate(words));
}

CpStatus AmdR300Cp::emit_ring_start(uint32_t pipes, uint32_t tile_config) {
  struct Write {
    uint32_t reg, value;
  };
  const bool r500 = access_.chip().r500_group();
  const uint32_t flush_free_color = 0xA, flush_free_z = 0x3, idle_clean = kWait2dIdleClean | kWait3dIdleClean;
  const uint32_t mspos0 = (6u << r3d::kR300GbMspos0MsX0Shift) | (6u << r3d::kR300GbMspos0MsY0Shift) | (6u << r3d::kR300GbMspos0MsX1Shift) |
                          (6u << r3d::kR300GbMspos0MsY1Shift) | (6u << r3d::kR300GbMspos0MsX2Shift) | (6u << r3d::kR300GbMspos0MsY2Shift) |
                          (6u << r3d::kR300GbMspos0Msbd0Y) | (6u << r3d::kR300GbMspos0Msbd0X);
  const uint32_t mspos1 = (6u << r3d::kR300GbMspos1MsX3Shift) | (6u << r3d::kR300GbMspos1MsY3Shift) | (6u << r3d::kR300GbMspos1MsX4Shift) |
                          (6u << r3d::kR300GbMspos1MsY4Shift) | (6u << r3d::kR300GbMspos1MsX5Shift) | (6u << r3d::kR300GbMspos1MsY5Shift) |
                          (6u << r3d::kR300GbMspos1Msbd1);
  Write writes[22];
  uint32_t n = 0;
  writes[n++] = {kIsyncCntl, 0x33u};
  if (!r500) writes[n++] = {kGbTileConfig, tile_config};
  writes[n++] = {kWaitUntil, idle_clean};
  writes[n++] = {kDstPipeConfig, 1u << 31};
  writes[n++] = {kGbSelect, 0};
  writes[n++] = {kGbEnable, 0};
  if (r500) {
    writes[n++] = {kSuRegDest, (1u << (pipes & 7u)) - 1};
    writes[n++] = {kVapIndexOffset, 0};
  }
  writes[n++] = {kRb3dDstcacheCtlstat, flush_free_color};
  writes[n++] = {kZbZcacheCtlstat, flush_free_z};
  writes[n++] = {kWaitUntil, idle_clean};
  writes[n++] = {kGbAaConfig, 0};
  writes[n++] = {kRb3dDstcacheCtlstat, flush_free_color};
  writes[n++] = {kZbZcacheCtlstat, flush_free_z};
  writes[n++] = {kGbMspos0, mspos0};
  writes[n++] = {kGbMspos1, mspos1};
  writes[n++] = {kGaEnhance, 0x3};
  writes[n++] = {kGaPolyMode, r3d::kR300GaPolyModeFrontPtypeTri | r3d::kR300GaPolyModeBackPtypeTri};
  writes[n++] = {kGaRoundMode, r3d::kR300GaRoundModeGeometryRoundNearest | r3d::kR300GaRoundModeColorRoundNearest};
  if (r500) writes[n++] = {kR500Unnamed20C8, 0};   // purpose unknown (open gap): written 0 as the reference does
  const CpStatus status = reserve(n * 2);
  if (status != CpStatus::Ok) [[unlikely]] return status;
  for (uint32_t i = 0; i < n; ++i) reg(writes[i].reg, writes[i].value);
  ring_.commit(false);
  return CpStatus::Ok;
}

CpStatus AmdR300Cp::ring_test(uint32_t scratch_reg) {
  uint32_t index = 0;
  if (!scratch_index(scratch_reg, &index)) [[unlikely]] return CpStatus::BadRing;
  access_.write(scratch_reg, kTestStart);
  const CpStatus status = reserve(2);
  if (status != CpStatus::Ok) [[unlikely]] return status;
  reg(scratch_reg, kTestValue);
  ring_.commit(false);
  if (access_.poll_register(scratch_reg, 0xFFFFFFFFu, kTestValue) != Wait::Ok) [[unlikely]] return CpStatus::Timeout;
  return CpStatus::Ok;
}

CpStatus AmdR300Cp::emit_indirect_buffer(uint64_t gpu, uint32_t dwords, uint32_t position_scratch) {
  if (gpu >= kFourGiB || dwords == 0 || (gpu & 3u) != 0) [[unlikely]] return CpStatus::BadRing;
  const bool attribute = position_scratch != 0;
  const CpStatus status = reserve(attribute ? 5 : 3);
  if (status != CpStatus::Ok) [[unlikely]] return status;
  if (attribute) reg(position_scratch, (ring_.wptr() + 2 + 3) & ring_.mask());
  ring_.write(packet::type0(kCpIbBase, 2));
  ring_.write(static_cast<uint32_t>(gpu));
  ring_.write(dwords);
  ring_.commit(false);
  return CpStatus::Ok;
}

CpStatus AmdR300Cp::ib_test(uint32_t scratch_reg, ArrayView<uint32_t> ib, uint64_t ib_gpu) {
  uint32_t index = 0;
  if (!scratch_index(scratch_reg, &index) || ib.size() < 8) [[unlikely]] return CpStatus::BadRing;
  access_.write(scratch_reg, kTestStart);
  ib[0] = packet::type0(scratch_reg, 1);
  ib[1] = kTestValue;
  for (uint32_t i = 2; i < 8; ++i) ib[i] = packet::kType2;
  __atomic_thread_fence(__ATOMIC_SEQ_CST);
  const CpStatus status = emit_indirect_buffer(ib_gpu, 8);
  if (status != CpStatus::Ok) [[unlikely]] return status;
  if (access_.poll_register(scratch_reg, 0xFFFFFFFFu, kTestValue) != Wait::Ok) [[unlikely]] return CpStatus::Timeout;
  return CpStatus::Ok;
}

CpStatus AmdR300Cp::emit_fence(uint32_t fence_scratch, uint32_t seq, uint32_t host_path_cntl) {
  uint32_t index = 0;
  if (!scratch_index(fence_scratch, &index)) [[unlikely]] return CpStatus::BadRing;
  const CpStatus status = reserve(18);
  if (status != CpStatus::Ok) [[unlikely]] return status;
  reg(kScScissorsTl, 0);
  reg(kScScissorsBr, 0);
  reg(kRb3dDstcacheCtlstat, 0x2);
  reg(kZbZcacheCtlstat, 0x1);
  reg(kWaitUntil, kWait3dIdleClean | kWait2dIdleClean | kWaitGuiDmaIdle);
  reg(kHostPathCntl, host_path_cntl | kHdpReadBufferInvalidate);
  reg(kHostPathCntl, host_path_cntl);
  reg(fence_scratch, seq);
  reg(kGenIntStatus, kSwIntFire);
  ring_.commit(false);
  return CpStatus::Ok;
}

CpStatus AmdR300Cp::emit_page_copy(uint64_t src_gpu, uint64_t dst_gpu, uint64_t pages) {
  if (pages == 0 || (src_gpu & 0xFFFu) != 0 || (dst_gpu & 0xFFFu) != 0) [[unlikely]] return CpStatus::BadRing;
  if (pages > (kFourGiB - src_gpu) / kPageBytes || pages > (kFourGiB - dst_gpu) / kPageBytes || src_gpu >= kFourGiB || dst_gpu >= kFourGiB)
      [[unlikely]]
    return CpStatus::BadRing;
  const uint64_t chunks = (pages + kBlitMaxPages - 1) / kBlitMaxPages;
  const uint64_t words = chunks * 10 + 4;
  if (words >= ring_.size_words()) [[unlikely]] return CpStatus::BadRing;
  const CpStatus status = reserve(static_cast<uint32_t>(words));
  if (status != CpStatus::Ok) [[unlikely]] return status;
  uint64_t remaining = pages;
  while (remaining != 0) {
    const uint32_t chunk = static_cast<uint32_t>(remaining < kBlitMaxPages ? remaining : kBlitMaxPages);
    remaining -= chunk;
    const uint64_t offset = remaining * kPageBytes;
    ring_.write(packet::type3(packet::kBitbltMulti, 9));
    ring_.write(kBlitControl);
    ring_.write((kBlitPitch << 22) | static_cast<uint32_t>((src_gpu + offset) >> 10));
    ring_.write((kBlitPitch << 22) | static_cast<uint32_t>((dst_gpu + offset) >> 10));
    ring_.write(kBlitClipBr);
    ring_.write(0);
    ring_.write(kBlitClipBr);
    ring_.write(0);
    ring_.write(0);
    ring_.write(chunk | (kBlitStridePixels << 16));
  }
  reg(kDstcacheCtlstat, 0xF);
  reg(kWaitUntil, kWait2dIdleClean | kWaitHostIdleClean | kWaitGuiDmaIdle);
  ring_.commit(false);
  return CpStatus::Ok;
}

CpStatus AmdR300Cp::emit_dma_copy(uint64_t src_gpu, uint64_t dst_gpu, uint64_t bytes) {
  if (access_.chip().group() != Group::Rs690) [[unlikely]] return CpStatus::BadRing;
  if (bytes == 0 || src_gpu >= kFourGiB || dst_gpu >= kFourGiB || bytes > kFourGiB - src_gpu || bytes > kFourGiB - dst_gpu) [[unlikely]]
    return CpStatus::BadRing;
  const uint64_t chunks = (bytes + kDmaMaxBytes - 1) / kDmaMaxBytes;
  const uint64_t words = chunks * 4 + 4;
  if (words >= ring_.size_words()) [[unlikely]] return CpStatus::BadRing;
  const CpStatus status = reserve(static_cast<uint32_t>(words));
  if (status != CpStatus::Ok) [[unlikely]] return status;
  reg(kWaitUntil, kWait2dIdleClean);
  uint64_t src = src_gpu, dst = dst_gpu, left = bytes;
  while (left != 0) {
    const uint32_t chunk = static_cast<uint32_t>(left < kDmaMaxBytes ? left : kDmaMaxBytes);
    ring_.write(packet::type0(kCpDmaSrc, 3));
    ring_.write(static_cast<uint32_t>(src));
    ring_.write(static_cast<uint32_t>(dst));
    ring_.write(chunk | kDmaFlags);
    src += chunk, dst += chunk, left -= chunk;
  }
  reg(kWaitUntil, kWaitGuiDmaIdle);
  ring_.commit(false);
  return CpStatus::Ok;
}

CpStatus AmdR300Cp::emit_resync(uint32_t scratch_reg) {
  uint32_t index = 0;
  if (!scratch_index(scratch_reg, &index)) [[unlikely]] return CpStatus::BadRing;
  const CpStatus status = reserve(3);
  if (status != CpStatus::Ok) [[unlikely]] return status;
  ring_.write(packet::type0(kCpResyncAddr, 2));
  ring_.write(scratch_reg);
  ring_.write(kTestValue);
  ring_.commit(false);
  return CpStatus::Ok;
}

CpStatus AmdR300Cp::emit_dc_finish() {
  const CpStatus status = reserve(2);
  if (status != CpStatus::Ok) [[unlikely]] return status;
  reg(kRb3dDstcacheCtlstat, 1u << 4);
  ring_.commit(false);
  return CpStatus::Ok;
}

bool AmdR300FenceSource::locked_up() {
  const uint32_t rptr = cp_.read_rptr();
  const uint64_t now = access_.time().now_us();
  if ((access_.read(mmio::kRbbmStatus) & mmio::kRbbmGuiActive) == 0) {
    cp_.ring().lockup_reset(rptr, now);
    return false;
  }
  return cp_.ring().lockup_check(rptr, now, timeout_us_, outstanding_);
}

}  // namespace hardware::amd_r300
