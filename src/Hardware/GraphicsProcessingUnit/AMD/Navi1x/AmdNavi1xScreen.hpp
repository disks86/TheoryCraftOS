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

// The Navi 1x screen (DriverArchitecture.md 4.2; Navi1x.md 12; DisplayCore.md 7.3, 11.6, 12.4, 12.5, 15.1, 15.6): the IGraphicsProcessingUnit
// and IMonitorSource of the device's display() over the running AmdNavi1xDisplayEngine.
//
//   - Connectors: one per board link (AmdNavi1xDisplayVbios's display_links). The sense is the HPD pin's debounced state (a link without
//     an HPD pin is taken as connected when its EDID answers). DP: the receiver capabilities (DPCD 0x000..) and the EDID over the AUX
//     engine of the link's DDC line (I2C over AUX); HDMI and DVI: the EDID over the DDC line through the video BIOS.
//   - Modes: the EDID's detailed timings (the first is the preferred one), each kept when the link can carry it (DP: a lane count and
//     rate of the sink's capabilities, DpLinkConfig::choose at 24 bits per pixel; HDMI TMDS up to 340 MHz; DVI single link up to
//     165 MHz), the plan of AmdNavi1xScanout exists for it and its surface fits; with none, the DMT modes 1024x768, 800x600 and 640x480
//     at 60 Hz.
//   - Lighting (7.3 through AmdDisplayStream::light): OTG/OPP/pipe 0, the link's DIG, stream encoder and PHY; raise_clocks asks the SMU for
//     hard minima (DCEFCLK at the top clock state, DISPCLK, PIXCLK, PHYCLK), sets DISPCLK and DPPCLK through DENTIST to the lowest
//     divider at or above 115 % of the pixel clock (at most the top state's display clock), programs the DLG/TTU and request-size values
//     of the plan, and every HUBBUB watermark set at its maximum (DisplayCore.md 11.6's conservative values for one display);
//     train_link runs DpLinkTrainer over the AUX channel with the DIG's training patterns and the video BIOS's drive settings;
//     lower_clocks keeps the clocks (nothing is lowered while one display is lit). Then NumOfDisplays 1.
//   - Drawing: a shadow copy in system memory (FramebufferGpu), copied to the VRAM surface by present(); the surface is linear ARGB8888
//     at the MC address the device allocated (no display VM context: an open gap).
//
// The screen outlives the device's engines: the device detaches it before the display engine stops (stop, suspend, a reset) and
// attaches it again once the engine runs, which lights the same connector and mode again and shows the shadow copy.
//
// Threads: every entry point takes the screen's mutex, except present() after take_over_for_panic() (the other cores may hold it for
// ever) and note_hotplug(), which only sets an atomic flag and may run on the interrupt thread.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdModeSet.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Dpcd.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/DpLinkTrain.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayAux.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayStream.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xDisplayEngine.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xDisplayVbios.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xScanout.hpp"
#include "Hardware/GraphicsProcessingUnit/FramebufferGpu.hpp"
#include "Hardware/Monitor/IMonitorSource.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/ByteBuffer.hpp"
#include "Utility/UniquePointer.hpp"

namespace hardware::amd_navi1x {

inline constexpr uint32_t kScreenMaxModes = 8;
inline constexpr uint32_t kScreenEdidBytes = 512;   // the base block and up to three extensions
inline constexpr uint32_t kScreenOtg = 0;            // OTG, OPP, HUBP/DPP pipe and MPCC tree 0
inline constexpr uint32_t kScreenBpc = 8;
inline constexpr uint32_t kScreenHdmiMaxKhz = 340'000;   // TMDS without scrambling (SCDC is not written: open gap)
inline constexpr uint32_t kScreenDviMaxKhz = 165'000;    // single link (the board's DVI links are single-link PHYs)

// The scan-out surface the device allocated in VRAM.
struct ScreenMemory {
  ByteView surface;             // the CPU's view of it (kScanoutSurfaceBytes)
  uint64_t surface_mc = 0;      // its MC address, what HUBP fetches
  uint64_t bus_address = 0;     // its address in the VRAM BAR (0 when not known)
  uint64_t vram_bytes = 0;
  bool has_pci = false;
  PciAddress pci;
};

// What the running display gives the screen (all must stay valid until detach()).
struct ScreenAttachment {
  AmdNavi1xDisplayEngine* engine = nullptr;           // started
  amd_display::IAmdDisplayVbios* vbios = nullptr;
  IAmdNavi1xDisplayLinkControl* links_control = nullptr;
  IAmdNavi1xDisplaySmu* smu = nullptr;                // null: no SMU (the clocks stay where the firmware left them)
  const DisplayLinks* links = nullptr;
  uint32_t dccg_reference_khz = 0;                    // the crystal (7.2 step 4)
  uint32_t dentist_vco_khz = 0;                       // 15.1
  ScreenMemory memory;
};

// Why the last light or probe did not happen.
enum class ScreenStatus : uint8_t {
  kOk,
  kDetached,        // no running display engine
  kNoDisplay,       // nothing connected, or no mode of a connected sink can be driven
  kOutOfMemory,
  kNoBoundingBox,   // the engine has no DCN 2.0 constants (Cyan Skillfish)
  kReference,       // the DCHUB reference clock could not be read
  kPlan,            // AmdNavi1xScanout refused the mode (`plan_status`)
  kClocks,          // DENTIST or the SMU refused a clock
  kWatermarks,
  kDlg,             // amd_display_program_dlg_ttu refused the values
  kAux,             // the DP AUX engine could not be set up
  kTraining,        // DP link training failed (`training`)
  kStream,          // AmdDisplayStream::light failed (`stream_status`)
  kUnsupported,     // an eDP or LVDS link (panel power sequencing is not driven: open gap)
};
const char* screen_status_name(ScreenStatus status);

class AmdNavi1xScreen final : public FramebufferGpu, public IMonitorSource {
 public:
  AmdNavi1xScreen(allocators::IAllocator& allocator, driver::ITimeSource& time, const char* name);
  ~AmdNavi1xScreen() = default;
  AmdNavi1xScreen(const AmdNavi1xScreen&) = delete;
  AmdNavi1xScreen& operator=(const AmdNavi1xScreen&) = delete;

  // Binds the screen to a running engine and probes the connectors; when it was lit before detach(), lights the same connector and
  // mode again (the first usable mode of the primary sink otherwise) and shows the shadow copy. False when it could not light anything
  // that was lit before (last_status() says why).
  [[nodiscard]] bool attach(const ScreenAttachment& attachment);
  // The output put out (15.6) when lit, then the engine forgotten. The shadow copy, the connector and the mode are kept.
  void detach();
  bool attached() const;

  // --- IHardware
  const char* name() const override { return name_; }
  // The primary connector lit at its first usable mode (preferred first). True at once when already lit.
  bool initialize() override;
  void shutdown() override { detach(); }

  // --- IGraphicsProcessingUnit
  uint32_t mode_count() const override;
  bool mode_info(uint32_t index, DisplayMode* out) const override;
  uint32_t current_mode() const override;
  // Lights the primary connector at mode `index`; on a failure the previous mode is lit again.
  bool set_mode(uint32_t index) override;
  void present() override;
  // FramebufferGpu's drawing under the screen's mutex (as present()): a mode change replaces the shadow copy, and a drawing thread must
  // not reach the old one. After take_over_for_panic() they draw without it.
  void put_pixel(uint32_t x, uint32_t y, uint32_t color) override;
  void fill_rect(uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t color) override;
  void copy_rect(uint32_t src_x, uint32_t src_y, uint32_t dst_x, uint32_t dst_y, uint32_t w, uint32_t h) override;
  void clear(uint32_t color) override;
  void blit(uint32_t x, uint32_t y, uint32_t w, uint32_t h, const uint32_t* pixels, uint32_t pitch_pixels) override;
  bool read_screen(ArrayView<uint32_t> out) const override;
  void draw_char(uint32_t x, uint32_t y, char c, uint32_t fg, uint32_t bg) override;
  void draw_text(uint32_t x, uint32_t y, const char* text, uint32_t fg, uint32_t bg) override;
  void take_over_for_panic() override { __atomic_store_n(&panic_, true, __ATOMIC_RELEASE); }
  IMonitorSource* monitor_source() override { return this; }
  bool pci_location(PciAddress* out) const override;
  bool framebuffer_range(uint64_t* base, uint64_t* bytes) const override;
  bool video_memory(uint64_t* total_bytes, uint64_t* used_bytes) const override;

  // --- IMonitorSource
  uint32_t connector_count() const override;
  bool connector_info(uint32_t connector, ConnectorInfo* out) const override;
  uint32_t read_edid(uint32_t connector, ByteView out) override;
  bool refresh_connectors() override;
  bool mode_available(uint32_t connector, uint32_t width, uint32_t height) const override;
  uint32_t device_modes(uint32_t connector, MonitorMode* out, uint32_t capacity) const override;
  bool set_display_mode(uint32_t connector, uint32_t width, uint32_t height) override;

  // An HPD interrupt was seen (any thread, no lock): the next refresh_connectors() probes again.
  void note_hotplug() { __atomic_store_n(&hotplug_, true, __ATOMIC_RELEASE); }
  bool hotplug_pending() const { return __atomic_load_n(&hotplug_, __ATOMIC_ACQUIRE); }

  // For the boot log and the tests.
  bool lit() const;
  uint32_t primary_connector() const;   // kMaxDisplayLinks when nothing is lit
  ScreenStatus last_status() const;
  ScanoutStatus last_plan_status() const;
  amd_display::AmdDisplayStatus last_stream_status() const;
  DpLinkTrainer::Result last_training() const;

 private:
  struct Mode {
    CrtcMode crtc;
    ScanoutPlan plan;
    uint32_t dispclk_khz = 0;                // DISPCLK and DPPCLK (one DENTIST divider for both)
    uint32_t lb_config = 0;                  // the line buffer's MEMORY_CONFIG
    uint8_t lanes = 0, link_rate_code = 0;   // DP
  };
  struct Sink {
    bool connected = false;
    bool dp = false;              // the link is DisplayPort and a DPCD answered
    bool hdmi = false;            // an HDMI sink (a CTA HDMI block); false: DVI rules on an HDMI connector
    Dpcd::Capabilities caps;
    uint32_t edid_bytes = 0;
    uint8_t edid[kScreenEdidBytes] = {};
    bool preferred = false;       // modes[0] is the EDID's preferred timing
    uint32_t mode_count = 0;
    Mode modes[kScreenMaxModes];
  };
  class StreamHooks;
  class Transmitter;
  class DdcBus;

  [[nodiscard]] bool refresh_locked();
  void probe_sink(uint32_t connector);
  void build_modes(uint32_t connector);
  [[nodiscard]] bool fill_mode(uint32_t connector, const CrtcMode& crtc, Mode* out);
  [[nodiscard]] uint32_t choose_primary() const;
  [[nodiscard]] int32_t find_mode(uint32_t connector, uint32_t width, uint32_t height) const;
  [[nodiscard]] amd_display::AmdDisplaySignal signal_of(uint32_t connector) const;
  [[nodiscard]] bool light(uint32_t connector, uint32_t mode);
  [[nodiscard]] bool light_once(uint32_t connector, uint32_t mode);
  void put_out_locked();
  void build_config(uint32_t connector, const Mode& mode, amd_display::AmdDisplayStreamPlane* plane, amd_display::AmdDisplayStreamConfig* out) const;
  [[nodiscard]] ScreenStatus raise_clocks(const Mode& mode);
  [[nodiscard]] ScreenStatus train(uint32_t connector, const Mode& mode);
  [[nodiscard]] bool aux_ready(uint32_t connector);
  void present_locked();
  [[nodiscard]] bool attached_locked() const { return attachment_.engine != nullptr; }

  allocators::IAllocator& allocator_;
  driver::ITimeSource& time_;
  const char* name_;
  ByteBuffer shadow_;

  mutable kernel::Mutex mutex_;
  ScreenAttachment attachment_;
  // DisplayCore objects over the attached engine's registers (rebuilt by attach()).
  UniquePointer<amd_display::AmdDisplayStream> stream_;
  UniquePointer<amd_display::AmdDisplayAux> aux_;
  uint32_t dchub_reference_khz_ = 0;
  uint32_t aux_ready_ = 0;          // links whose AUX engine was set up since attach()
  uint32_t connector_count_ = 0;
  Sink sinks_[kMaxDisplayLinks];
  bool lit_ = false;
  bool relight_ = false;            // lit when detached: attach() lights primary_/current_ again
  uint32_t primary_ = kMaxDisplayLinks;
  uint32_t current_ = 0;
  amd_display::AmdDisplayStreamConfig lit_config_;   // what put_out takes down (its planes point at lit_plane_)
  amd_display::AmdDisplayStreamPlane lit_plane_;
  uint32_t lit_width_ = 0, lit_height_ = 0;   // the lit (or last lit) mode's size, to find it again after a probe
  bool counted_ = false;            // NumOfDisplays 1 was sent
  ScreenStatus last_ = ScreenStatus::kDetached;
  ScanoutStatus plan_status_ = ScanoutStatus::kOk;
  amd_display::AmdDisplayStatus stream_status_ = amd_display::AmdDisplayStatus::Ok;
  DpLinkTrainer::Result training_ = DpLinkTrainer::Result::Trained;
  bool panic_ = false;
  bool hotplug_ = false;
};

}  // namespace hardware::amd_navi1x
