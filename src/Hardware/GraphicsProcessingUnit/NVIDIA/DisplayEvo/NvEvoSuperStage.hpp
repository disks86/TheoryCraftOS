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

// The supervisor's stage work (docs/Hardware/Nvidia/DisplayEvo.md 12.3): stage 1 runs the OffInt1 script of the OR each changing head is
// leaving; stage 2 runs OffInt2 (2.0), programs the VPLL of every head whose clock changes through the VBIOS services (2.1), and attaches
// the new OR (2.2, 12.3.3: LVDS override, OnInt2, RG divider, DP transfer unit and watermark, OR clock, G94 workaround); stage 3 runs
// OnInt3 and the stage 3 workaround. Every stage is released, also when it had nothing to do or a step failed (12.3.2: an unreleased
// clock change locks the engine up).
//
// Context (12.3.2, H6): the interrupt bit is acknowledged in the fast routine (NvEvoIrq); run() is called from the deferred work, where
// scripts and the 2 s OR polls may sleep. NvEvoSuperSink connects the two. The object is used by one thread at a time (the deferred
// routine is serialized by NvEvoIrq); set_dp_link() must not race run(): the owner calls it from the same deferred context or while no
// supervisor can be pending (before the core UPDATE that starts one).
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoBios.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoChip.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoIrq.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoOutput.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoStatus.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoSupervisor.hpp"

namespace hardware::nv_evo {

// The trained DP link of an output (12.7.4), which stage 2.2 needs for the transfer unit and watermark (12.7.6).
struct NvEvoDpLinkConfig {
  uint8_t lanes = 0;   // 0: no link
  uint8_t bw = 0;      // DPCD link-rate code
  bool enhanced_framing = false;
};

// An OR found driving a head in the armed or assembly state, and the DCB output it belongs to.
struct NvEvoHeadOr {
  bool found = false;
  NvEvoOrType type = NvEvoOrType::Sor;
  uint32_t index = 0;
  NvEvoOrState state;
  bool has_output = false;   // a DCB entry matches the OR
  uint32_t dcb_index = 0;
  NvEvoDcbOutput output;
};

// What one run() did, for the owner's log and the tests.
struct NvEvoSuperReport {
  uint32_t stage = 0;                // 1 to 3, 0 when the bits named none
  NvEvoSuperHeads heads;
  uint32_t heads_without_or = 0;     // affected heads with no OR in the state the stage reads (12.3.5)
  uint32_t ors_without_output = 0;   // affected heads whose OR matches no DCB output (scripts skipped)
  uint32_t scripts_run = 0;
  uint32_t scripts_missing = 0;      // NotFound from the VBIOS: no IED entry or configuration for the OR
  uint32_t vplls = 0;
  NvEvoStatus first_error = NvEvoStatus::Ok;
};

class NvEvoSuperStage {
 public:
  static constexpr uint32_t kMaxOutputs = 32;

  // `resources` names the heads and ORs that exist (NvEvoEngine::resources()).
  NvEvoSuperStage(driver::IRegisterSpace& bar0, const NvEvoChip& chip, const NvEvoResources& resources, NvEvoOutputs& outputs, INvEvoBios& bios);

  // The trained link of DCB output `dcb_index` (lanes 0 clears it). BadArgument past kMaxOutputs.
  [[nodiscard]] NvEvoStatus set_dp_link(uint32_t dcb_index, const NvEvoDpLinkConfig& link);

  // Runs the stage the bits name (the earliest when several are set) and releases it. Returns the first failure (scripts the VBIOS does
  // not have are counted, not failures); `report`, when given, says what was done.
  [[nodiscard]] NvEvoStatus run(uint8_t stage_bits, NvEvoSuperReport* report = nullptr);

  // The OR that drives `head` in the armed or assembly state, with its DCB output (12.3.3, 12.3.6; GM200+ through the routing, 12.4.3).
  [[nodiscard]] NvEvoStatus head_or(uint32_t head, bool armed, NvEvoHeadOr& out);

 private:
  [[nodiscard]] NvEvoStatus stage1(NvEvoSuperReport& r);
  [[nodiscard]] NvEvoStatus stage2(NvEvoSuperReport& r);
  [[nodiscard]] NvEvoStatus stage3(NvEvoSuperReport& r);
  [[nodiscard]] NvEvoStatus attach(uint32_t head, NvEvoSuperReport& r);
  // Runs one IED script for a head's OR; NotFound is counted, not returned.
  [[nodiscard]] NvEvoStatus script(NvEvoIedScript which, uint32_t head, const NvEvoHeadOr& o, uint8_t protocol, uint8_t link, uint8_t flags,
                                   uint32_t khz, NvEvoSuperReport& r);
  [[nodiscard]] bool match_output(const NvEvoHeadOr& o, uint32_t& dcb_index, NvEvoDcbOutput& out);
  uint32_t head_mask() const;

  driver::IRegisterSpace& bar0_;
  NvEvoChip chip_;
  NvEvoResources resources_;
  NvEvoOutputs& outputs_;
  INvEvoBios& bios_;
  NvEvoDpLinkConfig links_[kMaxOutputs];
};

// The bits per pixel of a head or OR depth code (12.3.6): EVO 0 default (24), 1 16 (4:2:2), 2 18, 3 20 (4:2:2), 4 24 (4:2:2), 5 24, 6 30;
// NVDisplay 1 18, 4 24, 5 30 (other codes 24).
uint32_t nv_evo_depth_bits(NvEvoFamily family, uint8_t code);

// An event sink for the deferred routine (H6): a supervisor stage goes to `stage`, everything (the stage bits included) to `next` when
// given. The last run's report and status are kept for the owner.
class NvEvoSuperSink final : public INvEvoEventSink {
 public:
  NvEvoSuperSink(NvEvoSuperStage& stage, INvEvoEventSink* next) : stage_(stage), next_(next) {}
  void on_display_events(const NvEvoEvents& events) override;
  const NvEvoSuperReport& last_report() const { return report_; }
  NvEvoStatus last_status() const { return status_; }
  uint32_t runs() const { return runs_; }

 private:
  NvEvoSuperStage& stage_;
  INvEvoEventSink* next_;
  NvEvoSuperReport report_;
  NvEvoStatus status_ = NvEvoStatus::Ok;
  uint32_t runs_ = 0;
};

}  // namespace hardware::nv_evo
