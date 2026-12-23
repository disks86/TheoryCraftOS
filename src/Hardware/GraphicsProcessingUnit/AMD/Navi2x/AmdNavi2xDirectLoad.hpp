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

// Direct firmware loading on GC 10.3 (docs/Hardware/AMD/Navi2x.md 7.3 step 3; Navi1x.md 7.3 step 2, 7.6, 7.8 and 10.8 at the GFX10.3
// register locations), the path the driver takes without the PSP (a load-type option or bring-up; every production GFX10.3 chip uses
// the PSP, AmdNavi2xPsp):
//   - GPA mode off (GPA_OVERRIDE in CPC_PSP_DEBUG and CPG_PSP_DEBUG), only once the SMU runs, so the command processor fetches microcode
//     through GPU virtual addresses;
//   - the RLC microcode through RLC_GPM_UCODE_ADDR / _DATA with clock and power gating off, between two programmings of the clear-state
//     buffer pointer;
//   - PFP, CE, ME and MEC: the image in a 4 KiB-aligned VRAM buffer, the engine's instruction cache invalidated and pointed at it, and the
//     jump table streamed through the engine's microcode port;
//   - SDMA 5.2 per instance: halt, the image through SDMA0_UCODE_ADDR / _DATA (the hypervisor block of 5.2, 0x20 dwords per instance).
// The instruction-cache buffers are owned here and given back in the destructor or when the engine is loaded again.
//
// One loader serves the single init path of one device; it is not shared between threads.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xGfx.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xIdentify.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xSmu.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::amd_navi2x {

enum class DirectLoadStatus : uint8_t {
  kOk,
  kSmuNotRunning,   // 7.3 step 3: GPA mode stays on until the SMU runs (nothing written)
  kBadImage,        // an image that is empty, not a whole number of dwords, or a file that does not parse
  kNoMemory,        // the instruction-cache buffer could not be allocated
  kTimeout,         // INVALIDATE_CACHE_COMPLETE did not come within 50 ms
  kDeviceLost,      // the register read all-ones while waiting
  kBadArgument,     // an SDMA instance the chip does not have, a clear-state buffer the RLC cannot take
};
const char* direct_load_status_name(DirectLoadStatus status);

// The engines whose microcode goes through an instruction cache (Navi1x.md 7.8).
enum class CpEngine : uint8_t { kPfp, kCe, kMe, kMec };
inline constexpr uint32_t kCpEngines = 4;

inline constexpr uint32_t kRlcGpmLoadAddress = 0x2000;   // Navi1x.md 7.6 step 3
inline constexpr uint32_t kIcInvalidatePolls = 50'000;   // 1 us apart: the 50 ms limit of Navi1x.md 7.8 step 2
inline constexpr uint32_t kIcBufferAlignment = 4096;

class AmdNavi2xDirectLoad {
 public:
  AmdNavi2xDirectLoad(AmdNavi2xGfx& gfx, const Navi2xIdentity& id, IFwMemory& memory) : gfx_(gfx), id_(id), memory_(memory) {}
  ~AmdNavi2xDirectLoad();
  AmdNavi2xDirectLoad(const AmdNavi2xDirectLoad&) = delete;
  AmdNavi2xDirectLoad& operator=(const AmdNavi2xDirectLoad&) = delete;

  // 7.3 step 3: GPA_OVERRIDE set (read-modify-write, mask 0x8) in CPC_PSP_DEBUG and then CPG_PSP_DEBUG. `smu_running` is the caller's
  // AmdNavi2xSmu::pmfw_running() after the SMU image was loaded; while it is false nothing is written.
  [[nodiscard]] DirectLoadStatus disable_gpa_mode(bool smu_running);

  // Navi1x.md 7.6 (direct): the CSB pointer; the RLC stopped with RLC_CGCG_CGLS_CTRL = 0 and RLC_PG_CNTL = 0; the microcode at 0x2000;
  // RLC_GPM_UCODE_ADDR = the version; the CSB pointer again, the SPM VMID, the RLC started.
  [[nodiscard]] DirectLoadStatus load_rlc(ConstByteView microcode, uint32_t version, uint64_t csb_gpu_address, uint32_t csb_bytes,
                                          bool gfxoff_used);
  // The RLC from its file (header v2.x, the payload is the microcode).
  [[nodiscard]] DirectLoadStatus load_rlc_file(ConstByteView file, uint64_t csb_gpu_address, uint32_t csb_bytes, bool gfxoff_used);

  // Navi1x.md 7.8 (direct), one engine. The caller has halted the engine (halt_graphics / halt_compute of AmdNavi2xGfx; load_graphics and
  // load_compute below do it). `code` is the payload copied into the cache buffer; `jump_table` the jt_size dwords streamed to the port.
  [[nodiscard]] DirectLoadStatus load_cp(CpEngine engine, ConstByteView code, ConstByteView jump_table, uint32_t version);
  // A gfx v1.0 file for an engine.
  [[nodiscard]] DirectLoadStatus load_cp_file(CpEngine engine, ConstByteView file);
  // The graphics engines: halt PFP, CE and ME, then load each file in that order.
  [[nodiscard]] DirectLoadStatus load_graphics(ConstByteView pfp, ConstByteView ce, ConstByteView me);
  // The compute engine: halt both MECs, then load the MEC file (MEC2 runs the same image, 8).
  [[nodiscard]] DirectLoadStatus load_compute(ConstByteView mec);

  // Navi1x.md 10.8 (direct): SDMA0_F32_CNTL.HALT = 1, SDMA0_UCODE_ADDR = 0, the image dwords to SDMA0_UCODE_DATA, ADDR = the version, for
  // one instance. The file form takes the common header's payload and version.
  [[nodiscard]] DirectLoadStatus load_sdma(uint32_t instance, ConstByteView image, uint32_t version);
  [[nodiscard]] DirectLoadStatus load_sdma_file(uint32_t instance, ConstByteView file);

  // The instruction-cache buffer of an engine (empty before its load).
  const amd_fw::GpuBuffer& cache_buffer(CpEngine engine) const { return buffers_[static_cast<uint32_t>(engine)]; }

 private:
  void stream(uint32_t data_word, ConstByteView dwords);

  AmdNavi2xGfx& gfx_;
  const Navi2xIdentity& id_;
  IFwMemory& memory_;
  amd_fw::GpuBuffer buffers_[kCpEngines];
};

}  // namespace hardware::amd_navi2x
