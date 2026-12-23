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

// DVO on i830 to i865 (docs/Hardware/Intel/DisplayLegacy.md section 12.13.3; register constants and the NS2501 and IVCH tables in
// DisplayLegacy.Dvo.md, generated into IntelDisplayLegacyDvoTables.hpp):
//
//   - the six external encoder chips (Silicon Image SiI164, Chrontel CH7xxx, Intel IVCH, TI TFP410, Chrontel CH7017/18/19, National
//     Semiconductor NS2501), each with its probe, detection, mode check, mode set and power switch, as IDvoChip;
//   - IntelDisplayLegacyDvoDevices: the probe of the document's table in its order, with the bus forced to bit-banging and
//     DPLL_DVO_2X_MODE set on every pipe meanwhile (restored afterwards);
//   - the port register (DVO and DVO_SRCDIM), the fixed panel mode the firmware drives for the LVDS chips, and the output as an
//     IModeSetEncoder for the GMCH mode set of section 12.1.
//
// Concurrency: used under the family unit's mode-set lock; the I2C buses are the display's GMBUS pins, which the same lock serialises.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/I2cEdid.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyGmbus.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyIo.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyModeSet.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyReadout.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyTiming.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/Optional.hpp"

namespace hardware::intel_display_legacy {

// What a DVO chip needs of its I2C bus: ordinary transfers, the IVCH read form (no start between the register byte and the data), and
// bit-banging forced on while probing.
class IDvoBus {
 public:
  [[nodiscard]] virtual bool transfer(ArrayView<II2cBus::Message> messages) = 0;
  [[nodiscard]] virtual bool read_after_register(uint8_t address, uint8_t reg, ByteView out) = 0;
  virtual void set_bit_banging(bool on) = 0;

 protected:
  IDvoBus() = default;
  ~IDvoBus() = default;
};

// IDvoBus over a GMBUS pin.
class IntelDisplayLegacyGmbusDvoBus final : public IDvoBus {
 public:
  explicit IntelDisplayLegacyGmbusDvoBus(IntelDisplayLegacyGmbus& gmbus) : gmbus_(gmbus) {}
  [[nodiscard]] bool transfer(ArrayView<II2cBus::Message> messages) override { return gmbus_.transfer(messages); }
  [[nodiscard]] bool read_after_register(uint8_t address, uint8_t reg, ByteView out) override {
    return gmbus_.read_after_register(address, reg, out) == I2cResult::Ok;
  }
  void set_bit_banging(bool on) override { gmbus_.set_bit_banging(on); }

 private:
  IntelDisplayLegacyGmbus& gmbus_;
};

enum class DvoChipKind : uint8_t { Sil164, Ch7xxx, Ivch, Tfp410, Ch7017, Ns2501 };
enum class DvoType : uint8_t { Tmds, Lvds };

// One row of the probe table.
struct DvoDeviceSpec {
  DvoChipKind kind;
  uint8_t port;        // 0 A, 1 B, 2 C
  uint8_t address;     // 7-bit
  DvoType type;
  GmbusPin pin;        // the chip's control bus
};
inline constexpr uint32_t kDvoDeviceSpecs = 7;
// The table of section 12.13.3, in probe order.
[[nodiscard]] const DvoDeviceSpec& dvo_device_spec(uint32_t index);
[[nodiscard]] const char* dvo_chip_name(DvoChipKind kind);

// An encoder chip. Each call returns Ok, or LinkFailed when the chip stops answering on its bus.
class IDvoChip {
 public:
  [[nodiscard]] virtual DvoChipKind kind() const = 0;
  [[nodiscard]] virtual DvoType type() const = 0;
  // Reads the identification registers; true when the chip is this one (and, for IVCH, saves its registers and panel size).
  [[nodiscard]] virtual bool probe() = 0;
  // Whether a display is attached (LVDS chips: always).
  [[nodiscard]] virtual DisplayStatus detect(bool* connected) = 0;
  [[nodiscard]] virtual bool mode_valid(const DisplayMode& mode) const = 0;
  // The chip's mode set for the pipe mode (the LVDS chips scale it to their panel).
  [[nodiscard]] virtual DisplayStatus mode_set(const DisplayMode& mode) = 0;
  [[nodiscard]] virtual DisplayStatus power(bool on) = 0;

 protected:
  IDvoChip() = default;
  ~IDvoChip() = default;
};

// Byte registers over the bus: [reg, value] writes, [reg] then a 1-byte read.
class DvoRegisters {
 public:
  DvoRegisters(IDvoBus& bus, uint8_t address) : bus_(bus), address_(address) {}
  [[nodiscard]] bool read(uint8_t reg, uint8_t* value);
  [[nodiscard]] bool write(uint8_t reg, uint8_t value);
  [[nodiscard]] IDvoBus& bus() const { return bus_; }
  [[nodiscard]] uint8_t address() const { return address_; }

 private:
  IDvoBus& bus_;
  uint8_t address_;
};

class DvoSil164 final : public IDvoChip {
 public:
  DvoSil164(IDvoBus& bus, uint8_t address) : r_(bus, address) {}
  [[nodiscard]] DvoChipKind kind() const override { return DvoChipKind::Sil164; }
  [[nodiscard]] DvoType type() const override { return DvoType::Tmds; }
  [[nodiscard]] bool probe() override;
  [[nodiscard]] DisplayStatus detect(bool* connected) override;
  [[nodiscard]] bool mode_valid(const DisplayMode& mode) const override;
  [[nodiscard]] DisplayStatus mode_set(const DisplayMode& mode) override;
  [[nodiscard]] DisplayStatus power(bool on) override;

 private:
  DvoRegisters r_;
};

class DvoCh7xxx final : public IDvoChip {
 public:
  static constexpr uint32_t kMaxClockKhz = 165000;
  DvoCh7xxx(IDvoBus& bus, uint8_t address) : r_(bus, address) {}
  [[nodiscard]] DvoChipKind kind() const override { return DvoChipKind::Ch7xxx; }
  [[nodiscard]] DvoType type() const override { return DvoType::Tmds; }
  [[nodiscard]] bool probe() override;
  [[nodiscard]] DisplayStatus detect(bool* connected) override;
  [[nodiscard]] bool mode_valid(const DisplayMode& mode) const override;
  [[nodiscard]] DisplayStatus mode_set(const DisplayMode& mode) override;
  [[nodiscard]] DisplayStatus power(bool on) override;
  [[nodiscard]] uint8_t vendor_id() const { return vendor_; }

 private:
  DvoRegisters r_;
  uint8_t vendor_ = 0;
};

class DvoTfp410 final : public IDvoChip {
 public:
  DvoTfp410(IDvoBus& bus, uint8_t address) : r_(bus, address) {}
  [[nodiscard]] DvoChipKind kind() const override { return DvoChipKind::Tfp410; }
  [[nodiscard]] DvoType type() const override { return DvoType::Tmds; }
  [[nodiscard]] bool probe() override;
  [[nodiscard]] DisplayStatus detect(bool* connected) override;
  [[nodiscard]] bool mode_valid(const DisplayMode& mode) const override;
  [[nodiscard]] DisplayStatus mode_set(const DisplayMode& mode) override;
  [[nodiscard]] DisplayStatus power(bool on) override;

 private:
  DvoRegisters r_;
};

class DvoIvch final : public IDvoChip {
 public:
  static constexpr uint32_t kMaxClockKhz = 112000;
  static constexpr uint32_t kBackups = 24;
  static constexpr uint32_t kPanelPolls = 100;
  static constexpr uint64_t kPanelPollUs = 1000;
  static constexpr uint64_t kPowerSettleUs = 16000;
  DvoIvch(IDvoBus& bus, uint8_t address, driver::ITimeSource& time) : bus_(bus), address_(address), time_(time) {}
  [[nodiscard]] DvoChipKind kind() const override { return DvoChipKind::Ivch; }
  [[nodiscard]] DvoType type() const override { return DvoType::Lvds; }
  [[nodiscard]] bool probe() override;
  [[nodiscard]] DisplayStatus detect(bool* connected) override;
  [[nodiscard]] bool mode_valid(const DisplayMode& mode) const override;
  [[nodiscard]] DisplayStatus mode_set(const DisplayMode& mode) override;
  // Reset, VR80, VR01 LCD and DVO enables, VR30 panel-on polled 100 times 1 ms apart (Timeout), then 16 ms.
  [[nodiscard]] DisplayStatus power(bool on) override;
  [[nodiscard]] uint16_t panel_width() const { return panel_width_; }
  [[nodiscard]] uint16_t panel_height() const { return panel_height_; }
  // VR10 = 0, then the saved registers in their order (VR10 last).
  [[nodiscard]] DisplayStatus reset();
  [[nodiscard]] bool read(uint8_t reg, uint16_t* value);
  [[nodiscard]] bool write(uint8_t reg, uint16_t value);

 private:
  IDvoBus& bus_;
  uint8_t address_;
  driver::ITimeSource& time_;
  uint16_t saved_[kBackups] = {};
  bool probed_ = false;
  uint16_t panel_width_ = 0;
  uint16_t panel_height_ = 0;
};

class DvoCh7017 final : public IDvoChip {
 public:
  static constexpr uint32_t kMaxClockKhz = 160000;
  static constexpr uint64_t kPowerSettleUs = 20000;
  DvoCh7017(IDvoBus& bus, uint8_t address, driver::ITimeSource& time) : r_(bus, address), time_(time) {}
  [[nodiscard]] DvoChipKind kind() const override { return DvoChipKind::Ch7017; }
  [[nodiscard]] DvoType type() const override { return DvoType::Lvds; }
  [[nodiscard]] bool probe() override;
  [[nodiscard]] DisplayStatus detect(bool* connected) override;
  [[nodiscard]] bool mode_valid(const DisplayMode& mode) const override;
  [[nodiscard]] DisplayStatus mode_set(const DisplayMode& mode) override;
  [[nodiscard]] DisplayStatus power(bool on) override;

 private:
  DvoRegisters r_;
  driver::ITimeSource& time_;
};

class DvoNs2501 final : public IDvoChip {
 public:
  static constexpr uint64_t kOutputSettleUs = 15000;
  static constexpr uint64_t kBacklightSettleUs = 200000;
  DvoNs2501(IDvoBus& bus, uint8_t address, driver::ITimeSource& time) : r_(bus, address), time_(time) {}
  [[nodiscard]] DvoChipKind kind() const override { return DvoChipKind::Ns2501; }
  [[nodiscard]] DvoType type() const override { return DvoType::Lvds; }
  [[nodiscard]] bool probe() override;
  [[nodiscard]] DisplayStatus detect(bool* connected) override;
  // 640x480 at 25.175 MHz, 800x600 at 40 MHz, 1024x768 at 65 MHz only.
  [[nodiscard]] bool mode_valid(const DisplayMode& mode) const override;
  // InvalidArgument for any other size (the chip has values for these three only).
  [[nodiscard]] DisplayStatus mode_set(const DisplayMode& mode) override;
  // WrongState before a mode set (power on needs the mode's values).
  [[nodiscard]] DisplayStatus power(bool on) override;

 private:
  DvoRegisters r_;
  driver::ITimeSource& time_;
  int mode_ = -1;   // index into dvo::ns2501::kModes
};

// Every chip driver of the table, and which one answered.
class IntelDisplayLegacyDvoDevices {
 public:
  // The chips' control buses: GMBUS_PIN_DPB and GMBUS_PIN_SSC.
  IntelDisplayLegacyDvoDevices(const DisplayIo& io, IDvoBus& dpb, IDvoBus& ssc);
  IntelDisplayLegacyDvoDevices(const IntelDisplayLegacyDvoDevices&) = delete;
  IntelDisplayLegacyDvoDevices& operator=(const IntelDisplayLegacyDvoDevices&) = delete;

  // Section 12.13.3: on i830 to i865 only (WrongPlatform elsewhere), with every bus forced to bit-banging and DPLL_DVO_2X_MODE in
  // every pipe's DPLL meanwhile (both restored afterwards), the first row of the table whose chip answers. *found is false when none.
  [[nodiscard]] DisplayStatus probe(bool* found);
  [[nodiscard]] IDvoChip* chip() const { return active_; }
  [[nodiscard]] const DvoDeviceSpec* spec() const { return spec_; }

 private:
  [[nodiscard]] IDvoChip* driver_for(uint32_t index);

  DisplayIo io_;
  IDvoBus& dpb_;
  IDvoBus& ssc_;
  DvoSil164 sil164_;
  DvoCh7xxx ch7xxx_;
  DvoCh7xxx ch7010_;
  DvoIvch ivch_;
  DvoTfp410 tfp410_;
  DvoCh7017 ch7017_;
  DvoNs2501 ns2501_;
  IDvoChip* active_ = nullptr;
  const DvoDeviceSpec* spec_ = nullptr;
};

// --- The port

// Whether the platform has the DVO port (0 A, 1 B, 2 C): every port on i830 to i865.
[[nodiscard]] bool dvo_port_present(const Chip& chip, uint8_t port);
// The mode-set value of section 12.13.3: (current & (dedicated interrupt | preserve | active data order)) | flat-panel data order |
// border | blank active high | pipe select | DVO_PIPE_STALL | sync polarities.
[[nodiscard]] uint32_t dvo_port_value(uint32_t current, uint8_t pipe, bool hsync_high, bool vsync_high);
[[nodiscard]] uint32_t dvo_srcdim_value(uint16_t width, uint16_t height);

// The mode the firmware drives through the DVO port (the fixed mode of an LVDS chip): the timings of the pipe the port selects, when
// the port is enabled and that pipe runs. Empty otherwise.
[[nodiscard]] Optional<DisplayMode> dvo_firmware_mode(const DisplayIo& io, uint8_t port, const ReadoutClocks& clocks);

// The DVO output in the GMCH mode set: pre-enable writes DVO_SRCDIM and the DVO value without the enable bit; enable runs the chip's
// mode set, sets the enable bit (posting read) and powers the chip on; disable powers it off and clears the enable bit (posting read).
class IntelDisplayLegacyDvoEncoder final : public IModeSetEncoder {
 public:
  IntelDisplayLegacyDvoEncoder(const DisplayIo& io, uint8_t port, IDvoChip& chip) : io_(io), port_(port), chip_(chip) {}
  [[nodiscard]] uint32_t outputs() const override { return kOutputDvoA << port_; }
  [[nodiscard]] PllOutput pll_output() const override { return PllOutput::Dvo; }
  // WrongPlatform without the port; InvalidArgument for a mode the chip refuses or a pipe the chip lacks.
  [[nodiscard]] DisplayStatus pre_enable(const EncoderContext& context) override;
  [[nodiscard]] DisplayStatus enable(const EncoderContext& context) override;
  [[nodiscard]] DisplayStatus disable(const EncoderContext& context) override;
  [[nodiscard]] DisplayStatus post_disable(const EncoderContext& context) override;

 private:
  DisplayIo io_;
  uint8_t port_;
  IDvoChip& chip_;
};

}  // namespace hardware::intel_display_legacy
