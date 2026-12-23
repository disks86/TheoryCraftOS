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

// The aux translation table of Meteor Lake and Arrow Lake (docs/Hardware/Intel/XeHPG.md 9.9): the three-level table that maps
// main-surface GPU addresses (1 MiB granules) to their CCS (4 KiB per granule), the per-engine base and invalidation registers, and the
// command sequences that load the base into a context and invalidate an engine's cached entries after a change.
//
// Layout (12.70-12.74): level 3 and level 2 tables of 4096 64-bit entries (32 KiB, 32 KiB aligned) indexed by address bits 47:36 and
// 35:24; level 1 tables of 16 entries (2 KiB, 2 KiB aligned) indexed by bits 23:20. Bit 0 of every entry is "valid"; an L3 entry holds
// the L2 table address (bits 47:15), an L2 entry the L1 table address, an L1 entry the CCS address (4 KiB aligned). Format bits 63:52 of
// version 12.0 are written 0 (the format comes from the surface state).
//
// Not synchronized: the owner of the table (the kernel's memory manager) serializes map and unmap. Tables are device memory; every entry
// written is cleaned to memory (the walker does not snoop the CPU caches on every platform).
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemCommands.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemPlatform.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgPlatform.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgStatus.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/Optional.hpp"

namespace hardware::intel_xehpg {

inline constexpr uint64_t kAuxGranule = 1ull << 20;        // main surface per L1 entry
inline constexpr uint64_t kAuxCcsGranule = 4096;            // CCS per granule
inline constexpr uint64_t kAuxL3L2TableBytes = 32 * 1024;
inline constexpr uint64_t kAuxL1TableBytes = 2 * 1024;
inline constexpr uint32_t kAuxL3L2Entries = 4096, kAuxL1Entries = 16;
inline constexpr uint64_t kAuxAddressLimit = 1ull << 48;
inline constexpr uint64_t kAuxValid = 1;
inline constexpr uint64_t kAuxAddressMask = 0x0000'FFFF'FFFF'F000ull;   // the CCS address bits of an L1 entry (47:12)

constexpr uint32_t aux_l3_index(uint64_t address) { return static_cast<uint32_t>((address >> 36) & 0xFFF); }
constexpr uint32_t aux_l2_index(uint64_t address) { return static_cast<uint32_t>((address >> 24) & 0xFFF); }
constexpr uint32_t aux_l1_index(uint64_t address) { return static_cast<uint32_t>((address >> 20) & 0xF); }

// The entry encoders. False for an address not aligned as the level requires or not below 2^48.
[[nodiscard]] bool aux_l3_entry(uint64_t l2_table, uint64_t* entry);
[[nodiscard]] bool aux_l2_entry(uint64_t l1_table, uint64_t* entry);
[[nodiscard]] bool aux_l1_entry(uint64_t ccs, uint64_t* entry);

// The registers of one engine (9.9 table): the base pair (low, then high) and the invalidation register (bit 0).
struct AuxEngineRegisters {
  uint32_t base_low = 0, base_high = 0, invalidate = 0;
};
// For render 0, video decode 0-3, video enhance 0-1, compute 0 and copy 0. False for any other engine.
[[nodiscard]] bool aux_engine_registers(intel_mem::EngineClass engine_class, uint32_t instance, AuxEngineRegisters* out);

// The base pairs a command buffer of an engine class loads (9.9, as the media driver does on Meteor Lake): render and compute load the
// render and the compute 0 pairs, video decode the video decode 0 and 2 pairs, video enhance the video enhance 0 pair, copy the copy pair.
uint32_t aux_context_pairs(intel_mem::EngineClass engine_class, AuxEngineRegisters (&out)[2]);
// MI_LOAD_REGISTER_IMM of those pairs with the table root (low then high per pair). Unsupported on a family without the aux table
// (DG2, ATS-M have flat CCS) and for the OTHER class; BadArgument for a root that is not 32 KiB aligned below 2^48; NoSpace (nothing
// written) when it does not fit.
[[nodiscard]] XeHpgStatus emit_aux_context_setup(const XeHpgIdentity& identity, intel_mem::IntelMemCommandWriter& w,
                                                 intel_mem::EngineClass engine_class, uint64_t root);
inline constexpr uint32_t kAuxContextSetupMaxDwords = 1 + 4 * 2;

// The invalidation after table entries changed (9.9, 10.4 step 3): MI_LOAD_REGISTER_IMM of 1 to the engine's invalidation register
// (with bit 17, MMIO remap, when `remap`: the ring sequence of 10.4 sets it so the offset reaches the right instance), then
// MI_SEMAPHORE_WAIT in register-poll mode until that register reads 0. Same failures as above; BadArgument for an engine without one.
[[nodiscard]] XeHpgStatus emit_aux_invalidate(const XeHpgIdentity& identity, intel_mem::IntelMemCommandWriter& w,
                                              intel_mem::EngineClass engine_class, uint32_t instance, bool remap);
inline constexpr uint32_t kAuxInvalidateDwords = 3 + 4;
inline constexpr uint32_t kMiLriMmioRemap = 1u << 17;
inline constexpr uint32_t kMiSemaphoreWaitRegisterPollHeader = 0x0e000002u | (1u << 16) | (1u << 15) | (4u << 12);   // equal, poll

class XeHpgAuxTable {
 public:
  explicit XeHpgAuxTable(allocators::IAllocator& allocator) : allocator_(allocator), tables_(allocator) {}
  XeHpgAuxTable(const XeHpgAuxTable&) = delete;
  XeHpgAuxTable& operator=(const XeHpgAuxTable&) = delete;

  // Allocates the L3 table. Unsupported on a family without the aux table, OutOfMemory.
  [[nodiscard]] XeHpgStatus initialize(const XeHpgIdentity& identity);
  void shutdown();
  bool ready() const { return root_ != 0; }
  // The bus address of the L3 table, for emit_aux_context_setup.
  uint64_t root() const { return root_; }
  uint32_t table_count() const { return static_cast<uint32_t>(tables_.count()); }

  // Maps the main surface [main, main + bytes) (1 MiB aligned, a multiple of 1 MiB) to its CCS from `ccs` (4 KiB aligned, contiguous,
  // bytes / 256 long). BadArgument for a bad range, Busy when part of it is mapped already (nothing changed), OutOfMemory (nothing
  // mapped; tables allocated on the way stay for the next map), NotReady before initialize().
  [[nodiscard]] XeHpgStatus map(uint64_t main, uint64_t ccs, uint64_t bytes);
  // Takes the range out (entries not mapped are passed over). After it the engines must be invalidated (emit_aux_invalidate) before the
  // CCS memory is reused: needs_invalidate() turns true.
  [[nodiscard]] XeHpgStatus unmap(uint64_t main, uint64_t bytes);
  // The CCS address of the byte of main surface at `main` (its granule's CCS start + the offset within the granule / 256).
  Optional<uint64_t> translate(uint64_t main) const;
  bool needs_invalidate() const { return needs_invalidate_; }
  void invalidated() { needs_invalidate_ = false; }

 private:
  // The table at a bus address this object allocated (sized by its level). The only place a bus address becomes a CPU view.
  static ByteView table_view(uint64_t bus, uint64_t bytes) { return ByteView(driver::dma_pointer(bus), bytes); }
  static uint64_t load(ByteView table, uint32_t index);
  static void store(ByteView table, uint32_t index, uint64_t value);
  uint64_t new_table(uint64_t bytes);
  // The L1 table of `address`; 0 if missing (and not created, or out of memory).
  uint64_t l1_table(uint64_t address, bool create);

  allocators::IAllocator& allocator_;
  List<driver::DmaBuffer> tables_;   // tables_[0] is the L3 table
  uint64_t root_ = 0;
  bool needs_invalidate_ = false;
};

}  // namespace hardware::intel_xehpg
