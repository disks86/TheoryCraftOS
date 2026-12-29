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

// The 3D screen setup of a Fermi channel (docs/Hardware/Nvidia/NVC0Fermi.md section 11.5): the object bindings, the 2D and 3D
// initial state of steps 1-9 as one method stream over the subchannels, the code segment that holds every shader program
// (NvFermiCodeHeap: 0x40-byte program starts, the last 0x800 bytes left unused), and the local-memory (TLS) sizing of step 5.
//
// The document names the 3D state by Mesa's names; the stream writes them through the generated NvFermiClasses.hpp methods
// they correspond to (NVC0Fermi.Methods3D.md). Where the document lists a method by address only (step 4) the address is written.
// The status file records how each Mesa name was resolved to a method.
//
// Pure functions over caller-owned views, and a heap object the caller serialises (one per channel's screen); no allocation, no
// floating point (the depth range 0..1 is written as IEEE single bit patterns).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiChip.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiMme.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiStatus.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::nv_fermi {

// Subchannels of 11.5 step 1 (and 10.4).
inline constexpr uint8_t kNvfSubc3d = 0;
inline constexpr uint8_t kNvfSubcCompute = 1;
inline constexpr uint8_t kNvfSubcM2mf = 2;
inline constexpr uint8_t kNvfSubc2d = 3;
inline constexpr uint8_t kNvfSubcSoftware = 7;

// The software class of 10.9 (NVIF_CLASS_SW_GF100); the document names it but gives no number: 0x906e is nouveau's value
// (status file, resolved facts).
inline constexpr uint16_t kNvfClassSoftware = 0x906e;

// One method of a stream that spans subchannels.
struct NvFermiPushMethod {
  uint32_t method = 0;
  uint32_t value = 0;
  uint8_t subchannel = 0;
};

// Code segment (11.5): program starts are 0x40-byte aligned, the last 0x800 bytes are never handed out (NVIDIA's advice against
// instruction-prefetch faults). Mesa's segment is 512 KiB on a 128 KiB boundary.
inline constexpr uint32_t kNvfProgramAlign = 0x40;
inline constexpr uint32_t kNvfCodePrefetchPad = 0x800;
inline constexpr uint64_t kNvfCodeSegmentDefault = 512 * 1024;
inline constexpr uint64_t kNvfCodeSegmentAlign = 128 * 1024;
inline constexpr uint32_t kNvfCodeHeapPrograms = 256;     // programs a heap places at once

// Local memory (11.5 step 5).
inline constexpr uint32_t kNvfTlsWarpsPerSm = 48;          // Fermi (64 on Kepler)
inline constexpr uint64_t kNvfTlsSmAlign = 0x8000;
inline constexpr uint64_t kNvfTlsAlign = 128 * 1024;
inline constexpr uint64_t kNvfTlsPerWarpLimit = 1u << 20;  // Mesa refuses a per-warp size of 1 MiB or more (status file)
inline constexpr uint32_t kNvfTlsDefaultLpos = 128 * 16;  // the screen's initial size: (128*16)*32 + 0x200 per warp
inline constexpr uint32_t kNvfTlsDefaultLneg = 0;
inline constexpr uint32_t kNvfTlsDefaultCstack = 0x200;
inline constexpr uint32_t kNvfLocalWindowBase = 0xff000000u; // LOCAL_BASE: the local-memory window in the shader's address space

// Step 5: the driver constant buffer the vertex runout reads (four zero words of a 256-byte buffer).
inline constexpr uint32_t kNvfRunoutBufferBytes = 256;
inline constexpr uint64_t kNvfConstantBufferAlign = 256;
// Step 6: the poly cache.
inline constexpr uint64_t kNvfPolyCacheBytes = 1024 * 1024;
inline constexpr uint64_t kNvfPolyCacheAlign = 128 * 1024;
// Step 8: viewports and scissors set up (the 16 elements of the viewport and scissor arrays).
inline constexpr uint32_t kNvfViewports = 16;
inline constexpr uint32_t kNvfScissorMax = 16384;
// Step 7: the texture pool is 128 KiB: TIC entries at the start, the samplers 64 KiB on.
inline constexpr uint64_t kNvfTexturePoolBytes = 128 * 1024;
inline constexpr uint64_t kNvfTexturePoolAlign = 128 * 1024;

// The per-warp bytes, then the whole local-memory size for `sm_count` SMs (step 5). BadArgument for a per-warp size of 1 MiB or
// more, an SM count of 0 or above the die's 16 TPCs, or a result beyond the 38-bit SIZE field.
[[nodiscard]] NvFermiStatus nvf_local_memory_size(uint32_t lpos, uint32_t lneg, uint32_t cstack, uint32_t sm_count, uint64_t* size);

// A macro the screen uploads (step 9), in order from instruction word 0.
struct NvFermiScreenMacro {
  uint32_t index = 0;
  ArrayView<const uint32_t> code;
};

struct NvFermiScreenConfig {
  uint16_t class_3d = 0;            // FERMI_A/B/C
  uint16_t class_compute = 0;       // FERMI_COMPUTE_A/B
  uint16_t class_m2mf = 0x9039;
  uint16_t class_2d = 0x902d;
  uint16_t class_software = kNvfClassSoftware;
  bool compression = false;         // the kernel enables compression (Z and the eight colour targets)
  uint64_t notify_address = 0;      // the 2D notifier (16-byte aligned)
  uint64_t code_address = 0;        // the code segment (kNvfCodeSegmentAlign)
  uint64_t runout_address = 0;      // the 256-byte runout constant buffer (kNvfConstantBufferAlign)
  uint64_t local_address = 0;       // local memory (kNvfTlsAlign) of `local_size` bytes (a kNvfTlsAlign multiple)
  uint64_t local_size = 0;
  uint64_t poly_cache_address = 0;  // 1 MiB (kNvfPolyCacheAlign)
  uint64_t texture_pool_address = 0;// 128 KiB (kNvfTexturePoolAlign)
  ArrayView<const NvFermiScreenMacro> macros;
};

// The highest 3D and compute classes of the chip's GR implementation (Mesa takes the newest it is offered). Unsupported for a
// chip without them.
[[nodiscard]] NvFermiStatus nvf_screen_classes(const NvFermiChip& chip, NvFermiScreenConfig* config);

// The setup stream of steps 1-9. BadArgument for a class that is not a Fermi 3D/compute/M2MF/2D class, an address outside the 40-bit
// space, misaligned or with its block running past it, two blocks that overlap, a zero or misaligned local size, or macros that
// repeat an index, are empty, use an index of 128 or more or do not fit the 0x800-word instruction RAM together; NoSpace when `out`
// is shorter than nvf_screen_setup_count(config).
[[nodiscard]] NvFermiStatus nvf_screen_setup_methods(const NvFermiScreenConfig& config, ArrayView<NvFermiPushMethod> out,
                                                     uint32_t* count);
// The number of methods the stream of `config` has (0 when nvf_screen_setup_methods would refuse it with BadArgument).
[[nodiscard]] uint32_t nvf_screen_setup_count(const NvFermiScreenConfig& config);

// Places programs in a code segment. Not thread safe: the screen that owns it serialises its users.
class NvFermiCodeHeap {
 public:
  // BadArgument for a segment that is not a kNvfProgramAlign multiple, leaves no room after the prefetch pad, or is 4 GiB or more
  // (program offsets are 32-bit).
  [[nodiscard]] NvFermiStatus init(uint64_t segment_bytes);
  // A 0x40-aligned offset for `bytes` (rounded up to 0x40), first fit. BadArgument for 0 bytes or an uninitialised heap; NoSpace
  // when no gap is large enough or kNvfCodeHeapPrograms programs are placed.
  [[nodiscard]] NvFermiStatus allocate(uint32_t bytes, uint32_t* offset);
  // BadArgument for an offset that is not the start of a placed program.
  [[nodiscard]] NvFermiStatus release(uint32_t offset);
  uint32_t usable_bytes() const { return usable_; }
  uint32_t programs() const { return count_; }
  uint32_t free_bytes() const;

 private:
  struct Block {
    uint32_t offset;
    uint32_t bytes;
  };
  Block blocks_[kNvfCodeHeapPrograms] = {};  // sorted by offset
  uint32_t count_ = 0;
  uint32_t usable_ = 0;
};

}  // namespace hardware::nv_fermi
