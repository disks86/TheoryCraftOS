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

// Host test of the whole bring-up of a GFX6 / GFX7 GPU (docs/Hardware/AMD/SouthernSeaIslands.md sections 7.1, 14, 15.7, 18) on the board
// model of tests/FakeAmdSiBoard.hpp: AmdSiDevice::start() from identification to the indirect-buffer tests, which wait for their fences
// through the IH and the MSI; the SRBM read-error self-test of 18.6; polling when there is no line; VM faults and many entries from several
// threads through the deferred work; suspend and resume (15.7); and a start failing at every allocation and at each hardware step, with
// everything undone (memory, line, MSI, bus mastering, engines off).
//
// Built twice: with host threads (the deferred work has its thread; waits block on the fence timelines) and, with AMDSI_DEVICE_PUMP, with
// the kernel stubs (no thread: every wait processes the IH itself).
#include <stdio.h>
#include <string.h>
#include <atomic>
#include <chrono>
#include <functional>
#include <thread>
#include <vector>
#include "FakeAmdSiBoard.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiSmcLayouts.hpp"

using namespace hardware;
using namespace hardware::amd_si;
using amdsitest::FakeAmdSiBoard;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)
#define CHECK_STATUS(device, text) do { if (strcmp((device).status(), (text)) != 0) { printf("FAILED line %d: status \"%s\", expected \"%s\"\n", __LINE__, (device).status(), (text)); ++g_failed; } } while (0)

namespace {

#if defined(AMDSI_DEVICE_PUMP)
constexpr bool kThreaded = false;
#else
constexpr bool kThreaded = true;
#endif

struct Card {
  Chip chip;
  uint16_t device;
  const char* name;
};
constexpr Card kHainan{Chip::Hainan, 0x6660, "Hainan"};     // GFX6, no display engine, two copy engines, three CP rings
constexpr Card kBonaire{Chip::Bonaire, 0x6650, "Bonaire"};  // GFX7 discrete, DCE 8.2, MEC and doorbells
constexpr Card kKaveri{Chip::Kaveri, 0x1304, "Kaveri"};     // GFX7 APU: video memory in system memory, no MC microcode

DeviceOptions options_for(FakeAmdSiBoard& board) {
  DeviceOptions o;
  o.msi_destination = Optional<uint64_t>(0);
  if (has_display(board.info)) o.display = &board.display;
  o.engine.ih_ring_bytes = 16 * 1024;
  o.engine.gfx_ring_bytes = 64 * 1024;
  o.engine.aux_ring_bytes = 16 * 1024;
  o.engine.dma_ring_bytes = 16 * 1024;
  o.engine.compute_ring_bytes = 16 * 1024;
  o.engine.gart_bytes = 64ull << 20;
  o.engine.reserved_vram_bytes = 4ull << 20;
  return o;
}

void prepare(FakeAmdSiBoard& board) {
  board.use_firmware(true);
  if (board.info.apu) board.gpu.bar.poke(0x2068, amdsitest::kBoardVramBase >> 22);   // MC_VM_FB_OFFSET: the carve-out (9.7)
}

// Everything the device took is back and the card is as quiet as the firmware left it.
void check_released(FakeAmdSiBoard& board, int line) {
  const int before = g_failed;
  CHECK_EQ(board.arena.live_device_allocations(), 0);
  CHECK_EQ(board.arena.live_heap_allocations(), 0);
  CHECK_EQ(board.lines.total_attached(), 0);
  CHECK(!board.pci.msi_enabled());
  CHECK_EQ(board.pci.command() & 0x7, 0x3);   // bus mastering off again, decoding as it was
  CHECK(!board.ih_enabled());
  if (g_failed != before) printf("  (released check from line %d)\n", line);
}

void wait_until(const std::function<bool()>& done, AmdSiDevice& device) {
  for (int i = 0; i < 2000 && !done(); ++i) {
    if (!kThreaded && device.engines()) (void)device.engines()->process_interrupts();
    std::this_thread::sleep_for(std::chrono::microseconds(500));
  }
}

void test_bring_up(const Card& card) {
  FakeAmdSiBoard board(card.chip, card.device);
  prepare(board);
  {
    AmdSiDevice device(board.context);
    device.set_options(options_for(board));
    const bool started = device.start();
    CHECK(started);
    if (!started) printf("  %s: %s\n", card.name, device.status());
    CHECK_STATUS(device, "running");
    CHECK(device.probe() != nullptr);
    AmdSiEngines* engines = device.engines();
    CHECK(engines != nullptr);
    if (engines) {
      const EngineReport& r = engines->report();
      CHECK(engines->interrupts_threaded() == kThreaded);   // threaded: the waits block on the timelines the work thread signals
      CHECK(r.interrupt_test_run);
      CHECK(r.interrupt_test_passed);
      CHECK(r.cp_rings.ok);
      CHECK(r.dma.ok);
      const uint32_t cp_rings = board.gfx7 ? 1 : 3;
      for (uint32_t i = 0; i < cp_rings; ++i) CHECK(r.ib_test[i] == RingTestStatus::Passed);
      for (const RingTestStatus s : r.dma_ib_test) CHECK(s == RingTestStatus::Passed);
      if (board.gfx7) for (const RingTestStatus s : r.compute_ring_test) CHECK(s == RingTestStatus::Passed);
      if (!board.info.apu) CHECK(r.mc.status == McLoadStatus::AlreadyRunning);
      CHECK(r.gart_bytes == 64ull << 20);
      CHECK(engines->srbm_read_errors() >= 1);
      // The fences of every IB test arrived through the IH: one CP EOP interrupt and one DMA trap at least per ring.
      CHECK(board.eop_interrupts.load() >= static_cast<int>(cp_rings));
      CHECK(board.dma.traps[0] >= 1);
      CHECK(board.dma.traps[1] >= 1);
      CHECK(engines->interrupt_entries() >= cp_rings + 2 + 1);
      // 15.1 / 15.2: the radeon flags, gated in the RLC's step with no time-out; HDP light sleep on, its clock gating not disabled.
      CHECK_EQ(r.gating.clock, gating_features(card.chip, GatingDriver::Radeon).clock);
      CHECK_EQ(r.gating.power, gating_features(card.chip, GatingDriver::Radeon).power);
      CHECK(engines->gating().report().clock_gating_on);
      CHECK_EQ(engines->gating().report().gui_idle_timeouts, 0);
      CHECK_EQ(engines->gating().report().serdes_timeouts, 0);
      CHECK_EQ(board.gpu.bar.peek(0x2F50) & 1, 1);
      CHECK_EQ(board.gpu.bar.peek(0x2C00) & (1u << 23), 0);
      CHECK_EQ(board.gpu.bar.peek(0xC1E4) & 1, 1);   // CP light sleep
    }
    // The line: an MSI to APIC 0 with the vector the platform handed out, attached.
    CHECK(device.interrupt_attached());
    CHECK(board.pci.msi_enabled());
    CHECK_EQ(board.pci.msi_address(), 0xFEE00000ull);
    CHECK_EQ(board.pci.msi_data(), 0x40);
    CHECK_EQ(board.lines.attached(1000), 1);
    CHECK(board.messages.load() > 0);
    CHECK(board.bus_master());
    CHECK(board.ih_enabled());
    CHECK(board.vm_enabled());
    CHECK(!board.cp_halted());
    if (has_display(board.info)) {
      CHECK_EQ(board.display.stops, 1);
      CHECK_EQ(board.display.resumes, 1);
      CHECK_EQ(board.display.vga_off, 1);
      CHECK(board.display.masks >= 1);
    }
    CHECK(board.cp_faults.load() == 0);
    CHECK(board.mec_faults.load() == 0);
    CHECK_EQ(board.dma.faults, 0);
    CHECK_EQ(board.vram.violations, 0);
    CHECK(strstr(device.name(), board.gfx7 ? "(Sea Islands)" : "(Southern Islands)") != nullptr);
    device.stop();
    CHECK_STATUS(device, "stopped");
    CHECK(board.cp_halted());
    CHECK(!board.vm_enabled());
    CHECK_EQ(board.gpu.bar.peek(0xC300), 0);   // RLC_CNTL: stopped
    // Gating torn down after the RLC stop.
    CHECK_EQ(board.gpu.bar.peek(0x2F50) & 1, 0);
    CHECK_EQ(board.gpu.bar.peek(0x2C00) & (1u << 23), 1u << 23);
    CHECK_EQ(board.gpu.bar.peek(0xC1E4) & 1, 0);
    check_released(board, __LINE__);
  }
  check_released(board, __LINE__);
}

// No line (the platform refuses, or the card has no MSI): the same bring-up, every wait processing the IH itself.
void test_polling(bool refuse_line) {
  FakeAmdSiBoard board(Chip::Hainan, 0x6660);
  prepare(board);
  if (refuse_line) board.lines.refuse_attach = true;
  else board.pci.msi = false;
  AmdSiDevice device(board.context);
  device.set_options(options_for(board));
  CHECK(device.start());
  CHECK(!device.interrupt_attached());
  CHECK(!board.pci.msi_enabled());
  CHECK_EQ(board.messages.load(), 0);
  AmdSiEngines* engines = device.engines();
  CHECK(engines && engines->report().interrupt_test_passed);
  CHECK(engines && engines->report().ib_test[2] == RingTestStatus::Passed);
  device.stop();
  check_released(board, __LINE__);
}

// options.interrupts off: polled even where a line exists.
void test_interrupts_off() {
  FakeAmdSiBoard board(Chip::Hainan, 0x6660);
  prepare(board);
  AmdSiDevice device(board.context);
  DeviceOptions o = options_for(board);
  o.interrupts = false;
  device.set_options(o);
  CHECK(device.start());
  CHECK(!device.interrupt_attached());
  CHECK_EQ(board.lines.total_attached(), 0);
  device.stop();
  check_released(board, __LINE__);
}

// What does not start the engines: no firmware source, engines off, a display engine without its stop. Nothing is written.
void test_probe_only() {
  {
    FakeAmdSiBoard board(Chip::Hainan, 0x6660);
    AmdSiDevice device(board.context);   // no firmware source
    CHECK(device.start());
    CHECK_STATUS(device, "identified");
    CHECK(device.engines() == nullptr);
    CHECK(device.probe() != nullptr);
    CHECK_EQ(device.vram_bytes(), 64ull << 20);
    CHECK_EQ(board.gpu.bar.write_count(), 0);
    WatermarkClocks wm;
    wm.high.sclk_khz = 7;
    CHECK(device.watermark_clocks(&wm) == BandwidthClockStatus::ZeroClock);   // a probe knows no clocks; nothing is written
    CHECK_EQ(wm.high.sclk_khz, 7u);
    CHECK(device.suspend());
    CHECK(device.resume());
    CHECK_STATUS(device, "identified");
    device.stop();
    check_released(board, __LINE__);
  }
  {
    FakeAmdSiBoard board(Chip::Hainan, 0x6660);
    prepare(board);
    AmdSiDevice device(board.context);
    DeviceOptions o = options_for(board);
    o.engines = false;
    device.set_options(o);
    CHECK(device.start());
    CHECK_STATUS(device, "identified");
    CHECK_EQ(board.gpu.bar.write_count(), 0);
  }
  {
    FakeAmdSiBoard board(Chip::Bonaire, 0x6650);
    prepare(board);
    AmdSiDevice device(board.context);
    DeviceOptions o = options_for(board);
    // No stop from the caller: the device's own AmdSiDisplay (DCE 8.2 over the DisplayCore map) takes the display half of 7.4 step 3.
    o.display = nullptr;
    device.set_options(o);
    CHECK(device.start());
    CHECK_STATUS(device, "running");
    CHECK(device.engines() != nullptr);
    CHECK(device.display_engine() != nullptr);
    CHECK(device.display_engine() && device.display_engine()->ready());
    CHECK(device.display_engine() && device.display_engine()->version() == amd_display::AmdDisplayVersion::Dce80);
    CHECK(device.display_engine() && !device.display_engine()->stopped());   // the MC programming resumed it
    // 12.2: the audio endpoints come with the display engine, every one written off at start; suspend and resume clear the holders.
    CHECK(device.audio() != nullptr);
    CHECK(device.audio() && device.audio()->endpoint_count() == 7);
    CHECK(!board.gpu.bar.writes_to(0x5E00).empty());
    CHECK(device.audio() && device.audio()->attach(0) == AudioStatus::Ok);
    CHECK(device.audio() && device.audio()->endpoint_of(0) == 0);
    CHECK(device.suspend());
    CHECK(device.audio() && device.audio()->endpoint_of(0) == AmdSiAudio::kNone);
    CHECK(device.resume());
    CHECK_STATUS(device, "running");
    CHECK(device.audio() && device.audio()->attach(2) == AudioStatus::Ok);
    device.stop();
    CHECK(device.display_engine() == nullptr);
    CHECK(device.audio() == nullptr);
    check_released(board, __LINE__);
  }
  {
    // A caller's stop: the device builds none.
    FakeAmdSiBoard board(Chip::Bonaire, 0x6650);
    prepare(board);
    AmdSiDevice device(board.context);
    device.set_options(options_for(board));
    CHECK(device.start());
    CHECK(device.display_engine() == nullptr);
    CHECK(device.audio() == nullptr);
    device.stop();
  }
}

// Refusals before anything is written: missing firmware (the first offer, before the file system is mounted), a card that is not posted.
void test_refusals() {
  {
    FakeAmdSiBoard board(Chip::Hainan, 0x6660);
    board.files = amdsitest::FirmwareFiles();
    board.firmware_source = board.files.source();
    board.use_firmware(true);
    AmdSiDevice device(board.context);
    device.set_options(options_for(board));
    CHECK(!device.start());
    CHECK_STATUS(device, "not found: amdgpu/hainan_pfp.bin");
    CHECK_EQ(board.gpu.bar.write_count(), 0);
    check_released(board, __LINE__);
    // The files appear (the file system was mounted): the next offer starts.
    FakeAmdSiBoard full(Chip::Hainan, 0x6660);
    board.files = full.files;
    board.firmware_source = board.files.source();
    CHECK(device.start());
    CHECK_STATUS(device, "running");
    device.stop();
    check_released(board, __LINE__);
  }
  {
    // No source gives a video BIOS: refused (amdgpu: "Unable to locate a BIOS ROM"), posted or not.
    FakeAmdSiBoard board(Chip::Hainan, 0x6660);
    prepare(board);
    board.gpu.rom.clear();
    AmdSiDevice device(board.context);
    device.set_options(options_for(board));
    CHECK(!device.start());
    CHECK_STATUS(device, "no video BIOS image");
    CHECK(device.vbios() == nullptr);
    check_released(board, __LINE__);
  }
  {
    // The image has no FirmwareInfo: no reference clock, refused.
    FakeAmdSiBoard board(Chip::Hainan, 0x6660);
    prepare(board);
    amdsitest::VbiosSpec spec;
    spec.firmware_info = false;
    board.gpu.rom = amdsitest::build_vbios(spec);
    AmdSiDevice device(board.context);
    device.set_options(options_for(board));
    CHECK(!device.start());
    CHECK_STATUS(device, "video BIOS has no usable FirmwareInfo");
    check_released(board, __LINE__);
  }
  {
    // A card that is not posted and whose ASIC_Init fails (the table is missing): refused with the run's error.
    FakeAmdSiBoard board(Chip::Hainan, 0x6660);
    prepare(board);
    board.gpu.bar.poke(0x5428, 0);
    amdsitest::VbiosSpec spec;
    spec.asic_init = false;
    board.gpu.rom = amdsitest::build_vbios(spec);
    AmdSiDevice device(board.context);
    device.set_options(options_for(board));
    CHECK(!device.start());
    CHECK_STATUS(device, "ASIC_Init failed: table not present");
    check_released(board, __LINE__);
  }
  {
    // ASIC_Init runs but leaves CONFIG_MEMSIZE at 0: still not posted.
    FakeAmdSiBoard board(Chip::Hainan, 0x6660);
    prepare(board);
    board.gpu.bar.poke(0x5428, 0);
    amdsitest::VbiosSpec spec;   // memsize_mib 0: the table does not set it
    board.gpu.rom = amdsitest::build_vbios(spec);
    AmdSiDevice device(board.context);
    device.set_options(options_for(board));
    CHECK(!device.start());
    CHECK_STATUS(device, "not posted after ASIC_Init");
    check_released(board, __LINE__);
  }
  {
    // The register window reads all ones: the card fell off the bus.
    FakeAmdSiBoard board(Chip::Hainan, 0x6660);
    prepare(board);
    board.gpu.bar.set_dead(true);
    AmdSiDevice device(board.context);
    device.set_options(options_for(board));
    CHECK(!device.start());
    CHECK_STATUS(device, "not answering");
    check_released(board, __LINE__);
  }
}

// Every allocation of the start failing in turn: the start fails, and everything is undone; then it starts.
// 7.1 steps 1-2 on a card the system firmware did not post: the video BIOS from the ROM port (discrete) or the carve-out (APU), ASIC_Init
// with the boot clocks of FirmwareInfo, the facts read again, then section 7.
void test_post_at_start(const Card& card) {
  FakeAmdSiBoard board(card.chip, card.device);
  prepare(board);
  board.gpu.bar.poke(0x5428, 0);   // CONFIG_MEMSIZE 0 and no CRTC: ASIC_Init never ran (7.1 step 2)
  {
    AmdSiDevice device(board.context);
    device.set_options(options_for(board));
    const bool started = device.start();
    CHECK(started);
    if (!started) printf("  %s: %s\n", card.name, device.status());
    CHECK_STATUS(device, "running");
    CHECK(device.facts().post == PostAction::Post);
    CHECK(device.facts().posted_by_driver);
    CHECK_EQ(board.gpu.bar.peek(0x5428), board.vram_bytes >> 20);
    CHECK_EQ(device.facts().vram_bytes, board.vram_bytes);
    CHECK_EQ(board.gpu.bar.peek(amdsitest::kVbiosSclkEcho * 4), 80000);    // PS[0]: the boot engine clock
    CHECK_EQ(board.gpu.bar.peek(amdsitest::kVbiosMclkEcho * 4), 120000);   // PS[1]: the boot memory clock
    AmdSiVbios* vbios = device.vbios();
    CHECK(vbios != nullptr);
    if (vbios) {
      CHECK(vbios->facts().source == (board.info.apu ? amd_atom::AtomSource::VramBar : amd_atom::AtomSource::RomPort));
      CHECK_EQ(vbios->facts().reference_10khz, 2700);
      CHECK_EQ(vbios->facts().reference_khz(), 27000);
      CHECK_EQ(vbios->facts().firmware_revision, 0x0F0012AB);
      CHECK(vbios->interpreter() != nullptr);
    }
    device.stop();
    CHECK(device.vbios() == nullptr);
  }
  check_released(board, __LINE__);
  // A posted card: the video BIOS is read all the same (the VRAM copy is tried first and refused: garbage there), no ASIC_Init.
  FakeAmdSiBoard posted(card.chip, card.device);
  prepare(posted);
  {
    AmdSiDevice device(posted.context);
    device.set_options(options_for(posted));
    CHECK(device.start());
    CHECK(device.facts().post == PostAction::None);
    CHECK(!device.facts().posted_by_driver);
    CHECK_EQ(posted.gpu.bar.peek(amdsitest::kVbiosSclkEcho * 4), 0);
    CHECK(device.vbios() != nullptr);
    if (device.vbios() && !posted.info.apu) CHECK(device.vbios()->fetch_result().rejected >= 1);
  }
  check_released(posted, __LINE__);
}

// 15.6 step 4: a discrete GFX7 card whose SMC a previous driver left running is reset before init (the configuration reset: PowerPlay is not
// active this early, so BACO is not "supported"), then posted.
void test_reset_before_init() {
  FakeAmdSiBoard board(Chip::Bonaire, 0x6650);
  prepare(board);
  board.gpu.smc_poke(0x80000370, 0x20100);   // SMC_PC_C at the firmware entry, SMC clock on
  {
    AmdSiDevice device(board.context);
    device.set_options(options_for(board));
    const bool started = device.start();
    CHECK(started);
    if (!started) printf("  reset before init: %s\n", device.status());
    CHECK(device.facts().post == PostAction::ResetAndPost);
    CHECK(device.facts().boot_reset == FullResetMethod::PciConfig);
    CHECK(device.facts().posted_by_driver);
    CHECK_EQ(board.pci.read32({}, 0x7C), 0x39D5E86B);   // the configuration reset was written
  }
  check_released(board, __LINE__);
}

void test_allocation_failures(const Card& card) {
  FakeAmdSiBoard board(card.chip, card.device);
  prepare(board);
  AmdSiDevice device(board.context);
  device.set_options(options_for(board));
  bool started = false;
  uint32_t n = 0;
  for (; n < 400 && !started; ++n) {
    board.arena.fail_after(n);
    started = device.start();
    board.arena.clear_failures();
    if (!started) {
      // (The firmware source cannot tell a file it could not read into memory from a missing one: "not found"; nor can a video BIOS source
      // whose copy could not be allocated: "no video BIOS image".)
      const bool memory = strncmp(device.status(), "out of memory", 13) == 0 || strncmp(device.status(), "not found: ", 11) == 0 ||
                          strcmp(device.status(), "no video BIOS image") == 0 || strcmp(device.status(), "CP ring test failed") == 0 ||
                          strcmp(device.status(), "DMA ring test failed") == 0 || strcmp(device.status(), "CP IB test failed") == 0 ||
                          strcmp(device.status(), "DMA IB test failed") == 0 || strcmp(device.status(), "compute queue test failed") == 0 ||
                          strcmp(device.status(), "RLC start failed") == 0;
      if (!memory) printf("  %s allocation %u: status \"%s\"\n", card.name, n, device.status());
      CHECK(memory);
      check_released(board, __LINE__);
      if (g_failed > 20) return;
    }
  }
  CHECK(started);
  CHECK(n > 10);
  if (started) {
    AmdSiEngines* engines = device.engines();
    CHECK(engines && engines->report().interrupt_test_passed);
  }
  device.stop();
  check_released(board, __LINE__);
}

// One hardware step failing at a time.
void test_step_failures(const Card& card) {
  struct Case {
    const char* status;
    void (*arm)(FakeAmdSiBoard&);
    bool gfx7_only;
  };
  const Case cases[] = {
      {"memory controller busy", [](FakeAmdSiBoard& b) { b.gpu.bar.poke(0xE50, 0x1F00); }, false},
      {"CP ring test failed", [](FakeAmdSiBoard& b) { b.cp_stalled = true; }, false},
      {"CP ring test failed", [](FakeAmdSiBoard& b) { b.cp_drop_scratch = true; }, false},
      {"CP IB test failed", [](FakeAmdSiBoard& b) { b.cp_drop_fence = true; }, false},
      {"DMA ring test failed", [](FakeAmdSiBoard& b) { b.dma.stalled = true; }, false},
      {"compute queue test failed", [](FakeAmdSiBoard& b) { b.mec_stalled = true; }, true},
      // The IH delivers nothing: the fences of the IB tests never arrive (a test passes only through its interrupt).
      {"CP IB test failed", [](FakeAmdSiBoard& b) { b.drop_interrupts = true; }, false},
      {"memory controller not answering", [](FakeAmdSiBoard& b) { b.gpu.bar.define(0x28C8).script({1, 0xFFFFFFFF}); }, false},
  };
  for (const Case& c : cases) {
    if (c.gfx7_only && chip_info(card.chip).generation != Generation::Gfx7) continue;
    if (strcmp(c.status, "memory controller not answering") == 0 && chip_info(card.chip).apu) continue;
    FakeAmdSiBoard board(card.chip, card.device);
    prepare(board);
    c.arm(board);
    AmdSiDevice device(board.context);
    device.set_options(options_for(board));
    CHECK(!device.start());
    if (strcmp(device.status(), c.status) != 0) printf("FAILED %s: status \"%s\", expected \"%s\"\n", card.name, device.status(), c.status), ++g_failed;
    CHECK(board.cp_halted());
    check_released(board, __LINE__);
  }
  // A display engine that will not stop: nothing of the MC is touched and the start fails.
  if (has_display(chip_info(card.chip))) {
    FakeAmdSiBoard board(card.chip, card.device);
    prepare(board);
    board.display.refuse = true;
    AmdSiDevice device(board.context);
    device.set_options(options_for(board));
    CHECK(!device.start());
    CHECK_STATUS(device, "display could not be stopped");
    check_released(board, __LINE__);
  }
}

// 15.7: suspend stops every engine and gives the memory back; resume runs the bring-up again (the IB tests pass again).
void test_suspend_resume(const Card& card) {
  FakeAmdSiBoard board(card.chip, card.device);
  prepare(board);
  AmdSiDevice device(board.context);
  device.set_options(options_for(board));
  CHECK(device.start());
  const int eops = board.eop_interrupts.load();
  CHECK(device.suspend());
  CHECK_STATUS(device, "suspended");
  CHECK(device.engines() == nullptr);
  CHECK(!board.ih_enabled());
  CHECK(board.cp_halted());
  CHECK(!board.vm_enabled());
  CHECK(!board.bus_master());
  CHECK_EQ(board.arena.live_device_allocations(), 0);
  CHECK_EQ(board.lines.attached(1000), 1);   // the line stays (the message goes nowhere while the IH is off)
  CHECK(device.resume());
  CHECK_STATUS(device, "running");
  CHECK(device.engines() != nullptr);
  CHECK(board.eop_interrupts.load() > eops);
  CHECK(device.engines() && device.engines()->report().interrupt_test_passed);
  CHECK(!device.facts().posted_by_driver);
  // The card lost its post while suspended: ASIC_Init runs again (15.7) and sets CONFIG_MEMSIZE, then section 7.
  CHECK(device.suspend());
  board.gpu.bar.poke(0x5428, 0);
  CHECK(device.resume());
  CHECK_STATUS(device, "running");
  CHECK(device.facts().posted_by_driver);
  CHECK_EQ(board.gpu.bar.peek(0x5428), board.vram_bytes >> 20);
  // An ASIC_Init that does not post: the resume is refused, and a working one later recovers.
  CHECK(device.suspend());
  board.gpu.bar.poke(0x5428, 0);
  // The image the device fetched at start still runs; CONFIG_MEMSIZE ignoring the write stands for a post that did not take.
  board.gpu.bar.define(0x5428).read_only();
  CHECK(!device.resume());
  CHECK_STATUS(device, "not posted after resume (ASIC_Init failed)");
  board.gpu.bar.define(0x5428).read_only(0);
  CHECK(device.resume());
  CHECK_STATUS(device, "running");
  device.stop();
  check_released(board, __LINE__);
}

// 9.5 / 14.3: a VM fault entry is decoded, counted and acknowledged by the deferred work.
void test_vm_fault() {
  FakeAmdSiBoard board(Chip::Hainan, 0x6660);
  prepare(board);
  AmdSiDevice device(board.context);
  device.set_options(options_for(board));
  CHECK(device.start());
  AmdSiEngines* engines = device.engines();
  if (!engines) return;
  board.gpu.bar.poke(0x14DC, (3u << 12) | (1u << 24) | 4);   // VM_CONTEXT1_PROTECTION_FAULT_STATUS: client, VMID 3 (on GFX6 bits 28:25)
  board.gpu.bar.poke(0x14FC, 0x12345);                       // the page
  const uint64_t acks = board.gpu.bar.writes_to(0x1434).size();
  CHECK(board.post(146, 0x12345, 0));
  wait_until([&] { return engines->vm_faults() == 1; }, device);
  CHECK_EQ(engines->vm_faults(), 1);
  CHECK(board.gpu.bar.writes_to(0x1434).size() > acks);   // VM_CONTEXT1_CNTL2 bit 0: the fault cleared
  device.stop();
  check_released(board, __LINE__);
}

// Entries posted by several threads at once (devices answering from several engines) all reach the handler exactly once.
void test_many_entries() {
  FakeAmdSiBoard board(Chip::Bonaire, 0x6650);
  prepare(board);
  AmdSiDevice device(board.context);
  device.set_options(options_for(board));
  CHECK(device.start());
  AmdSiEngines* engines = device.engines();
  if (!engines) return;
  const uint64_t before = engines->srbm_read_errors();
  constexpr int kThreads = 4, kEach = 150;   // 600 entries: within the 16 KiB ring (1024 entries) even if nobody reads meanwhile
  std::atomic<int> posted{0};
  std::vector<std::thread> threads;
  for (int t = 0; t < kThreads; ++t) {
    threads.emplace_back([&] {
      for (int i = 0; i < kEach; ++i) posted += board.post(96, 0, 0) ? 1 : 0;
    });
  }
  for (std::thread& t : threads) t.join();
  CHECK_EQ(posted.load(), kThreads * kEach);
  wait_until([&] { return engines->srbm_read_errors() == before + kThreads * kEach; }, device);
  CHECK_EQ(engines->srbm_read_errors(), before + kThreads * kEach);
  device.stop();
  check_released(board, __LINE__);
}

// 15.4 on an APU: DPM through the SMU from the video BIOS tables (Dpm.md 6), stopped with the device; without the tables the device runs at
// the firmware's clocks and says why; a discrete card never starts it.
size_t count_message(FakeAmdSiBoard& board, uint32_t message) {
  size_t n = 0;
  for (uint32_t m : board.gpu.messages) n += (m & 0xFFFF) == message;
  return n;
}

void test_kv_dpm() {
  namespace msg = smc::msg;
  {
    FakeAmdSiBoard board(Chip::Kaveri, 0x1304);
    prepare(board);
    amdsitest::VbiosSpec spec;
    spec.memsize_mib = static_cast<uint32_t>(board.vram_bytes >> 20);
    spec.kv_dpm = true;
    board.gpu.rom = amdsitest::build_vbios(spec);
    for (size_t i = 0; i < board.gpu.rom.size(); ++i) board.vram.write(i, 1, board.gpu.rom[i]);
    board.gpu.smc_poke(0x20034, 0x30000);   // the firmware header: DpmTable and SoftRegisters
    board.gpu.smc_poke(0x20030, 0x31000);
    AmdSiDevice device(board.context);
    device.set_options(options_for(board));
    CHECK(device.start());
    CHECK_STATUS(device, "running");
    CHECK(strcmp(device.dpm_status(), "running") == 0);
    if (strcmp(device.dpm_status(), "running") != 0) printf("  dpm: %s\n", device.dpm_status());
    AmdSiKvDpm* dpm = device.kv_dpm();
    CHECK(dpm != nullptr);
    if (dpm) {
      CHECK_EQ(dpm->dpm_table_start(), 0x30000u);
      CHECK(dpm->graphics_level_count() >= 1);
      // 12.1: the watermark clocks from the adjusted state's first and last level, the boot UMA clock (53300) for both, in kHz.
      const KvAdjustedState& st = dpm->current_state();
      WatermarkClocks wm;
      CHECK(device.watermark_clocks(&wm) == BandwidthClockStatus::Ok);
      CHECK(st.level_count >= 1);
      if (st.level_count >= 1) {
        CHECK_EQ(wm.low.sclk_khz, st.levels[0].sclk_10khz * 10u);
        CHECK_EQ(wm.high.sclk_khz, st.levels[st.level_count - 1].sclk_10khz * 10u);
      }
      CHECK_EQ(wm.low.mclk_khz, 533000u);
      CHECK_EQ(wm.high.mclk_khz, 533000u);
    }
    CHECK_EQ(count_message(board, msg::kDPM_Enable), 1u);
    CHECK_EQ(count_message(board, msg::kDPM_Disable), 0u);
    // Suspend stops DPM; resume starts it again.
    CHECK(device.suspend());
    CHECK(device.kv_dpm() == nullptr);
    CHECK_EQ(count_message(board, msg::kDPM_Disable), 1u);
    {
      // While suspended (DPM stopped): the video BIOS's default clocks (80000 / 120000 in 10 kHz) for both watermarks.
      WatermarkClocks wm;
      CHECK(device.watermark_clocks(&wm) == BandwidthClockStatus::Ok);
      CHECK_EQ(wm.high.sclk_khz, 800000u);
      CHECK_EQ(wm.low.sclk_khz, 800000u);
      CHECK_EQ(wm.high.mclk_khz, 1200000u);
      CHECK_EQ(wm.low.mclk_khz, 1200000u);
    }
    CHECK(device.resume());
    CHECK(strcmp(device.dpm_status(), "running") == 0);
    CHECK_EQ(count_message(board, msg::kDPM_Enable), 2u);
    device.stop();
    CHECK_EQ(count_message(board, msg::kDPM_Disable), 2u);
    CHECK(device.kv_dpm() == nullptr);
    check_released(board, __LINE__);
  }
  {
    // The SMU refuses DPM_Enable: DPM is disabled again, the device runs at the firmware's clocks.
    FakeAmdSiBoard board(Chip::Kaveri, 0x1304);
    prepare(board);
    amdsitest::VbiosSpec spec;
    spec.memsize_mib = static_cast<uint32_t>(board.vram_bytes >> 20);
    spec.kv_dpm = true;
    board.gpu.rom = amdsitest::build_vbios(spec);
    for (size_t i = 0; i < board.gpu.rom.size(); ++i) board.vram.write(i, 1, board.gpu.rom[i]);
    board.gpu.smc_poke(0x20034, 0x30000);
    board.gpu.smc_poke(0x20030, 0x31000);
    board.gpu.smc_reply = 0xFF;
    AmdSiDevice device(board.context);
    device.set_options(options_for(board));
    CHECK(device.start());
    CHECK_STATUS(device, "running");
    CHECK(strcmp(device.dpm_status(), kv_dpm_status_name(KvDpmStatus::SmcFailed)) == 0);
    CHECK(device.kv_dpm() == nullptr);
    device.stop();
    check_released(board, __LINE__);
  }
  {
    // The board's own video BIOS has no IntegratedSystemInfo: no DPM, the device runs.
    FakeAmdSiBoard board(Chip::Kaveri, 0x1304);
    prepare(board);
    AmdSiDevice device(board.context);
    device.set_options(options_for(board));
    CHECK(device.start());
    CHECK_STATUS(device, "running");
    CHECK(strcmp(device.dpm_status(), "no IntegratedSystemInfo") == 0);
    CHECK(device.kv_dpm() == nullptr);
    CHECK_EQ(count_message(board, msg::kDPM_Enable), 0u);
    device.stop();
    check_released(board, __LINE__);
  }
  {
    // A discrete card and an APU with options.dpm false: never started.
    FakeAmdSiBoard board(Chip::Bonaire, 0x6650);
    prepare(board);
    AmdSiDevice device(board.context);
    device.set_options(options_for(board));
    CHECK(device.start());
    CHECK(strcmp(device.dpm_status(), "not implemented on discrete parts (firmware clocks)") == 0);
    {
      // No DPM: both watermarks at the current clocks, the video BIOS's defaults.
      const VbiosFacts facts = device.vbios() ? device.vbios()->facts() : VbiosFacts();
      WatermarkClocks wm;
      const BandwidthClockStatus s = device.watermark_clocks(&wm);
      if (facts.default_sclk_10khz != 0 && facts.default_mclk_10khz != 0) {
        CHECK(s == BandwidthClockStatus::Ok);
        CHECK_EQ(wm.high.sclk_khz, facts.default_sclk_10khz * 10u);
        CHECK_EQ(wm.low.sclk_khz, facts.default_sclk_10khz * 10u);
        CHECK_EQ(wm.high.mclk_khz, facts.default_mclk_10khz * 10u);
        CHECK_EQ(wm.low.mclk_khz, facts.default_mclk_10khz * 10u);
      } else {
        CHECK(s == BandwidthClockStatus::ZeroClock);
      }
    }
    device.stop();
    FakeAmdSiBoard apu(Chip::Kaveri, 0x1304);
    prepare(apu);
    AmdSiDevice off(apu.context);
    DeviceOptions o = options_for(apu);
    o.dpm = false;
    off.set_options(o);
    CHECK(off.start());
    CHECK(strcmp(off.dpm_status(), "off") == 0);
    CHECK_EQ(count_message(apu, msg::kDPM_Enable), 0u);
    off.stop();
    check_released(apu, __LINE__);
  }
}

}  // namespace

int main() {
  for (const Card& card : {kHainan, kBonaire, kKaveri}) test_bring_up(card);
  test_polling(true);
  test_polling(false);
  test_interrupts_off();
  test_probe_only();
  test_refusals();
  for (const Card& card : {kHainan, kBonaire, kKaveri}) test_post_at_start(card);
  test_reset_before_init();
  for (const Card& card : {kHainan, kBonaire}) test_allocation_failures(card);
  for (const Card& card : {kHainan, kBonaire, kKaveri}) test_step_failures(card);
  test_suspend_resume(kHainan);
  test_suspend_resume(kBonaire);
  test_vm_fault();
  test_many_entries();
  test_kv_dpm();
  if (g_failed) {
    printf("AmdSiDeviceTest%s: %d failed\n", kThreaded ? "" : " (pump)", g_failed);
    return 1;
  }
  printf("AmdSiDeviceTest%s: all passed\n", kThreaded ? "" : " (pump)");
  return 0;
}
