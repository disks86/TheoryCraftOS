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

// Test of the graphics-core block of the GC 10.3 bring-up (docs/Hardware/AMD/Navi2x.md 7.3 to 7.10, 10.1, 10.2, 14.4, 15.4, 15.7, 18
// items 6 and 8) against the model command processor of tests/FakeAmdNavi2xCp.hpp: the buffers of software init (VRAM for the
// clear-state and cleaner-shader buffers, GTT for the rings and queue pages), the order of 7.3 (golden registers, CAM, constants, RLC
// with the clear-state buffer, the CP, the binner workaround, the power brake, the fault interrupts), the clear-state stream and the
// cleaner shader in memory with its SET_RESOURCES address, the firmware gate, the IB test of every ring, the end-of-pipe interrupts,
// the virtual-function differences, clock and power gating, S3 (stop, then the whole start again after the GFX domain lost its state),
// S0ix on Van Gogh (nothing touched, the GFXOFF vote of step 1), the Van Gogh shutdown order, and every failure path (each allocation,
// the ring objects, the RLC autoload, a KIQ that does not answer, a ring that fails its test, an IB test, a dead device), each leaving no
// ring, no write-back slot and, after the software teardown, no buffer behind.
#include <stdio.h>
#include <string.h>
#include <string>
#include <vector>
#include "FakeAmdNavi2xCp.hpp"
#include "FakeAmdNavi2xGpu.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xClearState.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xGcBlock.hpp"
#include "RegisterModel.hpp"

using namespace hardware::amd_navi2x;
using drivertest::RegisterModel;
using navi2xtest::FakeAmdNavi2xCp;
namespace ac = hardware::amd_core;
namespace fw = hardware::amd_fw;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

// MMIO byte offsets of Navi2x.md and its KernelRegisters companion (default GC bases).
constexpr uint64_t kGrbmCntl = 0x08000, kGrbmCamIndex = 0x3E810, kRlcCsibAddrLo = 0x3B288, kRlcCsibAddrHi = 0x3B28C;
constexpr uint64_t kRlcCsibLength = 0x3B290, kRlcCpSchedulers = 0x3B284, kRlcBootloadStatus = 0x3BA34, kRlcPgCntl = 0x3B10C;
constexpr uint64_t kPaScEnhance3 = 0x08B94, kGcCacIndIndex = 0x0CA70, kGcCacIndData = 0x0CA74, kGcThrottleCtrl = 0x0CA40;
constexpr uint64_t kCpIntCntlRing0 = 0x0C1A8, kCpMe1Pipe0IntCntl = 0x0C214, kCcGcSaUnitDisable = 0x08924;
constexpr uint64_t kCpMecCntl = 0x086D4, kCpMeCntl = 0x086D8, kRlcCgttMgcgOverride = 0x3B120;
constexpr uint32_t kPrivReg = 1u << 23, kTimeStamp = 1u << 26, kRlcSmuHandshakeDisable = 1u << 23;

constexpr uint32_t kWritebackWord = 0;                           // 32 KiB of the model's memory
constexpr uint32_t kFirstPage = ac::AmdCoreWriteback::kWords / 1024;
constexpr uint32_t kPages = FakeAmdNavi2xCp::kMemWords / 1024;   // 4 KiB pages

// VRAM and GTT handed out from the model's flat GPU memory (one address space: the model reads any of it).
class FakeMemory final : public IFwMemory {
 public:
  explicit FakeMemory(FakeAmdNavi2xCp& cp) : cp_(cp), used(kPages, false) {}
  void hdp_flush() override { ++flushes; }
  void hdp_invalidate() override {}
  bool allocate(uint64_t bytes, uint64_t alignment, fw::Placement placement, fw::GpuBuffer* out) override {
    ++allocations;
    if (fail_at != 0 && allocations == fail_at) return false;
    if (bytes == 0 || alignment > 4096) return false;
    const uint32_t pages = static_cast<uint32_t>((bytes + 4095) / 4096);
    for (uint32_t p = kFirstPage; p + pages <= kPages; ++p) {
      bool free_run = true;
      for (uint32_t k = 0; k < pages; ++k) free_run = free_run && !used[p + k];
      if (!free_run) continue;
      for (uint32_t k = 0; k < pages; ++k) used[p + k] = true;
      ++live;
      out->cpu = ByteView(reinterpret_cast<uint8_t*>(cp_.memory.data() + p * 1024), pages * 4096ull);
      out->gpu_address = FakeAmdNavi2xCp::gpu_of(p * 1024);
      out->cookie = uint64_t{p} | uint64_t{pages} << 32;
      out->in_vram = placement == fw::Placement::Vram;
      placements.push_back(placement);
      sizes.push_back(bytes);
      return true;
    }
    return false;
  }
  void release(fw::GpuBuffer& buffer) override {
    const uint32_t p = static_cast<uint32_t>(buffer.cookie), pages = static_cast<uint32_t>(buffer.cookie >> 32);
    if (!buffer.valid() || p + pages > kPages || pages == 0 || !used[p]) {
      ++bad_releases;
    } else {
      for (uint32_t k = 0; k < pages; ++k) used[p + k] = false;
      --live;
    }
    buffer = fw::GpuBuffer();
  }
  uint64_t vram_bytes() const override { return 16ull << 30; }

  FakeAmdNavi2xCp& cp_;
  std::vector<bool> used;
  std::vector<fw::Placement> placements;
  std::vector<uint64_t> sizes;
  uint32_t allocations = 0, fail_at = 0, live = 0, bad_releases = 0, flushes = 0;
};

// The SMU's GFXOFF vote; every vote is also put into the CP model's event list, so its order against the queue packets shows.
class Gfxoff final : public IGfxoffControl {
 public:
  explicit Gfxoff(FakeAmdNavi2xCp& cp) : cp_(cp) {}
  bool set_gfxoff_allowed(bool allow) override {
    votes.push_back(allow);
    cp_.events.push_back(allow ? "GFXOFF allow" : "GFXOFF disallow");
    return !refuse;
  }
  FakeAmdNavi2xCp& cp_;
  std::vector<bool> votes;
  bool refuse = false;
};

GcBlockConfig block_config(Chip chip, bool new_firmware, bool vf, IGfxoffControl* gfxoff) {
  GcBlockConfig c;
  c.virtual_function = vf;
  const ChipInfo& info = *chip_info(chip);
  c.cg_flags = vf && chip == Chip::kNavi21 ? 0 : info.cg_flags;
  // 7.10: GC 10.3.0-10.3.5 need ME >= 64, PFP >= 100, MEC >= 122.
  c.firmware = new_firmware ? CpFirmwareVersions{64, 100, 122, 0} : CpFirmwareVersions{63, 100, 122, 0};
  const bool apu = info.apu;
  c.topology = apu ? GfxTopologyInput{1, 2, 2, 2} : GfxTopologyInput{4, 2, 4, 5};
  c.gfxoff = gfxoff;
  return c;
}

struct Rig {
  explicit Rig(Chip chip, bool new_firmware = true, bool vf = false, bool with_gfxoff = true)
      : info(chip_info(chip)),
        bar("bar", 0x80000),
        doorbells("doorbells", 0x1000),
        mmio(bar, time),
        gfx(mmio, *info),
        cp_model(bar, doorbells),
        memory(cp_model),
        gfxoff(cp_model),
        writeback(ArrayView<uint32_t>(cp_model.memory.data() + kWritebackWord, ac::AmdCoreWriteback::kWords),
                  FakeAmdNavi2xCp::gpu_of(kWritebackWord)),
        block(gfx, memory, allocator, &doorbells, block_config(chip, new_firmware, vf, with_gfxoff ? &gfxoff : nullptr)) {
    bar.poke(kRlcBootloadStatus, 0x80000000u);   // the PSP's RLC autoload has completed (7.6)
    block.attach_writeback(&writeback);
  }
  bool start() { return block.sw_init() && block.hw_init(); }
  ConstByteView buffer_words(uint64_t gpu, uint32_t words) {
    return ConstByteView(reinterpret_cast<const uint8_t*>(cp_model.host(gpu)), words * 4ull);
  }
  uint64_t first_write(uint64_t offset) const {
    const std::vector<RegisterModel::Write> all = bar.writes();
    for (uint64_t i = 0; i < all.size(); ++i)
      if (all[i].offset == offset) return i;
    return ~uint64_t{0};
  }
  uint32_t count_events(const std::string& prefix) const {
    uint32_t n = 0;
    for (const std::string& e : cp_model.events) n += e.compare(0, prefix.size(), prefix) == 0;
    return n;
  }
  bool clean_engines() { return !block.running() && block.ring(0) == nullptr && block.cp() == nullptr && writeback.used() == 0; }

  const ChipInfo* info;
  RegisterModel bar;
  RegisterModel doorbells;
  drivertest::FakeDriverTime time;
  ac::AmdCoreMmio mmio;
  AmdNavi2xGfx gfx;
  FakeAmdNavi2xCp cp_model;
  FakeMemory memory;
  Gfxoff gfxoff;
  navi2xtest::CountingAllocator allocator;
  ac::AmdCoreWriteback writeback;
  AmdNavi2xGcBlock block;
};

uint32_t queues_with(FakeAmdNavi2xCp& model, const char* opcode) {
  uint32_t n = 0;
  for (const char* name : {"gfx0", "gfx1", "compute0", "compute1", "compute2", "compute3", "compute4", "compute5", "compute6",
                           "compute7"}) {
    bool has = false;
    for (const std::string& op : model.opcodes(name)) has = has || op == opcode;
    n += has;
  }
  return n;
}

// ------------------------------------------------------------------------------------------------------------------------------------

void test_navi21() {
  Rig rig(Chip::kNavi21);
  CHECK(rig.block.group() == ac::BlockGroup::kGc);
  CHECK(rig.block.sw_init());
  // Software init: the clear-state and cleaner-shader buffers in VRAM, eleven rings and queue pages and the IB page in GTT.
  CHECK_EQ(rig.memory.live, 2 + 2 * kGcQueues + 1);
  CHECK(rig.memory.placements.size() >= 2 && rig.memory.placements[0] == fw::Placement::Vram &&
        rig.memory.placements[1] == fw::Placement::Vram);
  for (size_t i = 2; i < rig.memory.placements.size(); ++i) CHECK(rig.memory.placements[i] == fw::Placement::Gtt);
  CHECK(rig.memory.sizes[0] >= clear_state_buffer_words() * 4ull);
  CHECK_EQ(rig.writeback.used(), 0);   // no ring exists before hardware init
  CHECK(rig.block.sw_init());         // a second call allocates nothing
  CHECK_EQ(rig.memory.live, 2 + 2 * kGcQueues + 1);

  CHECK(rig.block.hw_init());
  CHECK(rig.block.step() == GcBlockStep::kNone);
  CHECK(rig.block.running());
  CHECK(rig.cp_model.errors.empty());
  for (const std::string& e : rig.cp_model.errors) printf("  model: %s\n", e.c_str());

  // 7.3 in order: golden registers, CAM, constants, RLC (CSB pointer), CP (KIQ selection), binner, power brake, fault interrupts.
  const AmdNavi2xGoldenTable& golden = *rig.info->golden;
  const uint64_t at_golden = rig.first_write(golden.first[0].mmio);
  const uint64_t at_cam = rig.first_write(kGrbmCamIndex);
  const uint64_t at_constants = rig.first_write(kGrbmCntl);
  const uint64_t at_rlc = rig.first_write(kRlcCsibAddrLo);
  const uint64_t at_cp = rig.first_write(kRlcCpSchedulers);
  const uint64_t at_brake = rig.first_write(kGcCacIndIndex);
  CHECK(at_golden < at_cam && at_cam < at_constants && at_constants < at_rlc && at_rlc < at_cp && at_cp < at_brake);
  CHECK(rig.block.cam_programmed());
  // The binner workaround read PA_SC_ENHANCE_3 but wrote nothing: no SE is fully disabled.
  CHECK(!rig.block.binner_applied());
  CHECK(rig.bar.writes_to(kPaScEnhance3).empty());
  // 7.9: the power-brake step, the throttle control.
  CHECK_EQ(rig.bar.writes_to(kGcCacIndData).back(), 0x00F9C801u);
  CHECK_EQ(rig.bar.writes_to(kGcThrottleCtrl).back(), 0x0000A024u);
  // 14.4: the fault interrupts after the power brake, and the end-of-pipe enables of both graphics pipes and the four compute pipes.
  const std::vector<RegisterModel::Write> all = rig.bar.writes();
  uint64_t first_priv = ~uint64_t{0};
  for (uint64_t i = 0; i < all.size(); ++i)
    if (all[i].offset == kCpIntCntlRing0 && (all[i].value & kPrivReg) != 0) {
      first_priv = i;
      break;
    }
  CHECK(first_priv != ~uint64_t{0} && first_priv > at_brake);
  CHECK((rig.bar.peek(kCpIntCntlRing0) & (kPrivReg | kTimeStamp)) == (kPrivReg | kTimeStamp));
  for (uint32_t p = 0; p < 4; ++p) CHECK((rig.bar.peek(kCpMe1Pipe0IntCntl + 4 * p) & kTimeStamp) != 0);

  // 7.6: the clear-state buffer in VRAM, its address and length in bytes, written to VRAM before the RLC was pointed at it.
  std::vector<uint32_t> expected(clear_state_buffer_words());
  CHECK(build_clear_state_buffer(ArrayView<uint32_t>(expected.data(), expected.size())));
  const uint64_t csb = rig.block.clear_state_gpu();
  CHECK(memcmp(rig.cp_model.host(csb), expected.data(), expected.size() * 4) == 0);
  CHECK_EQ(rig.bar.writes_to(kRlcCsibAddrLo).back(), static_cast<uint32_t>(csb) & ~3u);
  CHECK_EQ(rig.bar.writes_to(kRlcCsibAddrHi).back(), csb >> 32);
  CHECK_EQ(rig.bar.writes_to(kRlcCsibLength).back(), expected.size() * 4);
  CHECK(rig.memory.flushes >= 1);
  // GFXOFF is used (the SMU's vote is attached): the RLC-SMU handshake stays on.
  CHECK((rig.bar.peek(kRlcPgCntl) & kRlcSmuHandshakeDisable) == 0);

  // 7.10: the cleaner shader in its buffer, its address >> 8 in SET_RESOURCES dwords 4 and 5.
  CHECK(rig.block.cleaner_shader_used());
  const uint64_t cleaner = rig.block.cleaner_shader_gpu();
  CHECK(cleaner != 0 && (cleaner & 0xFF) == 0);
  CHECK(memcmp(rig.cp_model.host(cleaner), kCleanerShader, kCleanerShaderWords * 4) == 0);
  const std::vector<uint32_t>& sr = rig.cp_model.set_resources_words;
  CHECK(sr.size() == 7 && sr[3] == static_cast<uint32_t>(cleaner >> 8) && sr[4] == static_cast<uint32_t>(cleaner >> 40));
  // Eight compute rings: queues 0 and 1 of the four pipes (mask 0x3333), the KIQ on pipe 3 queue 2.
  CHECK(sr.size() == 7 && sr[1] == 0x3333u);
  CHECK_EQ(rig.bar.writes_to(kRlcCpSchedulers)[0] & 0xFF, (1u << 5) | (3u << 3) | 2u);
  CHECK_EQ(rig.block.compute_rings(), 8);

  // 7.7 step 4: SET_RESOURCES, every compute ring, both graphics rings.
  CHECK_EQ(rig.count_events("SET_RESOURCES"), 1);
  CHECK_EQ(rig.count_events("MAP compute"), 8);
  CHECK_EQ(rig.count_events("MAP gfx"), 2);
  // The clear state on graphics ring 0 after CP_MAX_CONTEXT and CP_DEVICE_ID.
  CHECK(rig.cp_model.max_context_before_clear);
  // 10.2 / 18 item 8: an IB test on every graphics and compute ring, each with its fence.
  CHECK_EQ(queues_with(rig.cp_model, "INDIRECT_BUFFER"), 10);
  CHECK_EQ(queues_with(rig.cp_model, "RELEASE_MEM"), 10);
  for (uint32_t i = 0; i < kGcQueues; ++i) {
    CHECK(rig.block.ring(i) != nullptr && rig.block.ring(i)->ready());
    CHECK(rig.block.fences(i) != nullptr);
  }
  CHECK(rig.block.fences(kGcRingGfx0)->last_signalled() >= 1);
  CHECK(rig.block.cp() != nullptr && rig.block.cp()->running());
  CHECK(rig.block.kiq() != nullptr);
  CHECK(rig.block.ring(kGcQueues) == nullptr);
  // The topology of 7.5 over the discovery record (4 SE x 2 SA x 5 WGP, nothing harvested).
  CHECK_EQ(rig.block.topology().active_sa_mask, 0xFF);
  CHECK_EQ(rig.block.topology().active_cus, 80);
  CHECK(rig.block.late_init());
  CHECK(rig.block.hw_init());   // running: nothing again
  CHECK_EQ(rig.count_events("SET_RESOURCES"), 1);

  // Teardown: interrupts off, compute queues reset and graphics queues preempted, both engines halted; then the buffers.
  rig.block.hw_fini();
  CHECK(rig.clean_engines());
  CHECK(rig.block.stop_status() == CpStatus::kOk);
  CHECK_EQ(rig.count_events("UNMAP 1"), 8);
  CHECK_EQ(rig.count_events("UNMAP 0"), 2);
  CHECK_EQ(rig.bar.peek(kCpIntCntlRing0) & (kPrivReg | kTimeStamp), 0);
  CHECK_EQ(rig.bar.peek(kCpMecCntl) & 0x50000000u, 0x50000000u);
  CHECK_EQ(rig.bar.peek(kCpMeCntl) & 0x15000000u, 0x15000000u);
  rig.block.sw_fini();
  CHECK_EQ(rig.memory.live, 0);
  CHECK_EQ(rig.memory.bad_releases, 0);
  CHECK(!rig.block.allocated());
  CHECK(strcmp(gc_block_step_name(GcBlockStep::kIbTest), "IB test") == 0);
}

void test_binner_and_firmware_gate() {
  // SE 1 has both its arrays fused off (SA_DISABLE bits 2 and 3): 7.8 sets FORCE_PBB_WORKLOAD_MODE_TO_ZERO. Old ME firmware: no cleaner
  // shader, SET_RESOURCES carries address 0.
  Rig rig(Chip::kNavi21, false);
  rig.bar.poke(kCcGcSaUnitDisable, 0x00000C00);
  rig.bar.poke(kPaScEnhance3, 0x00000020);
  CHECK(rig.start());
  CHECK(rig.block.binner_applied());
  CHECK_EQ(rig.bar.peek(kPaScEnhance3), 0x00000028u);
  CHECK_EQ(rig.block.topology().active_sa_mask, 0xF3);
  CHECK(!rig.block.cleaner_shader_used());
  CHECK_EQ(rig.block.cleaner_shader_gpu(), 0);
  const std::vector<uint32_t>& sr = rig.cp_model.set_resources_words;
  CHECK(sr.size() == 7 && sr[3] == 0 && sr[4] == 0);

  // Another chip has no binner workaround (nothing read or written there) and the brake is still enabled.
  Rig navi23(Chip::kNavi23);
  navi23.bar.poke(kCcGcSaUnitDisable, 0x00000C00);
  CHECK(navi23.start());
  CHECK(!navi23.block.binner_applied());
  CHECK(navi23.bar.writes_to(kPaScEnhance3).empty());
  CHECK_EQ(navi23.bar.writes_to(kGcCacIndData).back(), 0x00F9C801u);
}

void test_virtual_function() {
  // A Navi 21 VF: no golden registers, no CAM, no power brake; GFXOFF unused, so the RLC-SMU handshake is turned off (7.6).
  Rig rig(Chip::kNavi21, true, true, false);
  CHECK(rig.start());
  const AmdNavi2xGoldenTable& golden = *rig.info->golden;
  for (uint32_t i = 0; i < golden.first_count; ++i) CHECK(rig.first_write(golden.first[i].mmio) == ~uint64_t{0} || golden.first[i].mmio == kGrbmCntl);
  CHECK(!rig.block.cam_programmed());
  CHECK(rig.bar.writes_to(kGrbmCamIndex).empty());
  CHECK(rig.bar.writes_to(kGcCacIndIndex).empty());
  CHECK((rig.bar.peek(kRlcPgCntl) & kRlcSmuHandshakeDisable) != 0);
  // No gating on a Navi 21 VF (flags 0) and no power gating without the vote.
  rig.block.set_clock_gating(true);
  rig.block.set_power_gating(true);
  CHECK(!rig.block.clock_gated() && !rig.block.power_gated());
  CHECK_EQ(rig.block.gating_failures(), 0);
  CHECK(rig.gfxoff.votes.empty());
  CHECK(rig.cp_model.errors.empty());
}

void test_legacy_rings() {
  // CP_RB0 / CP_RB1 instead of mapped graphics MQDs (7.7 step 3): both rings come alive from the registers and pass their tests.
  Rig rig(Chip::kNavi22);
  GcBlockConfig c = block_config(Chip::kNavi22, true, false, &rig.gfxoff);
  c.legacy_gfx = true;
  c.compute_rings = 2;
  AmdNavi2xGcBlock legacy(rig.gfx, rig.memory, rig.allocator, &rig.doorbells, c);
  legacy.attach_writeback(&rig.writeback);
  CHECK(legacy.sw_init() && legacy.hw_init());
  CHECK_EQ(rig.count_events("MAP gfx"), 0);
  CHECK_EQ(rig.count_events("MAP compute"), 2);
  CHECK_EQ(rig.bar.peek(FakeAmdNavi2xCp::kCpRbActive * 4ull), 1);
  CHECK_EQ(rig.bar.peek(FakeAmdNavi2xCp::kCpRb1Active * 4ull), 1);
  CHECK_EQ(queues_with(rig.cp_model, "INDIRECT_BUFFER"), 4);
  CHECK(legacy.ring(kGcRingCompute0 + 2) == nullptr);
  legacy.hw_fini();
  CHECK_EQ(rig.bar.peek(FakeAmdNavi2xCp::kCpRbActive * 4ull), 0);
  legacy.sw_fini();
  CHECK_EQ(rig.memory.live, 0);
}

void test_gating_and_s3() {
  Rig rig(Chip::kNavi21);
  CHECK(rig.start());
  // 15.4 on a discrete chip: clock gating per the flags, power gating is the GFXOFF vote.
  rig.block.set_clock_gating(true);
  CHECK(rig.block.clock_gated());
  rig.block.set_power_gating(true);
  CHECK(rig.block.power_gated());
  CHECK(rig.gfxoff.votes.size() == 1 && rig.gfxoff.votes[0]);
  rig.block.set_clock_gating(true);   // already on: nothing
  CHECK_EQ(rig.block.gating_failures(), 0);

  // S3: the sequencer turns gating off, then suspends: queues unmapped, engines halted, rings and slots given back; buffers stay.
  rig.block.set_power_gating(false);
  rig.block.set_clock_gating(false);
  CHECK(!rig.block.clock_gated() && !rig.block.power_gated());
  CHECK(rig.gfxoff.votes.size() == 2 && !rig.gfxoff.votes[1]);
  CHECK(rig.block.suspend());
  CHECK(rig.clean_engines());
  CHECK_EQ(rig.count_events("UNMAP"), 10);
  CHECK(rig.block.allocated());
  // The GFX domain lost its state; resume runs the whole start again (golden, RLC, CP, IB tests).
  rig.cp_model.power_cycle();
  rig.bar.clear_log();
  CHECK(rig.block.resume());
  CHECK(rig.block.running());
  CHECK(!rig.bar.writes_to(kRlcCsibAddrLo).empty());
  CHECK_EQ(rig.count_events("SET_RESOURCES"), 2);
  CHECK_EQ(rig.count_events("MAP gfx"), 4);
  CHECK_EQ(queues_with(rig.cp_model, "INDIRECT_BUFFER"), 10);
  CHECK(rig.cp_model.errors.empty());
  rig.block.hw_fini();
  rig.block.sw_fini();
  CHECK_EQ(rig.memory.live, 0);
}

void test_van_gogh_s0ix() {
  Rig rig(Chip::kVanGogh);
  CHECK(rig.start());
  CHECK(!rig.block.cam_programmed());   // 6.1: the APUs are left alone
  rig.block.set_clock_gating(true);
  rig.block.set_power_gating(true);
  CHECK(rig.block.clock_gated() && rig.block.power_gated());
  CHECK((rig.bar.peek(kRlcPgCntl) & 1) != 0);   // 15.4: the RLC power gating of the APUs
  CHECK(rig.gfxoff.votes.size() == 1 && rig.gfxoff.votes[0]);

  // S0ix with power gating on: the sequencer's gating-off calls change nothing, suspend and resume touch no register (15.7 steps 2, 3, 6)
  // and GFXOFF is already allowed (step 1 sends nothing).
  rig.block.set_s0ix(true);
  rig.bar.clear_log();
  rig.block.set_power_gating(false);
  rig.block.set_clock_gating(false);
  CHECK(rig.block.suspend());
  CHECK(rig.block.running());
  CHECK(rig.block.resume());
  rig.block.set_clock_gating(true);
  rig.block.set_power_gating(true);
  CHECK(rig.bar.writes().empty());
  CHECK_EQ(rig.gfxoff.votes.size(), 1);
  CHECK(rig.block.running() && rig.block.clock_gated() && rig.block.power_gated());
  CHECK(rig.block.ring(kGcRingGfx0) != nullptr && rig.block.ring(kGcRingGfx0)->ready());

  // The Van Gogh shutdown order (7.3): power un-gated (GFXOFF disallowed, then RLC PG off) before the first queue is unmapped.
  rig.cp_model.events.clear();
  rig.block.hw_fini();
  CHECK(!rig.cp_model.events.empty() && rig.cp_model.events[0] == "GFXOFF disallow");
  CHECK_EQ(rig.count_events("UNMAP"), 10);
  CHECK((rig.bar.peek(kRlcPgCntl) & 1) == 0);
  CHECK(rig.clean_engines());

  // S0ix with power gating off: step 1 allows GFXOFF at once, resume takes the vote back.
  Rig off(Chip::kVanGogh);
  CHECK(off.start());
  off.block.set_s0ix(true);
  off.bar.clear_log();
  CHECK(off.block.suspend());
  CHECK(off.gfxoff.votes.size() == 1 && off.gfxoff.votes[0]);
  CHECK(off.block.resume());
  CHECK(off.gfxoff.votes.size() == 2 && !off.gfxoff.votes[1]);
  CHECK(off.bar.writes().empty());
  CHECK(off.block.running());
  // The reason covers one transition: the next suspend is S3 and stops the engines.
  CHECK(off.block.suspend());
  CHECK(off.clean_engines());
  // Van Gogh without the vote: no power gating, and the stop needs no un-gate.
  Rig novote(Chip::kVanGogh, true, false, false);
  CHECK(novote.start());
  novote.block.set_power_gating(true);
  CHECK(!novote.block.power_gated());
  novote.block.hw_fini();
  CHECK(novote.block.stop_status() == CpStatus::kOk);
  CHECK(novote.clean_engines());
  // A refused vote is counted, and the gating stays off.
  Rig refused(Chip::kNavi22);
  CHECK(refused.start());
  refused.gfxoff.refuse = true;
  refused.block.set_power_gating(true);
  CHECK(!refused.block.power_gated());
  CHECK_EQ(refused.block.gating_failures(), 1);
}

void test_failures() {
  {
    // No write-back page or doorbell BAR; hardware init before software init.
    Rig rig(Chip::kNavi21);
    rig.block.attach_writeback(nullptr);
    CHECK(!rig.block.sw_init() && rig.block.step() == GcBlockStep::kNotReady);
    CHECK_EQ(rig.memory.live, 0);
    CHECK(!rig.block.hw_init() && rig.block.step() == GcBlockStep::kNotReady);
    CHECK(rig.bar.writes().empty());
    AmdNavi2xGcBlock nobar(rig.gfx, rig.memory, rig.allocator, nullptr, block_config(Chip::kNavi21, true, false, nullptr));
    nobar.attach_writeback(&rig.writeback);
    CHECK(!nobar.sw_init() && nobar.step() == GcBlockStep::kNotReady);
  }
  // Every allocation of software init failing in turn.
  for (uint32_t n = 1; n <= 2 + 2 * kGcQueues + 1; ++n) {
    Rig rig(Chip::kNavi21);
    rig.memory.fail_at = n;
    CHECK(!rig.block.sw_init() && rig.block.step() == GcBlockStep::kMemory);
    CHECK_EQ(rig.memory.live, 0);
    CHECK_EQ(rig.memory.bad_releases, 0);
  }
  {
    // The ring objects cannot be created (no memory for them): nothing started, no write-back slot kept.
    Rig rig(Chip::kNavi21);
    CHECK(rig.block.sw_init());
    rig.allocator.fail_at = 3;
    CHECK(!rig.block.hw_init() && rig.block.step() == GcBlockStep::kRings);
    CHECK(rig.clean_engines());
    CHECK(rig.bar.writes_to(kRlcCpSchedulers).empty());
    rig.allocator.fail_at = -1;
    CHECK(rig.block.hw_init());   // and it works once memory is there
    rig.block.sw_fini();
    CHECK_EQ(rig.memory.live, 0);
  }
  {
    // The RLC autoload never completes (7.6): the CP is not touched.
    Rig rig(Chip::kNavi21);
    rig.bar.poke(kRlcBootloadStatus, 0);
    CHECK(!rig.start() && rig.block.step() == GcBlockStep::kRlc);
    CHECK(rig.block.gfx_status() == GfxStatus::kTimeout);
    CHECK(rig.bar.writes_to(kRlcCpSchedulers).empty());
    CHECK(rig.clean_engines());
    rig.block.sw_fini();
    CHECK_EQ(rig.memory.live, 0);
  }
  {
    // The KIQ does not answer: SET_RESOURCES fails before the ring tests; both engines are halted again, no ring kept.
    Rig rig(Chip::kNavi21);
    rig.cp_model.hang.push_back("kiq");
    CHECK(!rig.start() && rig.block.step() == GcBlockStep::kCp);
    CHECK(rig.block.cp_status() == CpStatus::kKiqFailed);
    CHECK(rig.clean_engines());
    CHECK_EQ(rig.bar.peek(kCpMecCntl) & 0x50000000u, 0x50000000u);
    CHECK(rig.bar.writes_to(kGcCacIndIndex).empty());
  }
  {
    // Compute ring 2 never runs: its ring test fails, the started queues are stopped again.
    Rig rig(Chip::kNavi21);
    rig.cp_model.hang.push_back("compute2");
    CHECK(!rig.start() && rig.block.step() == GcBlockStep::kRingTest);
    CHECK(rig.block.cp_status() == CpStatus::kRingTestFailed);
    CHECK_EQ(rig.block.failed_ring(), kGcRingCompute0 + 2);
    CHECK(rig.clean_engines());
    CHECK_EQ(rig.count_events("UNMAP"), 10);
    CHECK(rig.bar.writes_to(kGcCacIndIndex).empty());
  }
  {
    // The IB's write never arrives (the fence does): the IB test of graphics ring 0 fails, interrupts are off again.
    Rig rig(Chip::kNavi21);
    rig.cp_model.ignore_ib_writes = true;
    CHECK(!rig.start() && rig.block.step() == GcBlockStep::kIbTest);
    CHECK(rig.block.cp_status() == CpStatus::kIbTestFailed);
    CHECK_EQ(rig.block.failed_ring(), kGcRingGfx0);
    CHECK(rig.clean_engines());
    CHECK_EQ(rig.bar.peek(kCpIntCntlRing0) & (kPrivReg | kTimeStamp), 0);
    rig.block.sw_fini();
    CHECK_EQ(rig.memory.live, 0);
  }
  {
    // A device that fell off the bus: the first step that reads finds all-ones and nothing starts.
    Rig rig(Chip::kNavi21);
    CHECK(rig.block.sw_init());
    rig.bar.set_dead(true);
    CHECK(!rig.block.hw_init());
    CHECK(rig.block.step() != GcBlockStep::kNone);
    CHECK(rig.block.gfx_status() == GfxStatus::kDeviceLost);
    CHECK(rig.clean_engines());
  }
}

}  // namespace

int main() {
  test_navi21();
  test_binner_and_firmware_gate();
  test_virtual_function();
  test_legacy_rings();
  test_gating_and_s3();
  test_van_gogh_s0ix();
  test_failures();
  if (g_failed != 0) {
    printf("AmdNavi2xGcBlockTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdNavi2xGcBlockTest: all passed\n");
  return 0;
}
