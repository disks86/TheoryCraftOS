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

// The GPU_CONTROL block of a Mali CSF GPU (docs/Hardware/Arm/MaliValhallCsf.md 5.1, 6, 7.2, 7.3, 7.6, 15.5): soft reset, L2 power on and off on
// v10..v13, host cache flushes, the GPU interrupt bits, faults and the live counters. v14 resets and powers through MaliCsfPwr instead.
//
//   MaliCsfGpuControl control(gpu, time, id);
//   if (control.soft_reset() != Status::Ok) ...                  // 7.2
//   L2Config config; config.coherency = protocol;               // MaliCsfGpuId choose_coherency()
//   if (control.l2_power_on(config) != Status::Ok) ...            // 7.3
//   if (control.flush_caches(kFlushCleanInvalidate, kFlushCleanInvalidate, kFlushNone) != Status::Ok) ...   // 15.5
//
// Completion bits (RESET_COMPLETED, CLEAN_CACHES_COMPLETED, FLUSH_PA_RANGE_COMPLETED) are waited for by polling GPU_IRQ_RAWSTAT, so the sequences work
// without interrupt delivery. When the `gpu` interrupt routine clears those bits first, it hands them over with note_interrupt_bits(), and a wait
// counts a noted bit as seen: the two paths cannot lose a completion between them.
//
// Locking: flush_caches() and flush_pa_range() take the flush mutex (one flush at a time, 15.5). The other sequences are serialized by the owner
// (the device's reset and power paths). note_interrupt_bits() is an atomic OR: safe from the interrupt thread at any time.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallCsf/MaliCsfGpuId.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallCsf/MaliCsfStatus.hpp"
#include "Kernel/Sync.hpp"

namespace hardware::mali_csf {

// Cache modes of GPU_CMD FLUSH_CACHES (5.1) and of FLUSH_PA_RANGE.
inline constexpr uint32_t kFlushNone = 0, kFlushClean = 1, kFlushInvalidate = 2, kFlushCleanInvalidate = 3;

// GPU_CMD values (5.1): command | payload << 8.
constexpr uint32_t gpu_command(uint32_t command, uint32_t payload) { return command | payload << 8; }
constexpr uint32_t flush_caches_command(uint32_t l2, uint32_t lsc, uint32_t other) { return gpu_command(4, (l2 & 0xF) | (lsc & 0xF) << 4 | (other & 0xF) << 8); }
inline constexpr uint32_t kGpuCmdSoftReset = gpu_command(1, 1);
inline constexpr uint32_t kGpuCmdHardReset = gpu_command(1, 2);
inline constexpr uint32_t kFlushL2LscCleanInvalidate = flush_caches_command(kFlushCleanInvalidate, kFlushCleanInvalidate, kFlushNone);
inline constexpr uint32_t kFlushL2LscClean = flush_caches_command(kFlushClean, kFlushClean, kFlushNone);
static_assert(kGpuCmdSoftReset == 0x101 && kFlushL2LscCleanInvalidate == 0x3304 && kFlushL2LscClean == 0x1104);
// FLUSH_PA_RANGE payload (v12+): [1:0] mode, bit 4 other caches, bit 5 LSC, bit 6 L2.
constexpr uint32_t flush_pa_range_command(uint32_t mode, bool l2, bool lsc, bool other) {
  return gpu_command(8, (mode & 3) | uint32_t{other} << 4 | uint32_t{lsc} << 5 | uint32_t{l2} << 6);
}
static_assert(flush_pa_range_command(kFlushCleanInvalidate, true, true, false) == 0x6308);

// The interrupt bits the unit unmasks (7.1 step 6).
inline constexpr uint32_t kGpuIrqEnabled = (1u << 0) | (1u << 1) | (1u << 8) | (1u << 17);

// The timeouts of the document (7.2, 7.3, 7.6, 15.5) and the poll intervals the unit uses for waits the document makes interrupt waits.
inline constexpr uint64_t kResetTimeoutUs = 100'000, kResetPollUs = 100;
inline constexpr uint64_t kL2TimeoutUs = 20'000, kL2PollUs = 100;
inline constexpr uint64_t kFlushTimeoutUs = 100'000, kFlushPollUs = 10;

struct L2Config {
  uint32_t coherency = 31;          // COHERENCY_ENABLE: 0 ACE-Lite or 31 none (choose_coherency)
  bool asn_hash = false;            // the SoC requires ASN_HASH (MediaTek MT8196: {0xB, 0xE, 0x0}, section 16)
  uint32_t asn_hash_values[3] = {};
};

// GPU_FAULTSTATUS decoded (5.1).
struct GpuFault {
  uint8_t exception = 0;            // 5.7
  uint8_t access = 0;               // [9:8]
  bool address_valid = false;       // [10]
  bool jasid_valid = false;         // [11]
  uint8_t jasid = 0;                // [15:12]
  uint16_t source = 0;              // [31:16]
  uint64_t address = 0;
};
constexpr GpuFault decode_gpu_fault(uint32_t status, uint64_t address) {
  GpuFault f;
  f.exception = static_cast<uint8_t>(status);
  f.access = static_cast<uint8_t>((status >> 8) & 3);
  f.address_valid = (status >> 10) & 1;
  f.jasid_valid = (status >> 11) & 1;
  f.jasid = static_cast<uint8_t>((status >> 12) & 0xF);
  f.source = static_cast<uint16_t>(status >> 16);
  f.address = address;
  return f;
}
// The name of an exception code (5.7); "unknown" for a code no source names.
const char* exception_name(uint8_t code);

class MaliCsfGpuControl {
 public:
  MaliCsfGpuControl(driver::IRegisterSpace& gpu, driver::ITimeSource& time, const GpuId& id) : gpu_(gpu), time_(time), id_(id) {}
  MaliCsfGpuControl(const MaliCsfGpuControl&) = delete;
  MaliCsfGpuControl& operator=(const MaliCsfGpuControl&) = delete;

  driver::IRegisterSpace& registers() { return gpu_; }
  const GpuId& id() const { return id_; }

  // 64-bit registers as two 32-bit accesses, LO then HI (6).
  uint64_t read64(uint32_t offset) { return gpu_.read64_split(offset); }
  void write64(uint32_t offset, uint64_t value) { gpu_.write64_split(offset, value); }
  // A live counter (CYCLE_COUNT, TIMESTAMP): HI, LO, HI, again while the two HI values differ (6). Gives up after 8 tries (a counter cannot carry into
  // its high half that often unless the block is dead) and returns the last pair.
  uint64_t read_counter(uint32_t offset);

  // Clears and unmasks the four interrupt bits of 7.1 step 6; mask_interrupts() writes MASK = 0 (suspend, 14).
  void enable_interrupts();
  void mask_interrupts();

  // 7.2: clear RESET_COMPLETED, GPU_CMD = 0x101, wait (100 ms) for RAWSTAT bit 8, clear it. Timeout: the GPU is unusable. NotResponding: RAWSTAT
  // reads all-ones (the block lost power); so do the flushes.
  [[nodiscard]] Status soft_reset();
  // 7.3 (v10..v13). Unsupported on other families. ASN hash on arch < 11 is not supported by the hardware: the step is skipped (asn_hash_skipped()
  // then says so) and the L2 is powered without it, as panthor does. Timeout: PWRTRANS did not settle or READY did not reach L2_PRESENT in 20 ms.
  [[nodiscard]] Status l2_power_on(const L2Config& config);
  bool asn_hash_skipped() const { return asn_hash_skipped_; }
  // 7.6 (v10..v13): wait for PWRTRANS, L2_PWROFF = L2_PRESENT, wait for PWRTRANS and READY to read 0 (20 ms each).
  [[nodiscard]] Status l2_power_off();
  // The L2_PRESENT mask the power sequences use (read once by l2_power_on/off).
  uint64_t l2_present();

  // 15.5: GPU_CMD = 4 | modes << 8, wait (100 ms) for CLEAN_CACHES_COMPLETED with the RAWSTAT re-check. One flush at a time.
  [[nodiscard]] Status flush_caches(uint32_t l2, uint32_t lsc, uint32_t other);
  // v12+ (5.1): flush the physical range [first, last] (inclusive). Unsupported before v12; InvalidArgument if last < first.
  [[nodiscard]] Status flush_pa_range(uint64_t first, uint64_t last, uint32_t mode, bool l2, bool lsc, bool other);

  // GPU_FAULTSTATUS and GPU_FAULTADDRESS (a FAULT interrupt).
  GpuFault read_fault();
  // From the interrupt thread: completion bits it cleared from RAWSTAT before a waiter saw them.
  void note_interrupt_bits(uint32_t bits) { __atomic_fetch_or(&noted_, bits, __ATOMIC_ACQ_REL); }

 private:
  // Clears `bit` in RAWSTAT and in the noted bits (before the command that sets it).
  void clear_completion(uint32_t bit);
  // Waits for `bit` in RAWSTAT or the noted bits; clears it when seen. NotResponding when RAWSTAT reads all-ones (no power).
  [[nodiscard]] Status wait_completion(uint32_t bit, uint64_t timeout_us, uint64_t interval_us);
  [[nodiscard]] bool wait_l2(uint64_t mask, bool ready_target_on, uint64_t present);

  driver::IRegisterSpace& gpu_;
  driver::ITimeSource& time_;
  GpuId id_;
  bool asn_hash_skipped_ = false;
  uint32_t noted_ = 0;
  kernel::Mutex flush_mutex_;
};

}  // namespace hardware::mali_csf
