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

// The display engine as a block of the GFX10.3 bring-up (docs/Hardware/AMD/Navi2x.md 7.1 step 4: after the SMU, before the graphics
// core; 12; 15.7; 18 item 10), over AmdNavi2xDisplayEngine (DisplayCore.md 7.2, 8.1):
//   software init  the DMCUB file the PSP's software init read (its place in the list is after the PSP's), the DMCUB buffer of 8.1
//                  ("Memory regions", sized for the file and the VBIOS image) and the SMU's watermark table, both in CPU-visible VRAM;
//   hardware init  the engine's start: the DMCUB boot with the PSP-loaded inst_const and the PSP version, 7.2 steps 1 to 15 (step 14
//                  talks to the PMFW, which phase 2 started just before), the HPD pins;
//   suspend        15.7 / DisplayCore.md 15.6: the engine's suspend (interrupts off, pins disabled, the DMCUB stopped and in reset). The
//                  sequencer suspends display blocks first (15.7 step 2, "display first"), and does so for S3 and S0ix alike (15.7 step
//                  3: display is among the blocks suspended normally);
//   resume         the engine's start again with the same setup; the sequencer resumes display blocks last, after every other block;
//   hardware fini  the engine's stop; software fini gives both buffers back.
// Gating: DCN's own power gating is part of the 7.2 bring-up (DisplayCore's allow_power_gating); 15.3 lists no display clock- or
// power-gating feature for the GFX10.3 chips, so the late gating requests change nothing here.
//
// Threads: driven by the bring-up's sequencer, one call at a time. The engine's interrupt path (handle_interrupt) runs on the interrupt
// thread while the engine runs, as AmdNavi2xDisplayEngine.hpp says.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreBringUp.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xDisplayEngine.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xSmu.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::amd_navi2x {

// What the display block needs from the other blocks: the PSP block's DMCUB file and the PSP version (AmdNavi2xFirmwareBlock.hpp).
class IDisplayPlatform {
 public:
  virtual ConstByteView dmcub_file() const = 0;
  virtual uint32_t psp_version() const = 0;

 protected:
  constexpr IDisplayPlatform() = default;
  ~IDisplayPlatform() = default;
};

// The board's display facts the engines read from the VBIOS before the bring-up (AmdNavi2xDisplayVbios: 12.16, 12.5, 12.15).
struct DisplayBlockConfig {
  uint32_t crystal_khz = 0;        // the DCCG reference (7.2 step 4)
  uint32_t dentist_vco_khz = 0;    // 15.1
  DisplayLinks links;              // copied into the block
  ConstByteView vbios;             // the VBIOS image (DMCUB window 3); must outlive the block
  bool seamless_boot = false;      // keep the firmware's display (7.2 step 8)
};

// Where the block stopped. kNone: no failure.
enum class DisplayBlockStep : uint8_t {
  kNone,
  kConfig,          // a configuration the engine cannot use (no crystal or VCO), or hardware init before software init
  kNoFirmware,      // the PSP read no DMCUB file
  kFirmware,        // the DMCUB file is refused by DisplayCore's parser or its windows do not fit (dmub_buffer_bytes)
  kOutOfMemory,     // the DMCUB buffer or the watermark table
  kStart,           // the engine's start (engine_report() names its step)
  kSuspend,         // the engine was not running at suspend
  kResume,          // the engine's start at resume
};
const char* display_block_step_name(DisplayBlockStep step);

// The DMCUB buffer's alignment (DisplayCore.md 8.1: the windows are 256-byte aligned) and the watermark table's (a page: the PMFW's
// table transfer reads it by MC address).
inline constexpr uint64_t kDmubBufferAlignment = 4096;
inline constexpr uint64_t kWatermarkTableAlignment = 4096;

class AmdNavi2xDisplayBlock final : public amd_core::IAmdBlock {
 public:
  // `engine`, `memory` and `platform` outlive the block; the configuration is copied (its VBIOS bytes are not).
  AmdNavi2xDisplayBlock(AmdNavi2xDisplayEngine& engine, IFwMemory& memory, IDisplayPlatform& platform, const DisplayBlockConfig& config)
      : engine_(engine), memory_(memory), platform_(platform), config_(config) {}
  AmdNavi2xDisplayBlock(const AmdNavi2xDisplayBlock&) = delete;
  AmdNavi2xDisplayBlock& operator=(const AmdNavi2xDisplayBlock&) = delete;
  ~AmdNavi2xDisplayBlock() {
    hw_fini();
    sw_fini();
  }

  // --- IAmdBlock
  amd_core::BlockGroup group() const override { return amd_core::BlockGroup::kDisplay; }
  [[nodiscard]] bool sw_init() override;
  [[nodiscard]] bool hw_init() override;
  [[nodiscard]] bool late_init() override { return true; }
  void set_clock_gating(bool enable) override { (void)enable; }   // no display feature in 15.3 (see above)
  void set_power_gating(bool enable) override { (void)enable; }
  [[nodiscard]] bool suspend() override;
  [[nodiscard]] bool resume() override;
  void hw_fini() override { engine_.stop(); }
  void sw_fini() override;

  DisplayBlockStep step() const { return step_; }
  // The engine's report of the last start (hardware init or resume).
  const DisplayEngineReport& engine_report() const { return report_; }
  amd_display::AmdDisplayStatus engine_status() const { return status_; }
  AmdNavi2xDisplayEngine& engine() { return engine_; }
  const DisplayBlockConfig& config() const { return config_; }
  const amd_fw::GpuBuffer& dmub_buffer() const { return dmub_; }
  const amd_fw::GpuBuffer& watermark_table() const { return watermarks_; }
  bool running() const { return engine_.running(); }

 private:
  [[nodiscard]] bool fail(DisplayBlockStep step) {
    step_ = step;
    return false;
  }
  [[nodiscard]] DisplayEngineSetup setup();

  // The HDP flush of the engine's watermark table (IDisplayWriteFlush over the GPU memory).
  class Flush final : public IDisplayWriteFlush {
   public:
    explicit Flush(IFwMemory& memory) : memory_(memory) {}
    void flush_cpu_writes() override { memory_.hdp_flush(); }

   private:
    IFwMemory& memory_;
  };

  AmdNavi2xDisplayEngine& engine_;
  IFwMemory& memory_;
  IDisplayPlatform& platform_;
  DisplayBlockConfig config_;
  Flush flush_{memory_};
  ConstByteView dmcub_file_;     // the PSP's copy, valid until the PSP's software fini (which runs after this block's)
  uint32_t psp_version_ = 0;
  amd_fw::GpuBuffer dmub_;
  amd_fw::GpuBuffer watermarks_;
  DisplayEngineReport report_;
  amd_display::AmdDisplayStatus status_ = amd_display::AmdDisplayStatus::Ok;
  DisplayBlockStep step_ = DisplayBlockStep::kNone;
};

}  // namespace hardware::amd_navi2x
