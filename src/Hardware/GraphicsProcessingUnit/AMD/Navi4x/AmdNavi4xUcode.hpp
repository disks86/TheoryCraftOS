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

// The two firmware paths of docs/Hardware/AMD/Navi4x.md that put images into video memory themselves:
//
// - 8.3 direct load: PFP and ME (code in a 64 KiB aligned buffer, data copied once per pipe at 64 KiB aligned offsets, instruction cache
//   base, invalidate and prime, data cache base per pipe, invalidate, start addresses), MEC (the same with the CPC/MEC registers and up to
//   four pipes), MES per pipe (code page aligned, data 64 KiB aligned, the bounds, one icache invalidate and prime after the last pipe),
//   SDMA per engine (GPA off, instruction cache base, prime, ICACHE_PRIMED and UCODE_INIT_DONE);
// - 8.4 RLC backdoor autoload: the TOC file (PSP header v1.0 around the entries), the buffer size rule, the copy of every image to its
//   entry (truncated to the entry, zero-padded), the TOC copy with its format dword, the boot-loader location and the start (with or
//   without power management).
//
// The register sequences take GPU addresses and can be used on their own; the loader classes place the images (CPU-visible VRAM through
// the frame-buffer BAR, an HDP flush after the writes) and keep the buffers until release(). A failing step gives back the buffers of that
// step. Not synchronised: the graphics bring-up owns these objects.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwAutoload.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi4x/AmdNavi4xFirmware.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi4x/AmdNavi4xGfx.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi4x/AmdNavi4xMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi4x/AmdNavi4xNbif.hpp"

namespace hardware::amd_navi4x {

enum class UcodeStatus : uint8_t {
  kOk,
  kNoRoom,      // video memory is full, or the place the allocator gave is not CPU-visible
  kTimeout,     // a cache invalidate / prime poll did not finish
  kBadImage,    // an image the step needs is missing or empty
  kBadToc,      // the TOC file is malformed, or lacks the RLC_G_UCODE or RLC_TOC entry
  kNotReady,    // the step was already done (release first), or not done yet
};
const char* ucode_status_name(UcodeStatus status);

// 8.3: every cache poll waits up to 50 ms in 1 us steps.
inline constexpr uint64_t kUcodeCacheTimeoutUs = 50'000;
inline constexpr uint64_t kUcodeLargeAlignment = 64 * 1024;   // RS64 code and data, MES data
inline constexpr uint32_t kSdmaEngines = 2;
inline constexpr uint32_t kMesPipes = 2;
inline constexpr uint32_t kMaxMecPipes = 4;
inline constexpr uint32_t kMesCodeBound = 0x1FFFFF;   // CP_MES_MIBOUND_LO
inline constexpr uint32_t kMesDataBound = 0x7FFFF;    // CP_MES_MDBOUND_LO

// --- VRAM placement ------------------------------------------------------------------------------------------------------------------
// Writes `image` at `offset` of `aperture` as little-endian dwords (a last partial dword padded with zero bytes), truncated to `bytes`, and
// zero-fills the rest of `bytes`. False, with nothing written, when `offset` or `bytes` is not a multiple of 4 or the range leaves the
// aperture.
[[nodiscard]] bool write_vram(driver::IRegisterSpace& aperture, uint64_t offset, ConstByteView image, uint64_t bytes);

// What the loaders need to reach video memory and the registers.
struct UcodeContext {
  AmdNavi4xMmio& mmio;
  GrbmBanks& banks;
  AmdNavi4xVram& vram;
  driver::IRegisterSpace& aperture;   // the frame-buffer BAR (CPU-visible video memory from offset 0)
  const MemoryPlan& plan;
  const HdpRemap& hdp;
};

// A group of VRAM buffers given back together.
class AmdNavi4xFirmwareVram {
 public:
  static constexpr uint32_t kMaxBuffers = 8;
  struct Buffer {
    uint64_t offset = 0, gpu_address = 0, bytes = 0;
  };
  // `bytes` at `alignment` inside the CPU-visible part. kNoRoom when the allocator is full, the place is not CPU-visible, or the group holds
  // kMaxBuffers already (nothing kept then).
  [[nodiscard]] UcodeStatus allocate(UcodeContext& context, uint64_t bytes, uint64_t alignment, Buffer* out);
  void release(AmdNavi4xVram& vram);
  uint32_t count() const { return count_; }
  const Buffer& buffer(uint32_t i) const { return buffers_[i]; }

 private:
  Buffer buffers_[kMaxBuffers];
  uint32_t count_ = 0;
};

// --- 8.3 register sequences ----------------------------------------------------------------------------------------------------------
// PFP or ME (`engine` kPfp or kMe): IC_BASE_LO/HI = code, IC_BASE_CNTL VMID 0 / CACHE_POLICY 0 / EXE_DISABLE 0, poll
// INVALIDATE_CACHE_COMPLETE, set PRIME_ICACHE, poll ICACHE_PRIMED; per pipe (MEID 0) the data cache base (PFP: CP_GFX_RS64_DC_BASE0,
// ME: CP_GFX_RS64_DC_BASE1, see the status file); CP_GFX_RS64_DC_BASE_CNTL VMID 0 / policy 0, INVALIDATE_DCACHE, poll complete; then
// the start addresses of both pipes with the reset pulse. kTimeout leaves the registers as the steps before the poll left them; kBadImage
// for engine kMec.
[[nodiscard]] UcodeStatus rs64_gfx_program(AmdNavi4xMmio& mmio, GrbmBanks& banks, Rs64Engine engine, uint64_t code,
                                           const uint64_t (&data)[2], uint64_t start);
// MEC: CP_CPC_IC_BASE_CNTL and CP_MEC_DC_BASE_CNTL (VMID 0, policy 0, EXE_DISABLE 0), per pipe (MEID 1) CP_MEC_MDBASE_LO/HI = that pipe's
// data and CP_CPC_IC_BASE_LO/HI = code, CP_MEC_DC_OP_CNTL.INVALIDATE_DCACHE (poll complete), CP_CPC_IC_OP_CNTL.INVALIDATE_CACHE (poll
// complete), then the start addresses of `data.size()` pipes (1..4; kBadImage otherwise).
[[nodiscard]] UcodeStatus mec_program(AmdNavi4xMmio& mmio, GrbmBanks& banks, uint64_t code, ArrayView<const uint64_t> data, uint64_t start);
// 7.4: MES disabled: both active bits 0, MES_INVALIDATE_ICACHE 1, both pipe resets 1, MES_HALT 1.
void mes_halt(AmdNavi4xMmio& mmio);
// 8.3 MES, one pipe (MEID 3): IC_BASE_CNTL = 0, IC_BASE_LO/HI = code, MIBOUND_LO = 0x1FFFFF, MDBASE_LO/HI = data, MDBOUND_LO = 0x7FFFF.
void mes_program_pipe(AmdNavi4xMmio& mmio, GrbmBanks& banks, uint32_t pipe, uint64_t code, uint64_t data);
// 8.3 MES, once after the last pipe: CP_MES_IC_OP_CNTL PRIME_ICACHE 0 / INVALIDATE_CACHE 1, then PRIME_ICACHE 1.
void mes_prime_icache(AmdNavi4xMmio& mmio);
// 7.5: engine 1's registers are engine 0's + 0x600, except the hypervisor range 0x5880..0x589A of segment 1 (+0x20).
reg::Reg sdma_reg(reg::Reg engine0, uint32_t engine);
// 7.5 step 1 / 2: SDMA0_MCU_CNTL.HALT of one engine.
void sdma_set_halt(AmdNavi4xMmio& mmio, uint32_t engine, bool halt);
// 8.3 SDMA, one engine: SDMA0_IC_CNTL.GPA = 0, IC_BASE_LO/HI = code, PRIME_ICACHE, poll ICACHE_PRIMED = 1 and STATUS.UCODE_INIT_DONE = 1.
[[nodiscard]] UcodeStatus sdma_program(AmdNavi4xMmio& mmio, uint32_t engine, uint64_t code);

// --- 8.3 direct load -------------------------------------------------------------------------------------------------------------------
class AmdNavi4xDirectLoad {
 public:
  // 7.3.2 step 2: PFP, ME and MEC (`mec_pipes` 1..4). The images must have code and data parts.
  [[nodiscard]] UcodeStatus load_cp(UcodeContext& context, const Rs64Image& pfp, const Rs64Image& me, const Rs64Image& mec,
                                    uint32_t mec_pipes = kMaxMecPipes);
  // 7.4 step 2: MES halted, then both pipes (the same image twice with unified MES firmware), then the icache.
  [[nodiscard]] UcodeStatus load_mes(UcodeContext& context, const MesImage& pipe0, const MesImage& pipe1);
  // 7.5 step 1: each engine halted, then loaded from one code buffer. The engines stay halted (7.5 step 2 un-halts them).
  [[nodiscard]] UcodeStatus load_sdma(UcodeContext& context, const SdmaImage& sdma);
  // Every buffer given back (after the engines are halted).
  void release(AmdNavi4xVram& vram);

  const AmdNavi4xFirmwareVram& cp() const { return cp_; }
  const AmdNavi4xFirmwareVram& mes() const { return mes_; }
  const AmdNavi4xFirmwareVram& sdma() const { return sdma_; }

 private:
  AmdNavi4xFirmwareVram cp_, mes_, sdma_;
};

// --- 8.4 backdoor autoload -------------------------------------------------------------------------------------------------------------
// GC 12 ids of Navi4x.Structures.md section 6 that the kernel fills.
namespace autoload_id {
inline constexpr uint32_t kRlcGUcode = 1, kRlcToc = 2, kRlcgScratch = 3, kRlcSrmAram = 4, kRlx6Ucode = 7, kRlx6DramBoot = 9,
                          kSdmaUcodeTh0 = 11, kRs64MesP0 = 16, kRs64MesP1 = 17, kRs64Pfp = 18, kRs64Me = 19, kRs64Mec = 20,
                          kRs64MesP0Stack = 21, kRs64MesP1Stack = 22, kRs64PfpP0Stack = 23, kRs64PfpP1Stack = 24, kRs64MeP0Stack = 25,
                          kRs64MeP1Stack = 26, kRs64MecP0Stack = 27, kCpF32Mec2JtG2 = 76;
}  // namespace autoload_id

// Step 1: the TOC file: a common header of version 1.x, then the entries in its payload. `payload` receives the entries (the RLC_TOC image).
[[nodiscard]] UcodeStatus parse_navi4x_toc(ConstByteView file, amd_fw::AutoloadToc* out, ConstByteView* payload);
// Step 2: the sum of the entry sizes; when that is below the offset of id 76, that entry's offset + size; at least 23 MiB. Grown to the
// end of the furthest entry if the rule leaves one outside (so that no copy can leave the buffer), rounded up to 64 KiB.
uint64_t autoload_buffer_bytes(const amd_fw::AutoloadToc& toc);

// The images of step 3; a missing one (nullptr) is not copied.
struct AutoloadImages {
  const Rs64Image* pfp = nullptr;
  const Rs64Image* me = nullptr;
  const Rs64Image* mec = nullptr;
  const RlcImage* rlc = nullptr;
  const SdmaImage* sdma = nullptr;
  const MesImage* mes[kMesPipes] = {};
};
struct AutoloadPiece {
  uint32_t id = 0;
  ConstByteView bytes;
};
inline constexpr uint32_t kMaxAutoloadPieces = 24;
// Step 3's pieces in copy order: SDMA; PFP, its two stacks, ME, its two stacks, MEC, its four stacks, RLC_G_UCODE, (v2.1) RLCG_SCRATCH
// from the GPM list and RLC_SRM_ARAM from the SRM list, (v2.2) RLX6_UCODE and RLX6_DRAM_BOOT; MES P0, P1 and their stacks; the TOC.
// Returns how many were filled.
uint32_t autoload_pieces(const AutoloadImages& images, ConstByteView toc_payload, AutoloadPiece (&out)[kMaxAutoloadPieces]);

class AmdNavi4xAutoload {
 public:
  // Steps 1-3: parse the TOC, allocate the buffer (64 KiB aligned, CPU-visible), copy every piece to its entry (truncated or zero-padded
  // to the entry size; a piece whose id has no entry is skipped), patch the TOC copy's format dword, flush HDP. Nothing kept on failure.
  [[nodiscard]] UcodeStatus build(UcodeContext& context, ConstByteView toc_file, const AutoloadImages& images);
  // Step 4: GFX_IMU_RLC_BOOTLOADER_ADDR_HI/LO = the RLC_G_UCODE entry's address - the start of video memory, _SIZE = its size.
  [[nodiscard]] UcodeStatus program_bootloader(AmdNavi4xMmio& mmio) const;
  // Step 5. With DPM: the IMU loaded, set up (debug mode on discrete cards) and started, then GPA mode off; without: the RLC GPM threads
  // and RLC_ENABLE_F32. kTimeout when the IMU does not come out of reset.
  [[nodiscard]] UcodeStatus start(AmdNavi4xMmio& mmio, bool dpm, const ImuImage* imu, bool imu_debug_mode);
  void release(AmdNavi4xVram& vram);

  bool built() const { return built_; }
  uint64_t gpu_address() const { return buffer_.gpu_address; }
  uint64_t vram_offset() const { return buffer_.offset; }
  uint64_t bytes() const { return buffer_.bytes; }
  const amd_fw::AutoloadToc& toc() const { return toc_; }
  uint32_t copied() const { return copied_; }   // pieces copied by build()

 private:
  amd_fw::AutoloadToc toc_;
  AmdNavi4xFirmwareVram vram_;
  AmdNavi4xFirmwareVram::Buffer buffer_;
  uint64_t vram_start_ = 0;
  uint32_t copied_ = 0;
  bool built_ = false;
};

}  // namespace hardware::amd_navi4x
