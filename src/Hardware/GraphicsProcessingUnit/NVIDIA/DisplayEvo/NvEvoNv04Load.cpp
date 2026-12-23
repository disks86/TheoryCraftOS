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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoNv04Load.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoRegisters.hpp"

namespace hardware::nv_evo {

namespace {

constexpr uint32_t pack_test_value(uint32_t channel) {
  const uint32_t c = channel & 0x3ffu;
  return c | c << 10 | c << 20;
}

}  // namespace

NvEvoStatus NvEvoNv04LoadDetect::wait_display_bit(bool set) {
  bool lost = false;
  const bool ok = driver::IRegisterSpace::poll(vga_.time(), kEdgeTimeoutUs, 10, [&] {
    const uint8_t status = vga_.input_status1(0);
    if (status == 0xff) lost = true;
    return lost || ((status & nv04::input_status1::kDisplayDisabled) != 0) == set;
  });
  if (!ok) [[unlikely]] return NvEvoStatus::Timeout;
  if (lost) [[unlikely]] return NvEvoStatus::DeviceLost;
  return NvEvoStatus::Ok;
}

NvEvoStatus NvEvoNv04LoadDetect::sample(bool& sense) {
  // A blanking edge: clear, set, clear (12.1.8 step 5).
  constexpr bool kEdge[3] = {false, true, false};
  for (const bool want : kEdge)
    if (const NvEvoStatus s = wait_display_bit(want); s != NvEvoStatus::Ok) [[unlikely]] return s;
  vga_.time().delay_us(100);
  bool last = (vga_.input_status0(0) & nv04::kInputStatus0Sense) != 0;
  for (uint32_t i = 0; i < kSettleReads; ++i) {
    vga_.time().delay_us(100);
    const bool now = (vga_.input_status0(0) & nv04::kInputStatus0Sense) != 0;
    if (now == last) break;
    last = now;
  }
  sense = last;
  return NvEvoStatus::Ok;
}

NvEvoStatus NvEvoNv04LoadDetect::detect_vga_sense(bool& present) {
  driver::IRegisterSpace& r = vga_.bar0();
  if (const NvEvoStatus s = vga_.select_head(0); s != NvEvoStatus::Ok) [[unlikely]] return s;
  // Step 1: sync on, screen on, DAC powered.
  const uint8_t cr17 = vga_.crtc(0, nv04::cr::kModeControl);
  vga_.set_crtc(0, nv04::cr::kModeControl, static_cast<uint8_t>(cr17 | 0x80u));
  const uint8_t sr01 = vga_.seq(0, 0x01);
  vga_.set_seq(0, 0x01, static_cast<uint8_t>(sr01 & ~0x20u));
  const uint32_t test = r.read32(nv04::kTestControl);
  r.write32(nv04::kTestControl, test & ~nv04::test_control::kDacPowerDown);
  vga_.time().delay_us(10000);
  // Steps 2 to 4.
  const uint8_t cr28 = vga_.crtc(0, nv04::cr::kPixel);
  vga_.set_crtc(0, nv04::cr::kPixel, static_cast<uint8_t>(cr28 & ~0x83u));
  const uint8_t cr1a = vga_.crtc(0, nv04::cr::kRepaint1);
  vga_.set_crtc(0, nv04::cr::kRepaint1, static_cast<uint8_t>(cr1a & 0x3fu));
  const NvEvoNv04Rgb entry0 = vga_.palette_entry(0, 0);
  const uint8_t mask = vga_.pixel_mask(0);
  vga_.set_pixel_mask(0, 0);
  const uint32_t general = r.read32(nv04::kGeneralControl);
  r.write32(nv04::kGeneralControl,
            (general & ~(nv04::general_control::kPalette8 | (3u << 16))) | nv04::general_control::kPixelMix);
  // Step 5: the blue ramp.
  NvEvoStatus status = NvEvoStatus::Ok;
  uint32_t blue = 8;
  bool sensed = false;
  for (; blue < 0x18; ++blue) {
    NvEvoNv04Rgb colour;
    colour.b = static_cast<uint8_t>(blue);
    vga_.set_palette_entry(0, 0, colour);
    bool first = false, second = false;
    uint32_t tries = 0;
    do {
      status = sample(first);
      if (status == NvEvoStatus::Ok) status = sample(second);
      ++tries;
    } while (status == NvEvoStatus::Ok && first != second && tries < kSampleTries);
    sensed = first && first == second;
    if (status != NvEvoStatus::Ok || !sensed) break;
  }
  // Step 6: restore.
  r.write32(nv04::kGeneralControl, general);
  vga_.set_pixel_mask(0, mask);
  vga_.set_palette_entry(0, 0, entry0);
  vga_.set_crtc(0, nv04::cr::kRepaint1, cr1a);
  vga_.set_crtc(0, nv04::cr::kPixel, cr28);
  r.write32(nv04::kTestControl, test);
  vga_.set_seq(0, 0x01, sr01);
  vga_.set_crtc(0, nv04::cr::kModeControl, cr17);
  if (status != NvEvoStatus::Ok) [[unlikely]] return status;
  present = blue == 0x18 && sensed;
  return NvEvoStatus::Ok;
}

NvEvoStatus NvEvoNv04LoadDetect::detect_test_point(uint32_t dac, bool tv, bool component_output, NvEvoNv04Sense& out) {
  const NvEvoNv04Config& c = vga_.config();
  if (dac > 1 || !c.gf4) [[unlikely]] return NvEvoStatus::BadArgument;
  driver::IRegisterSpace& r = vga_.bar0();
  const uint32_t dac_offset = dac != 0 ? nv04::kSecondDac : 0u;
  // Step 1: the test value.
  const uint32_t bios_value = tv ? bios_.tv_dac_load_value() : bios_.dac_load_value();
  const uint32_t testval = bios_value != 0 ? pack_test_value(bios_value) : tv ? 0x0a0280a0u : 0x14050140u;
  // Step 2: power the DAC.
  const uint32_t dac_test = r.read32(nv04::kTestControl + dac_offset);
  r.write32(nv04::kTestControl + dac_offset, dac_test & ~nv04::test_control::kDacPowerDown);
  const uint32_t power2 = r.read32(nv04::kPowerCtrl2);
  r.write32(nv04::kPowerCtrl2, power2 & 0xd7ffffffu);
  uint32_t power4 = 0;
  if (dac != 0) {
    power4 = r.read32(nv04::kPowerCtrl4);
    r.write32(nv04::kPowerCtrl4, power4 & ~0x30u);
  }
  // Step 3: the TV DAC GPIOs (functions a board may not have).
  constexpr uint8_t kTvGpios[2] = {gpio_function::kTvDac0, gpio_function::kTvDac1};
  bool had[2] = {false, false}, was[2] = {false, false};
  NvEvoStatus gpio_status = NvEvoStatus::Ok;
  for (uint32_t i = 0; i < 2; ++i) {
    had[i] = gpio_.get(bios_, kTvGpios[i], NvEvoGpio::kAnyLine, was[i]) == NvEvoStatus::Ok;
    if (!had[i]) continue;
    const NvEvoStatus s = gpio_.set(bios_, kTvGpios[i], NvEvoGpio::kAnyLine, tv);
    if (gpio_status == NvEvoStatus::Ok) gpio_status = s;
  }
  vga_.time().delay_us(4000);
  // Step 4: route the DAC to a running head.
  const uint32_t dacclk = r.read32(nv04::kDacClk + dac_offset);
  uint32_t head = (dacclk >> 8) & 1u;
  if (head >= c.heads) head = 0;
  if (c.two_heads() && (vga_.crtc(head, nv04::cr::kRepaint1) & 0xc0u) == 0xc0u) head ^= 1u;
  uint32_t route = (dacclk & ~0x111u) | head << 8;
  if (c.nv40()) route = (route & ~(0x1fu << 16)) | (tv ? 0x1au << 16 : 0u);
  r.write32(nv04::kDacClk + dac_offset, route);
  vga_.time().delay_us(1000);
  r.write32(nv04::kDacClk + dac_offset, route | 1u);
  // Step 5: the test point on the head.
  const uint32_t head_offset = head * nv04::kHeadStride;
  const uint32_t testpoint = r.read32(nv04::kTestPointData + head_offset);
  const uint32_t head_test = r.read32(nv04::kTestControl + head_offset);
  r.write32(nv04::kTestPointData + head_offset, 0x80000000u | testval);
  r.write32(nv04::kTestControl + head_offset, head_test | nv04::test_control::kTestPoint);
  vga_.time().delay_us(5000);
  // Step 6: two samples ANDed.
  const uint32_t sample = r.read32(nv04::kTestControl + dac_offset) & r.read32(nv04::kTestControl + dac_offset);
  // Step 7: restore.
  r.write32(nv04::kTestPointData + head_offset, testpoint);
  r.write32(nv04::kTestControl + head_offset, head_test);
  r.write32(nv04::kDacClk + dac_offset, dacclk);
  if (dac != 0) r.write32(nv04::kPowerCtrl4, power4);
  r.write32(nv04::kPowerCtrl2, power2);
  r.write32(nv04::kTestControl + dac_offset, dac_test);
  for (uint32_t i = 0; i < 2; ++i) {
    if (!had[i]) continue;
    const NvEvoStatus s = gpio_.set(bios_, kTvGpios[i], NvEvoGpio::kAnyLine, was[i]);
    if (gpio_status == NvEvoStatus::Ok) gpio_status = s;
  }
  if (sample == 0xffffffffu) [[unlikely]] return NvEvoStatus::DeviceLost;
  if (gpio_status != NvEvoStatus::Ok) [[unlikely]] return gpio_status;
  if (tv) {
    out = nv_evo_nv17_tv_sense(sample >> 28, component_output);
  } else {
    out = (sample & nv04::test_control::kSenseAllHigh) != 0 ? NvEvoNv04Sense::Present : NvEvoNv04Sense::None;
  }
  return NvEvoStatus::Ok;
}

}  // namespace hardware::nv_evo
