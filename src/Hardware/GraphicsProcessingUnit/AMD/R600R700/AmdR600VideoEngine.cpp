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

#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600VideoEngine.hpp"

namespace hardware::amd_r600 {

namespace {
constexpr uint64_t kPage = 4096;
constexpr uint64_t kClientBit = 1ull << 63;

bool in_one_segment(uint64_t gpu, uint64_t bytes) { return bytes != 0 && (gpu >> kUvdSegmentShift) == ((gpu + bytes - 1) >> kUvdSegmentShift); }
}  // namespace

const char* video_job_name(AmdR600VideoJob job) {
  switch (job) {
    case AmdR600VideoJob::Ok: return "ok";
    case AmdR600VideoJob::NotRunning: return "UVD not running";
    case AmdR600VideoJob::ClockFailed: return "decode clocks failed";
    case AmdR600VideoJob::Refused: return "refused by the stream check";
    case AmdR600VideoJob::NoMemory: return "no room for the IB";
    case AmdR600VideoJob::Failed: return "not scheduled";
  }
  return "?";
}

// The stream check's view of the IB's relocations: the session's buffers by index.
class AmdR600VideoEngine::Relocs final : public IAmdR600UvdCsBuffers {
 public:
  Relocs(AmdR600VideoEngine& engine, ArrayView<const AmdR600VideoBuffer* const> list) : engine_(engine), list_(list) {}
  bool buffer(uint32_t index, AmdR600UvdCsBuffer* out) override {
    if (index >= list_.size() || list_[index] == nullptr || !list_[index]->valid()) [[unlikely]] return false;
    out->gpu_address = list_[index]->gpu();
    out->bytes = list_[index]->bytes();
    return true;
  }
  bool read(uint32_t index, uint64_t offset, ByteView out) override {
    if (index >= list_.size() || list_[index] == nullptr) [[unlikely]] return false;
    return engine_.read(*list_[index], offset, out);
  }

 private:
  AmdR600VideoEngine& engine_;
  ArrayView<const AmdR600VideoBuffer* const> list_;
};

AmdR600VideoEngine::AmdR600VideoEngine(allocators::IAllocator& allocator, const AmdR600Chip& chip, AmdR600Asic& asic,
                                       IAmdR600UvdBlock& uvd, IAmdR600UvdSubmissions& submissions, driver::IRegisterSpace& bar0,
                                       uint64_t visible_bytes)
    : allocator_(allocator), chip_(chip), asic_(asic), uvd_(uvd), submissions_(submissions), bar0_(bar0),
      visible_bytes_(visible_bytes < bar0.length() ? visible_bytes : bar0.length()), quarantine_(allocator) {}

AmdR600VideoEngine::~AmdR600VideoEngine() { release_quarantine(); }

bool AmdR600VideoEngine::usable() const { return asic_.running() && !asic_.suspended() && uvd_.started() && uvd_.buffer_mc() != 0; }

bool AmdR600VideoEngine::vram_window(uint64_t mc, uint64_t bytes, uint64_t* window) const {
  const uint64_t start = asic_.address_map().layout.vram_start;
  if (mc < start) [[unlikely]] return false;
  const uint64_t offset = mc - start;
  if (offset > visible_bytes_ || bytes > visible_bytes_ - offset) return false;   // (beyond the visible part: not an error for the GPU)
  *window = offset;
  return true;
}

bool AmdR600VideoEngine::allocate(AmdR600VideoMemory domain, uint64_t bytes, bool firmware_segment, bool cpu_visible,
                                  AmdR600VideoBuffer* out) {
  if (bytes == 0 || bytes > (1ull << kUvdSegmentShift)) [[unlikely]] return false;   // nothing larger fits one segment
  const uint64_t rounded = (bytes + kPage - 1) & ~(kPage - 1);
  const uint64_t firmware = uvd_.buffer_mc() >> kUvdSegmentShift;
  AmdR600VideoBuffer buffer;
  buffer.bytes_ = rounded;
  if (domain == AmdR600VideoMemory::Gtt) {
    // 4: 32 address bits on AGP and PCI, 40 on PCIe and the IGPs.
    const driver::DmaZone zone = chip_.dma_address_bits() <= 32 ? driver::DmaZone::Below4G : driver::DmaZone::Anywhere;
    if (buffer.dma_.allocate(allocator_, rounded, kPage, zone)) {
      buffer.gpu_ = asic_.bind_gtt(buffer.dma_);
      const bool placed = buffer.gpu_ != 0 && in_one_segment(buffer.gpu_, rounded) &&
                          (!firmware_segment || (buffer.gpu_ >> kUvdSegmentShift) == firmware);
      if (placed) {
        buffer.domain_ = AmdR600VideoMemory::Gtt;
        *out = static_cast<AmdR600VideoBuffer&&>(buffer);
        return true;
      }
      if (buffer.gpu_ != 0) asic_.unbind_gtt(buffer.gpu_, rounded);
      buffer.gpu_ = 0;
      buffer.dma_.release();
    }
    if (!firmware_segment) [[unlikely]] return false;
    // RadeonKmsCore 13.1: the message must be in the VCPU buffer's segment; the GTT is not there, VRAM may be.
  }
  // VRAM, aligned to the size's power of two up to 256 MiB would be wasteful: 4 KiB, then the segment rules are checked.
  const uint64_t mc = asic_.allocate_vram(rounded, kPage);
  if (mc == 0) [[unlikely]] return false;
  uint64_t window = 0;
  const bool placed = in_one_segment(mc, rounded) && (!firmware_segment || (mc >> kUvdSegmentShift) == firmware) &&
                      (!cpu_visible || vram_window(mc, rounded, &window));
  if (!placed) [[unlikely]] {
    asic_.release_vram(mc);
    return false;
  }
  if (!cpu_visible) (void)vram_window(mc, rounded, &window);   // (window_ stays 0 when BAR 0 does not reach it: no CPU access)
  buffer.gpu_ = mc;
  buffer.window_ = window;
  buffer.domain_ = AmdR600VideoMemory::Vram;
  if (!clear(buffer) && cpu_visible) [[unlikely]] {
    asic_.release_vram(mc);
    return false;
  }
  *out = static_cast<AmdR600VideoBuffer&&>(buffer);
  return true;
}

void AmdR600VideoEngine::free_buffer(AmdR600VideoBuffer& buffer) {
  if (!buffer.valid()) return;
  if (buffer.domain_ == AmdR600VideoMemory::Gtt) {
    asic_.unbind_gtt(buffer.gpu_, buffer.bytes_);
    buffer.dma_.release();
  } else {
    asic_.release_vram(buffer.gpu_);
  }
  buffer.gpu_ = buffer.bytes_ = buffer.window_ = 0;
}

void AmdR600VideoEngine::release(AmdR600VideoBuffer& buffer) { free_buffer(buffer); }

void AmdR600VideoEngine::quarantine(AmdR600VideoBuffer& buffer) {
  if (!buffer.valid()) return;
  kernel::ScopedMutex guard(quarantine_lock_);
  const uint64_t bytes = buffer.bytes_;
  if (!quarantine_.push_back(static_cast<AmdR600VideoBuffer&&>(buffer))) [[unlikely]] {
    // No memory to keep the record: the range stays bound and allocated for good rather than handed out while the engine may write it.
    buffer.dma_ = driver::DmaBuffer();
    buffer.gpu_ = buffer.bytes_ = buffer.window_ = 0;
    return;
  }
  quarantined_bytes_ += bytes;
}

void AmdR600VideoEngine::release_quarantine() {
  List<AmdR600VideoBuffer> taken(allocator_);
  {
    kernel::ScopedMutex guard(quarantine_lock_);
    if (!taken.swap(quarantine_)) [[unlikely]] return;
    quarantined_bytes_ = 0;
  }
  for (AmdR600VideoBuffer& buffer : taken) free_buffer(buffer);
}

uint64_t AmdR600VideoEngine::quarantined_bytes() const {
  kernel::ScopedMutex guard(quarantine_lock_);
  return quarantined_bytes_;
}

bool AmdR600VideoEngine::write(AmdR600VideoBuffer& buffer, uint64_t offset, ConstByteView data) {
  if (!buffer.valid() || offset > buffer.bytes_ || data.size() > buffer.bytes_ - offset) [[unlikely]] return false;
  if (buffer.domain_ == AmdR600VideoMemory::Gtt) {
    ByteView target = buffer.dma_.view().subview(offset, data.size());
    if (!target.copy_from(data)) [[unlikely]] return false;
    driver::dma_clean(target);
    return true;
  }
  uint64_t window = 0;
  if (!vram_window(buffer.gpu_, buffer.bytes_, &window)) [[unlikely]] return false;
  // BAR 0 writes: 8 bytes at a time where aligned, single bytes for the edges.
  uint64_t at = window + offset;
  uint64_t i = 0;
  const uint64_t n = data.size();
  for (; i < n && (at & 7) != 0; ++i, ++at) bar0_.write8(at, data[i]);
  for (; n - i >= 8; i += 8, at += 8) {
    uint64_t value = 0;
    for (uint32_t b = 0; b < 8; ++b) value |= uint64_t{data[i + b]} << (8 * b);
    bar0_.write64(at, value);
  }
  for (; i < n; ++i, ++at) bar0_.write8(at, data[i]);
  return true;
}

bool AmdR600VideoEngine::read(const AmdR600VideoBuffer& buffer, uint64_t offset, ByteView out) {
  if (!buffer.valid() || offset > buffer.bytes_ || out.size() > buffer.bytes_ - offset) [[unlikely]] return false;
  if (buffer.domain_ == AmdR600VideoMemory::Gtt) {
    const ConstByteView source = buffer.dma_.view().subview(offset, out.size());
    driver::dma_invalidate(source);
    return out.copy_from(source);
  }
  uint64_t window = 0;
  if (!vram_window(buffer.gpu_, buffer.bytes_, &window)) [[unlikely]] return false;
  uint64_t at = window + offset;
  uint64_t i = 0;
  const uint64_t n = out.size();
  for (; i < n && (at & 7) != 0; ++i, ++at) out[i] = bar0_.read8(at);
  for (; n - i >= 8; i += 8, at += 8) {
    const uint64_t value = bar0_.read64(at);
    for (uint32_t b = 0; b < 8; ++b) out[i + b] = static_cast<uint8_t>(value >> (8 * b));
  }
  for (; i < n; ++i, ++at) out[i] = bar0_.read8(at);
  return true;
}

bool AmdR600VideoEngine::clear(AmdR600VideoBuffer& buffer) {
  if (!buffer.valid()) [[unlikely]] return false;
  if (buffer.domain_ == AmdR600VideoMemory::Gtt) {
    buffer.dma_.view().fill(0);
    buffer.dma_.clean();
    return true;
  }
  uint64_t window = 0;
  if (!vram_window(buffer.gpu_, buffer.bytes_, &window)) return false;
  for (uint64_t at = 0; at < buffer.bytes_; at += 8) bar0_.write64(window + at, 0);   // (4 KiB multiple, 4 KiB aligned)
  return true;
}

AmdR600VideoJob AmdR600VideoEngine::submit(ArrayView<uint32_t> ib, ArrayView<const AmdR600VideoBuffer* const> relocs, uint64_t client,
                                           amd_radeon::RingFence* fence, amd_radeon::CsError* error) {
  *fence = amd_radeon::RingFence{};
  *error = amd_radeon::CsError::Ok;
  if (!usable()) [[unlikely]] return AmdR600VideoJob::NotRunning;
  if (relocs.size() > kMaxRelocs || ib.empty()) [[unlikely]] return AmdR600VideoJob::Refused;
  // The relocation chunk: four words per entry (the handle and domains, which the kernel's own buffers do not need; 13.2 "IB contents").
  uint32_t chunk[kMaxRelocs * amd_radeon::cs::kRelocWords] = {};
  Relocs buffers(*this, relocs);
  const ArrayView<const uint32_t> chunk_view(chunk, relocs.size() * amd_radeon::cs::kRelocWords);
  switch (submissions_.check(ib, chunk_view, true, buffers, client, error)) {
    case AmdR600UvdCsStatus::Ok: break;
    case AmdR600UvdCsStatus::NotRunning: return AmdR600VideoJob::NotRunning;
    case AmdR600UvdCsStatus::ClockFailed: return AmdR600VideoJob::ClockFailed;
    case AmdR600UvdCsStatus::Refused: return AmdR600VideoJob::Refused;
  }
  if (ib.size() > UINT32_MAX / 4) [[unlikely]] return AmdR600VideoJob::Refused;
  amd_radeon::PoolAllocation piece;
  if (asic_.ib_pool().allocate(static_cast<uint32_t>(ib.size() * 4), 256, &piece) != amd_radeon::PoolStatus::Ok) [[unlikely]] {
    return AmdR600VideoJob::NoMemory;
  }
  if (!piece.words.first(ib.size()).copy_from(ib)) [[unlikely]] {
    asic_.ib_pool().release(piece, amd_radeon::RingFence{});
    return AmdR600VideoJob::NoMemory;
  }
  amd_radeon::IbSubmission submission;
  submission.ring = amd_radeon::RingIndex::Uvd;
  submission.address = piece.gpu_address;
  submission.words = static_cast<uint32_t>(ib.size());
  amd_radeon::AmdRadeonSync sync;
  amd_radeon::RingFence scheduled;
  if (asic_.scheduler().schedule(submission, sync, &scheduled) != amd_radeon::ScheduleStatus::Ok) [[unlikely]] {
    asic_.ib_pool().release(piece, amd_radeon::RingFence{});
    return AmdR600VideoJob::Failed;
  }
  asic_.ib_pool().release(piece, scheduled);   // (reused once the fence has signalled)
  *fence = scheduled;
  return AmdR600VideoJob::Ok;
}

bool AmdR600VideoEngine::wait(const amd_radeon::RingFence& fence, uint64_t timeout_us) {
  if (!fence.valid()) [[unlikely]] return false;
  return asic_.scheduler().wait(fence, timeout_us) == amd_radeon::ScheduleStatus::Ok;
}

uint64_t AmdR600VideoEngine::new_client() { return kClientBit | (__atomic_add_fetch(&next_client_, 1, __ATOMIC_RELAXED) & ~kClientBit); }

uint32_t AmdR600VideoEngine::new_handle() {
  for (;;) {
    const uint32_t handle = __atomic_add_fetch(&next_handle_, 1, __ATOMIC_RELAXED);
    if (handle != 0) return handle;   // (process 0: the reversed id is 0, the handle is the counter; 13.2)
  }
}

void AmdR600VideoEngine::close_client(uint64_t client) {
  // (When UVD is not started the handles are freed without a message: the firmware lost its sessions with the block.)
  (void)submissions_.close_client(asic_.scheduler(), asic_.ib_pool(), client);
}

}  // namespace hardware::amd_r600
