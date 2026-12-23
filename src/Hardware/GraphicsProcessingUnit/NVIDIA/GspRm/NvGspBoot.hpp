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

// The booter boot of Turing, GA100, GA10x and AD10x (docs/Hardware/Nvidia/GspRm.md sections 7.2 steps 3 to 7, 8.2.4, 8.3 and 8.5.4):
//
//   - FWSEC on the GSP falcon: on Turing (descriptor v2) the patched image goes to DMA memory as a "mirror image" and the generic falcon
//     bootloader, PIO-loaded to end at 64 KiB of IMEM, DMAs it in after reading its 0x54-byte DMEM descriptor; on GA10x and AD10x
//     (descriptor v3) IMEM and DMEM are PIO-loaded and the boot ROM verifies the signature. The same runner serves FRTS at boot and SB at
//     unload (15.1); the result checks read SW_SCRATCH(0x0e) / (0x15) and, for FRTS, that WPR2 now exists where the layout put FRTS.
//   - Heavy-secure images on SEC2 (booter_load, booter_unload, the AD10x scrubber): signature by fuse, patching, the two load layouts of
//     8.3 (PIO on Turing and GA100; DMA of the secure code and the boot ROM registers on GA10x and AD10x, Falcon.md 7.4), boot and halt.
//   - The GSP reset into RISC-V with the libos address in its mailboxes, the scrubber decision and hand-off check, booter_load with the
//     WPR metadata address, the bootloader's appVersion in GSP OS and the wait for the RISC-V core.
//
// nv_gsp_booter_boot() runs the whole of 7.2 steps 3 to 7 in order; the steps are also exposed one by one for unload, suspend and resume.
// Every image is untrusted: sizes and offsets are checked against the IMEM and DMEM the steps load them into.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/GspRm/NvGspFalcon.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/GspRm/NvGspFirmware.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/GspRm/NvGspFwsec.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/GspRm/NvGspWpr.hpp"

namespace hardware::nv_gsp {

enum class NvGspBootStatus : uint8_t {
  Ok,
  FalconFailed,     // a falcon reset, load or DMA failed (`falcon` says how)
  HaltTimeout,      // the falcon did not halt within 2 s
  BadImage,         // an image does not fit the memory it is loaded into, or a field breaks a rule of 8.2.4 / 8.3
  NoSignature,      // no signature for the fuse version
  OutOfMemory,
  FwsecError,       // SW_SCRATCH(0x0e) 31:16 (FRTS) or SW_SCRATCH(0x15) 15:0 (SB) non-zero: `code`
  Wpr2Missing,      // FRTS ran but NV_PFB_PRI_MMU_WPR2_ADDR_HI is 0
  Wpr2Mismatch,     // WPR2 starts elsewhere than the layout's FRTS (`code` = the start >> 12)
  BooterError,      // SEC2 mailbox0 non-zero after the booter: `code`
  ScrubberFailed,   // the scrubber ran but SCRUBBER_HANDOFF is below 3 (`code` = the field)
  NotActive,        // the GSP RISC-V core did not become active within 5 s
  DeviceDead,       // a register read all-ones
};
[[nodiscard]] const char* nv_gsp_boot_status_name(NvGspBootStatus status);

struct NvGspBootResult {
  NvGspBootStatus status = NvGspBootStatus::Ok;
  uint32_t code = 0;                                  // the error code, mailbox or register value the status names
  NvGspFalconStatus falcon = NvGspFalconStatus::Ok;   // for FalconFailed and HaltTimeout
  bool skipped = false;                               // the step was not needed (GA100 FRTS, scrubber already run)
  bool ok() const { return status == NvGspBootStatus::Ok; }
};

inline constexpr uint64_t kRiscvActiveTimeoutUs = 5'000'000;   // 6
inline constexpr uint64_t kBootPollUs = 1'000;
inline constexpr uint32_t kImemBytes = 0x10000;                // the generic bootloader ends at 64 KiB (8.2.4)
inline constexpr uint32_t kBlDmemDescBytes = 0x54;             // flcn_bl_dmem_desc_v2, packed
inline constexpr uint32_t kBlCtxDmaPhysSysmem = 4;             // ctx_dma of the descriptor (physical noncoherent sysmem index)
inline constexpr uint32_t kMailboxSentinel = 0xcafebeef;       // Falcon.md 7.5 step 1: a boot without an input value
inline constexpr uint32_t kScrubberHandoffDone = 3;            // 8.5.4: SCRUBBER_HANDOFF >= 3

// --- FWSEC (8.2.4)

// The Turing mirror image: where each part of FWSEC sits in the DMA buffer the bootloader reads (exposed for tests).
struct NvGspFwsecMirror {
  uint32_t non_secure_offset = 0, non_secure_size = 0;   // = IMEMPhysBase, IMEMLoadSize - IMEMSecSize
  uint32_t secure_offset = 0, secure_size = 0;           // = IMEMSecBase, IMEMSecSize
  uint32_t data_offset = 0, data_size = 0;               // the DMEM image, 256-aligned after the code
  uint32_t total = 0;
};
// Places the parts of a v2 image (8.2.4 step 1): each code part at its IMEM address, the data after the code. False when the two code
// parts overlap or the code would reach into the bootloader's IMEM (`bootloader_bytes` below 64 KiB).
[[nodiscard]] bool nv_gsp_fwsec_mirror(const NvGspFwsecDescriptor& descriptor, uint32_t bootloader_bytes, NvGspFwsecMirror* out);
// Fills the 0x54-byte bootloader DMEM descriptor (8.2.4 step 3) for a mirror at bus address `image_address`.
void nv_gsp_fill_bl_dmem_desc(const NvGspFwsecMirror& mirror, uint64_t image_address, ByteView out);

// Loads and runs a prepared FWSEC image on the GSP falcon and waits for the halt. Turing (v2) needs the generic bootloader; GA10x and AD10x
// (v3) take `bootloader` = nullptr. The DMA copy is released before returning. The command's result is checked separately.
[[nodiscard]] NvGspBootResult nv_gsp_run_fwsec(NvGspFalcon& gsp, const NvGspFwsecDescriptor& descriptor, const NvGspFwsecImage& image,
                                               const NvGspGenericBootloader* bootloader, allocators::IAllocator& allocator);
// SW_SCRATCH(0x0e) 31:16, then WPR2 set and starting at `frts_offset` (7.2 step 3).
[[nodiscard]] NvGspBootResult nv_gsp_check_frts(driver::IRegisterSpace& bar0, uint64_t frts_offset);
// SW_SCRATCH(0x15) 15:0 (15.1).
[[nodiscard]] NvGspBootResult nv_gsp_check_sb(driver::IRegisterSpace& bar0);

// FWSEC with command FRTS or SB: prepares a private patched copy from the VBIOS section (8.2.3, with the GSP fuse for v3), runs it and
// checks the result. FRTS on GA100 (no FRTS region) is skipped.
struct NvGspFwsecInputs {
  ConstByteView section;                               // the VBIOS FWSEC section (integration request R2)
  const NvGspFwsecDescriptor* descriptor = nullptr;    // from nv_gsp_fwsec_find
  const NvGspGenericBootloader* bootloader = nullptr;  // Turing and GA100 (descriptor v2)
};
[[nodiscard]] NvGspBootResult nv_gsp_fwsec_frts(const NvGspChip& chip, NvGspFalcon& gsp, driver::IRegisterSpace& bar0, const NvGspFwsecInputs& inputs,
                                                const NvGspWprLayout& layout, allocators::IAllocator& allocator);
[[nodiscard]] NvGspBootResult nv_gsp_fwsec_sb(const NvGspChip& chip, NvGspFalcon& gsp, driver::IRegisterSpace& bar0, const NvGspFwsecInputs& inputs,
                                              allocators::IAllocator& allocator);

// --- heavy-secure images on SEC2 (8.3)

// Picks the signature (index 0 on Turing and GA100; by the SEC2 fuse of the image's ucode ID on GA10x and AD10x), patches it, resets SEC2,
// loads the image as 8.3 lays it out, boots it with the two mailbox values and waits for the halt. `code` receives mailbox0 after the
// halt (the caller judges it).
[[nodiscard]] NvGspBootResult nv_gsp_run_hs_on_sec2(const NvGspChip& chip, NvGspFalcon& sec2, driver::IRegisterSpace& bar0, const NvGspHsImage& image,
                                                    uint32_t mailbox0, uint32_t mailbox1, allocators::IAllocator& allocator);
// booter_load (7.2 step 5) or booter_unload (15.1, 15.2) with a 64-bit mailbox argument: BooterError unless mailbox0 reads 0 after the halt.
[[nodiscard]] NvGspBootResult nv_gsp_run_booter(const NvGspChip& chip, NvGspFalcon& sec2, driver::IRegisterSpace& bar0, const NvGspHsImage& image,
                                                uint64_t argument, allocators::IAllocator& allocator);
// The AD10x scrubber (8.5.4 step 2): skipped when SCRUBBER_HANDOFF already reads 3 or more; otherwise run on SEC2 with no mailbox argument
// and the hand-off checked afterwards.
[[nodiscard]] NvGspBootResult nv_gsp_run_scrubber(const NvGspChip& chip, NvGspFalcon& sec2, driver::IRegisterSpace& bar0, const NvGspHsImage& image,
                                                  allocators::IAllocator& allocator);

// --- the GSP core (7.2 steps 4, 6, 7)

// Resets the GSP falcon into RISC-V and writes the libos argument address to MAILBOX0 (31:0) and MAILBOX1 (63:32). The core is not started.
[[nodiscard]] NvGspBootResult nv_gsp_prepare_riscv(NvGspFalcon& gsp, uint64_t libos_address);
// Writes the bootloader's appVersion to GSP OS and waits (5 s) for the RISC-V core to become active.
[[nodiscard]] NvGspBootResult nv_gsp_start_rm(NvGspFalcon& gsp, driver::ITimeSource& time, uint32_t app_version);

// --- 7.2 steps 3 to 7 in order

struct NvGspBooterBootInputs {
  const NvGspChip* chip = nullptr;
  NvGspFwsecInputs fwsec;                       // unused at boot on GA100 (no FRTS)
  const NvGspWprLayout* layout = nullptr;       // 8.5.2 (frts_offset, needs_scrubber)
  const NvGspHsImage* booter_load = nullptr;
  const NvGspHsImage* scrubber = nullptr;       // AD10x when layout->needs_scrubber
  uint64_t wpr_meta_address = 0;                // GspFwWprMeta in DMA memory
  uint64_t libos_address = 0;                   // the libos argument page
  uint32_t app_version = 0;                     // RM_RISCV_UCODE_DESC appVersion
};
// Which step failed, for the boot log (7.4).
enum class NvGspBooterStep : uint8_t { None, Frts, PrepareRiscv, Scrubber, BooterLoad, StartRm };
[[nodiscard]] const char* nv_gsp_booter_step_name(NvGspBooterStep step);

[[nodiscard]] NvGspBootResult nv_gsp_booter_boot(const NvGspBooterBootInputs& inputs, NvGspFalcon& gsp, NvGspFalcon& sec2, driver::IRegisterSpace& bar0,
                                                 driver::ITimeSource& time, allocators::IAllocator& allocator, NvGspBooterStep* failed_step);

}  // namespace hardware::nv_gsp
