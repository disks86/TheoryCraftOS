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

// The sequence driver of an R600/R700 (docs/Hardware/AMD/R600R700.md sections 7.1, 7.2 and 7.7, and the recovery of 15.1 to 15.3): the
// one-time set-up, the start-up sequence (also on resume and after a reset), the suspend order of each generation and the teardown,
// built from the unit's parts (memory controller, GART, engine defaults, microcode, write-back, IH ring, GFX and DMA rings, IB pool,
// scheduler and fences of RadeonKmsCore).
//
// Memory. The GART page table and the 4 KiB VRAM scratch page live in VRAM above `reserved_vram` (the firmware's framebuffer stays
// below it, at the start of VRAM, where MC stop/resume keeps the scanout); the table is written through the BAR 0 window. The rings,
// the write-back page, the IH ring and the IB pool are system memory below 4 GiB bound into the GTT (so 32-bit DMA boards reach them
// too). Everything is allocated by init() and kept until fini(): suspend and resume reprogram the same memory (the GART shadow
// rewrites the table).
//
// Acceleration (7.1 step 10): a failure from step 4 of 7.2 on (GART, engine, rings, microcode, tests) turns acceleration off and
// leaves the memory controller programmed, so mode setting still works; accelerated() and accel_status() say what happened. A failure
// before that (the card cannot be posted, its memory size reads 0 or all-ones) fails init().
//
// Interrupts: handle_interrupt() is the fast routine (it reads the IH ring and records fences and events with atomics, no lock);
// service() is the thread half (fence processing, the deferred events of RadeonKmsCore's AmdRadeonIrq). Every wait of the sequence
// also polls both, so the unit works without an interrupt line and without a thread.
//
// Threads: init(), fini(), suspend(), resume() and recover() are called by one thread at a time (the driver instance); the scheduler,
// the fences and handle_interrupt()/service() may be used from any thread while the device runs.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/Driver/FirmwareSource.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Audio.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Cp.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Dma.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Engine.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Firmware.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Gart.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Irq.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Memory.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Pcie.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600PmBlock.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Reset.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600UvdBlock.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonIrq.hpp"
#include "Utility/Optional.hpp"
#include "Utility/RangeAllocator.hpp"

namespace hardware::amd_r600 {

// What the sequence needs from outside the chip.
class IAmdR600Board {
 public:
  // 7.1 step 2 and 7.2 (resume): run the ATOM asic_init command table (AtomBios.md). False: the table failed or there is no BIOS.
  [[nodiscard]] virtual bool post() = 0;

 protected:
  IAmdR600Board() = default;
  ~IAmdR600Board() = default;
};

// 7.1 step 8 and 9: the sizes.
inline constexpr uint64_t kGfxRingBytes = 1u << 20;
inline constexpr uint64_t kDmaRingBytes = 64u << 10;
inline constexpr uint64_t kIhRingBytes = 64u << 10;
inline constexpr uint64_t kDefaultGttBytes = 512ull << 20;   // the radeon default GTT size for these chips
inline constexpr uint64_t kVramScratchBytes = 4096;
inline constexpr uint64_t kDefaultReservedVram = 16ull << 20;   // the firmware framebuffer (2560 x 1600 x 4 bytes fits)
inline constexpr uint32_t kSpaceRecords = 512;   // objects each of the GTT and VRAM allocators can hold

struct AmdR600AsicConfig {
  driver::IRegisterSpace* vram = nullptr;         // BAR 0: the CPU's window onto VRAM from its start (at least the visible part)
  uint64_t bar0_bytes = 0;                        // the length of BAR 0
  uint64_t gtt_bytes = kDefaultGttBytes;          // a multiple of 4 KiB
  uint64_t reserved_vram = kDefaultReservedVram;  // VRAM bytes at the start left to the firmware framebuffer
  driver::IFirmwareSource* firmware = nullptr;    // null: no microcode, no acceleration
  IAmdR600Board* board = nullptr;                 // null: an unposted card cannot be brought up
  IAmdR600PciControl* pci = nullptr;              // null: no reset through configuration space (15.3)
  AmdR600PcieBus pcie;                            // the upstream link (15.4)
  bool msi = false;                               // the interrupt is message-signalled (IH_RB_CNTL RPTR_REARM)
  bool virtual_machine = false, apple_efi = false;// the posted-check exceptions (RadeonKmsCore 7.3)
  // UVD (13.1): the block (AmdR600UvdEngine over the same AmdR600Mmio) and its clocks (AmdR600UvdClocks over the BIOS SPLL reference,
  // or DPM). Either null: UVD stays off. The block must outlive the sequence driver.
  IAmdR600UvdBlock* uvd = nullptr;
  IAmdR600UvdClocks* uvd_clocks = nullptr;
  // HDMI audio (12.3; AmdR600Audio over the same AmdR600Mmio): started at step 14 of 7.2 with the interrupt counts, stopped first in
  // the suspend order and at teardown, told of format changes. Null: no audio. It must outlive the sequence driver.
  IAmdR600Audio* audio = nullptr;
  // Power management (15.7; AmdR600PowerManager over the same AmdR600Mmio): prepared after the microcode is fetched, started on R7xx
  // before the start-up sequence and on R6xx after it, late-started once the interrupt handler is installed, stopped first in the
  // suspend order, before a recovery and at teardown. Null: the clocks the firmware set. It must outlive the sequence driver.
  IAmdR600PowerManagement* pm = nullptr;
  // Optional listeners. Both are called from service() (thread context).
  amd_radeon::IAmdRadeonIrqEvents* events = nullptr;   // hot-plug, DP short pulse, audio format, thermal
};

enum class AmdR600AsicStatus : uint8_t {
  Ok,
  NotPosted,        // the card needs asic_init and there is no board hook, or the table failed
  DeviceLost,       // CONFIG_MEMSIZE all-ones, or the chip did not come back from a reset
  NoMemory,         // CONFIG_MEMSIZE 0 after posting
  NoGttRoom,        // the GTT does not fit the 32-bit MC space
  OutOfMemory,      // system memory or the VRAM above the reservation ran out
  NoFirmware,       // a PFP, ME or RLC image is missing (acceleration off)
  BadFirmware,      // an image has the wrong size
  GartFailed,       // the GART did not enable or a bind failed
  RingFailed,       // a ring did not start
  RingTestFailed,   // a ring test did not see its write
  IbTestFailed,     // an IB test did not complete
  IrqFailed,        // the IH ring could not be set up
  NotRunning,       // suspend/resume/recover without a successful init(), or resume without suspend
  StillHung,        // recover(): the soft reset and the configuration reset both left the chip hung
};
const char* asic_status_name(AmdR600AsicStatus status);

// Where a sequence stopped (for the status text).
enum class AmdR600AsicStep : uint8_t {
  None, Post, Golden, MemoryConfig, AddressMap, Firmware, Allocate, PcieGen2, McProgram, Gart, Engine, Writeback, Irq, Rlc, GfxRing,
  GfxRingTest, DmaRing, DmaRingTest, IbPool, GfxIbTest, DmaIbTest, Done,
};
const char* asic_step_name(AmdR600AsicStep step);

class AmdR600Asic {
 public:
  AmdR600Asic(AmdR600Mmio& mmio, allocators::IAllocator& allocator, const AmdR600AsicConfig& config);
  ~AmdR600Asic();
  AmdR600Asic(const AmdR600Asic&) = delete;
  AmdR600Asic& operator=(const AmdR600Asic&) = delete;

  // 7.1 and 7.2. Ok also when acceleration failed (see accelerated()); on any other status nothing is left allocated or enabled.
  [[nodiscard]] AmdR600AsicStatus init();
  // 7.7: halts the engines, stops interrupts and the RLC, disables the GART, frees everything. Safe to call twice.
  void fini();
  // 7.2 "Suspend order" of the chip's generation. Pending fences complete as failed.
  [[nodiscard]] AmdR600AsicStatus suspend();
  // 7.2: ATOM asic_init, the golden registers (R7xx), then the start-up sequence.
  [[nodiscard]] AmdR600AsicStatus resume();
  // 15.1 to 15.3: stop the engines (pending fences fail), soft-reset what detect_hang() reports (or the whole GFX/CP/DMA set when it
  // reports nothing), then, if the chip is still hung and a PCI control is given, the configuration reset with a post; then the
  // start-up sequence again. The BIOS hang flag is set during and cleared after a successful recovery.
  [[nodiscard]] AmdR600AsicStatus recover();

  bool running() const { return running_; }
  bool suspended() const { return suspended_; }
  bool accelerated() const { return accelerated_; }
  AmdR600AsicStatus accel_status() const { return accel_status_; }
  AmdR600AsicStep failed_step() const { return failed_step_; }

  // The interrupt routine (any context, no lock): reads the IH ring. Returns the records handled.
  uint32_t handle_interrupt();
  // The thread half: fence processing and the deferred events. Returns whether a fence was pending.
  bool service();

  const AmdR600MemoryConfig& memory() const { return memory_; }
  const AmdR600AddressMap& address_map() const { return map_; }
  const AmdR600EngineConfig& engine() const { return engine_; }
  const AmdR600Writeback& writeback() const { return writeback_; }
  AmdR600Gart& gart() { return gart_; }
  AmdR600Irq& irq() { return irq_; }
  amd_radeon::AmdRadeonIrq& irq_counts() { return radeon_irq_; }
  amd_radeon::AmdRadeonScheduler& scheduler() { return scheduler_; }
  amd_radeon::AmdRadeonIbPool& ib_pool() { return pool_; }
  amd_radeon::AmdRadeonFenceRing& gfx_fences() { return gfx_fences_; }
  amd_radeon::AmdRadeonFenceRing& dma_fences() { return dma_fences_; }
  AmdR600GfxRing& gfx_ring() { return gfx_; }
  // 7.2 steps 8, 12, 13: UVD. A UVD failure only turns UVD off (uvd_status() says why; Absent on chips without it).
  bool uvd_running() const { return config_.uvd != nullptr && config_.uvd->started(); }
  AmdR600UvdStatus uvd_status() const { return uvd_status_; }
  // 7.2 step 14: how the HDMI audio start went (NotStarted when there is none or the sequence is not running).
  AmdR600AudioStatus audio_status() const { return audio_status_; }
  AmdR600DmaRing& dma_ring() { return dma_; }
  // Whether the chip's buffer moves use the DMA ring (R7xx) or CP_DMA on the GFX ring (R6xx; 7.2 "Differences").
  bool uses_dma_ring() const { return mmio_.chip().r7xx(); }
  uint64_t vram_scratch_mc() const { return scratch_mc_; }
  uint64_t gart_table_mc() const { return table_mc_; }
  AmdR600ResetResult last_reset() const { return last_reset_; }

  // GTT space for other parts (UVD, client buffers): binds `memory` (4 KiB multiple, below the chip's DMA mask) and returns its GPU
  // address, or 0 when the GTT is full or the bind failed. unbind_gtt() gives the range back.
  [[nodiscard]] uint64_t bind_gtt(const driver::DmaBuffer& memory);
  void unbind_gtt(uint64_t gpu, uint64_t bytes);
  // VRAM above the reservation: an MC address, or 0 when nothing fits.
  [[nodiscard]] uint64_t allocate_vram(uint64_t bytes, uint64_t alignment);
  void release_vram(uint64_t mc);

  // Section 17 (VRAM_USAGE, GTT_USAGE, GPU_RESET_COUNTER). The VRAM in use: the firmware framebuffer below `reserved_vram` and every
  // allocation above it (the GART table, the scratch page, UVD, client buffers); 0 before init() and after fini(). The GTT in use:
  // every bound range (the rings, the write-back page, the IB pool, client buffers). The reset counter counts every recover() call
  // that started a reset, whatever its outcome (the radeon counter is incremented before the reset runs).
  uint64_t vram_usage() const;
  uint64_t gtt_usage() const;
  uint32_t reset_count() const { return __atomic_load_n(&reset_count_, __ATOMIC_RELAXED); }

 private:
  struct GttBlock {
    driver::DmaBuffer memory;
    uint64_t gpu = 0;
  };
  class Sink final : public IAmdR600IrqSink {
   public:
    explicit Sink(AmdR600Asic& asic) : asic_(asic) {}
    void fence(amd_radeon::RingIndex ring) override;
    void vblank(uint32_t) override {}
    void vline(uint32_t) override {}
    void page_flip(uint32_t) override {}
    void hotplug(uint32_t pin) override { asic_.radeon_irq_.note_hotplug(pin); }
    void audio_format(uint32_t block) override { asic_.radeon_irq_.note_audio_format(block); }
    void thermal(bool) override { asic_.radeon_irq_.note_thermal(); }
    void gui_idle() override {}

   private:
    AmdR600Asic& asic_;
  };
  class Events final : public amd_radeon::IAmdRadeonIrqEvents {
   public:
    Events(amd_radeon::IAmdRadeonIrqEvents* outer, IAmdR600Audio* audio) : outer_(outer), audio_(audio) {}
    void hotplug(uint32_t pins) override { if (outer_) outer_->hotplug(pins); }
    void dp_short_pulse(uint32_t pins) override { if (outer_) outer_->dp_short_pulse(pins); }
    void audio_format(uint32_t encoders) override {
      if (audio_) audio_->format_changed(encoders);
      if (outer_) outer_->audio_format(encoders);
    }
    void thermal() override { if (outer_) outer_->thermal(); }

   private:
    amd_radeon::IAmdRadeonIrqEvents* outer_;
    IAmdR600Audio* audio_;
  };

  [[nodiscard]] AmdR600AsicStatus one_time_setup();
  [[nodiscard]] AmdR600AsicStatus allocate();
  [[nodiscard]] AmdR600AsicStatus allocate_gtt_block(GttBlock& block, uint64_t bytes);
  [[nodiscard]] AmdR600AsicStatus startup();
  [[nodiscard]] AmdR600AsicStatus start_acceleration();
  [[nodiscard]] AmdR600AsicStatus fail(AmdR600AsicStep step, AmdR600AsicStatus status);
  void stop_engines();
  void release_memory();
  [[nodiscard]] bool post_if_needed();
  void allocate_uvd();
  void start_uvd();
  void stop_uvd();
  void start_audio();
  void stop_audio();
  void start_pm_before_startup();
  void start_pm_after_startup();
  void stop_pm();

  AmdR600Mmio& mmio_;
  allocators::IAllocator& allocator_;
  AmdR600AsicConfig config_;
  AmdR600Microcode microcode_;
  AmdR600MemoryConfig memory_;
  AmdR600AddressMap map_;
  AmdR600EngineConfig engine_;
  AmdR600Writeback writeback_;
  AmdR600Gart gart_;
  AmdR600Irq irq_;
  Sink sink_;
  Events events_;
  amd_radeon::AmdRadeonIrq radeon_irq_;
  AmdR600GfxRing gfx_;
  AmdR600DmaRing dma_;
  AmdR600CpPackets packets_;
  AmdR600GfxFenceSource gfx_source_;
  AmdR600DmaFenceSource dma_source_;
  amd_radeon::AmdRadeonFenceRing gfx_fences_;
  amd_radeon::AmdRadeonFenceRing dma_fences_;
  amd_radeon::AmdRadeonIbPool pool_;
  amd_radeon::AmdRadeonScheduler scheduler_;
  AmdR600ScratchTest gfx_scratch_;
  AmdR600DmaScratchTest dma_scratch_;

  GttBlock writeback_page_, gfx_ring_memory_, dma_ring_memory_, ih_ring_memory_, pool_memory_, uvd_ring_memory_;
  uint64_t uvd_buffer_mc_ = 0;
  Optional<driver::RegisterWindow> uvd_window_;     // the VCPU buffer inside the BAR 0 window
  AmdR600UvdStatus uvd_status_ = AmdR600UvdStatus::Absent;
  AmdR600AudioStatus audio_status_ = AmdR600AudioStatus::NotStarted;
  driver::DmaBuffer dummy_page_;
  // Records for every object placed: the kernel's own (rings, pages, the VCPU buffer), ten UVD sessions of eight GTT and five VRAM
  // buffers each (13.2), and client buffers.
  RangeAllocator<kSpaceRecords> gtt_space_;
  RangeAllocator<kSpaceRecords> vram_space_;
  mutable kernel::Mutex space_lock_;   // gtt_space_ and vram_space_
  uint64_t scratch_mc_ = 0, table_mc_ = 0;
  uint64_t table_bytes_ = 0;
  uint64_t vram_space_bytes_ = 0, gtt_space_bytes_ = 0;   // the sizes the two allocators were reset to (under space_lock_)
  uint32_t reset_count_ = 0;                             // atomic
  Optional<driver::RegisterWindow> table_window_;   // the page table inside the BAR 0 window

  AmdR600ResetResult last_reset_;
  AmdR600AsicStatus accel_status_ = AmdR600AsicStatus::NotRunning;
  AmdR600AsicStep failed_step_ = AmdR600AsicStep::None;
  uint32_t pending_fences_ = 0;   // atomic: bit per RingIndex, set by the interrupt routine
  uint32_t ring_irqs_ = 0;        // bit per RingIndex: the ring's interrupt reference taken
  bool radeon_irq_thread_ = false;   // AmdRadeonIrq runs its events in a thread (else service() pumps them)
  bool running_ = false, suspended_ = false, accelerated_ = false, allocated_ = false;
};

}  // namespace hardware::amd_r600
