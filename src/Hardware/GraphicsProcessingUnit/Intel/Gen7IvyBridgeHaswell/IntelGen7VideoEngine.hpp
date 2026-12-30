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

// The video engine's side of the unit's decode sessions (status file I2; docs/Hardware/Intel/Gen7IvyBridgeHaswell.md section 13 and the
// Video companion sections 1 and 2):
//
//  - Memory: the sessions share one address space of their own (an IntelGen7Ppgtt, 2 GiB, its directory in GGTT slots). Every surface,
//    scratch buffer, bitstream buffer and batch is DMA memory mapped there (Gen7Usage::Shared: LLC-cached on Ivy Bridge and Haswell,
//    snooped on Bay Trail), so the CPU writes the bitstream and reads the decoded pictures in place. Nothing is mapped below 64 KiB.
//    Every buffer is 4 KiB aligned (Video companion section 2).
//  - Submission (rule 1): a picture's batch is one non-privileged batch in that space on the video (BSD) ring; run() submits it and
//    waits for it. The GT's hang tracker resets an engine that does not finish; the picture is then reported as failed.
//  - Pictures (rules 4 and 5): NV12 surfaces, Y-tiled with the Y-major walk; the CPU reads them back through detile_nv12(), which
//    applies the bit-6 swizzle when the memory controller swizzles (section 9 "Bit-6 swizzling": a direct reader must apply the swap).
//
// Thread-safety: the address space and the address allocator are shared by the sessions behind a mutex; a session's own buffers are
// its own. suspend() waits for a submission in progress (run() holds the engine's lock while the batch runs).
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Device.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7DefaultContext.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Mfx.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Ppgtt.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/Optional.hpp"
#include "Utility/RangeAllocator.hpp"
#include "Utility/UniquePointer.hpp"

namespace hardware::intel_gen7 {

inline constexpr uint64_t kVideoSpaceStart = 64u << 10;   // nothing is mapped below
inline constexpr uint64_t kVideoWaitUs = 2'000'000;       // what run() waits for one picture
inline constexpr uint64_t kVideoMaxBufferBytes = 256ull << 20;

// A buffer of a session in the engine's address space.
struct Gen7VideoBuffer {
  driver::DmaBuffer memory;
  uint32_t address = 0;   // PPGTT, 4 KiB aligned; 0 while not allocated
  uint64_t mapped = 0;    // bytes mapped (whole pages)
  bool valid() const { return address != 0; }
  ByteView view() const { return memory.view(); }
};

// The Y-tiled NV12 layout of a decoded picture (rules 4 to 6): the pitch a multiple of the 128-byte tile width, the chroma plane at
// the first tile row after the luma rows, both planes whole tile rows (32 lines) high.
struct Gen7Nv12Layout {
  uint32_t width = 0, height = 0;   // pixels (even)
  uint32_t pitch = 0;
  uint32_t chroma_row = 0;          // the row of the luma pitch the CbCr plane begins at
  uint32_t chroma_rows = 0;
  uint64_t bytes = 0;
};
// False for a size beyond the engine's 4096 x 4096 (rule 6), zero, or odd.
[[nodiscard]] bool gen7_nv12_layout(uint32_t width, uint32_t height, Gen7Nv12Layout* out);
// The surface of `layout` at `address` for SURFACE_STATE.
MfxSurface gen7_nv12_surface(const Gen7Nv12Layout& layout, uint32_t address);

// The byte offset in a Y-tiled surface of (`x_byte`, `row`): tiles of 128 bytes x 32 rows, inside a tile columns of 16 bytes x 32 rows
// one after the other, tiles left to right then down. With `swizzle`, bit 6 of the offset takes bit 6 xor bit 9 (the surfaces are
// 4 KiB aligned, so the offset's bits are the physical address's).
constexpr uint64_t gen7_y_tile_offset(uint32_t pitch, uint32_t x_byte, uint32_t row, bool swizzle) {
  const uint64_t offset = (uint64_t{row} / 32u) * pitch * 32u + (uint64_t{row} % 32u) * 16u + (uint64_t{x_byte} / 16u) * 512u + (x_byte % 16u);
  return offset ^ (swizzle ? ((offset >> 3) & 0x40u) : 0u);
}

// One 8-bit plane of a picture held by the CPU (a stride in bytes).
struct Gen7Plane {
  ByteView bytes;
  uint32_t stride = 0;
};
// The decoded NV12 surface into I420 planes (Y full size, U and V half size), for the luma lines first, first + step, ... (a field
// picture reads its own parity: first 0 or 1, step 2; its chroma lines the same way). False when a plane or the surface is too small.
[[nodiscard]] bool gen7_detile_nv12(ConstByteView tiled, const Gen7Nv12Layout& layout, bool swizzle, const Gen7Plane& y, const Gen7Plane& u,
                                    const Gen7Plane& v, uint32_t first, uint32_t step);
// The opposite (the test models write decoded pictures with it, and a skipped picture is copied through it).
[[nodiscard]] bool gen7_tile_nv12(ByteView tiled, const Gen7Nv12Layout& layout, bool swizzle, ConstByteView y, uint32_t y_stride, ConstByteView u,
                                  uint32_t u_stride, ConstByteView v, uint32_t v_stride, uint32_t first, uint32_t step);

enum class Gen7VideoFailure : uint8_t {
  None = 0,
  NotReady,      // the GT does not run, the engine is suspended, or initialize() did not succeed
  OutOfMemory,
  TooLarge,      // a buffer the address space cannot take
  SubmitRefused, // the GT did not take the batch
  JobFailed,     // the batch did not complete (the engine was reset, or the wait timed out)
  Refused,       // the picture's batch could not be built (a slice outside the picture, a value a command field cannot hold, a
                 // reference the engine never decoded)
};
const char* gen7_video_failure_name(Gen7VideoFailure failure);

// A session's context on the render engine (the encoder's motion estimation, Video companion section 7 step 1): a context image of its
// own, started as the golden image, and the privileged start-up batch of section 11 "Context start-up state" (the L3 configuration
// with the URB and the data cluster, GPGPU selected) run before each of the session's batches, as IntelGen7GraphicsDevice does.
struct Gen7VideoRenderContext {
  Gen7GgttObject image, setup;
  bool image_valid = false;      // the engine has saved into the image (no restore inhibit from then on)
  uint64_t l3_generation = 0;
  uint32_t tlb_scratch_ggtt = 0; // the PIPE_CONTROL target of the session's flushes
  bool valid() const { return image.ggtt != 0; }
};

class IntelGen7VideoEngine {
 public:
  // `device` is the started GT; it outlives the engine. `swizzle`: the memory controller swizzles bit 6 (section 7 step 7).
  IntelGen7VideoEngine(allocators::IAllocator& allocator, IntelGen7Device& device, bool swizzle);
  ~IntelGen7VideoEngine() { shutdown(); }
  IntelGen7VideoEngine(const IntelGen7VideoEngine&) = delete;
  IntelGen7VideoEngine& operator=(const IntelGen7VideoEngine&) = delete;

  // The address space. False (failure() says why) leaves nothing behind.
  [[nodiscard]] bool initialize();
  // Every session's buffers must have been released.
  void shutdown();
  bool ready() const { return ready_; }
  void suspend();
  void resume();
  bool usable() const { return ready_ && !__atomic_load_n(&suspended_, __ATOMIC_ACQUIRE) && device_.running(); }

  const Gen7Variant& variant() const { return variant_; }
  MfxForm form() const { return form_; }
  bool swizzle() const { return swizzle_; }
  allocators::IAllocator& allocator() { return allocator_; }

  // A zeroed buffer of at least `bytes` (rounded up to pages) mapped in the space. False: OutOfMemory or TooLarge.
  [[nodiscard]] bool allocate(Gen7VideoBuffer& buffer, uint64_t bytes, Gen7VideoFailure* failure = nullptr);
  // The buffer back (nothing for an empty one).
  void release(Gen7VideoBuffer& buffer);
  // `buffer` holds at least `bytes`: kept when it does, else replaced (its contents are not kept).
  [[nodiscard]] bool ensure(Gen7VideoBuffer& buffer, uint64_t bytes, Gen7VideoFailure* failure = nullptr);

  // Cleans the batch's cache lines, submits it (it starts at the buffer's first dword and ends with MI_BATCH_BUFFER_END) on the video
  // ring and waits for it. The caller cleans the buffers the batch reads and invalidates those it reads back. `hang` is the session's
  // hang accounting.
  [[nodiscard]] Gen7VideoFailure run(const Gen7VideoBuffer& batch, Gen7ContextHangState& hang);
  // A render context for a session (false: OutOfMemory or Refused, nothing left behind), and back. The engine keeps a reference to
  // each live context (at most kMaxRenderContexts) and releases its GGTT objects at shutdown(), while the GT still exists, so that a
  // session outliving the device holds nothing of the GT's.
  static constexpr uint32_t kMaxRenderContexts = 16;
  [[nodiscard]] bool create_render_context(Gen7VideoRenderContext& context, Gen7VideoFailure* failure = nullptr);
  void release_render_context(Gen7VideoRenderContext& context);
  // As run(), on the render ring in `context`: the context's start-up batch, then `batch` (non-privileged, in this space).
  [[nodiscard]] Gen7VideoFailure run_render(const Gen7VideoBuffer& batch, Gen7VideoRenderContext& context, Gen7ContextHangState& hang);

  // For tests and the log.
  const IntelGen7Ppgtt* space() const { return ppgtt_.get(); }
  Gen7VideoFailure failure() const { return failure_; }
  intel_mem::MemStatus failure_status() const { return failure_status_; }
  uint64_t jobs() const { return __atomic_load_n(&jobs_, __ATOMIC_ACQUIRE); }
  uint64_t failed_jobs() const { return __atomic_load_n(&failed_jobs_, __ATOMIC_ACQUIRE); }

 private:
  [[nodiscard]] bool fail(Gen7VideoFailure failure, intel_mem::MemStatus status = intel_mem::MemStatus::Ok);
  void release_all();

  allocators::IAllocator& allocator_;
  IntelGen7Device& device_;
  Gen7Variant variant_;
  MfxForm form_;
  bool swizzle_;
  bool ready_ = false;
  bool suspended_ = false;   // atomic
  kernel::Mutex space_lock_;   // the space and the address allocator
  kernel::Mutex run_lock_;     // a submission in progress (suspend waits for it)
  IntelGen7PpgttScratch scratch_;
  Optional<IntelGen7GgttDirectorySlots> slots_;
  UniquePointer<IntelGen7Ppgtt> ppgtt_;
  UniquePointer<RangeAllocator<1024>> addresses_;
  Gen7VideoFailure failure_ = Gen7VideoFailure::None;
  intel_mem::MemStatus failure_status_ = intel_mem::MemStatus::Ok;
  uint64_t jobs_ = 0, failed_jobs_ = 0;   // atomic
  Gen7VideoRenderContext* render_contexts_[kMaxRenderContexts] = {};   // the live ones (space_lock_)
};

}  // namespace hardware::intel_gen7
