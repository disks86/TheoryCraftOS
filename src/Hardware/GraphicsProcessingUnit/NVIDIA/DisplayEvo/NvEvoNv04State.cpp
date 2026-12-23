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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoNv04State.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoRegisters.hpp"

namespace hardware::nv_evo {

namespace {

// Which chips have an extended CRTC register (6.2 step 2).
enum class Has : uint8_t { All, Nv10, Nv20, Nv30, Nv40, Gf4 };

struct ExtendedCr {
  uint8_t index;
  Has has;
};

// The extended CRTC registers in load order (6.2 step 2), up to CR3C; the NV10+ and GeForce4-class tails follow in load_extended().
constexpr ExtendedCr kExtendedHead[] = {
    {0x19, Has::All}, {0x1a, Has::All}, {0x25, Has::All}, {0x28, Has::All}, {0x33, Has::All},  {0x2d, Has::All},
    {0x1c, Has::All}, {0x1b, Has::All}, {0x20, Has::All}, {0x47, Has::Nv20}, {0x9f, Has::Nv30}, {0x49, Has::All},
    {0x30, Has::All}, {0x31, Has::All}, {0x2f, Has::All}, {0x39, Has::All}, {0x3b, Has::All},  {0x3c, Has::All},
};
constexpr uint8_t kExtendedNv10[] = {0x41, 0x45, 0x4b, 0x52};
// GeForce4-class: CR42, CR53, CR54 and the CR58 file need the retrace wait; CR59, CR5B (and CR85, CR86 on NV40) follow.
constexpr uint8_t kRetraceCrs[] = {0x42, 0x53, 0x54};
constexpr uint8_t kGf4Tail[] = {0x59, 0x5b};
constexpr uint8_t kNv40Tail[] = {0x85, 0x86};

bool has(const NvEvoNv04Config& c, Has h) {
  switch (h) {
    case Has::All: return true;
    case Has::Nv10: return c.nv10();
    case Has::Nv20: return c.nv20();
    case Has::Nv30: return c.nv30();
    case Has::Nv40: return c.nv40();
    case Has::Gf4: return c.gf4;
  }
  return false;
}

constexpr uint32_t ramdac(uint32_t reg, uint32_t head) { return reg + (head & 1u) * nv04::kHeadStride; }
constexpr NvEvoNv04PllId vpll_of(uint32_t head) { return head == 0 ? NvEvoNv04PllId::Vpll1 : NvEvoNv04PllId::Vpll2; }

}  // namespace

void NvEvoNv04StateIo::save_ramdac(uint32_t head, NvEvoNv04HeadState& s) {
  const NvEvoNv04Config& c = vga_.config();
  driver::IRegisterSpace& r = vga_.bar0();
  if (c.nv10()) s.cursync = r.read32(ramdac(nv04::kCurSync, head));
  s.pll_select = r.read32(nv04::kPllCoeffSelect);
  if (c.pll == NvEvoNv04PllForm::TwoRegister) s.sel_clk = r.read32(nv04::kSelClk);
  if (c.dither_nv11()) s.dither_nv11 = r.read32(ramdac(nv04::kDitherNv11, head));
  s.general_control = r.read32(ramdac(nv04::kGeneralControl, head));
  if (c.gf4) {
    s.r630 = r.read32(ramdac(nv04::k630, head));
    s.r634 = r.read32(ramdac(nv04::k634, head));
  }
  if (c.nv10()) {
    s.tv_setup = r.read32(ramdac(nv04::kTvSetup, head));
    for (uint32_t i = 0; i < NvEvoNv04HeadState::kTvRegs; ++i) s.tv[i] = r.read32(ramdac(nv04::kTvFirst + i * 4, head));
    for (uint32_t i = 0; i < NvEvoNv04HeadState::kFpRegs; ++i) {
      s.fp_vert[i] = r.read32(ramdac(nv04::kFpVertFirst + i * 4, head));
      s.fp_horiz[i] = r.read32(ramdac(nv04::kFpHorizFirst + i * 4, head));
    }
    s.fp_dither = r.read32(ramdac(nv04::kFpDither, head));
    if (c.nv30())
      for (uint32_t i = 0; i < NvEvoNv04HeadState::kDitherTables; ++i) s.fp_dither_tables[i] = r.read32(ramdac(nv04::kFpDitherTables + i * 4, head));
    s.fp_tg_control = r.read32(ramdac(nv04::kFpTgControl, head));
    for (uint32_t i = 0; i < NvEvoNv04HeadState::kFpDebug; ++i) s.fp_debug[i] = r.read32(ramdac(nv04::kFpDebug0 + i * 4, head));
    s.fp_margin_color = r.read32(ramdac(nv04::kFpMarginColor, head));
  }
  if (c.gf4) s.r8c0 = r.read32(ramdac(nv04::k8c0, head));
  if (c.nv40()) {
    s.a20 = r.read32(ramdac(nv04::kA20, head));
    s.a24 = r.read32(ramdac(nv04::kA24, head));
    s.a34 = r.read32(ramdac(nv04::kA34, head));
    s.r900 = r.read32(ramdac(nv04::k900, head));
  }
  s.vpll = nv_evo_nv04_pll_read(r, c, vpll_of(head));
  s.vpll_khz = 0;
}

NvEvoStatus NvEvoNv04StateIo::save(uint32_t head, NvEvoNv04HeadState& out) {
  if (vga_.check_head(head) != NvEvoStatus::Ok) [[unlikely]] return NvEvoStatus::BadArgument;
  const NvEvoNv04Config& c = vga_.config();
  driver::IRegisterSpace& r = vga_.bar0();
  const uint32_t pcrtc = head * nv04::kHeadStride;
  if (r.read32(nv04::kConfig + pcrtc) == 0xffffffffu) [[unlikely]] return NvEvoStatus::DeviceLost;
  if (const NvEvoStatus s = vga_.select_head(head); s != NvEvoStatus::Ok) [[unlikely]] return s;
  NvEvoNv04HeadState& s = out;
  save_ramdac(head, s);
  // VGA.
  s.misc = vga_.misc(head);
  for (uint8_t i = 0; i < 5; ++i) s.sr[i] = vga_.seq(head, i);
  for (uint8_t i = 0; i <= 0x18; ++i) s.cr[i] = vga_.crtc(head, i);
  for (uint8_t i = 0; i < 9; ++i) s.gr[i] = vga_.gr(head, i);
  for (uint8_t i = 0; i < 0x15; ++i) s.ar[i] = vga_.attr(head, i, false);
  vga_.attr_display_on(head);
  // Palette.
  if (const NvEvoStatus st = vga_.read_palette(head, ArrayView<uint8_t>(s.palette)); st != NvEvoStatus::Ok) [[unlikely]] return st;
  // Extended.
  for (const ExtendedCr& e : kExtendedHead)
    if (has(c, e.has)) s.cr[e.index] = vga_.crtc(head, e.index);
  if (c.nv10())
    for (const uint8_t i : kExtendedNv10) s.cr[i] = vga_.crtc(head, i);
  if (c.gf4) {
    for (const uint8_t i : kRetraceCrs) s.cr[i] = vga_.crtc(head, i);
    for (uint8_t i = 0; i < 16; ++i) s.cr58[i] = vga_.cr58(head, i);
    for (const uint8_t i : kGf4Tail) s.cr[i] = vga_.crtc(head, i);
    if (c.nv40())
      for (const uint8_t i : kNv40Tail) s.cr[i] = vga_.crtc(head, i);
  }
  s.cr[nv04::cr::k21] = vga_.crtc(head, nv04::cr::k21);
  if (c.two_heads()) s.engine_ctrl = r.read32(nv04::kEngineCtrl + pcrtc);
  s.cursor_config = r.read32(nv04::kCursorConfig + pcrtc);
  if (c.nv10()) {
    s.r830 = r.read32(nv04::k830 + pcrtc);
    s.r834 = r.read32(nv04::k834 + pcrtc);
  }
  if (c.nv30()) s.gpio_ext = r.read32(nv04::kGpioExt + pcrtc);
  if (c.nv40()) s.r850 = r.read32(nv04::k850 + pcrtc);
  s.config = r.read32(nv04::kConfig + pcrtc);
  s.start = r.read32(nv04::kStart + pcrtc);
  return NvEvoStatus::Ok;
}

NvEvoStatus NvEvoNv04StateIo::load_ramdac(uint32_t head, const NvEvoNv04HeadState& s, INvEvoBios& bios) {
  const NvEvoNv04Config& c = vga_.config();
  driver::IRegisterSpace& r = vga_.bar0();
  if (c.nv10()) r.write32(ramdac(nv04::kCurSync, head), s.cursync);
  r.write32(nv04::kPllCoeffSelect, s.pll_select);
  if (c.pll == NvEvoNv04PllForm::TwoRegister) r.write32(nv04::kSelClk, s.sel_clk);
  if (c.dither_nv11()) r.write32(ramdac(nv04::kDitherNv11, head), s.dither_nv11);
  r.write32(ramdac(nv04::kGeneralControl, head), s.general_control);
  if (c.gf4) {
    r.write32(ramdac(nv04::k630, head), s.r630);
    r.write32(ramdac(nv04::k634, head), s.r634);
  }
  if (c.nv10()) {
    r.write32(ramdac(nv04::kTvSetup, head), s.tv_setup);
    for (uint32_t i = 0; i < NvEvoNv04HeadState::kTvRegs; ++i) r.write32(ramdac(nv04::kTvFirst + i * 4, head), s.tv[i]);
    for (uint32_t i = 0; i < NvEvoNv04HeadState::kFpRegs; ++i) r.write32(ramdac(nv04::kFpVertFirst + i * 4, head), s.fp_vert[i]);
    for (uint32_t i = 0; i < NvEvoNv04HeadState::kFpRegs; ++i) r.write32(ramdac(nv04::kFpHorizFirst + i * 4, head), s.fp_horiz[i]);
    r.write32(ramdac(nv04::kFpDither, head), s.fp_dither);
    if (c.nv30())
      for (uint32_t i = 0; i < NvEvoNv04HeadState::kDitherTables; ++i) r.write32(ramdac(nv04::kFpDitherTables + i * 4, head), s.fp_dither_tables[i]);
    r.write32(ramdac(nv04::kFpTgControl, head), s.fp_tg_control);
    for (uint32_t i = 0; i < NvEvoNv04HeadState::kFpDebug; ++i) r.write32(ramdac(nv04::kFpDebug0 + i * 4, head), s.fp_debug[i]);
    r.write32(ramdac(nv04::kFpMarginColor, head), s.fp_margin_color);
  }
  if (c.gf4) r.write32(ramdac(nv04::k8c0, head), s.r8c0);
  if (c.nv40()) {
    r.write32(ramdac(nv04::kA20, head), s.a20);
    r.write32(ramdac(nv04::kA24, head), s.a24);
    r.write32(ramdac(nv04::kA34, head), s.a34);
  }
  if (s.vpll_khz != 0) return bios.set_vpll(head, s.vpll_khz);
  nv_evo_nv04_pll_write(r, c, vpll_of(head), s.vpll);
  return NvEvoStatus::Ok;
}

void NvEvoNv04StateIo::stop_overlay() {
  driver::IRegisterSpace& r = vga_.bar0();
  const uint32_t limit = vram_bytes_ == 0 ? 0u : static_cast<uint32_t>(vram_bytes_ - 1);
  r.write32(nv04::pvideo::kStop, 1);
  r.write32(nv04::pvideo::kIntrEn, 0);
  for (uint32_t b = 0; b < 2; ++b) {
    r.write32(nv04::pvideo::kOffset + b * 4, 0);
    r.write32(nv04::pvideo::kUvOffset + b * 4, 0);
    r.write32(nv04::pvideo::kLimit + b * 4, limit);
    r.write32(nv04::pvideo::kUvLimit + b * 4, limit);
  }
}

NvEvoStatus NvEvoNv04StateIo::load_extended(uint32_t head, const NvEvoNv04HeadState& s) {
  const NvEvoNv04Config& c = vga_.config();
  driver::IRegisterSpace& r = vga_.bar0();
  const uint32_t pcrtc = head * nv04::kHeadStride;
  // ENGINE_CTRL before CR33: writing CR33 sets its bits 17:16 (6.1).
  if (c.two_heads()) r.write32(nv04::kEngineCtrl + pcrtc, s.engine_ctrl);
  if (c.nv10()) {
    stop_overlay();
    r.write32(nv04::kPowerCtrl2, 0);
  }
  r.write32(nv04::kCursorConfig + pcrtc, s.cursor_config);
  if (c.nv10()) {
    r.write32(nv04::k830 + pcrtc, s.r830);
    r.write32(nv04::k834 + pcrtc, s.r834);
  }
  if (c.nv30()) r.write32(nv04::kGpioExt + pcrtc, s.gpio_ext);
  if (c.nv40()) {
    r.write32(nv04::k850 + pcrtc, s.r850);
    r.update32(ramdac(nv04::k900, head), 1u << 16, s.r900);
  }
  r.write32(nv04::kConfig + pcrtc, s.config);
  for (const ExtendedCr& e : kExtendedHead) {
    if (!has(c, e.has)) continue;
    vga_.set_crtc(head, e.index, s.cr[e.index]);
    // NV40 family: a cursor address or enable change takes effect only when CU_START_POS is written (12.1.7).
    if (e.index == nv04::cr::kCursorAddr2 && c.nv40()) {
      const uint32_t position = r.read32(ramdac(nv04::kCursorPosition, head));
      r.write32(ramdac(nv04::kCursorPosition, head), position);
    }
  }
  if (c.nv10())
    for (const uint8_t i : kExtendedNv10) vga_.set_crtc(head, i, s.cr[i]);
  NvEvoStatus status = NvEvoStatus::Ok;
  if (c.gf4) {
    if (c.retrace_wait()) status = vga_.wait_vertical_retrace(head);
    if (status == NvEvoStatus::Ok) {
      for (const uint8_t i : kRetraceCrs) vga_.set_crtc(head, i, s.cr[i]);
      for (uint8_t i = 0; i < 16; ++i) vga_.set_cr58(head, i, s.cr58[i]);
    }
    for (const uint8_t i : kGf4Tail) vga_.set_crtc(head, i, s.cr[i]);
    if (c.nv40())
      for (const uint8_t i : kNv40Tail) vga_.set_crtc(head, i, s.cr[i]);
  }
  r.write32(nv04::kStart + pcrtc, s.start);
  return status;
}

void NvEvoNv04StateIo::load_vga(uint32_t head, const NvEvoNv04HeadState& s) {
  vga_.set_misc(head, s.misc);
  // SR00 stays with protect() (the reset is held); SR01 keeps the screen off until the protect ends.
  vga_.set_seq(head, 0x01, static_cast<uint8_t>(s.sr[1] | 0x20u));
  for (uint8_t i = 2; i < 5; ++i) vga_.set_seq(head, i, s.sr[i]);
  // CR11 bit 7 protects CR00 to CR07: clear it first, write the registers, then CR11 itself.
  vga_.set_crtc(head, nv04::cr::kVSyncEnd, static_cast<uint8_t>(s.cr[nv04::cr::kVSyncEnd] & 0x7fu));
  for (uint8_t i = 0; i <= 0x18; ++i)
    if (i != nv04::cr::kVSyncEnd) vga_.set_crtc(head, i, s.cr[i]);
  vga_.set_crtc(head, nv04::cr::kVSyncEnd, s.cr[nv04::cr::kVSyncEnd]);
  for (uint8_t i = 0; i < 9; ++i) vga_.set_gr(head, i, s.gr[i]);
  for (uint8_t i = 0; i < 0x15; ++i) vga_.set_attr(head, i, s.ar[i], false);
  vga_.attr_display_on(head);
}

NvEvoStatus NvEvoNv04StateIo::load(uint32_t head, const NvEvoNv04HeadState& state, INvEvoBios& bios) {
  if (vga_.check_head(head) != NvEvoStatus::Ok) [[unlikely]] return NvEvoStatus::BadArgument;
  if (const NvEvoStatus s = vga_.select_head(head); s != NvEvoStatus::Ok) [[unlikely]] return s;
  vga_.protect(head, true);
  NvEvoStatus status = load_ramdac(head, state, bios);
  const NvEvoStatus extended = load_extended(head, state);
  if (status == NvEvoStatus::Ok) status = extended;
  vga_.set_pixel_mask(head, 0xff);
  const NvEvoStatus palette = vga_.write_palette(head, ArrayView<const uint8_t>(state.palette));
  if (status == NvEvoStatus::Ok) status = palette;
  load_vga(head, state);
  vga_.protect(head, false, (state.sr[1] & 0x20u) == 0);
  return status;
}

}  // namespace hardware::nv_evo
