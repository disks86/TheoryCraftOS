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

// Secure boot of the Tegra X1/X2 GPU's falcons (docs/Hardware/Nvidia/Tegra.md 8.5; Falcon.md 8.4 to 8.8; MaxwellPascal.md 7.10 step 1): the
// GM20B and GP10B GR falcons and the PMU are loaded by NVIDIA's ACR into the WPR carve-out the boot loader made, and the PMU's LS RTOS then
// resets and starts FECS (and on GP10B GPCCS) on the host's command.
//
//   1. The firmware: acr/bl.bin and acr/ucode_load.bin (the HS ACR), pmu/desc.bin, image.bin and sig.bin, gr/fecs_bl, fecs_inst, fecs_data and
//      fecs_sig (GP10B also the gpccs files: its ACR manages GPCCS; GM20B's GPCCS is loaded by the host, NvTegraGr::start).
//   2. The WPR image (nv_falcon::NvFalconWprBuilder): the PMU's LS image from its descriptor, FECS (and GPCCS) as split images [bl][inst][data],
//      laid out, checked against the carve-out (0x100cd4 = 2 / 3), written with the bootloader descriptors for the carve-out's start, cleaned.
//   3. The HS ACR on the PMU (nv_falcon::nv_falcon_acr_load): bl.bin with the descriptor that points the ACR at the blob; it runs through the ACR
//      instance block (8.6) and copies and verifies the LS images.
//   4. The PMU's LS RTOS: nv_pmu_args with secure_mode = 1 at the top of DMEM, started, its INIT message awaited (queues set up), then ACR
//      INIT_WPR_REGION {region 1, offset 0}, then BOOTSTRAP_FALCON for FECS (GM20B) or BOOTSTRAP_MULTIPLE_FALCONS {FECS, GPCCS, use_va_mask 0, WPR
//      base 0} (GP10B), each reply awaited (1 s).
//
// Memory: the blob and the HS image copy are device memory the GPU instance lends through INvTegraAcrMemory (mapped in the ACR's address space,
// whose instance block the PMU binds); they stay allocated until shutdown(), so resume can run the chain again without allocating.
//
// Thread safety: one mutex serialises every call; pmu_interrupt() may run beside a waiting call (NvFalconRtos has its own lock and a waiting
// sender drains the queue itself, so the protocol also works with no interrupt). Calls sleep: never from an interrupt handler.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/FirmwareSource.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Falcon/NvFalconAcr.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Falcon/NvFalconRtos.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraGpuClock.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/ByteBuffer.hpp"

namespace hardware::nv_tegra {

// One block of the ACR's memory: what the CPU writes (`cpu`) and where the PMU's DMA and the ACR descriptor find it (`gpu_address`, the address the
// ACR instance block's address space maps it at).
struct NvTegraAcrBuffer {
  ByteView cpu;
  uint64_t gpu_address = 0;
  uint64_t handle = 0;   // the lender's
};

// Lent by the GPU instance: device memory mapped in the ACR's address space, and the instance block (4 KiB, non-coherent system memory) bound to it.
class INvTegraAcrMemory {
 public:
  // At least `bytes`, aligned to `align` (CPU and GPU address), zeroed. 0, or -ENOMEM.
  [[nodiscard]] virtual int allocate(uint64_t bytes, uint64_t align, NvTegraAcrBuffer* out) = 0;
  virtual void free(const NvTegraAcrBuffer& buffer) = 0;
  virtual uint64_t instance_address() const = 0;

 protected:
  constexpr INvTegraAcrMemory() = default;
  ~INvTegraAcrMemory() = default;
};

// The files of 1., in this order (index into NvTegraAcrBoot::file()).
enum class NvTegraAcrFile : uint8_t { AcrBootloader, AcrLoad, PmuDesc, PmuImage, PmuSig, FecsBootloader, FecsInst, FecsData, FecsSig,
                                      GpccsBootloader, GpccsInst, GpccsData, GpccsSig, Count };
inline constexpr uint32_t kAcrFileCount = static_cast<uint32_t>(NvTegraAcrFile::Count);

class NvTegraAcrBoot {
 public:
  // `pmu` must be configured as the chip's PMU (nv_falcon_config(chip, Pmu)).
  NvTegraAcrBoot(allocators::IAllocator& allocator, nv_falcon::NvFalcon& pmu, NvTegraGpuChip chip);
  ~NvTegraAcrBoot() { shutdown(); }
  NvTegraAcrBoot(const NvTegraAcrBoot&) = delete;
  NvTegraAcrBoot& operator=(const NvTegraAcrBoot&) = delete;

  // False for a chip without host-run secure boot (GK20A; GV11B on are G8), a PMU of the wrong engine, or no memory lender.
  [[nodiscard]] bool initialize(INvTegraAcrMemory* memory);

  // Reads and parses the files of 1. -ENOENT (missing() names the file), -EINVAL for a file the falcon unit's parsers refuse, -ENOMEM.
  [[nodiscard]] int load_firmware(driver::IFirmwareSource& source);
  NvTegraAcrFile missing() const { return missing_; }

  // Steps 2 to 4. -EPERM: no firmware loaded; -ERANGE: the blob does not fit the carve-out; -ENOMEM; -EIO: the HS ACR or the RTOS reported a
  // failure, or the memory controller protects other bounds than the carve-out; -ETIMEDOUT; -EPROTO: the RTOS broke its protocol. On failure
  // the PMU is disabled again and its queues forgotten (the memory is kept for the next try).
  [[nodiscard]] int boot();
  // BOOTSTRAP again (after a GR reset; the PMU stays up). -EPERM before boot().
  [[nodiscard]] int bootstrap_gr();
  // The PMU's SWGEN0 interrupt: drains the RTOS's message queue.
  [[nodiscard]] int pmu_interrupt();
  // Stops the PMU (disabled), forgets its queues and frees the memory. For suspend: boot() again on resume.
  void shutdown();

  bool booted() const { return booted_; }
  const nv_falcon::NvFalconWprBounds& wpr() const { return wpr_; }
  uint32_t blob_bytes() const { return blob_bytes_; }
  ConstByteView file(NvTegraAcrFile which) const;
  nv_falcon::NvFalconRtos& rtos() { return rtos_; }
  // The falcons the ACR manages on this chip (LSF IDs): FECS on GM20B, FECS and GPCCS on GP10B, the PMU on both.
  uint32_t managed_falcons() const;

 private:
  static nv_falcon::NvFalconChip falcon_chip(NvTegraGpuChip chip);
  bool gp10b() const { return chip_ == NvTegraGpuChip::Gp10b; }
  [[nodiscard]] int build_split(NvTegraAcrFile first, uint32_t falcon_id, ByteBuffer& image, nv_falcon::NvFalconLsImage* out);
  [[nodiscard]] int build_blob();
  [[nodiscard]] int bootstrap_locked();
  void release_memory();
  void stop_pmu();

  nv_falcon::NvFalcon& pmu_;
  NvTegraGpuChip chip_;
  nv_falcon::NvFalconChip falcon_chip_;
  nv_falcon::NvFalconAcrChip acr_;
  nv_falcon::NvFalconRtos rtos_;
  INvTegraAcrMemory* memory_ = nullptr;
  bool initialized_ = false, loaded_ = false, booted_ = false;
  NvTegraAcrFile missing_ = NvTegraAcrFile::AcrBootloader;

  ByteBuffer files_[kAcrFileCount];
  ByteBuffer fecs_image_, gpccs_image_;
  nv_falcon::NvFalconHsImage hs_;
  nv_falcon::NvFalconHsBootloader hs_bootloader_;
  nv_falcon::NvFalconLsImage ls_[3];
  uint32_t ls_count_ = 0;

  NvTegraAcrBuffer blob_, hs_copy_;
  bool have_blob_ = false, have_hs_copy_ = false;
  uint32_t blob_bytes_ = 0;
  nv_falcon::NvFalconWprBounds wpr_;
  kernel::Mutex mutex_;
};

}  // namespace hardware::nv_tegra
