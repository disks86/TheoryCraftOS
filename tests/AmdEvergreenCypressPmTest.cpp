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

// AmdEvergreenCypressPm (docs/Hardware/AMD/EvergreenNorthernIslands.md 7.1 step 8, 15.7, 15.8) on a register model of a Cypress board
// with a made-up BIOS (tests/FakeAmdEvergreenCypressBoard.hpp): what init gathers (FirmwareInfo 2.1 references and boot VDDC, the maximum
// VDDC from SetVoltage, GDDR5 from MC_SEQ_MISC0, the board facts, the boot state), the engine enabled, the state choice against the
// classification rules (UI class, single display, DC, UVD, the 0xFF01 placeholder, the fall-backs), the state change in its order
// (rings idle, watermarks of the new state, display change, the SMC messages), the clocks reported from CURRENT_PROFILE_INDEX,
// disable and resume, every failure of init (chip, image, FirmwareInfo, references, voltage objects, PowerPlay, boot state, enable,
// every allocation), a failing state change, truncation and bit flips of the BIOS, and several threads.
#include <stdint.h>
#include <stdio.h>
#include <atomic>
#include <mutex>
#include <thread>
#include <utility>
#include <vector>
#include "DmaArena.hpp"
#include "FakeAmdEvergreenCypressBoard.hpp"
#include "FakeAmdEvergreenFirmware.hpp"
#include "FakeAmdEvergreenGpu.hpp"
#include "FakeAmdRadeonAtom.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenCypressPm.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonAtomParams.hpp"

using namespace hardware::amd_evergreen;
using drivertest::FakeAmdEvergreenFirmwareFiles;
using drivertest::FakeAmdEvergreenGpu;
namespace cyb = drivertest::evergreen_cypress;
namespace cmd = hardware::amd_radeon::atom::cmd;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint16_t kCypress = 0x6898, kCedar = 0x68E0, kBarts = 0x6738, kTurks = 0x6758, kLombok = 0x6840, kCayman = 0x6718;
constexpr uint8_t kMsgEnableUlv = 0x62, kMsgDisableUlv = 0x63;
// The state indices of cyb::kStates as read_power_states keeps them (every state has a usable mode).
constexpr uint32_t kBoot = 0, kBalancedSingle = 1, kBalanced = 2, kBattery = 3, kPerformance = 4, kUvd = 5;

AmdEvergreenChip chip(uint16_t device) {
  AmdEvergreenChip out;
  CHECK(AmdEvergreenChip::identify(device, &out));
  return out;
}

class Env final : public IAmdEvergreenCypressPmEnvironment {
 public:
  bool wait_rings_idle() override {
    std::lock_guard<std::mutex> g(mutex);
    ++idle_waits;
    return idle;
  }
  uint32_t active_crtc_mask() override {
    std::lock_guard<std::mutex> g(mutex);
    return crtcs;
  }
  void dpm_bandwidth_update(const WatermarkClocks& high, const WatermarkClocks& low) override {
    std::lock_guard<std::mutex> g(mutex);
    updates.push_back({high, low});
  }
  uint32_t vblank_time_us() override {
    std::lock_guard<std::mutex> g(mutex);
    return vblank_us;
  }
  void set_crtcs(uint32_t mask) {
    std::lock_guard<std::mutex> g(mutex);
    crtcs = mask;
  }
  std::mutex mutex;
  bool idle = true;
  uint32_t crtcs = 1;
  uint32_t vblank_us = 0xFFFFFFFFu;
  uint32_t idle_waits = 0;
  std::vector<std::pair<WatermarkClocks, WatermarkClocks>> updates;
};

// One board: the register model with the DPM model on it, the firmware with the SMC table locations, the ATOM runner, the BIOS and
// its power states.
struct Board {
  explicit Board(uint16_t device = kCypress, const cyb::BiosOptions& options = cyb::BiosOptions())
      : c(chip(device)), gpu(c), model(gpu.mmio, c.smc_sram_bytes()), files(c), firmware(arena), bios(cyb::cypress_bios(options)) {
    cyb::smc_table_locations(files, c);
    auto source = files.source();
    CHECK(firmware.load(source, c) == FirmwareError::None);
    cyb::answer_cypress_atom(atom, gpu.mmio);
    read_states();
  }
  void read_states() {
    hardware::amd_atom::AmdAtomImage image;
    table = PowerStateTable();
    if (image.open(ConstByteView(bios.data(), bios.size())) != hardware::amd_atom::AtomError::None) return;
    PowerDefaults defaults;
    defaults.sclk_10khz = cyb::kDefaultSclk;
    defaults.mclk_10khz = cyb::kDefaultMclk;
    (void)read_power_states(image, c, defaults, &table);
  }
  CyPmStatus init(AmdEvergreenCypressPm& pm) { return pm.init(ConstByteView(bios.data(), bios.size()), table, firmware); }

  AmdEvergreenChip c;
  FakeAmdEvergreenGpu gpu;
  cyb::CypressDpmModel model;
  FakeAmdEvergreenFirmwareFiles files;
  drivertest::DmaArena arena{32ull << 20};
  AmdEvergreenFirmware firmware;
  drivertest::FakeAmdRadeonAtom atom;
  Env env;
  std::vector<uint8_t> bios;
  PowerStateTable table;
};

// ---------------------------------------------------------------------------------------------------------------------------------

void pick_rules() {
  Board b;
  const PowerStateTable& t = b.table;
  CHECK(t.source == PowerTableSource::PowerPlay && t.count == 7 && t.default_state == kBoot);
  CHECK(t.states[kUvd].vclk_10khz == 53300 && t.states[kUvd].dclk_10khz == 40000);
  CyPickInput in;
  in.max_vddc_mv = cyb::kMaxVddc;
  uint32_t index = 99;
  // Balanced: the single-display state with one CRTC (or none), the other balanced state with two.
  in.active_crtcs = 1;
  CHECK(cy_pick_state(t, in, &index) && index == kBalancedSingle);
  in.active_crtcs = 0;
  CHECK(cy_pick_state(t, in, &index) && index == kBalancedSingle);
  in.active_crtcs = 0x5;
  CHECK(cy_pick_state(t, in, &index) && index == kBalanced);
  // Battery and performance.
  in.active_crtcs = 1;
  in.user = CyUserState::Battery;
  CHECK(cy_pick_state(t, in, &index) && index == kBattery);
  in.user = CyUserState::Performance;
  CHECK(cy_pick_state(t, in, &index) && index == kPerformance);
  // On battery the performance state is not allowed: balanced is next for performance.
  in.on_ac = false;
  CHECK(cy_pick_state(t, in, &index) && index == kBalancedSingle);
  in.on_ac = true;
  // Without a maximum VDDC the performance state's 0xFF01 level cannot be set: the next class.
  in.max_vddc_mv = 0;
  CHECK(cy_pick_state(t, in, &index) && index == kBalancedSingle);
  in.max_vddc_mv = cyb::kMaxVddc;
  // UVD: the UVD state, whatever the user's class; the ACPI and UVD states are never UI states.
  in.uvd_active = true;
  CHECK(cy_pick_state(t, in, &index) && index == kUvd);
  in.uvd_active = false;
  in.user = CyUserState::Balanced;
  {
    // Only a boot state and an ACPI state: the default state.
    PowerStateTable small = t;
    small.count = 1;
    small.states[1] = t.states[6];
    small.count = 2;
    CHECK(cy_pick_state(small, in, &index) && index == kBoot);
    // A table whose UVD class is missing: UVD active falls back to the user's class.
    in.uvd_active = true;
    CHECK(cy_pick_state(small, in, &index) && index == kBoot);
    in.uvd_active = false;
    // The default state does not convert: nothing to run.
    small.states[0].modes[0].vddc = 0xFF02;
    CHECK(!cy_pick_state(small, in, &index));
    // The HD class is a UVD state too.
    small = t;
    small.states[kUvd].classification = static_cast<uint16_t>(power_state::kClassUiBalanced | power_state::kClassHd);
    in.uvd_active = true;
    CHECK(cy_pick_state(small, in, &index) && index == kUvd);
    small.states[kUvd].classification = static_cast<uint16_t>(power_state::kClassUiBalanced | power_state::kClassSd);
    CHECK(cy_pick_state(small, in, &index) && index == kUvd);
    in.uvd_active = false;
    // A balanced state classed THERMAL is not a UI state.
    small.states[kBalancedSingle].classification |= power_state::kClassThermal;
    CHECK(cy_pick_state(small, in, &index) && index == kBalanced);
  }
  for (uint32_t s = 0; s <= static_cast<uint32_t>(CyPmStatus::Unchanged); ++s) CHECK(cy_pm_status_name(static_cast<CyPmStatus>(s)) != nullptr);
}

void max_vddc_query() {
  {
    drivertest::FakeAmdRadeonAtom atom;   // no SetVoltage
    CHECK(cy_query_max_vddc(atom) == 0);
  }
  {
    drivertest::FakeAmdRadeonAtom atom;   // crev 2: SET_VOLTAGE_GET_MAX_VOLTAGE in the type byte
    atom.table(cmd::kSetVoltage, 1, 2);
    atom.answer = [](uint32_t, hardware::amd_radeon::AtomArgs& args, std::vector<uint8_t>&) {
      if (args.get8(0) == 6 && args.get8(1) == 0 && args.get16(2) == 0) args.put16(2, 1200);
    };
    CHECK(cy_query_max_vddc(atom) == 1200 && atom.runs.size() == 1);
  }
  {
    drivertest::FakeAmdRadeonAtom atom;   // crev 3: ATOM_GET_VOLTAGE_LEVEL of VDDC, id 0xFF01
    atom.table(cmd::kSetVoltage, 1, 3);
    atom.answer = [](uint32_t, hardware::amd_radeon::AtomArgs& args, std::vector<uint8_t>&) {
      if (args.get8(0) == 1 && args.get8(1) == 6 && args.get16(2) == 0xFF01) args.put16(2, 1175);
    };
    CHECK(cy_query_max_vddc(atom) == 1175);
    atom.answer = [](uint32_t, hardware::amd_radeon::AtomArgs& args, std::vector<uint8_t>&) { args.put16(2, 0xFF03); };
    CHECK(cy_query_max_vddc(atom) == 0);   // still a flag: unknown
    atom.fail_run = static_cast<int>(atom.runs.size());
    CHECK(cy_query_max_vddc(atom) == 0);
  }
  {
    drivertest::FakeAmdRadeonAtom atom;   // crev 1 has no query
    atom.table(cmd::kSetVoltage, 1, 1);
    CHECK(cy_query_max_vddc(atom) == 0 && atom.runs.empty());
  }
}

void bring_up_and_states() {
  Board b;
  AmdEvergreenCypressPm pm(b.arena, b.gpu.hw, b.atom, b.env);
  CHECK(!pm.enabled() && pm.table() == nullptr);
  CHECK(pm.apply() == CyPmStatus::NotEnabled && pm.late_enable() == CyPmStatus::NotEnabled);
  CHECK(b.init(pm) == CyPmStatus::Ok && pm.enabled() && pm.dpm_status() == CyDpmStatus::Ok);
  // What init gathered.
  const CyBoard board = pm.board();
  CHECK(board.spll_reference_10khz == cyb::kReference && board.mpll_reference_10khz == cyb::kReference);
  CHECK(board.vddc_control && board.vddc.count == 4 && board.vddci_control && board.vddci.count == 2);
  CHECK(board.memory_info && board.memory_type == 0x50 && board.mclk_range_count == 3 && board.acpi_vddc == 900);
  CHECK(pm.max_vddc() == cyb::kMaxVddc && board.max_vddc == cyb::kMaxVddc);
  CHECK(pm.engine() != nullptr && pm.engine()->gddr5() && pm.table() != nullptr && pm.table()->count == 7);
  // The boot state: the FirmwareInfo clocks and boot VDDC in every level.
  CyState boot = pm.current_levels();
  for (const CyLevel& l : boot.levels) CHECK(l.sclk_10khz == cyb::kDefaultSclk && l.mclk_10khz == cyb::kDefaultMclk && l.vddc == cyb::kBootVddc);
  CHECK(pm.current_state() == kBoot);
  CHECK(b.model.count(cyb::kMsgNoDisplay) == 1 && b.model.count(cyb::kMsgSwitch) == 0);
  uint32_t sclk = 0, mclk = 0;
  b.model.set_level(2);
  pm.current_clocks(&sclk, &mclk);
  CHECK(sclk == cyb::kDefaultSclk && mclk == cyb::kDefaultMclk);

  // Late enable (no internal thermal sensor in this table: nothing to program), then the state choice: one CRTC, balanced.
  CHECK(pm.late_enable() == CyPmStatus::Ok);
  b.model.clear_messages();
  CHECK(pm.apply() == CyPmStatus::Ok && pm.current_state() == kBalancedSingle);
  {
    // The order: rings idle, the watermarks of the new state (its high and low levels), HasDisplay, then the change.
    std::lock_guard<std::mutex> g(b.env.mutex);
    CHECK(b.env.idle_waits == 1 && b.env.updates.size() == 1);
    CHECK(b.env.updates[0].first.sclk_khz == 450000 && b.env.updates[0].first.mclk_khz == 900000);
    CHECK(b.env.updates[0].second.sclk_khz == 157000 && b.env.updates[0].second.mclk_khz == 300000);
  }
  std::vector<uint8_t> m = b.model.messages();
  size_t has_display = m.size(), halt = m.size(), resume = m.size(), sw = m.size();
  for (size_t i = 0; i < m.size(); ++i) {
    if (m[i] == cyb::kMsgHasDisplay && has_display == m.size()) has_display = i;
    if (m[i] == cyb::kMsgHalt && halt == m.size()) halt = i;
    if (m[i] == cyb::kMsgResume) resume = i;
    if (m[i] == cyb::kMsgSwitch) sw = i;
  }
  CHECK(has_display < halt && halt < resume && resume < sw && sw < m.size());
  CyState now = pm.current_levels();
  CHECK(now.levels[0].sclk_10khz == 15700 && now.levels[1].sclk_10khz == 30000 && now.levels[2].sclk_10khz == 45000);
  CHECK(pm.engine()->current().levels[2].mclk_10khz == 90000);
  // The clocks INFO reports are the level CURRENT_PROFILE_INDEX names; an index past 2 reads as the high level.
  b.model.set_level(0);
  pm.current_clocks(&sclk, &mclk);
  CHECK(sclk == 15700 && mclk == 30000);
  b.model.set_level(1);
  pm.current_clocks(&sclk, &mclk);
  CHECK(sclk == 30000 && mclk == 60000);
  b.model.set_level(3);
  pm.current_clocks(&sclk, &mclk);
  CHECK(sclk == 45000 && mclk == 90000);
  WatermarkClocks high, low;
  pm.watermark_clocks(&high, &low);
  CHECK(high.sclk_khz == 450000 && low.mclk_khz == 300000);

  // Nothing changed: nothing sent, no wait.
  b.model.clear_messages();
  CHECK(pm.apply() == CyPmStatus::Unchanged && b.model.messages().empty());
  // A second CRTC: the other balanced state, and the display change (still HasDisplay).
  b.env.set_crtcs(0x3);
  CHECK(pm.apply() == CyPmStatus::Ok && pm.current_state() == kBalanced && b.model.count(cyb::kMsgHasDisplay) == 1);
  // Only the display changes (two other CRTCs): the display message and the watermarks, no state change and no ring wait.
  b.model.clear_messages();
  uint32_t waits = 0;
  {
    std::lock_guard<std::mutex> g(b.env.mutex);
    waits = b.env.idle_waits;
  }
  b.env.set_crtcs(0x6);
  CHECK(pm.apply() == CyPmStatus::Ok && pm.current_state() == kBalanced);
  CHECK(b.model.count(cyb::kMsgHasDisplay) == 1 && b.model.count(cyb::kMsgHalt) == 0);
  {
    std::lock_guard<std::mutex> g(b.env.mutex);
    CHECK(b.env.idle_waits == waits);
  }
  // No CRTC: NoDisplay, and the single-display balanced state again.
  b.env.set_crtcs(0);
  b.model.clear_messages();
  CHECK(pm.apply() == CyPmStatus::Ok && pm.current_state() == kBalancedSingle && b.model.count(cyb::kMsgNoDisplay) == 1);
  b.env.set_crtcs(1);
  CHECK(pm.apply() == CyPmStatus::Ok);
  // The user's class, the power source, UVD.
  CHECK(pm.set_user_state(CyUserState::Performance) == CyPmStatus::Ok && pm.current_state() == kPerformance);
  CHECK(pm.current_levels().levels[2].vddc == cyb::kMaxVddc && pm.current_levels().levels[2].sclk_10khz == 85000);
  CHECK(pm.set_power_source(false) == CyPmStatus::Ok && pm.current_state() == kBalancedSingle);
  CHECK(pm.set_power_source(true) == CyPmStatus::Ok && pm.current_state() == kPerformance);
  CHECK(pm.set_uvd_active(true) == CyPmStatus::Ok && pm.current_state() == kUvd && pm.engine()->current().vclk_10khz == 53300);
  CHECK(pm.set_uvd_active(false) == CyPmStatus::Ok && pm.current_state() == kPerformance && pm.engine()->current().vclk_10khz == 0);
  CHECK(pm.set_user_state(CyUserState::Battery) == CyPmStatus::Ok && pm.current_state() == kBattery);
  // The rings do not go idle: the change waits, nothing is sent.
  {
    std::lock_guard<std::mutex> g(b.env.mutex);
    b.env.idle = false;
  }
  b.model.clear_messages();
  CHECK(pm.set_user_state(CyUserState::Performance) == CyPmStatus::RingsBusy && pm.current_state() == kBattery && b.model.messages().empty());
  {
    std::lock_guard<std::mutex> g(b.env.mutex);
    b.env.idle = true;
  }
  CHECK(pm.apply() == CyPmStatus::Ok && pm.current_state() == kPerformance);

  // Disable (suspend, stop): the boot state is current; nothing more is changed until enabled again.
  pm.disable();
  CHECK(!pm.enabled() && pm.current_state() == kBoot && pm.apply() == CyPmStatus::NotEnabled);
  pm.current_clocks(&sclk, &mclk);
  CHECK(sclk == cyb::kDefaultSclk && mclk == cyb::kDefaultMclk);
  pm.disable();   // twice: nothing
  // Resume: enabled again with the boot state, the display announced again at the next choice.
  b.model.clear_messages();
  CHECK(pm.resume(b.firmware) == CyPmStatus::Ok && pm.enabled() && pm.current_state() == kBoot);
  CHECK(pm.late_enable() == CyPmStatus::Ok && pm.apply() == CyPmStatus::Ok && pm.current_state() == kPerformance);
  CHECK(b.model.count(cyb::kMsgHasDisplay) == 1);
  // Resume while enabled: disabled first, then enabled.
  CHECK(pm.resume(b.firmware) == CyPmStatus::Ok && pm.enabled() && pm.current_state() == kBoot);
  CHECK(b.model.sram.bad_accesses() == 0);
}

void init_failures() {
  {
    Board b(kCayman);   // Cayman has its own DPM (15.7.2)
    AmdEvergreenCypressPm pm(b.arena, b.gpu.hw, b.atom, b.env);
    CHECK(b.init(pm) == CyPmStatus::NotCypress && !pm.enabled());
  }
  {
    Board b;
    b.bios.assign(256, 0x5A);
    AmdEvergreenCypressPm pm(b.arena, b.gpu.hw, b.atom, b.env);
    CHECK(b.init(pm) == CyPmStatus::NoImage);
    CHECK(pm.resume(b.firmware) == CyPmStatus::NotEnabled);
  }
  {
    cyb::BiosOptions o;
    o.firmware_info = false;
    Board b(kCypress, o);
    AmdEvergreenCypressPm pm(b.arena, b.gpu.hw, b.atom, b.env);
    CHECK(b.init(pm) == CyPmStatus::NoFirmwareInfo);
  }
  {
    cyb::BiosOptions o;
    o.firmware_info_frev = 1;   // FirmwareInfo 1.1 has no memory reference
    Board b(kCypress, o);
    AmdEvergreenCypressPm pm(b.arena, b.gpu.hw, b.atom, b.env);
    CHECK(b.init(pm) == CyPmStatus::NoFirmwareInfo);
  }
  {
    cyb::BiosOptions o;
    o.memory_reference = 0;
    Board b(kCypress, o);
    AmdEvergreenCypressPm pm(b.arena, b.gpu.hw, b.atom, b.env);
    CHECK(b.init(pm) == CyPmStatus::NoReference);
  }
  {
    cyb::BiosOptions o;
    o.broken_voltage_object = true;
    Board b(kCypress, o);
    AmdEvergreenCypressPm pm(b.arena, b.gpu.hw, b.atom, b.env);
    CHECK(b.init(pm) == CyPmStatus::BadBoard);
  }
  {
    cyb::BiosOptions o;
    o.powerplay = false;   // the single default state of FirmwareInfo is no PowerPlay table for the DPM
    Board b(kCypress, o);
    CHECK(b.table.source == PowerTableSource::FirmwareDefault);
    AmdEvergreenCypressPm pm(b.arena, b.gpu.hw, b.atom, b.env);
    CHECK(b.init(pm) == CyPmStatus::BadBoard);
  }
  {
    Board b;
    b.table.states[kBoot].modes[0].vddc = 0xFF02;   // a virtual id SetVoltage does not resolve
    AmdEvergreenCypressPm pm(b.arena, b.gpu.hw, b.atom, b.env);
    CHECK(b.init(pm) == CyPmStatus::NoBootState);
  }
  {
    // No SetVoltage: no maximum VDDC; the boot state still converts (it has no placeholder), the performance state does not.
    Board b;
    b.atom.tables.erase(cmd::kSetVoltage);
    AmdEvergreenCypressPm pm(b.arena, b.gpu.hw, b.atom, b.env);
    CHECK(b.init(pm) == CyPmStatus::Ok && pm.max_vddc() == 0);
    CHECK(pm.set_user_state(CyUserState::Performance) == CyPmStatus::Ok && pm.current_state() == kBalancedSingle);
  }
  {
    // The SMC refuses NoDisplay: the enable fails, the SMC is back in reset, nothing stays enabled.
    Board b;
    b.model.set_refuse(cyb::kMsgNoDisplay, true);
    AmdEvergreenCypressPm pm(b.arena, b.gpu.hw, b.atom, b.env);
    CHECK(b.init(pm) == CyPmStatus::EnableFailed && !pm.enabled() && pm.dpm_status() == CyDpmStatus::SmcFailed);
    // And at resume.
    b.model.set_refuse(cyb::kMsgNoDisplay, false);
    CHECK(pm.resume(b.firmware) == CyPmStatus::Ok && pm.enabled());
    pm.disable();
    b.model.set_refuse(cyb::kMsgNoDisplay, true);
    CHECK(pm.resume(b.firmware) == CyPmStatus::EnableFailed && !pm.enabled());
  }
  {
    // The SMC refuses Halt: the state change fails and the running state stays.
    Board b;
    AmdEvergreenCypressPm pm(b.arena, b.gpu.hw, b.atom, b.env);
    CHECK(b.init(pm) == CyPmStatus::Ok);
    b.model.set_refuse(cyb::kMsgHalt, true);
    CHECK(pm.apply() == CyPmStatus::StateFailed && pm.dpm_status() == CyDpmStatus::SmcFailed && pm.current_state() == kBoot);
    b.model.set_refuse(cyb::kMsgHalt, false);
    CHECK(pm.apply() == CyPmStatus::Ok && pm.current_state() == kBalancedSingle);
    // HasDisplay refused: the display change fails.
    b.model.set_refuse(cyb::kMsgHasDisplay, true);
    b.env.set_crtcs(0x3);
    CHECK(pm.apply() == CyPmStatus::StateFailed && pm.current_state() == kBalancedSingle);
  }
  {
    // Every allocation failure: an error, nothing enabled, nothing leaked.
    bool reached = false;
    for (uint32_t n = 0; n < 64 && !reached; ++n) {
      Board b;
      const uint64_t heap = b.arena.live_heap_allocations();
      {
        AmdEvergreenCypressPm pm(b.arena, b.gpu.hw, b.atom, b.env);
        b.arena.fail_after(n);
        const CyPmStatus s = b.init(pm);
        b.arena.fail_after(~0u);
        CHECK(s == CyPmStatus::Ok || s == CyPmStatus::NoMemory);
        CHECK((s == CyPmStatus::Ok) == pm.enabled());
        reached = s == CyPmStatus::Ok;
      }
      CHECK(b.arena.live_heap_allocations() == heap);
    }
    CHECK(reached);
  }
}

// Cedar has the Cedar clock-gating values but the same DPM: it comes up too.
void other_chip() {
  Board b(kCedar);
  AmdEvergreenCypressPm pm(b.arena, b.gpu.hw, b.atom, b.env);
  CHECK(b.init(pm) == CyPmStatus::Ok && pm.late_enable() == CyPmStatus::Ok && pm.apply() == CyPmStatus::Ok);
  CHECK(pm.current_state() == kBalancedSingle);
}

// BTC (15.7.1): Turks with the BTC BIOS: what init gathers (the ULV level, the VBIOS MC table, the dependency tables, the AC and DC
// limits, the display-clock table), the adjust rules applied to each state choice (memory-clock switching with two CRTCs or a short
// vertical blank, the DC clamp and DC compatibility), ULV entered in the switch, the failures (a dependency table too long, no VRAM_Info
// 2.1, no ULV state).
cyb::BiosOptions btc_options() {
  cyb::BiosOptions o;
  o.btc = true;
  return o;
}

void btc_controller() {
  {
    Board b(kTurks, btc_options());
    AmdEvergreenCypressPm pm(b.arena, b.gpu.hw, b.atom, b.env);
    CHECK(b.init(pm) == CyPmStatus::Ok && pm.enabled() && pm.engine()->btc());
    const CyBtcBoard bb = pm.btc_board();
    CHECK(bb.ulv && bb.ulv_level.sclk_10khz == 15700 && bb.ulv_level.mclk_10khz == 30000 && bb.ulv_level.vddc == 900 && bb.ulv_level.vddci == 1000);
    CHECK(bb.vbios_mc != nullptr && bb.vbios_mc->range_count == 3 && bb.vbios_mc->register_count == 3);
    CHECK(bb.stutter_threshold_10khz == 0 && !pm.board().lombok);   // not a Lombok board
    CHECK(pm.engine()->dynamic_ac_timing() && pm.engine()->btc_mc_status() == BtcMcStatus::Ok);
    const AmdEvergreenCypressPm::BtcTables t = pm.btc_tables();
    CHECK(t.vddc_on_sclk.count == 3 && t.vddc_on_sclk.entries[2].clock_10khz == 90000 && t.vddc_on_sclk.entries[2].mv == 1150);
    CHECK(t.vddci_on_mclk.count == 2 && t.vddc_on_mclk.count == 1 && t.vddc_on_dispclk.count == 4);
    CHECK(t.dc_limits && t.dc.sclk_10khz == 50000 && t.dc.mclk_10khz == 80000 && t.dc.vddc == 1050 && t.dc.vddci == 1000);
    CHECK(t.ac.sclk_10khz == 90000 && t.ac.mclk_10khz == 125000 && t.ac.vddc == cyb::kMaxVddc && t.ac.vddci == 1100);
    // One CRTC with a long vertical blank: switching allowed; the balanced single-display state's low level is the ULV level's memory
    // clock and VDDCI: ULV enabled after the switch.
    CHECK(pm.late_enable() == CyPmStatus::Ok);
    b.env.vblank_us = 1000;
    b.model.clear_messages();
    CHECK(pm.apply() == CyPmStatus::Ok && pm.current_state() == kBalancedSingle && pm.last_adjust().mclk_switching);
    std::vector<uint8_t> m = b.model.messages();
    CHECK(m.size() >= 2 && m[0] == cyb::kMsgHasDisplay && m[1] == kMsgDisableUlv && m.back() == kMsgEnableUlv && pm.engine()->ulv_enabled());
    // The adjust rules ran: level 2 of the state (45000/90000 at 1050/1000) gets VDDC from the engine-clock table (1050 at 60000 is
    // the entry at or above 45000) and VDDCI from the memory-clock table (1100 for 90000).
    CyState cur = pm.current_levels();
    CHECK(cur.levels[2].sclk_10khz == 45000 && cur.levels[2].vddc == 1050 && cur.levels[2].vddci == 1100);
    // A short vertical blank (GDDR5: under 450 us): memory-clock switching off, every level at the high memory clock; no ULV.
    b.env.vblank_us = 300;
    b.model.clear_messages();
    CHECK(pm.apply() == CyPmStatus::Ok && !pm.last_adjust().mclk_switching);
    cur = pm.current_levels();
    for (const CyLevel& l : cur.levels) CHECK(l.mclk_10khz == 90000);
    m = b.model.messages();
    CHECK(!m.empty() && m.back() != kMsgEnableUlv && !pm.engine()->ulv_enabled());
    // Nothing changed: unchanged.
    CHECK(pm.apply() == CyPmStatus::Unchanged);
    // Two CRTCs: switching off as well.
    b.env.vblank_us = 1000;
    b.env.set_crtcs(0x3);
    CHECK(pm.apply() == CyPmStatus::Ok && !pm.last_adjust().mclk_switching);
    // Performance on battery: the DC clamp (50000 / 80000, 1050 mV).
    b.env.set_crtcs(0x1);
    CHECK(pm.set_user_state(CyUserState::Performance) == CyPmStatus::Ok && pm.current_state() == kPerformance);
    CHECK(pm.set_power_source(false) == CyPmStatus::Ok);   // performance is not allowed on DC: balanced, clamped
    cur = pm.current_levels();
    for (const CyLevel& l : cur.levels) CHECK(l.sclk_10khz <= 50000 && l.mclk_10khz <= 80000 && l.vddc <= 1050);
    CHECK(pm.last_adjust().dc_compatible);
    // Disable and resume: ULV and the BTC set-up again.
    pm.disable();
    CHECK(!pm.enabled() && pm.resume(b.firmware) == CyPmStatus::Ok && pm.enabled() && pm.engine()->btc());
    CHECK(b.model.sram.bad_accesses() == 0);
  }
  {  // A Lombok board: stutter on.
    Board b(kLombok, btc_options());
    AmdEvergreenCypressPm pm(b.arena, b.gpu.hw, b.atom, b.env);
    CHECK(b.init(pm) == CyPmStatus::Ok && pm.btc_board().stutter_threshold_10khz == 30000 && pm.board().lombok);
  }
  {  // A dependency table longer than the rules keep: refused.
    cyb::BiosOptions o = btc_options();
    o.btc_vddc_on_sclk_entries = 33;
    Board b(kTurks, o);
    AmdEvergreenCypressPm pm(b.arena, b.gpu.hw, b.atom, b.env);
    CHECK(b.init(pm) == CyPmStatus::BadBoard && !pm.enabled());
  }
  {  // No VRAM_Info 2.1 and no ULV state: no dynamic AC timing, no ULV.
    cyb::BiosOptions o = btc_options();
    o.btc_mc_table = false;
    o.btc_ulv = false;
    Board b(kBarts, o);
    AmdEvergreenCypressPm pm(b.arena, b.gpu.hw, b.atom, b.env);
    CHECK(b.init(pm) == CyPmStatus::Ok && !pm.btc_board().ulv && pm.btc_board().vbios_mc == nullptr);
    CHECK(!pm.engine()->dynamic_ac_timing() && pm.engine()->btc_mc_status() == BtcMcStatus::NoRanges);
    CHECK(pm.late_enable() == CyPmStatus::Ok && pm.apply() == CyPmStatus::Ok && b.model.count(kMsgEnableUlv) == 0);
  }
  {  // The BTC BIOS cut and flipped: a status every time.
    const std::vector<uint8_t> good = cyb::cypress_bios(btc_options());
    for (size_t at = 0; at < good.size(); at += 29) {
      Board b(kTurks, btc_options());
      b.bios = good;
      b.bios[at] ^= static_cast<uint8_t>(1u << (at % 8));
      b.read_states();
      AmdEvergreenCypressPm pm(b.arena, b.gpu.hw, b.atom, b.env);
      if (b.init(pm) == CyPmStatus::Ok) {
        const CyPmStatus a = pm.apply();
        CHECK(a == CyPmStatus::Ok || a == CyPmStatus::Unchanged || a == CyPmStatus::StateFailed);
      }
      CHECK(b.model.sram.bad_accesses() == 0);
    }
    for (size_t cut = 0; cut < good.size(); cut += 97) {
      Board b(kTurks, btc_options());
      b.bios.assign(good.begin(), good.begin() + static_cast<long>(cut));
      b.read_states();
      AmdEvergreenCypressPm pm(b.arena, b.gpu.hw, b.atom, b.env);
      const CyPmStatus s = b.init(pm);
      CHECK(s != CyPmStatus::Ok || pm.enabled());
    }
  }
}

// Truncations and bit flips of the BIOS: init ends with a status every time, and an enabled DPM always has a convertible state.
void untrusted_bios() {
  const std::vector<uint8_t> good = cyb::cypress_bios();
  for (size_t cut = 0; cut < good.size(); cut += 61) {
    Board b;
    b.bios.assign(good.begin(), good.begin() + static_cast<long>(cut));
    b.read_states();
    AmdEvergreenCypressPm pm(b.arena, b.gpu.hw, b.atom, b.env);
    const CyPmStatus s = b.init(pm);
    CHECK(s != CyPmStatus::Ok || pm.enabled());
    if (s == CyPmStatus::Ok) CHECK(pm.apply() != CyPmStatus::NoBootState);
  }
  for (size_t at = 0; at < good.size(); at += 23) {
    Board b;
    b.bios = good;
    b.bios[at] ^= static_cast<uint8_t>(1u << (at % 8));
    b.read_states();
    AmdEvergreenCypressPm pm(b.arena, b.gpu.hw, b.atom, b.env);
    const CyPmStatus s = b.init(pm);
    if (s == CyPmStatus::Ok) {
      const CyPmStatus a = pm.apply();
      CHECK(a == CyPmStatus::Ok || a == CyPmStatus::Unchanged || a == CyPmStatus::StateFailed);
    }
    CHECK(b.model.sram.bad_accesses() == 0);
  }
}

// Several threads: state choices, user and power-source changes, clock reads and display changes under the one lock.
void threads() {
  Board b;
  AmdEvergreenCypressPm pm(b.arena, b.gpu.hw, b.atom, b.env);
  CHECK(b.init(pm) == CyPmStatus::Ok);
  std::atomic<int> bad{0};
  std::vector<std::thread> workers;
  for (int t = 0; t < 4; ++t) {
    workers.emplace_back([&, t] {
      for (int i = 0; i < 8; ++i) {
        CyPmStatus s = CyPmStatus::Ok;
        switch ((t + i) % 5) {
          case 0: s = pm.apply(); break;
          case 1: s = pm.set_user_state(static_cast<CyUserState>(i % 3)); break;
          case 2: s = pm.set_power_source((i & 1) != 0); break;
          case 3: b.env.set_crtcs(1u << (i % 3)); s = pm.apply(); break;
          default: {
            uint32_t sclk = 0, mclk = 0;
            pm.current_clocks(&sclk, &mclk);
            if (sclk == 0 || mclk == 0) bad.fetch_add(1);
          }
        }
        if (s != CyPmStatus::Ok && s != CyPmStatus::Unchanged) bad.fetch_add(1);
      }
    });
  }
  for (std::thread& w : workers) w.join();
  CHECK(bad.load() == 0 && pm.enabled() && b.model.sram.bad_accesses() == 0);
}

}  // namespace

int main() {
  pick_rules();
  max_vddc_query();
  bring_up_and_states();
  init_failures();
  other_chip();
  btc_controller();
  untrusted_bios();
  threads();
  if (g_failed == 0) printf("AmdEvergreenCypressPmTest: all passed\n");
  return g_failed == 0 ? 0 : 1;
}
