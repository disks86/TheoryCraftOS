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

// VRAM of an NVIDIA GPU (docs/Hardware/Nvidia/MemoryAndFifo.md 9.1, 9.2 and 7.1 step 2): its size, type and organisation read from the
// frame-buffer registers of every generation, the heaps the driver may allocate from, the NISO pollers of the MCP7x stolen-memory parts,
// the VRAM allocator with the generation's placement rules, and the compression-tag allocator.
//
// Detection only reads registers (BAR0 through an IRegisterSpace); the one write sequence is nvmf_program_niso_pollers. Types that the
// document says come from the VBIOS memory table (GF100 and later; NV50-family DDR2/DDR3) are reported as the strap index the family
// unit looks up there.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoChip.hpp"
#include "Utility/ByteBuffer.hpp"
#include "Utility/Optional.hpp"
#include "Utility/RangeAllocator.hpp"

namespace hardware::nv_memfifo {

// ---- Registers read here (5.1, 5.2, 9.1) ----
inline constexpr uint32_t kNvmfPfbBoot0 = 0x100000;
inline constexpr uint32_t kNvmfPfbCfg0 = 0x100200;
inline constexpr uint32_t kNvmfPfbCfg1 = 0x100204;
inline constexpr uint32_t kNvmfPfbCstatus = 0x10020c;
inline constexpr uint32_t kNvmfPfbRblockMode = 0x100250;
inline constexpr uint32_t kNvmfPfbZcompTags = 0x100320;
inline constexpr uint32_t kNvmfNv41RamType = 0x100474;
inline constexpr uint32_t kNvmfNv50RamType = 0x100714;
inline constexpr uint32_t kNvmfNv49RamType = 0x100914;
inline constexpr uint32_t kNvmfNv20RamType = 0x001218;
inline constexpr uint32_t kNvmfPbusUnits = 0x001540;
inline constexpr uint32_t kNvmfStolenBase = 0x100e10;
inline constexpr uint32_t kNvmfStolenSize = 0x100e14;
inline constexpr uint32_t kNvmfPollerCfg = 0x100c14;
inline constexpr uint32_t kNvmfPollerDniso = 0x100c18;
inline constexpr uint32_t kNvmfPollerHostnb = 0x100c1c;
inline constexpr uint32_t kNvmfPollerFlush = 0x100c24;
inline constexpr uint32_t kNvmfFbpCount = 0x022438;
inline constexpr uint32_t kNvmfFbpaCount = 0x02243c;
inline constexpr uint32_t kNvmfGm200LtcsPerFbp = 0x022450;
inline constexpr uint32_t kNvmfGm200FbpasPerFbp = 0x022458;
inline constexpr uint32_t kNvmfGf100FbpaDisable = 0x022554;
inline constexpr uint32_t kNvmfGm107FbpaDisable = 0x021c14;
inline constexpr uint32_t kNvmfGm200FbpDisable = 0x021d38;
inline constexpr uint32_t kNvmfGm200LtcDisable = 0x021d70;   // + 4 x FBP
inline constexpr uint32_t kNvmfGf100FbpaSize = 0x11020c;     // + 0x1000 x FBPA, MiB
inline constexpr uint32_t kNvmfGp100FbpaSize = 0x90020c;     // + 0x4000 x FBPA, MiB
inline constexpr uint32_t kNvmfLocalMemoryRange = 0x100ce0;
inline constexpr uint32_t kNvmfGa102LocalMemorySize = 0x1183a4;
inline constexpr uint32_t kNvmfStrap = 0x101000;

inline constexpr uint64_t kNvmfVgaReserve = 256 * 1024;      // the first 256 KiB (VGA memory), NV50 and later
inline constexpr uint64_t kNvmfVbiosReserve = 1024 * 1024;   // the last 1 MiB (VBIOS and firmware images), NV50 and later
inline constexpr uint64_t kNvmfMcpPollerBytes = 4096;        // MCP7x: the NISO poller page below the VBIOS reservation
inline constexpr uint64_t kNvmfVramUnit = 4096;              // allocation granularity (9.2)

enum class NvMemFifoRamType : uint8_t {
  Unknown,
  Sgram,
  Sdram,
  Ddr1,
  Ddr2,        // NV50 family type 1: DDR2, or DDR3 if the VBIOS memory table says so (ddr3_possible)
  Gddr2,
  Gddr3,
  Gddr4,
  Gddr5,
  Stolen,      // system memory set aside by the firmware (NV1A/NV1F, C51, MCP7x)
  FromVbios,   // GF100 and later: index ram_strap into the VBIOS memory-type table (VideoBios.md)
};
const char* nvmf_ram_type_name(NvMemFifoRamType type);

enum class NvMemFifoVramStatus : uint8_t {
  Ok,
  UnknownChip,      // the chip description is "unknown"
  NoVram,           // Tegra: everything is system memory
  NeedHostBridge,   // NV1A/NV1F: pass the host bridge's configuration register (9.1)
  Dead,             // a size register read all-ones: the GPU has fallen off the bus
  BadValue,         // the registers describe no usable memory (zero size, no LTC, a size below the reservations)
};
const char* nvmf_vram_status_name(NvMemFifoVramStatus status);

// One range the VRAM allocator may hand out. `compressible`/`scanout` are false for the upper heap of a mixed-memory board (9.1 step 5).
struct NvMemFifoHeap {
  uint64_t start = 0;
  uint64_t bytes = 0;
  bool compressible = true;
  bool scanout = true;
  uint64_t end() const { return start + bytes; }
};

struct NvMemFifoVram {
  uint64_t size = 0;                     // bytes of memory the GPU reports
  NvMemFifoRamType type = NvMemFifoRamType::Unknown;
  bool ddr3_possible = false;            // NV50 family type 1 (5.2)
  uint8_t ram_strap = 0;                 // NV50+: 0x101000 [5:2], the VBIOS memory-table index
  bool has_ram_strap = false;
  uint32_t partitions = 0;               // NV10-NV4x (0x100200 [1:0] + 1), NV50 family (popcount of 0x001540 [23:16])
  uint32_t partition_mask = 0;           // NV50 family
  uint32_t ranks = 0;                    // NV50 family
  uint64_t rblock = 0;                   // NV50 family row block (9.1 step 4)
  uint64_t predicted_size = 0;           // NV50 family: the size the row geometry predicts; differs from `size` on boards nouveau warns about
  uint64_t stolen_base = 0;              // MCP7x: physical base of the stolen memory (PTEs add it, 9.5.1)
  uint64_t poller_base = 0;              // MCP7x: offset of the NISO poller page inside stolen memory
  bool width_128 = false;                // NV04/NV05 BOOT_0 bit 2
  uint32_t fbps = 0;                     // GF100-GP100: frame-buffer partitions present / with memory
  uint32_t ltcs = 0;                     // GF100-GP100: L2 slices with memory
  uint64_t lower = 0;                    // GF100-GP100: bytes addressed normally (== size unless mixed)
  bool mixed = false;                    // GF100-GP100 mixed-memory board (9.1 step 5)
  NvMemFifoHeap heaps[2];
  uint8_t heap_count = 0;
};

// What detection needs besides BAR0. `host_bridge_config` is NV1A: PCI 0:0.1 register 0x7c, NV1F: register 0x84 (read by the caller,
// which owns PCI configuration access).
struct NvMemFifoVramInputs {
  Optional<uint32_t> host_bridge_config;
};

// Reads VRAM size, type and organisation (9.1) and the heap layout (7.1 step 2, 9.1). Reads only.
[[nodiscard]] NvMemFifoVramStatus nvmf_detect_vram(const NvMemFifoChip& chip, driver::IRegisterSpace& bar0, const NvMemFifoVramInputs& inputs,
                                                   NvMemFifoVram* out);

// The NV1A/NV1F stolen size from the host bridge's configuration register value (9.1, B3); 0 for any other chip.
uint64_t nvmf_host_bridge_stolen_bytes(uint16_t chipset, uint32_t config_value);

// MCP77/MCP79/MCP89: programs the three NISO pollers in the documented order (9.1). False for a chip without them or a VRAM description
// that is not of such a chip.
[[nodiscard]] bool nvmf_program_niso_pollers(const NvMemFifoChip& chip, driver::IRegisterSpace& bar0, const NvMemFifoVram& vram);

// ---- VRAM allocator (9.2) ----

struct NvMemFifoVramRequest {
  uint64_t bytes = 0;
  uint64_t page_bytes = 4096;   // the page size the buffer will be mapped with: the alignment (a power of two, at least 4 KiB)
  uint8_t swizzle_class = 0;    // NV50 family: the kind's table value (1 not swizzled, 2 swizzled); 0 is taken as 1 (pitch)
  bool compressed = false;      // needs a heap that may carry compression
  bool scanout = false;         // will be displayed
};

struct NvMemFifoVramBlock {
  uint64_t address = 0;
  uint64_t bytes = 0;
  uint8_t heap = 0;
};

// The generation's VRAM allocator over the heaps of a detected NvMemFifoVram, on RangeAllocator. Not locked: the owner serializes.
//
// NV50 family: allocations of different bank-swizzle class never share a row block (rblock). Each class has its own range allocator over
// the heap; when an allocation first touches an rblock, the rblock becomes that class's and is reserved in the other class's allocator.
// RangeAllocator cannot give a reserved range back, so ownership of an rblock lasts until the heap holds no allocation of either class, when
// both are reset (status file, integration request R1 would let it return as soon as the rblock empties, as nouveau does).
class NvMemFifoVramAllocator {
 public:
  static constexpr uint32_t kRecords = 512;

  explicit NvMemFifoVramAllocator(allocators::IAllocator& allocator) : owners_(allocator) {}
  NvMemFifoVramAllocator(const NvMemFifoVramAllocator&) = delete;
  NvMemFifoVramAllocator& operator=(const NvMemFifoVramAllocator&) = delete;

  // Takes over the heaps of `vram`; false if there are none, they are not 4 KiB aligned, or the NV50 rblock map cannot be allocated.
  [[nodiscard]] bool initialize(const NvMemFifoChip& chip, const NvMemFifoVram& vram);
  // Takes [start, start + bytes) out of the heap that holds it for good (pre-NV50 instance memory, a firmware region). On the NV50 family
  // the range is widened to whole rblocks, which then belong to no class.
  [[nodiscard]] bool reserve(uint64_t start, uint64_t bytes);
  // Empty when no heap has room (an ordinary outcome) or the request is malformed.
  [[nodiscard]] Optional<NvMemFifoVramBlock> allocate(const NvMemFifoVramRequest& request);
  [[nodiscard]] bool release(uint64_t address);
  uint32_t allocation_count() const;
  // NV50 family: the class owning the rblock at `address` (0 none, 1, 2, 3 reserved); 0 elsewhere.
  uint8_t rblock_owner(uint64_t address) const;

 private:
  struct Heap {
    NvMemFifoHeap range;
    RangeAllocator<kRecords> space[2];   // [0]: every allocation (or NV50 class 1); [1]: NV50 class 2
  };
  [[nodiscard]] Optional<NvMemFifoVramBlock> allocate_in(uint8_t index, const NvMemFifoVramRequest& request, uint64_t bytes, uint64_t align);
  [[nodiscard]] bool claim_rblocks(Heap& heap, uint8_t cls, uint64_t address, uint64_t bytes);
  void reset_classes(Heap& heap);

  Heap heaps_[2];
  uint8_t heap_count_ = 0;
  bool nv50_ = false;
  uint64_t rblock_ = 0;
  ByteBuffer owners_;   // NV50 family, heap 0: one byte per rblock (0 none, 1, 2)
};

// ---- Compression tags (9.2) ----

enum class NvMemFifoTagScheme : uint8_t {
  None,      // no compression: Tegra GM20B/GP10B, GP100+ without GSP-RM (9.5.3), MCP7x (9.5.1)
  Zcomp,     // NV20-NV4x Z compression: 0x100320 + 1 tags, one per tile region's compression unit
  Nv50,      // one tag per 64 KiB x compression mode (1 or 2)
  TagLine,   // GF100-GM20x: one tag line per 128 KiB (64 KiB with 64 KiB big pages before GM20x)
};

class NvMemFifoTagAllocator {
 public:
  // NV20-NV50 family: the count comes from 0x100320; GF100+: `tag_lines` from the LTC (NVC0Fermi.md), ignored before. `big_page_bytes` is
  // the GF100-GM10x big-page size (64 or 128 KiB).
  [[nodiscard]] bool initialize(const NvMemFifoChip& chip, driver::IRegisterSpace& bar0, uint32_t tag_lines, uint64_t big_page_bytes);
  NvMemFifoTagScheme scheme() const { return scheme_; }
  uint32_t tags() const { return tags_; }
  // How many tags a buffer of `bytes` needs; `comp_mode` is the NV50 compression mode (1 or 2), ignored elsewhere. Empty for a bad request,
  // for a scheme without tags, and for Zcomp, whose tag arithmetic per tile region is NV30NV40.md's (the caller passes the count).
  [[nodiscard]] Optional<uint32_t> tags_for(uint64_t bytes, uint8_t comp_mode) const;
  // The first of `count` consecutive tags; empty when none are left (an ordinary outcome) or the scheme has none.
  [[nodiscard]] Optional<uint32_t> allocate(uint32_t count);
  [[nodiscard]] bool release(uint32_t first);
  uint64_t bytes_per_tag() const { return bytes_per_tag_; }

 private:
  NvMemFifoTagScheme scheme_ = NvMemFifoTagScheme::None;
  uint32_t tags_ = 0;
  uint64_t bytes_per_tag_ = 0;
  RangeAllocator<256> space_;
};

}  // namespace hardware::nv_memfifo
