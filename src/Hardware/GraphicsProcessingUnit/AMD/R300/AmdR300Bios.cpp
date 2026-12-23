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

#include "Hardware/GraphicsProcessingUnit/AMD/R300/AmdR300Bios.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomFirmwareInfo.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomIntegratedInfo.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R300/AmdR300KernelRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonLegacyClocks.hpp"

namespace hardware::amd_r300 {

using amd_radeon::BiosKind;
using amd_radeon::BiosSource;

namespace {
constexpr uint32_t kSpeedFanControl = 0x39;   // AtomBios.md 7.6 step 4: run after ASIC_Init on radeon before R600
constexpr uint32_t kSpllRefDivMask = 0xFF;    // M_SPLL_REF_FB_DIV bits 7:0 (the fallback engine/memory reference divider)

void copy_limits(const amd_atom::AtomPllLimits& from, amd_radeon::PllLimits* to) {
  to->reference_freq = from.reference;
  to->pll_out_min = from.min_output;
  to->pll_out_max = from.max_output;
  to->pll_in_min = from.min_input;
  to->pll_in_max = from.max_input;
  to->lcd_pll_out_min = from.lcd_min_output;
  to->lcd_pll_out_max = from.lcd_max_output;
}
}  // namespace

const char* bios_status_name(BiosStatus status) {
  switch (status) {
    case BiosStatus::Ok: return "ok";
    case BiosStatus::NoImage: return "no video BIOS";
    case BiosStatus::BadImage: return "video BIOS image invalid";
    case BiosStatus::NeedCombios: return "AtomBIOS on a chip that needs a COMBIOS";
    case BiosStatus::NeedAtom: return "COMBIOS on a chip that needs an AtomBIOS";
    case BiosStatus::BadAtom: return "AtomBIOS image unusable";
    case BiosStatus::OutOfMemory: return "out of memory";
    case BiosStatus::NoBios: return "no video BIOS read";
    case BiosStatus::PostFailed: return "posting the card failed";
    case BiosStatus::NoClocks: return "BIOS clock table unusable";
  }
  return "unknown";
}

BiosRule bios_rule(const AmdR300Chip& chip) {
  if (chip.avivo()) return BiosRule::AtomOnly;
  if (chip.group() == Group::R400) return BiosRule::Either;
  return BiosRule::CombiosOnly;
}

// ---- The interpreter's host

uint32_t AmdR300AtomHost::read_register(uint32_t reg) {
  // ATOM register operands are dword indices; MM_INDEX reaches what lies beyond the BAR (RadeonKmsCore's access does that).
  if (reg > 0x3FFFFFFFu) [[unlikely]] {
    ++out_of_range_;
    return 0;
  }
  return access_.read(reg << 2);
}

void AmdR300AtomHost::write_register(uint32_t reg, uint32_t value) {
  if (reg > 0x3FFFFFFFu) [[unlikely]] {
    ++out_of_range_;
    return;
  }
  access_.write(reg << 2, value);
}

// ---- D1

AmdR300Bios::AmdR300Bios(AmdR300Access& access, allocators::IAllocator& allocator)
    : access_(access), allocator_(allocator), image_(allocator), atom_host_(access) {}

void AmdR300Bios::drop() {
  runner_.reset();
  interpreter_.reset();
  combios_.reset();
  atom_image_ = amd_atom::AmdAtomImage();
  present_ = false;
  source_ = BiosSource::None;
}

BiosStatus AmdR300Bios::read(amd_radeon::IAmdRadeonBiosSources& sources) {
  drop();
  const amd_radeon::BiosResult result = amd_radeon::AmdRadeonBios::find(access_.radeon(), sources, image_);
  if (result.out_of_memory) [[unlikely]] return BiosStatus::OutOfMemory;
  if (result.source == BiosSource::None) [[unlikely]] return BiosStatus::NoImage;
  if (result.check != amd_radeon::BiosCheck::Ok) [[unlikely]] {
    image_.clear();
    return BiosStatus::BadImage;
  }
  source_ = result.source;
  info_ = result.info;
  return classify();
}

BiosStatus AmdR300Bios::adopt(ConstByteView image, BiosSource source) {
  drop();
  image_.clear();
  if (!image_.append(image)) [[unlikely]] return BiosStatus::OutOfMemory;
  if (amd_radeon::check_bios_image(image_.view(), &info_) != amd_radeon::BiosCheck::Ok) [[unlikely]] {
    image_.clear();
    return BiosStatus::BadImage;
  }
  source_ = source;
  return classify();
}

BiosStatus AmdR300Bios::classify() {
  kind_ = info_.kind;
  const BiosRule rule = bios_rule(access_.chip());
  if (rule == BiosRule::CombiosOnly && kind_ == BiosKind::Atom) [[unlikely]] {
    image_.clear();
    return BiosStatus::NeedCombios;
  }
  if (rule == BiosRule::AtomOnly && kind_ == BiosKind::Combios) [[unlikely]] {
    image_.clear();
    return BiosStatus::NeedAtom;
  }
  const bool atom = kind_ == BiosKind::Atom;
  if (atom) {
    if (atom_image_.open(image_.view()) != amd_atom::AtomError::None) [[unlikely]] {
      image_.clear();
      return BiosStatus::BadAtom;
    }
    auto interpreter = UniquePointer<hardware::AtomBios>::make(allocator_, atom_host_, image_.view(), allocator_);
    if (!interpreter) [[unlikely]] return BiosStatus::OutOfMemory;
    if (!interpreter->valid()) [[unlikely]] {
      atom_image_ = amd_atom::AmdAtomImage();
      image_.clear();
      return BiosStatus::BadAtom;
    }
    auto runner = UniquePointer<amd_radeon::AmdRadeonAtomRunner>::make(allocator_, *interpreter);
    if (!runner) [[unlikely]] return BiosStatus::OutOfMemory;
    interpreter_ = util::move(interpreter);
    runner_ = util::move(runner);
  } else {
    auto combios = UniquePointer<amd_radeon::AmdRadeonCombios>::make(allocator_, image_.view(), info_.header_offset, access_.radeon().chip());
    if (!combios) [[unlikely]] return BiosStatus::OutOfMemory;
    if (!combios->valid()) [[unlikely]] {
      image_.clear();
      return BiosStatus::BadImage;
    }
    combios_ = util::move(combios);
  }
  present_ = true;
  return BiosStatus::Ok;
}

// ---- D2

bool AmdR300Bios::posted(bool virtual_machine, bool apple_efi) {
  return amd_radeon::AmdRadeonBios::posted(access_.radeon(), virtual_machine, apple_efi);
}

BiosStatus AmdR300Bios::post(bool resume, amd_radeon::IAmdRadeonCombiosI2c* i2c, BiosPostReport* report) {
  *report = BiosPostReport();
  if (!present_) [[unlikely]] return BiosStatus::NoBios;
  report->ran = true;
  if (combios_) {
    amd_radeon::AmdRadeonCombiosScripts scripts(*combios_, access_.radeon(), i2c);
    report->script = scripts.board_init(resume, &report->memory_bytes);
    if (report->script != amd_radeon::ScriptStatus::Ok) [[unlikely]] return BiosStatus::PostFailed;
    return BiosStatus::Ok;
  }
  {
    // ASIC_Init and the scratch reads around it share the interpreter's lock with every other user.
    kernel::ScopedMutex guard(runner_->mutex());
    report->atom = interpreter_->asic_init();
  }
  if (report->atom != hardware::AtomBios::Status::Ok) [[unlikely]] return BiosStatus::PostFailed;
  uint8_t frev = 0, crev = 0;
  if (runner_->table_revision(kSpeedFanControl, &frev, &crev)) {
    amd_radeon::AtomArgs args(amd_radeon::AtomArgs::kMaxBytes);   // a zeroed 16-dword parameter space
    report->speed_fan = runner_->run(kSpeedFanControl, args);
    if (report->speed_fan != amd_radeon::AtomCall::Ok) [[unlikely]] return BiosStatus::PostFailed;
  }
  return BiosStatus::Ok;
}

BiosStatus AmdR300Bios::post_if_needed(bool virtual_machine, bool apple_efi, amd_radeon::IAmdRadeonCombiosI2c* i2c,
                                       BiosPostReport* report) {
  *report = BiosPostReport();
  if (posted(virtual_machine, apple_efi)) return BiosStatus::Ok;
  return post(false, i2c, report);
}

// ---- D3

BiosStatus AmdR300Bios::atom_clocks(BiosClocks* out) {
  amd_atom::AtomFirmwareInfo info;
  if (amd_atom::read_firmware_info(atom_image_, &info) != amd_atom::AtomError::None) [[unlikely]] return BiosStatus::NoClocks;
  amd_atom::AtomLegacyClocks clocks;
  if (amd_atom::legacy_clocks(info, &clocks) != amd_atom::AtomError::None) [[unlikely]] return BiosStatus::NoClocks;
  copy_limits(clocks.pixel, &out->pixel);
  copy_limits(clocks.engine, &out->engine);
  copy_limits(clocks.memory, &out->memory);
  apply_divider_ranges(access_.chip().avivo() ? amd_radeon::PllKind::Avivo : amd_radeon::PllKind::P1Legacy, &out->pixel);
  apply_divider_ranges(amd_radeon::PllKind::EngineMemory, &out->engine);
  apply_divider_ranges(amd_radeon::PllKind::EngineMemory, &out->memory);
  out->default_sclk = info.boot_sclk_10khz;
  out->default_mclk = info.boot_mclk_10khz;
  out->max_pixel_clock = clocks.max_pixel_clock;
  out->from_bios = true;
  return BiosStatus::Ok;
}

BiosStatus AmdR300Bios::clocks(BiosClocks* out) {
  *out = BiosClocks();
  if (atom()) return atom_clocks(out);
  if (combios_) {
    amd_radeon::CombiosClockInfo info;
    const amd_radeon::CombiosStatus status = combios_->clock_info(&info);
    if (status == amd_radeon::CombiosStatus::Ok) {
      out->pixel = info.p1pll;
      out->engine = info.spll;
      out->memory = info.mpll;
      out->default_sclk = info.default_sclk;
      out->default_mclk = info.default_mclk;
      out->max_pixel_clock = info.max_pixel_clock;
      out->from_bios = true;
      return BiosStatus::Ok;
    }
    if (status != amd_radeon::CombiosStatus::Absent) [[unlikely]] return BiosStatus::NoClocks;
  }
  // No BIOS or no PLL table: the fallback limits of RadeonKmsCore 12.2 with the reference dividers the firmware left in the PLLs,
  // and the clocks running now as the defaults.
  const amd_radeon::AmdRadeonChip& chip = access_.radeon().chip();
  apply_fallback_limits(chip, access_.pll_read(kreg::radeon::kRadeonPpllRefDiv) & kreg::radeon::kRadeonPpllRefDivMask, &out->pixel);
  apply_divider_ranges(amd_radeon::PllKind::P1Legacy, &out->pixel);
  const uint32_t spll_ref_div = access_.pll_read(kreg::radeon::kRadeonMSpllRefFbDiv) & kSpllRefDivMask;
  amd_radeon::PllLimits* const plls[] = {&out->engine, &out->memory};
  for (amd_radeon::PllLimits* pll : plls) {
    pll->reference_freq = out->pixel.reference_freq;
    pll->reference_div = spll_ref_div;
    apply_divider_ranges(amd_radeon::PllKind::EngineMemory, pll);
  }
  out->max_pixel_clock = out->pixel.pll_out_max;
  amd_radeon::AmdRadeonLegacyClocks legacy(access_.radeon());
  amd_radeon::LegacyClocks now;
  if (access_.chip().legacy_display() && legacy.read(out->engine.reference_freq, &now)) {
    out->default_sclk = now.engine;
    out->default_mclk = now.memory;
  }
  return BiosStatus::Ok;
}

bool AmdR300Bios::combios_connectors(const amd_radeon::BoardIdentity& identity, amd_radeon::CombiosConnectors* out) {
  *out = amd_radeon::CombiosConnectors();
  if (atom()) [[unlikely]] return false;
  if (combios_ && combios_->connectors(out)) return true;
  // No connector information in the ROM (or no ROM): the built-in table for the board.
  const amd_radeon::AmdRadeonChip& chip = access_.radeon().chip();
  amd_radeon::AmdRadeonCombios::builtin_connectors(chip, amd_radeon::AmdRadeonCombios::choose_board_table(chip, identity), out);
  return true;
}

amd_atom::AtomError AmdR300Bios::atom_connectors(amd_atom::AtomBoardConnectors* out) {
  *out = amd_atom::AtomBoardConnectors();
  if (!atom()) [[unlikely]] return amd_atom::AtomError::TableMissing;
  const AmdR300Chip& chip = access_.chip();
  amd_atom::AtomLegacyChip legacy;
  legacy.board.device = chip.device_id();
  legacy.board.subsystem_vendor = chip.bus_facts().subsystem_vendor;
  legacy.board.subsystem_device = chip.bus_facts().subsystem_device;
  legacy.avivo = chip.avivo();
  legacy.rs300_class = chip.group() == Group::Rs400;
  legacy.rs600_class = chip.group() == Group::Rs600 || chip.group() == Group::Rs690;
  legacy.igp = chip.igp();
  legacy.i2c_fixup = chip.group() == Group::R400 ? amd_atom::AtomI2cFixup::R4xx : amd_atom::AtomI2cFixup::None;
  return amd_atom::read_supported_devices(atom_image_, legacy, out);
}

uint32_t AmdR300Bios::i2c_buses(amd_radeon::CombiosI2cBus (&out)[6]) const {
  if (atom() || access_.chip().avivo()) return 0;
  if (combios_) return combios_->startup_buses(out);
  // No ROM: the same buses, from the chip's line mapping (COMBIOS 5 names them by chip, not by table).
  const amd_radeon::AmdRadeonChip& chip = access_.radeon().chip();
  uint32_t n = 0;
  out[n++] = amd_radeon::AmdRadeonCombios::ddc_bus_of(chip, amd_radeon::DdcLine::Dvi);
  out[n++] = amd_radeon::AmdRadeonCombios::ddc_bus_of(chip, amd_radeon::DdcLine::Vga);
  out[n++] = amd_radeon::AmdRadeonCombios::mm_engine_bus();
  if (!chip.is(Family::R300) && !chip.is(Family::R350)) {
    const amd_radeon::DdcLine line = chip.igp() ? amd_radeon::DdcLine::Crt2 : amd_radeon::DdcLine::Monid;
    out[n++] = amd_radeon::AmdRadeonCombios::ddc_bus_of(chip, line);
  }
  return n;
}

bool AmdR300Bios::igp_system_info(IgpSystemInfo* info, bool* sideport) {
  *info = IgpSystemInfo();
  *sideport = false;
  if (access_.chip().group() != Group::Rs690 || !atom()) return false;
  amd_atom::AtomLegacyIntegratedInfo igp;
  if (amd_atom::read_legacy_integrated_info(atom_image_, &igp) != amd_atom::AtomError::None) [[unlikely]] return false;
  if (igp.crev == 1) {
    info->crev = 1;
    info->boot_memory_clock_10khz = igp.v1.boot_memory_clock_10khz;
    info->k8_memory_clock_mhz = igp.v1.k8_memory_clock_mhz;
    info->fsb_clock_mhz = igp.v1.fsb_clock;
    info->ht_link_width = igp.v1.ht_link_width;
    // 9.1: crev 1 has sideport memory when its boot-up memory clock is given.
    *sideport = igp.v1.boot_memory_clock_10khz != 0;
    return true;
  }
  if (igp.crev == 2) {
    info->crev = 2;
    info->boot_sideport_clock_10khz = igp.v2.boot_sideport_clock_10khz;
    info->boot_uma_clock_10khz = igp.boot_uma_clock_10khz;
    info->ht_link_freq_10khz = igp.v2.ht_link_freq_10khz;
    info->min_ht_link_width = igp.v2.min_ht_link_width;
    *sideport = igp.v2.boot_sideport_clock_10khz != 0;
    return true;
  }
  return false;   // another revision: not an RS690/RS740 layout
}

}  // namespace hardware::amd_r300
