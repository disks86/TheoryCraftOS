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

// SMMU fault reports of the A8xx GPU (docs/Hardware/Qualcomm/AdrenoA8xx.md section 9, "SMMU fault reports"; the context-bank mechanics and
// Linux's stall policy are AdrenoCommandStream's, docs/Hardware/Qualcomm/AdrenoCommandStream.md section 15.4).
//
// - decode_fault_source(): the A8xx block table (FSYNR1 bits 7:0: 0 CP ... 9 UCHE_HPAC) and the client lists behind blocks 3 (the seventeen
//   BR_/BV_ clients and STCHE) and 8 (the three LPAC clients), from UCHE_CLIENT_PF bits 6:0.
// - AdrenoA8xxFaultHandler: the thread half of a GPU context-bank fault. It reads the bank's fault registers (AdrenoCsContextBank::capture_fault,
//   lock-free), then UCHE_CLIENT_PF and CP_SCRATCH_GLOBAL[0..3] through the global view of the aperture, decodes the block, applies the stall
//   policy (stall off for 500 ms after a fault; a crash dump only for a stalled fault while none is pending) and either terminates the stalled
//   transaction at once or keeps it stalled for the crash dump (dump_taken() terminates it then). A fault that is not stalled has its FSR bits
//   cleared. Faults are counted for MSM_PARAM_FAULTS.
//
// The fast routine for the SMMU's context interrupt line is fault_pending(): one FSR read, no lock. The handler itself must run in a thread: the
// aperture lock and the bank's register sequences may sleep.
//
// Locking: handle(), dump_taken() and on_submit() are serialized by the device (its submission lock or its deferred work); fault_count() is atomic.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA8xx/AdrenoA8xxAperture.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoCommandStream/AdrenoCsSmmu.hpp"

namespace hardware::adreno_a8xx {

// Section 9: the block IDs in FSYNR1 bits 7:0.
enum class FaultBlock : uint8_t {
  Cp = 0,
  Uche = 1,
  UcheLpac = 2,
  BrBvClient = 3,   // refined by UCHE_CLIENT_PF
  Ccu = 4,
  FlagCache = 5,
  Prefetch = 6,
  Gmu = 7,
  LpacClient = 8,   // refined by UCHE_CLIENT_PF
  UcheHpac = 9,
  Unknown = 0xff,   // an ID the table does not list
};
inline constexpr uint32_t kFaultBlockCount = 10;
const char* fault_block_name(FaultBlock block);

// Section 9: the clients of block 3, indexed by UCHE_CLIENT_PF bits 6:0 (0 BR_VFD ... 15 BV_TP, 16 STCHE).
inline constexpr uint32_t kBrBvClientCount = 17;
// The name of block-3 client `client`; nullptr past the list.
const char* br_bv_client_name(uint8_t client);
// The name of block-8 client `client` (1 SP_LPAC, 4 HLSQ_LPAC, 7 TP_LPAC); nullptr for the other values.
const char* lpac_client_name(uint8_t client);

struct FaultSource {
  FaultBlock block = FaultBlock::Unknown;
  uint8_t block_id = 0;          // FSYNR1 bits 7:0 as read
  uint8_t client = 0;            // UCHE_CLIENT_PF bits 6:0
  const char* client_name = nullptr;   // blocks 3 and 8 with a listed client; nullptr otherwise
  bool client_known() const { return client_name != nullptr; }
};
// `fsynr1` the SMMU's FSYNR1, `client_pf` the value of UCHE_CLIENT_PF read after the fault.
FaultSource decode_fault_source(uint32_t fsynr1, uint32_t client_pf);

struct FaultReport {
  adreno_cs::SmmuFault smmu{};
  adreno_cs::FaultSyndrome syndrome{};
  FaultSource source{};
  uint32_t client_pf = 0;        // UCHE_CLIENT_PF
  uint32_t scratch[4] = {0, 0, 0, 0};   // CP_SCRATCH_GLOBAL[0..3]
  bool gpu_readable = false;     // GX was on: UCHE_CLIENT_PF and the scratch registers were read (otherwise left 0)
  bool stalled = false;          // FSR.SS was set
  bool dump_wanted = false;      // the stall policy asks for a crash dump; the transaction stays stalled until dump_taken()
  bool terminated = false;       // the stalled transaction was terminated (RESUME = 1) by handle()
};

class AdrenoA8xxFaultHandler {
 public:
  // `bank`: the GPU's context bank; `aperture`: the GPU block (UCHE_CLIENT_PF and the scratch registers are read through its global view).
  AdrenoA8xxFaultHandler(adreno_cs::AdrenoCsContextBank& bank, driver::IRegisterSpace& bank_registers, AdrenoA8xxAperture& aperture)
      : bank_(bank), bank_registers_(bank_registers), aperture_(aperture) {}
  AdrenoA8xxFaultHandler(const AdrenoA8xxFaultHandler&) = delete;
  AdrenoA8xxFaultHandler& operator=(const AdrenoA8xxFaultHandler&) = delete;

  // The fast routine's test: the bank's FSR has a fault bit or SS set. One register read, no lock, safe in interrupt context. A bank that reads
  // all ones (powered off) is not taken as a fault.
  bool fault_pending() const;
  // The thread half. False when the bank reports no fault (shared line). `gx_on`: the GPU registers can be read (the caller's GX status).
  // `now_us`: the device clock, for the stall policy.
  [[nodiscard]] bool handle(bool gx_on, uint64_t now_us, FaultReport* out);
  // The crash dump of a stalled fault was taken (or given up): terminate the stalled transaction (RESUME = 1) and mark the dump consumed.
  void dump_taken();
  // At a submit: turns stall-on-fault back on once the 500 ms are over and no dump is pending (Linux).
  void on_submit(uint64_t now_us);
  // Recovery (KGSL's order, AdrenoCommandStream 15.4) before the bus halt: terminate whatever is stalled and keep faulting transactions from
  // stalling the halt (a transaction held for a dump is terminated too); rearm() afterwards: FSR cleared, CFIE back, stall as the policy says.
  void before_reset() {
    bank_.terminate_stalled();
    held_ = false;
  }
  void rearm() {
    bank_.rearm();
    bank_.set_stall(policy_.stall_enabled());
  }

  uint64_t fault_count() const { return __atomic_load_n(&faults_, __ATOMIC_RELAXED); }
  bool stall_enabled() const { return policy_.stall_enabled(); }
  bool dump_pending() const { return policy_.dump_pending(); }
  bool transaction_held() const { return held_; }

 private:
  adreno_cs::AdrenoCsContextBank& bank_;
  driver::IRegisterSpace& bank_registers_;
  AdrenoA8xxAperture& aperture_;
  adreno_cs::AdrenoCsStallPolicy policy_;
  uint64_t faults_ = 0;
  bool held_ = false;   // a stalled transaction is kept for the dump
};

}  // namespace hardware::adreno_a8xx
