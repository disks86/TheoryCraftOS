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

// Secure boot of the LS falcons through the ACR (docs/Hardware/Nvidia/Falcon.md 8.4 to 8.6): the WPR image the host builds (headers, the
// shared sub-WPR area, LSB headers, LS images and their bootloader DMEM descriptors, patched by the WPR start), the ACR descriptor written
// into the HS image's data, the per-chip table of HS images, the WPR allocation and the location check, and the HS load and unload runs
// on the boot falcons (Turing's AHESASC on SEC2 then ASB on GSP, and GA102's PKC chain, are the two-step rows of the same table).
//
// Memory: the WPR blob and the HS image copies are buffers the owner allocates (video memory on discrete GPUs, from the family unit's
// memory manager; ordinary device memory on Tegra) and lends as views: this file only computes sizes and fills them.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Falcon/NvFalcon.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Falcon/NvFalconFirmware.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Falcon/NvFalconFirmwareNames.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Falcon/NvFalconHsLoader.hpp"

namespace hardware::nv_falcon {

// LSF falcon IDs (8.4, NVIDIA RM's numbering).
inline constexpr uint32_t kLsfPmu = 0, kLsfGspLite = 1, kLsfFecs = 2, kLsfGpccs = 3, kLsfNvdec = 4, kLsfNvenc0 = 5, kLsfNvenc1 = 6,
                          kLsfSec2 = 7, kLsfNvenc2 = 8, kLsfMinion = 9, kLsfFbFalcon = 10;
inline constexpr uint32_t kLsfIdEnd = 32;              // the end marker: every valid ID is below it
inline constexpr uint32_t kLsfInvalid = 0xffffffffu;   // terminates the WPR header list

// LSB header flags (8.5).
inline constexpr uint32_t kLsbLoadCodeAt0 = 0x1, kLsbDmactlReqCtx = 0x4, kLsbForcePrivLoad = 0x8;

// WPR header status values (8.5).
enum class NvFalconWprStatus : uint32_t { None = 0, Copy = 1, CodeFailed = 2, DataFailed = 3, Done = 4, Skipped = 5, BootstrapReady = 6,
                                          RevocationCheckFailed = 7 };

// The ACR region masks and IDs of the descriptor (8.4 table).
inline constexpr uint32_t kAcrWprRegionId = 1, kAcrRegionCount = 2, kAcrReadMask = 0xf, kAcrWriteMask = 0xc, kAcrClientMask = 0x2;

// --- The chip table (8.4) -------------------------------------------------------------------------------------------------------------

// Which header, LSB header and descriptor layouts the chip's HS ACR expects.
enum class NvFalconWprFormat : uint8_t {
  V0,   // GM200, GM204, GM206, GM20B, GP100, GP10B: wpr_header (20 bytes, 11 slots), lsb_header, lsf_signature, flcn_acr_desc
  V1,   // GP102..TU1xx: wpr_header_v1 (24 bytes, 11 slots), shared sub-WPR area, lsb_header_v1, lsf_signature_v1, flcn_acr_desc_v1
  V2,   // GA102+: wpr_header_v2 (32 bytes, 21 slots), the GA102 sub-WPR header, lsb_header_v2, lsf_signature_v2, flcn_acr_desc_v1
};

// One HS image run of the ACR (a row cell of the 8.4 table).
struct NvFalconAcrHsStep {
  NvFalconEngine falcon = NvFalconEngine::Pmu;         // the boot falcon
  bool has_bootloader = false;
  NvFalconFirmwareFile bootloader = NvFalconFirmwareFile::AcrBootloader;
  NvFalconFirmwareFile image = NvFalconFirmwareFile::AcrLoad;
  bool hs_v2 = false;                                  // GA102+: HS v2, DMA, the PKC boot ROM (7.4); otherwise HS v1 (7.3)
  uint32_t mailbox0_ok = 0;                            // MAILBOX0 after a successful run
  uint32_t irqsclr = 0;                                // interrupt bits cleared afterwards
};

struct NvFalconAcrChip {
  NvFalconWprFormat format = NvFalconWprFormat::V0;
  NvFalconAcrHsStep load[2];
  uint8_t load_steps = 0;            // 1, or 2 on TU1xx / GA10x (AHESASC on SEC2, then ASB on GSP)
  bool has_unload = false;           // Tegra has no unload image
  NvFalconAcrHsStep unload;
  uint32_t bootstrap_owner = kLsfPmu;    // the LSF ID written into every WPR header
  bool lazy_bootstrap = false;           // TU1xx / GA10x: every falcon is booted later by the RTOS
  bool acr_desc_v1 = false;              // flcn_acr_desc_v1 (GP102+) with the shadow start
  bool shadow = false;                   // GP102+: the allocation holds a shadow copy, then the WPR
  bool tegra = false;                    // GM20B, GP10B: the blob in ordinary memory, the WPR carve-out read from 0x100cd4
  bool direct_gr_boot = false;           // GM200 family: no RTOS; the HS load runs when GR asks and boots FECS/GPCCS itself
  bool wpr2_registers = false;           // GA100+: the WPR bounds in 0x1fa81c / 0x1fa820 instead of 0x100cd4
};
// Unsupported for chips the ACR does not run on from the host (unsecured, GSP-RM-only and FSP chips).
[[nodiscard]] NvFalconStatus nv_falcon_acr_chip(const NvFalconChip& chip, NvFalconAcrChip* out);

// --- LS images and the WPR image (8.5) ------------------------------------------------------------------------------------------------

// The bootloader DMEM descriptor written into WPR for one LS falcon (8.5 table).
enum class NvFalconLsLoader : uint8_t {
  GrBlDmemV1,          // FECS / GPCCS GM200..GP107: flcn_bl_dmem_desc_v1, ctx_dma 0
  GrBlDmemOriginal,    // FECS / GPCCS GM20B, GP10B: flcn_bl_dmem_desc (bases >> 8)
  GrBlDmemV2,          // FECS / GPCCS GP108+: flcn_bl_dmem_desc_v2, argc/argv 0
  PmuLoaderConfig,     // the Tegra PMU: loader_config, argv = DMEM size - 44
  Sec2LoaderConfigV1,  // SEC2 GP102..GP107 with the original images (acr_0): loader_config_v1, dma_idx 6, argv EMEM
  Sec2BlDmemV2,        // SEC2 with the `-1` images and later (acr_1): flcn_bl_dmem_desc_v2, ctx_dma 6, argv EMEM
};
// The descriptor the chip uses for an LS falcon. `sec2_variant` is the index nv_falcon_read_firmware reported for the SEC2 image (0 = the
// `-1` file where one exists). Unsupported for a falcon this chip's ACR does not manage.
[[nodiscard]] NvFalconStatus nv_falcon_ls_loader(const NvFalconChip& chip, uint32_t falcon_id, uint32_t sec2_variant, NvFalconLsLoader* out);
// The LSB flags of a falcon (8.5): GPCCS FORCE_PRIV_LOAD, the Tegra PMU DMACTL_REQ_CTX, FECS and SEC2 none.
uint32_t nv_falcon_lsb_flags(const NvFalconChip& chip, uint32_t falcon_id);

// One LS falcon's firmware as the WPR builder takes it. Every view must outlive the builder's write().
struct NvFalconLsImage {
  uint32_t falcon_id = kLsfInvalid;
  NvFalconLsLoader loader = NvFalconLsLoader::GrBlDmemV1;
  NvFalconLsfSignature signature;    // sig.bin, parsed (its version must match the chip's format)
  NvFalconLsDesc desc;               // desc.bin parsed, or the split layout's descriptor (nv_falcon_ls_split_layout)
  ConstByteView image;               // image.bin, or the assembled split image
  uint32_t flags = 0;                // nv_falcon_lsb_flags
  uint32_t dmem_bytes = 0;           // PmuLoaderConfig: the PMU's DMEM size
  // GA102 secure bootloader (desc.secure_bootloader != 0): hs_fmc_params from hs_bl_sig.bin and the signature selected for the fuse.
  uint32_t engid_mask = 0, ucode_id = 0, fuse_version = 0;
  ConstByteView pkc_signature;
};
// The hs_bl_sig.bin signature for a fuse version (8.3 with the HS v2 rule): the selected one of its signatures.
[[nodiscard]] NvFalconStatus nv_falcon_select_hsbl_signature(const NvFalconHsblSignature& file, uint32_t fuse_version, ConstByteView* out);

class NvFalconWprBuilder {
 public:
  static constexpr uint32_t kMaxImages = 20;   // V2 has 21 header slots, one of them for the terminator (V0 / V1: 10)

  // Starts an image for `chip`. Unsupported when the chip has no host-run ACR.
  [[nodiscard]] NvFalconStatus begin(const NvFalconChip& chip);
  // Adds one LS falcon (in the order the headers will list them). BadArgument for an invalid or repeated falcon ID, OutOfRange when the
  // header list is full, BadImage when the signature's version does not match the format, the app does not lie inside the image, or the
  // GA102 secure-bootloader fields are missing.
  [[nodiscard]] NvFalconStatus add(const NvFalconLsImage& image);
  // Lays the image out (8.5): the size of the blob.
  [[nodiscard]] NvFalconStatus layout(uint32_t* size);
  // Writes the whole blob (`blob` at least layout's size; the rest is zeroed): headers, terminator, sub-WPR area, LSB headers, LS images and
  // the bootloader descriptors with addresses relative to `wpr_start` (0: WPR-relative, to be patched later).
  [[nodiscard]] NvFalconStatus write(ByteView blob, uint64_t wpr_start = 0) const;
  // Rewrites the bootloader descriptors for the WPR start address once it is known (8.5 "then patched by adding the WPR start").
  // BadImage when an Original or PMU descriptor's address is not 256-byte aligned or does not fit its fields.
  [[nodiscard]] NvFalconStatus patch(ByteView blob, uint64_t wpr_start) const;

  uint32_t count() const { return count_; }
  uint32_t size() const { return size_; }
  NvFalconWprFormat format() const { return chip_.format; }
  // Offsets of image `index` in the blob (after layout()).
  uint32_t lsb_offset(uint32_t index) const { return index < count_ ? entries_[index].lsb : 0; }
  uint32_t image_offset(uint32_t index) const { return index < count_ ? entries_[index].img : 0; }
  uint32_t descriptor_offset(uint32_t index) const { return index < count_ ? entries_[index].bld : 0; }

 private:
  struct Entry {
    NvFalconLsImage image;
    uint32_t lsb = 0, img = 0, bld = 0, bld_size = 0;
  };
  [[nodiscard]] NvFalconStatus write_descriptor(const Entry& entry, ByteView blob, uint64_t wpr_start) const;
  [[nodiscard]] NvFalconStatus write_lsb(const Entry& entry, ByteView blob) const;
  uint32_t header_bytes() const;
  uint32_t header_slots() const;

  NvFalconAcrChip chip_;
  bool begun_ = false, laid_out_ = false;
  Entry entries_[kMaxImages];
  uint32_t count_ = 0;
  uint32_t size_ = 0;
};

// --- The ACR descriptor (8.4) ---------------------------------------------------------------------------------------------------------

struct NvFalconAcrRegion {
  uint64_t wpr_start = 0, wpr_end = 0;     // byte addresses, 256-byte aligned (unused on Tegra)
  uint64_t shadow_start = 0;               // flcn_acr_desc_v1: the shadow copy (GP102+)
  uint64_t blob_base = 0;                  // Tegra: the blob in memory
  uint32_t blob_size = 0;
};
// Writes the descriptor of `acr` into `data` (the HS image's data segment; the descriptor sits at its offset 0): wpr_region_id 1,
// wpr_offset 0, two regions with region 0 = {start >> 8, end >> 8, id 1, read 0xf, write 0xc, client 0x2} (and the shadow start on v1);
// on Tegra only the blob base and size. The reserved area and its signatures are not touched. BadArgument when `data` is too small or an
// address does not fit (above 2^40 or not 256-byte aligned).
[[nodiscard]] NvFalconStatus nv_falcon_write_acr_desc(const NvFalconAcrChip& acr, const NvFalconAcrRegion& region, ByteView data);

// --- WPR allocation and the location check (8.4, 8.5) -------------------------------------------------------------------------------

struct NvFalconWprAllocation {
  bool video_memory = true;      // discrete GPUs: video memory; Tegra: ordinary memory
  uint64_t bytes = 0;
  uint64_t alignment = 0;
  uint64_t wpr_offset = 0;       // where the WPR starts in the allocation (GP102+: after the shadow half); the blob is written at 0
};
inline constexpr uint64_t kWprGranule = 0x40000;
// What to allocate for a blob of `blob_bytes` (GM200: ALIGN(size, 0x40000) aligned to 0x40000; GP102+: twice that, shadow first; Tegra:
// the blob itself, page aligned).
[[nodiscard]] NvFalconStatus nv_falcon_wpr_allocation(const NvFalconAcrChip& acr, uint32_t blob_bytes, NvFalconWprAllocation* out);
// The region of an allocation at `base` (Tegra: blob base and size only; its WPR bounds come from nv_falcon_read_wpr_bounds).
[[nodiscard]] NvFalconStatus nv_falcon_acr_region(const NvFalconAcrChip& acr, const NvFalconWprAllocation& allocation, uint64_t base,
                                                  uint32_t blob_bytes, NvFalconAcrRegion* out);

struct NvFalconWprBounds {
  uint64_t start = 0, end = 0;
};
// The WPR bounds the memory controller reports: GM200..TU1xx 0x100cd4 = 2 / 3 (start = (v & ~0xff) << 8, end = that + 0x20000), GA100+
// 0x1fa81c / 0x1fa820. DeviceLost / PrivBlocked when a read fails.
[[nodiscard]] NvFalconStatus nv_falcon_read_wpr_bounds(driver::IRegisterSpace& bar0, const NvFalconAcrChip& acr, NvFalconWprBounds* out);

// --- HS ACR runs (8.4, 8.6, 7.3, 7.4) ---------------------------------------------------------------------------------------------------

// One HS image of the table, ready to run: the parsed file and a writable copy of its image (in device memory when a bootloader or the
// boot ROM DMAs it), and how the bootloader reaches it (8.6: the ACR instance block, or physical DMA).
struct NvFalconAcrHsImage {
  const NvFalconHsImage* image = nullptr;
  ByteView image_bytes;
  const NvFalconHsBootloader* bootloader = nullptr;   // HS v1 steps with has_bootloader
  uint64_t image_address = 0;                          // the address the bootloader DMAs from
  bool bind = false;
  NvFalconInstanceTarget instance_target = NvFalconInstanceTarget::Vram;
  uint64_t instance_address = 0;
  NvFalconDmaTarget dma_target = NvFalconDmaTarget::CoherentSystem;
  bool force_debug_signature = false, force_production_signature = false;   // HS v1 (8.3)
  bool fuse_version_known = false;                                          // HS v2 (8.3)
  uint32_t fuse_version = 0;
};

// The HS load (8.4 step 2): on Tegra the carve-out is read first and a blob larger than it refused (OutOfRange); the ACR descriptor
// for `region` goes into the first image's data; each step runs on its falcon (falcons[i] for load[i], whose engine must match) with the
// step's success value and IRQSCLR mask; then the WPR bounds are read back and must equal the requested region (FirmwareError otherwise;
// on Tegra they are returned in `bounds` for patching). The descriptors in the WPR blob must already be patched for the region.
[[nodiscard]] NvFalconStatus nv_falcon_acr_load(const NvFalconChip& chip, const NvFalconAcrChip& acr, NvFalcon* const* falcons,
                                                const NvFalconAcrHsImage* images, const NvFalconAcrRegion& region, NvFalconWprBounds* bounds);
// Tegra, before the blob is built into place: the carve-out bounds, checked against the blob size (OutOfRange if it does not fit).
[[nodiscard]] NvFalconStatus nv_falcon_acr_tegra_carveout(driver::IRegisterSpace& bar0, const NvFalconAcrChip& acr, uint32_t blob_bytes,
                                                          NvFalconWprBounds* out);
// The HS unload (8.4 step 4) on the unload falcon. Unsupported where the chip has none (Tegra).
[[nodiscard]] NvFalconStatus nv_falcon_acr_unload(const NvFalconChip& chip, const NvFalconAcrChip& acr, NvFalcon& falcon,
                                                  const NvFalconAcrHsImage& image);

}  // namespace hardware::nv_falcon
