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

// The PGRAPH context of a Fermi channel (docs/Hardware/Nvidia/NVC0Fermi.md 11.2, 11.3 and 7.6 step 17):
//
// - the three global buffers every channel shares (page pool, bundle circular buffer, attribute circular buffer) and their sizes;
// - the MMIO ("patch") list of 11.2 with the attribute partitioning in its three chip forms;
// - the channel context image: a copy of the golden image with the patch-list header of the firmware kind;
// - the golden-context generation of 11.3 (front-end power, FECS reset, SCC RAM, the dummy-area buffer, the channel made current, the
//   main sequence with the golden lists, floor-sweeping, the bundle and class-method uploads, the save, the copy);
// - step 17 of 7.6: the context-switch firmware loaded after steps 1-16.
//
// Single-threaded: the device runs these with PGRAPH reserved (bring-up, the first PGRAPH channel, recovery).
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiChip.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiFecs.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiGrInit.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiGrTopology.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiStatus.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::nv_fermi {

// ---- Global buffers (11.2 item 2) ----

inline constexpr uint32_t kNvfPagePoolBytes = 0x8000;
inline constexpr uint32_t kNvfBundleBytes = 0x1800;
inline constexpr uint32_t kNvfGlobalAlignment = 0x100;      // page pool, bundle buffer, patch list
inline constexpr uint32_t kNvfAttribAlignment = 0x1000;
inline constexpr uint32_t kNvfPatchListBytes = 0x1000;
inline constexpr uint32_t kNvfGoldenDummyBytes = 0x80000;   // 11.3 step 5: the dummy area before the image
inline constexpr uint32_t kNvfAttribNr = 0x218;
inline constexpr uint32_t kNvfAttribNrMax = 0x324;

// The three forms of the attribute partitioning (11.2).
enum class NvFermiAttribForm : uint8_t {
  Basic,   // GF100, GF104, GF106, GF110, GF114, GF116: no alpha buffer (alpha_nr_max = 0)
  Alpha,   // GF108, GF119: alpha_nr 0x218, alpha_nr_max 0x324, per TPC
  Ppc,     // GF117: alpha_nr 0x324, alpha_nr_max 0x7ff, per PPC
};
struct NvFermiAttribParams {
  NvFermiAttribForm form = NvFermiAttribForm::Basic;
  uint32_t alpha_nr = 0;
  uint32_t alpha_nr_max = 0;
};
NvFermiAttribParams nvf_gr_attrib_params(const NvFermiChip& chip);
// 0x20 * (attrib_nr_max + alpha_nr_max) * tpc_total.
uint32_t nvf_gr_attrib_buffer_bytes(const NvFermiChip& chip, const NvFermiGrTopology& topology);

// Addresses of the global buffers in one channel's address space (all mapped with 4 KiB pages; the page pool and bundle buffer
// privileged, the attribute buffer not).
struct NvFermiGrGlobals {
  uint64_t page_pool_va = 0;   // 0x100 aligned
  uint64_t bundle_va = 0;      // 0x100 aligned
  uint64_t attrib_va = 0;      // 0x1000 aligned
};

// ---- Patch list (11.2 item 3) ----

struct NvFermiPatchPair {
  uint32_t address = 0;
  uint32_t value = 0;
};
// Room for the largest list a Fermi chip needs (10 buffer writes, 2 globals, 2 per TPC): the 0x1000-byte buffer holds 512 pairs.
inline constexpr uint32_t kNvfMaxPatchPairs = 64;
struct NvFermiPatchList {
  NvFermiPatchPair pairs[kNvfMaxPatchPairs] = {};
  uint32_t count = 0;
  ArrayView<const NvFermiPatchPair> view() const { return ArrayView<const NvFermiPatchPair>(pairs, count); }
};
// The pairs of 11.2 item 3 in the document's order: the page pool, the bundle buffer, the attribute buffer, then the attribute
// partitioning of the chip's form (TPCs in GPC-major order; GF117: PPC 0 of every GPC that has TPCs on it). BadArgument for a buffer
// address that is unaligned or at or above 2^40 (the widest the fields hold: VA >> 8 in 32 bits, VA >> 12 below bit 28 of 0x419848),
// or a topology without TPCs.
[[nodiscard]] NvFermiStatus nvf_gr_patch_list(const NvFermiChip& chip, const NvFermiGrTopology& topology, const NvFermiGrGlobals& globals,
                                              NvFermiPatchList* out);
// 11.3 step 7.4: the pairs written straight to the registers.
void nvf_gr_write_patch_direct(driver::IRegisterSpace& bar0, const NvFermiPatchList& list);

// ---- The context image of a channel (11.2 items 1 and 3) ----

// Fills a channel's context image and patch list: `image` (context_size bytes) gets a copy of `golden`, then the header of the firmware
// kind (built-in: word 0x00 = pairs, 0x04 = list VA >> 8; NVIDIA: 0x10 = pairs, 0x14 / 0x18 = list VA low / high, 0x1c = 1, 0x20 = 0x28 =
// 0x2c = 0xf4 = 0xf8 = 0); `patch_buffer` (0x1000 bytes) gets the (register, value) word pairs and zeros after them. BadArgument when the
// image is not exactly the golden image's size or smaller than the header, the patch buffer is not 0x1000 bytes, or the list VA is not
// 0x100 aligned or above 40 bits.
[[nodiscard]] NvFermiStatus nvf_gr_fill_channel_context(NvFermiCtxFirmware firmware, ConstByteView golden, const NvFermiPatchList& list,
                                                        uint64_t patch_va, ByteView image, ByteView patch_buffer);

// ---- Golden context (11.3) ----

// The channel the golden context is generated on: RAMFC 0x210/0x214 of its instance block.
class INvFermiGrContextBinding {
 public:
  // RAMFC 0x210 = va | 4, 0x214 = va >> 32, then the BAR flush (NvFermiFifo::bind_engine_context for PGRAPH).
  [[nodiscard]] virtual NvFermiStatus bind_graph_context(uint64_t va) = 0;
  // RAMFC 0x210 = 0x214 = 0.
  [[nodiscard]] virtual NvFermiStatus unbind_graph_context() = 0;

 protected:
  constexpr INvFermiGrContextBinding() = default;
  ~INvFermiGrContextBinding() = default;
};

struct NvFermiGoldenParams {
  NvFermiCtxFirmware firmware = NvFermiCtxFirmware::BuiltIn;
  uint32_t context_bytes = 0;    // from nvf_ctx_load
  uint64_t instance = 0;         // the channel's instance block (4 KiB aligned, below 2^40)
  uint64_t buffer_va = 0;        // the 0x80000 + context_bytes buffer in that channel's address space (4 KiB aligned)
  ByteView buffer;               // the CPU's view of the same buffer
  NvFermiGrGlobals globals;      // the global buffers, mapped in that channel's address space
};
struct NvFermiGoldenReport {
  enum class Step : uint8_t { None, Power, PowerAuto, Bind, Current, Lists, Idle, Patch, FloorSweep, Icmd, Mthd, Final, Save, Done };
  Step step = Step::None;        // where the generation stopped (Done on success)
};
const char* nvf_golden_step_name(NvFermiGoldenReport::Step step);

// Runs 11.3 steps 1-9 and copies the golden image into `golden` (context_bytes bytes). On any failure after the context was bound the
// gate (0x000260) is opened again, 0x404154 restored and the binding cleared, so PGRAPH is left as after step 16. BadArgument for a
// missing list, an unaligned address, a buffer smaller than 0x80000 + context_bytes, a `golden` of another size or a firmware kind that
// is not the FECS object's; Timeout for a wait that runs out; DeviceError from the FECS commands or the binding.
[[nodiscard]] NvFermiStatus nvf_gr_golden_generate(const NvFermiChip& chip, const NvFermiGrTopology& topology, const NvFermiGoldenParams& params,
                                                   INvFermiGrContextBinding& binding, NvFermiFecs& fecs, driver::IRegisterSpace& bar0,
                                                   driver::ITimeSource& time, ByteView golden, NvFermiGoldenReport* report = nullptr);

// ---- 7.6 step 17 ----

// Steps 1-16 (nvf_gr_init_hw) and 17 (nvf_ctx_load). The golden context needs a channel and is generated by the caller with
// nvf_gr_golden_generate the first time; later runs keep the image and check the size (DeviceError when it changed: `golden_bytes`
// nonzero).
[[nodiscard]] NvFermiStatus nvf_gr_bring_up(const NvFermiChip& chip, const NvFermiGrTopology& topology, const NvFermiZbc& zbc,
                                            const NvFermiGrInitParams& params, const NvFermiCtxImages& images, uint32_t golden_bytes,
                                            driver::IRegisterSpace& bar0, driver::ITimeSource& time, NvFermiCtxInfo* info);

}  // namespace hardware::nv_fermi
