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

// Secure boot of the Maxwell / Pascal light-secure falcons (docs/Hardware/Nvidia/MaxwellPascal.md sections 8.1-8.8): the per-chip firmware
// set, the LS images (split FECS/GPCCS images and the desc.bin images of SEC2 and the Tegra PMU), the HS ACR load and unload images, the
// WPR image and its placement (GM200: align(size, 0x40000); GP102+: a shadow half below the WPR; Tegra: a blob in ordinary memory checked
// against the boot firmware's carve-out), the HS load on the PMU (GM200, GM204, GM206, GP100, GM20B, GP10B) or SEC2 (GP102..GP108) through
// the ACR address space with the WPR check, the LS RTOSes (SEC2 on GP102..GP108, the PMU on GM20B / GP10B) with their bootstrap commands,
// and the teardown (SEC2 UNLOAD, then ucode_unload on the PMU).
//
// The falcon sequences, the container parsers, the WPR builder, the ACR descriptor, the HS runs and the RTOS queue protocol are the Falcon
// unit's (NvFalconAcr, NvFalconHsLoader, NvFalconRtos); this part chooses what each chip loads, where it lies, and in which order it runs.
//
//   NvMaxwellSecureBoot acr(allocator);
//   s = acr.prepare(chip, bar0, time, fifo_info, firmware, memory);   // files, WPR image, HS copies (the GPU is only read)
//   s = acr.load();                                                    // HS load + WPR check + RTOS start
//   s = acr.boot_gr();                                                 // FECS / GPCCS (7.10 step 1); then nvmaxwell_gr_start(..., acr_done)
//   s = acr.unload();                                                  // shutdown / suspend
//
// Memory: the WPR area and the HS image copies come from the device through INvMaxwellAcrMemory (VRAM and the ACR address space on the
// discrete GPUs, device memory on Tegra); the file contents are held in allocator-backed buffers for as long as the object lives, because
// load() may run again (resume, the GM200 restart of 8.6 step 5).
//
// Not synchronized: the device calls it under its bring-up lock. service() may run from the device's interrupt thread at the same time as a
// bootstrap command waits: the RTOS object locks itself (NvFalconRtos).
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/FirmwareSource.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Falcon/NvFalcon.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Falcon/NvFalconAcr.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Falcon/NvFalconRtos.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellChip.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellFifo.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellStatus.hpp"
#include "Utility/ByteBuffer.hpp"
#include "Utility/FixedString.hpp"
#include "Utility/Optional.hpp"

namespace hardware::nv_maxwell {

// What the device lends the ACR (8.5, 8.6 step 2). Every allocation lives until release().
class INvMaxwellAcrMemory {
 public:
  // The WPR area (8.5): `video_memory` true on the discrete GPUs (`address` is the VRAM offset, aligned to `alignment`), false on Tegra
  // (device memory the GPU reaches by its bus address, `address`). OutOfMemory when it cannot be had.
  [[nodiscard]] virtual NvMaxwellStatus allocate_wpr(uint64_t bytes, uint64_t alignment, bool video_memory, uint64_t* address) = 0;
  // Writes `bytes` at `offset` of the WPR area (VRAM through the BAR or the PRAMIN window; device memory directly, cleaned for the GPU).
  [[nodiscard]] virtual NvMaxwellStatus write_wpr(uint64_t offset, ConstByteView bytes) = 0;
  // Memory for one HS image copy, mapped into the ACR address space (8.6 step 2): `cpu` is the host's view (CPU-coherent for the GPU,
  // because the Falcon unit patches the signature and the ACR descriptor into it right before the run), `address` the GPU virtual address
  // the HS boot loader DMAs from.
  [[nodiscard]] virtual NvMaxwellStatus allocate_hs(uint64_t bytes, ByteView* cpu, uint64_t* address) = 0;
  // The ACR address space's own instance block (8.6 step 2).
  [[nodiscard]] virtual NvMaxwellStatus acr_instance(nv_falcon::NvFalconInstanceTarget* target, uint64_t* address) = 0;
  // Frees everything allocate_wpr / allocate_hs handed out.
  virtual void release() = 0;

 protected:
  INvMaxwellAcrMemory() = default;
  ~INvMaxwellAcrMemory() = default;
};

// Which LS falcons the chip's ACR manages (8.4 step 2), as an LSF ID mask: GM200..GM206 and GP100 FECS, GPCCS; GM20B PMU, FECS; GP10B
// PMU, FECS, GPCCS; GP102..GP108 SEC2, FECS, GPCCS. 0 for GM107 / GM108 (no ACR).
uint32_t nvmaxwell_acr_falcons(const NvMaxwellChip& chip);
// The falcon that runs the HS load (8.6 step 3) and the RTOS (8.8), if any.
enum class NvMaxwellRtos : uint8_t { None, Sec2, Pmu };
NvMaxwellRtos nvmaxwell_acr_rtos(const NvMaxwellChip& chip);

enum class NvMaxwellAcrState : uint8_t {
  Idle,       // nothing prepared
  Prepared,   // files read, WPR image written, HS copies made
  Loaded,     // the HS load ran and the WPR is in place; the RTOS (if any) is up
  Failed,     // a load step failed: unload() and release() still work
};

struct NvMaxwellAcrReport {
  uint32_t falcons = 0;              // LSF ID mask in the WPR
  uint32_t blob_bytes = 0;           // the WPR image
  uint64_t wpr_start = 0, wpr_end = 0, shadow_start = 0;   // the region given to the HS ACR (Tegra: the carve-out)
  uint64_t blob_base = 0;            // Tegra: the blob
  uint32_t sec2_variant = 0;         // GP102..GP107: 0 = the `-1` SEC2 images, 1 = the original ones
  bool debug_signature = false;      // the HS falcon is in debug mode (8.3): the debug signature was patched in
  bool gr_booted = false;            // FECS / GPCCS are running their LS firmware
  bool protection_removed = false;   // the last unload() ran ucode_unload
  uint32_t loads = 0;                // HS load runs since prepare()
  nv_falcon::NvFalconStatus falcon = nv_falcon::NvFalconStatus::Ok;   // the Falcon unit's last result
};

class NvMaxwellSecureBoot {
 public:
  explicit NvMaxwellSecureBoot(allocators::IAllocator& allocator);
  NvMaxwellSecureBoot(const NvMaxwellSecureBoot&) = delete;
  NvMaxwellSecureBoot& operator=(const NvMaxwellSecureBoot&) = delete;

  // 8.1-8.5: reads every file the chip's ACR needs (NoFirmware naming none in particular: see missing()), parses them (BadFirmware), builds
  // the LS images and the WPR image (kept here; every load() writes it into place), asks `memory` for the WPR area (on Tegra after
  // checking the image against the carve-out, 0x100cd4) and copies the HS images into ACR memory. The GPU is only read (the carve-out, the
  // Tegra PMU's DMEM size). `engines` must name SEC2 with its falcon base on GP102..GP108. Unsupported
  // on GM107 / GM108. On failure everything is released and the state is Idle.
  [[nodiscard]] NvMaxwellStatus prepare(const NvMaxwellChip& chip, driver::IRegisterSpace& bar0, driver::ITimeSource& time,
                                        const NvMaxwellFifoInfo& engines, driver::IFirmwareSource* firmware, INvMaxwellAcrMemory& memory);

  // 8.6 steps 3-4: the HS load on the PMU or SEC2 with the WPR check, then the RTOS: SEC2 started and its init message awaited (GP102..
  // GP108); the Tegra PMU started with nv_pmu_args, its init message awaited, INIT_WPR_REGION sent. Prepared (or Loaded after unload())
  // first; Failed on any error (the falcon status in report()).
  [[nodiscard]] NvMaxwellStatus load();

  // 8.6 step 5, 7.10 step 1: FECS and GPCCS running their LS firmware. SEC2: BOOTSTRAP_FALCON for FECS then GPCCS. Tegra PMU: GM20B
  // BOOTSTRAP_FALCON for FECS (its GPCCS is not ACR-managed), GP10B BOOTSTRAP_MULTIPLE_FALCONS for both. GM200..GP100 (no RTOS): the first
  // call after a load finds them loaded by the HS load itself; a later call (an engine reset in between) runs unload and load again (the
  // ACR restart of section 16).
  [[nodiscard]] NvMaxwellStatus boot_gr();

  // 8.6 step 6: SEC2 UNLOAD (and its halt), then ucode_unload on the PMU (GM200/GP100 with bl.bin, mailbox 0; GP102..GP108 with
  // unload_bl.bin, mailbox 0x1d). Tegra has no unload image: the RTOS is forgotten and the carve-out stays as the boot firmware set it
  // (`protection_removed` false). Runs every step and returns the first failure. The prepared files stay: load() may run again.
  [[nodiscard]] NvMaxwellStatus unload();

  // The RTOS falcon's interrupt (SWGEN0: messages; HALT reported): for the device's interrupt thread. Ok with nothing done without an RTOS.
  [[nodiscard]] NvMaxwellStatus service();

  // Forgets everything (after unload(), or to give up): memory.release(), buffers freed, state Idle.
  void release();

  NvMaxwellAcrState state() const { return state_; }
  const NvMaxwellAcrReport& report() const { return report_; }
  // The name of the file that was missing when prepare() answered NoFirmware ("" otherwise).
  StringView missing() const { return missing_.view(); }

 private:
  struct LsImage {
    explicit LsImage(allocators::IAllocator& allocator) : image(allocator), signature(allocator), desc(allocator) {}
    ByteBuffer image, signature, desc;
    nv_falcon::NvFalconLsImage ls;
  };
  struct HsImage {
    explicit HsImage(allocators::IAllocator& allocator) : file(allocator), bootloader_file(allocator) {}
    ByteBuffer file, bootloader_file;
    nv_falcon::NvFalconHsImage image;
    nv_falcon::NvFalconHsBootloader bootloader;
    nv_falcon::NvFalconAcrHsImage run;
    bool present = false;
  };

  [[nodiscard]] NvMaxwellStatus fail_prepare(NvMaxwellStatus status);
  [[nodiscard]] NvMaxwellStatus read(nv_falcon::NvFalconFirmwareFile file, ByteBuffer& out, uint32_t* variant = nullptr);
  [[nodiscard]] NvMaxwellStatus read_split(uint32_t falcon_id, LsImage& out);
  [[nodiscard]] NvMaxwellStatus read_desc(uint32_t falcon_id, LsImage& out);
  [[nodiscard]] NvMaxwellStatus read_hs(nv_falcon::NvFalconFirmwareFile bootloader, nv_falcon::NvFalconFirmwareFile image, HsImage& out);
  [[nodiscard]] NvMaxwellStatus copy_hs(HsImage& hs);
  [[nodiscard]] NvMaxwellStatus fix_lazy(ByteView blob) const;
  [[nodiscard]] NvMaxwellStatus falcon_status(nv_falcon::NvFalconStatus status);
  [[nodiscard]] NvMaxwellStatus run_load();
  [[nodiscard]] NvMaxwellStatus run_unload();

  allocators::IAllocator& allocator_;
  NvMaxwellChip chip_;
  nv_falcon::NvFalconChip falcon_chip_;
  nv_falcon::NvFalconAcrChip acr_;
  driver::IRegisterSpace* bar0_ = nullptr;
  driver::ITimeSource* time_ = nullptr;
  driver::IFirmwareSource* firmware_ = nullptr;
  INvMaxwellAcrMemory* memory_ = nullptr;
  NvMaxwellRtos rtos_kind_ = NvMaxwellRtos::None;

  Optional<nv_falcon::NvFalcon> pmu_;
  Optional<nv_falcon::NvFalcon> sec2_;
  Optional<nv_falcon::NvFalconRtos> rtos_;

  LsImage fecs_, gpccs_, rtos_image_;
  HsImage load_, unload_;
  ByteBuffer blob_;
  nv_falcon::NvFalconAcrRegion region_;

  NvMaxwellAcrState state_ = NvMaxwellAcrState::Idle;
  NvMaxwellAcrReport report_;
  bool gr_fresh_ = false;   // GM200..GP100: FECS/GPCCS were loaded by the last HS load and not used since
  FixedString<64> missing_;
};

}  // namespace hardware::nv_maxwell
