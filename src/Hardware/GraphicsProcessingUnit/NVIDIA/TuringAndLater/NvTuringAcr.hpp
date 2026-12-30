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

// Secure boot of the graphics context-switch falcons without GSP-RM (docs/Hardware/Nvidia/TuringAndLater.md 7.2 step 7, 7.3 and 8, on
// TU10x, TU11x and GA102 to GA107), on the Falcon unit's ACR building blocks (Falcon.md 7.9, 8.4 to 8.8, 8.11, written against that
// document: contract 2.1):
//
//   1. the files of section 8: the SEC2 LS RTOS (desc, image, sig; hs_bl_sig on GA10x), the HS ACR images (AHESASC and ASB, with acr/bl.bin
//      on Turing; the unload image), and FECS and GPCCS (Turing: *_bl, *_inst, *_data, *_sig; GA10x: *_bl and *_sig, the code and data
//      from regions 0 to 3 of NET_img.bin);
//   2. the LS images: SEC2 from its descriptor (Falcon.md 8.2), FECS and GPCCS assembled as split images ([bootloader][inst][data], each
//      256-aligned) with the bootloader's start tag (Turing: its nvfw_bl_desc; GA10x: the 7.3 entries 0x7e00 and 0x3400), GPCCS with
//      FORCE_PRIV_LOAD (7.3);
//   3. the WPR image (Falcon.md 8.5) laid out, given its VRAM (twice the blob, the shadow half first, 0x40000-aligned: 8.5's GP102+ rule)
//      and written to the shadow half through PRAMIN;
//   4. the HS images: writable copies in system memory (the signature is patched into them). On Turing they are reached by the HS
//      bootloader through a dedicated ACR address space (Falcon.md 8.6: a 4 KiB instance block in VRAM and a VER2 address space with its
//      tables in VRAM, the copies mapped at 4 KiB pages); on GA10x the boot ROM loads them by physical DMA;
//   5. the HS load: AHESASC on SEC2, then ASB on GSP, and the WPR bounds read back (Falcon.md 8.4);
//   6. the SEC2 LS RTOS started from WPR without a reset of its own (the ACR left it loaded) and its init message received (Falcon.md 7.9);
//   7. BOOTSTRAP_FALCON for FECS and then GPCCS through SEC2 (Falcon.md 8.8, unit 0x07 on TU102 and later), after the context-switch
//      resets of 7.3;
//   8. FECS and GPCCS started with NVIDIA's firmware (Falcon.md 8.11 "Start, external": nothing loaded by PIO, the DMACTLs cleared, GPCCS
//      then FECS, 0x409800 bit 0, the watchdog) and the context, ZCULL and PM image sizes queried.
//
// stop() is 7.9 step 5 and 8.4 step 4: SEC2's UNLOAD and halt, then the HS unload image (Turing: acr/unload_bl.bin + ucode_unload.bin on
// the PMU; GA10x: ucode_unload.bin on SEC2), which takes the WPR protection away; then the VRAM and system memory are given back. On resume
// the whole chain runs again (Falcon.md 7.9 step 5).
//
// The owner serializes every call (the GR engine's lock); nothing here runs in interrupt context. SEC2's SWGEN0 interrupt is not used:
// the RTOS queues are drained by polling (NvFalconRtos::send waits by draining).
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/Driver/FirmwareSource.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Falcon/NvFalcon.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Falcon/NvFalconAcr.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Falcon/NvFalconGr.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Falcon/NvFalconRtos.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoAddressSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringBringUp.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringChip.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringFirmware.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringInstmem.hpp"
#include "Utility/ByteBuffer.hpp"
#include "Utility/FixedString.hpp"
#include "Utility/Optional.hpp"

namespace hardware::nv_turing {

// The step of the chain that failed (or Done).
enum class NvTuringAcrStep : uint8_t { None, Files, LsImages, Wpr, HsImages, AcrSpace, HsLoad, Sec2, CtxswReset, BootstrapFecs, BootstrapGpccs,
                                       StartCtxsw, Done };
[[nodiscard]] const char* nv_turing_acr_step_name(NvTuringAcrStep step);

struct NvTuringAcrResult {
  NvTuringAcrStep step = NvTuringAcrStep::None;
  nv_falcon::NvFalconStatus status = nv_falcon::NvFalconStatus::Ok;   // NoFirmware for a missing file (named in `missing`)
  FixedString<64> missing;
  bool ok() const { return step == NvTuringAcrStep::Done; }
};

struct NvTuringAcrSetup {
  const NvTuringChip* chip = nullptr;
  driver::IRegisterSpace* bar0 = nullptr;
  driver::ITimeSource* time = nullptr;
  NvTuringInstmem* instmem = nullptr;            // initialised: the WPR, the ACR instance block and its page tables go there
  const NvTuringEngines* engines = nullptr;      // the device information table: the SEC2, GSP and PMU reset bits where it has them
  driver::IFirmwareSource* firmware = nullptr;
  const NvTuringGrFirmware* gr = nullptr;        // GA10x: loaded, for the FECS and GPCCS code and data of NET_img.bin
};

// What the chain leaves running.
struct NvTuringAcrState {
  nv_falcon::NvFalconWprBounds wpr;              // the region the memory controller protects
  uint64_t allocation = 0;                       // the VRAM of the shadow and the WPR
  uint64_t allocation_bytes = 0;
  uint32_t blob_bytes = 0;
  nv_falcon::NvFalconGrSizes sizes;              // what FECS reported after its start
  uint32_t boots = 0;                            // completed boot() calls
};

class NvTuringAcr {
 public:
  explicit NvTuringAcr(allocators::IAllocator& allocator);
  ~NvTuringAcr() { (void)stop(); }
  NvTuringAcr(const NvTuringAcr&) = delete;
  NvTuringAcr& operator=(const NvTuringAcr&) = delete;

  // The whole chain of the file comment. On failure everything done is undone (the HS unload runs if the HS load ran, SEC2 is stopped
  // if it was started) and the result names the step. Unsupported (step None) on chips without a non-GSP graphics path (1.4) or when
  // called while running.
  [[nodiscard]] NvTuringAcrResult boot(const NvTuringAcrSetup& setup);
  // SEC2's UNLOAD, the HS unload image, then the memory given back. The first failure is returned; every step runs.
  [[nodiscard]] nv_falcon::NvFalconStatus stop();
  bool running() const { return running_; }

  // FECS and GPCCS again after a GR engine reset (10.9 "engines to initialise again"): the 7.3 resets, BOOTSTRAP_FALCON for both and the
  // external start. Unsupported when the chain is not running.
  [[nodiscard]] NvTuringAcrResult bootstrap_gr();

  const NvTuringAcrState& state() const { return state_; }
  nv_falcon::NvFalcon* fecs() { return fecs_.has_value() ? &fecs_.value() : nullptr; }
  nv_falcon::NvFalcon* gpccs() { return gpccs_.has_value() ? &gpccs_.value() : nullptr; }
  // The ACR instance block (Turing; 0 on GA10x) and the VA of each HS copy in the ACR space, for the tests.
  uint64_t acr_instance() const { return acr_block_.address; }
  uint64_t hs_va(uint32_t index) const { return index < kHsImages ? hs_[index].va : 0; }

 private:
  // The files of section 8 this chain reads, by role.
  enum File : uint8_t {
    Sec2Desc, Sec2Image, Sec2Sig, Sec2HsblSig, AcrBl, Ahesasc, Asb, UnloadBl, Unload,
    FecsBl, FecsInst, FecsData, FecsSig, GpccsBl, GpccsInst, GpccsData, GpccsSig, kFiles
  };
  enum Hs : uint8_t { HsAhesasc, HsAsb, HsUnload, kHsImages };
  struct HsCopy {
    nv_falcon::NvFalconHsImage image;
    nv_falcon::NvFalconHsBootloader bootloader;
    driver::DmaBuffer memory;   // the writable copy the falcon (or its bootloader) loads from
    uint64_t va = 0;            // Turing: its address in the ACR space
    bool parsed = false;
  };
  struct GrImage {
    explicit GrImage(allocators::IAllocator& allocator) : assembled(allocator) {}
    ByteBuffer assembled;       // [bootloader][inst][data]
    nv_falcon::NvFalconLsImage ls;
  };

  NvTuringAcrResult fail(NvTuringAcrStep step, nv_falcon::NvFalconStatus status);
  [[nodiscard]] nv_falcon::NvFalconStatus read_files();
  [[nodiscard]] nv_falcon::NvFalconStatus build_sec2(nv_falcon::NvFalconLsImage* out);
  [[nodiscard]] nv_falcon::NvFalconStatus build_gr(bool fecs, GrImage& out);
  [[nodiscard]] nv_falcon::NvFalconStatus build_wpr();
  [[nodiscard]] nv_falcon::NvFalconStatus prepare_hs(Hs which, File image, File bootloader);
  [[nodiscard]] nv_falcon::NvFalconStatus build_acr_space();
  [[nodiscard]] nv_falcon::NvFalconStatus falcon_config(nv_falcon::NvFalconEngine engine, NvTuringEngineKind kind, nv_falcon::NvFalconConfig* out);
  [[nodiscard]] nv_falcon::NvFalconAcrHsImage run_of(Hs which) const;
  [[nodiscard]] NvTuringAcrResult start_gr();
  void release();

  allocators::IAllocator& allocator_;
  NvTuringChip chip_{};
  nv_falcon::NvFalconChip fchip_{};
  nv_falcon::NvFalconAcrChip acr_{};
  driver::IRegisterSpace* bar0_ = nullptr;
  driver::ITimeSource* time_ = nullptr;
  NvTuringInstmem* instmem_ = nullptr;
  const NvTuringEngines* engines_ = nullptr;
  driver::IFirmwareSource* firmware_ = nullptr;
  const NvTuringGrFirmware* gr_ = nullptr;

  ByteBuffer files_[kFiles];
  FixedString<64> missing_;
  nv_falcon::NvFalconLsImage sec2_ls_{};
  GrImage fecs_image_, gpccs_image_;
  nv_falcon::NvFalconWprBuilder wpr_;
  NvTuringVramObject wpr_memory_;
  nv_falcon::NvFalconAcrRegion region_{};
  HsCopy hs_[kHsImages];
  Optional<nv_memfifo::NvMemFifoAddressSpace> acr_space_;
  NvTuringVramObject acr_block_;
  Optional<nv_falcon::NvFalcon> sec2_, gsp_, unload_falcon_, fecs_, gpccs_;
  Optional<nv_falcon::NvFalconRtos> rtos_;
  bool hs_loaded_ = false, sec2_started_ = false, running_ = false;
  NvTuringAcrState state_{};
};

}  // namespace hardware::nv_turing
