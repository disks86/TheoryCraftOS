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

#pragma once
#include <stdint.h>
#include "Hardware/Clock/IClock.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Soc21/AmdCarveOut.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Soc21/AmdGfx11Firmware.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Soc21/AmdGfx11Rings.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Soc21/AmdPsp13.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Soc21/AmdVmHub.hpp"
#include "Hardware/VideoCodec/AMD/AmdIpDiscovery.hpp"
#include "Hardware/VideoCodec/AMD/AmdVcn1.hpp"

namespace hardware {

// The graphics engine of a graphics 11.5 APU (Strix Point, Strix Halo, Krackan) brought up the way amdgpu does with PSP loading: the PSP's ring,
// the table of contents, the trusted memory region, every SDMA, CP, MES, IMU and RLC image, RLC autoload, and the wait until the RLC says the
// engine has booted (RLC_RLCS_BOOTLOAD_STATUS) with the command processor idle (CP_STAT). Then gfx_v11_0_hw_init's next steps for the kernel's own
// rings (AmdGfx11Rings): the graphics hub, the RLC's clear state, then the MES as amdgpu runs graphics 11 (its KIQ on pipe 1 maps the scheduler
// on pipe 0, which maps the kernel's gfx and compute queues), or the MEC's KIQ when the MES does not come up; the gfx rings, a compute queue with
// an IB and a shader dispatch, and SDMA 0, each with its test. Interrupts are not set up yet.
class AmdGfx11Device {
 public:
  enum class Step : uint8_t { None, Blocks, Memory, Psp, Toc, Tmr, Firmware, Autoload, Smu, Bootload, GraphicsHub, ClearState, KiqRing, KiqTest, GfxRing, GfxTest, ComputeRing, ComputeTest, ComputeIb, Dispatch, SdmaRing, SdmaTest, UserQueue, Draw, Mes, Done };
  static const char* step_name(Step step);

  struct Report {
    Step step = Step::None;           // the step that failed, or Done
    AmdPspError error = AmdPspError::None;
    uint32_t psp_status = 0;          // the PSP's answer to the command that failed
    uint32_t sos_version = 0;         // the trusted OS's sign of life (C2PMSG_81: a counter that keeps moving while it runs, not a version)
    uint32_t tmr_bytes = 0;           // what LOAD_TOC asked for
    uint64_t tmr_mc = 0;
    uint32_t images = 0;              // images the PSP took
    const char* image = "";           // the one it refused
    uint32_t bootload_status = 0, cp_stat = 0;   // as last read
    uint64_t microseconds = 0;        // the whole bring-up
    uint32_t smu_response = 0;        // the SMU's answer to EnableGfxImu (1: done)
    uint32_t psp_mailbox = 0, psp_wptr = 0;   // C2PMSG_64 and C2PMSG_67 when it ended
    AmdVmHubState hub_before, hub_after;   // the memory hub as the firmware left it, and after the bring-up (its first fault, if any)
    AmdVmHubState gfxhub_before, gfxhub_after;   // the same for the graphics hub
    uint64_t gc_base0 = 0, gc_base1 = 0;   // graphics' register bases
    AmdGfx11Rings::Error ring_error = AmdGfx11Rings::Error::None;
    AmdGfx11Rings::Status kiq, gfx, sdma;  // the ring tests (KIQ and gfx: SCRATCH_REG0 through the CP; sdma: a dword written to memory)
    // The compute queue: its ring test, the IB test (WRITE_DATA to memory, then a fence) and the shader dispatch; tried whenever the KIQ runs.
    AmdGfx11Rings::Status compute_load, compute, ib, dispatch;   // compute_load: the queue's HQD once loaded
    bool gfx_tested = false, compute_tested = false, ib_tested = false, dispatch_tested = false;
    bool sdma_tested = false;              // (SDMA is tried even when the gfx ring failed)
    // The MES (tried first, as amdgpu runs graphics 11): how far it got, and its KIQ's test. If it failed, the MEC's KIQ was used instead and
    // `kiq` is that one's test; the MES's failure is then reported only if nothing else failed.
    AmdGfx11Rings::MesReport mes;
    AmdGfx11Rings::Status mes_kiq;
    bool mes_tried = false, mes_used = false;
    AmdGfx11Rings::UserQueueReport user;   // the user-queue self-test (with the MES and a doorbell page)
    bool user_tried = false;
    AmdGfx11Rings::DrawReport draw;       // the draw self-test (a triangle through the NGG pipeline on the gfx ring)
    bool draw_tried = false;
    bool doorbells = false;                // the doorbell page was mapped
    uint32_t nbio_doorbell_before = 0, nbio_doorbell_after = 0;   // RCC_DEV0_EPF0_0_RCC_DOORBELL_APER_EN
  };

  // Where the video memory is: the GPU's addresses (MMHUB FB_LOCATION) and the system address of its start (FB_OFFSET).
  struct VideoMemory {
    uint64_t fb_start = 0, fb_end = 0, system_base = 0;
  };

  // `registers` reach the register BAR (bar_dwords of it); the discovery table gives the block bases. Everything must outlive the device.
  AmdGfx11Device(IVcnRegisters& registers, uint64_t bar_dwords, const AmdIpDiscoveryInfo& discovery, AmdCarveOut& memory, const IClock* clock)
      : regs_(registers),
        bar_dwords_(bar_dwords),
        discovery_(discovery),
        memory_(memory),
        clock_(clock),
        psp_(registers, mp0_base(discovery), memory, clock),
        rings_(registers, bar_dwords, gc_bases(discovery), memory, clock) {}
  ~AmdGfx11Device() { stop(); }
  AmdGfx11Device(const AmdGfx11Device&) = delete;
  AmdGfx11Device& operator=(const AmdGfx11Device&) = delete;

  // Graphics 11.5 with MP0 13.0/14.0 (the PSP 13 interface): the parts this device knows.
  static bool supported(const AmdIpDiscoveryInfo& discovery);

  [[nodiscard]] Report start(const AmdGfx11Files& files, ConstByteView toc_file, const VideoMemory& memory);
  // The first page of the doorbell BAR (BAR 2), before start(): amdgpu hands write pointers over through it.
  void set_doorbells(const MmioRegion& page) {
    rings_.set_doorbells(page);
    doorbells_ = page.valid();
  }
  // Halts the rings' engines and takes the PSP's ring down (before the system lets go of the GPU).
  void stop();
  bool running() const { return running_; }
  // The rings for the graphics device's draws (AmdGfx11Rings::draw), while the engine runs and its draw self-test passed; null otherwise.
  // One caller at a time (Gfx11GraphicsDevice sits behind the render node's ScheduledDevice).
  AmdGfx11Rings* draw_rings() { return running_ && draw_ok_ ? &rings_ : nullptr; }

 private:
  static uint64_t mp0_base(const AmdIpDiscoveryInfo& discovery);
  static AmdGfx11Rings::Bases gc_bases(const AmdIpDiscoveryInfo& discovery);
  // smu_msg_v1_send_msg on the SMU 14.0.0 mailbox (MP1 C2PMSG_66 message, _82 argument, _90 response): the response, 0 if none came.
  uint32_t smu_message(uint16_t message, uint32_t argument, bool wait_previous);
  bool register_address(uint16_t hw_id, uint8_t segment, uint32_t offset, uint32_t* dword) const;
  uint64_t now() const { return clock_ ? clock_->now_us() : 0; }

  IVcnRegisters& regs_;
  uint64_t bar_dwords_;
  const AmdIpDiscoveryInfo& discovery_;
  AmdCarveOut& memory_;
  const IClock* clock_;
  AmdPsp13 psp_;
  AmdGfx11Rings rings_;
  // Pages for user queues: their address spaces' tables, MQDs and MES contexts.
  static constexpr uint32_t kUserPoolPages = 64;
  AmdCarvePagePool user_pool_;
  // Both hubs' TLB flush for a process's VMID (gmc_v11_0_flush_gpu_tlb_pasid with all_hub): the graphics hub, then the memory hub.
  class HubFlusher final : public AmdTlbFlusher {
   public:
    explicit HubFlusher(AmdGfx11Device& device) : device_(device) {}
    [[nodiscard]] bool flush_vmid(uint32_t vmid, uint32_t flush_type) override;

   private:
    AmdGfx11Device& device_;
  };
  AmdVmHubLayout layout_;
  bool running_ = false;
  bool draw_ok_ = false;
  bool hub_on_ = false;
  bool gfxhub_on_ = false;
  bool doorbells_ = false;
  uint64_t mmhub_base_ = 0;
};

}  // namespace hardware
