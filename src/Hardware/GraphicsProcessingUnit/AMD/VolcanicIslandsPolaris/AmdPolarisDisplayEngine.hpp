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

// The display engine of a GFX8 part (docs/Hardware/AMD/VolcanicIslandsPolaris.md section 12: DCE 10 on Tonga and Fiji, DCE 11.0 on
// Carrizo and Stoney, DCE 11.2 on Polaris, DCE 11.22 on VegaM) brought up through the DisplayCore unit (docs/Hardware/AMD/DisplayCore.md):
//
// - identification: the DisplayCore version from the family and external revision (DisplayCore.md 1.1), which must be the version
//   section 1 of this unit's document gives the chip; the register map of that version (DCE 6 to 11.2: absolute dword addresses);
// - DisplayCore.md 7.1 step 1: the crystal and the default DISPCLK from FirmwareInfo (AtomBios.md 12.11), the connectors of the display
//   object table (AtomBios.md 12.2) with their UNIPHY transmitter, HPD pin (GPIO_Pin_LUT on DC_GPIO_HPD_A, AtomBios.md 12.4) and DDC line;
// - 7.1 steps 2 to 9 through `amd_display::AmdDisplayDceInit` with this unit's VBIOS tables (AmdPolarisDisplayVbios), the eDP / LVDS
//   panels of 12.10 and the DMCU check of 8.3 (the DMCU firmware comes with the VBIOS on DCE: a DMCU that reports state 0 is not used);
// - 12.15 hot plug: every HPD pin of a connector enabled with the connector's debounce, the connect / disconnect interrupt armed on the
//   opposite of the current sense (not for eDP / LVDS panels), the DP short-pulse interrupt on DP connectors; the interrupt handling
//   (acknowledge and re-arm) for the IH source 42 entries that AmdPolarisDisplay decodes;
// - the CRTC timing and graphics surface of 12.2.6 and 9.3 through `amd_display::AmdDisplayDceScanout` (SetCRTC_UsingDTDTiming,
//   EnableCRTC, the surface registers, flips);
// - 12.15 on connect: the EDID over the connector's DDC line (HDMI, DVI) or I2C over AUX (DP, eDP), and the DPCD of a DP sink, through
//   AmdPolarisDdc's channels on the VBIOS tables.
//
// Threads: every public call takes the object's mutex, so the interrupt thread (hot plug) and a mode-setting thread may call it at the
// same time. The VBIOS tables also run under the interpreter's own lock.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomDisplayObjects.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayBringUp.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayDceScanout.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayDmcu.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayHpd.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayPanel.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayRegisterMap.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayVersion.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisBaco.hpp"   // kBiosScratch0 (AtomBios.md 7.5)
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisChip.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisDdc.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisDisplay.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/ByteBuffer.hpp"
#include "Utility/Optional.hpp"

namespace hardware::amd_polaris {

// DC_GPIO_HPD_A (DisplayCore.RegistersDce.md: the same dword on DCE 10, 11.0 and 11.2): the register whose GPIO_Pin_LUT entries name the
// HPD pins (AtomBios.md 12.4).
inline constexpr uint32_t kDcGpioHpdA = 0x488D;
// The connectors one board can describe (the object table has at most 16 device tags of interest; GFX8 boards have up to 6).
inline constexpr uint32_t kMaxDisplayConnectors = 16;
// HPD pins of DCE 10 / 11 (HPD1 to HPD6).
inline constexpr uint32_t kDisplayHpdPins = 6;
// The CRTCs the scan-out tracks (DCE 10 / 11.2 have 6, Carrizo 3, Stoney 2; the register table decides how many exist).
inline constexpr uint32_t kMaxDisplayCrtcs = 6;

enum class DisplayEngineStatus : uint8_t {
  Done,
  NoDisplay,          // the chip has no display engine (Topaz), or an SR-IOV virtual function (the host owns the display)
  NotStarted,         // start() did not complete
  BiosNotReady,       // the video BIOS is not open, or its display tables could not be prepared
  UnknownDisplay,     // DisplayCore names another version than section 1 gives the chip (or none)
  NoFirmwareInfo,     // FirmwareInfo is missing, of an atomfirmware revision, or has no crystal (7.1 step 1)
  NoDisplayPaths,     // the display object table is missing or malformed
  TooManyConnectors,  // more usable paths than kMaxDisplayConnectors
  BadArgument,        // a connector, pin or CRTC that does not exist, or a timing / surface the fields cannot hold
  NotSupported,       // the request needs a path the documents do not program (see the status file)
  Failed,             // a VBIOS table failed
  MissingRegister,    // DisplayCore's table lacks a register the step needs
  Timeout,            // a status bit did not reach its value in time (CRTC blank, DMCU)
  OutOfMemory,
};
const char* display_engine_status_name(DisplayEngineStatus status);
DisplayEngineStatus from_display_status(amd_display::AmdDisplayStatus status);

// One connector of the display object table, as this unit drives it.
struct DisplayConnector {
  amd_atom::AtomConnectorType type = amd_atom::AtomConnectorType::Unknown;
  uint16_t connector_object = 0;
  uint16_t device_tag = 0;
  // The first UNIPHY encoder of the path (AtomBios.md 12.1 object ids 0x1E, 0x20, 0x21, 0x25; enum 2 = link B). A path driven by
  // another encoder (an analog DAC or an external bridge) has `uniphy` false and is not initialised or driven here (status file).
  bool uniphy = false;
  uint16_t encoder_object = 0;
  amd_display::AmdVbiosTransmitter transmitter;   // transmitter (A..G = 0..6), DIG, HPD, lanes, connector object, mode
  bool has_hpd = false;
  uint8_t hpd = 0;                                // 0-based pin (HPD1 = 0)
  bool has_ddc = false;
  uint8_t ddc_line = 0;                           // the GPIO_I2C_Info line id
  amd_display::AmdDisplayHpdConnector hpd_kind = amd_display::AmdDisplayHpdConnector::Dvi;
  bool panel = false;                             // eDP or LVDS (12.10)
};

// What the encoder mode and HPD debounce of a connector type are; false for a type this unit does not drive (VGA, TV, DIN).
[[nodiscard]] bool connector_modes(amd_atom::AtomConnectorType type, amd_display::AmdVbiosEncoderMode* mode,
                                   amd_display::AmdDisplayHpdConnector* hpd_kind);
// The UNIPHY transmitter (A..G = 0..6) of an encoder object id; false for any other encoder.
[[nodiscard]] bool uniphy_transmitter_of(uint16_t encoder_object, uint8_t* transmitter);

struct DisplayEngineReport {
  amd_display::AmdDisplayVersion version = amd_display::AmdDisplayVersion::Unknown;
  uint32_t crystal_khz = 0;
  uint32_t default_dispclk_khz = 0;
  uint32_t dispclk_khz = 0;          // what SetDCEClock answered
  uint32_t pipes = 0;
  uint32_t blanked_crtcs = 0;        // CRTCs the firmware left running, blanked at 7.1 step 5
  uint32_t connectors = 0;
  uint32_t skipped_paths = 0;        // paths of the object table this unit does not drive (no UNIPHY, or an unsupported type)
  uint32_t hpd_pins = 0;             // bit mask of the pins enabled
  uint32_t panels = 0;
  bool dmcu_running = false;         // 8.3: the VBIOS's DMCU firmware is running (ABM was initialised with it)
};

class AmdPolarisDisplayEngine final {
 public:
  // `mmio` is the register BAR, `vbios` this board's VBIOS tables (prepare() not needed: start() does it). All must outlive the object.
  AmdPolarisDisplayEngine(allocators::IAllocator& allocator, const ChipInfo& chip, uint32_t external_revision, uint16_t pci_device,
                          driver::IRegisterSpace& mmio, driver::ITimeSource& time, AmdPolarisBios& bios, AmdPolarisDisplayVbios& vbios)
      : allocator_(allocator), chip_(chip), external_revision_(external_revision), pci_device_(pci_device), mmio_(mmio), time_(time),
        bios_(bios), vbios_(vbios) {}
  ~AmdPolarisDisplayEngine() = default;
  AmdPolarisDisplayEngine(const AmdPolarisDisplayEngine&) = delete;
  AmdPolarisDisplayEngine& operator=(const AmdPolarisDisplayEngine&) = delete;

  // The whole bring-up above, in order; stops at the first failure (the engine is then not started). `virtual_function` gives
  // NoDisplay without touching anything. A second start() after stop() runs the whole sequence again (resume).
  [[nodiscard]] DisplayEngineStatus start(bool virtual_function = false);
  // Every CRTC the scan-out enabled is turned off with its surface, every HPD interrupt disarmed and every pin disabled. Idempotent.
  void stop();
  bool started() const;
  DisplayEngineReport report() const;
  // A copy of the connector list (start() fills it). Returns the count; at most `out.size()` are copied.
  uint32_t connectors(ArrayView<DisplayConnector> out) const;

  // 12.15: the debounced sense of a connector's pin. BadArgument for a connector without HPD.
  [[nodiscard]] DisplayEngineStatus connected(uint32_t connector, bool* is_connected);
  // 12.15: after a hot-plug interrupt of `pin` (DisplayInterruptKind::Hotplug): acknowledge, re-arm on the opposite sense; the debounced
  // sense is returned. BadArgument for a pin no connector uses.
  [[nodiscard]] DisplayEngineStatus handle_hotplug(uint32_t pin, bool* is_connected);
  // 12.15: after a DP short pulse (DisplayInterruptKind::HpdRx): the RX acknowledge. The DPCD reads that follow are the link's.
  [[nodiscard]] DisplayEngineStatus handle_hpd_rx(uint32_t pin);
  // Routes one decoded display interrupt: hot-plug and HPD RX are handled here (the sense of a hot-plug is in `*is_connected`);
  // the CRTC interrupts are not acknowledged here (BadArgument: they belong to the scan-out user's flip and vblank handling).
  [[nodiscard]] DisplayEngineStatus handle_interrupt(const DisplayInterrupt& interrupt, bool* is_connected);

  // 12.2.6 and 9.3: the timing through the VBIOS, the surface, then the CRTC enabled. BadArgument for a CRTC the version does not have.
  [[nodiscard]] DisplayEngineStatus program_scanout(uint32_t crtc, const amd_display::AmdDceTiming& timing,
                                                    const amd_display::AmdDceSurface& surface);
  [[nodiscard]] DisplayEngineStatus flip(uint32_t crtc, uint64_t address, bool immediate);
  [[nodiscard]] DisplayEngineStatus flip_pending(uint32_t crtc, bool* pending);
  // The surface off and the CRTC disabled through EnableCRTC.
  [[nodiscard]] DisplayEngineStatus disable_scanout(uint32_t crtc);
  // The CRTCs the scan-out enabled (bit mask).
  uint32_t active_crtcs() const;

  // 12.15: the sink's EDID (the base block and the extension blocks that checked) into *out. DP and eDP connectors read it with I2C over
  // AUX, the others over their DDC line through the hardware I2C table (only blocks 0 and 1: see AmdPolarisDdc.hpp). NotSupported for a
  // connector without a DDC line, or whose line the hardware I2C engine cannot drive (line id bit 7 clear) on a non-DP connector;
  // Failed when block 0 never checked. An eDP panel must be powered (AmdDisplayPanel) before its AUX answers. The engine's lock is
  // not held during the transfer, so hot-plug handling goes on meanwhile.
  [[nodiscard]] DisplayEngineStatus read_edid(uint32_t connector, ByteBuffer* out);
  // Native DPCD reads and writes of a DP or eDP connector (12.15: the receiver capabilities at 0x000..0x00F, 0x2200; the link status
  // at 0x200..0x205). BadArgument for another connector type; Failed when the sink did not answer every byte (aux_failure() says why).
  [[nodiscard]] DisplayEngineStatus read_dpcd(uint32_t connector, uint32_t address, ByteView out);
  [[nodiscard]] DisplayEngineStatus write_dpcd(uint32_t connector, uint32_t address, ConstByteView data);
  // Why the last AUX access of read_edid / read_dpcd / write_dpcd failed (None after a success or a DDC read).
  AuxFailure aux_failure() const;
  // The channel tables the DDC and AUX accesses run on (null: this board's VBIOS). For tests and for a caller with its own sink model.
  void set_channel_tables(IPolarisChannelTables* tables);

 private:
  // 7.1 step 6: 12.11 programs an endpoint per stream from the sink's ELD, and the document lists no register for the endpoints at
  // init, so there is nothing to write before a sink is known.
  static amd_display::AmdDisplayStatus init_audio() { return amd_display::AmdDisplayStatus::Ok; }
  [[nodiscard]] DisplayEngineStatus start_locked(bool virtual_function);
  [[nodiscard]] DisplayEngineStatus read_board();
  [[nodiscard]] DisplayEngineStatus read_connectors();
  [[nodiscard]] DisplayEngineStatus enable_hpd();
  void stop_locked();
  [[nodiscard]] const DisplayConnector* connector_on_pin(uint32_t pin) const;
  [[nodiscard]] bool crtc_exists(uint32_t crtc) const;
  // A copy of a started engine's connector, taken under the lock; BadArgument / NotStarted otherwise.
  [[nodiscard]] DisplayEngineStatus connector_copy(uint32_t connector, DisplayConnector* out, IPolarisChannelTables** tables) const;
  [[nodiscard]] DisplayEngineStatus dpcd_access(uint32_t connector, uint32_t address, ByteView read, ConstByteView write);

  allocators::IAllocator& allocator_;
  const ChipInfo& chip_;
  uint32_t external_revision_;
  uint16_t pci_device_;
  driver::IRegisterSpace& mmio_;
  driver::ITimeSource& time_;
  AmdPolarisBios& bios_;
  AmdPolarisDisplayVbios& vbios_;

  mutable kernel::Mutex mutex_;
  bool started_ = false;
  amd_display::AmdDisplayIdentity identity_;
  Optional<amd_display::AmdDisplayRegisterMap> map_;
  Optional<amd_display::AmdDisplayHpd> hpd_;
  Optional<amd_display::AmdDisplayDceScanout> scanout_;
  Optional<amd_display::AmdDisplayDmcu> dmcu_;
  Optional<amd_display::AmdDisplayPanel> panels_[kMaxDisplayConnectors];
  DisplayConnector connectors_[kMaxDisplayConnectors];
  uint32_t connector_count_ = 0;
  uint32_t armed_pins_ = 0;      // pins whose connect / disconnect interrupt is armed
  uint32_t rx_pins_ = 0;         // pins whose RX interrupt is armed
  uint32_t enabled_pins_ = 0;
  uint32_t active_crtcs_ = 0;
  DisplayEngineReport report_;
  AmdPolarisBiosChannels bios_channels_{bios_};
  IPolarisChannelTables* tables_ = &bios_channels_;
  AuxFailure aux_failure_ = AuxFailure::None;   // under mutex_
  // One transfer at a time on each connector's channel: an I2C-over-AUX transfer spans several table runs.
  mutable kernel::Mutex channel_mutex_[kMaxDisplayConnectors];
};

}  // namespace hardware::amd_polaris
