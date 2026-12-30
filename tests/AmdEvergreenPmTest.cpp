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

// Power management of docs/Hardware/AMD/EvergreenNorthernIslands.md 15.7, the profile method (checklist K7): the method selection with
// its firmware rules and quirk boards, the BIOS power states read from made-up PPLib tables (types, boot state, skipped modes and
// states, the Sumo layout, the fallbacks, truncation at every length and bit flips), and the clock changes against a recording ATOM
// BIOS: leakage translation, the Barts .. Cayman defaults, the voltage before a raise and after a drop, a failed voltage holding the
// raise back, flag voltages never programmed, the multi-head VDDCI rule, the display read requests around the change, the watermarks
// after it, IGPs without memory clock or voltage, busy rings, an unchanged state, resume.
#include <stdint.h>
#include <stdio.h>
#include <memory>
#include <string>
#include <thread>
#include <vector>
#include "FakeAmdAtomImage.hpp"
#include "FakeAmdEvergreenGpu.hpp"
#include "FakeAmdEvergreenPowerPlay.hpp"
#include "FakeAmdRadeonAtom.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomMasterTables.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenPm.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenPowerStates.hpp"

using namespace hardware::amd_evergreen;
using hardware::amd_radeon::PmChangeStatus;
using hardware::amd_radeon::PmProfileChoice;
using hardware::amd_radeon::PmProfileIndex;
using hardware::amd_radeon::PmStateType;
using drivertest::FakeAmdEvergreenGpu;
using drivertest::FakeAmdRadeonAtom;
using namespace drivertest::evergreen_powerplay;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint16_t kCypress = 0x6898, kBarts = 0x6738, kTurks6840 = 0x6840, kTurks6759 = 0x6759, kCayman = 0x6718, kSumo = 0x9640,
                   kPalm = 0x9802, kAruba = 0x9900;
// ATOM command tables (AtomBios.md 8.2).
constexpr uint32_t kSetEngineClock = 10, kSetMemoryClock = 11, kSetVoltage = 67;
constexpr uint32_t kCrtcControl = 0x6E70, kCrtcStatus = 0x6E8C, kReadRequestDisable = 1u << 24;
constexpr uint32_t kCrtcOffset[6] = {0, 0xC00, 0x9800, 0xA400, 0xB000, 0xBC00};

AmdEvergreenChip chip(uint16_t device) {
  AmdEvergreenChip out;
  CHECK(AmdEvergreenChip::identify(device, &out));
  return out;
}

// ---------------------------------------------------------------------------------------------------------------------------------

struct Image {
  std::vector<uint8_t> bytes;
  hardware::amd_atom::AmdAtomImage image;
};

bool build(Image& out, const std::vector<uint8_t>* powerplay, uint8_t frev = 4, uint8_t crev = 1) {
  amdatomtest::ImageBuilder b;
  if (powerplay) (void)b.data(hardware::amd_atom::data::kPowerPlayInfo, *powerplay, frev, crev);
  out.bytes = b.build();
  return out.image.open(ConstByteView(out.bytes.data(), out.bytes.size())) == hardware::amd_atom::AtomError::None;
}

constexpr PowerDefaults kDefaults{72500, 100000};

// ---------------------------------------------------------------------------------------------------------------------------------

void selection() {
  PmSelectionInput in;
  in.rlc_firmware = in.smc_firmware = true;
  PmSelection s = select_pm_method(chip(kCypress), in);
  CHECK(s.dpm == DpmImplementation::Cypress && s.dpm_selected && !s.quirk);
  CHECK(select_pm_method(chip(kBarts), in).dpm == DpmImplementation::Btc);
  CHECK(select_pm_method(chip(kCayman), in).dpm == DpmImplementation::Ni);
  CHECK(select_pm_method(chip(kSumo), in).dpm == DpmImplementation::Sumo);
  CHECK(select_pm_method(chip(kPalm), in).dpm == DpmImplementation::Sumo);
  CHECK(select_pm_method(chip(kAruba), in).dpm == DpmImplementation::Trinity);
  // A discrete chip needs the SMC image; an IGP only the RLC.
  in.smc_firmware = false;
  CHECK(!select_pm_method(chip(kCypress), in).dpm_selected);
  CHECK(select_pm_method(chip(kSumo), in).dpm_selected && select_pm_method(chip(kAruba), in).dpm_selected);
  in.rlc_firmware = false;
  CHECK(!select_pm_method(chip(kSumo), in).dpm_selected);
  in.rlc_firmware = in.smc_firmware = true;
  in.option = DpmOption::Off;
  CHECK(!select_pm_method(chip(kBarts), in).dpm_selected);
  // The quirk boards: DPM off at Auto, on when asked for; another subsystem is no quirk.
  in.option = DpmOption::Auto;
  in.subsystem_vendor = 0x1179;
  in.subsystem_device = 0xFB81;
  s = select_pm_method(chip(kTurks6840), in);
  CHECK(s.quirk && !s.dpm_selected);
  in.option = DpmOption::On;
  CHECK(select_pm_method(chip(kTurks6840), in).dpm_selected);
  in.option = DpmOption::Auto;
  in.subsystem_vendor = 0x1682;
  in.subsystem_device = 0x3195;
  CHECK(select_pm_method(chip(kTurks6759), in).quirk && !select_pm_method(chip(kTurks6840), in).quirk);
  in.subsystem_device = 0x3196;
  CHECK(!select_pm_method(chip(kTurks6759), in).quirk);
}

void states_cypress_and_barts() {
  const std::vector<uint8_t> table = pplib(kStates, kClocks, kNonClocks);
  Image img;
  CHECK(build(img, &table));
  {
    PowerStateTable t;
    CHECK(read_power_states(img.image, chip(kCypress), kDefaults, &t) == PowerTableSource::PowerPlay);
    CHECK(t.count == 4 && t.default_state == 0 && t.dropped_states == 0 && t.dropped_modes == 0);
    // The boot state takes the FirmwareInfo clocks on a chip without MC firmware; its voltages stay.
    CHECK(t.states[0].type == PmStateType::Default && t.states[0].boot && t.states[0].mode_count == 3);
    for (uint32_t m = 0; m < 3; ++m) CHECK(t.states[0].modes[m].sclk_10khz == 72500 && t.states[0].modes[m].mclk_10khz == 100000);
    CHECK(t.states[0].modes[0].vddc == 950 && t.states[0].modes[2].vddc == 0xFF01 && t.states[0].modes[2].vddci == 1150);
    CHECK(t.default_sclk_10khz == 72500 && t.default_mclk_10khz == 100000 && t.default_vddc == 0 && t.default_vddci == 0);
    CHECK(t.states[1].type == PmStateType::Battery && t.states[1].single_display_only && t.states[1].mode_count == 3);
    CHECK(t.states[1].modes[2].sclk_10khz == 50000 && t.states[1].modes[2].mclk_10khz == 90000 && t.states[1].modes[2].vddci == 1100);
    // The mode without a memory clock is skipped; the state without any usable mode is not kept.
    CHECK(t.states[2].type == PmStateType::Performance && t.states[2].mode_count == 2 && t.states[2].modes[1].sclk_10khz == 72500);
    CHECK(t.states[3].type == PmStateType::Performance && t.states[3].classification == 0x0100 && t.states[3].mode_count == 3);
    hardware::amd_radeon::PmPowerState view[8];
    CHECK(t.profile_states(ArrayView<hardware::amd_radeon::PmPowerState>(view, 8)) == 4 && view[2].clock_modes == 2 &&
          view[1].type == PmStateType::Battery);
    CHECK(t.profile_states(ArrayView<hardware::amd_radeon::PmPowerState>(view, 2)) == 2);
  }
  {
    // Barts has MC firmware: the boot state keeps its clocks, and its first mode is the default.
    PowerStateTable t;
    CHECK(read_power_states(img.image, chip(kBarts), kDefaults, &t) == PowerTableSource::PowerPlay);
    CHECK(t.states[0].modes[0].sclk_10khz == 15700 && t.states[0].modes[2].sclk_10khz == 72500);
    CHECK(t.default_sclk_10khz == 15700 && t.default_mclk_10khz == 30000 && t.default_vddc == 950 && t.default_vddci == 1000);
  }
  {
    // No boot state: the first state is the default.
    std::vector<NonClock> nc = kNonClocks;
    nc[0].classification = 0x0005;
    const std::vector<uint8_t> t2 = pplib(kStates, kClocks, nc);
    Image i2;
    CHECK(build(i2, &t2));
    PowerStateTable t;
    CHECK(read_power_states(i2.image, chip(kBarts), kDefaults, &t) == PowerTableSource::PowerPlay);
    CHECK(t.default_state == 0 && t.default_sclk_10khz == 72500 && t.states[0].type == PmStateType::Performance);
    CHECK(t.states[1].vclk_10khz == 0 && t.states[1].dclk_10khz == 0);
  }
  {
    // The UVD clocks of a state (ulVCLK, ulDCLK of the non-clock info) and the UVD classification.
    std::vector<NonClock> nc = kNonClocks;
    nc[2] = {static_cast<uint16_t>(0x0005 | power_state::kClassUvd), 0, 53300, 40000};
    const std::vector<uint8_t> t2 = pplib(kStates, kClocks, nc);
    Image i2;
    CHECK(build(i2, &t2));
    PowerStateTable t;
    CHECK(read_power_states(i2.image, chip(kCypress), kDefaults, &t) == PowerTableSource::PowerPlay);
    CHECK(t.states[2].vclk_10khz == 53300 && t.states[2].dclk_10khz == 40000 && (t.states[2].classification & power_state::kClassUvd) != 0);
    CHECK(t.states[0].vclk_10khz == 0 && t.states[1].dclk_10khz == 0);
  }
  {
    // The boot state not first.
    std::vector<State> st = kStates;
    std::swap(st[0], st[1]);
    const std::vector<uint8_t> t2 = pplib(st, kClocks, kNonClocks);
    Image i2;
    CHECK(build(i2, &t2));
    PowerStateTable t;
    CHECK(read_power_states(i2.image, chip(kCypress), kDefaults, &t) == PowerTableSource::PowerPlay);
    CHECK(t.default_state == 1 && t.states[1].boot && t.states[0].type == PmStateType::Battery);
  }
}

void states_sumo_and_fallbacks() {
  {
    // The Sumo layout: engine clock only; the memory clock is the FirmwareInfo one and no voltage is kept. A zero engine clock still
    // drops the mode, a zero memory clock does not matter.
    const std::vector<uint8_t> table = pplib(kStates, kClocks, kNonClocks, true);
    Image img;
    CHECK(build(img, &table));
    PowerStateTable t;
    CHECK(read_power_states(img.image, chip(kSumo), kDefaults, &t) == PowerTableSource::PowerPlay);
    CHECK(t.count == 4 && t.states[2].mode_count == 3 && t.states[2].modes[1].sclk_10khz == 40000);
    CHECK(t.states[1].modes[2].mclk_10khz == 100000 && t.states[1].modes[2].vddc == 0 && t.states[1].modes[2].vddci == 0);
  }
  PowerStateTable t;
  {
    Image img;
    CHECK(build(img, nullptr));
    CHECK(read_power_states(img.image, chip(kCypress), kDefaults, &t) == PowerTableSource::FirmwareDefault);
    CHECK(t.count == 1 && t.default_state == 0 && t.states[0].boot && t.states[0].mode_count == 1 &&
          t.states[0].modes[0].sclk_10khz == 72500 && t.states[0].modes[0].mclk_10khz == 100000 && t.states[0].modes[0].vddc == 0);
  }
  {
    const std::vector<uint8_t> legacy(40, 0);
    Image img;
    CHECK(build(img, &legacy, 2, 1));
    CHECK(read_power_states(img.image, chip(kCypress), kDefaults, &t) == PowerTableSource::Legacy && t.count == 1);
    Image bad;
    CHECK(build(bad, &legacy, 9, 1));
    CHECK(read_power_states(bad.image, chip(kCypress), kDefaults, &t) == PowerTableSource::Malformed && t.count == 1);
  }
  {
    // Every state without a usable mode: the fallback.
    const std::vector<uint8_t> table = pplib({{3, {3, 3, 3}}}, kClocks, kNonClocks);
    Image img;
    CHECK(build(img, &table));
    CHECK(read_power_states(img.image, chip(kCypress), kDefaults, &t) == PowerTableSource::FirmwareDefault && t.count == 1);
  }
  {
    // More states than the table holds.
    std::vector<State> many(40, State{1, {0, 1, 1}});
    const std::vector<uint8_t> table = pplib(many, kClocks, kNonClocks);
    Image img;
    CHECK(build(img, &table));
    CHECK(read_power_states(img.image, chip(kCypress), kDefaults, &t) == PowerTableSource::PowerPlay);
    CHECK(t.count == power_state::kMaxStates && t.dropped_states == 8);
  }
}

// Truncation at every length (the declared size of the table cut) and random bit flips: never more than the table holds, always at least
// one state, every kept mode usable.
void states_untrusted() {
  const std::vector<uint8_t> table = pplib(kStates, kClocks, kNonClocks);
  Image img;
  CHECK(build(img, &table));
  const uint32_t at = img.bytes[amdatomtest::ImageBuilder::kMasterData + 4 + 2 * hardware::amd_atom::data::kPowerPlayInfo] |
                      (img.bytes[amdatomtest::ImageBuilder::kMasterData + 5 + 2 * hardware::amd_atom::data::kPowerPlayInfo] << 8);
  const uint32_t full = static_cast<uint32_t>(table.size() + 4);
  auto sane = [](const PowerStateTable& t, bool discrete) {
    bool ok = t.count >= 1 && t.count <= power_state::kMaxStates && t.default_state < t.count;
    for (uint32_t s = 0; s < t.count; ++s) {
      ok = ok && t.states[s].mode_count >= 1 && t.states[s].mode_count <= power_state::kMaxModes;
      for (uint32_t m = 0; m < t.states[s].mode_count; ++m)
        ok = ok && t.states[s].modes[m].sclk_10khz != 0 && (!discrete || t.states[s].modes[m].mclk_10khz != 0);
    }
    return ok;
  };
  for (uint32_t size = 0; size <= full; ++size) {
    std::vector<uint8_t> bytes = img.bytes;
    amdatomtest::put16(bytes, at, size);
    hardware::amd_atom::AmdAtomImage image;
    if (image.open(ConstByteView(bytes.data(), bytes.size())) != hardware::amd_atom::AtomError::None) continue;
    PowerStateTable t;
    (void)read_power_states(image, chip(kCypress), kDefaults, &t);
    CHECK(sane(t, true));
    if (size < full) CHECK(t.count <= 4);
  }
  uint32_t seed = 12345;
  for (uint32_t round = 0; round < 3000; ++round) {
    std::vector<uint8_t> bytes = img.bytes;
    for (uint32_t f = 0; f < 4; ++f) {
      seed = seed * 1103515245u + 12345u;
      const uint32_t byte = at + (seed >> 8) % full;
      bytes[byte] ^= static_cast<uint8_t>(1u << ((seed >> 4) & 7));
    }
    hardware::amd_atom::AmdAtomImage image;
    if (image.open(ConstByteView(bytes.data(), bytes.size())) != hardware::amd_atom::AtomError::None) continue;
    PowerStateTable t;
    (void)read_power_states(image, chip(round & 1 ? kSumo : kBarts), kDefaults, &t);
    CHECK(sane(t, (round & 1) == 0));
  }
}

// ---------------------------------------------------------------------------------------------------------------------------------
// The profile method against a recording BIOS.

struct Env final : IAmdEvergreenPmEnvironment {
  std::vector<std::string>* log = nullptr;
  bool idle = true;
  uint32_t mask = 0;
  std::vector<WatermarkClocks> updates;
  bool wait_rings_idle() override {
    log->push_back("idle");
    return idle;
  }
  uint32_t active_crtc_mask() override { return mask; }
  void bandwidth_update(const WatermarkClocks& clocks) override {
    log->push_back("bandwidth " + std::to_string(clocks.sclk_khz) + " " + std::to_string(clocks.mclk_khz));
    updates.push_back(clocks);
  }
};

struct Rig {
  explicit Rig(uint16_t device, uint8_t voltage_crev = 3) : gpu(chip(device)) {
    atom.table(kSetEngineClock, 1, 1);
    atom.table(kSetMemoryClock, 1, 1);
    atom.table(kSetVoltage, 1, voltage_crev);
    atom.answer = [this](uint32_t index, hardware::amd_radeon::AtomArgs& args, std::vector<uint8_t>&) {
      if (index == kSetVoltage && args.get8(1) == 6) {
        // GET_VOLTAGE_LEVEL: 0xFF01 is 1175 mV; any other id is unknown (0).
        args.put16(2, args.get16(2) == 0xFF01 ? 1175 : 0);
        log.push_back("level " + std::to_string(args.get16(2)));
        return;
      }
      if (index == kSetVoltage) log.push_back("voltage " + std::to_string(args.get8(0)) + " " + std::to_string(args.get16(2)));
      if (index == kSetEngineClock) log.push_back("engine " + std::to_string(args.get32(0)));
      if (index == kSetMemoryClock) log.push_back("memory " + std::to_string(args.get32(0)));
    };
    env.log = &log;
    for (uint32_t c = 0; c < 6; ++c) {
      gpu.mmio.define(kCrtcControl + kCrtcOffset[c]).on_write([this, c](uint64_t v) {
        log.push_back("crtc " + std::to_string(c) + ((v & kReadRequestDisable) ? " off" : " on"));
      });
      gpu.mmio.poke(kCrtcStatus + kCrtcOffset[c], 1);   // in vertical blank
    }
    pm = std::make_unique<AmdEvergreenPm>(gpu.hw, atom, env);
  }
  // Barts .. Cayman cap every clock at the boot state's first mode (MC firmware), so their table boots at its highest mode.
  PowerStateTable table(uint16_t device, bool sumo = false) {
    std::vector<State> states = kStates;
    if (chip(device).at_least(Family::Barts) && !chip(device).igp()) states[0] = State{0, {2, 1, 0}};
    const std::vector<uint8_t> t = pplib(states, kClocks, kNonClocks, sumo);
    Image img;
    CHECK(build(img, &t));
    PowerStateTable out;
    (void)read_power_states(img.image, chip(device), kDefaults, &out);
    return out;
  }
  std::vector<std::string> take() {
    std::vector<std::string> out;
    out.swap(log);
    return out;
  }
  FakeAmdEvergreenGpu gpu;
  FakeAmdRadeonAtom atom;
  Env env;
  std::vector<std::string> log;
  std::unique_ptr<AmdEvergreenPm> pm;
};

using Lines = std::vector<std::string>;

void profile_barts() {
  Rig rig(kBarts);
  PmSelection sel;
  sel.dpm = DpmImplementation::Btc;
  PowerStateTable table = rig.table(kBarts);
  CHECK(rig.pm->init(sel, table, true) == PmInitStatus::Ok && rig.pm->ready());
  // The leakage id 0xFF01 is asked for wherever a mode carries it (state 0 mode 0, state 2 mode 1, state 3 modes 1 and 2, the default
  // VDDC), then the defaults (the boot state's first mode) are programmed: VDDC, VDDCI, engine, memory.
  Lines l = rig.take();
  CHECK((l == Lines{"level 1175", "level 1175", "level 1175", "level 1175", "level 1175", "voltage 1 1175", "voltage 4 1150", "engine 72500",
                    "memory 100000"}));
  CHECK(rig.pm->current().engine == 72500 && rig.pm->current().state == 0 && rig.pm->current_vddc() == 1175 &&
        rig.pm->current_vddci() == 1150);

  // Low profile with one display: the btc table's idx (P(0): state 2, the performance one) at mode 0. Lowering: the display reads of
  // CRTC 0 stop, the engine and memory clocks go down first, then the voltages, then the watermarks, and the reads start again.
  rig.env.mask = 0x1;
  CHECK(rig.pm->set_profile(PmProfileChoice::Low) == PmChangeStatus::Ok);
  l = rig.take();
  CHECK((l == Lines{"crtc 0 off", "idle", "engine 15700", "memory 30000", "voltage 1 950", "voltage 4 1000", "bandwidth 157000 300000",
                    "crtc 0 on"}));
  hardware::amd_radeon::PmClockState now = rig.pm->current();
  CHECK(now.state == 2 && now.mode == 0 && now.engine == 15700 && now.memory == 30000 && rig.pm->profile_index() == PmProfileIndex::LowSh);
  CHECK(rig.gpu.mmio.peek(kCrtcControl) == 0);
  // The same again: nothing at all.
  CHECK(rig.pm->apply() == PmChangeStatus::Unchanged && rig.take().empty());

  // Two displays (CRTCs 0 and 2): the low multi-head entry, the same mode, but the memory clock and the VDDCI become the high multi-head
  // mode's (mode 2, which this state lacks, so its last mode 1: 100000, 1150) under MC firmware. The voltage goes first.
  rig.env.mask = 0x5;
  CHECK(rig.pm->apply() == PmChangeStatus::Ok);
  l = rig.take();
  CHECK((l == Lines{"crtc 0 off", "crtc 2 off", "idle", "voltage 4 1150", "memory 100000", "bandwidth 157000 1000000", "crtc 0 on",
                    "crtc 2 on"}));
  now = rig.pm->current();
  CHECK(rig.pm->profile_index() == PmProfileIndex::LowMh && now.engine == 15700 && now.memory == 100000);
  CHECK(rig.pm->current_vddci() == 1150 && rig.pm->current_vddc() == 950);
  CHECK(rig.gpu.mmio.peek(kCrtcControl) == 0 && rig.gpu.mmio.peek(kCrtcControl + kCrtcOffset[2]) == 0);
  // A CRTC the chip lacks is not counted (Barts has six, so the mask is cut at bit 6).
  rig.env.mask = 0x5 | 0x40;
  CHECK(rig.pm->apply() == PmChangeStatus::Unchanged && rig.take().empty());

  // High profile, one display: state 2 mode 1. Raising the engine clock: VDDC first (the translated 0xFF01), the memory clock is there.
  rig.env.mask = 0x1;
  CHECK(rig.pm->set_profile(PmProfileChoice::High) == PmChangeStatus::Ok);
  l = rig.take();
  CHECK((l == Lines{"crtc 0 off", "idle", "voltage 1 1175", "engine 72500", "bandwidth 725000 1000000", "crtc 0 on"}));
  CHECK(rig.pm->profile_index() == PmProfileIndex::HighSh && rig.pm->current().mode == 1);

  // Busy rings: nothing changes.
  rig.env.idle = false;
  CHECK(rig.pm->set_profile(PmProfileChoice::Low) == PmChangeStatus::RingsBusy);
  CHECK((rig.take() == Lines{"crtc 0 off", "idle", "crtc 0 on"}));
  CHECK(rig.pm->current().engine == 72500);
  rig.env.idle = true;

  // Resume: the defaults again, then the profile.
  CHECK(rig.pm->resume() == PmChangeStatus::Ok);
  l = rig.take();
  CHECK((l == Lines{"voltage 1 1175", "voltage 4 1150", "engine 72500", "memory 100000", "crtc 0 off", "idle", "engine 15700",
                    "memory 30000", "voltage 1 950", "voltage 4 1000", "bandwidth 157000 300000", "crtc 0 on"}));
  CHECK(rig.pm->current().engine == 15700);
}

void profile_failures() {
  {
    // A failed VDDC holds the engine clock back on the way up; the VDDCI still follows.
    Rig rig(kBarts);
    PmSelection sel;
    CHECK(rig.pm->init(sel, rig.table(kBarts), true) == PmInitStatus::Ok);
    rig.env.mask = 0x1;
    CHECK(rig.pm->set_profile(PmProfileChoice::Low) == PmChangeStatus::Ok);
    (void)rig.take();
    rig.atom.fail_run = static_cast<int>(rig.atom.runs.size());   // the next run: the VDDC of the raise
    CHECK(rig.pm->set_profile(PmProfileChoice::High) == PmChangeStatus::EngineFailed);
    CHECK((rig.take() == Lines{"crtc 0 off", "idle", "voltage 4 1150", "bandwidth 157000 300000", "crtc 0 on"}));
    CHECK(rig.pm->current().engine == 15700 && rig.pm->current().memory == 30000 && rig.pm->atom_failures() == 1);
    CHECK(rig.pm->current_vddc() == 950 && rig.pm->current_vddci() == 1150);
    // The next change tries again, the memory clock included.
    CHECK(rig.pm->apply() == PmChangeStatus::Ok);
    CHECK((rig.take() == Lines{"crtc 0 off", "idle", "voltage 1 1175", "engine 72500", "memory 100000", "bandwidth 725000 1000000",
                               "crtc 0 on"}));
  }
  {
    // SetVoltage crev 2: no leakage translation, so the 0xFF01 modes keep the flag and are never programmed; millivolts go in mode 0.
    Rig rig(kCayman, 2);
    PmSelection sel;
    CHECK(rig.pm->init(sel, rig.table(kCayman), true) == PmInitStatus::Ok);
    CHECK((rig.take() == Lines{"voltage 4 1150", "engine 72500", "memory 100000"}));
    rig.env.mask = 0x1;
    CHECK(rig.pm->set_profile(PmProfileChoice::Low) == PmChangeStatus::Ok);
    (void)rig.take();
    CHECK(rig.pm->set_profile(PmProfileChoice::High) == PmChangeStatus::Ok);
    CHECK((rig.take() == Lines{"crtc 0 off", "idle", "voltage 4 1150", "engine 72500", "memory 100000", "bandwidth 725000 1000000",
                               "crtc 0 on"}));
    for (const FakeAmdRadeonAtom::Run& r : rig.atom.of(kSetVoltage)) CHECK(FakeAmdRadeonAtom::u8(r, 1) == 0);
  }
  {
    // SetVoltage crev 1 takes an index, not millivolts: the default VDDCI fails (counted; the VDDC is a flag) and the rest goes on.
    Rig rig(kBarts, 1);
    PmSelection sel;
    CHECK(rig.pm->init(sel, rig.table(kBarts), true) == PmInitStatus::DefaultsFailed && rig.pm->ready());
    CHECK(rig.atom.of(kSetVoltage).empty() && rig.pm->atom_failures() == 1 && rig.atom.of(kSetEngineClock).size() == 1);
  }
  {
    // No engine clock table: the defaults fail, and so does a change of the engine clock.
    Rig rig(kBarts);
    rig.atom.tables.erase(kSetEngineClock);
    PmSelection sel;
    CHECK(rig.pm->init(sel, rig.table(kBarts), true) == PmInitStatus::DefaultsFailed);
    rig.env.mask = 0x1;
    CHECK(rig.pm->set_profile(PmProfileChoice::Low) == PmChangeStatus::EngineFailed);
    CHECK(rig.pm->current().engine == 72500 && rig.atom.of(kSetMemoryClock).size() == 1);
  }
  {
    // A table with no state: no profiles, nothing runs, every call is a no-op.
    Rig rig(kCypress);
    PowerStateTable empty;
    PmSelection sel;
    CHECK(rig.pm->init(sel, empty, false) == PmInitStatus::NoProfiles && !rig.pm->ready());
    CHECK(rig.pm->set_profile(PmProfileChoice::High) == PmChangeStatus::Unchanged && rig.atom.runs.empty());
    CHECK(rig.pm->resume() == PmChangeStatus::Unchanged && rig.atom.runs.empty());
  }
}

void profile_cypress_and_igp() {
  {
    // Cypress: no MC firmware, so nothing is programmed at init (the post set the defaults) and the multi-head memory rule is off: the
    // r600 table with four states gives the low multi-head profile idx1 (P(1), state 3) at mode 0.
    Rig rig(kCypress);
    PmSelection sel;
    PowerStateTable table = rig.table(kCypress);
    CHECK(rig.pm->init(sel, table, false) == PmInitStatus::Ok);
    Lines l = rig.take();
    CHECK((l == Lines{"level 1175", "level 1175", "level 1175", "level 1175"}));
    CHECK(rig.pm->current().engine == 72500);
    rig.env.mask = 0x3;
    CHECK(rig.pm->set_profile(PmProfileChoice::Low) == PmChangeStatus::Ok);
    const hardware::amd_radeon::PmClockState c = rig.pm->current();
    CHECK(c.state == 3 && c.mode == 0 && c.engine == 50000 && c.memory == 90000);
    l = rig.take();
    CHECK((l == Lines{"crtc 0 off", "crtc 1 off", "idle", "engine 50000", "memory 90000", "voltage 1 1050", "voltage 4 1100",
                      "bandwidth 500000 900000", "crtc 0 on", "crtc 1 on"}));
  }
  {
    // Sumo: the engine clock only, never a memory clock or a voltage.
    Rig rig(kSumo);
    PmSelection sel;
    sel.dpm = DpmImplementation::Sumo;
    PowerStateTable table = rig.table(kSumo, true);
    CHECK(rig.pm->init(sel, table, false) == PmInitStatus::Ok);
    CHECK(rig.take().empty());
    for (PmProfileChoice choice : {PmProfileChoice::Low, PmProfileChoice::High, PmProfileChoice::Mid, PmProfileChoice::Auto}) {
      const PmChangeStatus status = rig.pm->set_profile(choice);
      CHECK(status == PmChangeStatus::Ok || status == PmChangeStatus::Unchanged);
      const hardware::amd_radeon::PmClockState c = rig.pm->current();
      CHECK(c.engine == table.states[c.state].modes[c.mode].sclk_10khz && c.memory == 100000);
    }
    CHECK(rig.atom.of(kSetMemoryClock).empty() && rig.atom.of(kSetVoltage).empty() && !rig.atom.of(kSetEngineClock).empty());
  }
  {
    // On battery the auto profile is the mid one.
    Rig rig(kCypress);
    PmSelection sel;
    CHECK(rig.pm->init(sel, rig.table(kCypress), false) == PmInitStatus::Ok);
    CHECK(rig.pm->set_power_source(false) == PmChangeStatus::Unchanged);   // the default profile does not look at the source
    (void)rig.pm->set_profile(PmProfileChoice::Auto);
    CHECK(rig.pm->profile_index() == PmProfileIndex::MidSh);
    (void)rig.pm->set_power_source(true);
    CHECK(rig.pm->profile_index() == PmProfileIndex::HighSh);
  }
}

// Several threads changing the profile, the power source and applying at once: every change runs whole under the lock, so the clocks
// the BIOS was last told are the ones current() reports, and they belong to the state and mode current() names.
void threads() {
  Rig rig(kBarts);
  rig.env.mask = 0x1;   // the logging hooks run only inside the PM lock, so they need no lock of their own
  PmSelection sel;
  PowerStateTable table = rig.table(kBarts);
  CHECK(rig.pm->init(sel, table, true) == PmInitStatus::Ok);
  std::vector<std::thread> workers;
  for (uint32_t t = 0; t < 4; ++t) {
    workers.emplace_back([&rig, t] {
      const PmProfileChoice choices[] = {PmProfileChoice::Low, PmProfileChoice::Mid, PmProfileChoice::High, PmProfileChoice::Auto};
      for (uint32_t i = 0; i < 200; ++i) {
        if (t == 3) {
          (void)rig.pm->set_power_source((i & 1) != 0);
        } else {
          (void)rig.pm->set_profile(choices[(i + t) % 4]);
        }
        (void)rig.pm->current();
      }
    });
  }
  for (std::thread& w : workers) w.join();
  CHECK(rig.pm->set_profile(PmProfileChoice::High) == PmChangeStatus::Ok || rig.pm->current().mode == 1);
  const hardware::amd_radeon::PmClockState c = rig.pm->current();
  const std::vector<FakeAmdRadeonAtom::Run> engine = rig.atom.of(kSetEngineClock), memory = rig.atom.of(kSetMemoryClock);
  CHECK(!engine.empty() && FakeAmdRadeonAtom::u32(engine.back(), 0) == c.engine && c.engine == 72500);
  CHECK(!memory.empty() && FakeAmdRadeonAtom::u32(memory.back(), 0) == c.memory && c.memory == 100000);
  CHECK(rig.pm->atom_failures() == 0);
}

}  // namespace

int main() {
  selection();
  states_cypress_and_barts();
  states_sumo_and_fallbacks();
  states_untrusted();
  profile_barts();
  profile_failures();
  profile_cypress_and_igp();
  threads();
  if (g_failed) {
    printf("AmdEvergreenPmTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdEvergreenPmTest: all passed\n");
  return 0;
}
