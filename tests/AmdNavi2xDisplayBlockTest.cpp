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

// The display block of the GFX10.3 bring-up (AmdNavi2xDisplayBlock, Navi2x.md 7.1 step 4, 12, 15.7) on the DCN 3.0 board of
// FakeAmdNavi2xDisplay.hpp with a VRAM model behind IFwMemory: software init (the PSP's DMCUB file, the DMCUB buffer and the watermark
// table in VRAM with their sizes and alignment), hardware init (the engine's start over those buffers: the MC addresses the SMU is
// given, the PSP version in SCRATCH15, the HDP flush before the PMFW reads the table), suspend and resume, the teardown, every failure
// path (each leaves no interrupt or pin on, the DMCUB in reset and, after software fini, no VRAM held), and the block's place in
// AmdgpuCore's sequencer: hardware init after the SMU, suspended before every other block and resumed after all of them (15.7 step 2).
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <atomic>
#include <map>
#include <string>
#include <thread>
#include <vector>
#include "FakeAmdNavi2xDisplay.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreBringUp.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xDisplayBlock.hpp"

using namespace hardware;
using namespace hardware::amd_navi2x;
using namespace navi2xdisplaytest;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint64_t kVramBase = 0x0000'0080'0000'0000ull;
constexpr uint64_t kVramBytes = 8ull << 20;

// VRAM handed out by IFwMemory: 4 KiB granules from one host block, the CPU view and the MC address naming the same bytes.
class FakeVram final : public IFwMemory {
 public:
  FakeVram() : memory_(static_cast<uint8_t*>(aligned_alloc(4096, kVramBytes))) {}
  ~FakeVram() { free(memory_); }
  FakeVram(const FakeVram&) = delete;
  FakeVram& operator=(const FakeVram&) = delete;
  void hdp_flush() override { flushes.fetch_add(1, std::memory_order_relaxed); }
  void hdp_invalidate() override {}
  bool allocate(uint64_t bytes, uint64_t alignment, amd_fw::Placement placement, amd_fw::GpuBuffer* out) override {
    ++allocations;
    requests.push_back(Request{bytes, alignment, placement});
    if (fail_at != 0 && allocations == fail_at) return false;
    if (placement != amd_fw::Placement::Vram || alignment == 0 || alignment > 4096 || bytes == 0) {
      ++bad_requests;
      return false;
    }
    const uint64_t rounded = (bytes + 4095) & ~uint64_t{4095};
    if (rounded > kVramBytes - next_) return false;
    for (uint64_t i = 0; i < rounded; ++i) memory_[next_ + i] = 0xA5;
    out->cpu = ByteView(memory_ + next_, bytes);
    out->gpu_address = kVramBase + next_;
    out->vram_physical = next_;
    out->cookie = next_;
    out->in_vram = true;
    live_[next_] = rounded;
    next_ += rounded;
    return true;
  }
  void release(amd_fw::GpuBuffer& buffer) override {
    if (live_.erase(buffer.cookie) != 1) ++bad_releases;
    buffer = amd_fw::GpuBuffer();
  }
  uint64_t vram_bytes() const override { return kVramBytes; }
  size_t live() const { return live_.size(); }

  struct Request {
    uint64_t bytes, alignment;
    amd_fw::Placement placement;
  };
  std::vector<Request> requests;
  uint32_t allocations = 0, fail_at = 0, bad_requests = 0, bad_releases = 0;
  std::atomic<uint32_t> flushes{0};

 private:
  uint8_t* memory_;
  uint64_t next_ = 0;
  std::map<uint64_t, uint64_t> live_;
};

// The PSP block's side: the DMCUB file it read and its sOS version.
class FakePlatform final : public IDisplayPlatform {
 public:
  ConstByteView dmcub_file() const override { return file; }
  uint32_t psp_version() const override { return version; }
  ConstByteView file;
  uint32_t version = kPspVersion;
};

struct Board {
  Rig rig;
  FakeVram vram;
  FakePlatform platform;
  AmdNavi2xDisplayEngine engine{rig.mmio, rig.time, rig.identity, rig.vbios};
  uint32_t flushes_at_transfer = 0;   // the HDP flushes counted when the PMFW was told to read the table
  uint32_t transfers = 0;

  Board() {
    platform.file = ConstByteView(rig.dmcub_file.data(), rig.dmcub_file.size());
    auto answer = rig.smu.answer;
    rig.smu.answer = [this, answer](const FakeAmdDisplaySmu::Message& m) {
      if (m.id == 0x08) {   // TransferTableDram2Smu
        flushes_at_transfer = vram.flushes.load();
        ++transfers;
      }
      return answer(m);
    };
  }
  DisplayBlockConfig config() const {
    DisplayBlockConfig c;
    c.crystal_khz = 100'000;
    c.dentist_vco_khz = 3'600'000;
    c.links = rig.links;
    c.vbios = ConstByteView(rig.vbios_image.data(), rig.vbios_image.size());
    return c;
  }
};

uint16_t u16_at(ConstByteView b, size_t at) { return uint16_t(b[at] | b[at + 1] << 8); }

void test_lifecycle() {
  Board b;
  AmdNavi2xDisplayBlock block(b.engine, b.vram, b.platform, b.config());
  CHECK(block.group() == amd_core::BlockGroup::kDisplay);
  // Software init: the DMCUB buffer sized for the file and the VBIOS, and the watermark table, both in VRAM with a page alignment.
  CHECK(block.sw_init() && block.step() == DisplayBlockStep::kNone);
  uint64_t bytes = 0;
  CHECK(dmub_buffer_bytes(b.platform.file, uint32_t(b.rig.vbios_image.size()), &bytes) && bytes != 0);
  CHECK(b.vram.requests.size() == 2 && b.vram.live() == 2 && b.vram.bad_requests == 0);
  if (b.vram.requests.size() == 2) {
    CHECK(b.vram.requests[0].bytes == bytes && b.vram.requests[0].alignment == kDmubBufferAlignment);
    CHECK(b.vram.requests[1].bytes == kWatermarkTableBytes && b.vram.requests[1].alignment == kWatermarkTableAlignment);
  }
  CHECK(block.dmub_buffer().valid() && block.dmub_buffer().cpu.size() == bytes && (block.dmub_buffer().gpu_address & 0xFF) == 0);
  CHECK(block.watermark_table().valid() && block.watermark_table().gpu_address != 0);
  CHECK(!block.running() && b.rig.smu.seen.empty());   // nothing reaches the hardware in software init
  // A second software init is refused (the buffers are held).
  CHECK(!block.sw_init() && block.step() == DisplayBlockStep::kConfig && b.vram.live() == 2);

  // Hardware init: the engine's start over the block's buffers.
  CHECK(block.hw_init() && block.step() == DisplayBlockStep::kNone && block.running());
  CHECK(block.engine_status() == S::Ok && block.engine_report().failed == DisplayStep::kNone);
  CHECK(b.rig.mmio.peek(b.rig.at(R::DmcubScratch, 15)) == (kPspVersion & 0x001100FF));
  // Step 14: the table's MC address (the VRAM buffer's), read by the PMFW after one HDP flush at least.
  const uint64_t table = block.watermark_table().gpu_address;
  CHECK(b.rig.smu_ids() == std::vector<uint32_t>({0x0B, 0x05, 0x06, 0x08}));
  if (b.rig.smu.seen.size() == 4) {
    CHECK(b.rig.smu.seen[1].args[0] == uint32_t(table >> 32) && b.rig.smu.seen[2].args[0] == uint32_t(table));
  }
  CHECK(b.transfers == 1 && b.flushes_at_transfer >= 1);
  const ConstByteView wm = block.watermark_table().cpu;
  CHECK(u16_at(wm, 48 + 2) == 0xFFFF && u16_at(wm, 48 + 4) == kUclkLevel0Mhz && wm[48 + 9] == uint8_t(WatermarkKind::kClockRange));
  // The DMCUB windows were laid out in the VRAM buffer: the VBIOS copy (window 3) holds the image's bytes somewhere in it.
  bool vbios_copied = false;
  const ConstByteView dmub = block.dmub_buffer().cpu;
  for (size_t at = 0; at + 64 <= dmub.size() && !vbios_copied; at += 256) {
    bool all = true;
    for (size_t i = 0; i < 64 && all; ++i) all = dmub[at + i] == 0x5A;
    vbios_copied = all;
  }
  CHECK(vbios_copied);
  CHECK(block.engine_report().hpd_pins == 0x3);
  // Late init and the gating requests change nothing.
  const size_t writes = b.rig.mmio.writes().size();
  CHECK(block.late_init());
  block.set_clock_gating(true);
  block.set_power_gating(true);
  block.set_power_gating(false);
  block.set_clock_gating(false);
  CHECK(b.rig.mmio.writes().size() == writes);

  // Suspend (S3 and S0ix alike): quiet, the buffers kept for the resume.
  CHECK(block.suspend() && !block.running() && b.engine.suspended() && b.rig.quiet() && b.vram.live() == 2);
  // A second suspend finds the engine stopped.
  CHECK(!block.suspend() && block.step() == DisplayBlockStep::kSuspend);
  // Resume: the start again, the table sent again.
  CHECK(block.resume() && block.running() && b.transfers == 2 && block.engine_report().failed == DisplayStep::kNone);
  // Teardown: the engine stops, then the buffers go back.
  block.hw_fini();
  CHECK(!block.running() && b.rig.quiet() && b.vram.live() == 2);
  block.sw_fini();
  CHECK(b.vram.live() == 0 && b.vram.bad_releases == 0 && !block.dmub_buffer().valid() && !block.watermark_table().valid());
  // Safe to repeat.
  block.hw_fini();
  block.sw_fini();
  CHECK(b.vram.bad_releases == 0);
  // And to run again after the teardown.
  CHECK(block.sw_init() && block.hw_init() && block.running());
  block.hw_fini();
  block.sw_fini();
  CHECK(b.vram.live() == 0 && b.rig.quiet());
}

void test_software_init_failures() {
  {
    // The PSP read no DMCUB file: nothing allocated.
    Board b;
    b.platform.file = ConstByteView();
    AmdNavi2xDisplayBlock block(b.engine, b.vram, b.platform, b.config());
    CHECK(!block.sw_init() && block.step() == DisplayBlockStep::kNoFirmware && b.vram.allocations == 0);
    // Hardware init without the buffers is refused before any register is written.
    const size_t writes = b.rig.mmio.writes().size();
    CHECK(!block.hw_init() && block.step() == DisplayBlockStep::kConfig && b.rig.mmio.writes().size() == writes);
  }
  {
    // A file DisplayCore's parser refuses (cut after its header): nothing allocated.
    Board b;
    std::vector<uint8_t> cut(b.rig.dmcub_file.begin(), b.rig.dmcub_file.begin() + 64);
    b.platform.file = ConstByteView(cut.data(), cut.size());
    AmdNavi2xDisplayBlock block(b.engine, b.vram, b.platform, b.config());
    CHECK(!block.sw_init() && block.step() == DisplayBlockStep::kFirmware && b.vram.allocations == 0);
    // Every truncation of the file and a flipped size word are refused the same way, or accepted with a buffer that holds the layout.
    for (size_t n = 0; n < b.rig.dmcub_file.size(); n += 97) {
      std::vector<uint8_t> part(b.rig.dmcub_file.begin(), b.rig.dmcub_file.begin() + long(n));
      b.platform.file = ConstByteView(part.data(), part.size());
      AmdNavi2xDisplayBlock other(b.engine, b.vram, b.platform, b.config());
      if (other.sw_init()) {
        uint64_t bytes = 0;
        CHECK(dmub_buffer_bytes(b.platform.file, uint32_t(b.rig.vbios_image.size()), &bytes) && other.dmub_buffer().cpu.size() == bytes);
        other.sw_fini();
      } else {
        CHECK(other.step() == DisplayBlockStep::kFirmware || other.step() == DisplayBlockStep::kNoFirmware);
      }
      CHECK(b.vram.live() == 0);
    }
    for (uint32_t bit = 0; bit < 64 * 8; bit += 7) {
      std::vector<uint8_t> flipped = b.rig.dmcub_file;
      flipped[bit / 8] ^= uint8_t(1u << (bit % 8));
      b.platform.file = ConstByteView(flipped.data(), flipped.size());
      AmdNavi2xDisplayBlock other(b.engine, b.vram, b.platform, b.config());
      if (other.sw_init()) other.sw_fini();
      CHECK(b.vram.live() == 0);
    }
  }
  {
    // No crystal, or no VCO: a configuration the engine cannot use.
    Board b;
    DisplayBlockConfig c = b.config();
    c.crystal_khz = 0;
    AmdNavi2xDisplayBlock block(b.engine, b.vram, b.platform, c);
    CHECK(!block.sw_init() && block.step() == DisplayBlockStep::kConfig && b.vram.allocations == 0);
    c = b.config();
    c.dentist_vco_khz = 0;
    AmdNavi2xDisplayBlock block2(b.engine, b.vram, b.platform, c);
    CHECK(!block2.sw_init() && block2.step() == DisplayBlockStep::kConfig && b.vram.allocations == 0);
  }
  // Each allocation failing in turn: nothing held.
  for (uint32_t n = 1; n <= 2; ++n) {
    Board b;
    b.vram.fail_at = n;
    AmdNavi2xDisplayBlock block(b.engine, b.vram, b.platform, b.config());
    CHECK(!block.sw_init() && block.step() == DisplayBlockStep::kOutOfMemory && b.vram.live() == 0 && b.vram.bad_releases == 0);
    CHECK(!block.dmub_buffer().valid() && !block.watermark_table().valid());
  }
}

void test_hardware_failures() {
  {
    // The DMCUB never boots: the start fails at the engine's DMCUB step, the board is quiet, the buffers stay until software fini.
    Board b;
    b.rig.dmub.boot = false;
    AmdNavi2xDisplayBlock block(b.engine, b.vram, b.platform, b.config());
    CHECK(block.sw_init());
    CHECK(!block.hw_init() && block.step() == DisplayBlockStep::kStart && block.engine_report().failed == DisplayStep::kDmub);
    CHECK(!block.running() && b.rig.quiet() && b.vram.live() == 2 && b.rig.smu.seen.empty());
    block.sw_fini();
    CHECK(b.vram.live() == 0);
  }
  {
    // The PMFW refuses the memory-clock query of step 14: the table is never sent.
    Board b;
    b.rig.refuse_dpm = true;
    AmdNavi2xDisplayBlock block(b.engine, b.vram, b.platform, b.config());
    CHECK(block.sw_init());
    CHECK(!block.hw_init() && block.step() == DisplayBlockStep::kStart && block.engine_report().failed == DisplayStep::kBringUp);
    CHECK(b.transfers == 0 && b.rig.quiet());
  }
  {
    // Suspend before a start, and a resume that cannot boot the DMCUB again.
    Board b;
    AmdNavi2xDisplayBlock block(b.engine, b.vram, b.platform, b.config());
    CHECK(block.sw_init());
    CHECK(!block.suspend() && block.step() == DisplayBlockStep::kSuspend && block.engine_status() == S::NotSupported);
    CHECK(block.hw_init() && block.suspend());
    b.rig.dmub.boot = false;
    CHECK(!block.resume() && block.step() == DisplayBlockStep::kResume && block.engine_report().failed == DisplayStep::kDmub);
    CHECK(!block.running() && b.rig.quiet());
    // The next resume, with the DMCUB answering again, starts the display.
    b.rig.dmub.boot = true;
    CHECK(block.resume() && block.running());
  }
  {
    // The destructor tears down whatever ran.
    Board b;
    {
      AmdNavi2xDisplayBlock block(b.engine, b.vram, b.platform, b.config());
      CHECK(block.sw_init() && block.hw_init());
    }
    CHECK(b.vram.live() == 0 && b.rig.quiet() && !b.engine.running());
  }
}

// Recording blocks around the display block in AmdgpuCore's sequencer.
std::vector<std::string> g_events;

class Recorder final : public amd_core::IAmdBlock {
 public:
  Recorder(amd_core::BlockGroup group, const char* name) : group_(group), name_(name) {}
  amd_core::BlockGroup group() const override { return group_; }
  bool sw_init() override { return note("sw"); }
  bool hw_init() override { return note("hw"); }
  bool late_init() override { return note("late"); }
  void set_clock_gating(bool) override {}
  void set_power_gating(bool) override {}
  bool suspend() override { return note("suspend"); }
  bool resume() override { return note("resume"); }
  void hw_fini() override { (void)note("hw_fini"); }
  void sw_fini() override { (void)note("sw_fini"); }

 private:
  bool note(const char* what) {
    g_events.push_back(std::string(name_) + " " + what);
    return true;
  }
  amd_core::BlockGroup group_;
  const char* name_;
};

// The display block, recording its calls too.
class RecordingDisplay final : public amd_core::IAmdBlock {
 public:
  explicit RecordingDisplay(AmdNavi2xDisplayBlock& block) : block_(block) {}
  amd_core::BlockGroup group() const override { return block_.group(); }
  bool sw_init() override { return note("sw", block_.sw_init()); }
  bool hw_init() override { return note("hw", block_.hw_init()); }
  bool late_init() override { return note("late", block_.late_init()); }
  void set_clock_gating(bool enable) override { block_.set_clock_gating(enable); }
  void set_power_gating(bool enable) override { block_.set_power_gating(enable); }
  bool suspend() override { return note("suspend", block_.suspend()); }
  bool resume() override { return note("resume", block_.resume()); }
  void hw_fini() override {
    block_.hw_fini();
    (void)note("hw_fini", true);
  }
  void sw_fini() override {
    block_.sw_fini();
    (void)note("sw_fini", true);
  }

 private:
  bool note(const char* what, bool ok) {
    g_events.push_back(std::string("display ") + what + (ok ? "" : " FAILED"));
    return ok;
  }
  AmdNavi2xDisplayBlock& block_;
};

class NullPlatform final : public amd_core::IBringUpPlatform {
 public:
  bool allocate_mc_scratch_page() override { return true; }
  bool after_gmc_hw_init() override { return true; }
  bool create_ib_pools() override { return true; }
  bool allocate_firmware_buffer() override { return true; }
  bool load_smu_firmware() override { return true; }
  bool finish_init() override { return true; }
  bool record_reset_magic() override { return true; }
  bool restore_partition_mode() override { return true; }
  void undo_gmc_steps() override {}
};

size_t index_of(const std::string& event) {
  for (size_t i = 0; i < g_events.size(); ++i) {
    if (g_events[i] == event) return i;
  }
  return g_events.size();
}

void test_sequencer_order() {
  g_events.clear();
  Board b;
  AmdNavi2xDisplayBlock block(b.engine, b.vram, b.platform, b.config());
  RecordingDisplay display(block);
  Recorder common(amd_core::BlockGroup::kCommon, "common"), smu(amd_core::BlockGroup::kSmu, "smu"),
      gc(amd_core::BlockGroup::kGc, "gc"), vcn(amd_core::BlockGroup::kMm, "vcn");
  // The GFX10.3 order of 7.1 step 4 for these blocks: COMMON, SMU, display, GC, VCN.
  amd_core::IAmdBlock* list[] = {&common, &smu, &display, &gc, &vcn};
  NullPlatform platform;
  amd_core::AmdCoreBringUp up(ArrayView<amd_core::IAmdBlock* const>(list, 5), platform, false, false);
  CHECK(up.init().ok);
  CHECK(index_of("smu hw") < index_of("display hw") && index_of("display hw") < index_of("gc hw"));
  CHECK(block.running() && b.transfers == 1);
  CHECK(up.late_init().ok);
  // Suspend: display first, then the others from the end.
  g_events.clear();
  CHECK(up.suspend().ok && !block.running() && b.rig.quiet());
  CHECK(g_events.size() == 5 && g_events[0] == "display suspend" && g_events[1] == "vcn suspend" && g_events[4] == "common suspend");
  // Resume: display last, after every other block.
  g_events.clear();
  CHECK(up.resume().ok && block.running() && b.transfers == 2);
  CHECK(!g_events.empty() && g_events.back() == "display resume" && index_of("vcn resume") < index_of("display resume"));
  // A display that cannot resume fails the resume at its own block.
  CHECK(up.suspend().ok);
  b.rig.dmub.boot = false;
  const amd_core::BringUpResult failed = up.resume();
  CHECK(!failed.ok && failed.stage == amd_core::BringUpStage::kResume && failed.block == 2 && b.rig.quiet());
  b.rig.dmub.boot = true;
  // Teardown: the display's hardware fini before the SMU's, software fini returns the VRAM.
  g_events.clear();
  up.fini();
  CHECK(index_of("display hw_fini") < index_of("smu hw_fini") && index_of("gc hw_fini") < index_of("display hw_fini"));
  CHECK(b.vram.live() == 0 && b.rig.quiet());
  // A display that fails its hardware init stops the init at its block: the GC never starts and the teardown frees the buffers.
  g_events.clear();
  Board b2;
  b2.rig.dmub.boot = false;
  AmdNavi2xDisplayBlock block2(b2.engine, b2.vram, b2.platform, b2.config());
  RecordingDisplay display2(block2);
  amd_core::IAmdBlock* list2[] = {&common, &smu, &display2, &gc, &vcn};
  amd_core::AmdCoreBringUp up2(ArrayView<amd_core::IAmdBlock* const>(list2, 5), platform, false, false);
  const amd_core::BringUpResult r = up2.init();
  CHECK(!r.ok && r.block == 2 && r.stage == amd_core::BringUpStage::kHwInitPhase2);
  CHECK(index_of("gc hw") == g_events.size());
  up2.fini();
  CHECK(b2.vram.live() == 0 && b2.rig.quiet());
}

void test_interrupts_across_cycles() {
  // Interrupt entries taken on another thread while the block is suspended and resumed: decoded only while the engine runs.
  Board b;
  AmdNavi2xDisplayBlock block(b.engine, b.vram, b.platform, b.config());
  CHECK(block.sw_init() && block.hw_init());
  const Optional<amd_display::AmdDisplayIrqRoute> hpd0 =
      amd_display::amd_display_irq_route(b.rig.identity.identity.version, amd_display::AmdDisplayIrqKind::Hpd, 0);
  CHECK(hpd0.has_value());
  if (!hpd0.has_value()) return;
  std::atomic<bool> done{false};
  std::atomic<uint32_t> seen{0};
  std::thread irq([&] {
    while (!done.load()) {
      if (block.engine().handle_interrupt(hpd0->client, hpd0->src_id, hpd0->ctx_id == 0xFF ? 0 : hpd0->ctx_id).has_value()) {
        seen.fetch_add(1);
      }
    }
  });
  bool ok = true;
  for (int i = 0; i < 20; ++i) {
    ok = ok && block.suspend();
    ok = ok && block.resume();
  }
  done.store(true);
  irq.join();
  CHECK(ok && block.running());
  block.hw_fini();
  block.sw_fini();
  CHECK(b.vram.live() == 0 && b.rig.quiet());
}

}  // namespace

int main() {
  test_lifecycle();
  test_software_init_failures();
  test_hardware_failures();
  test_sequencer_order();
  test_interrupts_across_cycles();
  if (g_failed != 0) {
    printf("AmdNavi2xDisplayBlockTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdNavi2xDisplayBlockTest: all passed\n");
  return 0;
}
