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

// Bringing an NVIDIA board to the state its driver starts from (docs/Hardware/Nvidia/VideoBios.md sections 7, 13 and 15): the
// engine-disable fuses, the "does the board need a POST" test of each generation, the NV04 - NV4x pre-init with the VGA owner and the
// CRTC lock, the resume rule, the wait for the GPU firmware on TU102 and later, the NV17 hardware-sequencer block of BMP images and the
// BMP-era memory sizing of NV04, NV05, NV10 and NV20 boards.
//
// Running the boot scripts themselves is the init-script interpreter's work; the PMU devinit of GM20x - GV100 is in NvVbiosFirmware.
// Nothing here is synchronized: the caller owns the GPU while it brings it up.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosDirectory.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosRom.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosVga.hpp"

namespace hardware {
namespace nv_vbios {

// --- Engine-disable fuses (section 13) ---------------------------------------------------------------------------------------------------

enum NvVbiosEngine : uint32_t {
  kEngineDisplay = 1u << 0,
  kEngineMpeg = 1u << 1,      // NV50 / G84 MPEG decoder
  kEngineVp = 1u << 2,
  kEngineBsp = 1u << 3,
  kEngineCipher = 1u << 4,
  kEngineMspdec = 1u << 5,
  kEngineMsvld = 1u << 6,
  kEngineMsppp = 1u << 7,
  kEngineSec = 1u << 8,
  kEngineMsenc = 1u << 9,
  kEngineCopy0 = 1u << 10,
  kEngineCopy1 = 1u << 11,
  kEngineCopy2 = 1u << 12,
  kEngineVic = 1u << 13,
};

inline constexpr uint32_t kFuseNv50Engines = 0x001540, kFuseG84Present = 0x00154c, kFuseGf100Disable = 0x022500,
                          kFuseGm107Disable0 = 0x021c00, kFuseGm107Disable1 = 0x021c04, kFuseGa100Disable = 0x820c04;

struct NvVbiosEngineFuses {
  uint32_t described = 0;   // engines the generation's fuses say anything about (kEngine*)
  uint32_t absent = 0;      // of those, the ones fused off
  bool present(uint32_t engine) const { return (described & engine) == 0 || (absent & engine) == 0; }
};
// Reads the fuses of `chipset`. With `gsp_owned` (Turing and later under GSP-RM) only the display bit is reported. NV04 - NV4x describe
// nothing.
[[nodiscard]] NvVbiosEngineFuses read_engine_fuses(driver::IRegisterSpace& bar0, uint16_t chipset, bool gsp_owned = false);
// Whether the display engine exists (the PRAMIN copy and the posted tests need it): true before G84, else from the fuses.
[[nodiscard]] bool display_present(driver::IRegisterSpace& bar0, uint16_t chipset);

// --- Posted test (section 7) -------------------------------------------------------------------------------------------------------------

enum class NvVbiosPostState : uint8_t {
  Posted,         // the scripts have run since power-up
  NeedsPost,      // run the boot scripts (or the PMU devinit)
  FirmwareBoots,  // TU102 and later: never posted by the driver; wait for the GPU firmware
};
const char* post_state_name(NvVbiosPostState state);

inline constexpr uint32_t kPmcEnable = 0x000200, kDevinitDone = 0x02240c;

// The test of the generation: the CRTC horizontal total (NV04 - NV4x), CR00/CR1A with the display check (NV50 - GT21x), 0x02240c bit 1
// with the CR00/CR1A fall-back (GF100 - GV100). `vga` must be over the same `bar0`.
[[nodiscard]] NvVbiosPostState posted_state(driver::IRegisterSpace& bar0, NvVbiosVga& vga, uint16_t chipset);

// The NV04 - GT21x / GF100 - GM10x start-up around the boot scripts (section 7 steps 1, 2 and 5).
class NvVbiosPreInit {
 public:
  NvVbiosPreInit(driver::IRegisterSpace& bar0, NvVbiosVga& vga) : bar0_(bar0), vga_(vga) {}

  // Step 1 (pre-NV50: PMC_ENABLE bit 0, save the VGA owner, owner = head 0), the posted test, then step 2 (unlock the extended CRTC
  // registers). `force_post` (a user option, or a resume) turns Posted into NeedsPost.
  [[nodiscard]] NvVbiosPostState begin(bool force_post);
  // Step 5: restores the saved owner (pre-NV50) and locks the CRTC registers again.
  void end();

  bool owner_saved() const { return owner_saved_; }
  uint8_t saved_owner() const { return saved_owner_; }

 private:
  driver::IRegisterSpace& bar0_;
  NvVbiosVga& vga_;
  bool owner_saved_ = false;
  uint8_t saved_owner_ = 0;
};

// --- Suspend and resume (section 15) -----------------------------------------------------------------------------------------------------

enum class NvVbiosSleep : uint8_t { Suspend, PowerOff };
enum class NvVbiosResumeAction : uint8_t {
  Post,               // NV04 - GV100 after a suspend: the devinit state is gone, run the scripts again
  CheckPosted,        // after power-off: start as at boot (the posted test decides)
  WaitGpuFirmware,    // TU102 - Ada: wait for the GPU firmware again
  None,               // GH100 and later: the FSP boots the GPU
};
NvVbiosResumeAction resume_action(uint16_t chipset, NvVbiosSleep sleep);

// --- GPU firmware wait (section 7, TU102 and later) ---------------------------------------------------------------------------------------

inline constexpr uint32_t kGfwPrivLevel = 0x118128, kGfwBootProgress = 0x118234, kGfwFramebufferMib = 0x1183a4;
inline constexpr uint64_t kGfwWaitTimeoutUs = 4'000'000, kGfwPollIntervalUs = 1000;

enum class NvVbiosWaitStatus : uint8_t { Done, NotNeeded, Timeout, Unsupported };
const char* wait_status_name(NvVbiosWaitStatus status);

struct NvVbiosGfwResult {
  NvVbiosWaitStatus status = NvVbiosWaitStatus::Unsupported;
  uint32_t framebuffer_mib = 0;   // 0x1183a4 once the firmware is done
  uint32_t last_progress = 0;     // the last 0x118234 read (0 if never readable)
};
// Polls every `interval_us` until 0x118128 bit 0 is set and then 0x118234 bits 7:0 read 0xff (0x118234 is read only after the bit is
// set). NotNeeded on GH100 and later (FSP); Unsupported before TU102.
[[nodiscard]] NvVbiosGfwResult wait_gpu_firmware(driver::IRegisterSpace& bar0, driver::ITimeSource& time, uint16_t chipset,
                                   uint64_t timeout_us = kGfwWaitTimeoutUs, uint64_t interval_us = kGfwPollIntervalUs);

// --- NV17 hardware sequencer block (section 6, BMP structure) ----------------------------------------------------------------------------

inline constexpr uint32_t kHwsqControl = 0x001304, kHwsqCode = 0x001400, kPbusDebug4 = 0x001098;
inline constexpr uint8_t kHwsqEntryBytes = 36;

enum class NvVbiosHwsqStatus : uint8_t {
  Loaded,
  NotApplicable,   // a BIT image, or a BMP of major 0 or 5 and later
  Absent,          // no "HWSQ" string
  Invalid,         // entry size other than 36, or no entry
  Truncated,
};
const char* hwsq_status_name(NvVbiosHwsqStatus status);
// Loads entry 0 of the block on a BMP-only image (major 1 - 4): its first u32 to 0x001304, the other 32 bytes to 0x001400 - 0x00141c,
// then 0x18 ORed into 0x001098. `bmp` is nullptr for a BIT image.
[[nodiscard]] NvVbiosHwsqStatus load_hwsq(const NvVbiosRom& rom, const NvVbiosBmp* bmp, driver::IRegisterSpace& bar0);

// --- BMP-era memory sizing (section 7) ---------------------------------------------------------------------------------------------------

// 32-bit words of the framebuffer aperture (BAR1), with write-combining flushed after every write (the implementation's duty: the probes
// depend on each write having reached memory before the next read).
class INvVbiosFramebuffer {
 public:
  virtual uint32_t read32(uint32_t offset) = 0;
  virtual void write32(uint32_t offset, uint32_t value) = 0;
 protected:
  INvVbiosFramebuffer() = default;
  INvVbiosFramebuffer(const INvVbiosFramebuffer&) = default;
  INvVbiosFramebuffer& operator=(const INvVbiosFramebuffer&) = default;
  ~INvVbiosFramebuffer() = default;
};

inline constexpr uint32_t kPfbBoot0 = 0x100000, kPfbDebug0 = 0x100080, kPfbCfg0 = 0x100200, kPfbCfg1 = 0x100204, kPfbRefCtrl = 0x100210,
                          kPfbMemorySize = 0x10020c, kPfbScrambler = 0x100400, kPextdevBoot0 = 0x101000;
// PFB_BOOT_0 fields: amount (bits 1:0), 128-bit bus (bit 2), type (mask 0x28 as the document gives it), UMA (bit 8).
inline constexpr uint32_t kBoot0Amount = 0x3, kBoot0Width128 = 0x4, kBoot0Type = 0x28, kBoot0Uma = 0x100;
inline constexpr uint32_t kBoot0Amount32M = 0, kBoot0Amount4M = 1, kBoot0Amount8M = 2, kBoot0Amount16M = 3;
inline constexpr uint32_t kBoot0TypeSgram8 = 0x00, kBoot0TypeSdram16 = 0x18;

enum class NvVbiosMemorySequence : uint8_t { None, Nv04, Nv05, Nv10, Nv20, Unknown };
// Which sequence a chipset uses (the table of section 7). Unknown for a pre-NV50 chipset the table does not list.
NvVbiosMemorySequence memory_sequence(uint16_t chipset);

enum class NvVbiosMemoryStatus : uint8_t {
  Done,
  NothingToDo,   // the chip's sequence is "none" (NV1A, NV1F, NV40 family)
  Unsupported,   // a chipset the table does not list
  Invalid,       // NV05 strap beyond the built-in table, a memory size register too small to probe
  Truncated,     // the BMP memory init table runs past the image
};
const char* memory_status_name(NvVbiosMemoryStatus status);

// Runs the chip's sizing sequence (COMPUTE_MEM). `bmp` gives the NV05 memory init table (BMP +24); it may be nullptr.
[[nodiscard]] NvVbiosMemoryStatus size_memory(driver::IRegisterSpace& bar0, NvVbiosVga& vga, INvVbiosFramebuffer& fb, uint16_t chipset,
                                const NvVbiosRom* rom, const NvVbiosBmp* bmp);

}  // namespace nv_vbios
}  // namespace hardware
