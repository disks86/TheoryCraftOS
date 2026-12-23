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

// PGRAPH of the Nv30 unit (docs/Hardware/Nvidia/NV30NV40.md sections 7, 9, 11 and 14):
//   - the NV30-family and NV40-family initialisation sequences, with the context table (Rankine) or the context program upload (Curie);
//   - per-channel context images: allocated in instance memory, filled with the defaults of the context companions, entered in the
//     context table (Rankine) or bound through RAMFC (Curie, with Nv30Fifo), and unloaded before they are freed;
//   - the PGRAPH interrupt half: decode of INTR, NSTATUS, NSOURCE and the trapped method, the Curie DMA_VTX_PROTECTION write-back,
//     acknowledge and FIFO restart;
//   - tile regions and depth compression: the TILE word of every chip form, the tag pools, and the PFB, PGRAPH (sets and RDI) and PMPEG
//     mirrors, written with PFIFO paused and PGRAPH idle.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV30NV40/Nv30Context.generated.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV30NV40/Nv30Fifo.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV30NV40/Nv30Instmem.hpp"
#include "Utility/RangeAllocator.hpp"

namespace hardware::nv_nv30 {

inline constexpr uint32_t kNv30PgraphNotify = 1u << 0;
inline constexpr uint32_t kNv30PgraphMissingHw = 1u << 4;
inline constexpr uint32_t kNv30PgraphContextSwitch = 1u << 12;
inline constexpr uint32_t kNv30PgraphBufferNotify = 1u << 16;
inline constexpr uint32_t kNv30PgraphError = 1u << 20;
inline constexpr uint32_t kNv30NsourceDmaVtxProtection = 1u << 16;
inline constexpr uint32_t kNv30MaxTileRegions = 15;

// The context program and image of a Curie chip, the image defaults of a Rankine 3D class. Null for a chip the companions do not list.
const Nv30CurieContext* nv30_curie_context(uint8_t chipset);
const Nv30RankineContext* nv30_rankine_context(uint16_t class_3d);

// Writes the image defaults of `fills` into `image` (which the caller zeroed). False when a fill leaves the image.
[[nodiscard]] bool nv30_apply_context_fills(ByteView image, const Nv30ContextFill* fills, uint32_t fill_count);

struct Nv30GraphConfig {
  uint64_t bar1_bytes = 0;   // the VRAM BAR's size: `vramsz` of the NV40-family step 11 is bar1_bytes - 1
  uint32_t partitions = 1;   // memory partitions (the tag pools are allocated per partition)
};

// One PGRAPH interrupt, decoded (section 14).
struct Nv30GraphReport {
  uint32_t intr = 0;           // the bits seen and acknowledged
  uint32_t nstatus = 0;
  uint32_t nsource = 0;
  uint32_t channel = 0;        // Rankine: TRAPPED_ADDR bits 24:20
  uint32_t context = 0;        // Curie: the current context (0x40032c & 0xfffff), the image's instance address >> 4
  uint32_t subchannel = 0;
  uint32_t method = 0;         // byte offset (bits 12:2 of TRAPPED_ADDR, kept in place)
  uint32_t data = 0;
  uint32_t object_class = 0;   // Rankine: 0x400160 + 4 * subchannel; 0 on Curie (the caller reads it from the object)
  bool vtx_protection_cleared = false;
  bool device_gone = false;
};

// A tile region as the caller asks for it. `start` and `bytes` multiples of the chip's granularity (16 or 64 KiB), `pitch` a multiple
// of 256 at most 0xff00; `zeta` a depth surface; `bpp32` NOUVEAU_GEM_TILE_32BPP (the depth format); `compress` asks for tags.
struct Nv30TileRequest {
  uint64_t start = 0;
  uint64_t bytes = 0;
  uint32_t pitch = 0;
  bool zeta = false;
  bool bpp32 = false;
  bool compress = false;
};

// The register words of one region (all zero for a disabled region).
struct Nv30TileWords {
  uint32_t tile = 0;
  uint32_t limit = 0;
  uint32_t pitch = 0;
  uint32_t zcomp = 0;
};

// TILE, TLIMIT and TSIZE of `request` on `chip` (section 9), ZCOMP left 0. Empty when the request does not fit the chip's fields.
[[nodiscard]] Optional<Nv30TileWords> nv30_tile_words(const Nv30Chip& chip, const Nv30TileRequest& request);
// The tags a compressed region of `bytes` needs on `chip` (section 9), 0 on a chip without depth compression.
uint32_t nv30_zcomp_tags(const Nv30Chip& chip, uint64_t bytes, uint32_t partitions);
// The ZCOMP word for tags [first, first + count). 0 when the chip or the format has no compression (Curie compresses only 32BPP).
uint32_t nv30_zcomp_word(const Nv30Chip& chip, uint32_t first, uint32_t count, bool bpp32, bool big_endian);

class Nv30Graph {
 public:
  Nv30Graph() = default;
  Nv30Graph(const Nv30Graph&) = delete;
  Nv30Graph& operator=(const Nv30Graph&) = delete;

  // The init sequence of section 7 for the chip's family, then every tile region disabled. Unsupported for a chip without a context
  // program or image; OutOfMemory when the Rankine context table cannot be placed in instance memory.
  [[nodiscard]] Nv30Status initialize(const Nv30Chip& chip, driver::IRegisterSpace& bar0, Nv30Instmem& instmem, const Nv30GraphConfig& config);
  // Gives back the context table.
  void shutdown();

  bool ready() const { return instmem_ != nullptr; }
  // The per-channel image size: the Rankine class size or the Curie program's.
  uint32_t context_bytes() const { return context_bytes_; }
  uint32_t context_table() const { return context_table_; }

  // Allocates and fills the channel's image, enters it in the context table (Rankine) or binds it through `fifo` (Curie). Returns its
  // instance address. Empty when instance memory is full or the channel is bad.
  [[nodiscard]] Optional<uint32_t> create_context(uint32_t channel, Nv30Fifo& fifo);
  // Unloads the channel's image from PGRAPH (section 11), removes it from the table, and frees it. Timeout when PGRAPH did not finish
  // the save in 2 s: the image is then kept (PGRAPH may still write it) and the caller resets the engine.
  [[nodiscard]] Nv30Status destroy_context(uint32_t channel, uint32_t image, driver::ITimeSource& time);

  // The PGRAPH half of the interrupt (section 14). False when nothing was pending.
  bool interrupt(Nv30GraphReport* report);
  // True when STATUS reads 0 (NV40: bit 14 ignored) within 2 s.
  [[nodiscard]] Nv30Status wait_idle(driver::ITimeSource& time);

  // Programs region `index` (section 9): PFIFO paused through `fifo`, PGRAPH idle, then PFB, the PGRAPH mirrors and the PMPEG mirror;
  // tags allocated when asked for and available (otherwise ZCOMP stays 0, not an error). A request with bytes == 0 disables the region
  // and frees its tags. BadArgument for a request outside the chip's fields; Timeout when PFIFO or PGRAPH does not stop.
  [[nodiscard]] Nv30Status set_tile_region(uint32_t index, const Nv30TileRequest& request, bool big_endian, Nv30Fifo& fifo, driver::ITimeSource& time);
  Nv30TileWords tile_region(uint32_t index) const { return index < kNv30MaxTileRegions ? regions_[index] : Nv30TileWords{}; }
  // Curie: the context program's instruction pointer (0x400308 bits 31:24) when the last unload timed out.
  uint32_t last_program_counter() const { return last_program_counter_; }
  uint32_t zcomp_tags_free() const { return static_cast<uint32_t>(tags_.free_bytes()); }

 private:
  void init_rankine();
  void init_curie();
  void write_region(uint32_t index, const Nv30TileWords& words);
  void rdi_write(uint32_t index, uint32_t value);
  [[nodiscard]] bool poll_idle(driver::ITimeSource& time);

  Nv30Chip chip_{};
  driver::IRegisterSpace* bar0_ = nullptr;
  Nv30Instmem* instmem_ = nullptr;
  const Nv30CurieContext* curie_ = nullptr;
  const Nv30RankineContext* rankine_ = nullptr;
  Nv30GraphConfig config_{};
  uint32_t context_bytes_ = 0;
  uint32_t context_table_ = 0;
  uint32_t last_program_counter_ = 0;
  Nv30TileWords regions_[kNv30MaxTileRegions]{};
  uint32_t region_tags_[kNv30MaxTileRegions]{};   // first tag + 1 of the region's tags, 0 for none
  RangeAllocator<kNv30MaxTileRegions + 1> tags_;
};

}  // namespace hardware::nv_nv30
