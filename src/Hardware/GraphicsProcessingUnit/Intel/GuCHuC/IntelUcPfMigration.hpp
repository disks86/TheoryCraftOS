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

// VF migration on the PF, per GT (docs/Hardware/Intel/GuCHuC.SrIov.md 9): what the source PF saves (9.1) and the destination's restore
// sequence (9.2 steps 1 to 3). The VF's own part (steps 4 to 7) is UcVfGuc::recover_migration().
//
//   PF2GUC_SAVE_RESTORE_VF: header DATA0 = opcode (0 save, 1 restore); VFID; buffer GGTT address lo, hi; size in dwords (bits 27:0).
//   The answer's DATA0 is the number of dwords used. Save with address 0 and size 0 returns the size the state needs. Firmware 70.25.0
//   and later. The buffer is zeroed before a save (the firmware expects it).
//
//   save(vfid)      the VF is Paused (UcPfVfControl): 1. the GuC state into the caller's buffer; 2. the VF's GGTT entries (owner);
//                   3. the four VF_SW_FLAG registers through the VF's window in the PF BAR; 4. the VF's local memory (discrete parts, primary
//                   GT), copied by the owner in chunks of up to 512 MiB, each within 5 s.
//   restore(vfid)   the VF is Ready: 1. pause (and "pause done"); 2. GGTT entries, registers and local memory, then the GuC state, the
//                   whole step within 20 s; 3. resume. The GuC then keeps the VF blocked ("fix-up pending") and raises its software
//                   interrupt 0; VF_STATE_NOTIFY(vf, 4) "fix-up done" reaches the owner through UcPfVfControl when the VF has recovered.
//
// A media GT has no local memory of its own: its object is made with lmem 0 (the primary GT's object copies it). The registers on the media
// GT are MED_VF_SW_FLAG.
//
// Threads: the calls run on the owner's worker, one VF at a time per object.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcCt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcFirmwareImage.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcGgtt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcPfControl.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcPlatform.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::intel_uc {

inline constexpr UcVersion kGucSaveRestoreMinimum{70, 25, 0, 0};
inline constexpr uint32_t kSaveRestoreOpcodeSave = 0, kSaveRestoreOpcodeRestore = 1;
inline constexpr uint32_t kSaveRestoreMaxDwords = (1u << 28) - 1;   // size field, bits 27:0
inline constexpr uint64_t kVfMigrationChunkBytes = 512ull << 20;
inline constexpr uint64_t kVfMigrationChunkTimeoutUs = 5'000'000;
inline constexpr uint32_t kVfMigrationRegisters = 4;               // VF_SW_FLAG(0..3)

enum class UcMigrationStatus : uint8_t {
  Ok,
  BadVf,          // not 1..63
  NotSupported,   // GuC firmware older than 70.25.0
  WrongState,     // save: the VF is not Paused
  Control,        // pausing or resuming failed (control_status())
  Transport,      // the CT exchange failed (ct_status())
  Rejected,       // the GuC answered RESPONSE_FAILURE (error and hint in failure)
  NoData,         // the GuC used 0 dwords (or reports a size of 0)
  ProtocolError,  // the GuC used more dwords than the buffer holds
  TooSmall,       // the caller's buffer is shorter than the GuC state
  TooLarge,       // the state does not fit the 28-bit size field
  OutOfMemory,    // no GGTT memory for the transfer buffer
  Owner,          // the owner's GGTT or memory step failed
  Timeout,        // a memory chunk took more than 5 s, or the restore more than 20 s
};
const char* uc_migration_status_name(UcMigrationStatus status);

struct UcMigrationFailure {
  UcCtStatus ct = UcCtStatus::Ok;
  UcVfControlStatus control = UcVfControlStatus::Ok;
  uint16_t error = 0, hint = 0;
  uint64_t chunk_offset = 0;   // the memory chunk that failed or was late
};

// What save() keeps besides the GuC state and what the owner stores.
struct UcVfMigrationRegisters {
  uint32_t sw_flag[kVfMigrationRegisters] = {};
};

class IUcPfMigrationOwner {
 public:
  // 9.1 step 2 / 9.2 step 2: read the VF's GGTT entries into the migration stream, or write them back. False on failure.
  [[nodiscard]] virtual bool save_ggtt(uint32_t vfid) = 0;
  [[nodiscard]] virtual bool restore_ggtt(uint32_t vfid) = 0;
  // 9.1 step 4 / 9.2 step 2: copy [offset, offset + bytes) of the VF's local memory to (`restore` false) or from the migration stream
  // (a copy-engine copy). `bytes` is at most 512 MiB. False on failure.
  [[nodiscard]] virtual bool copy_lmem(uint32_t vfid, bool restore, uint64_t offset, uint64_t bytes) = 0;

 protected:
  ~IUcPfMigrationOwner() = default;
};

struct UcPfMigrationResources {
  UcCtChannel* ct = nullptr;
  IUcGgtt* ggtt = nullptr;
  uint64_t ggtt_floor = 0, ggtt_top = 0;   // where the GuC reaches (UcWopcmLayout::ggtt_floor(), kGucGgttTop)
  driver::ITimeSource* time = nullptr;
  driver::IRegisterSpace* gt = nullptr;    // the PF's register space (the VFs' windows are in it)
  UcPfVfControl* control = nullptr;        // this GT's VF control
};

class UcPfMigration {
 public:
  UcPfMigration(const UcPfMigrationResources& resources, IUcPfMigrationOwner& owner, const UcPlatform& platform, const UcVersion& guc);
  UcPfMigration(const UcPfMigration&) = delete;
  UcPfMigration& operator=(const UcPfMigration&) = delete;

  bool supported() const { return uc_version_compare(guc_, kGucSaveRestoreMinimum) >= 0; }

  // The GuC state on its own.
  [[nodiscard]] UcMigrationStatus guc_state_size(uint32_t vfid, uint32_t* dwords);
  [[nodiscard]] UcMigrationStatus save_guc_state(uint32_t vfid, ArrayView<uint32_t> out, uint32_t* used);
  // `used` (may be null): the dwords the GuC took.
  [[nodiscard]] UcMigrationStatus restore_guc_state(uint32_t vfid, ArrayView<const uint32_t> state, uint32_t* used);
  // The VF_SW_FLAG registers through VF `vfid`'s window.
  void save_registers(uint32_t vfid, UcVfMigrationRegisters* out);
  void restore_registers(uint32_t vfid, const UcVfMigrationRegisters& in);

  // 9.1 in order. `guc_state` must hold guc_state_size() dwords; `lmem_bytes` is the VF's local memory on this GT (0 for none).
  [[nodiscard]] UcMigrationStatus save(uint32_t vfid, uint64_t lmem_bytes, ArrayView<uint32_t> guc_state, uint32_t* guc_used,
                                       UcVfMigrationRegisters* registers);
  // 9.2 steps 1 to 3.
  [[nodiscard]] UcMigrationStatus restore(uint32_t vfid, uint64_t lmem_bytes, ArrayView<const uint32_t> guc_state,
                                          const UcVfMigrationRegisters& registers);

  const UcMigrationFailure& failure() const { return failure_; }

 private:
  [[nodiscard]] bool valid(uint32_t vfid) const { return vfid >= 1 && vfid <= kUcMaxVfs; }
  [[nodiscard]] UcMigrationStatus send(uint32_t opcode, uint32_t vfid, uint64_t ggtt, uint32_t dwords, uint32_t* used);
  [[nodiscard]] UcMigrationStatus copy_memory(uint32_t vfid, bool restore, uint64_t bytes, uint64_t deadline_us);
  uint32_t register_offset(uint32_t vfid, uint32_t index) const;

  UcCtChannel& ct_;
  IUcGgtt& ggtt_;
  const uint64_t floor_, top_;
  driver::ITimeSource& time_;
  driver::IRegisterSpace& gt_;
  UcPfVfControl& control_;
  IUcPfMigrationOwner& owner_;
  const UcPlatform platform_;
  const UcVersion guc_;
  UcMigrationFailure failure_;
};

}  // namespace hardware::intel_uc
