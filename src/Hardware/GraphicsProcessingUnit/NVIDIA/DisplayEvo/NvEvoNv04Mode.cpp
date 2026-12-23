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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoNv04Mode.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoNv04Pll.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoRegisters.hpp"

namespace hardware::nv_evo {

namespace {

constexpr uint8_t bit(uint32_t value, uint32_t n) { return static_cast<uint8_t>((value >> n) & 1u); }
constexpr uint8_t byte(uint32_t value) { return static_cast<uint8_t>(value & 0xffu); }

constexpr bool host_big_endian() { return __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__; }

constexpr uint32_t floor_pow2(uint64_t v) { return v == 0 ? 0u : static_cast<uint32_t>(uint64_t{1} << (63 - __builtin_clzll(v))); }
constexpr uint32_t log2_of(uint32_t pow2) { return pow2 == 0 ? 0u : 31u - static_cast<uint32_t>(__builtin_clz(pow2)); }

// Writes the FIFO registers of an arbitration result into a state (CR47 from NV20).
void encode_fifo(const NvEvoNv04Config& config, const NvEvoNv04Arb& arb, NvEvoNv04HeadState& s) {
  s.cr[nv04::cr::kFifoBurst] = arb.cr1b;
  s.cr[nv04::cr::kFifoLowWatermark] = arb.cr20;
  if (config.nv20()) s.cr[nv04::cr::kFifoWatermarkHigh] = arb.cr47;
}

NvEvoStatus arb_nv04(const NvEvoNv04ArbInput& in, NvEvoNv04Arb& out) {
  constexpr int64_t kMega = 1000000;
  const int64_t pclk = in.pclk_khz, mclk = in.mclk_khz, nvclk = in.nvclk_khz, bpp = in.bpp;
  const int64_t cbs = 128, nvclks = 10, mclks = 13 + int64_t{in.cas};
  int64_t extra = 3, lwm = 0;
  for (;;) {
    const int64_t mclk_loop = mclks + extra;
    const int64_t us_m = mclk_loop * kMega / mclk;
    const int64_t us_n = nvclks * kMega / nvclk;
    const int64_t us_p = nvclks * kMega / pclk;
    const int64_t drain = pclk * bpp / 8;
    const int64_t cpm_us = 3 * int64_t{in.page_miss} * kMega / mclk;
    const int64_t us_crt = cpm_us + us_m + us_n + us_p;
    lwm = us_crt * drain / kMega + 1;
    const int64_t m1 = lwm + cbs - 512;
    const int64_t p1 = (m1 * pclk / mclk) * bpp / 8;
    const bool retry = (p1 < m1 && m1 > 0) || lwm > 519;
    if (!retry || extra == 0) break;
    --extra;
  }
  lwm = lwm < 384 ? 384 : lwm;
  out.burst = static_cast<uint32_t>(cbs);
  out.lwm = static_cast<uint32_t>(lwm);
  return NvEvoStatus::Ok;
}

NvEvoStatus arb_nv10(const NvEvoNv04ArbInput& in, NvEvoNv04Arb& out) {
  constexpr int64_t kMega = 1000000;
  const int64_t pclk = in.pclk_khz, mclk = in.mclk_khz, nvclk = in.nvclk_khz, bpp = in.bpp, width = in.mem_width;
  const int64_t fill_rate = mclk * width / 8, drain_rate = pclk * bpp / 8;
  const int64_t fifo_len = in.two_heads ? 1536 : 1024;
  const int64_t pclks = 4, nvclks = 9, mclks = 18 + (in.mem_type == 0 ? 2 : 1) * width / 32;
  const int64_t fill_lat = mclks * kMega / mclk + nvclks * kMega / nvclk + pclks * kMega / pclk;
  const int64_t xclks = 4 * int64_t{in.page_miss} + mclks + (bpp == 32 ? 8 : 4);
  int64_t extra_lat = xclks * kMega / mclk;
  if (in.two_heads) extra_lat += fill_lat + extra_lat + 80;
  const int64_t margin = (fill_rate - drain_rate) / 1000;
  if (margin <= 0) [[unlikely]] return NvEvoStatus::BadArgument;   // the memory cannot keep up with the scanout
  const int64_t max_burst_o = (1 + fifo_len - extra_lat * drain_rate / kMega) * (fill_rate / 1000) / margin;
  int64_t burst = max_burst_o;
  burst = burst < 1024 ? burst : 1024;
  const int64_t by_fill = 80 * fill_rate / kMega;
  burst = burst < by_fill ? burst : by_fill;
  if (burst < 16) [[unlikely]] return NvEvoStatus::BadArgument;
  const uint32_t burst2 = floor_pow2(static_cast<uint64_t>(burst));
  const int64_t min_lwm = (fill_lat + extra_lat) * drain_rate / kMega + 1;
  const int64_t max_lwm = fifo_len - burst2 + fill_lat * drain_rate / kMega + burst2 * drain_rate / fill_rate;
  const int64_t lwm = min_lwm + 10 * (max_lwm - min_lwm) / 100;
  if (lwm <= 0) [[unlikely]] return NvEvoStatus::BadArgument;
  out.burst = burst2;
  out.lwm = static_cast<uint32_t>(lwm);
  return NvEvoStatus::Ok;
}

}  // namespace

NvEvoStatus nv_evo_nv04_timing(const NvEvoNv04Mode& m, bool flat_panel, NvEvoNv04Timing& out) {
  const bool horizontal = m.hdisplay >= 8 && m.hsync_start >= m.hdisplay && m.hsync_end > m.hsync_start && m.htotal >= m.hsync_end && m.htotal / 8 >= 5;
  const bool vertical = m.vdisplay >= 3 && m.vsync_start >= m.vdisplay && m.vsync_end > m.vsync_start && m.vtotal >= m.vsync_end;
  if (!horizontal || !vertical || m.clock_khz == 0) [[unlikely]] return NvEvoStatus::BadArgument;
  NvEvoNv04Timing t;
  t.horiz_display = m.hdisplay / 8u - 1;
  t.horiz_start = m.hsync_start / 8u + 1;
  t.horiz_end = m.hsync_end / 8u + 1;
  t.horiz_total = m.htotal / 8u - 5;
  t.horiz_blank_start = m.hdisplay / 8u - 1;
  t.horiz_blank_end = m.htotal / 8u - 1;
  t.vert_display = m.vdisplay - 1u;
  t.vert_start = m.vsync_start - 1u;
  t.vert_end = m.vsync_end - 1u;
  t.vert_total = m.vtotal - 2u;
  t.vert_blank_start = m.vdisplay - 1u;
  t.vert_blank_end = m.vtotal - 1u;
  if (flat_panel) {
    // The PRAMDAC flat-panel timing generator makes the panel timing; the CRTC only has to keep running (12.1.2).
    if (t.horiz_total < 5 || t.vert_total < 3) [[unlikely]] return NvEvoStatus::BadArgument;
    t.vert_start = t.vert_total - 3;
    t.vert_end = t.vert_total - 2;
    t.vert_blank_start = t.vert_start;
    t.horiz_start = t.horiz_total - 5;
    t.horiz_end = t.horiz_total - 2;
    t.horiz_blank_end = t.horiz_total + 4;
  }
  if (m.interlaced) t.vert_total |= 1u;
  // Horizontal values have 9 bits (CR2D), the vertical ones 12 (CR41).
  const bool fits = t.horiz_total <= 0x1ff && t.horiz_display <= 0x1ff && t.horiz_start <= 0x1ff && t.vert_total <= 0xfff &&
                    t.vert_display <= 0xfff && t.vert_start <= 0xfff && t.vert_blank_start <= 0xfff;
  if (!fits) [[unlikely]] return NvEvoStatus::BadArgument;
  out = t;
  return NvEvoStatus::Ok;
}

NvEvoStatus nv_evo_nv04_encode_pitch(uint32_t pitch, NvEvoNv04HeadState& s) {
  if ((pitch & 7u) != 0 || pitch == 0 || pitch / 8u > 0xfffu) [[unlikely]] return NvEvoStatus::BadArgument;
  const uint32_t p = pitch / 8u;
  s.cr[0x13] = byte(p);
  s.cr[nv04::cr::kRepaint0] = static_cast<uint8_t>(((p >> 8) & 7u) << 5);
  s.cr[nv04::cr::k42] = static_cast<uint8_t>((s.cr[nv04::cr::k42] & ~0x40u) | (bit(p, 11) << 6));
  return NvEvoStatus::Ok;
}

NvEvoStatus nv_evo_nv04_encode_timing(const NvEvoNv04Mode& m, const NvEvoNv04Timing& t, uint32_t pitch, NvEvoNv04HeadState& s) {
  if (const NvEvoStatus st = nv_evo_nv04_encode_pitch(pitch, s); st != NvEvoStatus::Ok) [[unlikely]] return st;
  if (m.polarity_given) {
    s.misc = static_cast<uint8_t>(0x23u | (m.hsync_negative ? 0x40u : 0u) | (m.vsync_negative ? 0x80u : 0u));
  } else {
    const uint32_t lines = uint32_t{m.vdisplay} * (m.double_scan ? 2u : 1u);
    s.misc = lines < 400 ? 0xa3 : lines < 480 ? 0x63 : lines < 768 ? 0xe3 : 0x23;
  }
  const uint8_t sr[5] = {0x00, static_cast<uint8_t>(m.half_clock ? 0x29 : 0x21), 0x0f, 0x00, 0x0e};
  for (uint32_t i = 0; i < 5; ++i) s.sr[i] = sr[i];

  const uint32_t ht = t.horiz_total, hd = t.horiz_display, hbs = t.horiz_blank_start, hbe = t.horiz_blank_end, hs = t.horiz_start, he = t.horiz_end;
  const uint32_t vt = t.vert_total, vd = t.vert_display, vs = t.vert_start, ve = t.vert_end, vbs = t.vert_blank_start, vbe = t.vert_blank_end;
  uint8_t* cr = s.cr;
  cr[0x00] = byte(ht);
  cr[0x01] = byte(hd);
  cr[0x02] = byte(hbs);
  cr[0x03] = static_cast<uint8_t>(0x80u | (hbe & 0x1fu));
  cr[0x04] = byte(hs);
  cr[0x05] = static_cast<uint8_t>((bit(hbe, 5) << 7) | (he & 0x1fu));
  cr[0x06] = byte(vt);
  cr[0x07] = static_cast<uint8_t>(bit(vt, 8) | bit(vd, 8) << 1 | bit(vs, 8) << 2 | bit(vbs, 8) << 3 | 1u << 4 | bit(vt, 9) << 5 |
                                  bit(vd, 9) << 6 | bit(vs, 9) << 7);
  cr[0x08] = 0;
  cr[0x09] = static_cast<uint8_t>((m.double_scan ? 0x80u : 0u) | 0x40u | bit(vbs, 9) << 5);
  for (uint32_t i = 0x0a; i <= 0x0f; ++i) cr[i] = 0;
  cr[0x10] = byte(vs);
  cr[0x11] = static_cast<uint8_t>(0x20u | (ve & 0x0fu));
  cr[0x12] = byte(vd);
  cr[0x14] = 0;
  cr[0x15] = byte(vbs);
  cr[0x16] = byte(vbe);
  cr[0x17] = 0x43;   // DPMS on adds bit 7 (12.1.6)
  cr[0x18] = 0xff;
  cr[nv04::cr::kRepaint1] = m.hdisplay < 1280 ? 0x04 : 0x00;
  cr[nv04::cr::kLsr] = static_cast<uint8_t>(bit(hbe, 6) << 4 | bit(vbs, 10) << 3 | bit(vs, 10) << 2 | bit(vd, 10) << 1 | bit(vt, 10));
  const uint32_t ilace = m.interlaced ? (ht / 2u) & ~1u : 0xffu;
  cr[nv04::cr::kHeb] = static_cast<uint8_t>(bit(hs, 8) << 3 | bit(hbs, 8) << 2 | bit(hd, 8) << 1 | bit(ht, 8) | (m.interlaced ? bit(ilace, 8) << 4 : 0u));
  cr[nv04::cr::kInterlace] = byte(ilace);
  cr[nv04::cr::kExtraBits] = static_cast<uint8_t>(bit(vbs, 11) << 6 | bit(vs, 11) << 4 | bit(vd, 11) << 2 | bit(vt, 11));

  const uint8_t gr[9] = {0, 0, 0, 0, 0, 0x40, 0x05, 0x0f, 0xff};
  for (uint32_t i = 0; i < 9; ++i) s.gr[i] = gr[i];
  for (uint32_t i = 0; i < 16; ++i) s.ar[i] = static_cast<uint8_t>(i);
  const uint8_t ar[5] = {0x01, 0x00, 0x0f, 0x00, 0x00};
  for (uint32_t i = 0; i < 5; ++i) s.ar[0x10 + i] = ar[i];
  return NvEvoStatus::Ok;
}

NvEvoStatus nv_evo_nv04_arbitrate(const NvEvoNv04Config& config, const NvEvoNv04ArbInput& in, NvEvoNv04Arb& out) {
  NvEvoNv04Arb a;
  uint32_t reg = 0;
  if (config.nv20()) {
    // Kelvin and later: fixed values (12.1.5). C51 and C512 take burst 128 and watermark 0x480 as the register values.
    if (config.c51_fifo()) {
      a.burst = 128, a.lwm = 0x480;
      a.cr1b = 128;
      reg = 0x480;
    } else {
      a.burst = 512, a.lwm = 2048 - 512;
      a.cr1b = static_cast<uint8_t>(log2_of(512 / 32));
      reg = (2048 - 512) / 8;
    }
  } else {
    const bool bpp_ok = in.bpp == 8 || in.bpp == 16 || in.bpp == 32;
    if (in.pclk_khz == 0 || in.mclk_khz == 0 || in.nvclk_khz == 0 || !bpp_ok) [[unlikely]] return NvEvoStatus::BadArgument;
    const NvEvoStatus s = config.nv10() ? arb_nv10(in, a) : arb_nv04(in, a);
    if (s != NvEvoStatus::Ok) [[unlikely]] return s;
    a.cr1b = static_cast<uint8_t>(log2_of(a.burst / 16));
    reg = a.lwm / 8;
    if (reg > 0xff) [[unlikely]] return NvEvoStatus::BadArgument;   // no CR47 before NV20
  }
  a.cr20 = byte(reg);
  a.cr47 = static_cast<uint8_t>(reg >> 8);
  out = a;
  return NvEvoStatus::Ok;
}

NvEvoStatus nv_evo_nv04_arb_inputs(NvEvoNv04Vga& vga, const Optional<NvEvoNforceMemory>& nforce, NvEvoNv04ArbInput& in) {
  const NvEvoNv04Config& c = vga.config();
  driver::IRegisterSpace& r = vga.bar0();
  const uint32_t crystal = nv_evo_nv04_crystal_khz(r);
  in.nvclk_khz = nv_evo_nv04_pll_khz(nv_evo_nv04_pll_decode(c, NvEvoNv04PllId::Core, nv_evo_nv04_pll_read(r, c, NvEvoNv04PllId::Core)), crystal);
  if (c.nforce() || c.nforce2()) {
    if (!nforce.has_value()) [[unlikely]] return NvEvoStatus::BadArgument;
    const NvEvoNforceMemory& pci = nforce.value();
    if (c.nforce()) {
      uint32_t p = (pci.pci_0_3_6c >> 8) & 0xfu;
      p = p == 0 ? 4u : p;
      in.mclk_khz = 400000u / p;
    } else {
      in.mclk_khz = pci.pci_0_5_4c / 1000u;
    }
    in.mem_type = (pci.pci_0_1_7c >> 12) & 1u;
    in.mem_width = 64;
    in.cas = 3;
    in.page_miss = 10;
    return NvEvoStatus::Ok;
  }
  in.mclk_khz = nv_evo_nv04_pll_khz(nv_evo_nv04_pll_decode(c, NvEvoNv04PllId::Memory, nv_evo_nv04_pll_read(r, c, NvEvoNv04PllId::Memory)), crystal);
  const uint32_t cfg0 = r.read32(nv04::kPfbCfg0), cfg1 = r.read32(nv04::kPfbCfg1), boot0 = r.read32(nv04::kPextdevBoot0);
  if (cfg0 == 0xffffffffu && cfg1 == 0xffffffffu) [[unlikely]] return NvEvoStatus::DeviceLost;
  in.mem_type = cfg0 & 1u;
  in.mem_width = (boot0 & 0x10u) != 0 ? 128u : 64u;
  in.cas = cfg1 & 0xfu;
  in.page_miss = ((cfg1 >> 4) & 0xfu) + (cfg1 >> 31);
  return NvEvoStatus::Ok;
}

NvEvoStatus nv_evo_nv04_start_address(uint32_t offset, uint32_t pitch, uint32_t x, uint32_t y, uint32_t depth, uint32_t& out) {
  const uint64_t start = uint64_t{offset & ~3u} + uint64_t{y} * pitch + uint64_t{x} * nv_evo_nv04_bytes_per_pixel(depth);
  if (start > 0xffffffffu) [[unlikely]] return NvEvoStatus::BadArgument;
  out = static_cast<uint32_t>(start);
  return NvEvoStatus::Ok;
}

NvEvoStatus nv_evo_nv04_compute(const NvEvoNv04Config& config, const NvEvoNv04ModeRequest& q, const NvEvoNv04HeadState& base,
                                const NvEvoNv04HeadState& head0_saved, uint32_t pll_select_now, NvEvoNv04HeadState& out) {
  const bool depth_ok = q.depth == 8 || q.depth == 15 || q.depth == 16 || q.depth == 24;
  if (q.head >= config.heads || !depth_ok) [[unlikely]] return NvEvoStatus::BadArgument;
  const bool digital = q.output != NvEvoNv04Output::Analog;
  const bool flat_panel = q.output == NvEvoNv04Output::Tmds || q.output == NvEvoNv04Output::Lvds;
  NvEvoNv04Timing t;
  if (const NvEvoStatus s = nv_evo_nv04_timing(q.mode, flat_panel, t); s != NvEvoStatus::Ok) [[unlikely]] return s;
  uint32_t start = 0;
  if (const NvEvoStatus s = nv_evo_nv04_start_address(q.fb_offset, q.pitch, q.x, q.y, q.depth, start); s != NvEvoStatus::Ok) [[unlikely]] return s;
  NvEvoNv04HeadState s = base;
  if (const NvEvoStatus st = nv_evo_nv04_encode_timing(q.mode, t, q.pitch, s); st != NvEvoStatus::Ok) [[unlikely]] return st;
  // Extended state (12.1.3).
  s.cr[nv04::cr::kPixel] = static_cast<uint8_t>((q.depth + 1) / 8 | (digital ? 0x80u : 0u));
  s.general_control = nv04::general_control::kPalette8 | nv04::general_control::kVgaState | nv04::general_control::kPixelMix |
                      (q.depth == 16 ? nv04::general_control::kAlternate : 0u) | (config.nv11_plus() ? nv04::general_control::kLongPipe : 0u);
  if (config.nv10()) s.cursync = 0x02000000;
  s.cursor_config = nv04::cursor_config::kLines64 | nv04::cursor_config::kWidth64 | nv04::cursor_config::kVram |
                    (config.nv11_plus() ? nv04::cursor_config::kArgb : 0u) | (q.mode.double_scan ? nv04::cursor_config::kDoubleScan : 0u);
  if (config.two_heads()) s.engine_ctrl = q.head == 0 ? nv04::engine_ctrl::kI2c : 0u;
  s.cr[nv04::cr::kScratch3] = q.output == NvEvoNv04Output::Lvds ? 0x11 : q.output == NvEvoNv04Output::Tmds ? 0x88 : 0x22;
  if (q.head == 0) s.cr[nv04::cr::k4b] = static_cast<uint8_t>(head0_saved.cr[nv04::cr::k4b] | 0x80u);
  s.cr[nv04::cr::kTvOutLatency] = static_cast<uint8_t>(head0_saved.cr[nv04::cr::kTvOutLatency] + (q.head == 0 ? 4u : 0u));
  if (config.gf4) {
    s.cr[nv04::cr::k59] = digital && q.off_chip ? 1 : 0;
    s.cr[nv04::cr::kFpHTiming] = 0;
    s.cr[nv04::cr::kFpVTiming] = 0;
  }
  if (config.nv30()) s.cr[nv04::cr::k9f] = q.off_chip ? 0x11 : 0x01;
  if (config.nv40()) {
    s.cr[nv04::cr::k85] = 0xff;
    s.cr[nv04::cr::k86] = 0x01;
    s.r900 |= 1u << 16;   // CONFIG latches the start address at hsync
  }
  s.cr[nv04::cr::kEnhancement] = static_cast<uint8_t>(s.cr[nv04::cr::kEnhancement] & ~0x20u);
  if (config.nv10()) {
    s.r830 = q.mode.vdisplay - 3u;
    s.r834 = q.mode.vdisplay - 1u;
  }
  s.config = config.nv10() ? nv04::config::kNv10HsyncLatch : nv04::config::kNv04HsyncLatch;
  s.r630 = 0;
  s.tv_setup = 0;
  s.r8c0 = 0x100;
  s.a20 = 0;
  s.a24 = 0xfffff;
  s.a34 = 1;
  s.start = start;
  encode_fifo(config, q.arb, s);
  s.pll_select = nv_evo_nv04_pll_select(config, pll_select_now, q.head);
  s.vpll_khz = q.mode.clock_khz;
  out = s;
  return NvEvoStatus::Ok;
}

NvEvoNv04Display::NvEvoNv04Display(NvEvoNv04Vga& vga, INvEvoBios& bios, uint64_t vram_bytes) : vga_(vga), bios_(bios), io_(vga, vram_bytes) {}

void NvEvoNv04Display::relock() {
  for (uint32_t h = 0; h < vga_.config().heads; ++h) {
    vga_.set_crtc(h, nv04::cr::k21, saved_cr21_[h]);
    vga_.set_crtc(h, nv04::cr::kLock, saved_lock_[h]);
  }
}

NvEvoStatus NvEvoNv04Display::init() {
  if (initialized_) return NvEvoStatus::Ok;
  const uint32_t heads = vga_.config().heads;
  for (uint32_t h = 0; h < heads; ++h) {
    saved_lock_[h] = vga_.lock_state(h);
    vga_.set_locked(h, false);
    saved_cr21_[h] = vga_.crtc(h, nv04::cr::k21);
  }
  saved_owner_ = vga_.config().two_heads() ? vga_.crtc(0, nv04::cr::kOwner) : 0;
  // NV11: an unused head's VPLL far outside its limits hangs the chip when the palette is read, so this comes before the save.
  if (const NvEvoStatus s = nv_evo_nv11_vpll_check(vga_, bios_); s != NvEvoStatus::Ok) [[unlikely]] {
    relock();
    return s;
  }
  for (uint32_t h = 0; h < heads; ++h) {
    if (const NvEvoStatus s = io_.save(h, saved_[h]); s != NvEvoStatus::Ok) [[unlikely]] {
      relock();
      return s;
    }
  }
  if (vga_.config().two_heads()) vga_.set_crtc(0, nv04::cr::kOwner, saved_owner_);
  initialized_ = true;
  return NvEvoStatus::Ok;
}

NvEvoStatus NvEvoNv04Display::fini() {
  if (!initialized_) [[unlikely]] return NvEvoStatus::BadArgument;
  NvEvoStatus status = NvEvoStatus::Ok;
  for (uint32_t h = 0; h < vga_.config().heads; ++h) {
    const NvEvoStatus s = io_.load(h, saved_[h], bios_);
    if (status == NvEvoStatus::Ok) status = s;
  }
  if (vga_.config().two_heads()) vga_.set_crtc(0, nv04::cr::kOwner, saved_owner_);
  relock();
  initialized_ = false;
  return status;
}

NvEvoStatus NvEvoNv04Display::prepare(uint32_t head) {
  if (vga_.check_head(head) != NvEvoStatus::Ok) [[unlikely]] return NvEvoStatus::BadArgument;
  if (const NvEvoStatus s = vga_.select_head(head); s != NvEvoStatus::Ok) [[unlikely]] return s;
  driver::IRegisterSpace& r = vga_.bar0();
  r.write32(nv04::intr_en(head), 0);
  if (const NvEvoStatus s = set_dpms(head, NvEvoDpms::Off); s != NvEvoStatus::Ok) [[unlikely]] return s;
  r.write32(nv04::kConfig + head * nv04::kHeadStride, nv04::config::kStartFromRegister);
  if (vga_.config().nv40()) r.update32(nv04::k900 + head * nv04::kHeadStride, 1u << 16, 0);
  return NvEvoStatus::Ok;
}

NvEvoStatus NvEvoNv04Display::commit(uint32_t head, const NvEvoNv04HeadState& state) {
  if (vga_.check_head(head) != NvEvoStatus::Ok) [[unlikely]] return NvEvoStatus::BadArgument;
  if (const NvEvoStatus s = io_.load(head, state, bios_); s != NvEvoStatus::Ok) [[unlikely]] return s;
  if (host_big_endian()) vga_.update_crtc(head, nv04::cr::kRcr, 0x80, 0x80);
  if (const NvEvoStatus s = set_dpms(head, NvEvoDpms::On); s != NvEvoStatus::Ok) [[unlikely]] return s;
  driver::IRegisterSpace& r = vga_.bar0();
  r.write32(nv04::intr(head), 1);   // a stale vblank would fire at once
  r.write32(nv04::intr_en(head), 1);
  return NvEvoStatus::Ok;
}

NvEvoStatus NvEvoNv04Display::set_mode(const NvEvoNv04ModeRequest& request, NvEvoNv04HeadState& current) {
  if (!initialized_ || vga_.check_head(request.head) != NvEvoStatus::Ok) [[unlikely]] return NvEvoStatus::BadArgument;
  NvEvoNv04HeadState next;
  const uint32_t select = vga_.bar0().read32(nv04::kPllCoeffSelect);
  if (const NvEvoStatus s = nv_evo_nv04_compute(vga_.config(), request, saved_[request.head], saved_[0], select, next); s != NvEvoStatus::Ok)
      [[unlikely]]
    return s;
  if (const NvEvoStatus s = prepare(request.head); s != NvEvoStatus::Ok) [[unlikely]] return s;
  if (const NvEvoStatus s = commit(request.head, next); s != NvEvoStatus::Ok) [[unlikely]] return s;
  current = next;
  return NvEvoStatus::Ok;
}

NvEvoStatus NvEvoNv04Display::set_scanout(uint32_t head, uint32_t offset, uint32_t pitch, uint32_t depth, uint32_t x, uint32_t y, const NvEvoNv04Arb& arb) {
  if (vga_.check_head(head) != NvEvoStatus::Ok) [[unlikely]] return NvEvoStatus::BadArgument;
  uint32_t start = 0;
  if (const NvEvoStatus s = nv_evo_nv04_start_address(offset, pitch, x, y, depth, start); s != NvEvoStatus::Ok) [[unlikely]] return s;
  NvEvoNv04HeadState pitch_regs;
  pitch_regs.cr[nv04::cr::k42] = vga_.config().gf4 ? vga_.crtc(head, nv04::cr::k42) : 0;
  if (const NvEvoStatus s = nv_evo_nv04_encode_pitch(pitch, pitch_regs); s != NvEvoStatus::Ok) [[unlikely]] return s;
  vga_.set_crtc(head, 0x13, pitch_regs.cr[0x13]);
  vga_.update_crtc(head, nv04::cr::kRepaint0, 0xe0, pitch_regs.cr[nv04::cr::kRepaint0]);
  if (vga_.config().gf4) vga_.set_crtc(head, nv04::cr::k42, pitch_regs.cr[nv04::cr::k42]);
  vga_.set_crtc(head, nv04::cr::kFifoBurst, arb.cr1b);
  vga_.set_crtc(head, nv04::cr::kFifoLowWatermark, arb.cr20);
  if (vga_.config().nv20()) vga_.set_crtc(head, nv04::cr::kFifoWatermarkHigh, arb.cr47);
  vga_.bar0().write32(nv04::kStart + head * nv04::kHeadStride, start);
  return NvEvoStatus::Ok;
}

NvEvoStatus NvEvoNv04Display::set_dpms(uint32_t head, NvEvoDpms state) {
  if (vga_.check_head(head) != NvEvoStatus::Ok) [[unlikely]] return NvEvoStatus::BadArgument;
  if (const NvEvoStatus s = vga_.select_head(head); s != NvEvoStatus::Ok) [[unlikely]] return s;
  constexpr uint8_t kCr1a[4] = {0x00, 0x80, 0x40, 0xc0};   // On, Standby (hsync off), Suspend (vsync off), Off
  const uint32_t index = static_cast<uint32_t>(state) & 3u;
  const uint8_t cr1a = static_cast<uint8_t>((vga_.crtc(head, nv04::cr::kRepaint1) & 0x3fu) | kCr1a[index]);
  const uint8_t sr01 = vga_.seq(head, 0x01);
  const uint8_t cr17 = vga_.crtc(head, nv04::cr::kModeControl);
  const bool screen_off = state != NvEvoDpms::On;
  const bool sync_on = state != NvEvoDpms::Off;
  vga_.sequencer_reset(head, true);
  vga_.set_seq(head, 0x01, static_cast<uint8_t>(screen_off ? sr01 | 0x20u : sr01 & ~0x20u));
  vga_.time().delay_us(kDpmsSettleUs);
  vga_.set_crtc(head, nv04::cr::kModeControl, static_cast<uint8_t>(sync_on ? cr17 | 0x80u : cr17 & ~0x80u));
  vga_.sequencer_reset(head, false);
  vga_.set_crtc(head, nv04::cr::kRepaint1, cr1a);
  return NvEvoStatus::Ok;
}

void NvEvoNv04Display::cursor_fixup(uint32_t head) {
  if (!vga_.config().nv40()) return;
  const uint32_t reg = nv04::kCursorPosition + head * nv04::kHeadStride;
  vga_.bar0().write32(reg, vga_.bar0().read32(reg));
}

NvEvoStatus NvEvoNv04Display::set_cursor(uint32_t head, uint32_t offset, bool visible, bool double_scan) {
  if (vga_.check_head(head) != NvEvoStatus::Ok || (offset & 0x7ffu) != 0) [[unlikely]] return NvEvoStatus::BadArgument;
  vga_.set_crtc(head, nv04::cr::kCursorAddr0, static_cast<uint8_t>(0x80u | ((offset >> 17) & 0x7fu)));
  vga_.set_crtc(head, nv04::cr::kCursorAddr1, static_cast<uint8_t>(((offset >> 11) & 0x3fu) << 2 | (double_scan ? 2u : 0u) | (visible ? 1u : 0u)));
  vga_.set_crtc(head, nv04::cr::kCursorAddr2, static_cast<uint8_t>(offset >> 24));
  cursor_fixup(head);
  return NvEvoStatus::Ok;
}

NvEvoStatus NvEvoNv04Display::show_cursor(uint32_t head, bool visible) {
  if (vga_.check_head(head) != NvEvoStatus::Ok) [[unlikely]] return NvEvoStatus::BadArgument;
  vga_.update_crtc(head, nv04::cr::kCursorAddr1, 0x01, visible ? 0x01 : 0x00);
  cursor_fixup(head);
  return NvEvoStatus::Ok;
}

NvEvoStatus NvEvoNv04Display::move_cursor(uint32_t head, int32_t x, int32_t y) {
  if (vga_.check_head(head) != NvEvoStatus::Ok) [[unlikely]] return NvEvoStatus::BadArgument;
  const bool fits = x >= -32768 && x <= 32767 && y >= -32768 && y <= 32767;
  if (!fits) [[unlikely]] return NvEvoStatus::BadArgument;
  const uint32_t value = (static_cast<uint32_t>(y) & 0xffffu) << 16 | (static_cast<uint32_t>(x) & 0xffffu);
  vga_.bar0().write32(nv04::kCursorPosition + head * nv04::kHeadStride, value);
  return NvEvoStatus::Ok;
}

}  // namespace hardware::nv_evo
