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

// The Fermi frame buffer and the MMU's register side (docs/Hardware/Nvidia/NVC0Fermi.md sections 4.1, 5.4, 5.5, 9.2, 9.5, 9.6, 9.8 and
// 9.9): the PCI BAR layout with the BAR sizing, the frame-buffer partitions and VRAM size (through NvMemFifo's per-FBP detection), the
// memory type from the VBIOS M0203 table, the big-page select and system-memory flush page, the TLB invalidate and the double BAR flush,
// the GDDR5 training patterns and the training command, and the two DMA-object formats.
//
// Everything here is a register sequence or an encoder; the memory objects that use them (the BAR address spaces, instance memory and
// the VRAM allocator) are NvFermiMemory's. Not synchronized: the device serialises its memory set-up.
#pragma once
#include <stdint.h>
#include "Hardware/Bus/Pci/IPciBus.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoChip.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoMmu.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoVram.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiChip.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiStatus.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosMemory.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::nv_fermi {

namespace reg {
inline constexpr uint32_t kFlushPage = 0x100c10;          // system-memory flush page >> 8
inline constexpr uint32_t kInvalidatePdb = 0x100cb8;
inline constexpr uint32_t kInvalidateTrigger = 0x100cbc;
inline constexpr uint32_t kBarFlush = 0x070000;
inline constexpr uint32_t kBar1Binding = 0x001704;
inline constexpr uint32_t kBar2Binding = 0x001714;
inline constexpr uint32_t kPeepholeBinding = 0x001718;
inline constexpr uint32_t kTrainCommand0 = 0x10f910;
inline constexpr uint32_t kTrainCommand1 = 0x10f914;
inline constexpr uint32_t kTrainPattern1a = 0x10f918;
inline constexpr uint32_t kTrainPattern1b = 0x10f91c;
inline constexpr uint32_t kTrainPattern0a = 0x10f920;
inline constexpr uint32_t kTrainPattern0b = 0x10f924;
inline constexpr uint32_t kTrainIndexA = 0x10f968;
inline constexpr uint32_t kTrainIndexB = 0x10f96c;
inline constexpr uint32_t kTrainStatus = 0x110974;       // + 0x1000 x FBPA: bits 3:0 zero when done
}  // namespace reg

// The NvMemFifo description of a Fermi chip (the memory and FIFO blocks). False only for a chip NvMemFifo does not know (never for the
// nine chips of section 1.1).
[[nodiscard]] bool nvf_memfifo_chip(const NvFermiChip& chip, nv_memfifo::NvMemFifoChip* out);
// NvMemFifo's wait result as a Fermi status (NoDevice for all-ones, Unsupported, BadArgument and Timeout map one to one).
NvFermiStatus nvf_status_of(nv_memfifo::NvMemFifoWait wait);

// ---- B1: the PCI BARs (4.1) ----

inline constexpr uint64_t kNvfBar0MinBytes = 16ull << 20;     // BAR0: 16 MiB since NV40 (PRAMIN ends at 0x800000, PGRAPH below it)
inline constexpr uint64_t kNvfBar1MinBytes = 64ull << 20;     // BAR1: 64 MiB to 64 GiB on these boards
inline constexpr uint64_t kNvfBar1MaxBytes = 64ull << 30;
inline constexpr uint64_t kNvfBar2MinBytes = 1ull << 20;      // the instance aperture must at least hold the instance blocks of the BARs

struct NvFermiBarInfo {
  uint64_t base = 0;       // CPU physical address
  uint64_t bytes = 0;      // size, a power of two
  bool is_64bit = false;
  bool prefetchable = false;
};

struct NvFermiBarLayout {
  NvFermiBarInfo bar0;      // registers
  NvFermiBarInfo bar1;      // the BAR1 virtual address space
  NvFermiBarInfo bar2;      // nouveau's BAR2: the instance-memory aperture
  uint8_t bar2_index = 2;   // its PCI BAR index: 3 when BAR1 is 64-bit, else 2
};

// Checks sizes and types against 4.1 and works out the instance BAR's index: BAR0 32-bit and at least 16 MiB, BAR1 64 MiB to 64 GiB,
// the instance aperture at least 1 MiB, every size a power of two and every base aligned to it. BadArgument otherwise.
[[nodiscard]] NvFermiStatus nvf_bar_layout(const NvFermiBarInfo& bar0, const NvFermiBarInfo& bar1, const NvFermiBarInfo& bar2,
                                           NvFermiBarLayout* out);
// Sizes BAR0, BAR1 and the instance BAR through configuration space (PCI 3.0 6.2.5.1): memory decoding off in the command register,
// all-ones into each BAR (both halves of a 64-bit one), read back, restore, decoding restored. DeviceError for an I/O BAR or an empty one
// where a memory BAR must be; then nvf_bar_layout().
[[nodiscard]] NvFermiStatus nvf_size_bars(const IPciBus& pci, PciAddress address, NvFermiBarLayout* out);

// ---- E1: partitions and VRAM size (9.6) ----

struct NvFermiFb {
  nv_memfifo::NvMemFifoVram vram;   // size, partitions, LTCs, the mixed layout, the heaps (first 256 KiB and last 1 MiB left out)
  uint32_t fbpa_count = 0;          // FBPAs (GF108: 0x02243c; elsewhere one per partition)
  uint32_t fbpa_enabled = 0;        // bit per FBPA with memory, for the per-FBPA training wait (9.8)
};
// Reads the partition registers and lays out the heaps (NvMemFifo's per-FBP sizing; GF108 adds up the FBPAs of each partition). NoDevice
// for all-ones; DeviceError when the registers describe no usable memory or more FBPAs than the disable mask has bits.
[[nodiscard]] NvFermiStatus nvf_fb_detect(const NvFermiChip& chip, driver::IRegisterSpace& bar0, NvFermiFb* out);

// ---- E2: memory type (9.6) ----

enum class NvFermiRamType : uint8_t { Ddr2, Ddr3, Gddr3, Gddr5 };
const char* nvf_ram_type_name(NvFermiRamType type);
struct NvFermiRamInfo {
  NvFermiRamType type = NvFermiRamType::Gddr5;
  uint8_t strap = 0;        // (0x101000 & 0x3c) >> 2
  uint8_t ramcfg = 0;       // the M0203 group: the index into the rammap sub-entries
};
// The M0203 entry the strap selects (the ramcfg rule of VideoBios.PerfTables 13 through NvVbios). DeviceError when the VBIOS has no
// M0203 lookup, the table is truncated or invalid, no entry has the strap, or the entry names a type Fermi does not have.
[[nodiscard]] NvFermiStatus nvf_ram_info(const nv_vbios::NvVbiosRom& rom, const nv_vbios::NvVbiosMemoryToken* token, uint32_t straps,
                                         NvFermiRamInfo* out);

// ---- E3: MMU control (9.2, 9.6) ----

// The big page size (0x100c80 bit 0: 0 = 128 KiB, 1 = 64 KiB) and the system-memory flush page (0x100c10 = address >> 8; a 4 KiB page
// of system memory, kept for as long as the GPU runs). BadArgument for a flush page that is not 4 KiB aligned or not below 2^40.
[[nodiscard]] NvFermiStatus nvf_mmu_init(const NvFermiChip& chip, driver::IRegisterSpace& bar0, bool big_page_64k, uint64_t flush_page);
// The size of each of the two MMU debug buffers (mmu_rd, mmu_wr): one big page, at least 4 KiB.
constexpr uint64_t nvf_mmu_debug_bytes(bool big_page_64k) { return big_page_64k ? 0x10000 : 0x20000; }

// ---- E6: TLB invalidate and BAR flush (9.2, 9.5) ----

enum class NvFermiTlbScope : uint8_t {
  Space,          // type 1: every page of the page directory given
  BarSpace,       // type 5: every page of a BAR address space, hub only
  AllSpaces,      // type 3: every page of every page directory (bit 1 alone would name one VA)
};
// 9.2: wait for room (0x100c80 bits 23:16), 0x100cb8 = (pd >> 12) << 4 | aperture (not for AllSpaces), 0x100cbc = 0x80000000 | type,
// wait for 0x100c80 bit 15. Timeout or BadArgument (a page directory not 4 KiB aligned or in peer memory).
[[nodiscard]] NvFermiStatus nvf_tlb_invalidate(const NvFermiChip& chip, driver::IRegisterSpace& bar0, driver::ITimeSource& time,
                                               nv_memfifo::NvMemFifoAperture aperture, uint64_t page_directory, NvFermiTlbScope scope);
// After CPU writes through a BAR: 0x070000 = 1 and wait for bit 1 to clear, twice in a row as nouveau's BAR wait does on Fermi.
[[nodiscard]] NvFermiStatus nvf_bar_write_flush(driver::IRegisterSpace& bar0, driver::ITimeSource& time);

// ---- E11: GDDR5 training (9.8) ----

inline constexpr uint32_t kNvfTrainPatterns = 0x30;
// Loads the 48 training patterns: the two 12-entry tables of 9.8 four times over, five steps per index.
void nvf_gddr5_load_patterns(driver::IRegisterSpace& bar0);
// The FBPAs that have memory: FBPA count (GF108 0x02243c; one per partition elsewhere) minus the 0x022554 disable bits.
[[nodiscard]] NvFermiStatus nvf_fb_enabled_fbpas(const NvFermiChip& chip, driver::IRegisterSpace& bar0, uint32_t* count, uint32_t* enabled);
// The training command: 0x10f910 = 0x10f914 = command; with bit 31 set, wait (500 us) on every enabled FBPA for status bits 3:0 to read
// 0. Timeout when one does not; BadArgument for an empty FBPA mask with a waiting command.
[[nodiscard]] NvFermiStatus nvf_gddr5_train(driver::IRegisterSpace& bar0, driver::ITimeSource& time, uint32_t command, uint32_t fbpa_enabled);

// ---- E9: DMA objects (9.9) ----

enum class NvFermiDmaTarget : uint8_t { Vm, Vram, SystemCoherent, SystemNonCoherent };
enum class NvFermiDmaAccess : uint8_t { Vm, ReadOnly, ReadWrite };
enum class NvFermiDmaPriv : uint8_t { Vm, User, Supervisor };

struct NvFermiDmaObject {
  uint16_t cls = 0x003d;                       // the object's class (0x0002 from memory, 0x0003 to memory, 0x003d in memory)
  NvFermiDmaTarget target = NvFermiDmaTarget::Vm;
  NvFermiDmaAccess access = NvFermiDmaAccess::Vm;
  NvFermiDmaPriv priv = NvFermiDmaPriv::Vm;
  uint8_t kind = 0xff;                         // 0x00 pitch, 0xff the VM's kind
  uint64_t start = 0;
  uint64_t limit = 0;                          // the last byte (start + size - 1)
  bool explicit_arguments = false;             // gf100 word 5: unkn = 2 for a non-VM target without explicit arguments, else 0
  bool small_pages = true;                     // gf119 bit 6: 1 small pages, 0 big pages
};
inline constexpr uint32_t kNvfDmaObjectBytes = 24;
// GF100-GF116 write the gf100 form, GF117/GF119 the gf119 form (24 bytes each, little-endian words). gf100: start and limit 40-bit.
// gf119: VRAM or VM targets only (the form has no system-memory target) and 256-byte aligned start. False (nothing written) for a field
// the form cannot hold or a view shorter than 24 bytes.
[[nodiscard]] bool nvf_dma_object(const NvFermiChip& chip, const NvFermiDmaObject& object, ByteView out);

}  // namespace hardware::nv_fermi
