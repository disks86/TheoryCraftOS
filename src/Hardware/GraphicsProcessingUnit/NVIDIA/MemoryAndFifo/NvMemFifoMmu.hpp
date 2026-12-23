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

// The MMU's register side and instance-memory access (docs/Hardware/Nvidia/MemoryAndFifo.md 5.3, 6.1, 6.2, 6.4 and 9.4): the GF100+
// instance-block page-directory binding (PDB, limit, the 64 GV100 subcontexts), the TLB invalidate sequences of every generation with
// every field of the trigger, the PRAMIN window, and the BAR write-path flushes and bind waits.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoChip.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoPageFormat.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/Optional.hpp"

namespace hardware::nv_memfifo {

// NoDevice: the GPU answered all-ones (it fell off the bus or lost power).
enum class NvMemFifoWait : uint8_t { Ok, Timeout, BadArgument, Unsupported, NoDevice };
const char* nvmf_wait_name(NvMemFifoWait wait);

// ---- Instance block page directory (9.4, GF100 and later) ----

inline constexpr uint32_t kNvmfInstPdbLo = 0x200;
inline constexpr uint32_t kNvmfInstPdbHi = 0x204;
inline constexpr uint32_t kNvmfInstLimitLo = 0x208;
inline constexpr uint32_t kNvmfInstLimitHi = 0x20c;
inline constexpr uint32_t kNvmfInstAtsPasid = 0x21c;
inline constexpr uint32_t kNvmfInstSubctxValid = 0x298;
inline constexpr uint32_t kNvmfInstSubctxPdb = 0x2a0;   // + 0x10 x subcontext
inline constexpr uint32_t kNvmfSubcontexts = 64;

struct NvMemFifoPdb {
  NvMemFifoAperture aperture = NvMemFifoAperture::Vram;   // VRAM, coherent or non-coherent system memory (never peer)
  uint64_t address = 0;                                   // the root page directory, 4 KiB aligned
  bool volatile_ = false;                                 // bit 2 (nouveau: with system coherent)
  bool big_page_64k = false;                              // bit 11 (GM200+: 64 KiB big pages, else 128 KiB)
  bool fault_replay_tex = false;                          // bit 4 (GP100+ replayable faults)
  bool fault_replay_gcc = false;                          // bit 5
  uint64_t limit = 0;                                     // address-space limit - 1 (0x208/0x20c)
  uint64_t subcontext_mask = 1;                           // GV100+: valid subcontexts (nouveau: subcontext 0 only)
};

// The 0x200 word for `pdb` (TARGET, VOL, replay bits, VER2, big page, address 31:12); empty for a field the chip lacks.
[[nodiscard]] Optional<uint32_t> nvmf_pdb_word(const NvMemFifoChip& chip, const NvMemFifoPdb& pdb);
// Writes PDB, limit and (GV100+) ATS/PASID = 0, the subcontext valid mask and the 64 subcontext PDBs (the PDB for valid ones, 1/1 for the
// others). False for chips before GF100 or with GSP-RM-owned instance blocks (VER3), a bad field, or a block smaller than 4 KiB.
[[nodiscard]] bool nvmf_bind_instance_pdb(const NvMemFifoChip& chip, ByteView block, const NvMemFifoPdb& pdb);
// Unbind: clears 0x200 and 0x208.
[[nodiscard]] bool nvmf_unbind_instance_pdb(ByteView block);

// ---- TLB invalidation (6.4) ----

// NV50 engine ids for 0x100c80.
inline constexpr uint32_t kNvmfNv50TlbGr = 0x00, kNvmfNv50TlbVp = 0x01, kNvmfNv50TlbBar = 0x06, kNvmfNv50TlbMpeg = 0x08,
                          kNvmfNv50TlbBsp = 0x09, kNvmfNv50TlbCipher = 0x0a, kNvmfNv50TlbCe = 0x0d;
[[nodiscard]] NvMemFifoWait nvmf_nv50_tlb_flush(const NvMemFifoChip& chip, driver::IRegisterSpace& bar0, driver::ITimeSource& time,
                                                uint32_t engine);

enum class NvMemFifoReplay : uint8_t { None, Start, StartAckAll, CancelTargeted, CancelGlobal, CancelVaGlobal };

// Every field of the invalidate trigger (0x100cbc / 0xb830b0).
struct NvMemFifoInvalidate {
  bool all_va = true;
  bool all_pdb = false;
  bool hub_only = false;
  NvMemFifoReplay replay = NvMemFifoReplay::None;
  bool sys_membar = false;
  uint8_t ack = 0;                  // 0 none, 1 globally, 2 intranode
  uint8_t cancel_client = 0;        // [14:9]
  uint8_t cancel_gpc = 0;           // [19:15]
  bool cancel_hub = false;          // [20] client type
  bool use_pasid = false, use_size = false, prop_flush = false;   // TU102+
  uint8_t cache_level = 0;          // [26:24]: invalidate level, or the cancel access type
  // Targeted (all_va = false): the virtual address, written to 0x100cb4 / 0x100ce8 (GF100-GV100).
  uint64_t va = 0;
};
// nouveau's types: 1 (one PDB), 5 (a BAR space before TU102), 7 (a BAR space on TU102+, or every PDB of the hub), 0x0b, 0x1b.
NvMemFifoInvalidate nvmf_invalidate_from_type(uint32_t type);
// The trigger value without bit 31; empty if a field does not fit or the chip lacks it (GF100-GM10x: bits 0-2 only; REPLAY GP100+;
// bits 21-23 TU102+).
[[nodiscard]] Optional<uint32_t> nvmf_invalidate_type(const NvMemFifoChip& chip, const NvMemFifoInvalidate& request);

// GF100-GV100 and TU102+ (non-GSP): the documented sequence for the address space whose root is `pdb` (ignored with all_pdb).
// TU102+ have no targeted-VA, PASID or size registers in the document's path (0xb830xx), so a targeted invalidate and USE_PASID / USE_SIZE
// are refused there, and the GF100-GV100 trigger has no USE_PASID / USE_SIZE fields (status file).
[[nodiscard]] NvMemFifoWait nvmf_tlb_invalidate(const NvMemFifoChip& chip, driver::IRegisterSpace& bar0, driver::ITimeSource& time,
                                                NvMemFifoAperture aperture, uint64_t pdb, const NvMemFifoInvalidate& request);

// ---- PRAMIN window (6.1) and BAR flushes (6.2) ----

inline constexpr uint32_t kNvmfPraminBase = 0x700000;
inline constexpr uint32_t kNvmfPraminBytes = 0x100000;

// Instance memory through BAR0 0x700000. NV04-NV4x: offsets into instance memory below 1 MiB. NV50-AD10x: any VRAM or system address,
// through the 0x001700 window (moved to the 1 MiB that holds the address). GH100+: VRAM through 0x10fd40. The window register is read at
// construction and written back by restore() and the destructor, so a user of the window elsewhere is not disturbed.
class NvMemFifoPramin {
 public:
  NvMemFifoPramin(const NvMemFifoChip& chip, driver::IRegisterSpace& bar0);
  ~NvMemFifoPramin() { restore(); }
  NvMemFifoPramin(const NvMemFifoPramin&) = delete;
  NvMemFifoPramin& operator=(const NvMemFifoPramin&) = delete;

  [[nodiscard]] bool read32(NvMemFifoAperture aperture, uint64_t address, uint32_t* value);
  [[nodiscard]] bool write32(NvMemFifoAperture aperture, uint64_t address, uint32_t value);
  void restore();

 private:
  [[nodiscard]] Optional<uint32_t> window_for(NvMemFifoAperture aperture, uint64_t address);

  NvMemFifoChip chip_;   // a copy: the caller's description may be a temporary
  driver::IRegisterSpace& bar0_;
  uint32_t window_register_ = 0;   // 0: none (NV04-NV4x)
  uint32_t saved_ = 0;
  uint32_t current_ = 0;
  bool moved_ = false;
};

// The BAR write-path flush after CPU writes through BAR1/BAR2 (NV50 0x00330c, G84-AD10x 0x070000, GH100+ the XAL token flush).
// Unsupported before NV50.
[[nodiscard]] NvMemFifoWait nvmf_bar_flush(const NvMemFifoChip& chip, driver::IRegisterSpace& bar0, driver::ITimeSource& time);
// After changing a BAR binding: GF100-GK2xx flush twice; GM107+ poll the bind status (0x001710, TU102+ 0xb80f50) for BAR `bar` (1 or 2).
[[nodiscard]] NvMemFifoWait nvmf_bar_bind_wait(const NvMemFifoChip& chip, driver::IRegisterSpace& bar0, driver::ITimeSource& time,
                                               uint32_t bar);

}  // namespace hardware::nv_memfifo
