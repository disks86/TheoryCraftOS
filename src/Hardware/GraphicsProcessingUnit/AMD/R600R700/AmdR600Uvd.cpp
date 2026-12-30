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

#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Uvd.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Cp.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Registers.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonFirmware.hpp"
#include "Utility/ByteStream.hpp"

namespace hardware::amd_r600 {

namespace {

namespace uvd = amd_radeon::uvd;
using amd_radeon::RingIndex;
using amd_radeon::UvdVersion;

constexpr uint64_t kPage = uvd::kGpuPage;
constexpr uint64_t kMaxAddress = uvd::kMaxAddress;

UvdVersion version_of(const AmdR600Chip& chip) {
  switch (chip.uvd()) {
    case AmdR600Uvd::None: return UvdVersion::None;
    case AmdR600Uvd::V1_0: return UvdVersion::V1_0;
    case AmdR600Uvd::V2_2: return UvdVersion::V2_2;
  }
  return UvdVersion::None;
}

// The little-endian word of `bytes` at `offset`, zero-padded past the end (the last word of an image whose size is not a multiple of 4).
uint32_t le32_padded(ConstByteView bytes, uint64_t offset) {
  uint32_t value = 0;
  for (uint32_t i = 0; i < 4; ++i) {
    const uint64_t at = offset + i;
    const uint32_t byte = at < bytes.size() ? bytes[at] : 0u;
    value |= byte << (8 * i);
  }
  return value;
}

// Words of the kernel's create message (RadeonKmsCore 13.1); every other word of the page is 0.
constexpr uint32_t kCreateWidth = 0x780, kCreateHeight = 0x440, kCreateWord10 = 0x01B37000;

}  // namespace

const char* uvd_status_name(AmdR600UvdStatus status) {
  switch (status) {
    case AmdR600UvdStatus::Ok: return "ok";
    case AmdR600UvdStatus::Absent: return "no UVD";
    case AmdR600UvdStatus::NoFirmware: return "UVD firmware missing";
    case AmdR600UvdStatus::BadFirmware: return "UVD firmware unusable";
    case AmdR600UvdStatus::NotFetched: return "UVD firmware not fetched";
    case AmdR600UvdStatus::BadBuffer: return "UVD buffer unusable";
    case AmdR600UvdStatus::BadRing: return "UVD ring unusable";
    case AmdR600UvdStatus::NoMemory: return "UVD memory not set";
    case AmdR600UvdStatus::NotResponding: return "UVD VCPU not responding";
    case AmdR600UvdStatus::ClockFailed: return "UVD clocks failed";
    case AmdR600UvdStatus::RingTestFailed: return "UVD ring test failed";
    case AmdR600UvdStatus::IbTestFailed: return "UVD IB test failed";
    case AmdR600UvdStatus::NotStarted: return "UVD not started";
    case AmdR600UvdStatus::DeviceLost: return "device lost";
  }
  return "unknown";
}

AmdR600UvdEngine::AmdR600UvdEngine(AmdR600Mmio& mmio, allocators::IAllocator& allocator)
    : mmio_(mmio),
      version_(version_of(mmio.chip())),
      image_(allocator),
      ring_hardware_(mmio.radeon()),
      ring_(ring_hardware_),
      fence_source_(*this),
      fences_(fence_source_) {}

AmdR600UvdStatus AmdR600UvdEngine::fetch(driver::IFirmwareSource& source) {
  clear();
  if (!present()) return AmdR600UvdStatus::Absent;
  const char* name = mmio_.chip().firmware_names().uvd;
  if (name == nullptr) [[unlikely]] return AmdR600UvdStatus::Absent;
  if (!source.read(StringView(name), image_)) {   // a machine without the file: an ordinary outcome, UVD stays off
    image_.clear();
    return AmdR600UvdStatus::NoFirmware;
  }
  amd_radeon::UvdFirmware firmware;
  if (!amd_radeon::select_uvd_firmware(mmio_.chip().radeon().family(), ConstByteView(), image_.view(), &firmware)) [[unlikely]] {
    image_.clear();
    return AmdR600UvdStatus::BadFirmware;
  }
  uint64_t bytes = 0;
  if (!amd_radeon::uvd_firmware_buffer_bytes(firmware.image.size(), firmware.max_sessions, &bytes)) [[unlikely]] {
    image_.clear();
    return AmdR600UvdStatus::BadFirmware;
  }
  firmware_ = firmware;
  engine_.emplace(mmio_.radeon(), firmware_);
  return AmdR600UvdStatus::Ok;
}

void AmdR600UvdEngine::clear() {
  packets_.reset();
  engine_.reset();
  firmware_ = amd_radeon::UvdFirmware{};
  image_.clear();
  buffer_ = nullptr;
  buffer_mc_ = 0;
  ring_words_ = ArrayView<uint32_t>();
  ring_gpu_ = 0;
  started_ = false;
}

uint64_t AmdR600UvdEngine::buffer_bytes() const { return engine_.has_value() ? engine_.value().buffer_bytes() : 0; }

uint64_t AmdR600UvdEngine::buffer_alignment() const {
  const uint64_t bytes = buffer_bytes();
  if (bytes == 0) [[unlikely]] return 0;
  uint64_t alignment = kPage;
  while (alignment < bytes) alignment <<= 1;   // bytes is a few MiB at most (uvd_firmware_buffer_bytes): no wrap
  return alignment;
}

AmdR600UvdStatus AmdR600UvdEngine::set_memory(driver::IRegisterSpace& buffer, uint64_t buffer_mc, ArrayView<uint32_t> ring, uint64_t ring_gpu) {
  if (!engine_.has_value()) [[unlikely]] return AmdR600UvdStatus::NotFetched;
  const uint64_t bytes = buffer_bytes();
  if (buffer.length() < bytes || (buffer_mc & (kPage - 1)) != 0 || buffer_mc > kMaxAddress || bytes > kMaxAddress - buffer_mc) [[unlikely]] {
    return AmdR600UvdStatus::BadBuffer;
  }
  // 13.1: one 256 MiB segment (UVD_LMI_ADDR_EXT holds bits 31:28 for the whole buffer).
  if ((buffer_mc >> uvd::kSegmentShift) != ((buffer_mc + bytes - 1) >> uvd::kSegmentShift)) [[unlikely]] return AmdR600UvdStatus::BadBuffer;
  if (ring.size() * 4 != kUvdRingBytes || (ring_gpu & 0xFF) != 0 || ring_gpu > kMaxAddress || kUvdRingBytes > kMaxAddress - ring_gpu) [[unlikely]] {
    return AmdR600UvdStatus::BadRing;
  }
  if (!ring_.init(ring, amd_radeon::uvd_packet::kNop, kUvdRingAlignWords)) [[unlikely]] return AmdR600UvdStatus::BadRing;
  buffer_ = &buffer;
  buffer_mc_ = buffer_mc;
  ring_words_ = ring;
  ring_gpu_ = ring_gpu;
  packets_.emplace(version_, buffer_mc + fence_offset());
  return AmdR600UvdStatus::Ok;
}

AmdR600UvdStatus AmdR600UvdEngine::load() {
  if (!engine_.has_value()) [[unlikely]] return AmdR600UvdStatus::NotFetched;
  if (buffer_ == nullptr) [[unlikely]] return AmdR600UvdStatus::NoMemory;
  amd_radeon::UvdCacheWindows windows;
  if (!amd_radeon::uvd_cache_windows(version_, buffer_mc_, firmware_, &windows)) [[unlikely]] return AmdR600UvdStatus::BadFirmware;
  uint32_t chip_id = 0;
  if (version_ == UvdVersion::V2_2 && !amd_radeon::uvd_chip_id(mmio_.chip().radeon().family(), &chip_id)) [[unlikely]] {
    return AmdR600UvdStatus::Absent;
  }
  // The firmware at offset 0 as the file holds it, then zeros to the end of the buffer (heap, stack, sessions, the fence word and the
  // message page), one 32-bit write at a time through the BAR window.
  const ConstByteView image = firmware_.image;
  const uint64_t bytes = buffer_bytes();
  for (uint64_t offset = 0; offset < bytes; offset += 4) {
    buffer_->write(offset, 4, offset < image.size() ? le32_padded(image, offset) : 0u);
  }
  // A window that reads all-ones where the copy wrote something else is not reaching VRAM (a powered-off or removed card).
  const uint32_t first = le32_padded(image, 0);
  if (first != 0xFFFFFFFFu && buffer_->read(0, 4) == 0xFFFFFFFFu) [[unlikely]] return AmdR600UvdStatus::DeviceLost;
  for (uint32_t i = 0; i < 3; ++i) {
    mmio_.write(windows.registers + 8 * i, windows.offset[i]);
    mmio_.write(windows.registers + 8 * i + 4, windows.size[i]);
  }
  mmio_.write(r6::kUvdLmiAddrExt, windows.lmi_addr_ext);
  mmio_.write(r6::kUvdLmiExt40Addr, windows.lmi_ext40);
  if (version_ == UvdVersion::V1_0) {
    mmio_.write(r6::kUvdFwStart, first);
  } else {
    mmio_.write(r7::kUvdVcpuChipId, chip_id);
  }
  return AmdR600UvdStatus::Ok;
}

AmdR600UvdStatus AmdR600UvdEngine::start(IAmdR600UvdClocks& clocks) {
  if (!engine_.has_value()) [[unlikely]] return AmdR600UvdStatus::NotFetched;
  if (buffer_ == nullptr || !ring_.ready()) [[unlikely]] return AmdR600UvdStatus::NoMemory;
  amd_radeon::AmdRadeonUvd& engine = engine_.value();
  started_ = false;
  // Step 1: the bring-up clocks.
  const bool early = mmio_.chip().radeon().before(amd_radeon::Family::RV740);
  const uint32_t vclk = early ? uvd::kInitClockBeforeRv740 : uvd::kDecodeVclk;
  const uint32_t dclk = early ? uvd::kInitClockBeforeRv740 : uvd::kDecodeDclk;
  if (!clocks.set_uvd_clocks(vclk, dclk)) [[unlikely]] {
    (void)clocks.set_uvd_clocks(0, 0);
    return AmdR600UvdStatus::ClockFailed;
  }
  // Steps 2 to 12.
  uint32_t wptr = 0;
  AmdR600UvdStatus status = AmdR600UvdStatus::Ok;
  switch (engine.start(ring_gpu_, static_cast<uint32_t>(kUvdRingBytes), &wptr)) {
    case amd_radeon::UvdStatus::Ok: break;
    case amd_radeon::UvdStatus::NotResponding: status = AmdR600UvdStatus::NotResponding; break;
    default: status = AmdR600UvdStatus::BadRing; break;
  }
  if (status == AmdR600UvdStatus::Ok && !ring_.restart_at(wptr & ring_.mask())) [[unlikely]] {
    engine.stop();
    status = AmdR600UvdStatus::BadRing;
  }
  // Step 13: the ring test, then the initial semaphore packets.
  if (status == AmdR600UvdStatus::Ok) {
    amd_radeon::AmdRadeonUvdScratch scratch(mmio_.radeon());
    if (amd_radeon::run_ring_test(ring_, scratch, mmio_.time()) != amd_radeon::RingTestStatus::Passed) [[unlikely]] {
      status = AmdR600UvdStatus::RingTestFailed;
    } else if (engine.emit_init(ring_) != amd_radeon::UvdStatus::Ok) [[unlikely]] {
      status = AmdR600UvdStatus::RingTestFailed;
    }
    if (status != AmdR600UvdStatus::Ok) [[unlikely]] engine.stop();
  }
  // The clocks go down again whatever happened (VCLK = DCLK = 0 puts the UPLL to sleep); the first decode raises them.
  if (!clocks.set_uvd_clocks(0, 0) && status == AmdR600UvdStatus::Ok) [[unlikely]] {
    engine.stop();
    status = AmdR600UvdStatus::ClockFailed;
  }
  if (status != AmdR600UvdStatus::Ok) [[unlikely]] return status;
  // The chip fixes after a successful start (13.1, 16).
  engine.apply_chip_fixes();
  fences_.clear_reset();
  ring_.lockup_reset(ring_hardware_.read_rptr(), mmio_.time().now_us());
  started_ = true;
  return AmdR600UvdStatus::Ok;
}

void AmdR600UvdEngine::stop() {
  if (engine_.has_value() && started_) engine_.value().stop();
  started_ = false;
  fences_.force_complete_failed();
}

// --- Fences

uint32_t AmdR600UvdEngine::FenceSource::read_fence_slot() {
  if (uvd_.buffer_ == nullptr) [[unlikely]] return 0;
  return static_cast<uint32_t>(uvd_.buffer_->read(uvd_.fence_offset(), 4));
}

bool AmdR600UvdEngine::FenceSource::locked_up() {
  // UVD has no busy bit the document names: a ring whose read pointer has not moved for the lockup time with a fence outstanding
  // (this is only asked while one is) is locked up.
  if (!uvd_.started_) return false;
  return uvd_.ring_.lockup_check(uvd_.ring_hardware_.read_rptr() & uvd_.ring_.mask(), uvd_.mmio_.time().now_us(), kLockupTimeoutUs, true);
}

// --- Kernel messages (RadeonKmsCore 13.1)

bool AmdR600UvdEngine::write_message(uint32_t type, uint32_t handle) {
  if (buffer_ == nullptr || buffer_bytes() < kPage) [[unlikely]] return false;
  const uint64_t page = message_offset();
  for (uint64_t offset = 0; offset < kPage; offset += 4) buffer_->write(page + offset, 4, 0);
  buffer_->write(page + 0, 4, uvd::kMessageBytes);
  buffer_->write(page + 4, 4, type);
  buffer_->write(page + 8, 4, handle);
  if (type == uvd::kMessageCreate) {
    buffer_->write(page + 7 * 4, 4, kCreateWidth);
    buffer_->write(page + 8 * 4, 4, kCreateHeight);
    buffer_->write(page + 10 * 4, 4, kCreateWord10);
  }
  return true;
}

AmdR600UvdStatus AmdR600UvdEngine::send_message(amd_radeon::AmdRadeonScheduler& scheduler, amd_radeon::AmdRadeonIbPool& pool, uint32_t type,
                                          uint32_t handle) {
  // (message_lock_ held by the caller: the page stays this message's until the VCPU has read it)
  if (!write_message(type, handle)) [[unlikely]] return AmdR600UvdStatus::NoMemory;
  amd_radeon::PoolAllocation piece;
  if (pool.allocate(uvd::kMessageIbWords * 4, amd_radeon::ib_pool::kAlignment, &piece) != amd_radeon::PoolStatus::Ok) [[unlikely]] {
    return AmdR600UvdStatus::IbTestFailed;
  }
  const uint32_t words = amd_radeon::AmdRadeonUvd::write_message_ib(piece.words, buffer_mc_ + message_offset());
  if (words == 0) [[unlikely]] {
    pool.release(piece, amd_radeon::RingFence{});
    return AmdR600UvdStatus::IbTestFailed;
  }
  amd_radeon::IbSubmission submission;
  submission.ring = RingIndex::Uvd;
  submission.address = piece.gpu_address;
  submission.words = words;
  amd_radeon::AmdRadeonSync sync;
  amd_radeon::RingFence fence;
  if (scheduler.schedule(submission, sync, &fence) != amd_radeon::ScheduleStatus::Ok) [[unlikely]] {
    pool.release(piece, amd_radeon::RingFence{});
    return AmdR600UvdStatus::IbTestFailed;
  }
  const amd_radeon::ScheduleStatus waited = scheduler.wait(fence, kUvdMessageTimeoutUs);
  pool.release(piece, fence);
  if (waited != amd_radeon::ScheduleStatus::Ok) [[unlikely]] return AmdR600UvdStatus::IbTestFailed;
  return AmdR600UvdStatus::Ok;
}

AmdR600UvdStatus AmdR600UvdEngine::ib_test(amd_radeon::AmdRadeonScheduler& scheduler, amd_radeon::AmdRadeonIbPool& pool,
                                     IAmdR600UvdClocks& clocks) {
  if (!started_) [[unlikely]] return AmdR600UvdStatus::NotStarted;
  // One test at a time: the message page is shared, and another test must not lower the clocks under this one's messages.
  kernel::ScopedMutex guard(message_lock_);
  if (!clocks.set_uvd_clocks(uvd::kDecodeVclk, uvd::kDecodeDclk)) [[unlikely]] {
    (void)clocks.set_uvd_clocks(0, 0);
    return AmdR600UvdStatus::ClockFailed;
  }
  AmdR600UvdStatus status = send_message(scheduler, pool, uvd::kMessageCreate, kUvdTestHandle);
  if (status == AmdR600UvdStatus::Ok) status = send_message(scheduler, pool, uvd::kMessageDestroy, kUvdTestHandle);
  if (!clocks.set_uvd_clocks(0, 0) && status == AmdR600UvdStatus::Ok) [[unlikely]] status = AmdR600UvdStatus::ClockFailed;
  return status;
}

AmdR600UvdStatus AmdR600UvdEngine::destroy_session(amd_radeon::AmdRadeonScheduler& scheduler, amd_radeon::AmdRadeonIbPool& pool,
                                                   uint32_t handle) {
  if (!started_) [[unlikely]] return AmdR600UvdStatus::NotStarted;
  kernel::ScopedMutex guard(message_lock_);   // the message page is shared with the IB test
  return send_message(scheduler, pool, uvd::kMessageDestroy, handle);
}

UniquePointer<IAmdR600UvdBlock> make_uvd_engine(AmdR600Mmio& mmio, allocators::IAllocator& allocator) {
  return UniquePointer<IAmdR600UvdBlock>::make_as<AmdR600UvdEngine>(allocator, mmio, allocator);
}

}  // namespace hardware::amd_r600
