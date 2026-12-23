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

// A device model of the whole Intel legacy display engine (docs/Hardware/Intel/DisplayLegacy.md), for the end-to-end tests of the
// display device (IntelDisplayLegacyDisplayDevice): the MMIO BAR of FakeIntelDisplayLegacyRig.hpp with the behaviour the document gives
// the registers the bring-up, the detection and the mode sets wait on, the monitors on the DDC pins and the DisplayPort sinks on the
// AUX channels, the PCI functions the engine reads, and the family unit's scan-out buffer.
//
// What the model does (by section):
//   1.5      the port straps: SDVO_DETECTED (G4x HDMI B/C), the PCH HDMI and DP detected bits, DP_DETECTED of the CPU port A, the
//            Haswell SFUSE_STRAP DDI B-D bits and DDI_BUF_CTL(A) DDI_INIT_DISPLAY_DETECTED; set with the strap_* calls.
//   7.5/7.6  the clock inputs the engine reads (G45 CLKCFG, the GM45 and i965GM HPLL VCO byte and the GMCH graphics clock strap in configuration space, the PCH raw clock
//            PCH_RAWCLK_FREQ, the Haswell LCPLL_CTL), the LPT-H FDI mPHY reset handshake of 7.4, power well 2 of Haswell/Broadwell (HSW_PWR_WELL_CTL2 state follows any request).
//   12.1-4   TRANSCONF state (bit 30) follows the enable bit (bit 31) on Gen4 and later, the PCH TRANSCONF likewise; PIPEDSL steps while
//            the transcoder runs; the frame counter (0x70040) steps once per read while it runs; the FDI receiver of Ironlake to Ivy
//            Bridge reports bit lock for pattern 1 and symbol lock for pattern 2 when transmitter and receiver send the same pattern;
//            the DDI buffer idle bit follows DDI_BUF_CTL enable; DP_TP_STATUS idle done; FDI auto-training on DDI E completes once the
//            buffer, DP_TP_CTL with auto-train and the PCH receiver are on.
//   12.11    CRT detection: CRT_HOTPLUG_FORCE_DETECT (GMCH) and the ADPA force trigger (PCH) clear on the next read, and the monitor
//            field reports the VGA monitor of the GMBUS VGA pin (`vga_load`).
//   12.15    GMBUS: GMBUS0 selects the pin; a GMBUS1 command with SW_RDY starts a transfer to the device on that pin (an EDID EEPROM at
//            0x50 with an offset pointer, the E-DDC segment pointer at 0x30), with the index cycle, HW_RDY per 4 bytes, HW_WAIT_PHASE
//            at the end of the count, SATOER for an address nobody acknowledges, and the stop. Each pin has its own monitor. A pin's
//            GPIO pair may carry an I2C device model instead (attach_i2c, for example the SDVO chip of FakeIntelDisplayLegacySdvo.hpp,
//            which the unit reaches by bit-banging): the pin-level slave of FakeIntelDisplayLegacyGmbus.hpp in front of I2cLineBridge.
//   12.7     AUX: FakeAuxSink on the platform's AUX control registers (G4x and Haswell at 0x64010 + 0x100 * channel, the PCH ports at
//            0xE4010 + 0x100 * channel); the sink's link status reports lock on every lane unless `never_lock` (a sink that never
//            trains: the status lane bytes stay 0).
//   12.16    the panel power sequencer: PP_STATUS reports on and idle while PP_CONTROL has power on, off otherwise (instance 0; the
//            Valleyview/Cherryview tests model their second sequencer themselves). The AUX channels of Valleyview/Cherryview sit in the
//            display block at 0x1E4010.
//
//   14.1     the Gen2 interrupt registers (IER, IIR, IMR, ISR) are 16 bits wide.
//
// Assumptions of this model (each a point where the model, not the document, decides):
//   - every status the document says to wait for follows its request at once (no time passes in the model);
//   - the PLLs need no lock model: the mode-set sequences of this unit poll no PLL lock bit on G45, Ivy Bridge or Haswell's DDI path
//     other than what is listed above;
//   - the EDID EEPROM wraps nothing: reads past the end return 0xFF.
// The model validates the display device against the document as the unit reads it, never against hardware.
#pragma once
#include <stdint.h>
#include <stdlib.h>
#include <map>
#include <memory>
#include <vector>
#include "FakeIntelDisplayLegacyAux.hpp"
#include "FakeIntelDisplayLegacyGmbus.hpp"
#include "FakeIntelDisplayLegacyPci.hpp"
#include "FakeIntelDisplayLegacyRig.hpp"
#include "Allocators/IAllocator.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyDisplayDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyRegisters.hpp"

namespace intel_display_legacy_test {

namespace dlm = hardware::intel_display_legacy;

struct MachineAllocator final : allocators::IAllocator {
  void* allocate(uint64_t size) override { return malloc(size); }
  void* allocate_aligned(uint64_t size, uint64_t alignment) override {
    const uint64_t al = alignment < 16 ? 16 : alignment;
    return aligned_alloc(al, (size + al - 1) / al * al);
  }
  void deallocate(void* p) override { free(p); }
};

// A monitor's EDID: block 0 with one detailed timing (the preferred mode) and, when `hdmi`, a CTA extension with the HDMI vendor block.
inline std::vector<uint8_t> machine_edid(const dlm::DisplayMode& mode, bool hdmi, uint32_t established = 0) {
  std::vector<uint8_t> e(hdmi ? 256 : 128, 0);
  const uint8_t header[8] = {0x00, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x00};
  for (int i = 0; i < 8; ++i) e[i] = header[i];
  e[8] = 0x4C; e[9] = 0x2D;                 // manufacturer
  e[18] = 1; e[19] = 4;                      // EDID 1.4
  e[20] = 0x80;                              // digital input
  e[35] = static_cast<uint8_t>(established); // established timings I
  e[36] = static_cast<uint8_t>(established >> 8);
  for (int i = 38; i < 54; ++i) e[i] = 0x01;   // no standard timings
  // The detailed timing descriptor of `mode` (EDID 1.4 section 3.10.2).
  uint8_t* d = &e[54];
  const uint32_t clock = mode.clock_khz / 10;
  const uint32_t hblank = mode.htotal - mode.hdisplay, vblank = mode.vtotal - mode.vdisplay;
  const uint32_t hso = mode.hsync_start - mode.hdisplay, hsw = mode.hsync_end - mode.hsync_start;
  const uint32_t vso = mode.vsync_start - mode.vdisplay, vsw = mode.vsync_end - mode.vsync_start;
  d[0] = static_cast<uint8_t>(clock);
  d[1] = static_cast<uint8_t>(clock >> 8);
  d[2] = static_cast<uint8_t>(mode.hdisplay);
  d[3] = static_cast<uint8_t>(hblank);
  d[4] = static_cast<uint8_t>(((mode.hdisplay >> 8) << 4) | (hblank >> 8));
  d[5] = static_cast<uint8_t>(mode.vdisplay);
  d[6] = static_cast<uint8_t>(vblank);
  d[7] = static_cast<uint8_t>(((mode.vdisplay >> 8) << 4) | (vblank >> 8));
  d[8] = static_cast<uint8_t>(hso);
  d[9] = static_cast<uint8_t>(hsw);
  d[10] = static_cast<uint8_t>(((vso & 0xF) << 4) | (vsw & 0xF));
  d[11] = static_cast<uint8_t>(((hso >> 8) << 6) | ((hsw >> 8) << 4) | ((vso >> 4) << 2) | (vsw >> 4));
  d[17] = static_cast<uint8_t>(0x18 | (mode.vsync_positive ? 0x04 : 0) | (mode.hsync_positive ? 0x02 : 0));
  for (int k = 1; k < 4; ++k) {               // dummy descriptors
    uint8_t* x = &e[54 + 18 * k];
    x[3] = 0x10;
  }
  e[126] = hdmi ? 1 : 0;
  uint8_t sum = 0;
  for (int i = 0; i < 127; ++i) sum = static_cast<uint8_t>(sum + e[i]);
  e[127] = static_cast<uint8_t>(0 - sum);
  if (hdmi) {
    uint8_t* x = &e[128];
    x[0] = 0x02;   // CTA
    x[1] = 3;
    x[2] = 4 + 6;  // DTDs after the data block collection
    x[3] = 0;
    // HDMI vendor-specific data block: tag 3, length 5, IEEE OUI 00-0C-03, physical address 1.0.0.0.
    x[4] = static_cast<uint8_t>(3 << 5 | 5);
    x[5] = 0x03; x[6] = 0x0C; x[7] = 0x00; x[8] = 0x10; x[9] = 0x00;
    uint8_t s = 0;
    for (int i = 0; i < 127; ++i) s = static_cast<uint8_t>(s + x[i]);
    x[127] = static_cast<uint8_t>(0 - s);
  }
  return e;
}

// An II2cBus device model behind the pin-level I2C slave (FakeDdcLines): the bytes between a start and the stop become the messages of
// one transfer. Writes are delivered at the stop (with every message since the start); a read is delivered when its address byte is
// acknowledged, with the writes before it, as a read of `read_ahead` bytes, which the host then clocks out as far as it wants (the
// model's assumption: the device's reads have no side effects past the bytes the host takes, true of the SDVO chip's registers and
// the EDID behind its DDC switch). An address outside `addresses`, or a refused read, is not acknowledged.
class I2cLineBridge final : public ILineDevice {
 public:
  I2cLineBridge(hardware::II2cBus& bus, std::vector<uint8_t> addresses, uint32_t read_ahead)
      : bus_(bus), addresses_(std::move(addresses)), read_ahead_(read_ahead) {}
  void start() override { close_write(); }
  void stop() override {
    close_write();
    if (!pending_.empty()) (void)deliver();
    read_.clear();
  }
  bool address(uint8_t byte) override {
    close_write();
    const uint8_t a = byte >> 1;
    bool known = false;
    for (uint8_t x : addresses_) known |= x == a;
    if (!known) return false;
    address_ = a;
    if (byte & 1u) {
      pending_.push_back(Pending{a, true, std::vector<uint8_t>(read_ahead_, 0)});
      position_ = 0;
      return deliver();
    }
    writing_ = true;
    bytes_.clear();
    return true;
  }
  bool write(uint8_t byte) override {
    if (!writing_) return false;
    bytes_.push_back(byte);
    return true;
  }
  uint8_t read() override { return position_ < read_.size() ? read_[position_++] : 0xFF; }

 private:
  struct Pending {
    uint8_t address;
    bool read;
    std::vector<uint8_t> data;
  };
  void close_write() {
    if (!writing_) return;
    writing_ = false;
    pending_.push_back(Pending{address_, false, bytes_});
  }
  bool deliver() {
    std::vector<hardware::II2cBus::Message> messages;
    for (Pending& p : pending_) messages.push_back({p.address, p.read, ByteView(p.data.data(), p.data.size())});
    const bool ok = bus_.transfer(ArrayView<hardware::II2cBus::Message>(messages.data(), messages.size()));
    read_ = ok && pending_.back().read ? pending_.back().data : std::vector<uint8_t>{};
    pending_.clear();
    return ok;
  }

  hardware::II2cBus& bus_;
  std::vector<uint8_t> addresses_;
  uint32_t read_ahead_;
  std::vector<Pending> pending_;
  std::vector<uint8_t> bytes_;
  std::vector<uint8_t> read_;
  size_t position_ = 0;
  uint8_t address_ = 0;
  bool writing_ = false;
};

class FakeDisplayMachine {
 public:
  struct Host final : dlm::IIntelDisplayLegacyHost {
    std::vector<uint8_t> memory = std::vector<uint8_t>(1920u * 1200u * 4u);
    uint32_t ggtt = 0x00400000;
    bool fail = false;
    uint32_t calls = 0;
    bool scanout(dlm::ScanoutMemory* out) override {
      ++calls;
      if (fail) return false;
      out->cpu = ByteView(memory.data(), memory.size());
      out->ggtt = ggtt;
      return true;
    }
  };

  // The monitor on one GMBUS pin.
  struct Monitor {
    std::vector<uint8_t> edid;
    bool present = false;
  };

  explicit FakeDisplayMachine(dlm::Platform platform, dlm::Pch pch = dlm::Pch::None, bool mobile = false, bool ult = false)
      : rig(platform, pch, mobile, ult) {
    const dlm::Platform p = platform;
    pci.add(0, 2, 0, 0x8086, 0x2E22, 0x03, 0x00);
    pci.set_config(0, 2, 0, 0xF0, 0x0020);
    if (p == dlm::Platform::G45 || p == dlm::Platform::GM45) {
      rig.mmio.poke(0x10C38, 0xFFFFFFF8u | 2);
      rig.mmio.poke(0x10C00, 2);
    }
    // The mobile parts' HPLL VCO strap is a byte register (section 7.5): code 4, 2666667 kHz.
    if (p == dlm::Platform::GM45) {
      rig.mmio.define(0x10C0F).width(1).reset_value(4);
      rig.mmio.poke(0x10C0F, 4);
    }
    // i965GM: VCO code 1 (4000000 kHz) and GCFGC 12:8 = 3 (the third divisor, 10: a 400 MHz CDCLK).
    if (p == dlm::Platform::I965GM) {
      rig.mmio.define(0x10C0F).width(1).reset_value(1);
      rig.mmio.poke(0x10C0F, 1);
      pci.set_config(0, 2, 0, 0xF0, 0x0320);
    }
    // Gen2: IER, IIR, IMR and ISR are 16-bit registers (section 14.1).
    if (p == dlm::Platform::I830 || p == dlm::Platform::I845G || p == dlm::Platform::I85x || p == dlm::Platform::I865G) {
      for (uint64_t r : {0x20A0, 0x20A4, 0x20A8, 0x20AC}) rig.mmio.define(r).width(2);
    }
    if (rig.chip.pch != dlm::Pch::None) rig.mmio.poke(0xC6204, 125);
    // Cougar Point: SFUSE_STRAP_FUSE_LOCK set (the fuses are valid, section 1.5).
    if (rig.chip.pch == dlm::Pch::CougarPoint) rig.mmio.poke(0xC2014, dlm::reg::kSfuseStrapFuseLock);
    if (dlm::is_ddi(p)) {
      rig.mmio.poke(0x130040, 1u << 30 | 1u << 26);   // LCPLL locked, CD 450 MHz source
      model_hsw_well();
      // Section 7.4: SOUTH_CHICKEN2 FDI_MPHY_IOSFSB_RESET_STATUS (bit 13) follows FDI_MPHY_IOSFSB_RESET_CTL (bit 12).
      rig.mmio.define(0xC2004).on_write([this](uint64_t v) {
        rig.mmio.poke(0xC2004, (v & (1u << 12)) ? (v | (1u << 13)) : (v & ~uint64_t{1u << 13}));
      });
    }
    model_pipes();
    model_gmbus();
    model_crt();
    model_pps();
  }

  // --- Straps (section 1.5)
  // The detected bits are straps: read-only to the driver.
  void strap_g4x_hdmi(uint8_t port) { strap(port == 1 ? 0x61140 : 0x61160, 1u << 2); }
  void strap_pch_hdmi(uint8_t port) { strap(0xE1140 + 0x10u * (port - 1), 1u << 2); }
  void strap_cpu_edp() { strap(0x64000, 1u << 2); }
  void strap_ddi(bool b, bool c, bool d, bool a) {
    rig.mmio.poke(0xC2014, rig.mmio.peek(0xC2014) | (b ? 1u << 2 : 0) | (c ? 1u << 1 : 0) | (d ? 1u << 0 : 0));
    if (a) rig.mmio.poke(0x64000, rig.mmio.peek(0x64000) | 1u);
  }

  void strap(uint64_t address, uint32_t bit) {
    rig.mmio.define(address).read_only(bit);
    rig.mmio.poke(address, rig.mmio.peek(address) | bit);
  }

  // --- Monitors
  void plug(uint8_t pin, std::vector<uint8_t> edid) {
    monitors[pin].edid = std::move(edid);
    monitors[pin].present = true;
  }
  void unplug(uint8_t pin) { monitors[pin].present = false; }
  // An I2C device answering `addresses` (7-bit) on the GPIO pin pair of GMBUS pin `pin` (section 12.15 bit-banging; the GMBUS engine
  // does not reach it). Reads are answered `read_ahead` bytes at a time (see I2cLineBridge).
  void attach_i2c(uint8_t pin, hardware::II2cBus* bus, std::vector<uint8_t> addresses, uint32_t read_ahead = 128) {
    bridges.push_back(std::make_unique<I2cLineBridge>(*bus, std::move(addresses), read_ahead));
    lines.push_back(std::make_unique<FakeDdcLines>(rig, *bridges.back(), dlm::gmbus_pin_gpio(static_cast<dlm::GmbusPin>(pin))));
  }
  // A DisplayPort sink on AUX `channel` (rate code 0x0A HBR, `lanes`), with its EDID over I2C at 0x50.
  FakeAuxSink& attach_dp(uint8_t channel, uint8_t lanes, std::vector<uint8_t> edid, uint8_t rate_code = 0x0A) {
    const bool pch_aux = rig.chip.pch != dlm::Pch::None && !dlm::is_ddi(rig.chip.platform) && channel != 0;
    const bool vlv_aux = dlm::is_vlv_or_chv(rig.chip.platform);   // Valleyview/Cherryview: the display block at 0x180000
    const uint32_t control = (vlv_aux ? 0x1E4010u : pch_aux ? 0xE4010u : 0x64010u) + 0x100u * channel;
    aux[channel] = std::make_unique<FakeAuxSink>(rig.mmio, control);
    FakeAuxSink& s = *aux[channel];
    s.set_dpcd(0x000, {0x12, rate_code, static_cast<uint8_t>(lanes | 0x80), 0x01, 0x00, 0x00, 0x01});
    s.set_dpcd(0x202, {0x77, 0x77, 0x81});
    s.add_i2c(0x50, std::move(edid));
    return s;
  }

  dlm::DisplayDeviceConfig config(const dlm::VbtInfo* vbt = nullptr) {
    dlm::DisplayDeviceConfig c;
    c.allocator = &allocator;
    c.registers = &rig.mmio;
    c.time = &rig.time;
    c.chip = rig.chip;
    c.host = &host;
    c.vbt = vbt;
    c.pci = &pci;
    c.device = hardware::PciAddress{0, 2, 0};
    c.name = "fake intel display";
    return c;
  }

  // --- What the screen shows
  uint32_t transconf(uint8_t transcoder) const {
    const uint64_t base = transcoder == dlm::kTranscoderEdp ? 0x7F008 : 0x70008 + 0x1000u * transcoder;
    return static_cast<uint32_t>(rig.mmio.peek(base));
  }
  uint32_t plane_control(uint8_t plane) const { return static_cast<uint32_t>(rig.mmio.peek(0x70180 + 0x1000u * plane)); }
  uint32_t plane_stride(uint8_t plane) const { return static_cast<uint32_t>(rig.mmio.peek(0x70188 + 0x1000u * plane)); }
  uint32_t plane_surface(uint8_t plane) const { return static_cast<uint32_t>(rig.mmio.peek(0x7019C + 0x1000u * plane)); }
  uint32_t pipe_source(uint8_t pipe) const { return static_cast<uint32_t>(rig.mmio.peek(0x6001C + 0x1000u * pipe)); }

  Rig rig;
  MachineAllocator allocator;
  FakePci pci;
  Host host;
  std::map<uint8_t, Monitor> monitors;
  // The I2C devices on GPIO-driven pins (attach_i2c) and their line models.
  std::vector<std::unique_ptr<I2cLineBridge>> bridges;
  std::vector<std::unique_ptr<FakeDdcLines>> lines;
  std::unique_ptr<FakeAuxSink> aux[4];
  bool vga_load = true;          // the DAC sees a load when a VGA monitor is plugged in (pin 2)
  bool fdi_dead = false;
  uint32_t gmbus_transfers = 0;

 private:
  void model_hsw_well() {
    const auto update = [this](uint64_t) {
      const uint64_t any =
          (rig.mmio.peek(0x45400) | rig.mmio.peek(0x45404) | rig.mmio.peek(0x45408) | rig.mmio.peek(0x4540C)) & (1u << 31);
      const uint64_t ctl2 = rig.mmio.peek(0x45404);
      rig.mmio.poke(0x45404, any ? (ctl2 | (1u << 30)) : (ctl2 & ~uint64_t{1u << 30}));
    };
    for (uint64_t r : {0x45400, 0x45404, 0x45408, 0x4540C}) rig.mmio.define(r).on_write(update);
  }

  void follow_state(uint64_t conf) {
    rig.mmio.define(conf).read_only(0x40000000u).on_write([this, conf](uint64_t v) {
      rig.mmio.poke(conf, (v & ~uint64_t{0x40000000u}) | ((v & 0x80000000u) ? 0x40000000u : 0u));
    });
  }

  void model_pipes() {
    const dlm::Platform p = rig.chip.platform;
    const bool gen4 = !(p == dlm::Platform::I830 || p == dlm::Platform::I845G || p == dlm::Platform::I85x || p == dlm::Platform::I865G ||
                        p == dlm::Platform::I915G || p == dlm::Platform::I915GM || p == dlm::Platform::I945G ||
                        p == dlm::Platform::I945GM || p == dlm::Platform::G33 || p == dlm::Platform::Pineview);
    for (uint8_t pipe = 0; pipe < 3; ++pipe) {
      const uint64_t conf = 0x70008u + 0x1000u * pipe;
      if (gen4) follow_state(conf);
      rig.mmio.define(0x70000u + 0x1000u * pipe).on_read([this, conf](uint64_t v) -> uint64_t {
        return (rig.mmio.peek(conf) & 0x80000000u) ? (v + 7) % 800 : v;
      });
      rig.mmio.define(0x70040u + 0x1000u * pipe).on_read([this, conf, pipe](uint64_t v) -> uint64_t {
        const bool runs = (rig.mmio.peek(conf) & 0x80000000u) || (pipe == 0 && (rig.mmio.peek(0x7F008) & 0x80000000u));
        return runs ? v + 1 : v;
      });
    }
    if (dlm::is_ddi(p)) {
      follow_state(0x7F008);   // the eDP transcoder
      for (uint8_t port = 0; port < 5; ++port) {
        const uint64_t buf = 0x64000u + 0x100u * port;
        const uint64_t straps = rig.mmio.peek(buf);
        rig.mmio.define(buf).reset_value(dlm::reg::kDdiBufIsIdle | straps).on_write([this, buf](uint64_t v) {
          rig.mmio.poke(buf, (v & dlm::reg::kDdiBufCtlEnable) ? (v & ~uint64_t{dlm::reg::kDdiBufIsIdle}) : (v | dlm::reg::kDdiBufIsIdle));
        });
        rig.mmio.poke(buf, dlm::reg::kDdiBufIsIdle | straps);
        if (port != 4) rig.mmio.poke(0x64044u + 0x100u * port, dlm::reg::kDpTpStatusIdleDone);
      }
      rig.mmio.define(0x64444).on_read([this](uint64_t) -> uint64_t {
        const bool on = (rig.mmio.peek(0x64400) & dlm::reg::kDdiBufCtlEnable) && (rig.mmio.peek(0x64440) & dlm::reg::kDpTpCtlEnable) &&
                        (rig.mmio.peek(0x64440) & dlm::reg::kDpTpCtlFdiAutotrain) && (rig.mmio.peek(0xF000C) & dlm::reg::kFdiRxEnable);
        return on ? dlm::reg::kDpTpStatusAutotrainDone : 0;
      });
      rig.mmio.define(0xF0008).on_write([this](uint64_t v) {
        rig.mmio.poke(0xF0008, (v & dlm::reg::kTransEnable) ? (v | dlm::reg::kTransStateEnable) : (v & ~uint64_t{dlm::reg::kTransStateEnable}));
      });
      return;
    }
    if (rig.chip.pch == dlm::Pch::None) return;
    const bool ivb = p == dlm::Platform::IvyBridge;
    const bool cpt = rig.chip.pch == dlm::Pch::CougarPoint;
    for (uint8_t pipe = 0; pipe < 3; ++pipe) {
      follow_state(0xF0008u + 0x1000u * pipe);
      const uint64_t tx = 0x60100u + 0x1000u * pipe, rx = 0xF000Cu + 0x1000u * pipe, iir = 0xF0014u + 0x1000u * pipe;
      rig.mmio.define(iir).write_one_to_clear(0x7FF).on_read([this, tx, rx, ivb, cpt](uint64_t value) -> uint64_t {
        const uint32_t t = static_cast<uint32_t>(rig.mmio.peek(tx));
        const uint32_t r = static_cast<uint32_t>(rig.mmio.peek(rx));
        if (fdi_dead || !(t & dlm::reg::kFdiTxEnable) || !(r & dlm::reg::kFdiRxEnable)) return value;
        const uint32_t tp = ivb ? (t >> 8) & 3 : (t >> 28) & 3;
        const uint32_t rp = cpt ? (r >> 8) & 3 : (r >> 28) & 3;
        if (tp != rp) return value;
        if (tp == 0) value |= dlm::reg::kFdiRxBitLock;
        if (tp == 1) value |= dlm::reg::kFdiRxSymbolLock;
        return value;
      });
    }
  }

  void model_crt() {
    // GMCH: CRT_HOTPLUG_FORCE_DETECT (PORT_HOTPLUG_EN bit 3) clears at once; PORT_HOTPLUG_STAT 9:8 report a colour monitor (3) when
    // the VGA pin has one and the DAC sees its load.
    if (rig.chip.pch == dlm::Pch::None && !dlm::is_vlv_or_chv(rig.chip.platform)) {
      rig.mmio.define(0x61110).on_write([this](uint64_t v) {
        if (v & (1u << 3)) {
          rig.mmio.poke(0x61110, v & ~uint64_t{1u << 3});
          const bool there = monitors[2].present && vga_load;
          rig.mmio.poke(0x61114, (rig.mmio.peek(0x61114) & ~uint64_t{3u << 8}) | (there ? 3u << 8 : 0u));
        }
      });
      return;
    }
    // PCH ADPA: the force trigger (bit 16) clears at once, the monitor field 25:24 shows the monitor.
    const uint64_t adpa = 0xE1100;
    rig.mmio.define(adpa).on_write([this, adpa](uint64_t v) {
      uint64_t next = v;
      if (v & (1u << 16)) {
        next &= ~uint64_t{1u << 16};
        const bool there = monitors[2].present && vga_load;
        next = (next & ~uint64_t{3u << 24}) | (there ? 3u << 24 : 0u);
      }
      rig.mmio.poke(adpa, next);
    });
  }

  void model_pps() {
    const uint64_t control = rig.io.address(dlm::reg::kPpControl, 0);
    const uint64_t status = rig.io.address(dlm::reg::kPpStatus, 0);
    rig.mmio.define(control).on_write([this, status](uint64_t v) {
      const uint32_t on = dlm::reg::kPpOn | dlm::reg::kPpSequenceNone | dlm::reg::kPpSequenceStateOnIdle;
      rig.mmio.poke(status, (v & 1u) ? on : 0u);
    });
  }

  // --- GMBUS (section 12.15)
  void model_gmbus() {
    const auto& map = rig.io.map();
    g0_ = map.address(dlm::reg::kGmbus0);
    g1_ = map.address(dlm::reg::kGmbus1);
    g2_ = map.address(dlm::reg::kGmbus2);
    g3_ = map.address(dlm::reg::kGmbus3);
    rig.mmio.define(g0_).on_write([this](uint64_t v) {
      pin_ = static_cast<uint8_t>(v & 7u);
      if (v == 0) stop();
    });
    rig.mmio.define(g1_).on_write([this](uint64_t v) { command(static_cast<uint32_t>(v)); });
    rig.mmio.define(g2_).on_read([this](uint64_t) -> uint64_t { return status_; });
    rig.mmio.define(g3_)
        .on_write([this](uint64_t v) { written(static_cast<uint32_t>(v)); })
        .on_read([this](uint64_t) -> uint64_t { return read_word(); });
  }

  Monitor* device() {
    auto it = monitors.find(pin_);
    return it == monitors.end() || !it->second.present ? nullptr : &it->second;
  }
  void stop() {
    active_ = false;
    status_ = 0;
    segment_ = 0;
    target_ = 0;
  }
  bool address(uint8_t a, bool read) {
    if (!device()) return false;
    if (a == 0x50 || (a == 0x30 && !read)) {
      target_ = a;
      return true;
    }
    return false;
  }
  bool put(uint8_t byte) {
    if (target_ == 0x30) segment_ = byte;
    else if (target_ == 0x50) offset_ = byte;
    else return false;
    return true;
  }
  uint8_t get() {
    Monitor* m = device();
    const uint32_t at = uint32_t{segment_} * 256u + offset_;
    offset_ = static_cast<uint8_t>(offset_ + 1);
    return m && at < m->edid.size() ? m->edid[at] : 0xFF;
  }
  void nak() { status_ = dlm::reg::kGmbusActive | dlm::reg::kGmbusSatoer; }
  void command(uint32_t v) {
    if (v & dlm::reg::kGmbusSwClrInt) {
      status_ &= ~(dlm::reg::kGmbusSatoer | dlm::reg::kGmbusHwRdy | dlm::reg::kGmbusHwWaitPhase);
      return;
    }
    if (!(v & dlm::reg::kGmbusSwRdy)) return;
    if (v & dlm::reg::kGmbusCycleStop) {
      active_ = false;
      status_ = 0;
      segment_ = 0;
      return;
    }
    if (status_ & dlm::reg::kGmbusSatoer) return;
    ++gmbus_transfers;
    active_ = true;
    status_ = dlm::reg::kGmbusActive;
    const uint8_t a = static_cast<uint8_t>((v >> 1) & 0x7F);
    reading_ = v & 1u;
    remaining_ = (v >> 16) & 0x1FF;
    if (v & dlm::reg::kGmbusCycleIndex) {
      if (!address(a, false) || !put(static_cast<uint8_t>(v >> 8))) return nak();
    }
    if (!address(a, reading_)) return nak();
    if (reading_) {
      status_ |= remaining_ ? dlm::reg::kGmbusHwRdy : dlm::reg::kGmbusHwWaitPhase;
      return;
    }
    consume(static_cast<uint32_t>(rig.mmio.peek(g3_)));
  }
  void consume(uint32_t word) {
    for (uint32_t b = 0; b < 4 && remaining_ > 0; ++b, --remaining_) {
      if (!put(static_cast<uint8_t>(word >> (8 * b)))) return nak();
    }
    status_ |= dlm::reg::kGmbusHwRdy;
    if (remaining_ == 0) status_ |= dlm::reg::kGmbusHwWaitPhase;
  }
  void written(uint32_t v) {
    if (!active_ || reading_ || remaining_ == 0 || (status_ & dlm::reg::kGmbusSatoer)) return;
    consume(v);
  }
  uint32_t read_word() {
    if (!active_ || !reading_ || !(status_ & dlm::reg::kGmbusHwRdy)) return 0;
    uint32_t word = 0;
    for (uint32_t b = 0; b < 4 && remaining_ > 0; ++b, --remaining_) word |= uint32_t{get()} << (8 * b);
    if (remaining_ == 0) status_ = (status_ & ~dlm::reg::kGmbusHwRdy) | dlm::reg::kGmbusHwWaitPhase;
    return word;
  }

  uint64_t g0_ = 0, g1_ = 0, g2_ = 0, g3_ = 0;
  uint8_t pin_ = 0;
  uint32_t status_ = 0;
  uint32_t remaining_ = 0;
  bool reading_ = false;
  bool active_ = false;
  uint8_t target_ = 0;
  uint8_t segment_ = 0;
  uint8_t offset_ = 0;
};

}  // namespace intel_display_legacy_test
