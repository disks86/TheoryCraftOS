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

// The graphics engine (PGRAPH) of the Tegra K1/X1/X2 GPU: GR init, the ZBC tables, the start of the context-switch falcons and the golden
// context (docs/Hardware/Nvidia/Tegra.md 11.4 and 8.5, with the family rules it points to: NVE0Kepler.md 7.5, 7.7, 11.2, 11.3, 11.5, 11.6, 11.8 for
// GK20A; MaxwellPascal.md 7.8, 7.9, 7.10, 11.1, 11.2, 11.4, 11.5 for GM20B and GP10B).
//
//   init        GK20A, GM20B: the "gk20a scheme" of 11.4 (SCC RAM, sw_nonctx, scrubbing, idle, GM20B's GPC MMU, zcull, active FBPs, the exception
//               enables, the SM exception masks). GP10B: the GP100-style init of MaxwellPascal.md 7.9 (one GPC, two TPCs). Then the default ZBC tables.
//   start       NVIDIA's FECS/GPCCS firmware through nv_falcon::NvFalconGr: GK20A loads all four images by PIO; GM20B with secure boot only GPCCS
//               (the ACR has bootstrapped FECS, NvTegraAcrBoot); GP10B none (the ACR has bootstrapped both). The image sizes are then queried.
//   golden      the golden context image built on a temporary channel (instance block and context buffer in NvTegraGpuMemory), saved by FECS and
//               copied out; every new channel's context is a copy of it with its patch list (write_patch_list, write_channel_context).
//
// Thread safety: one mutex serialises every call. Calls sleep (polls of up to 2 s): call them from a thread, never from an interrupt handler.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Falcon/NvFalconGr.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraGpuMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraGpuUnits.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraGrMath.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraGrNetlist.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/ByteBuffer.hpp"

namespace hardware::nv_tegra {

inline constexpr uint64_t kGrIdleTimeoutUs = 2'000'000;        // MaxwellPascal.md 11.4, NVE0Kepler.md 7.7
inline constexpr uint64_t kGrScrubTimeoutUs = 2'000'000;       // Tegra.md 11.4 step 3
inline constexpr uint64_t kGrBundleTimeoutUs = 2'000'000;      // MaxwellPascal.md 11.1 step 2
inline constexpr uint64_t kGrPollUs = 10;
inline constexpr uint32_t kGrContextReserved = 0x80000;         // NVE0Kepler.md 11.5: the image starts 0x80000 into the context buffer
inline constexpr uint32_t kGrContextMax = 16u << 20;            // a context size above this is not a real report
inline constexpr uint32_t kGrPatchListBytes = 0x1000;           // MaxwellPascal.md 11.2: a 4 KiB buffer of {address, value} pairs
inline constexpr uint32_t kGrZbcEntries = 16;                   // entry 0 is "disabled"

// ZBC formats (Tegra.IntegratedGpuRegisters.md GR_DS_ZBC_COLOR_FMT / Z_FMT; NVE0Kepler.md 11.8).
namespace zbc_format {
inline constexpr uint32_t kInvalid = 0, kZero = 1, kUnormOne = 2, kFloat32 = 4, kA8B8G8R8 = 0x28;
inline constexpr uint32_t kDepthFp32 = 1;
}  // namespace zbc_format

// The falcon unit's status as an errno value (Timeout -ETIMEDOUT, a device or firmware failure -EIO, ...).
int nv_tegra_falcon_errno(nv_falcon::NvFalconStatus status);

// The GPU virtual addresses of the three global context buffers in a channel's address space (MaxwellPascal.md 11.2).
struct NvTegraGrBuffers {
  uint64_t page_pool = 0;   // 256-byte aligned
  uint64_t bundle = 0;      // 256-byte aligned
  uint64_t attrib = 0;      // 4 KiB aligned
};

// Where the golden context is built: a temporary channel whose address space maps the context buffer and the global buffers.
struct NvTegraGrGoldenTarget {
  NvTegraGpuMemory* memory = nullptr;
  NvTegraGpuObject* instance = nullptr;   // the channel's instance block (bound to its address space)
  NvTegraGpuObject* context = nullptr;    // kGrContextReserved + context_size() bytes at least
  uint64_t context_va = 0;                // where `context` is mapped (4 KiB aligned)
  NvTegraGrBuffers buffers;
};

class NvTegraGr {
 public:
  struct Config {
    driver::IRegisterSpace* bar0 = nullptr;
    driver::ITimeSource* time = nullptr;
    NvTegraGpuChip chip = NvTegraGpuChip::Gk20a;
    NvTegraGpuUnits* units = nullptr;          // the L2 side of the ZBC tables
    nv_falcon::NvFalcon* fecs = nullptr;       // nv_falcon_config(chip, Fecs)
    nv_falcon::NvFalcon* gpccs = nullptr;      // nv_falcon_config(chip, Gpccs)
    bool secure_boot = true;                   // GM20B: false runs without the ACR (0x100ce4 opened, every image by PIO); GP10B requires it
  };

  // False for a chip other than GK20A, GM20B, GP10B, a missing part, falcons not configured for FECS and GPCCS, or GP10B without secure boot.
  [[nodiscard]] bool initialize(const Config& config);

  // Reads the unit counts and builds the topology (MaxwellPascal.md 7.8 steps 1 to 4). -EIO: counts out of range; -EPERM before initialize.
  [[nodiscard]] int discover();
  // GR init (see the header comment), then the default ZBC tables. -ETIMEDOUT: scrubbing, idle or the ZBC L2 side did not finish; -EIO: GM20B
  // without secure boot could not open the WPR (0x100ce4 does not read back); -EINVAL: the netlist is not loaded; -EPERM before discover.
  [[nodiscard]] int init(const NvTegraGrNetlist& netlist);
  // The FECS/GPCCS start (see the header comment) and the size queries. -EIO: a size of 0 or above kGrContextMax; the falcon unit's errors.
  [[nodiscard]] int start(const NvTegraGrNetlist& netlist);

  // The ZBC entries 1..15, GR side and L2 side. -EINVAL for index 0 or above 15, a colour of other than four words.
  [[nodiscard]] int zbc_color(uint32_t index, uint32_t format, ArrayView<const uint32_t> ds, ArrayView<const uint32_t> l2);
  [[nodiscard]] int zbc_depth(uint32_t index, uint32_t format, uint32_t value);
  [[nodiscard]] int load_zbc_defaults();

  // Waits for GR idle (MaxwellPascal.md 11.4). -ETIMEDOUT.
  [[nodiscard]] int wait_idle();

  // The golden context (MaxwellPascal.md 7.10, NVE0Kepler.md 11.5, Tegra.md 11.4) into `golden` (context_size() bytes). -EINVAL: a target that
  // does not fit (sizes, alignment, objects of another memory); -EPERM before start; -ENOMEM; the falcon unit's errors; -ETIMEDOUT. The instance
  // block's context pointer is cleared again on every path.
  [[nodiscard]] int generate_golden(const NvTegraGrNetlist& netlist, const NvTegraGrGoldenTarget& target, ByteBuffer& golden);

  // A channel's patch list (the page pool, bundle and attribute registers with its own VAs, and the attribute distribution) as {address, value}
  // pairs into `list` (kGrPatchListBytes). -EINVAL: misaligned buffers, a list too small; -EPERM before discover.
  [[nodiscard]] int write_patch_list(const NvTegraGrBuffers& buffers, ByteView list, uint32_t* pairs);
  // A channel's context image: `golden` copied, then the header words of NVIDIA's firmware (MaxwellPascal.md 11.2). -EINVAL: sizes.
  [[nodiscard]] static int write_channel_context(ByteView image, ConstByteView golden, uint64_t patch_va, uint32_t pairs);
  // The instance block's GR context pointer (+0x210/+0x214, "WFI, virtual"). -EINVAL: a block below 0x218 bytes or a VA that is not 4 KiB
  // aligned or above 40 bits.
  [[nodiscard]] static int write_context_pointer(ByteView instance, uint64_t va);
  static void clear_context_pointer(ByteView instance);
  // The FECS instance word of a block in non-coherent system memory (Tegra.IntegratedGpuRegisters.md GR_FECS_CURRENT_CTX: valid, target 3).
  static uint32_t instance_word(uint64_t instance_address) { return 0x80000000u | (3u << 28) | static_cast<uint32_t>((instance_address >> 12) & 0x0fffffffu); }

  const NvTegraGrTopology& topology() const { return topology_; }
  const NvTegraGrChip& chip() const { return chip_; }
  bool discovered() const { return discovered_; }
  bool started() const { return started_; }
  const nv_falcon::NvFalconGrSizes& sizes() const { return sizes_; }
  uint32_t context_size() const { return sizes_.context; }
  uint32_t page_pool_bytes() const { return chip_.page_pool_bytes; }
  uint32_t bundle_bytes() const { return chip_.bundle_bytes; }
  uint32_t attrib_bytes() const { return discovered_ ? nv_tegra_gr_attrib_bytes(chip_, topology_) : 0; }

 private:
  class Sink;
  uint32_t read(uint32_t offset) { return config_.bar0->read32(offset); }
  void write(uint32_t offset, uint32_t value) { config_.bar0->write32(offset, value); }
  void set_bits(uint32_t offset, uint32_t bits) { config_.bar0->set_bits32(offset, bits); }
  bool pascal() const { return config_.chip == NvTegraGpuChip::Gp10b; }
  bool kepler() const { return config_.chip == NvTegraGpuChip::Gk20a; }

  int wait_idle_locked();
  int init_gk20a_scheme(const NvTegraGrNetlist& netlist);
  int init_gp10b(const NvTegraGrNetlist& netlist);
  void apply_registers(const NvTegraGrList& list);
  void apply_context(const NvTegraGrList& list);
  int send_bundles(const NvTegraGrList& list);
  void send_methods(const NvTegraGrList& list);
  void zcull_setup();
  void active_fbps(uint32_t count);
  int zbc_color_locked(uint32_t index, uint32_t format, ArrayView<const uint32_t> ds, ArrayView<const uint32_t> l2);
  int zbc_depth_locked(uint32_t index, uint32_t format, uint32_t value);
  int load_zbc_defaults_locked();
  void emit_page_pool(Sink& sink, uint64_t va);
  void emit_bundle(Sink& sink, uint64_t va);
  void emit_attrib(Sink& sink, uint64_t va);
  void emit_attrib_setup(Sink& sink);
  void unit_enables();
  void floorsweep();
  int golden_main(const NvTegraGrNetlist& netlist, const NvTegraGrBuffers& buffers);
  static bool buffers_aligned(const NvTegraGrBuffers& buffers);

  Config config_;
  NvTegraGrChip chip_;
  nv_falcon::NvFalconChip falcon_chip_;
  bool initialized_ = false, discovered_ = false, inited_ = false, started_ = false;
  NvTegraGrTopology topology_;
  nv_falcon::NvFalconGrSizes sizes_;
  kernel::Mutex mutex_;
};

}  // namespace hardware::nv_tegra
