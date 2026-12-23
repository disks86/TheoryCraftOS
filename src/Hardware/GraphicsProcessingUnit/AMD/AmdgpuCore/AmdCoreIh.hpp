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

// The interrupt handler (IH) of an amdgpu-generation device (docs/Hardware/AMD/AmdgpuCore.md 14): the IV entry and its timestamps
// (14.2), the main interrupt sources (14.4), the source dispatch table, an IH ring with its processing loop, overflow recovery and
// read-pointer update (14.1, 14.5), and the controller that brings the rings up (14.3) and down (14.6) for every OSSSYS version through
// the generated reg::IhLayout. The interrupt line is the shared driver layer's (IInterruptLines): the fast routine only looks whether
// ring 0 has entries and wakes the deferred work, which processes the rings; without a line the owner polls process_all().
#pragma once
#include <stdint.h>
#include "Hardware/Driver/InterruptLines.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreIdentify.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreRegisterTables.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreRing.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/Optional.hpp"

namespace hardware::amd_core {

// --- 14.2 IV entry ------------------------------------------------------------------------------------------------------------------

inline constexpr uint32_t kIvWords = 8;
inline constexpr uint32_t kIvBytes = 32;

struct IvEntry {
  uint8_t client = 0;
  uint8_t source = 0;
  uint8_t ring_id = 0;
  uint8_t vmid = 0;
  bool vmid_mmhub = false;        // VMID source: false GFXHUB, true MMHUB
  bool timestamp_source = false;
  uint16_t pasid = 0;
  uint8_t node = 0;
  uint64_t timestamp = 0;         // 48 bits
  uint32_t data[4] = {};
};

// Decodes the 8 words at the start of `words`; empty when fewer than 8.
[[nodiscard]] Optional<IvEntry> decode_iv(ArrayView<const uint32_t> words);
// True when 48-bit timestamp `a` is before `b`, across a wrap (both shifted left by 16 and compared as a signed difference).
constexpr bool iv_timestamp_before(uint64_t a, uint64_t b) { return static_cast<int64_t>((a << 16) - (b << 16)) < 0; }

// The CP's ring ID (14.4): bits 3:2 ME, 1:0 pipe, 6:4 queue. ME 3 is the MES.
struct CpRingId {
  uint8_t me = 0;
  uint8_t pipe = 0;
  uint8_t queue = 0;
};
constexpr CpRingId cp_ring_id(uint8_t ring_id) {
  return CpRingId{static_cast<uint8_t>((ring_id >> 2) & 3), static_cast<uint8_t>(ring_id & 3), static_cast<uint8_t>((ring_id >> 4) & 7)};
}
inline constexpr uint8_t kCpMeMes = 3;
// MES end-of-pipe entries: the context (source data 0) bits 31:26 give the type; 7 is a debug message.
constexpr uint8_t mes_context_type(uint32_t context) { return static_cast<uint8_t>(context >> 26); }
inline constexpr uint8_t kMesContextDebugMessage = 7;

// --- 14.4 main sources --------------------------------------------------------------------------------------------------------------

namespace ih_source {
inline constexpr uint8_t kCpEndOfPipe = 181;
inline constexpr uint8_t kCpBadOpcode = 183;
inline constexpr uint8_t kCpPrivilegedRegister = 184;
inline constexpr uint8_t kCpPrivilegedInstruction = 185;
inline constexpr uint8_t kKiqFence = 178;            // CP_IB2_INTERRUPT_PKT in the source headers
inline constexpr uint8_t kSdmaTrapGfx = 49;          // GC 11/12: client GFX
inline constexpr uint8_t kSdmaTrapSdma = 224;        // SDMA 4/5: client SDMAn
inline constexpr uint8_t kVmFault = 0;
inline constexpr uint8_t kVmRetryFault = 1;     // VMC VM_RETRY / UTCL2 RETRY (GC 12.1)
inline constexpr uint8_t kIhSelf = 0;
}  // namespace ih_source

// Which client-ID list the device uses (AmdgpuCore.Registers.md, "Interrupt client IDs").
enum class IhClients : uint8_t { kSoc15, kSoc21 };
[[nodiscard]] IhClients ih_clients_for(IpVersion osssys);

enum class IrqKind : uint8_t {
  kOther,
  kCpEndOfPipe,
  kCpBadOpcode,
  kCpPrivilegedRegister,
  kCpPrivilegedInstruction,
  kKiqFence,
  kSdmaTrap,
  kVmFault,
  kIhSelf,
};
struct IrqClass {
  IrqKind kind = IrqKind::kOther;
  uint8_t instance = 0;   // SDMA: the engine (SOC15: from the client ID; GC 11/12: the IV ring ID); VM fault: 0 GFXHUB / 1 MMHUB
};
[[nodiscard]] IrqClass classify_iv(const IvEntry& iv, IhClients clients);

// The handlers of (client, source) pairs. Filled before the IH is enabled and then sealed: dispatch() reads it without a lock from the
// processing thread. A handler gets the entry and its context.
class AmdCoreIrqTable {
 public:
  using Handler = void (*)(void* context, const IvEntry& iv);
  static constexpr uint32_t kMaxHandlers = 64;

  [[nodiscard]] bool add(uint8_t client, uint8_t source, Handler handler, void* context);
  void seal() { __atomic_store_n(&sealed_, true, __ATOMIC_RELEASE); }
  bool sealed() const { return __atomic_load_n(&sealed_, __ATOMIC_ACQUIRE); }
  // Calls the handler of the entry's pair; false when there is none (the entry is counted as unhandled).
  bool dispatch(const IvEntry& iv) const;
  uint32_t size() const { return count_; }

 private:
  struct Entry {
    uint8_t client;
    uint8_t source;
    Handler handler;
    void* context;
  };
  Entry entries_[kMaxHandlers] = {};
  uint32_t count_ = 0;
  bool sealed_ = false;
};

// --- 9.9 VM faults from the IV -------------------------------------------------------------------------------------------------------

struct VmFault {
  uint64_t address = 0;      // byte address (page aligned)
  bool retry = false;
  bool read = false;
  bool write = false;
  bool execute = false;
  bool has_cam_index = false;
  uint16_t cam_index = 0;    // retry-CAM index, when the IH has a retry CAM
  uint8_t vmid = 0;
  bool mmhub = false;
  uint16_t pasid = 0;
};
// Decodes the payload of a VM fault entry (classify_iv() said kVmFault). `gc12_1`: the GC 12.1 layout (address bits 56:44, its own
// access bits, retry as source 1); `retry_cam`: the IH has a retry CAM.
[[nodiscard]] VmFault decode_vm_fault(const IvEntry& iv, bool gc12_1, bool retry_cam);

// 9.9: the retry-fault filter. 256 entries, hashed by page address and PASID; a fault seen again within 5000 IH timestamp ticks is a
// duplicate. Direct-mapped: a fault whose slot holds another fault replaces it (the older fault is then not filtered, which only costs
// one more trip through the handler). Used from the IH processing thread only.
class AmdCoreFaultFilter {
 public:
  static constexpr uint32_t kEntries = 256;
  static constexpr uint64_t kExpiryTicks = 5000;
  // True when this fault is a duplicate (drop it); otherwise records it and returns false.
  [[nodiscard]] bool seen(uint64_t address, uint16_t pasid, uint64_t timestamp);
  // Forgets the fault once its page was handled, so that the next fault at that address is handled again.
  void remove(uint64_t address, uint16_t pasid);

 private:
  static uint32_t slot(uint64_t key);
  static uint64_t key(uint64_t address, uint16_t pasid) { return (address >> 12) << 16 | pasid; }
  struct Entry {
    uint64_t key;
    uint64_t timestamp;
    bool used;
  };
  Entry entries_[kEntries] = {};
};

// --- 14.1 / 14.5 IH ring --------------------------------------------------------------------------------------------------------------

inline constexpr uint32_t kIhRing0Bytes = 256 * 1024;
inline constexpr uint32_t kIhRing1Bytes = 256 * 1024;
inline constexpr uint32_t kIhRing2Bytes = 4 * 1024;
inline constexpr uint32_t kIhSoftRingBytes = 16 * 1024;
inline constexpr uint32_t kIhEntriesPerPass = 31;
inline constexpr uint32_t kIhVfRptrRetries = 10;

struct IhRingConfig {
  uint8_t index = 0;               // 0, 1 or 2
  bool bus_address = false;        // pointer copies after the ring (offset size and size + 4) instead of write-back slots
  bool use_doorbell = true;
  uint32_t doorbell_slot = 0;      // in 32-bit slots
  bool virtual_function = false;
  bool sriov_runtime = false;
};

enum class IhError : uint8_t { kNone, kBadConfig, kNoWriteback };

class AmdCoreIhRing {
 public:
  // `memory` holds the ring (a power of two of at least 32 bytes and at most 2^21 words) and, in bus-address mode, 2 more words for the
  // pointer copies; `gpu_address` is its address for the IH (256-byte aligned). `doorbells` may be null when doorbells are not used.
  AmdCoreIhRing(const IhRingConfig& config, ArrayView<uint32_t> memory, uint64_t gpu_address, AmdCoreWriteback& writeback,
                AmdCoreMmio& mmio, driver::IRegisterSpace* doorbells)
      : config_(config), memory_(memory), gpu_(gpu_address), wb_(writeback), mmio_(mmio), doorbells_(doorbells) {}
  ~AmdCoreIhRing();
  AmdCoreIhRing(const AmdCoreIhRing&) = delete;
  AmdCoreIhRing& operator=(const AmdCoreIhRing&) = delete;

  [[nodiscard]] IhError init(uint32_t ring_bytes);
  // The ring's registers (rb_cntl, wptr, rptr) as absolute words; set by AmdCoreIh::init() before processing.
  void set_registers(uint32_t rb_cntl, uint32_t rb_wptr, uint32_t rb_rptr, reg::Field overflow_clear, reg::Field wptr_overflow);

  // 14.1 / 14.5: handles every entry between the read and the write pointer (31 per pass, re-reading the write pointer after each
  // pass), calling `table`; returns the number of entries handled. Only one caller processes a ring at a time: a second caller returns
  // 0 at once. At most one ring's worth of entries is handled per call, so that a storm cannot hold the caller for ever.
  uint32_t process(const AmdCoreIrqTable& table);
  // True when the write pointer copy differs from the read pointer (for the fast interrupt routine; reads memory only).
  bool pending() const;

  uint32_t index() const { return config_.index; }
  uint32_t bytes() const { return bytes_; }
  uint64_t gpu_address() const { return gpu_; }
  uint64_t wptr_address() const { return wptr_gpu_; }
  uint64_t rptr_address() const { return rptr_gpu_; }
  uint32_t doorbell_slot() const { return config_.doorbell_slot; }
  bool uses_doorbell() const { return config_.use_doorbell; }
  bool bus_address() const { return config_.bus_address; }
  uint32_t read_pointer() const { return rptr_; }
  uint64_t overflows() const { return overflows_; }
  uint64_t unhandled() const { return unhandled_; }
  // On a VF in SR-IOV runtime mode an overflow stops read-pointer updates and asks for the FLR recovery work (6.7).
  bool recovery_needed() const { return __atomic_load_n(&recovery_needed_, __ATOMIC_ACQUIRE); }
  void clear_recovery() { __atomic_store_n(&recovery_needed_, false, __ATOMIC_RELEASE); }
  void reset_pointers();

 private:
  uint32_t read_wptr_copy() const;
  uint32_t check_overflow(uint32_t wptr);
  void write_rptr();
  uint32_t* word_at(uint32_t byte_offset) const;
  void release_slots();

  IhRingConfig config_;
  ArrayView<uint32_t> memory_;
  uint64_t gpu_;
  AmdCoreWriteback& wb_;
  AmdCoreMmio& mmio_;
  driver::IRegisterSpace* doorbells_;
  uint32_t bytes_ = 0;
  uint32_t mask_ = 0;
  uint32_t wptr_slot_ = kNoSlot;
  uint32_t rptr_slot_ = kNoSlot;
  uint64_t wptr_gpu_ = 0;
  uint64_t rptr_gpu_ = 0;
  uint32_t reg_cntl_ = kNoRegister;
  uint32_t reg_wptr_ = kNoRegister;
  uint32_t reg_rptr_ = kNoRegister;
  reg::Field overflow_clear_{};
  reg::Field wptr_overflow_{};
  uint32_t rptr_ = 0;
  uint64_t overflows_ = 0;
  uint64_t unhandled_ = 0;
  bool busy_ = false;
  bool recovery_needed_ = false;
  bool ready_ = false;
  static constexpr uint32_t kNoSlot = 0xFFFFFFFFu;
};

// --- 14.3 / 14.6 controller -----------------------------------------------------------------------------------------------------------

// The steps of 14.3 that belong to other blocks: NBIO interrupt control (7.6 step 5), the NBIO IH doorbell range, PCI bus mastering.
class IIhPlatform {
 public:
  virtual void nbio_interrupt_control() = 0;
  virtual void nbio_ih_doorbell_range(uint32_t doorbell_slot, uint32_t size) = 0;
  [[nodiscard]] virtual bool enable_bus_mastering() = 0;

 protected:
  constexpr IIhPlatform() = default;
  ~IIhPlatform() = default;
};

struct IhInitConfig {
  uint32_t ih_doorbell = 0;          // the IH doorbell index of 4.4 (ring 0 uses ih << 1, ring 1 (ih + 1) << 1, the retry CAM (ih + 2) << 1)
  bool msi = true;
  bool direct_firmware_load = false; // direct or back-door firmware loading (step 3)
  bool dgpu = true;
  bool retry_cam = false;            // the part has a retry CAM (step 9)
};

constexpr uint32_t ih_ring_doorbell(uint32_t ih_doorbell, uint32_t ring) { return (ih_doorbell + ring) << 1; }

enum class IhInitError : uint8_t { kNone, kNoRing0, kBadRing, kMissingRegister, kBusMaster };

class AmdCoreIh {
 public:
  // `segment_bases` are the OSSSYS instance's segment bases from the discovery table.
  AmdCoreIh(AmdCoreMmio& mmio, const reg::IhLayout& layout, ArrayView<const uint32_t> segment_bases)
      : mmio_(mmio), layout_(layout), bases_(segment_bases) {}

  // 14.3 for the rings given (ring 0 required; rings 1 and 2 may be null). The rings must be initialized; their registers are set here.
  [[nodiscard]] IhInitError init(const IhInitConfig& config, IIhPlatform& platform, AmdCoreIhRing* ring0, AmdCoreIhRing* ring1,
                                 AmdCoreIhRing* ring2);
  // 14.6: self-interrupt update off, every ring off, 1 ms for interrupts in flight.
  void disable();
  bool enabled() const { return enabled_; }

  // Processes every ring (ring 1 and 2 first would let ring 0 entries wait; ring 0 goes first as in 14.1).
  uint32_t process_all(const AmdCoreIrqTable& table);

  // G6: attaches the fast routine to `line`; it wakes `work`, whose routine should call process_all(). False: no line, poll instead.
  [[nodiscard]] bool attach(driver::IInterruptLines& lines, uint32_t line, driver::DeferredWork& work);
  void detach(driver::IInterruptLines& lines, uint32_t line);

  // Absolute register word of a layout register; false when absent.
  [[nodiscard]] bool word(reg::Reg r, uint32_t* out) const;

 private:
  static bool interrupt_routine(void* context);
  struct RingRegs {
    reg::Reg cntl, base, base_hi, rptr, wptr, doorbell;
  };
  RingRegs ring_regs(uint32_t index) const;
  void update(reg::Reg r, reg::Field f, uint32_t value);

  AmdCoreMmio& mmio_;
  const reg::IhLayout& layout_;
  ArrayView<const uint32_t> bases_;
  AmdCoreIhRing* rings_[3] = {};
  driver::DeferredWork* work_ = nullptr;
  bool enabled_ = false;
};

}  // namespace hardware::amd_core
