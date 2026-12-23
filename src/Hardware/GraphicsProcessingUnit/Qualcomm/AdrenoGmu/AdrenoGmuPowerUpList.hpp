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

// The power-up register list (docs/Hardware/Qualcomm/AdrenoGmu.md section 9.3, lists in AdrenoGmu.Tables.md section 4): the 8 KiB privileged
// buffer from which the CP restores, after IFPC and after a preemption, the registers that do not survive them. Passed to the CP in CP_ME_INIT
// (section 10.13, build_cp_me_init with the buffer's address).
//
// Layout: gpu_req, cpu_req, turn (Peterson's two-party lock between the CP and the host), a length word, then the entries. A7xx and A8xx:
// the IFPC-only pairs, the IFPC-and-preemption pairs, then the dynamic triples (aperture, register, value), whose tail holds the perf-counter
// selects the host adds while the GPU runs, with RBBM_PERFCTR_CNTL = 1 always last.
//
// A6xx: the buffer is allocated (as Linux does) but not filled and not passed: the document gives KGSL's A6xx layout but not its A6xx register
// lists, so fill() reports Unsupported there and CP_ME_INIT keeps Linux's A6xx form (open gap in the status file).
//
// The shared words are accessed with one atomic 32-bit load or store each, cleaned to memory / invalidated around the accesses. Edits made while
// the CP may read the list (perf counters) take the Peterson lock; fill() runs before CP init, when the CP does not look at the list. Not
// otherwise locked: the GMU instance serializes the calls.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuCatalog.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuRegisterMap.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuSecureWorld.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::adreno_gmu {

// RBBM_PERFCTR_CNTL (A7xx 0x500, A8xx 0x460; AdrenoGmu.Tables.md section 4, where the A8xx 0x500 is RBBM_SLICE_PERFCTR_CNTL).
inline constexpr uint32_t kRbbmPerfctrCntlA7xx = 0x500, kRbbmPerfctrCntlA8xx = 0x460;
uint32_t rbbm_perfctr_cntl(const ChipInfo& chip);

class AdrenoGmuPowerUpList {
 public:
  static constexpr uint32_t kBufferBytes = 2 * 4096;
  static constexpr uint32_t kHeaderDwords = 4;
  static constexpr uint32_t kCapacityDwords = kBufferBytes / 4 - kHeaderDwords;
  enum HeaderWord : uint32_t { kGpuReq = 0, kCpuReq = 1, kTurn = 2, kLengths = 3 };
  // KGSL gives the host 1 s to win the lock.
  static constexpr uint64_t kLockTimeoutUs = 1'000'000;
  static constexpr uint64_t kLockPollUs = 10;

  enum class Status : uint8_t {
    Ok,
    NoMemory,       // the buffer could not be allocated
    NotAllocated,   // fill() or an edit before allocate()
    Unsupported,    // A6xx (see above), or an edit on a chip without the list
    BadInput,       // an A8xx fill without an enabled slice
    TooLarge,       // the chip's lists do not fit the length fields (8, 8 and 16 bits) or the buffer
    NotFilled,      // a perf-counter edit before fill()
    Full,           // no room for another perf-counter triple
    Busy,           // the CP held the lock for the whole second
    NotFound,       // remove_perfcounter of a select that is not listed
    Corrupt,        // the length word in the buffer disagrees with what this object wrote
  };

  // 8 KiB, GPU-privileged. Every generation (Linux allocates it on A6xx too). Zeroed.
  [[nodiscard]] Status allocate(IAdrenoGmuGpuMemory& memory);
  void release(IAdrenoGmuGpuMemory& memory);
  bool allocated() const { return buffer_.gpu_address != 0; }
  uint64_t gpu_address() const { return buffer_.gpu_address; }

  // Section 9.3 "When", the first time after boot (later calls do nothing and return Ok): zero the lock words, write every listed register's
  // current value next to its offset, the dynamic entries pipe by pipe (A7xx BR then BV; A8xx every pipe from BR to DDE_BV) through
  // CP_APERTURE_CNTL_HOST (A8xx on the first slice of `slice_mask`), the aperture cleared at the end. GX must be on (the OOB GPU request held).
  [[nodiscard]] Status fill(AdrenoGmuRegisterMap& map, const ChipInfo& chip, uint32_t slice_mask = 0);
  bool filled() const { return filled_; }

  // KGSL's perf-counter edits of the dynamic list, under the lock. set: replaces the value of the (aperture, select) triple or adds one in front
  // of the RBBM_PERFCTR_CNTL triple; the first one also appends that triple and writes RBBM_PERFCTR_CNTL = 1. `write_register` also programs
  // `select` = `countable` now. remove: drops the triple keeping the order; when only RBBM_PERFCTR_CNTL is left it goes too and the register is
  // written 0. `aperture` is the CP_APERTURE_CNTL_HOST value of the pipe (aperture_value()), 0 for registers outside any pipe.
  [[nodiscard]] Status set_perfcounter(AdrenoGmuRegisterMap& map, driver::ITimeSource& time, uint32_t aperture, uint32_t select, uint32_t countable,
                                       bool write_register);
  [[nodiscard]] Status remove_perfcounter(AdrenoGmuRegisterMap& map, driver::ITimeSource& time, uint32_t aperture, uint32_t select);
  // After the GPU powered up from slumber (the CP restores only across IFPC): RBBM_PERFCTR_CNTL = 1 when perf counters are listed. True if written.
  bool restore_perfctr_cntl(AdrenoGmuRegisterMap& map) const;
  uint32_t perfcounters() const { return perfcounters_; }

  // Peterson's lock from the host side (section 9.3): cpu_req = 1, barrier, turn = 0, full barrier, then wait while gpu_req != 0 and turn == 0,
  // polling every 10 us for at most 1 s. On a timeout the request is withdrawn (unlock) and false is returned.
  [[nodiscard]] bool lock(driver::ITimeSource& time);
  void unlock();

  // What the buffer says now (tests, snapshots).
  uint32_t word(uint32_t index) const;   // dword `index` of the buffer, 0 past its end
  uint32_t ifpc_count() const { return word(kLengths) & 0xff; }
  uint32_t preemption_count() const { return (word(kLengths) >> 8) & 0xff; }
  uint32_t dynamic_count() const { return word(kLengths) >> 16; }
  uint32_t static_dynamic_count() const { return static_dynamic_; }

 private:
  uint32_t load(uint32_t index) const;
  void store(uint32_t index, uint32_t value);
  uint32_t dynamic_start() const { return kHeaderDwords + static_pairs_ * 2; }
  [[nodiscard]] Status check_lengths() const;
  void set_dynamic_count(uint32_t count);

  GpuBuffer buffer_{};
  const ChipInfo* chip_ = nullptr;
  bool filled_ = false;
  uint32_t static_pairs_ = 0;     // IFPC-only plus IFPC-and-preemption pairs
  uint32_t static_dynamic_ = 0;   // dynamic triples from the catalog
  uint32_t perfcounters_ = 0;     // perf-counter triples, RBBM_PERFCTR_CNTL not counted
};

}  // namespace hardware::adreno_gmu
