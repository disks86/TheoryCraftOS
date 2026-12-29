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

// The connectors of an R300-R500 / RS4xx-RS7xx board and their detection (docs/Hardware/AMD/R300.md 12 and 12.3, with the parsing in
// RadeonKmsCore and AtomBios: R300.Combios.md 9, AtomBios.md 12.2 and 12.2.1, 12.3, 12.4, 12.15, and the detection rules of
// RadeonKmsCore.Platform.md 5):
//
//   - the list, from the COMBIOS connector table (or the built-in table of the board), or on an AtomBIOS board from the Object_Header
//     display paths (crev 2 and later, which carry the routers and HPD records) with SupportedDevicesInfo as the fallback, as
//     AtomBios.md 12.2 advises a native driver; every path gets the 12.15 board quirks;
//   - for each connector: its kind, the ATOM device bits of its analogue and digital halves, the encoder of each half (a legacy encoder
//     of AmdR300LegacyModeSet, or an ATOM encoder object of AmdR300AvivoModeSet), the DDC line, the hot-plug pin, the panel's native
//     size, and a DDC router where the object table names one;
//   - the hardware steps the detection (AmdR300Detection over RadeonKmsCore's AmdRadeonConnectors) needs: the hot-plug sense of
//     12.3 (AmdR300Irq), the DDC probe and EDID read over the connector's line (bit-banged: these chips have no hardware I2C method in
//     use, RadeonKmsCore.md 12.11, with the router switched first), DAC load detection through the display engine's own encoders
//     (IAmdR300LoadDetect), and the BIOS scratch connected bits. These chips have no DisplayPort: the DPCD, sink-type, eDP and bridge
//     steps are never reached (no DisplayPort or eDP connector is ever built, see build_*) and answer "nothing there".
//
// Detection runs in thread context, one connector at a time (AmdRadeonConnectors' lock).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomBoardConnectors.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomDisplayObjects.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomImage.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/I2cEdid.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R300/AmdR300Detect.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R300/AmdR300Family.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R300/AmdR300Irq.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R300/AmdR300LegacyModeSet.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonAtomEncoder.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonCombios.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonI2c.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonScratch.hpp"
#include "Hardware/Monitor/MonitorTypes.hpp"
#include "Utility/Optional.hpp"

namespace hardware::amd_r300 {

// The ATOM device bits of the two halves of a connector.
inline constexpr uint32_t kAnalogDevices = amd_radeon::device::kCrt1 | amd_radeon::device::kCrt2 | amd_radeon::device::kTv1 |
                                           amd_radeon::device::kCv;
inline constexpr uint32_t kTvDevices = amd_radeon::device::kTv1 | amd_radeon::device::kCv;
inline constexpr uint32_t kDigitalDevices = amd_radeon::device::kAll & ~kAnalogDevices;

// AVIVO_DC_GPIO_HPD_A (byte 0x7E94) as a dword index: the register a GPIO_Pin_LUT entry must name for an HPD record to select a pin on
// these chips (AtomBios.md 12.4). Not in the documents for pre-DCE3 parts; taken from the Linux r500 register list (status file).
inline constexpr uint32_t kAvivoGpioHpdDword = 0x7E94 / 4;

struct ScreenConnector {
  DetectConnector detect;           // what the detection rules need (kind, HPD pin, DDC line id, DAC, panel size)
  uint32_t analog_devices = 0;      // the analogue half (CRT, or TV for a TV connector)
  uint32_t digital_devices = 0;     // the digital half (DFP, LCD)
  // The DDC line (when detect.ddc is not kNone).
  amd_radeon::RadeonI2cLines ddc;
  // Legacy display engine: the encoder of each half.
  bool legacy_analog_valid = false, legacy_digital_valid = false;
  LegacyOutput legacy_analog = LegacyOutput::PrimaryDac, legacy_digital = LegacyOutput::InternalTmds;
  // AVIVO display engine: the ATOM encoder object (ENCODER_OBJECT_ID_*) of each half, 0 for none.
  uint8_t analog_encoder = 0, digital_encoder = 0;
  amd_radeon::AtomConnector atom_connector = amd_radeon::AtomConnector::Vga;
  uint8_t connector_object_id = 0;  // CONNECTOR_OBJECT_ID_* (ATOM boards; 0 on COMBIOS boards)
  // A DDC router in front of the line (ATOM object table): switched to this connector before each transfer, over `router_lines`.
  amd_radeon::DdcRouter router;
  amd_radeon::RadeonI2cLines router_lines;
};

struct ScreenConnectors {
  static constexpr uint32_t kMax = 8;
  ScreenConnector items[kMax];
  uint32_t count = 0;
  uint32_t skipped = 0;             // connectors these chips cannot drive (DisplayPort, eDP, no encoder of this chip, no room)
};

enum class ConnectorSource : uint8_t { None, Combios, ObjectTable, SupportedDevices };
const char* connector_source_name(ConnectorSource source);

// --- The list (pure: no register is touched).
// COMBIOS boards (R300.Combios.md 9): the table's connectors on the legacy encoders. `native_width`/`native_height` the LCD panel's size
// (COMBIOS 5.3; 0 without a panel record).
[[nodiscard]] bool build_combios_connectors(const AmdR300Chip& chip, const amd_radeon::CombiosConnectors& table, uint32_t native_width,
                                            uint32_t native_height, ScreenConnectors* out);
// ATOM boards, Object_Header display paths (AtomBios.md 12.2): paths of one connector object are merged; the DDC line from
// GPIO_I2C_Info (12.3, the chip's fix-up), the HPD pin from GPIO_Pin_LUT (12.4), a router's line and mux states (12.2 step 5).
[[nodiscard]] bool build_atom_path_connectors(const AmdR300Chip& chip, const amd_atom::AmdAtomImage& image,
                                              const amd_atom::AtomDisplayPaths& paths, uint32_t native_width, uint32_t native_height,
                                              ScreenConnectors* out);
// ATOM boards without a usable object table: SupportedDevicesInfo (12.2.1), its encoders classified by the device they drive.
[[nodiscard]] bool build_atom_device_connectors(const AmdR300Chip& chip, const amd_atom::AmdAtomImage& image,
                                                const amd_atom::AtomBoardConnectors& board, uint32_t native_width, uint32_t native_height,
                                                ScreenConnectors* out);
// Marks connectors that share a DDC line (detect.shared_ddc), after a builder.
void mark_shared_ddc(ScreenConnectors* connectors);
// The I2C fix-up of GPIO_I2C_Info entries for the chip (12.15).
amd_atom::AtomI2cFixup atom_i2c_fixup(const AmdR300Chip& chip);
// RadeonI2cLines of a GPIO_I2C_Info entry (dword registers and bit shifts as byte registers and masks).
amd_radeon::RadeonI2cLines i2c_lines_of_atom(const amd_atom::AtomI2cLine& line);
// The connector type a monitor source reports.
ConnectorType monitor_connector_type(DetectKind kind);

// --- The DDC buses.
class IAmdR300DdcBuses {
 public:
  // The bus of connector `index` (null: none), with its router (if any) already switched to the connector.
  virtual II2cBus* select(uint32_t index) = 0;
  // Before a mode set: a router's clock/data path switched to the connector (true when there is no such mux).
  [[nodiscard]] virtual bool select_clock_data(uint32_t index) = 0;

 protected:
  IAmdR300DdcBuses() = default;
  ~IAmdR300DdcBuses() = default;
};

// The bit-banged buses over the connectors' lines (RadeonKmsCore.md 12.11: no hardware I2C method on these chips with the driver's
// default hardware-I2C option off, RS600/RS690/RS740 always bit-bang). The router is switched with ddc_router_select on its own line.
class AmdR300DdcBuses final : public IAmdR300DdcBuses {
 public:
  AmdR300DdcBuses(amd_radeon::AmdRadeonI2cDevice& device, const ScreenConnectors& connectors);
  AmdR300DdcBuses(const AmdR300DdcBuses&) = delete;
  AmdR300DdcBuses& operator=(const AmdR300DdcBuses&) = delete;
  II2cBus* select(uint32_t index) override;
  [[nodiscard]] bool select_clock_data(uint32_t index) override;
  uint32_t router_failures() const { return router_failures_; }

 private:
  Optional<amd_radeon::AmdRadeonBitBangI2c> buses_[ScreenConnectors::kMax];
  Optional<amd_radeon::AmdRadeonBitBangI2c> routers_[ScreenConnectors::kMax];
  amd_radeon::DdcRouter router_[ScreenConnectors::kMax];
  uint32_t router_failures_ = 0;
};

// DAC load detection by the display engine (the legacy encoders, or the ATOM DAC_LoadDetection table).
class IAmdR300LoadDetect {
 public:
  virtual DetectStatus load_detect(const ScreenConnector& connector) = 0;

 protected:
  IAmdR300LoadDetect() = default;
  ~IAmdR300LoadDetect() = default;
};

// The hardware steps of detection for one board.
class AmdR300DetectHardware final : public IAmdR300DetectHardware {
 public:
  static constexpr uint8_t kEdidAddress = 0x50;
  AmdR300DetectHardware(AmdR300Irq& irq, amd_radeon::AmdRadeonRegisterAccess& radeon, bool atom, const ScreenConnectors& connectors,
                        IAmdR300DdcBuses& buses, IAmdR300LoadDetect& load, allocators::IAllocator& allocator, driver::ITimeSource& time);

  bool hpd_sense(uint8_t pin) override;
  // 5: a probe of address 0x50 (the offset written, eight bytes read back): an answer is enough.
  bool ddc_probe(uint32_t connector) override;
  uint32_t read_edid(uint32_t connector, ByteView out) override;
  DetectStatus load_detect(uint32_t connector, uint8_t encoder) override;
  void schedule_reprobe(uint32_t delay_ms) override;
  void report_status(uint32_t connector, DetectStatus status, bool digital) override;

  // The re-probe the DVI rule asked for is due (and is taken).
  [[nodiscard]] bool take_reprobe();

 private:
  AmdR300Irq& irq_;
  amd_radeon::AmdRadeonBiosScratch scratch_;
  const ScreenConnectors& connectors_;
  IAmdR300DdcBuses& buses_;
  IAmdR300LoadDetect& load_;
  allocators::IAllocator& allocator_;
  driver::ITimeSource& time_;
  uint64_t reprobe_at_us_ = 0;   // 0: none
};

}  // namespace hardware::amd_r300
