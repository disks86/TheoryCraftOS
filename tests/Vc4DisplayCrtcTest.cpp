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

// Vc4DisplayCrtc against register models of the HVS and a pixel valve sharing one event log with a recording encoder: the CRTC enable order of 12.4 and
// the disable order of 12.6 across the three blocks; every step failing in turn with everything undone (vblank off, HVS channel off, pixel valve off, the
// encoder's reference dropped); refusals that touch nothing; and the firmware handover of section 8 step 3 on BCM2711 (FIFO from DISPEOLN / DISPDITHER)
// and BCM2712 (fixed wiring), with the cases that leave the hardware alone.
#include <stdint.h>
#include <stdio.h>
#include <string>
#include "DriverEventLog.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/Broadcom/Vc4Display/Vc4DisplayCrtc.hpp"
#include "Hardware/GraphicsProcessingUnit/Broadcom/Vc4Display/Vc4DisplayRegisters.hpp"
#include "RegisterModel.hpp"

using namespace hardware;
using namespace hardware::vc4_display;
using namespace drivertest;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

struct FakeEncoder final : ICrtcEncoder {
  EventLog& log;
  Encoder which;
  int references = 0;
  bool fail_configure = false, fail_enable = false, fail_post_enable = false, fail_take_over = false;
  FakeEncoder(EventLog& l, Encoder e) : log(l), which(e) {}
  Encoder kind() const override { return which; }
  bool pre_configure(const DisplayMode&) override {
    log.add("enc pre_configure");
    if (fail_configure) return false;
    ++references;
    return true;
  }
  bool pre_enable(const DisplayMode&) override { log.add("enc pre_enable"); return !fail_enable; }
  bool post_enable(const DisplayMode&) override { log.add("enc post_enable"); return !fail_post_enable; }
  void post_disable() override { log.add("enc post_disable"); }
  void power_down() override { log.add("enc power_down"); --references; }
  bool take_over() override {
    log.add("enc take_over");
    if (fail_take_over) return false;
    ++references;
    return true;
  }
};

struct Rig {
  EventLog log;
  const ChipInfo& chip;
  RegisterModel hvs_regs;
  RegisterModel pv_regs{"pv", 0x100, &log};
  FakeDriverTime time{&log};
  Hvs hvs;
  PixelValve pv;
  FakeEncoder encoder;
  Crtc crtc;
  Rig(Chip c, const char* pv_compatible, Encoder e)
      : chip(chip_info(c)), hvs_regs("hvs", chip.hvs_window_bytes, &log), hvs(hvs_regs, chip),
        pv(pv_regs, chip, *pixel_valve_by_compatible(chip, pv_compatible), time), encoder(log, e), crtc(hvs, pv, encoder) {
    if (chip.generation != Generation::Gen6) {
      hvs_regs.define(reg::kScalerDispstat).write_one_to_clear();
      for (uint32_t x = 0; x < kFifoCount; ++x) hvs_regs.define(reg::scaler_dispstatx(x)).reset_value(reg::kScalerDispstatxEmpty);
    } else {
      hvs_regs.define(reg::kScaler6CxmSize).reset_value(8192).read_only();
    }
    pv_regs.define(reg::kPvIntstat).write_one_to_clear();
    CHECK(hvs.bring_up(KernelSet::Mainline) == HvsStatus::Ok);
    log.clear();
  }
  std::string pvw(uint32_t offset, uint32_t value) { return "pv w " + hex(offset) + " " + hex(value); }
  std::string hvsw(uint32_t offset, uint32_t value) { return "hvs w " + hex(offset) + " " + hex(value); }
  // Off: no vblank interrupt, EN and VIDEN clear, the HVS channel not enabled, the encoder's reference given back.
  bool all_off(uint32_t fifo) {
    const bool hvs_off = chip.generation == Generation::Gen6
                             ? (hvs_regs.peek(reg::scaler6_dispx_ctrl0(chip.chip == Chip::Bcm2712D0, fifo)) & reg::kScaler6DispxCtrl0Enb) == 0
                             : (hvs_regs.peek(reg::scaler_dispctrlx(fifo)) & reg::kScalerDispctrlxEnable) == 0;
    return pv_regs.peek(reg::kPvInten) == 0 && (pv_regs.peek(reg::kPvControl) & reg::kPvControlEn) == 0 &&
           (pv_regs.peek(reg::kPvVControl) & reg::kPvVcontrolViden) == 0 && hvs_off && encoder.references == 0;
  }
};

const DisplayMode k1080p{148500, 1920, 2008, 2052, 2200, 1080, 1084, 1089, 1125, false, false};

void enable_disable_order() {
  Rig rig(Chip::Bcm2711, "brcm,bcm2711-pixelvalve2", Encoder::Hdmi0);
  CHECK(rig.crtc.enable(k1080p, 1, 100) == CrtcStatus::Ok);
  CHECK(rig.crtc.enabled() && *rig.crtc.fifo() == 1);
  const uint32_t ctrl1 = reg::scaler_dispctrlx(1);
  CHECK(rig.log.in_order({
      rig.pvw(reg::kPvInten, reg::kPvIntVfpStart),                                         // 1 vblank on
      rig.hvsw(reg::scaler_displistx(1), 100),                                             // 2 list head first,
      rig.hvsw(ctrl1, reg::kScalerDispctrlxReset),                                         //   reset,
      rig.hvsw(ctrl1, reg::kScalerDispctrlxEnable | reg::kScaler5DispctrlxWidth.place(1920) | reg::kScaler5DispctrlxHeight.place(1080)),
      "enc pre_configure",                                                                 // 3
      rig.pvw(reg::kPvControl, 0x06177002),                                                // 4 PV configured
      rig.pvw(reg::kPvControl, 0x06177003),                                                // 5 EN
      "enc pre_enable",                                                                    // 6
      rig.pvw(reg::kPvVControl, 0x3),                                                      // 7 VIDEN
      "enc post_enable",                                                                   // 8
  }));
  CHECK(rig.crtc.enable(k1080p, 1, 100) == CrtcStatus::Busy);

  rig.log.clear();
  CHECK(rig.crtc.disable());
  CHECK(rig.log.in_order({
      rig.pvw(reg::kPvVControl, 0x2),        // 1 VIDEN off (polled)
      "delay 20000",                         // 2 the 20 ms
      "enc post_disable",                    // 3
      rig.pvw(reg::kPvControl, 0x06177002),  // 4 EN cleared,
      rig.pvw(reg::kPvControl, 0x06177002),  //   FIFO_CLR (already set)
      rig.hvsw(ctrl1, reg::kScalerDispctrlxReset),   // 5 channel reset,
      rig.hvsw(ctrl1, 0),                    //   then off
      "enc power_down",                      // 6
      rig.pvw(reg::kPvInten, 0),             // vblank off last
  }));
  CHECK(!rig.crtc.enabled() && rig.all_off(1));
  // A second disable does nothing.
  rig.log.clear();
  CHECK(rig.crtc.disable() && rig.log.size() == 0);
  CHECK(rig.pv_regs.violations().empty() && rig.hvs_regs.violations().empty());
}

void failures() {
  {
    // The pixel valve refuses the encoder (PV2 of BCM2711 drives HDMI0 only): nothing is touched.
    Rig rig(Chip::Bcm2711, "brcm,bcm2711-pixelvalve2", Encoder::Vec);
    CHECK(rig.crtc.enable(k1080p, 1, 100) == CrtcStatus::BadMode);
    CHECK(rig.log.size() == 0 && rig.encoder.references == 0);
  }
  {
    Rig rig(Chip::Bcm2711, "brcm,bcm2711-pixelvalve2", Encoder::Hdmi0);
    DisplayMode bad = k1080p;
    bad.hsync_start = 1000;   // out of order
    CHECK(rig.crtc.enable(bad, 1, 100) == CrtcStatus::BadMode && rig.log.size() == 0);
    // The HVS refuses a list head outside display-list memory: vblank is switched off again.
    CHECK(rig.crtc.enable(k1080p, 1, 0x7fffffff) == CrtcStatus::HvsRefused);
    CHECK(rig.all_off(1) && !rig.log.contains("enc pre_configure"));
    CHECK(rig.crtc.enable(k1080p, 3, 100) == CrtcStatus::HvsRefused && rig.all_off(1));
  }
  {
    Rig rig(Chip::Bcm2711, "brcm,bcm2711-pixelvalve2", Encoder::Hdmi0);
    rig.encoder.fail_configure = true;
    CHECK(rig.crtc.enable(k1080p, 0, 100) == CrtcStatus::EncoderConfigure);
    CHECK(rig.all_off(0) && !rig.crtc.enabled());
    CHECK(rig.pv_regs.writes_to(reg::kPvControl).empty());   // the pixel valve was never configured
  }
  {
    Rig rig(Chip::Bcm2711, "brcm,bcm2711-pixelvalve2", Encoder::Hdmi0);
    rig.encoder.fail_enable = true;
    CHECK(rig.crtc.enable(k1080p, 2, 100) == CrtcStatus::EncoderEnable);
    CHECK(rig.all_off(2) && rig.log.in_order({"enc pre_enable", "enc post_disable", "enc power_down"}));
    CHECK(rig.pv_regs.writes_to(reg::kPvVControl).back() != 0x3);   // VIDEN never set
  }
  {
    Rig rig(Chip::Bcm2711, "brcm,bcm2711-pixelvalve2", Encoder::Hdmi0);
    rig.encoder.fail_post_enable = true;
    CHECK(rig.crtc.enable(k1080p, 0, 100) == CrtcStatus::EncoderPostEnable);
    CHECK(rig.all_off(0) && !rig.crtc.enabled());
    CHECK(rig.log.in_order({"enc post_enable", "delay 20000", "enc post_disable", "enc power_down"}));
  }
  {
    // VIDEN never clears: disable reports it and still runs every step.
    Rig rig(Chip::Bcm2711, "brcm,bcm2711-pixelvalve2", Encoder::Hdmi0);
    CHECK(rig.crtc.enable(k1080p, 0, 100) == CrtcStatus::Ok);
    rig.pv_regs.define(reg::kPvVControl).read_only(reg::kPvVcontrolViden);
    rig.log.clear();
    CHECK(!rig.crtc.disable());
    CHECK(rig.log.in_order({"enc post_disable", "enc power_down", rig.pvw(reg::kPvInten, 0)}));
    CHECK(!rig.crtc.enabled() && rig.encoder.references == 0);
  }
}

void handover_bcm2711() {
  {
    // The firmware left PV2 (output 4) running from FIFO 2 (DISPEOLN.DSP4_MUX = 2).
    Rig rig(Chip::Bcm2711, "brcm,bcm2711-pixelvalve2", Encoder::Hdmi0);
    rig.hvs_regs.poke(reg::kScalerDispeoln, reg::kScalerDispeolnDsp4Mux.place(2));
    rig.hvs_regs.poke(reg::scaler_dispctrlx(2), reg::kScalerDispctrlxEnable | 1920);
    rig.pv_regs.poke(reg::kPvControl, reg::kPvControlEn);
    rig.pv_regs.poke(reg::kPvVControl, reg::kPvVcontrolViden | reg::kPvVcontrolContinuous);
    CHECK(rig.crtc.take_over_from_firmware() == Handover::ShutDown);
    CHECK(rig.log.in_order({"enc take_over", rig.pvw(reg::kPvVControl, 0x2), "delay 20000", "enc post_disable",
                            rig.hvsw(reg::scaler_dispctrlx(2), 0), "enc power_down"}));
    CHECK(rig.all_off(2) && !rig.crtc.enabled());
  }
  {
    // Running, but the mux connects no FIFO: left alone.
    Rig rig(Chip::Bcm2711, "brcm,bcm2711-pixelvalve4", Encoder::Hdmi1);
    rig.hvs_regs.poke(reg::kScalerDispdither, reg::kScalerDispditherDsp5Mux.place(3));
    rig.pv_regs.poke(reg::kPvControl, reg::kPvControlEn);
    rig.pv_regs.poke(reg::kPvVControl, reg::kPvVcontrolViden);
    CHECK(rig.crtc.take_over_from_firmware() == Handover::NoFifo);
    CHECK(rig.pv_regs.writes().empty() && rig.encoder.references == 0);
    // The FIFO is known, but the encoder cannot be powered: left running.
    rig.hvs_regs.poke(reg::kScalerDispdither, reg::kScalerDispditherDsp5Mux.place(0));
    rig.encoder.fail_take_over = true;
    CHECK(rig.crtc.take_over_from_firmware() == Handover::PowerFailed);
    CHECK(rig.pv_regs.writes().empty() && rig.encoder.references == 0);
    rig.encoder.fail_take_over = false;
    CHECK(rig.crtc.take_over_from_firmware() == Handover::ShutDown && rig.all_off(0));
  }
  {
    // Not running (VIDEN clear), or not on the HDMI encoder: nothing.
    Rig rig(Chip::Bcm2711, "brcm,bcm2711-pixelvalve2", Encoder::Hdmi0);
    rig.pv_regs.poke(reg::kPvControl, reg::kPvControlEn);
    CHECK(rig.crtc.take_over_from_firmware() == Handover::NotRunning);
    rig.pv_regs.poke(reg::kPvVControl, reg::kPvVcontrolViden);
    rig.pv_regs.poke(reg::kPvControl, reg::kPvControlEn | reg::kPvControlClkSelect.place(1));
    CHECK(rig.crtc.take_over_from_firmware() == Handover::NotRunning);
    CHECK(rig.pv_regs.writes().empty());
  }
  {
    // A pixel valve that is not an HDMI one is never touched, running or not.
    Rig rig(Chip::Bcm2711, "brcm,bcm2711-pixelvalve0", Encoder::Dpi);
    rig.pv_regs.poke(reg::kPvControl, reg::kPvControlEn);
    rig.pv_regs.poke(reg::kPvVControl, reg::kPvVcontrolViden);
    CHECK(rig.crtc.take_over_from_firmware() == Handover::NotHdmi);
    CHECK(rig.pv_regs.writes().empty() && rig.pv_regs.read_count(reg::kPvControl) == 0);
  }
}

void handover_bcm2712() {
  // BCM2712 PV1 (output 1) is always fed by FIFO 1.
  Rig rig(Chip::Bcm2712D0, "brcm,bcm2712-pixelvalve1", Encoder::Hdmi1);
  rig.pv_regs.poke(reg::kPvControl, reg::kPvControlEn);
  rig.pv_regs.poke(reg::kPvVControl, reg::kPvVcontrolViden);
  CHECK(rig.crtc.take_over_from_firmware() == Handover::ShutDown);
  CHECK(rig.all_off(1));
  CHECK(rig.log.in_order({"enc take_over", "enc post_disable", "enc power_down"}));
  // And an ordinary enable / disable on GEN6.
  rig.log.clear();
  CHECK(rig.crtc.enable(k1080p, 1, 200) == CrtcStatus::Ok);
  CHECK(rig.log.in_order({rig.pvw(reg::kPvInten, reg::kPvIntVfpStart), rig.hvsw(reg::scaler6_dispx_lptrs(true, 1), 200), "enc pre_configure",
                          "enc pre_enable", "enc post_enable"}));
  CHECK(rig.crtc.disable() && rig.all_off(1));
  CHECK(rig.pv_regs.violations().empty() && rig.hvs_regs.violations().empty());
}

}  // namespace

int main() {
  enable_disable_order();
  failures();
  handover_bcm2711();
  handover_bcm2712();
  if (g_failed) {
    printf("Vc4DisplayCrtcTest: %d failed\n", g_failed);
    return 1;
  }
  printf("Vc4DisplayCrtcTest: all passed\n");
  return 0;
}
