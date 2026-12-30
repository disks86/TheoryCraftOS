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

// Interrupts of a Navi 4x GPU (docs/Hardware/AMD/Navi4x.md section 14):
//
// - 14.1 / 14.2: ring 0 (everything) and ring 1 (graphics page faults) on OSSSYS 7.0, programmed by amd_core::AmdCoreIh with its
//   OSSSYS 7 layout (the test checks it against the Navi 4x companion). The steps that belong to other blocks come from this unit:
//   NBIF interrupt control (step 2), the NBIF IH doorbell range (step 6, entry 1 of section 4), PCI bus mastering (step 9, through
//   the device's IIhBusMaster). The rings use bus addresses (MC_SPACE 2) in system memory, so they work before the GART does; step 3
//   then sets IH_CHICKEN.MC_SPACE_GPA_ENABLE when the firmware is loaded directly. The retry CAM is enabled (discrete cards).
// - 14.2 last paragraph: IH clock gating through the IH_CLK_CTRL soft overrides.
// - 14.3: the client and source ids, the decoding of each source the kernel handles (CP end of pipe and the queue errors, the SDMA
//   trap and user fence, the GFXHUB and MMHUB page faults with the hub's fault status of 9.5, ECC and the ATHUB RAS event, the ring 1
//   self interrupt), delivered to an IAmdNavi4xIrqSink.
//
// Threads: the fast routine (attached through IInterruptLines) only looks whether ring 0 has entries and signals the DeferredWork, whose
// routine processes both rings; without a line or a thread the owner calls poll(). Handlers run in that thread (or the poller), never in
// the fast routine, so they may read registers (the fault status) and take locks.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/Driver/InterruptLines.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreIh.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi4x/AmdNavi4xVmHub.hpp"
#include "Utility/UniquePointer.hpp"

namespace hardware::amd_navi4x {

// --- 14.3 ids -----------------------------------------------------------------------------------------------------------------------------
namespace ih_client {
inline constexpr uint8_t kIh = 0x00, kAthub = 0x02, kBif = 0x03, kDcn = 0x04, kIsp = 0x05, kMp3 = 0x06, kRlc = 0x07, kGfx = 0x0A,
                         kImu = 0x0B, kVcn1 = 0x0E, kThm = 0x0F, kVcn = 0x10, kVpe1 = 0x11, kVmc = 0x12, kGrbmCp = 0x14, kRomSmuio = 0x16,
                         kDf = 0x17, kVpe = 0x18, kPwr = 0x19, kLsdma = 0x1A, kUtcl2 = 0x1B, kMp0 = 0x1E, kMp1 = 0x1F;
}  // namespace ih_client
namespace ih_source {
inline constexpr uint8_t kCpEndOfPipe = 181, kCpBadOpcode = 183, kCpPrivilegedRegister = 184, kCpPrivilegedInstruction = 185;
inline constexpr uint8_t kSdmaTrap = 49, kSdmaUserFence = 70;
inline constexpr uint8_t kGfxhubFault = 0;     // client GFX
inline constexpr uint8_t kMmhubFault = 0;      // client VMC
inline constexpr uint8_t kEcc = 0;             // client DF
inline constexpr uint8_t kAthubRas = 0x61;     // client BIF
inline constexpr uint8_t kSelf = 0;            // client IH
// Clients VCN and VCN1 (VideoCodecs.md 4.3, VCN 5.0 / JPEG 5.0): the UVD trap (raised, unused), the unified ring, JPEG ring 0, poison.
inline constexpr uint8_t kVcnUvdTrap = 114, kVcnUnified = 119, kVcnJpeg = 153;
inline constexpr uint8_t kVcnPoison = 160, kVcnPoisonJpegDecode = 161, kVcnPoisonJpegEncode = 162;
}  // namespace ih_source
// The names of 14.3 (nullptr for an id the document does not name). Source names are those of the GFX and GRBM_CP clients.
const char* ih_client_name(uint8_t client);
const char* ih_source_name(uint8_t client, uint8_t source);

enum class IrqKind : uint8_t {
  kOther,
  kCpEndOfPipe,          // ME 0 graphics ring, ME 1 compute ring (or a user queue: data 0 is its doorbell offset)
  kMesDebug,             // end of pipe from ME 3
  kCpBadOpcode,
  kCpPrivilegedRegister,
  kCpPrivilegedInstruction,
  kSdmaTrap,
  kSdmaUserFence,
  kGfxhubFault,
  kMmhubFault,
  kEcc,
  kAthubRas,
  kRing1,                // the self interrupt: ring 1 has entries
};
struct IrqDecoded {
  IrqKind kind = IrqKind::kOther;
  uint8_t me = 0, pipe = 0, queue = 0;       // CP sources: ring id bits 3:2, 1:0, 6:4
  uint8_t sdma_engine = 0, sdma_queue = 0;   // SDMA trap: ring id bits 7:4, 3:0
  uint32_t doorbell_offset = 0;              // CP end of pipe of a user queue: data 0; SDMA user fence: data 0 >> 2
};
IrqDecoded classify_irq(const amd_core::IvEntry& iv);

// A page fault (14.3 "Page fault entry", 9.5): the address and flags of the IV entry and the hub's fault status, read and cleared.
struct VmFaultReport {
  Hub hub = Hub::kGfx;
  amd_core::VmFault fault;
  HubFault status;
};

// Where the decoded sources go. Called from the IH processing thread (or the poller).
class IAmdNavi4xIrqSink {
 public:
  virtual void end_of_pipe(const IrqDecoded& irq, const amd_core::IvEntry& iv) = 0;
  // Bad opcode, privileged register or instruction: report, schedule a reset of the queue.
  virtual void queue_error(const IrqDecoded& irq, const amd_core::IvEntry& iv) = 0;
  virtual void sdma_trap(const IrqDecoded& irq) = 0;
  virtual void sdma_user_fence(const IrqDecoded& irq) = 0;
  virtual void vm_fault(const VmFaultReport& report) = 0;
  virtual void ras(const amd_core::IvEntry& iv) = 0;   // ECC (DF) and the ATHUB fatal-error event (BIF 0x61)
  // After every pass over the IH rings (15.8: the ATHUB fatal-error status is checked here, not in its handler).
  virtual void ring_pass_done() {}
  // Clients VCN and VCN1 (the sources of ih_source::kVcn*): the video engines (AmdNavi4xVideo::handle_interrupt).
  virtual void video(const amd_core::IvEntry& iv) { (void)iv; }

 protected:
  constexpr IAmdNavi4xIrqSink() = default;
  ~IAmdNavi4xIrqSink() = default;
};

// Step 9: the device's PCI command register.
class IIhBusMaster {
 public:
  [[nodiscard]] virtual bool enable_bus_mastering() = 0;

 protected:
  constexpr IIhBusMaster() = default;
  ~IIhBusMaster() = default;
};

inline constexpr uint32_t kIhRingBytes = 256 * 1024;   // 14.1: ring 0; ring 1 the same

enum class IhStatus : uint8_t { kOk, kOutOfMemory, kBadDummyPage, kNoDoorbells, kRing, kController, kBusMaster, kHandlers };
const char* ih_status_name(IhStatus status);

struct IhConfig {
  uint64_t dummy_page = 0;              // bus address (step 2): 256-byte aligned, below 2^40
  bool direct_firmware_load = false;    // step 3
  bool msi = true;                      // RPTR_REARM of ring 0
};

class AmdNavi4xIh final : private amd_core::IIhPlatform {
 public:
  // `doorbells` is the doorbell BAR (read pointers are written to the ring doorbells); `hubs` read the fault status of 9.5.
  AmdNavi4xIh(AmdNavi4xMmio& mmio, allocators::IAllocator& allocator, driver::IRegisterSpace* doorbells, IIhBusMaster& bus,
              AmdNavi4xVmHub& gfxhub, AmdNavi4xVmHub& mmhub);
  ~AmdNavi4xIh();
  AmdNavi4xIh(const AmdNavi4xIh&) = delete;
  AmdNavi4xIh& operator=(const AmdNavi4xIh&) = delete;

  // The handlers of 14.3 into `sink`, then the rings and 14.2 steps 1 to 12. On failure the rings are disabled and freed.
  [[nodiscard]] IhStatus init(const IhConfig& config, IAmdNavi4xIrqSink& sink);
  // 14.2 step 1 (15.5 IH suspend): both rings off; the memory is kept for resume().
  void disable();
  // 15.5: 14.2 again on the same rings.
  [[nodiscard]] IhStatus resume();
  // Detaches, stops the work, disables and frees the rings.
  void shutdown(driver::IInterruptLines* lines);

  // Attaches the fast routine to `line` and starts the deferred work. False: no line (or no thread); call poll() from wait loops.
  [[nodiscard]] bool attach(driver::IInterruptLines& lines, uint32_t line);
  // Processes every ring (from wait loops when there is no interrupt line, and from the deferred work). Returns the entries handled.
  uint32_t poll();
  // Runs the deferred work if it was signalled (single-threaded kernels and tests).
  bool pump() { return work_.pump(); }

  bool enabled() const { return controller_.enabled(); }
  uint64_t unhandled() const;
  uint64_t overflows() const;
  amd_core::AmdCoreIhRing* ring(uint32_t index) const { return index == 0 ? ring0_.get() : index == 1 ? ring1_.get() : nullptr; }
  const amd_core::AmdCoreIrqTable& table() const { return table_; }
  // The memory the IH writes ring `index` into (the ring, then the write and read pointer copies); empty before init().
  ArrayView<uint32_t> ring_memory(uint32_t index) const;

 private:
  // amd_core::IIhPlatform
  void nbio_interrupt_control() override;
  void nbio_ih_doorbell_range(uint32_t doorbell_slot, uint32_t size) override;
  [[nodiscard]] bool enable_bus_mastering() override;

  [[nodiscard]] bool add_handlers(IAmdNavi4xIrqSink& sink);
  [[nodiscard]] IhStatus start_controller();
  void free_rings();
  static void on_work(void* context);
  static void on_cp(void* context, const amd_core::IvEntry& iv);
  static void on_sdma(void* context, const amd_core::IvEntry& iv);
  static void on_fault(void* context, const amd_core::IvEntry& iv);
  static void on_ras(void* context, const amd_core::IvEntry& iv);
  static void on_self(void* context, const amd_core::IvEntry& iv);
  static void on_video(void* context, const amd_core::IvEntry& iv);

  AmdNavi4xMmio& mmio_;
  allocators::IAllocator& allocator_;
  driver::IRegisterSpace* doorbells_;
  IIhBusMaster& bus_;
  AmdNavi4xVmHub& gfxhub_;
  AmdNavi4xVmHub& mmhub_;
  amd_core::AmdCoreMmio core_mmio_;
  amd_core::AmdCoreWriteback writeback_;
  amd_core::AmdCoreIh controller_;
  amd_core::AmdCoreIrqTable table_;
  IAmdNavi4xIrqSink* sink_ = nullptr;
  IhConfig config_;
  driver::DmaBuffer ring0_memory_, ring1_memory_;
  UniquePointer<amd_core::AmdCoreIhRing> ring0_, ring1_;
  driver::DeferredWork work_;
  driver::IInterruptLines* lines_ = nullptr;
  uint32_t line_ = 0;
  bool doorbell_range_ok_ = true;
};

// 14.2: IH clock gating. All five soft overrides of IH_CLK_CTRL cleared to gate, set to stop gating; the write is skipped when nothing
// changes.
void set_ih_clock_gating(AmdNavi4xMmio& mmio, bool gate);

}  // namespace hardware::amd_navi4x
