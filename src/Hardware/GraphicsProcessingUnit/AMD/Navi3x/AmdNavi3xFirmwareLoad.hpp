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

// How GC 11 firmware reaches the engines when the PSP does not load it, and the register steps around a PSP load (Navi3x.md 7.3 steps 1
// to 3 and 5, 8.3 to 8.8, 10.7 step 1):
//   - the IMU: IRAM/DRAM through registers, set-up, start and the wait for GFX power-up (8.3);
//   - the IMU RLC RAM table with its four run-time values (8.5);
//   - the RLC backdoor auto-load: the buffer laid out from the TOC, every image copied to its entry, the TOC patched with the load mask,
//     the RLC bootloader address, the IMU start and the GPA override (8.4);
//   - the boot-load wait of 7.3 step 3;
//   - the CP instruction and data caches pointed at the images (8.6, RS64 and F32);
//   - the RS64 architecture select, program counters and reset pulses, and running and halting the CP engines (8.7);
//   - the direct register load of F32 jump tables, the MES caches, the RLC images and the SDMA threads (8.8, 10.7 step 1).
//
// Memory is the caller's: a buffer is given as its CPU view and the GPU (MC) address the engines see. Every poll goes through the time
// source with the documented step and limit. Like AmdNavi3xGc these functions do not lock: the GC owner calls them, and every function that
// selects a bank in GRBM_GFX_CNTL selects 0 again before it returns, also when it fails.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwAutoload.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwEnums.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xChip.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xFirmware.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xGc.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xTables.hpp"

namespace hardware::amd_navi3x {

enum class LoadError : uint8_t {
  None,
  Unreachable,      // a register lies outside the register BAR
  Timeout,          // a poll ran out
  NoPowerUp,        // the SMU refused the message that lets the IMU power GFX up (APUs)
  BadImage,         // an image does not fit its TOC entry or its buffer, or is not a whole number of dwords
  BadToc,           // the TOC cannot be parsed, or lacks an entry the load needs
  BufferTooSmall,   // the auto-load buffer is smaller than the layout
  NotApplicable,    // the chip has no such step (an RLC RAM table on an APU, a second gfx pipe, ...)
};
const char* load_error_name(LoadError error);

// The driver-wide register timeout ("usec timeout", AmdgpuCore.md) and the fixed 50 ms of the cache polls (8.6), both in 1 us steps.
inline constexpr uint64_t kUsecTimeoutUs = 100'000;
inline constexpr uint64_t kCachePollUs = 50'000;
inline constexpr uint64_t kPollStepUs = 1;

// Where the engines find a buffer: its CPU view and its GPU (MC) address.
struct GpuBuffer {
  ByteView cpu;
  uint64_t gpu = 0;
};

// --- 8.3 IMU -------------------------------------------------------------------------------------------------------------------------
inline constexpr uint32_t kImuAccessCtrl0 = 0x00FFFFFF, kImuAccessCtrl1 = 0x0000FFFF;
inline constexpr uint32_t kImuDebugScratch10 = 0x10007;   // RTAVFS, SMS repair, DFLL BTC and ClkB off
inline constexpr uint32_t kImuGfxResetReleased = 0x1F;    // HARD, EA, UTCL2, SDMA, GRBM resets all released

// The SMU message that lets the IMU power GFX up on an APU (FirmwarePspSmu.md `EnableGfxImu`). The device implements it over its SMU.
class IGfxImuPower {
 public:
  [[nodiscard]] virtual bool enable_gfx_imu() = 0;

 protected:
  constexpr IGfxImuPower() = default;
  ~IGfxImuPower() = default;
};

// IRAM then DRAM, one dword at a time, each address register set to 0 first and to the firmware version (ucode_version) after.
void imu_load(AmdNavi3xGc& gc, const ImuV1& imu);
// C2PMSG access control, and in debug mode (discrete chips, 16.5) the C2PMSG_16 and SCRATCH_10 feature switches.
void imu_setup(AmdNavi3xGc& gc, bool debug_mode);
// Clears CRESET; on an APU (`apu_power` not null) sends the power-up message; polls GFX_IMU_GFX_RESET_CTRL [4:0] for 0x1F every
// microsecond up to the usec timeout. A refused message leaves the IMU running and returns NoPowerUp.
[[nodiscard]] LoadError imu_start(AmdNavi3xGc& gc, driver::ITimeSource& time, IGfxImuPower* apu_power);
// GPA_OVERRIDE in CPC_PSP_DEBUG and CPG_PSP_DEBUG: the CP takes GPU virtual addresses (7.3 step 2, 8.4 step 5).
void set_gpa_override(AmdNavi3xGc& gc);

// --- 8.5 IMU RLC RAM table -----------------------------------------------------------------------------------------------------------
// The MC range of video memory (end inclusive), for the FB location entries.
struct VramRange {
  uint64_t start = 0, end = 0;
};
// The table of a GC version: GC 11.0.0, 11.0.2 and 11.0.3 (the discrete chips with backdoor auto-load); empty for every other.
ArrayView<const tables::RlcRamEntry> rlc_ram_table(IpVersion gc);
// The value an entry stores: AGP base 0x00FFFFFF, AGP top 0, FB base VRAM start >> 24, FB top VRAM end >> 24, else the table's value.
uint32_t rlc_ram_value(const tables::RlcRamEntry& entry, const VramRange& vram);
// RAM_INDEX = 2, each entry (ADDR_HIGH 0, ADDR_LOW = GC segment base + index | flags, DATA), the zero terminator, then RAM_VALID.
[[nodiscard]] LoadError program_rlc_ram(AmdNavi3xGc& gc, IpVersion version, const VramRange& vram);

// --- 7.3 step 3 ----------------------------------------------------------------------------------------------------------------------
// RLC_RLCS_BOOTLOAD_STATUS of the APUs (segment 1, 0x4E7E); the discrete chips use the header's 0x4E82.
inline constexpr reg::Reg kApuBootloadStatus{1, 0x4E7E};
reg::Reg bootload_status_register(const AmdNavi3xGc& gc, bool apu);
// Waits until CP_STAT reads 0 and BOOTLOAD_COMPLETE (bit 31) is set: every microsecond up to the usec timeout.
[[nodiscard]] LoadError wait_bootload(AmdNavi3xGc& gc, driver::ITimeSource& time, bool apu);

// --- 8.4 RLC backdoor auto-load ------------------------------------------------------------------------------------------------------
// One CP or MES image: the instruction image, the data image (RS64 and MES; empty for F32, whose whole payload is `ucode`), the start
// address of its header and the firmware version.
struct CpImage {
  ConstByteView ucode, data;
  uint64_t start_address = 0;
  uint32_t version = 0;
};
CpImage cp_image(const amd_fw::GfxV1& f32);
CpImage cp_image(const amd_fw::GfxV2& rs64);
CpImage cp_image(const amd_fw::MesV1& mes);

// Everything the auto-load buffer receives. An empty image is not copied (the MES KIQ pipe when there is no `_mes1.bin`).
struct AutoloadImages {
  CpArchitecture cp = CpArchitecture::kRs64;
  CpImage pfp, me, mec;
  CpImage mes_scheduler, mes_kiq;
  ConstByteView rlc_g, rlx6_iram, rlx6_dram;   // RLC payload; with header v2.2 also the LX6 IRAM and DRAM images
  ConstByteView sdma_th0, sdma_th1;            // the SDMA context and control threads
};
AutoloadImages autoload_images(CpArchitecture cp, const CpImage& pfp, const CpImage& me, const CpImage& mec, const CpImage& mes_scheduler,
                               const CpImage& mes_kiq, const RlcV2& rlc, const SdmaV2& sdma);

struct AutoloadLayout {
  amd_fw::AutoloadToc toc;
  ConstByteView toc_file;
  uint64_t bytes = 0;        // the buffer size (8.4 step 1)
  uint32_t alignment = 0;    // 64 KiB
  uint64_t offset(amd_fw::RlcAutoloadIdGc11 id) const;
  uint32_t size(amd_fw::RlcAutoloadIdGc11 id) const;
  bool has(amd_fw::RlcAutoloadIdGc11 id) const;
};
// Parses the TOC image and sizes the buffer: the sum of all entry sizes, or the end of the last entry when that is larger. BadToc when the
// TOC has no RLC_TOC or RLC_G_UCODE entry.
[[nodiscard]] LoadError plan_autoload(ConstByteView toc_file, AutoloadLayout* out);
// Copies every image to its entry (zero-filling the rest of the entry), the TOC last with the 64-bit mask of the copied ids (bit 0 and
// the TOC's own bit included) in its last 8 bytes. `loaded_ids` receives the mask. BadImage for an image larger than its entry, BadToc
// for an image whose id the TOC lacks, BufferTooSmall for a buffer smaller than the layout.
[[nodiscard]] LoadError fill_autoload(const AutoloadLayout& layout, const AutoloadImages& images, ByteView buffer, uint64_t* loaded_ids);

// The steps after the buffer is filled (8.4 steps 4 to 6, preceded by 7.3 step 1's RLC RAM table on the discrete chips that have one):
// RLC RAM table, RLC bootloader address and size, IMU load, set-up and start, GPA override, boot-load wait.
struct BackdoorStart {
  IpVersion gc;
  bool apu = false;
  VramRange vram;
  const ImuV1* imu = nullptr;          // required: the IMU loads through registers in this path
  IGfxImuPower* apu_power = nullptr;   // required on APUs
};
[[nodiscard]] LoadError start_backdoor_autoload(AmdNavi3xGc& gc, driver::ITimeSource& time, const AutoloadLayout& layout, uint64_t buffer_gpu,
                                                const BackdoorStart& start);

// --- 8.6 CP caches -------------------------------------------------------------------------------------------------------------------
enum class CpEngine : uint8_t { kPfp, kMe, kMec };

// Where an engine's images are (GPU addresses) and its start address. `stack` is the pipe 0 stack entry (RS64 data); unused for F32.
struct CpCacheTarget {
  uint64_t code = 0, stack = 0, start_address = 0;
};
struct CpCacheTargets {
  CpCacheTarget pfp, me, mec;
};
// The targets inside the auto-load buffer at `buffer_gpu` (RS64_*, RS64_*_P0_STACK, or CP_*), with the start addresses of `images`.
[[nodiscard]] LoadError autoload_cp_targets(const AutoloadLayout& layout, uint64_t buffer_gpu, const AutoloadImages& images, CpCacheTargets* out);

// RS64 ME or PFP (8.6 steps 1 to 5) for `gfx_pipes` pipes (1 or 2); RS64 MEC for the 4 compute pipes; F32 for any engine.
[[nodiscard]] LoadError setup_rs64_gfx_cache(AmdNavi3xGc& gc, driver::ITimeSource& time, CpEngine engine, const CpCacheTarget& target,
                                             uint32_t gfx_pipes);
[[nodiscard]] LoadError setup_rs64_mec_cache(AmdNavi3xGc& gc, driver::ITimeSource& time, const CpCacheTarget& target);
[[nodiscard]] LoadError setup_f32_cache(AmdNavi3xGc& gc, driver::ITimeSource& time, CpEngine engine, uint64_t code);
// The whole of 8.6 in its order: ME, PFP, MEC.
[[nodiscard]] LoadError setup_cp_caches(AmdNavi3xGc& gc, driver::ITimeSource& time, CpArchitecture cp, const CpCacheTargets& targets,
                                        uint32_t gfx_pipes);

// --- 8.7 RS64 --------------------------------------------------------------------------------------------------------------------------
inline constexpr uint32_t kMecPipes = 4, kMaxGfxPipes = 2;
// The program-counter pair of a start address: low = (hi << 30) | (lo >> 2), high = hi >> 2 (that is, the address >> 2).
struct ProgramCounter {
  uint32_t low = 0, high = 0;
};
constexpr ProgramCounter program_counter(uint64_t start_address) {
  const uint32_t lo = static_cast<uint32_t>(start_address), hi = static_cast<uint32_t>(start_address >> 32);
  return ProgramCounter{(hi << 30) | (lo >> 2), hi >> 2};
}
// Load types other than PSP with RS64 files: CP_GFX_CNTL.ENGINE_SEL = 1, CP_MEC_ISA_CNTL.ISA_MODE = 1.
void select_rs64(AmdNavi3xGc& gc);
// PSP load with RS64, and after a direct load: the PFP, ME and MEC program counters and their reset pulses (8.7 steps 1 to 4).
void start_rs64(AmdNavi3xGc& gc, uint64_t pfp_start, uint64_t me_start, uint64_t mec_start);
// Run or halt the gfx engine (F32: PFP_HALT / ME_HALT; RS64: also the pipe disables, with the pipe resets cleared). After un-halting the
// gfx engine wait 50 microseconds.
void run_gfx(AmdNavi3xGc& gc, driver::ITimeSource& time, CpArchitecture cp, bool run);
// Run or halt the compute engine (F32: CP_MEC_CNTL MEC_ME1/ME2 halt; RS64: CP_MEC_RS64_CNTL resets, actives and MEC_HALT).
void run_compute(AmdNavi3xGc& gc, CpArchitecture cp, bool run);

// --- 8.8 direct load -------------------------------------------------------------------------------------------------------------------
// Copies `image` to the start of `buffer` and zero-fills the rest. BadImage when it does not fit.
[[nodiscard]] LoadError place_image(ConstByteView image, ByteView buffer);
// F32: the instruction cache at `code` (a page-aligned copy of the whole payload) with the F32 sequence of 8.6, then the jump table
// through CP_HYP_PFP_UCODE / CP_HYP_ME_UCODE / CP_MEC_ME1_UCODE: address 0, the dwords, address = version.
[[nodiscard]] LoadError direct_load_f32(AmdNavi3xGc& gc, driver::ITimeSource& time, CpEngine engine, uint64_t code, ConstByteView jump_table,
                                        uint32_t version);
// MES pipe `pipe` (0 or 1), with (ME 3, pipe) selected: instruction base and bound, data base and bound, then the cache invalidate and
// prime writes. The pipe must be halted (7.5 "disable") first.
inline constexpr uint32_t kMesInstructionBound = 0x1FFFFF, kMesDataBound = 0x7FFFF;
[[nodiscard]] LoadError direct_load_mes(AmdNavi3xGc& gc, uint32_t pipe, uint64_t code, uint64_t data);
// RLC: RLC G through RLC_GPM_UCODE (load start 0x2000); v2.2 IRAM and DRAM through RLC_LX6_IRAM / _DRAM and the LX6 core enabled;
// v2.3 RLCP through RLC_PACE_UCODE and RLCV through RLC_GPU_IOV_UCODE, each with its thread enabled. Each image: address register = start,
// the dwords, address register = the RLC firmware version.
inline constexpr uint32_t kRlcGpmLoadStart = 0x2000;
void direct_load_rlc(AmdNavi3xGc& gc, const RlcV2& rlc);
// SDMA (10.7 step 1): halt every instance, then the broadcast registers: address 0 and the context thread, address 0x8000 and the control
// thread. The instances stay halted (10.7 step 2 un-halts them). `instances` is 1 or 2.
inline constexpr uint32_t kSdmaControlThreadAddress = 0x8000, kMaxSdmaInstances = 2;
// SDMA instance n's register in the HYP_DEC window (segment 1, 0x5880 to 0x589A): + 0x20 x n; elsewhere + 0x600 x n (5).
reg::Reg sdma_register(reg::Reg instance0, uint32_t instance);
[[nodiscard]] LoadError direct_load_sdma(AmdNavi3xGc& gc, const SdmaV2& sdma, uint32_t instances);

}  // namespace hardware::amd_navi3x
