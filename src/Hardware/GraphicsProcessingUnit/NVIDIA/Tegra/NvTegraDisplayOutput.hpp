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

// One connector of the platform display (D15; docs/Hardware/DriverArchitecture.md 4.2): what NvTegraDisplayDevice asks of an output, and the outputs
// that have a way to find their sink: the SOR driving DisplayPort or eDP (hot plug and the DPCD through its DPAUX block, the EDID as I2C over AUX), the SOR
// driving HDMI (Tegra210 SOR1, Tegra186/194) and the HDMI block of Tegra20-124. An HDMI connector finds its monitor through its DDC bus, a Tegra I2C
// controller that this unit does not drive: without one (`ddc` null) the connector reports nothing connected (status file, integration request).
//
// Each output keeps the protocol's rules out of the device: the DC clock its head is given (12.6), the modes it can carry for a sink (HDMI from 340 MHz
// only with SCDC, and never above the sink's Max_TMDS_Character_Rate), and the sink structure its object is enabled with.
//
// Thread safety: none of its own; NvTegraDisplayDevice calls every output under its mutex.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/I2cEdid.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraDc.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraDpaux.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraEdid.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraHdmi.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraSor.hpp"
#include "Hardware/Monitor/MonitorTypes.hpp"
#include "Utility/ByteBuffer.hpp"

namespace hardware::nv_tegra {

inline constexpr uint32_t kHdmiNoScdcLimitKhz = 340'000;   // HDMI 1.4 TMDS limit: above it the sink must scramble (HDMI 2.0)

class INvTegraDisplayOutput {
 public:
  virtual ConnectorType connector_type() const = 0;
  virtual const char* connector_name() const = 0;
  virtual NvTegraDcOutput dc_output() const = 0;
  // DisplayPort and HDMI sinks must take the 640x480 fail-safe mode (a built-in panel need not).
  virtual bool offers_failsafe() const = 0;
  // Whether a sink is there now.
  virtual bool detect() = 0;
  // The sink's EDID into *out (replaced); false when it could not be read.
  [[nodiscard]] virtual bool read_edid(ByteBuffer* out) = 0;
  virtual bool supports(const NvTegraMode& mode, const NvTegraSinkInfo& sink) const = 0;
  virtual NvTegraDcClock dc_clock(const NvTegraMode& mode) const = 0;
  // The output's enable on an enabled head (negative errno), and its disable (the head stays enabled).
  [[nodiscard]] virtual int enable(NvTegraDc& dc, const NvTegraMode& mode, const NvTegraSinkInfo& sink, uint64_t output_lut) = 0;
  [[nodiscard]] virtual int disable() = 0;
  // The output's polled work (interrupt status without a line, HDMI 2.0 rechecks).
  virtual void poll() = 0;
  virtual const char* status() const = 0;

 protected:
  INvTegraDisplayOutput() = default;
  ~INvTegraDisplayOutput() = default;
};

// DisplayPort or eDP on a SOR with its DPAUX block.
class NvTegraSorDpOutput final : public INvTegraDisplayOutput {
 public:
  NvTegraSorDpOutput(NvTegraSor& sor, NvTegraDpaux& aux, II2cBus& ddc, bool edp, const char* name)
      : sor_(sor), aux_(aux), ddc_(ddc), edp_(edp), name_(name) {}
  ConnectorType connector_type() const override { return edp_ ? ConnectorType::Internal : ConnectorType::DisplayPort; }
  const char* connector_name() const override { return name_; }
  NvTegraDcOutput dc_output() const override { return NvTegraDcOutput::Sor; }
  bool offers_failsafe() const override { return !edp_; }
  bool detect() override { return aux_.hot_plug_detected(); }
  bool read_edid(ByteBuffer* out) override { return i2c_edid::read(ddc_, out); }
  bool supports(const NvTegraMode& mode, const NvTegraSinkInfo& sink) const override;
  NvTegraDcClock dc_clock(const NvTegraMode& mode) const override { return sor_dc_clock(uint64_t{mode.clock_khz} * 1000); }
  int enable(NvTegraDc& dc, const NvTegraMode& mode, const NvTegraSinkInfo& sink, uint64_t output_lut) override;
  int disable() override { return sor_.disable(); }
  void poll() override {
    aux_.poll();
    sor_.poll();
  }
  const char* status() const override { return sor_.status(); }

 private:
  NvTegraSor& sor_;
  NvTegraDpaux& aux_;
  II2cBus& ddc_;
  bool edp_;
  const char* name_;
};

// HDMI on a SOR (Tegra210 SOR1, Tegra186/194).
class NvTegraSorHdmiOutput final : public INvTegraDisplayOutput {
 public:
  NvTegraSorHdmiOutput(NvTegraSor& sor, II2cBus* ddc, const char* name) : sor_(sor), ddc_(ddc), name_(name) {}
  ConnectorType connector_type() const override { return ConnectorType::Hdmi; }
  const char* connector_name() const override { return name_; }
  NvTegraDcOutput dc_output() const override { return NvTegraDcOutput::Sor; }
  bool offers_failsafe() const override { return true; }
  bool detect() override;
  bool read_edid(ByteBuffer* out) override { return ddc_ && i2c_edid::read(*ddc_, out); }
  bool supports(const NvTegraMode& mode, const NvTegraSinkInfo& sink) const override;
  NvTegraDcClock dc_clock(const NvTegraMode& mode) const override { return sor_dc_clock(uint64_t{mode.clock_khz} * 1000); }
  int enable(NvTegraDc& dc, const NvTegraMode& mode, const NvTegraSinkInfo& sink, uint64_t output_lut) override;
  int disable() override { return sor_.disable(); }
  void poll() override { sor_.poll(); }
  const char* status() const override { return ddc_ ? sor_.status() : "no DDC bus"; }

 private:
  NvTegraSor& sor_;
  II2cBus* ddc_;
  const char* name_;
};

// The HDMI block of Tegra20-124.
class NvTegraHdmiBlockOutput final : public INvTegraDisplayOutput {
 public:
  NvTegraHdmiBlockOutput(NvTegraHdmi& hdmi, II2cBus* ddc, const char* name) : hdmi_(hdmi), ddc_(ddc), name_(name) {}
  ConnectorType connector_type() const override { return ConnectorType::Hdmi; }
  const char* connector_name() const override { return name_; }
  NvTegraDcOutput dc_output() const override { return NvTegraDcOutput::Hdmi; }
  bool offers_failsafe() const override { return true; }
  bool detect() override;
  bool read_edid(ByteBuffer* out) override { return ddc_ && i2c_edid::read(*ddc_, out); }
  bool supports(const NvTegraMode& mode, const NvTegraSinkInfo& sink) const override;
  NvTegraDcClock dc_clock(const NvTegraMode& mode) const override { return hdmi_dc_clock(uint64_t{mode.clock_khz} * 1000); }
  int enable(NvTegraDc& dc, const NvTegraMode& mode, const NvTegraSinkInfo& sink, uint64_t output_lut) override;
  int disable() override { return hdmi_.disable(); }
  void poll() override { hdmi_.poll(); }
  const char* status() const override { return ddc_ ? hdmi_.status() : "no DDC bus"; }

 private:
  NvTegraHdmi& hdmi_;
  II2cBus* ddc_;
  const char* name_;
};

// Whether a monitor answers at the EDID address of a DDC bus (a one-byte read of offset 0).
[[nodiscard]] bool ddc_sink_present(II2cBus& ddc);

}  // namespace hardware::nv_tegra
