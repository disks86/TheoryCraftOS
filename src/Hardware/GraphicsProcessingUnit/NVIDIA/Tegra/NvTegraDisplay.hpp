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

// The platform display of a Tegra20-194 (D15; docs/Hardware/Nvidia/Tegra.md 1.2, 3.4, 4.2, 6.4, 7.2, 7.3, 12, 15.6; DriverArchitecture.md 4.2), built by
// the host1x instance from the devicetree once host1x runs (the heads' vsync syncpoints are host1x syncpoints):
//   - the display hub (`nvidia,tegra186-display` / `-194-display`) on nvdisplay chips, before any head;
//   - the heads (`nvidia,tegraN-dc`, the pipe from `nvidia,head`, else the node's place among the DCs), each with a vsync syncpoint (7.2 step 3); the
//     Tegra20 DC1 coupled to DC0. Each head is powered up and down once at start, which takes it through its reset: on HW01/02 the boot loader's
//     vblank syncpoints 26 + pipe are given back to the allocator then (6.4);
//   - the SORs (`-sor`, Tegra210 `-sor1`; the index from `nvidia,interface` on nvdisplay, the crossbar from `nvidia,xbar-cfg`) with the DPAUX block
//     their `nvidia,dpaux` phandle names, and the eDP panel of `nvidia,panel`: a SOR with an AUX channel is DisplayPort, or eDP with a panel; one
//     without is HDMI (or LVDS with a panel, which is not offered: below);
//   - the HDMI block of Tegra20-124 (`-hdmi`).
// The connectors go to one NvTegraDisplayDevice on the head of pipe 0, which the instance offers as its display().
//
// Not built, and why (status file, open gaps): the RGB output, DSI (with its MIPI calibration) and LVDS drive panels whose timings are in child nodes
// of the devicetree (`display-timings`, `panel-timing`) or in a panel driver's table, neither of which the platform bus gives (integration request); an
// HDMI connector's DDC is a Tegra I2C controller and its hot-plug pin a GPIO, which no service provides, so HDMI connectors are listed but find no monitor
// until one does; HDCP is built by nobody because no upper interface asks for content protection. Tegra234/264 (the DCE, D16) is not this class.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/DriverRegistry.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraAuxBridge.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraDc.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraDisplayDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraDisplayHub.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraDisplayOutput.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraDpaux.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraHdmi.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraSor.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraSyncpoints.hpp"
#include "Utility/FixedString.hpp"
#include "Utility/UniquePointer.hpp"

namespace hardware::nv_tegra {

// An eDP panel node (`simple-panel` style): its "power" supply around the link. Its `enable-gpios` and backlight node are not driven (no GPIO or PWM
// service: they stay as the boot loader left them; the SOR's own PWM drives the eDP backlight, 12.11).
class NvTegraPanel final : public INvTegraSorPanel {
 public:
  NvTegraPanel(const driver::PlatformDevice& node, driver::IResourceControl* resources) : node_(node), resources_(resources) {}
  int prepare() override;
  int enable() override { return 0; }   // the enable pin and the backlight are the boot loader's (above)
  void disable() override {}
  void unprepare() override;
  bool powered() const { return powered_; }

 private:
  const driver::PlatformDevice& node_;
  driver::IResourceControl* resources_;
  bool powered_ = false;
};

// Whether a node is a display controller (a DC head, "nvidia,tegra<n>-dc").
bool is_display_head_node(const driver::PlatformDevice& node);

class NvTegraDisplay {
 public:
  static constexpr uint32_t kMaxHeads = 3, kMaxSors = 4, kMaxDpaux = 4;

  struct Config {
    driver::DriverServices services;
    const NvTegraSocInfo* soc = nullptr;
    NvTegraSyncpoints* syncpoints = nullptr;   // the running host1x's
    NvTegraIovaSpace* shared = nullptr;        // the shared domain of the host1x clients (9.1; null: no IOMMU); outlives the display
  };

  NvTegraDisplay() = default;
  ~NvTegraDisplay() { stop(); }
  NvTegraDisplay(const NvTegraDisplay&) = delete;
  NvTegraDisplay& operator=(const NvTegraDisplay&) = delete;

  // Builds and starts everything the bus describes. False when there is nothing to show on (no head, no connector, Tegra234/264) or the display device
  // could not start; status() says which. Nothing stays powered or allocated after false.
  [[nodiscard]] bool start(const Config& config);
  void stop();
  // System sleep: the device stops touching the hardware, the outputs are taken down, then the heads, then the AUX blocks; resume() in reverse.
  void suspend();
  [[nodiscard]] bool resume();

  IGraphicsProcessingUnit* display() { return running_ ? device_.get() : nullptr; }
  NvTegraDisplayDevice* device() { return running_ ? device_.get() : nullptr; }
  bool running() const { return running_; }
  // The bus describes a display at all (a DC, hub, SOR or HDMI node): when not, start() fails and nobody needs to hear why.
  bool described() const { return described_; }
  const char* status() const { return status_.c_str(); }
  uint32_t head_count() const { return head_count_; }
  NvTegraDc* head(uint32_t pipe) { return pipe < kMaxHeads && heads_[pipe] ? &heads_[pipe]->dc : nullptr; }
  Optional<uint32_t> head_syncpoint(uint32_t pipe) const;
  uint32_t sor_count() const { return sor_count_; }
  NvTegraSor* sor(uint32_t n) { return n < kMaxSors && sors_[n] ? &sors_[n]->sor : nullptr; }
  NvTegraDpaux* dpaux(uint32_t n) { return n < kMaxDpaux && dpaux_[n] ? &dpaux_[n]->aux : nullptr; }
  NvTegraHdmi* hdmi() { return hdmi_ ? &hdmi_->hdmi : nullptr; }
  NvTegraSyncpoints* syncpoints() const { return config_.syncpoints; }

 private:
  struct HeadSlot {
    driver::MmioRegisterSpace storage;
    NvTegraDc dc;
    Optional<uint32_t> syncpoint;
    const driver::PlatformDevice* node = nullptr;
  };
  struct DpauxSlot {
    driver::MmioRegisterSpace storage;
    NvTegraDpaux aux;
    const driver::PlatformDevice* node = nullptr;
    UniquePointer<NvTegraDpauxDdc> ddc;
    UniquePointer<NvTegraSorAuxChannel> channel;
  };
  struct SorSlot {
    driver::MmioRegisterSpace storage;
    NvTegraSor sor;
    UniquePointer<NvTegraPanel> panel;
    UniquePointer<NvTegraSorDpOutput> dp;
    UniquePointer<NvTegraSorHdmiOutput> hdmi;
    FixedString<12> name;
  };
  struct HdmiSlot {
    driver::MmioRegisterSpace storage;
    NvTegraHdmi hdmi;
    UniquePointer<NvTegraHdmiBlockOutput> output;
  };

  [[nodiscard]] bool build_hub();
  void build_heads();
  void build_dpaux_and_sors();
  void build_hdmi();
  [[nodiscard]] DpauxSlot* dpaux_for(const driver::PlatformDevice& node);
  [[nodiscard]] bool add_outputs();
  void release_vblank_reservations();
  driver::IRegisterSpace* map(const driver::PlatformDevice& node, driver::MmioRegisterSpace& storage);
  bool fail(const char* why);
  void note(const char* what);

  Config config_;
  bool running_ = false;
  bool described_ = false;
  bool suspended_ = false;
  UniquePointer<NvTegraDisplayHub> hub_;   // nvdisplay; made anew by every start (its heads are this start's)
  UniquePointer<HeadSlot> heads_[kMaxHeads];
  uint32_t head_count_ = 0;
  UniquePointer<DpauxSlot> dpaux_[kMaxDpaux];
  uint32_t dpaux_count_ = 0;
  UniquePointer<SorSlot> sors_[kMaxSors];
  uint32_t sor_count_ = 0;
  UniquePointer<HdmiSlot> hdmi_;
  UniquePointer<NvTegraDisplayDevice> device_;
  const driver::PlatformDevice* attached_head_ = nullptr;   // the head attached to the shared domain (detached by stop())
  uint32_t dp_names_ = 0, edp_names_ = 0, hdmi_names_ = 0;
  FixedString<160> status_;
};

}  // namespace hardware::nv_tegra
