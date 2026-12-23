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

// GPU buffers (docs/Hardware/Broadcom/VideoCoreIV.md section 9, "Buffers"; the buffer kinds and GEM_MADVISE of section 17). V3D has no MMU: every
// buffer is physically contiguous memory below 4 GiB, inside the SoC's DMA window, addressed by its bus address, and never moves while it lives.
// Sizes are rounded up to whole pages. A per-size cache of freed buffers keeps contiguous memory from fragmenting (it is used first, LIFO, so that the
// most recently freed and still cached memory comes back first); a reused buffer is zeroed again, so no client sees another's data. Buffers marked
// DONTNEED are purgeable: when memory runs out they lose their memory (Purged) unless a job is using them. Shader buffers hold code that
// validate_shader() accepted, placed at one of the four 256-byte offsets of 11.9; they cannot be purged and are never handed out writable.
//
// A buffer a job uses is held (acquire/release) until the job retires; destroy() on a held buffer only marks it, and the last release frees it.
//
// Thread-safe: one mutex guards the hive, the cache and every buffer's state (the device takes it below its own lock).
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/Broadcom/VideoCoreIV/Vc4V3dChip.hpp"
#include "Hardware/GraphicsProcessingUnit/Broadcom/VideoCoreIV/Vc4V3dShaderValidator.hpp"
#include "Kernel/Sync.hpp"
#include "ObjectContainer/Hive.hpp"
#include "Utility/UniquePointer.hpp"

namespace hardware::vc4_v3d {

inline constexpr uint32_t kPageBytes = 4096;
inline constexpr uint32_t kMaxBufferBytes = 256u << 20;   // larger than any surface the GPU can address in one job (4096 x 4096 x 4 x 4)

// The buffer kinds of section 9 that a client can create.
enum class BufferKind : uint8_t { User, Shader, Scanout };
// GEM_MADVISE values (section 17): WillNeed and DontNeed are what a client asks for; Purged and NotSupported are states.
enum class Madvise : uint8_t { WillNeed = 0, DontNeed = 1, Purged = 2, NotSupported = 3 };

enum class BufferError : uint8_t {
  None,
  BadSize,        // 0 bytes or above kMaxBufferBytes
  OutOfMemory,    // even after the cache was emptied and the purgeable buffers purged
  OutsideWindow,  // contiguous memory was found, but not where the GPU can see it
  BadShader,      // validate_shader() refused the code (Vc4V3dBufferManager::last_shader_error() says why)
  BadAdvice,      // madvise with a value other than WillNeed and DontNeed
  NotSupported,   // madvise on a shader or scanout buffer
  NotFound,       // not a buffer of this manager
};
const char* buffer_error_name(BufferError error);

class Vc4V3dBuffer {
 public:
  explicit Vc4V3dBuffer(BufferKind kind) : kind_(kind) {}
  Vc4V3dBuffer(const Vc4V3dBuffer&) = delete;
  Vc4V3dBuffer& operator=(const Vc4V3dBuffer&) = delete;

  BufferKind kind() const { return kind_; }
  uint32_t bus() const { return bus_; }
  uint32_t size() const { return bytes_; }   // page-rounded
  // The CPU's view; empty once purged. A shader buffer's view is for reading only: its code was validated and must not change.
  ByteView view() const { return memory_.view(); }
  ConstByteView code_view() const { return memory_.view(); }
  bool purged() const { return madvise_ == Madvise::Purged; }
  // Set for a shader buffer: what the validator recorded, and where in the buffer the code was placed.
  const Vc4V3dValidatedShader* shader() const { return shader_.get(); }
  uint32_t shader_offset() const { return shader_offset_; }
  // After the CPU wrote what the GPU reads; before the CPU reads what the GPU wrote.
  void clean() const { memory_.clean(); }
  void invalidate() const { memory_.invalidate(); }

 private:
  friend class Vc4V3dBufferManager;
  BufferKind kind_;
  Madvise madvise_ = Madvise::WillNeed;
  bool destroy_pending_ = false;
  uint32_t uses_ = 0;        // jobs holding it
  uint32_t bus_ = 0;
  uint32_t bytes_ = 0;
  uint32_t shader_offset_ = 0;
  driver::DmaBuffer memory_;
  UniquePointer<Vc4V3dValidatedShader> shader_;
};

struct Vc4V3dBufferStatistics {
  uint64_t created = 0, destroyed = 0;
  uint64_t cache_hits = 0, cache_misses = 0;
  uint64_t purged = 0;               // buffers that lost their memory
  uint64_t live = 0, live_bytes = 0;
  uint64_t cached = 0, cached_bytes = 0;
};

class Vc4V3dBufferManager {
 public:
  static constexpr uint32_t kCacheEntries = 32;
  static constexpr uint64_t kCacheBytes = 32ull << 20;

  Vc4V3dBufferManager(allocators::IAllocator& allocator, const DmaWindow& window) : allocator_(allocator), window_(window), buffers_(allocator) {}
  ~Vc4V3dBufferManager() { release_all(); }
  Vc4V3dBufferManager(const Vc4V3dBufferManager&) = delete;
  Vc4V3dBufferManager& operator=(const Vc4V3dBufferManager&) = delete;

  // `bytes` (rounded up to pages) of zeroed contiguous memory the GPU can reach. Memory runs out: the cache is emptied and the purgeable buffers that
  // no job holds are purged, then the allocation is tried once more.
  [[nodiscard]] BufferError create(uint32_t bytes, BufferKind kind, Vc4V3dBuffer** out);
  // CREATE_SHADER_BO: validates `code`, then places it at the next of the four 256-byte offsets in a buffer that holds it.
  [[nodiscard]] BufferError create_shader(ConstByteView code, Vc4V3dBuffer** out);
  ShaderError last_shader_error() const { return last_shader_error_; }
  uint32_t last_shader_error_ip() const { return last_shader_error_ip_; }

  // Frees the buffer (or, while a job holds it, once the job lets go). Its memory goes to the cache when it fits.
  [[nodiscard]] BufferError destroy(Vc4V3dBuffer* buffer);
  bool owns(const Vc4V3dBuffer* buffer) const;

  // A job takes the buffer: false if it is not this manager's, is being destroyed, or was purged (its memory is gone: the job is refused).
  [[nodiscard]] bool acquire(Vc4V3dBuffer* buffer);
  // The job let go; a buffer destroyed meanwhile is freed now.
  void release(Vc4V3dBuffer* buffer);

  // GEM_MADVISE: WillNeed or DontNeed for a user buffer. `*retained` says whether its memory still exists (false once purged; a purged buffer stays
  // purged and every job using it is refused).
  [[nodiscard]] BufferError madvise(Vc4V3dBuffer* buffer, Madvise advice, bool* retained);
  // Memory pressure: frees the cache and the memory of every DONTNEED buffer no job holds. Returns the bytes given back.
  uint64_t purge();

  Vc4V3dBufferStatistics statistics() const;
  // Frees every buffer and the cache (the device stopped: no job holds any).
  void release_all();

 private:
  struct CachedMemory {
    driver::DmaBuffer memory;
    uint32_t bus = 0;
  };
  // (mutex_ held)
  [[nodiscard]] BufferError allocate_memory(uint32_t bytes, driver::DmaBuffer* memory, uint32_t* bus);
  [[nodiscard]] BufferError try_allocate(uint32_t bytes, driver::DmaBuffer* memory, uint32_t* bus);
  bool take_cached(uint32_t bytes, driver::DmaBuffer* memory, uint32_t* bus);
  void free_buffer(Vc4V3dBuffer* buffer);
  uint64_t purge_locked();
  void drop_cache();

  allocators::IAllocator& allocator_;
  DmaWindow window_;
  mutable kernel::Mutex mutex_;
  Hive<Vc4V3dBuffer> buffers_;
  CachedMemory cache_[kCacheEntries];
  uint32_t cache_count_ = 0;          // cache_[0 .. cache_count_) are used, the newest last
  uint64_t cache_bytes_ = 0;
  uint32_t shader_counter_ = 0;
  ShaderError last_shader_error_ = ShaderError::None;
  uint32_t last_shader_error_ip_ = 0;
  Vc4V3dBufferStatistics statistics_;
};

}  // namespace hardware::vc4_v3d
