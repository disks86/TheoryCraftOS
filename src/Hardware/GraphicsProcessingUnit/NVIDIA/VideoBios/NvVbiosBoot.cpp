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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosBoot.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosChip.hpp"

namespace hardware {
namespace nv_vbios {

// --- Engine fuses ------------------------------------------------------------------------------------------------------------------------

namespace {

enum class FuseForm : uint8_t { None, Nv50, G84, G98, Gt215, Mcp89, Gf100, Gm107, Ga100 };

FuseForm fuse_form(uint16_t chipset) {
  if (chipset == 0x50) return FuseForm::Nv50;
  if (chipset == 0x98 || chipset == 0xaa || chipset == 0xac) return FuseForm::G98;     // G98, MCP77/MCP79
  if (chipset == 0xa3 || chipset == 0xa5 || chipset == 0xa8) return FuseForm::Gt215;   // GT215, GT216, GT218
  if (chipset == 0xaf) return FuseForm::Mcp89;
  if (chipset >= 0x84 && chipset <= 0xa0) return FuseForm::G84;                        // G84 - G96 and GT200 (see the status file)
  if (chip_is_fermi_kepler(chipset)) return FuseForm::Gf100;
  if (chip_is_maxwell_to_turing(chipset)) return FuseForm::Gm107;
  if (chip_is_ampere_or_later(chipset)) return FuseForm::Ga100;
  return FuseForm::None;
}

// A set-means-present bit: the engine is absent when the bit is clear.
uint32_t absent_if_clear(uint32_t value, uint32_t bit, uint32_t engines) { return (value & bit) == 0 ? engines : 0; }
uint32_t absent_if_set(uint32_t value, uint32_t bit, uint32_t engines) { return (value & bit) != 0 ? engines : 0; }

}  // namespace

NvVbiosEngineFuses read_engine_fuses(driver::IRegisterSpace& bar0, uint16_t chipset, bool gsp_owned) {
  NvVbiosEngineFuses fuses;
  const FuseForm form = fuse_form(chipset);
  switch (form) {
    case FuseForm::None: break;
    case FuseForm::Nv50: {
      const uint32_t engines = bar0.read32(kFuseNv50Engines);
      fuses.described = kEngineMpeg;
      fuses.absent = absent_if_clear(engines, 1u << 30, kEngineMpeg);
      break;
    }
    case FuseForm::G84:
    case FuseForm::G98:
    case FuseForm::Gt215:
    case FuseForm::Mcp89: {
      const uint32_t engines = bar0.read32(kFuseNv50Engines), present = bar0.read32(kFuseG84Present);
      fuses.absent = absent_if_clear(present, 1u << 2, kEngineDisplay);
      if (form == FuseForm::G84) {
        fuses.described = kEngineDisplay | kEngineMpeg | kEngineVp | kEngineBsp | kEngineCipher;
        fuses.absent |= absent_if_clear(engines, 1u << 30, kEngineMpeg | kEngineVp | kEngineBsp | kEngineCipher) |
                        absent_if_clear(present, 1u << 5, kEngineBsp) | absent_if_clear(present, 1u << 6, kEngineCipher);
      } else if (form == FuseForm::G98) {
        fuses.described = kEngineDisplay | kEngineMspdec | kEngineMsvld | kEngineMsppp | kEngineSec;
        fuses.absent |= absent_if_clear(engines, 1u << 30, kEngineMspdec | kEngineMsvld | kEngineMsppp) |
                        absent_if_clear(present, 1u << 5, kEngineMsvld) | absent_if_clear(present, 1u << 6, kEngineSec);
      } else {
        fuses.described = kEngineDisplay | kEngineMspdec | kEngineMsppp | kEngineMsvld | kEngineCopy0;
        fuses.absent |= absent_if_clear(engines, 1u << 30, kEngineMspdec | kEngineMsppp) |
                        absent_if_clear(present, 1u << 5, kEngineMsvld) | absent_if_clear(present, 1u << 9, kEngineCopy0);
        if (form == FuseForm::Mcp89) {
          fuses.described |= kEngineVic;
          fuses.absent |= absent_if_clear(present, 1u << 6, kEngineVic);
        }
      }
      break;
    }
    case FuseForm::Gf100: {
      const uint32_t disable = bar0.read32(kFuseGf100Disable);
      fuses.described = kEngineDisplay | kEngineMspdec | kEngineMsppp | kEngineMsvld | kEngineMsenc | kEngineCopy0 | kEngineCopy1;
      fuses.absent = absent_if_set(disable, 1u << 0, kEngineDisplay) | absent_if_set(disable, 1u << 1, kEngineMspdec | kEngineMsppp) |
                     absent_if_set(disable, 1u << 2, kEngineMsvld) | absent_if_set(disable, 1u << 3, kEngineMsenc) |
                     absent_if_set(disable, 1u << 8, kEngineCopy0) | absent_if_set(disable, 1u << 9, kEngineCopy1);
      break;
    }
    case FuseForm::Gm107: {
      const uint32_t copy = bar0.read32(kFuseGm107Disable0), display = bar0.read32(kFuseGm107Disable1);
      fuses.described = kEngineDisplay | kEngineCopy0 | kEngineCopy2;
      fuses.absent = absent_if_set(copy, 1u << 0, kEngineCopy0) | absent_if_set(copy, 1u << 2, kEngineCopy2) |
                     absent_if_set(display, 1u << 0, kEngineDisplay);
      break;
    }
    case FuseForm::Ga100: {
      fuses.described = kEngineDisplay;
      fuses.absent = absent_if_set(bar0.read32(kFuseGa100Disable), 1u << 0, kEngineDisplay);
      break;
    }
  }
  if (gsp_owned) {
    fuses.described &= kEngineDisplay;
    fuses.absent &= kEngineDisplay;
  }
  return fuses;
}

bool display_present(driver::IRegisterSpace& bar0, uint16_t chipset) {
  return read_engine_fuses(bar0, chipset).present(kEngineDisplay);
}

// --- Posted test -------------------------------------------------------------------------------------------------------------------------

const char* post_state_name(NvVbiosPostState state) {
  switch (state) {
    case NvVbiosPostState::Posted: return "posted";
    case NvVbiosPostState::NeedsPost: return "needs a POST";
    case NvVbiosPostState::FirmwareBoots: return "posted by the GPU firmware";
  }
  return "?";
}

NvVbiosPostState posted_state(driver::IRegisterSpace& bar0, NvVbiosVga& vga, uint16_t chipset) {
  if (chip_is_turing_or_later(chipset)) return NvVbiosPostState::FirmwareBoots;
  if (chip_is_pre_nv50(chipset)) {
    // Horizontal total: CR06, CR07 bits 0 and 5 (total bits 8, 9), CR25 bit 0 (bit 10), CR41 bit 0 (bit 11).
    const uint32_t cr07 = vga.crtc(0x07);
    const uint32_t total = vga.crtc(0x06) | ((cr07 & 0x01) << 8) | ((cr07 & 0x20) << 4) | ((vga.crtc(0x25) & 0x01u) << 10) |
                           ((vga.crtc(0x41) & 0x01u) << 11);
    return total == 0 ? NvVbiosPostState::NeedsPost : NvVbiosPostState::Posted;
  }
  const bool display = display_present(bar0, chipset);
  const bool vga_mode_set = display && (vga.crtc(0x00) | vga.crtc(0x1a)) != 0;
  if (chip_is_nv50_family(chipset)) {
    // No display engine: a secondary GPU, which the x86 ROM did not post.
    return vga_mode_set ? NvVbiosPostState::Posted : NvVbiosPostState::NeedsPost;
  }
  if ((bar0.read32(kDevinitDone) & 0x2) != 0) return NvVbiosPostState::Posted;
  // Some VBIOSes forget the bit: a mode the x86 ROM set counts as posted.
  return vga_mode_set ? NvVbiosPostState::Posted : NvVbiosPostState::NeedsPost;
}

NvVbiosPostState NvVbiosPreInit::begin(bool force_post) {
  const uint16_t chipset = vga_.chipset();
  if (chip_is_pre_nv50(chipset)) {
    bar0_.set_bits32(kPmcEnable, 1u << 0);   // makes the I2C buses reachable
    saved_owner_ = vga_.owner();
    owner_saved_ = true;
    vga_.set_owner(kVgaOwnerHeadA);
  }
  NvVbiosPostState state = posted_state(bar0_, vga_, chipset);
  if (force_post && state == NvVbiosPostState::Posted) state = NvVbiosPostState::NeedsPost;
  if (state != NvVbiosPostState::FirmwareBoots) vga_.set_extended_lock(false);
  return state;
}

void NvVbiosPreInit::end() {
  if (owner_saved_) {
    vga_.set_owner(saved_owner_);
    owner_saved_ = false;
  }
  if (!chip_is_turing_or_later(vga_.chipset())) vga_.set_extended_lock(true);
}

// --- Resume ------------------------------------------------------------------------------------------------------------------------------

NvVbiosResumeAction resume_action(uint16_t chipset, NvVbiosSleep sleep) {
  if (chip_boots_through_fsp(chipset)) return NvVbiosResumeAction::None;
  if (chip_is_turing_or_later(chipset)) return NvVbiosResumeAction::WaitGpuFirmware;
  return sleep == NvVbiosSleep::Suspend ? NvVbiosResumeAction::Post : NvVbiosResumeAction::CheckPosted;
}

// --- GPU firmware wait -------------------------------------------------------------------------------------------------------------------

const char* wait_status_name(NvVbiosWaitStatus status) {
  switch (status) {
    case NvVbiosWaitStatus::Done: return "done";
    case NvVbiosWaitStatus::NotNeeded: return "not needed";
    case NvVbiosWaitStatus::Timeout: return "timed out";
    case NvVbiosWaitStatus::Unsupported: return "unsupported";
  }
  return "?";
}

NvVbiosGfwResult wait_gpu_firmware(driver::IRegisterSpace& bar0, driver::ITimeSource& time, uint16_t chipset, uint64_t timeout_us,
                                   uint64_t interval_us) {
  NvVbiosGfwResult result;
  if (!chip_is_turing_or_later(chipset)) [[unlikely]] return result;
  if (chip_boots_through_fsp(chipset)) {
    result.status = NvVbiosWaitStatus::NotNeeded;
    return result;
  }
  const uint64_t start = time.now_us();
  for (;;) {
    // 0x118234 is not readable from the CPU until FWSEC has lowered its privilege level (0x118128 bit 0).
    if ((bar0.read32(kGfwPrivLevel) & 0x1) != 0) {
      result.last_progress = bar0.read32(kGfwBootProgress);
      if ((result.last_progress & 0xff) == 0xff) {
        result.framebuffer_mib = bar0.read32(kGfwFramebufferMib);
        result.status = NvVbiosWaitStatus::Done;
        return result;
      }
    }
    if (time.now_us() - start >= timeout_us) {
      result.status = NvVbiosWaitStatus::Timeout;
      return result;
    }
    time.delay_us(interval_us);
  }
}

// --- HWSQ --------------------------------------------------------------------------------------------------------------------------------

const char* hwsq_status_name(NvVbiosHwsqStatus status) {
  switch (status) {
    case NvVbiosHwsqStatus::Loaded: return "loaded";
    case NvVbiosHwsqStatus::NotApplicable: return "not applicable";
    case NvVbiosHwsqStatus::Absent: return "absent";
    case NvVbiosHwsqStatus::Invalid: return "invalid";
    case NvVbiosHwsqStatus::Truncated: return "truncated";
  }
  return "?";
}

NvVbiosHwsqStatus load_hwsq(const NvVbiosRom& rom, const NvVbiosBmp* bmp, driver::IRegisterSpace& bar0) {
  if (bmp == nullptr || bmp->info().major == 0 || bmp->info().major >= 5) return NvVbiosHwsqStatus::NotApplicable;
  static constexpr uint8_t kSignature[] = {'H', 'W', 'S', 'Q'};
  uint32_t at = 0;
  if (!rom.find(ConstByteView(kSignature, sizeof(kSignature)), 0, &at)) return NvVbiosHwsqStatus::Absent;
  uint8_t count = 0, size = 0;
  if (!rom.raw8(uint64_t{at} + 4, &count) || !rom.raw8(uint64_t{at} + 5, &size)) [[unlikely]] return NvVbiosHwsqStatus::Truncated;
  if (size != kHwsqEntryBytes || count == 0) [[unlikely]] return NvVbiosHwsqStatus::Invalid;
  const uint64_t entry = uint64_t{at} + 6;
  uint32_t words[9] = {};
  for (uint32_t i = 0; i < 9; ++i) {
    if (!rom.raw32(entry + 4 * i, &words[i])) [[unlikely]] return NvVbiosHwsqStatus::Truncated;
  }
  bar0.write32(kHwsqControl, words[0]);
  for (uint32_t i = 0; i < 8; ++i) bar0.write32(kHwsqCode + 4 * i, words[i + 1]);
  bar0.set_bits32(kPbusDebug4, 0x18);
  return NvVbiosHwsqStatus::Loaded;
}

// --- Memory sizing -----------------------------------------------------------------------------------------------------------------------

const char* memory_status_name(NvVbiosMemoryStatus status) {
  switch (status) {
    case NvVbiosMemoryStatus::Done: return "done";
    case NvVbiosMemoryStatus::NothingToDo: return "nothing to do";
    case NvVbiosMemoryStatus::Unsupported: return "unsupported";
    case NvVbiosMemoryStatus::Invalid: return "invalid";
    case NvVbiosMemoryStatus::Truncated: return "truncated";
  }
  return "?";
}

NvVbiosMemorySequence memory_sequence(uint16_t chipset) {
  switch (chipset) {
    case 0x04: return NvVbiosMemorySequence::Nv04;
    case 0x05: return NvVbiosMemorySequence::Nv05;
    case 0x10: case 0x11: case 0x15: case 0x17: case 0x18: case 0x34: return NvVbiosMemorySequence::Nv10;
    case 0x20: case 0x25: case 0x28: case 0x2a: case 0x30: case 0x31: case 0x35: case 0x36: return NvVbiosMemorySequence::Nv20;
    case 0x1a: case 0x1f: return NvVbiosMemorySequence::None;
    default: break;
  }
  if (chip_is_nv40_family(chipset)) return NvVbiosMemorySequence::None;
  return NvVbiosMemorySequence::Unknown;
}

namespace {

constexpr uint32_t kPattern = 0xdeadbeef;
constexpr uint32_t kMib = 0x100000;

// Writes `value` at `offset` and tells whether reading it back gives `value`.
bool readback(INvVbiosFramebuffer& fb, uint32_t offset, uint32_t value) {
  fb.write32(offset, value);
  return fb.read32(offset) == value;
}

void write_pattern(INvVbiosFramebuffer& fb, uint32_t pattern) {
  for (uint32_t offset = 0; offset <= 0xc; offset += 4) fb.write32(offset, pattern);
}

void set_amount(driver::IRegisterSpace& bar0, uint32_t amount) { bar0.update32(kPfbBoot0, kBoot0Amount, amount); }

void screen(NvVbiosVga& vga, bool on) {
  const uint8_t sr01 = vga.sequencer(0x01);
  vga.set_sequencer(0x01, static_cast<uint8_t>(on ? sr01 & ~0x20 : sr01 | 0x20));
}

void size_nv04(driver::IRegisterSpace& bar0, NvVbiosVga& vga, INvVbiosFramebuffer& fb) {
  const uint32_t p = kPattern;
  screen(vga, false);
  bar0.set_bits32(kPfbDebug0, 0x10);   // refresh off
  bar0.write32(kPfbBoot0, 0x0b);      // 16 MiB, 128-bit, SGRAM 16 Mbit: the whole register is replaced
  write_pattern(fb, p);
  fb.write32(0x400000, p + 1);
  if (fb.read32(0) == p + 1) {
    // The 4 MiB write wrapped: 16 Mbit SDRAM.
    bar0.update32(kPfbBoot0, kBoot0Type, kBoot0TypeSdram16);
    bar0.clear_bits32(kPfbDebug0, 0x10);
    write_pattern(fb, p);
    if ((fb.read32(0xc) & 0xffff) != (p & 0xffff)) {
      bar0.clear_bits32(kPfbBoot0, kBoot0Width128);
      set_amount(bar0, kBoot0Amount8M);
    }
  } else if ((fb.read32(0xc) & 0xffff0000) != (p & 0xffff0000)) {
    bar0.clear_bits32(kPfbBoot0, kBoot0Width128);
    set_amount(bar0, kBoot0Amount4M);
  } else if (fb.read32(0) != p) {
    set_amount(bar0, readback(fb, 0x800000, p) ? kBoot0Amount8M : kBoot0Amount4M);
    bar0.update32(kPfbBoot0, kBoot0Type, kBoot0TypeSgram8);
  } else if (!readback(fb, 0x800000, p)) {
    set_amount(bar0, kBoot0Amount8M);
  }
  bar0.clear_bits32(kPfbDebug0, 0x10);
  screen(vga, true);
}

// The built-in NV05 configuration by RAM strap (strap 0 - 7): {cfg0, cfg1}.
constexpr uint8_t kNv05Builtin[8][2] = {{0x24, 0}, {0x28, 0}, {0x24, 1}, {0x1f, 0}, {0x0f, 0}, {0x17, 0}, {0x06, 0}, {0, 0}};

NvVbiosMemoryStatus size_nv05(driver::IRegisterSpace& bar0, NvVbiosVga& vga, INvVbiosFramebuffer& fb, const NvVbiosRom* rom,
                              const NvVbiosBmp* bmp) {
  const uint32_t strap = (bar0.read32(kPextdevBoot0) >> 2) & 0xf;
  const bool has_table = rom != nullptr && bmp != nullptr && bmp->info().memory_init_table.present &&
                         bmp->info().memory_init_table.value != 0;
  uint8_t cfg0 = 0, cfg1 = 0;
  uint32_t scrambler[8] = {};
  if (has_table) {
    const uint64_t table = bmp->info().memory_init_table.value;
    if (!rom->rd8(table + 2 * strap, &cfg0) || !rom->rd8(table + 2 * strap + 1, &cfg1)) [[unlikely]] {
      return NvVbiosMemoryStatus::Truncated;
    }
    for (uint32_t i = 0; i < 8; ++i) {
      if (!rom->rd32(table + 0x10 + 4 * i, &scrambler[i])) [[unlikely]] return NvVbiosMemoryStatus::Truncated;
    }
  } else {
    if (strap >= 8) [[unlikely]] return NvVbiosMemoryStatus::Invalid;
    cfg0 = kNv05Builtin[strap][0];
    cfg1 = kNv05Builtin[strap][1];
  }

  screen(vga, false);
  if ((bar0.read32(kPfbBoot0) & kBoot0Uma) == 0) {
    bar0.clear_bits32(kPfbDebug0, 0x10);   // refresh on
    if (has_table) {
      for (uint32_t i = 0; i < 8; ++i) bar0.write32(kPfbScrambler + 4 * i, scrambler[i]);
    }
    bar0.update32(kPfbBoot0, 0x3f, cfg0);
    if ((cfg1 & 0x80) != 0) bar0.set_bits32(kPfbCfg0, 1u << 29);
    bar0.update32(kPfbCfg1, 0x700001, static_cast<uint32_t>(cfg1 & 1) << 20);
    bar0.set_bits32(kPfbCfg1, 1);

    uint32_t p = kPattern;
    write_pattern(fb, p);
    if (fb.read32(0xc) != p) bar0.clear_bits32(kPfbBoot0, kBoot0Width128);

    const uint32_t amount = bar0.read32(kPfbBoot0) & kBoot0Amount;
    if (amount == kBoot0Amount32M) {
      if (!readback(fb, 0x1000000, ++p) || !readback(fb, 0, ++p)) set_amount(bar0, kBoot0Amount16M);
    } else if (amount == kBoot0Amount16M) {
      if (!readback(fb, 0x800000, ++p)) set_amount(bar0, kBoot0Amount8M);
    }
    if (!readback(fb, 0x400000, ++p)) set_amount(bar0, kBoot0Amount4M);
  }
  screen(vga, true);
  return NvVbiosMemoryStatus::Done;
}

NvVbiosMemoryStatus size_nv10(driver::IRegisterSpace& bar0, INvVbiosFramebuffer& fb, uint16_t chipset) {
  const uint32_t widths[3] = {0x10, 0x00, 0x20};
  const uint32_t width_count = chipset >= 0x17 ? 3 : 2;
  uint32_t p = kPattern;
  bar0.write32(kPfbRefCtrl, 0x80000000);
  bool width_found = false;
  for (uint32_t w = 0; w < width_count && !width_found; ++w) {
    bar0.update32(kPfbCfg0, 0x30, widths[w]);
    for (uint32_t attempt = 0; attempt < 4 && !width_found; ++attempt) {
      for (uint32_t i = 0; i < 4; ++i) fb.write32(0x1c, 0);
      fb.write32(0x1c, p);
      fb.write32(0x3c, 0);
      width_found = fb.read32(0x1c) == p;
    }
  }
  p <<= 1;
  bool matched = false;
  for (uint32_t attempt = 0; attempt < 4 && !matched; ++attempt) {
    const uint32_t amount = bar0.read32(kPfbMemorySize);
    if (amount < kMib) [[unlikely]] return NvVbiosMemoryStatus::Invalid;
    const uint32_t off = amount - kMib;
    fb.write32(off, p);
    fb.write32(0, 0);
    for (uint32_t i = 0; i < 4; ++i) (void)fb.read32(0);
    matched = fb.read32(off) == p;
  }
  // A memory chip is missing: use only the lower half of the address space.
  if (!matched) bar0.clear_bits32(kPfbCfg0, 1u << 12);
  return NvVbiosMemoryStatus::Done;
}

NvVbiosMemoryStatus size_nv20(driver::IRegisterSpace& bar0, INvVbiosFramebuffer& fb, uint16_t chipset) {
  const uint32_t mask = chipset >= 0x25 ? 0x300u : 0x900u;
  bar0.write32(kPfbRefCtrl, 0x80000000);
  bar0.set_bits32(kPfbCfg0, mask);
  const uint32_t amount = bar0.read32(kPfbMemorySize);
  if (amount < 4) [[unlikely]] return NvVbiosMemoryStatus::Invalid;
  constexpr uint32_t kStep = 32 * kMib;
  for (uint32_t off = amount; off > kStep; off -= kStep) fb.write32(off - 4, off);
  if (fb.read32(amount - 4) != amount) bar0.clear_bits32(kPfbCfg0, mask);   // the upper half is missing
  return NvVbiosMemoryStatus::Done;
}

}  // namespace

NvVbiosMemoryStatus size_memory(driver::IRegisterSpace& bar0, NvVbiosVga& vga, INvVbiosFramebuffer& fb, uint16_t chipset,
                                const NvVbiosRom* rom, const NvVbiosBmp* bmp) {
  switch (memory_sequence(chipset)) {
    case NvVbiosMemorySequence::None: return NvVbiosMemoryStatus::NothingToDo;
    case NvVbiosMemorySequence::Unknown: return NvVbiosMemoryStatus::Unsupported;
    case NvVbiosMemorySequence::Nv04: size_nv04(bar0, vga, fb); return NvVbiosMemoryStatus::Done;
    case NvVbiosMemorySequence::Nv05: return size_nv05(bar0, vga, fb, rom, bmp);
    case NvVbiosMemorySequence::Nv10: return size_nv10(bar0, fb, chipset);
    case NvVbiosMemorySequence::Nv20: return size_nv20(bar0, fb, chipset);
  }
  return NvVbiosMemoryStatus::Unsupported;
}

}  // namespace nv_vbios
}  // namespace hardware
