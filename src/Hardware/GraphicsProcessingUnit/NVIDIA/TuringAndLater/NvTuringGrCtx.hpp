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

// The golden context of the graphics engine without GSP-RM (docs/Hardware/Nvidia/TuringAndLater.md 7.2 step 8, on TU10x, TU11x and GA102
// to GA107). 7.2 refers the steps to the Fermi-style graphics engine of MaxwellPascal.md (7.10 "Golden context", 11.1 the bundle and
// method-default ports, 11.2 the global context buffers and the context image header, 11.3 the FECS methods), written against that
// document (contract 2.1); FECS itself is driven through the Falcon unit's NvFalconGr (Falcon.md 8.11). What is here:
//
//   - the per-family constants of the global buffers and their sizes (page pool, bundle circular buffer, attribute circular buffer and the
//     fourth buffer Turing and GA10x add), the alignments of 11.2;
//   - the writes that point GR at those buffers and lay out the attribute and alpha areas per PPC (11.2 "Patch writes" 1 to 4 in their
//     Volta-and-later form), sent either straight to BAR0 (while the golden context is built) or into a channel's MMIO patch list;
//   - the bundle port and the method-default port of 11.1, and the 64-bit bundle list Turing builds in;
//   - the "main" generation of 7.10 step 4 with the Turing and GA10x differences, and the whole of 7.10 "Golden context" steps 1 to 6:
//     the power mode, the FECS reset, the context pointer in the instance block, FECS's bind, main, the golden save and the read-back;
//   - the context image of a new channel: a copy of the golden image with the patch-list and save-counter words of 11.2 patched.
//
// The Turing and GA10x values that MaxwellPascal.md does not give (its tables stop at GP108) were resolved from nouveau's ctxgv100.c,
// ctxtu102.c and ctxga102.c, read-only, as facts; the status file lists each one (Open gaps, "Golden context decisions").
//
// Nothing here allocates: the caller gives the buffers' GPU addresses, an instance block and context buffer it reaches through
// INvTuringGrCtxMemory, and FECS through INvTuringGrCtxFecs (NvTuringGrCtxFalcon over NvFalconGr). The calls are serialized by the owner
// (GR is one engine); none runs in interrupt context.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Falcon/NvFalconGr.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringChip.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringFirmware.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringGr.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::nv_turing {

// MaxwellPascal 7.10 step 2: the context buffer is CB_RESERVED bytes followed by the image; the instance block points past the reserved
// area. The value is not in the documents (nouveau's ctxgf100.c, resolved fact).
inline constexpr uint32_t kNvTuringGrCtxReserved = 0x80000;
// MaxwellPascal 11.2: the MMIO patch list is 4 KiB of {address, value} pairs.
inline constexpr uint32_t kNvTuringGrPatchListBytes = 0x1000;
inline constexpr uint32_t kNvTuringGrPatchListPairs = kNvTuringGrPatchListBytes / 8;
// MaxwellPascal 11.2, context image header: offset 0xfc holds the magic of a main image.
inline constexpr uint32_t kNvTuringGrImageMagicOffset = 0xfc;
inline constexpr uint32_t kNvTuringGrImageMagic = 0x600dc0de;
inline constexpr uint32_t kNvTuringGrImageHeaderBytes = 0x100;
// MaxwellPascal 11.2 alignments: page pool and bundle buffer 0x100, attribute buffer 0x1000; the fourth buffer 0x100 (nouveau).
inline constexpr uint32_t kNvTuringGrPagepoolAlign = 0x100, kNvTuringGrBundleAlign = 0x100, kNvTuringGrAttribAlign = 0x1000,
                          kNvTuringGrUnknownAlign = 0x100;
// The GPU addresses of the buffers are written >> 8 (or >> 12) into 32-bit fields; this unit keeps them below 2^40 (the 40-bit VA limit of
// its channels, 10.2).
inline constexpr uint64_t kNvTuringGrBufferVaLimit = uint64_t{1} << 40;

// The per-family constants (MaxwellPascal 11.2 "Per-chip constants" for TU10x/TU11x and GA102 to GA107) and the differences of the main
// generation between the two families.
struct NvTuringGrCtxParams {
  uint32_t bundle_size = 0;
  uint32_t bundle_min_gpm_fifo_depth = 0;
  uint32_t bundle_token_limit = 0;
  uint32_t pagepool_size = 0;
  uint32_t attrib_nr_max = 0, attrib_nr = 0;
  uint32_t alpha_nr_max = 0, alpha_nr = 0;
  uint32_t gfxp_nr = 0;
  uint32_t unknown_size = 0;        // the fourth buffer (0x408070 / 0x419034)
  bool sm_id_tpc088 = false;        // Turing: the SM ID also goes to TPC + 0x088
  bool all_unit_enables = false;    // Turing: the five unit enables of 7.10 step 4.4 that remain; GA10x: the first two
  bool r419c0c = false;             // Turing: 0x419c0c bit 31, 0x40584c bit 3 cleared, 0x400080 rewritten
  bool r419ea8 = false;             // GA10x: 0x419ea8 = 0x504728 | 0x08000000
  bool builtin_bundle64 = false;    // Turing: the three-entry 64-bit bundle list (GA10x: NET_img.bin region 34)
};
// Unsupported on chips without the non-GSP graphics path (1.4) and on GA100 (no graphics).
[[nodiscard]] NvTuringGrStatus nv_turing_grctx_params(const NvTuringChip& chip, NvTuringGrCtxParams* out);

struct NvTuringGrCtxSizes {
  uint32_t pagepool = 0, bundle = 0, attrib = 0, unknown = 0;
};
// The sizes of 11.2 for `topo`; the attribute buffer by the GP102-and-later formula
// (s = alpha_nr_max * tpc_total + gpc_nr * gfxp_nr * ppc_per_gpc * ppc_tpc_max; (s * 0x20 + 127) & ~127), with ppc_per_gpc the chip's PPC
// maximum. BadTopology for an empty topology or one whose counts overflow 32 bits.
[[nodiscard]] NvTuringGrStatus nv_turing_grctx_sizes(const NvTuringGrCtxParams& params, const NvTuringGrTopology& topo, NvTuringGrCtxSizes* out);

// GPU virtual addresses of the four buffers in the channel's (or the golden channel's) address space.
struct NvTuringGrCtxBuffers {
  uint64_t pagepool = 0, bundle = 0, attrib = 0, unknown = 0;
};

// Where the writes of 11.2 go: BAR0 while the golden context is built (they become part of it), a channel's patch list afterwards.
class INvTuringGrPatch {
 public:
  virtual void write(uint32_t reg, uint32_t value) = 0;

 protected:
  constexpr INvTuringGrPatch() = default;
  ~INvTuringGrPatch() = default;
};

class NvTuringGrDirectPatch final : public INvTuringGrPatch {
 public:
  explicit NvTuringGrDirectPatch(driver::IRegisterSpace& bar0) : bar0_(bar0) {}
  void write(uint32_t reg, uint32_t value) override { bar0_.write32(reg, value); }

 private:
  driver::IRegisterSpace& bar0_;
};

// The MMIO patch list: pairs appended to `words` (2 words each); once it is full further pairs are dropped and overflowed() says so.
class NvTuringGrPatchList final : public INvTuringGrPatch {
 public:
  explicit NvTuringGrPatchList(ArrayView<uint32_t> words) : words_(words) {}
  void write(uint32_t reg, uint32_t value) override;
  uint32_t pairs() const { return pairs_; }
  bool overflowed() const { return overflowed_; }

 private:
  ArrayView<uint32_t> words_;
  uint32_t pairs_ = 0;
  bool overflowed_ = false;
};

// 11.2 "Patch writes" in the order page pool, bundle buffer, attribute buffer, attribute setup, then the fourth buffer. BadArgument for an
// address that is not aligned as 11.2 asks or not below kNvTuringGrBufferVaLimit; BadTopology for a topology outside the chip's arrays.
[[nodiscard]] NvTuringGrStatus nv_turing_grctx_globals(const NvTuringChip& chip, const NvTuringGrCtxParams& params, const NvTuringGrTopology& topo,
                                                       const NvTuringGrCtxSizes& sizes, const NvTuringGrCtxBuffers& buffers, INvTuringGrPatch& out);

// One row of a bundle list (MaxwellPascal 11.1): `count` bundles from `address`, `pitch` apart, all with `value`.
struct NvTuringBundle {
  uint32_t address = 0, count = 1, pitch = 1;
  uint64_t value = 0;
};
// Turing's 64-bit bundle list (not a firmware file there).
[[nodiscard]] ArrayView<const NvTuringBundle> nv_turing_builtin_bundles64();

// The bundle port of 11.1 for a firmware list (32-bit lists: `wide` false; region 34's 64-bit list: true) or for rows. The data is written
// when it differs from the previous row's (always for the first); after every bundle 0x400700 bit 2 is awaited (2 s), and after a GO_IDLE
// bundle (address bits 15:0 = 0xe100) GR idle. Timeout or Dead from either wait.
[[nodiscard]] NvTuringGrStatus nv_turing_gr_send_bundles(driver::IRegisterSpace& bar0, driver::ITimeSource& time, const NvTuringRegisterList& list,
                                                         bool wide, uint32_t engine_status);
[[nodiscard]] NvTuringGrStatus nv_turing_gr_send_bundle_rows(driver::IRegisterSpace& bar0, driver::ITimeSource& time, ArrayView<const NvTuringBundle> rows,
                                                             bool wide, uint32_t engine_status);
// The method-default port of 11.1: 0x40448c = data when it changes, 0x404488 = 0x80000000 | (method index << 16) | class.
void nv_turing_gr_send_methods(driver::IRegisterSpace& bar0, const NvTuringRegisterList& list);

struct NvTuringGrCtxMain {
  const NvTuringGrFirmware* firmware = nullptr;   // loaded: sw_ctx, the bundle, VEID bundle, 64-bit bundle and method lists
  const NvTuringGrTopology* topology = nullptr;
  const NvTuringGrCtxParams* params = nullptr;
  NvTuringGrCtxSizes sizes;
  NvTuringGrCtxBuffers buffers;
  uint32_t engine_status = 0;                     // as NvTuringGrInit's
};
// MaxwellPascal 7.10 step 4 with the Volta-and-later order (the context of the golden channel must be bound): sw_ctx; 0x419bd8 bits 10:8 =
// 0 (7.3); GA10x 0x419ea8; idle; 0x404154 saved and 0; the 11.2 writes to BAR0; the unit enables; floorsweeping (the SM IDs at TPC +
// 0x608 (and + 0x088 on Turing) by the PES-aware TPC number of 7.3 init_fs step 3, the DS TPC counts at 0x405870, the screen tile mapping
// to 0x418bb8/0x418b08/0x41bf00/0x40780c, the TP broadcast words 0x41bfd0/0x41bfb0, 0x4078bc, then 0x406500 = 0); idle; 0x400088 bits
// 18:17 cleared; the bundle, VEID bundle and 64-bit bundle lists; 0x400088 bits 18:17 set; 0x404154 restored; the method defaults; on
// Turing the 0x419c0c group; idle. BadArgument for a missing input, BadTopology for a topology outside the arrays, Timeout or Dead.
[[nodiscard]] NvTuringGrStatus nv_turing_grctx_main(const NvTuringChip& chip, driver::IRegisterSpace& bar0, driver::ITimeSource& time,
                                                    const NvTuringGrCtxMain& main);

// FECS's two methods the golden context needs (MaxwellPascal 11.3).
class INvTuringGrCtxFecs {
 public:
  [[nodiscard]] virtual nv_falcon::NvFalconStatus bind_pointer(uint32_t instance_word) = 0;
  [[nodiscard]] virtual nv_falcon::NvFalconStatus wfi_golden_save(uint32_t instance_word) = 0;

 protected:
  constexpr INvTuringGrCtxFecs() = default;
  ~INvTuringGrCtxFecs() = default;
};

// Over the Falcon unit's FECS methods.
class NvTuringGrCtxFalcon final : public INvTuringGrCtxFecs {
 public:
  explicit NvTuringGrCtxFalcon(nv_falcon::NvFalconGr& gr) : gr_(gr) {}
  [[nodiscard]] nv_falcon::NvFalconStatus bind_pointer(uint32_t instance_word) override { return gr_.bind_pointer(instance_word); }
  [[nodiscard]] nv_falcon::NvFalconStatus wfi_golden_save(uint32_t instance_word) override { return gr_.wfi_golden_save(instance_word); }

 private:
  nv_falcon::NvFalconGr& gr_;
};

// The golden channel's instance block and context buffer as the CPU reaches them (VRAM through PRAMIN on the host). Offsets are bytes
// from the start of each, 4-byte aligned. False when the write or read did not reach the memory.
class INvTuringGrCtxMemory {
 public:
  [[nodiscard]] virtual bool write_instance(uint32_t offset, uint32_t value) = 0;
  [[nodiscard]] virtual bool write_context(uint32_t offset, uint32_t value) = 0;
  [[nodiscard]] virtual bool read_context(uint32_t offset, ByteView out) = 0;

 protected:
  constexpr INvTuringGrCtxMemory() = default;
  ~INvTuringGrCtxMemory() = default;
};

// The step of 7.10 "Golden context" that failed (or Done).
enum class NvTuringGoldenStep : uint8_t { None, PowerOn, FecsReset, PowerAuto, Pointer, Bind, Main, Save, ReadBack, Done };
[[nodiscard]] const char* nv_turing_golden_step_name(NvTuringGoldenStep step);

struct NvTuringGoldenResult {
  NvTuringGoldenStep step = NvTuringGoldenStep::None;
  NvTuringGrStatus status = NvTuringGrStatus::Ok;
  nv_falcon::NvFalconStatus fecs = nv_falcon::NvFalconStatus::Ok;   // the FECS method's status at Bind and Save
  bool ok() const { return step == NvTuringGoldenStep::Done; }
};

struct NvTuringGoldenSetup {
  const NvTuringGrCtxMain* main = nullptr;
  INvTuringGrCtxFecs* fecs = nullptr;
  INvTuringGrCtxMemory* memory = nullptr;
  uint64_t instance = 0;      // VRAM address of the golden channel's instance block (4 KiB aligned; its page directory written already)
  uint64_t context_va = 0;    // the context buffer's VA in that space: kNvTuringGrCtxReserved bytes, then the image
  ByteView golden;            // receives the image: FECS's context size, a multiple of 4, at least the 256-byte header
};
// 7.10 "Golden context" steps 1 to 6 (NVIDIA firmware): 0x404170 = 0x12 and bit 4 awaited clear; the FECS reset of 7.3 (Turing 0x409614 =
// 0x70, 10 us, bits 10:8 set, 10 us, read back; GA10x the 0x409614 / 0x41a614 pair); 0x404170 = 0x10, bit 4 clear; 0x40802c = 1; the
// context pointer at +0x210 = (VA + CB_RESERVED) low | 4 (WFI mode, virtual), +0x214 = the high bits; FECS method 0x03 with 0x80000000 |
// (instance >> 12); the header words 0x1c = 1, 0x20 = 0, 0x28 = 0, 0x2c = 0 of the image; main; method 0x09 with the same word, then
// 0x409b00 bit 31 cleared; the image read back into `golden`, its magic checked (BadImage otherwise); and in every case after the pointer
// was written, +0x210/+0x214 cleared again. BadArgument for a missing input, a misaligned instance or VA, an image too small or the VA
// range above 2^40; Firmware when FECS refuses a method or does not answer (`fecs` says which).
[[nodiscard]] NvTuringGoldenResult nv_turing_golden_generate(const NvTuringChip& chip, driver::IRegisterSpace& bar0, driver::ITimeSource& time,
                                                             const NvTuringGoldenSetup& setup);

// A new channel's context image (11.2): `golden` copied into `out` (the same size) with word 0x10 = the patch list's pairs, 0x14 / 0x18 =
// its VA low and high, 0x1c = 1, 0x20 = 0, 0x28 = 0, 0x2c = 0, 0xf4 = 0 and 0xf8 = 0. BadArgument for sizes that differ, an image shorter
// than the header, more pairs than the list holds or a patch list VA that is not 4 KiB aligned below 2^40.
[[nodiscard]] NvTuringGrStatus nv_turing_grctx_channel_image(ConstByteView golden, ByteView out, uint64_t patch_va, uint32_t patch_pairs);

}  // namespace hardware::nv_turing
