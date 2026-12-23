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

// The firmware and power parts of GPU hardware init (docs/Hardware/Qualcomm/AdrenoGmu.md section 7.5, with 8.2 and 8.6), in the order the
// family unit calls them around its own init:
//
//   begin_gpu_init()        steps 1-3: OOB GPU request, GBIF halts cleared, secure-video registers, the A619 "holi" SPTPRAC
//   set_clock_gating()      step 4 (AdrenoGmuPower; on A8xx at the very end instead)
//   setup_busy_counter()    step 5
//   AdrenoGmuSqe::start()   step 6: SQE (and A8xx AQE) image bases, CP_SQE_CNTL = 1; load() once per boot uploads the images
//   (power-up list, CP init: the family unit with AdrenoGmu's builders)
//   AdrenoGmuZap            step 9: CP_SET_SECURE_MODE(0) when a zap shader runs, else RBBM_SECVID_TRUST_CNTL = 0
//   end_gpu_init()          step 10: OOB GPU and legacy BOOT_SLUMBER released, the perf-counter request for system profiling
//
// Not locked: the GMU instance runs init from its resume path only.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuCatalog.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuFirmware.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuHfiChannel.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuMessages.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuRegisterMap.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuSecureWorld.hpp"

namespace hardware::adreno_gmu {

// ------------------------------------------------------------------------------------------------------------------------------ steps 1-3, 5

struct GpuInitBeginReport {
  OobStatus oob = OobStatus::Ok;   // the GPU OOB request (a failure aborts init)
  bool sptprac_enabled = false;    // the A619 "holi" turned SPTPRAC on
  bool sptprac_failed = false;     // and it did not report on (Linux logs it and goes on)
  bool ok() const { return oob == OobStatus::Ok; }
};
// Steps 1-3. `oob` may be null on wrapper chips (they take no OOB). On an OOB failure nothing else is touched.
[[nodiscard]] GpuInitBeginReport begin_gpu_init(AdrenoGmuRegisterMap& map, const ChipInfo& chip, PowerControl power, AdrenoGmuOob* oob,
                                                driver::ITimeSource& time);

// Step 5: GPU_CX_BUSY_MASK = 0xff000000, countable 0x20 on power counter select 0 (SELECT_XOCLK_0 on A8xx), A7xx and A8xx countable 4 (IFPC
// events) on select 1, then POWER_COUNTER_ENABLE = 1.
inline constexpr uint32_t kCxBusyMask = 0xff000000u;
inline constexpr uint32_t kBusyCountable = 0x20, kIfpcCountable = 0x4;
void setup_busy_counter(AdrenoGmuRegisterMap& map, const ChipInfo& chip);

// ------------------------------------------------------------------------------------------------------------------------------ step 6: SQE

inline constexpr uint32_t kSqeStart = 1, kSqeHalt = 3;

class AdrenoGmuSqe {
 public:
  enum class Status : uint8_t {
    Ok,
    BadImage,    // the file is not a SQE image (parse_sqe failed)
    TooOld,      // the version check of section 8.2 refused it (or the image is not for the chip)
    NoMemory,    // the read-only GPU buffer could not be allocated
    NotLoaded,   // start() before load()
  };
  // Once per boot: parses and checks `sqe` (and `aqe` on A8xx; empty: none), allocates a read-only GPU buffer of `file size - 4` bytes for each
  // and copies the file from byte 4 into it. On a failure nothing stays allocated.
  [[nodiscard]] Status load(IAdrenoGmuGpuMemory& memory, const ChipInfo& chip, ConstByteView sqe, ConstByteView aqe);
  // Step 6: CP_SQE_INSTR_BASE (64-bit) = the SQE buffer, on A8xx with an AQE image and `rings > 1` also CP_AQE_INSTR_BASE_0, then CP_SQE_CNTL = 1.
  [[nodiscard]] Status start(AdrenoGmuRegisterMap& map, uint32_t rings);
  // CP_SQE_CNTL = 3 (before a crash dump, or recovery when GX is on, section 15.11).
  static void halt(AdrenoGmuRegisterMap& map) { map.gpu_write(map.set().cp_sqe_cntl, kSqeHalt); }
  void release(IAdrenoGmuGpuMemory& memory);

  bool loaded() const { return loaded_; }
  bool has_aqe() const { return aqe_.gpu_address != 0; }
  // The AQE is used (section 17, MSM_PARAM_AQE): loaded and more than one ring.
  bool aqe_in_use(uint32_t rings) const { return has_aqe() && rings > 1; }
  const SqeImage& image() const { return image_; }
  bool supports_where_am_i() const { return where_am_i_; }
  uint64_t sqe_address() const { return sqe_.gpu_address; }
  uint64_t aqe_address() const { return aqe_.gpu_address; }

 private:
  [[nodiscard]] static bool upload(IAdrenoGmuGpuMemory& memory, ConstByteView bytes, GpuBuffer* out);
  const ChipInfo* chip_ = nullptr;
  SqeImage image_{};
  GpuBuffer sqe_{}, aqe_{};
  bool loaded_ = false, where_am_i_ = false;
};

// ------------------------------------------------------------------------------------------------------------------------------ step 9: zap

// What the GPU node's device tree says about the zap shader (section 4.2, 8.6).
struct ZapNode {
  bool has_child = false;          // a `zap-shader` child exists
  bool has_memory_region = false;  // it has a `memory-region`
  StringView firmware_name;        // its `firmware-name`, empty if absent
};

class AdrenoGmuZap {
 public:
  enum class State : uint8_t {
    Unknown,   // not decided yet (deferred, or prepare() not called)
    Loaded,    // the zap shader runs: CP_SET_SECURE_MODE(0) at every init
    None,      // no zap shader: the host writes RBBM_SECVID_TRUST_CNTL = 0
    Failed,    // a fatal error: GPU init cannot leave secure mode
  };
  enum class Result : uint8_t { Ready, Defer, Fatal };
  // Section 8.6 "Loading", once per system boot (later calls return the decision already taken). `secure` may be null (no secure world: no zap).
  [[nodiscard]] Result prepare(IAdrenoGmuSecureWorld* secure, const ChipInfo& chip, const ZapNode& node);
  State state() const { return state_; }
  SecureStatus last_status() const { return last_; }

  enum class Action : uint8_t {
    EmitSecureMode,   // the family unit emits CP_SET_SECURE_MODE (payload below) on ring 0, flushes and waits for idle; a failure aborts init
    Done,             // RBBM_SECVID_TRUST_CNTL was written 0
    Abort,            // no decision, or a fatal one: abort init
  };
  // Every GPU init after CP init: also asks the secure world (when present) for the context-bank-0 aperture; its failure is only counted.
  [[nodiscard]] Action secure_mode(AdrenoGmuRegisterMap& map, IAdrenoGmuSecureWorld* secure);
  uint32_t aperture_failures() const { return aperture_failures_; }

 private:
  State state_ = State::Unknown;
  SecureStatus last_ = SecureStatus::Ok;
  uint32_t aperture_failures_ = 0;
};

// The CP_SET_SECURE_MODE payload: one dword, 0 (leave secure mode). The family unit wraps it in its type-7 packet.
void build_cp_set_secure_mode(CpPayload* out);

// ------------------------------------------------------------------------------------------------------------------------------ step 10

struct GpuInitEndInput {
  bool boot_slumber_held = false;    // legacy: the BOOT_SLUMBER request of firmware start (GmuStartReport::boot_slumber_held)
  bool system_profiling = false;     // MSM_PARAM_SYSPROF 1 or 2 in some context (or, on A8xx, an open perf-counter stream)
};
struct GpuInitEndReport {
  OobStatus gpu = OobStatus::Ok, boot_slumber = OobStatus::Ok, perf_counter = OobStatus::Ok;
  bool ok() const { return gpu == OobStatus::Ok && boot_slumber == OobStatus::Ok && perf_counter == OobStatus::Ok; }
};
// Step 10 for GMU chips (wrapper chips stop before it: nothing is done for them). The perf-counter request is taken once when profiling is on
// and nobody holds it yet (slumber dropped it, section 15.5 step 2); the GMU instance releases it when the last profiling context goes.
[[nodiscard]] GpuInitEndReport end_gpu_init(PowerControl power, AdrenoGmuOob& oob, const GpuInitEndInput& input);

}  // namespace hardware::adreno_gmu
