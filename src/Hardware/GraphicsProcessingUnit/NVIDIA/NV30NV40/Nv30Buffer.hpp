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

// The buffer manager of the NV30/NV40 family (docs/Hardware/Nvidia/NV30NV40.md section 9 "Address spaces" and "Tiling and depth
// compression", section 15 "Reset and power gating", section 17 gem_info): buffers that live in VRAM, in the GART aperture, or (evicted)
// in system pages the GPU does not see.
//
//   - Every engine addresses memory as (DMA object, byte offset): a buffer's GPU address is its offset in the VRAM DMA object (covering all
//     of VRAM) or in the GART DMA object (the aperture), which is what gem_info.offset reports.
//   - VRAM is handed out first-fit between `vram_start` (after the firmware's scanout) and `vram_end` (below instance memory). A VRAM
//     buffer with a tile pitch gets a PFB tile region while it is in VRAM (section 17: "a non-zero pitch makes the kernel allocate a tile
//     region covering the buffer while it is in VRAM and free it when the buffer moves"), with depth-compression tags for a zeta buffer
//     that asks for them. A region is transparent to every reader (CPU through BAR1, every engine), so a buffer that finds no free region
//     simply stays linear. Tiled buffers start and end on the chip's tile granularity (16 or 64 KiB).
//   - GART buffers own system pages (below 4 GiB, which every GART format reaches) mapped into the aperture.
//   - Moves go through the GPU's M2MF engine (section 15: "evict every VRAM buffer to system memory with M2MF copies"): VRAM to system
//     pages and back through a GART window of at most kNv30StagingBytes at a time, fenced and waited for. Pinned buffers and buffers whose
//     last fence has not passed are not evicted to make room (a busy one is waited for only when nothing else frees enough).
//   - A move whose wait fails (the GPU did not finish in time) may still run later: the GART window and the VRAM range it touches stay
//     reserved until its fence passes (retired at the next call), and the buffer stays busy until then. When not even the fence could be
//     emitted (the ring stayed full), they stay reserved and the buffer stays busy (Busy) until the device is reset (lose_gart).
//   - Suspend (evict_all, then lose_gart once the device is down) copies every VRAM buffer to its system pages; resume (restore) maps the
//     GART buffers into the new table and brings back the buffers that may live only in VRAM.
//
// The GPU work goes through Nv30BufferBackend; Nv30DeviceBufferBackend implements it with the kernel channel, PGRAPH's tile regions and
// the GART. Not thread-safe: the owner serializes calls (the 3D device and the uAPI layer hold their own lock around it).
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV30NV40/Nv30Channel.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV30NV40/Nv30Chip.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV30NV40/Nv30Gart.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV30NV40/Nv30Graph.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV30NV40/Nv30Status.hpp"
#include "ObjectContainer/Hive.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/RangeAllocator.hpp"

namespace hardware::nv_nv30 {

// Domains (section 17 numbering: VRAM 2, GART 4). System is where an evicted buffer lives (not GPU-visible).
inline constexpr uint8_t kNv30DomainVram = 2, kNv30DomainGart = 4, kNv30DomainSystem = 1;

inline constexpr uint64_t kNv30PageBytes = 4096;
inline constexpr uint64_t kNv30StagingBytes = 8ull << 20;   // the GART window of one move step
inline constexpr uint32_t kNv30MaxBuffers = 1024;   // VRAM placements the range allocator tracks

// Section 11, "Surface and texture layouts": the pitch a buffer needs to sit in a tile region (a multiple of max(256 on Rankine or 1024 on
// Curie, the largest power of two not above pitch / 4)). 0 when `pitch` is 0 or the result exceeds the TSIZE field (0xff00).
uint32_t nv30_tile_pitch(const Nv30Chip& chip, uint32_t pitch);

struct Nv30BufferDesc {
  uint64_t bytes = 0;
  uint8_t domains = kNv30DomainVram | kNv30DomainGart;   // where the buffer may live for the GPU
  uint8_t preferred = kNv30DomainVram;                    // where it is placed first
  uint64_t alignment = 0;                                 // a power of two (0: 4 KiB); raised to the tile granularity for tiled buffers
  uint32_t tile_pitch = 0;                                // gem_info.tile_mode: a tile-region pitch (nv30_tile_pitch form), 0 linear
  bool zeta = false;                                      // tile_flags bit 2
  bool bpp32 = false;                                     // tile_flags bit 1
  bool compress = false;                                  // ask for depth-compression tags (zeta only)
  bool mappable = false;                                  // its VRAM placement must lie inside BAR1
};

class Nv30Buffer {
 public:
  uint64_t bytes() const { return bytes_; }
  uint8_t domain() const { return domain_; }      // kNv30DomainVram, kNv30DomainGart or kNv30DomainSystem
  uint8_t allowed() const { return desc_.domains; }
  // The offset in the VRAM DMA object (domain VRAM) or the GART DMA object (domain GART).
  uint64_t offset() const { return domain_ == kNv30DomainVram ? vram_offset_ : gart_offset_; }
  int32_t tile_region() const { return tile_region_; }   // -1: none
  bool pinned() const { return pins_ != 0; }
  uint32_t fence() const { return fence_; }
  const Nv30BufferDesc& desc() const { return desc_; }

  Nv30Buffer() = default;
  Nv30Buffer(const Nv30Buffer&) = delete;
  Nv30Buffer& operator=(const Nv30Buffer&) = delete;

 private:
  friend class Nv30BufferManager;
  Nv30BufferDesc desc_{};
  uint64_t bytes_ = 0;
  uint8_t domain_ = kNv30DomainSystem;
  uint64_t vram_offset_ = 0;
  uint64_t gart_offset_ = 0;
  bool gart_mapped_ = false;
  int32_t tile_region_ = -1;
  uint32_t pins_ = 0;
  uint32_t fence_ = 0;
  bool fenced_ = false;
  bool was_vram_ = false;      // in VRAM when evict_all ran (restore brings it back)
  bool fresh_ = false;         // never written: no contents to keep
  bool stuck_ = false;         // a move of it is queued without a fence: busy until the device is reset
  uint64_t last_use_ = 0;
  driver::DmaBuffer pages_;    // system backing (GART and evicted buffers)
};

// The GPU work the manager needs. Copies are queued; fence() makes them (and everything before) observable once fence_done() says so.
class Nv30BufferBackend {
 public:
  [[nodiscard]] virtual Nv30Status set_tile_region(uint32_t index, const Nv30TileRequest& request) = 0;
  [[nodiscard]] virtual Optional<uint64_t> gart_map(ArrayView<const uint64_t> pages) = 0;
  [[nodiscard]] virtual Nv30Status gart_unmap(uint64_t offset) = 0;
  // `bytes` (a multiple of 4 KiB) from (src_vram ? VRAM : GART) + src to (dst_vram ? VRAM : GART) + dst.
  [[nodiscard]] virtual Nv30Status copy(bool src_vram, uint64_t src, bool dst_vram, uint64_t dst, uint64_t bytes) = 0;
  [[nodiscard]] virtual Nv30Status fence(uint32_t* sequence) = 0;
  virtual bool fence_done(uint32_t sequence) = 0;
  [[nodiscard]] virtual Nv30Status wait(uint32_t sequence) = 0;

 protected:
  Nv30BufferBackend() = default;
  ~Nv30BufferBackend() = default;
};

struct Nv30BufferConfig {
  const Nv30Chip* chip = nullptr;
  Nv30BufferBackend* backend = nullptr;
  uint64_t vram_start = 0;              // first VRAM byte the manager hands out
  uint64_t vram_end = 0;                // one past the last (below instance memory)
  uint64_t bar1_bytes = 0;              // CPU-visible VRAM from offset 0
  driver::IRegisterSpace* bar1 = nullptr;   // CPU access to VRAM buffers (read/write); null: VRAM buffers are not CPU-accessible
  uint64_t gart_bytes = 0;              // the aperture (what gart_available() reports against)
};

class Nv30BufferManager {
 public:
  explicit Nv30BufferManager(allocators::IAllocator& allocator) : allocator_(allocator), buffers_(allocator), deferred_(allocator) {}
  ~Nv30BufferManager() { shutdown(); }
  Nv30BufferManager(const Nv30BufferManager&) = delete;
  Nv30BufferManager& operator=(const Nv30BufferManager&) = delete;

  // BadArgument for a missing chip or backend or an empty or misaligned VRAM range.
  [[nodiscard]] Nv30Status initialize(const Nv30BufferConfig& config);
  // Drops every buffer without GPU work (the device is going away): tile regions are left to the device's reset.
  void shutdown();
  bool ready() const { return ready_; }
  // The GPU side changes (the device was brought up again after a suspend) or goes away (null): every buffer is kept. Without a backend
  // every call that needs the GPU returns NoDevice.
  void set_backend(Nv30BufferBackend* backend);
  bool attached() const { return config_.backend != nullptr; }

  // A buffer placed in `desc.preferred` (or another allowed domain when that is full). BadArgument for a zero size, no allowed domain, a
  // preferred domain not allowed, a bad alignment, a tile pitch not of the nv30_tile_pitch form, compression without zeta; OutOfMemory
  // when no domain has room even after eviction.
  [[nodiscard]] Nv30Status create(const Nv30BufferDesc& desc, Nv30Buffer** out);
  // Waits for the buffer's last fence, then frees its VRAM, tile region, GART range and pages. Without a backend (the device suspended,
  // after lose_gart) the buffer is freed from its pages at once (destroy_detached).
  [[nodiscard]] Nv30Status destroy(Nv30Buffer* buffer);
  // Makes the buffer live in one of `domains` (VRAM preferred when allowed), moving it and evicting others as needed.
  [[nodiscard]] Nv30Status place(Nv30Buffer* buffer, uint8_t domains);
  // A pinned buffer is never moved (scanout, the kernel ring, a buffer a submission uses).
  void pin(Nv30Buffer* buffer);
  void unpin(Nv30Buffer* buffer);
  // The GPU uses the buffer until `sequence` passes.
  void mark_used(Nv30Buffer* buffer, uint32_t sequence);

  // CPU access, waiting for the buffer's fence first. BadArgument outside the buffer; Unsupported for a VRAM buffer outside BAR1 or with
  // no BAR1 access.
  [[nodiscard]] Nv30Status write(Nv30Buffer* buffer, uint64_t offset, ConstByteView data);
  [[nodiscard]] Nv30Status read(Nv30Buffer* buffer, uint64_t offset, ByteView out);

  // GEM_CPU_PREP / GEM_CPU_FINI (section 17): whether the GPU still uses the buffer; waiting for it (Timeout after the backend's wait,
  // Busy for a buffer whose move could not be fenced); the CPU's caches made to see what the GPU wrote, or the GPU to see what the CPU
  // wrote (system pages only: VRAM is reached through BAR1, which is not cached).
  [[nodiscard]] bool busy(Nv30Buffer* buffer);
  [[nodiscard]] Nv30Status wait(Nv30Buffer* buffer);
  void sync_for_cpu(Nv30Buffer* buffer);
  void sync_for_device(Nv30Buffer* buffer);
  // The CPU's view of a buffer in the GART or in system pages (its pages, contiguous); empty for one in VRAM. Valid until the buffer moves.
  [[nodiscard]] ByteView cpu_view(Nv30Buffer* buffer);
  // What is left for buffers in VRAM and in the GART aperture.
  uint64_t vram_available() const { return config_.vram_end - config_.vram_start - vram_used_; }
  uint64_t gart_available() const { return gart_bytes_ > gart_used_ ? gart_bytes_ - gart_used_ : 0; }
  uint64_t vram_bytes() const { return config_.vram_end - config_.vram_start; }

  // Suspend: every VRAM buffer (pinned ones too) copied to its system pages, its tile region released. The GART buffers stay.
  [[nodiscard]] Nv30Status evict_all();
  // The device went down: the GART table is gone, every GART buffer is now only in its system pages.
  void lose_gart();
  // Resume: the system buffers that may live in the GART are mapped again, those that may live only in VRAM are moved back.
  [[nodiscard]] Nv30Status restore();

  uint64_t vram_used() const { return vram_used_; }
  uint64_t gart_used() const { return gart_used_; }
  uint64_t count() const { return buffers_.count(); }
  uint64_t deferred() const { return deferred_.count(); }   // ranges held for a move that may still run
  bool owns(const Nv30Buffer* buffer) const { return buffers_.contains(buffer); }

 private:
  [[nodiscard]] bool vram_alloc(Nv30Buffer& b, uint64_t* offset);
  [[nodiscard]] Nv30Status make_room_vram(Nv30Buffer& b, uint64_t* offset);
  [[nodiscard]] Nv30Status make_room_gart(Nv30Buffer& b);
  [[nodiscard]] Nv30Status ensure_pages(Nv30Buffer& b);
  [[nodiscard]] Nv30Status map_gart(Nv30Buffer& b);
  void unmap_gart(Nv30Buffer& b);
  [[nodiscard]] Nv30Status wait_idle(Nv30Buffer& b);
  [[nodiscard]] Nv30Status vram_to_system(Nv30Buffer& b);
  [[nodiscard]] Nv30Status system_to_vram(Nv30Buffer& b, uint64_t vram_offset);
  [[nodiscard]] Nv30Status move_through_window(Nv30Buffer& b, uint64_t vram_offset, bool to_vram, bool* in_flight);
  // A queued copy of `b` that touches `gart` and/or `vram` (kNone: not that side) did not complete; `fenced`: `sequence` follows it.
  void defer(Nv30Buffer& b, bool fenced, uint32_t sequence, uint64_t gart, uint64_t vram);
  void retire();
  [[nodiscard]] Nv30Status release_vram(Nv30Buffer& b);
  [[nodiscard]] Nv30Status destroy_detached(Nv30Buffer* buffer);
  void attach_tile(Nv30Buffer& b);
  [[nodiscard]] Nv30Status detach_tile(Nv30Buffer& b);
  [[nodiscard]] Nv30Status evict_one_vram(const Nv30Buffer& keep, bool allow_busy);
  [[nodiscard]] Nv30Status to_vram(Nv30Buffer& b);
  [[nodiscard]] Nv30Status to_gart(Nv30Buffer& b);
  uint64_t vram_alignment(const Nv30Buffer& b) const;

  allocators::IAllocator& allocator_;
  Nv30BufferConfig config_{};
  static constexpr uint64_t kNone = ~uint64_t{0};
  struct Deferred {
    uint64_t gart = kNone;   // a GART range to unmap
    uint64_t vram = kNone;   // a VRAM range to release
    uint32_t sequence = 0;
    bool fenced = false;     // false: kept until lose_gart or shutdown
  };
  Hive<Nv30Buffer> buffers_;
  List<Deferred> deferred_;
  RangeAllocator<kNv30MaxBuffers> vram_;
  uint32_t regions_used_ = 0;   // bit i: tile region i belongs to a buffer
  uint64_t vram_used_ = 0, gart_used_ = 0;
  uint64_t gart_bytes_ = 0;
  uint64_t clock_ = 0;
  bool ready_ = false;
};

// Nv30BufferBackend over the device's parts: PGRAPH's tile regions (with PFIFO paused, section 9), the GART, and the kernel channel's
// M2MF copies and reference-counter fences. VRAM side of a copy: the channel's VRAM DMA object; GART side: its GART DMA object.
class Nv30DeviceBufferBackend final : public Nv30BufferBackend {
 public:
  Nv30DeviceBufferBackend(Nv30Graph& graph, Nv30Fifo& fifo, Nv30Gart& gart, Nv30KernelChannel& channel, driver::ITimeSource& time,
                          bool big_endian)
      : graph_(graph), fifo_(fifo), gart_(gart), channel_(channel), time_(time), big_endian_(big_endian) {}
  Nv30Status set_tile_region(uint32_t index, const Nv30TileRequest& request) override;
  Optional<uint64_t> gart_map(ArrayView<const uint64_t> pages) override;
  Nv30Status gart_unmap(uint64_t offset) override;
  Nv30Status copy(bool src_vram, uint64_t src, bool dst_vram, uint64_t dst, uint64_t bytes) override;
  Nv30Status fence(uint32_t* sequence) override;
  bool fence_done(uint32_t sequence) override;
  Nv30Status wait(uint32_t sequence) override;

 private:
  Nv30Graph& graph_;
  Nv30Fifo& fifo_;
  Nv30Gart& gart_;
  Nv30KernelChannel& channel_;
  driver::ITimeSource& time_;
  bool big_endian_;
};

// The M2MF copy of `bytes` (a multiple of 4 KiB): 4 KiB lines, as many as the bytes hold (the channel splits them by 2047). Empty when an
// offset does not fit the 32-bit method or the size is not whole pages.
[[nodiscard]] Optional<Nv30Copy> nv30_page_copy(bool src_vram, uint64_t src, bool dst_vram, uint64_t dst, uint64_t bytes);

}  // namespace hardware::nv_nv30
