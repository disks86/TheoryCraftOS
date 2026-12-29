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

// Host test of the Navi 1x graphics bring-up (Navi1x.md 7.3 with the queue side of 7.8) against the unit's register model
// (tests/FakeAmdNavi1xDevice.hpp) and one independent PM4 command-processor model per ring (tests/FakeAmdNavi1xCp.hpp, fed by the ring's
// doorbell): the KIQ queue choice for every ring count, a Navi 10 PSP-path start checked register by register and packet by packet (the
// golden and CAM steps, the clear-state buffer in VRAM and its pointer, the RLC wait, RLC_CP_SCHEDULERS, the KIQ commit, the legacy
// graphics ring and the clear state on it, SET_RESOURCES and eight MAP_QUEUES word by word, every ring test, the three interrupt enables,
// buffer placement and alignment), the direct path on Cyan Skillfish (GPA mode off, RLC and CP microcode loaded), one compute ring,
// restart, shutdown releasing everything, and the failure paths: bad arguments, a bad layout, safe mode never acknowledged, the autoload
// never completing, a CP that never idles, a dead KIQ, a compute ring that fails its test, and every allocation failing in turn.
#include <stdio.h>
#include <map>
#include <memory>
#include <vector>
#include "DmaArena.hpp"
#include "FakeAmdNavi1xCp.hpp"
#include "FakeAmdNavi1xDevice.hpp"
#include "FakeAmdNavi1xFirmwareFiles.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xDoorbells.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xGfx.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xMqd.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xRlc.hpp"

using namespace hardware::amd_navi1x;
namespace ac = hardware::amd_core;
namespace fw = hardware::amd_fw;
using navi1xtest::FakeAmdNavi1xCp;
using navi1xtest::FakeAmdNavi1xDevice;
namespace g = reg::gc;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint64_t kWbGpu = 0x0000004580000000ull;
constexpr uint64_t kGttGpu = 0x0000000100000000ull;    // GART addresses of the pool
constexpr uint64_t kVramGpu = 0x0000008000000000ull;   // MC addresses of the pool
constexpr uint64_t kPoolBytes = 8ull << 20;
using Words = std::vector<uint32_t>;

constexpr uint32_t header(uint8_t opcode, uint32_t payload) { return 0xC0000000u | (payload - 1) << 16 | uint32_t{opcode} << 8; }
constexpr uint32_t lo(uint64_t v) { return static_cast<uint32_t>(v); }
constexpr uint32_t hi(uint64_t v) { return static_cast<uint32_t>(v >> 32); }
constexpr uint32_t addr_config(uint32_t pipes, uint32_t interleave, uint32_t frags, uint32_t se, uint32_t rb) {
  return pipes | interleave << 3 | frags << 6 | se << 19 | rb << 26;
}

// GPU memory from one host pool: bump allocation (reset when everything is given back), VRAM or GTT addresses over the same bytes, every
// allocation logged, and a failure injected at allocation number `fail_at`.
class FakeMemory final : public IAmdNavi1xGpuMemory {
 public:
  struct Allocation {
    uint64_t bytes, alignment, gpu;
    fw::Placement placement;
  };
  FakeMemory() : pool_(kPoolBytes / 8 + 512, 0xA5A5A5A5A5A5A5A5ull) {
    const uintptr_t at = reinterpret_cast<uintptr_t>(pool_.data());
    base_ = reinterpret_cast<uint8_t*>((at + 4095) & ~uintptr_t{4095});
  }
  bool allocate(uint64_t bytes, uint64_t alignment, fw::Placement placement, fw::GpuBuffer* out) override {
    const uint32_t number = count++;
    if (number == fail_at) return false;
    const uint64_t align = alignment < 4096 ? 4096 : alignment;
    const uint64_t at = (next_ + align - 1) & ~(align - 1);
    if (at + bytes > kPoolBytes) return false;
    next_ = at + bytes;
    out->cpu = ByteView(base_ + at, bytes);
    out->gpu_address = (placement == fw::Placement::Vram ? kVramGpu : kGttGpu) + at;
    out->in_vram = placement == fw::Placement::Vram;
    out->cookie = number + 1;
    ++live;
    log.push_back({bytes, alignment, out->gpu_address, placement});
    return true;
  }
  void release(fw::GpuBuffer& buffer) override {
    if (buffer.valid()) --live;
    buffer = fw::GpuBuffer{};
    if (live == 0) next_ = 0;
  }
  uint32_t* host(uint64_t gpu) {
    for (const uint64_t base : {kGttGpu, kVramGpu}) {
      if (gpu >= base && gpu < base + kPoolBytes && (gpu & 3) == 0) return reinterpret_cast<uint32_t*>(base_ + (gpu - base));
    }
    return nullptr;
  }
  uint32_t* host_words(uint64_t gpu) { return host(gpu); }

  uint32_t count = 0;
  uint32_t fail_at = 0xFFFFFFFFu;
  int live = 0;
  std::vector<Allocation> log;

 private:
  std::vector<uint64_t> pool_;
  uint8_t* base_ = nullptr;
  uint64_t next_ = 0;
};

// The rings' doorbells feed one CP model each, made on the ring's first doorbell from the ring the bring-up created.
struct Rig {
  explicit Rig(Chip chip = Chip::kNavi10, uint16_t device = 0x731F)
      : wb_memory(ac::AmdCoreWriteback::kWords, 0),
        wb(ArrayView<uint32_t>(wb_memory.data(), wb_memory.size()), kWbGpu),
        doorbells("doorbells", doorbell::kApertureBytes),
        gmc(d.gc),
        gfx(d.gc, gmc, memory, wb, doorbells),
        heap(8ull << 20),
        firmware(heap) {
    // A chip whose PSP autoload finished, a Navi 10 address configuration (2 SEs, 8 backends each, no harvest).
    d.bar.poke(g::kRlcRlcsBootloadStatus, g::kRlcRlcsBootloadStatus_BootloadComplete.mask());
    d.bar.poke(g::kGbAddrConfig, addr_config(4, 0, 3, 1, 3));
    for (const uint32_t op : {g::kCpPfpIcOpCntl, g::kCpCeIcOpCntl, g::kCpMeIcOpCntl, g::kCpCpcIcOpCntl}) {
      d.bar.define(op).on_write([this, op](uint64_t v) {
        // The cache acknowledges an invalidate at once.
        d.bar.poke(op, (v & 1) != 0 ? (v | g::kCpPfpIcOpCntl_InvalidateCacheComplete.mask()) : v);
      });
    }
    // CP_STAT reads busy while `cp_busy`; a test sets it when graphics is halted.
    d.bar.define(g::kCpStat).on_read([this](uint64_t) -> uint64_t { return cp_busy ? 0x80000000u : 0; });
    d.bar.define(g::kCpMeCntl).on_write([this](uint64_t v) {
      if (busy_after_halt && v != 0) cp_busy = true;
    });
    // A dequeue request takes the selected queue off the hardware (10.3 step 2: a KIQ found active on a restart).
    d.bar.define(g::kCpHqdDequeueRequest).on_write([this](uint64_t v) {
      if (v == 1) d.bar.poke(g::kCpHqdActive, 0);
    });
    define_doorbell(doorbell::kKiq, [this]() { return gfx.kiq_ring(); }, kKiqRingIndex);
    define_doorbell(doorbell::kGfxRingFirst, [this]() { return gfx.gfx_ring(); }, kGfxRingIndex);
    for (uint32_t i = 0; i < kKernelComputeRings; ++i) {
      define_doorbell(doorbell::kComputeRingFirst + i, [this, i]() { return gfx.compute_ring(i); }, i);
    }
    // Section 8 firmware: the Navi 10 set, or Cyan Skillfish's direct images.
    navi1x_fw_test::Files files;
    if (chip == Chip::kCyanSkillfish) {
      files.add("amdgpu/cyan_skillfish2_pfp.bin", navi1x_fw_test::cp_file(0x10, 27, 0x1000, 0x300, 0x40, 1));
      files.add("amdgpu/cyan_skillfish2_me.bin", navi1x_fw_test::cp_file(0x11, 27, 0x1000, 0x300, 0x40, 2));
      files.add("amdgpu/cyan_skillfish2_ce.bin", navi1x_fw_test::cp_file(0x12, 27, 0x1000, 0x300, 0x40, 3));
      files.add("amdgpu/cyan_skillfish2_mec.bin", navi1x_fw_test::cp_file(0x13, 27, 0x2000, 0x700, 0x40, 4));
      files.add("amdgpu/cyan_skillfish2_rlc.bin", navi1x_fw_test::rlc_file_v20());
      files.add("amdgpu/cyan_skillfish2_sdma.bin", navi1x_fw_test::common_file(0x14, 0x800, 5));
      files.add("amdgpu/cyan_skillfish2_sdma1.bin", navi1x_fw_test::common_file(0x15, 0x800, 6));
    } else {
      files = navi1x_fw_test::discrete_files("navi10", "");
    }
    hardware::driver::MemoryFirmwareSource source = files.source();
    firmware_ok = firmware.read(&source, navi1x_fw_test::request(chip, device)) == FirmwareStatus::kOk;   // copied into its buffers
    setup.chip = &chip_info(chip);
    setup.path = firmware.path();
    setup.firmware = &firmware;
    if (!layout_from_gc_info(*setup.chip, &setup.layout)) setup.layout = GcLayout{1, 10, 1, 2};   // Cyan Skillfish: a supplied layout
  }

  template <class Find>
  void define_doorbell(uint32_t number, Find find, uint32_t index) {
    doorbells.define(doorbell::byte_offset(number)).width(8).on_write([this, find, index](uint64_t value) {
      std::unique_ptr<FakeAmdNavi1xCp>& cp = cps[index];
      if (!cp) {
        ac::AmdCoreRing* ring = find();
        if (ring == nullptr) {
          ++orphan_doorbells;
          return;
        }
        cp = std::make_unique<FakeAmdNavi1xCp>(ring->words().data(), ring->size_words(), d.bar,
                                               [this](uint64_t address) -> uint32_t* { return host(address); });
        cp->set_read_pointer_slot(&wb_memory[ring->rptr_slot()]);
        cp->hang = hang.count(index) != 0;
      }
      cp->doorbell(value);
    });
  }
  uint32_t* host(uint64_t address) {
    if (address >= kWbGpu && address < kWbGpu + 4ull * wb_memory.size() && (address & 3) == 0) return &wb_memory[(address - kWbGpu) / 4];
    return memory.host(address);
  }
  FakeAmdNavi1xCp* cp(uint32_t index) { return cps.count(index) != 0 ? cps[index].get() : nullptr; }
  GfxResult start() {
    cps.clear();
    return gfx.start(setup);
  }

  FakeAmdNavi1xDevice d;
  std::vector<uint32_t> wb_memory;
  ac::AmdCoreWriteback wb;
  drivertest::RegisterModel doorbells;
  FakeMemory memory;
  AmdNavi1xGmc gmc;
  AmdNavi1xGfx gfx;
  drivertest::DmaArena heap;
  AmdNavi1xFirmware firmware;
  bool firmware_ok = false;
  GfxSetup setup;
  std::map<uint32_t, std::unique_ptr<FakeAmdNavi1xCp>> cps;
  std::map<uint32_t, bool> hang;
  bool cp_busy = false, busy_after_halt = false;
  uint32_t orphan_doorbells = 0;
};

void test_kiq_queue() {
  uint32_t q = 99;
  for (uint32_t rings = 1; rings <= 3; ++rings) CHECK(kiq_queue(rings, &q) && q == 0);   // pipe 3 unused: the document's queue 0
  for (uint32_t rings = 4; rings <= 7; ++rings) CHECK(kiq_queue(rings, &q) && q == 1);   // ring 3 on pipe 3 queue 0
  CHECK(kiq_queue(8, &q) && q == 2);                                                      // rings 3 and 7 on queues 0 and 1
  CHECK(!kiq_queue(0, &q) && q == 0);
  CHECK(!kiq_queue(9, &q) && q == 0);
}

void test_names() {
  CHECK(StringView(gfx_step_name(GfxStep::kRlc)) == StringView("RLC"));
  CHECK(StringView(gfx_status_name(GfxStatus::kRingFailed)) == StringView("ring test failed"));
}

void test_navi10_psp() {
  Rig r;
  CHECK(r.firmware_ok && r.setup.path == LoadPath::kPsp);
  const GfxResult result = r.start();
  CHECK(result.ok() && result.step == GfxStep::kNone);
  CHECK(r.gfx.running() && r.gfx.compute_ring_count() == 8 && r.gfx.kiq_queue_index() == 2);
  CHECK(r.orphan_doorbells == 0 && r.d.bar.violations().empty() && r.doorbells.violations().empty());

  // Steps 1 and 4: golden rows under safe mode, the CAM programmed. Step 2 is not run on the PSP path.
  CHECK(r.d.safe_mode_writes == 0 && r.d.cam_active && r.d.cam_data.size() == 7);   // no gating yet: safe mode is not needed (6.5)
  CHECK(r.d.bar.peek(g::kCpcPspDebug) == 0 && r.d.bar.peek(g::kCpgPspDebug) == 0);
  // Step 5: the constants (full Navi 10: tile steering 0x00122000, 16 backends, 40 CUs).
  CHECK(r.gfx.config().tile_steering == 0x00122000u && r.gfx.config().active_rbs == 16 && r.gfx.config().active_cus == 40);

  // Step 6: the clear-state buffer in VRAM, the 7.6 stream (no SET_BASE), its pointer, the SPM VMID and the SRM.
  const uint64_t csib = r.gfx.clear_state_address();
  CHECK(csib >= kVramGpu && (csib & 0xFFF) == 0 && r.gfx.clear_state_bytes() == 4 * clear_state_words(false));
  CHECK(r.d.bar.peek(g::kRlcCsibAddrHi) == hi(csib) && r.d.bar.peek(g::kRlcCsibAddrLo) == lo(csib) &&
        r.d.bar.peek(g::kRlcCsibLength) == r.gfx.clear_state_bytes());
  const uint32_t* stream = r.memory.host(csib);
  CHECK(stream != nullptr && stream[0] == header(0x4A, 1) && stream[1] == 0x20000000u && stream[2] == header(0x28, 2) &&
        stream[3] == 0x80000000u && stream[4] == 0x80000000u);
  const uint32_t words = clear_state_words(false);
  CHECK(stream[words - 2] == header(0x12, 1) && stream[words - 1] == 0);   // CLEAR_STATE last
  CHECK(stream[words - 4] == header(0x4A, 1) && stream[words - 3] == 0x30000000u);
  CHECK(stream[words - 5] == 0x00122000u);                                 // the tile steering before the end of the preamble
  CHECK(r.d.bar.writes_to(0x7F000).size() >= 1);                           // HDP flushed (9.4)
  CHECK((r.d.bar.peek(g::kRlcSpmMcCntl) & g::kRlcSpmMcCntl_RlcSpmVmid.mask()) == g::kRlcSpmMcCntl_RlcSpmVmid.place(0xF));
  CHECK((r.d.bar.peek(g::kRlcSrmCntl) & 3) == 3);

  // Step 8: the KIQ on ME 1 pipe 3 queue 2, selected and then enabled.
  CHECK(r.d.bar.writes_to(g::kRlcCpSchedulers) == std::vector<uint64_t>({0x3A, 0xBA}));
  CHECK(r.d.bar.peek(g::kCpMecCntl) == 0 && r.d.bar.peek(g::kCpMeCntl) == 0);   // both released
  ac::AmdCoreRing* kiq = r.gfx.kiq_ring();
  CHECK(kiq != nullptr && kiq->ready() && r.d.bar.peek(g::kCpHqdPqBase) == lo(kiq->gpu_address() >> 8) &&
        r.d.bar.peek(g::kCpHqdActive) == 1);
  // The legacy graphics ring (7.9) with its doorbell, and the 7.8 step 3 context registers.
  ac::AmdCoreRing* gfx = r.gfx.gfx_ring();
  CHECK(gfx != nullptr && gfx->ready() && r.d.bar.peek(g::kCpRb0Base) == lo(gfx->gpu_address() >> 8) && r.d.bar.peek(g::kCpRbActive) == 1);
  CHECK(((r.d.bar.peek(g::kCpRbDoorbellControl) >> 2) & 0x3FFFFFF) == doorbell::slot(doorbell::kGfxRingFirst));
  CHECK(r.d.bar.peek(g::kCpMaxContext) == 7 && r.d.bar.peek(g::kCpDeviceId) == 1);
  // The clear state on the graphics ring, in order, then the ring test.
  FakeAmdNavi1xCp* gcp = r.cp(kGfxRingIndex);
  CHECK(gcp != nullptr && gcp->bad_packets == 0);
  if (gcp != nullptr) {
    CHECK(gcp->packets.size() >= 4 && gcp->packets.front().opcode == 0x4A && gcp->packets.front().words.at(1) == 0x20000000u);
    std::vector<uint8_t> order;
    for (const FakeAmdNavi1xCp::Packet& p : gcp->packets) order.push_back(p.opcode);
    const size_t n = order.size();
    CHECK(n >= 4 && order[n - 4] == 0x4A && order[n - 3] == 0x12 && order[n - 2] == 0x11 && order[n - 1] == 0x79);
    CHECK(gcp->packets[n - 2].words == Words({header(0x11, 3), 3, 0x8000, 0x8000}));   // SET_BASE CE partition
  }
  // SET_RESOURCES with the eight kernel queues, then one MAP_QUEUES per ring, then the KIQ ring test.
  FakeAmdNavi1xCp* kcp = r.cp(kKiqRingIndex);
  CHECK(kcp != nullptr && kcp->bad_packets == 0);
  if (kcp != nullptr) {
    const std::vector<FakeAmdNavi1xCp::Packet> resources = kcp->of(0xA0);
    CHECK(resources.size() == 1 && resources.at(0).words.at(1) == 0 && resources.at(0).words.at(2) == lo(kernel_queue_mask(8)) &&
          resources.at(0).words.at(3) == hi(kernel_queue_mask(8)) && resources.at(0).words.at(4) == 0 && resources.at(0).words.at(5) == 0);
    const std::vector<FakeAmdNavi1xCp::Packet> maps = kcp->of(0xA2);
    CHECK(maps.size() == 8);
    for (uint32_t i = 0; i < maps.size() && i < 8; ++i) {
      ComputeRingPlace place;
      CHECK(compute_ring_place(i, 8, &place));
      ac::AmdCoreRing* ring = r.gfx.compute_ring(i);
      CHECK(ring != nullptr && ring->ready());
      if (ring == nullptr) continue;
      const uint64_t wptr = ring->slot_address(ring->wptr_slot());
      const Words& w = maps[i].words;
      CHECK(w.size() == 7 && w[0] == header(0xA2, 6));
      CHECK(w[1] == (place.queue << 13 | place.pipe << 16 | 0u << 18 | 1u << 29));   // ME 1 encodes as 0, compute engine
      CHECK(w[2] == doorbell::slot(doorbell::kComputeRingFirst + i) << 2);
      CHECK(w[5] == lo(wptr) && w[6] == hi(wptr));
      const uint64_t mqd = uint64_t{w[3]} | uint64_t{w[4]} << 32;
      const uint32_t* m = r.memory.host(mqd);
      CHECK(mqd >= kGttGpu && mqd < kVramGpu && (mqd & 0xFFF) == 0 && m != nullptr && m[0] == kComputeMqdHeader);
    }
    CHECK(kcp->of(0x79).size() == 1);   // the KIQ ring test
  }
  // Every ring tested: each compute ring's model saw its SET_UCONFIG_REG of 0xDEADBEEF.
  for (uint32_t i = 0; i < 8; ++i) {
    FakeAmdNavi1xCp* ccp = r.cp(i);
    CHECK(ccp != nullptr && ccp->of(0x79).size() == 1 && ccp->of(0x79).at(0).words.back() == 0xDEADBEEFu);
  }
  CHECK(r.d.bar.peek(g::kScratchReg0) == 0xDEADBEEFu);
  // Step 9: privileged instruction (22), privileged register (23), bad opcode (24) on the graphics ring.
  CHECK((r.d.bar.peek(g::kCpIntCntlRing0) & (7u << 22)) == 7u << 22);

  // Placement: the clear state and the EOP buffers in VRAM, MQDs and rings in GTT, everything 4 KiB aligned.
  uint32_t vram = 0;
  for (const FakeMemory::Allocation& a : r.memory.log) {
    CHECK((a.gpu & 0xFFF) == 0);
    vram += a.placement == fw::Placement::Vram;
    if (a.bytes == kEopBytes) CHECK(a.placement == fw::Placement::Vram);
    if (a.bytes == kMqdBytes || a.bytes == kComputeRingBytes) CHECK(a.placement == fw::Placement::Gtt);
  }
  CHECK(r.memory.log.size() == 1 + 3 + 1 + 3 * 8 && vram == 1 + 1 + 8);

  // Shutdown halts both engines and gives everything back.
  const uint32_t live_slots = r.wb.used();
  CHECK(live_slots > 0);
  r.gfx.shutdown();
  CHECK(!r.gfx.running() && r.memory.live == 0 && r.wb.used() == 0);
  CHECK(r.d.bar.peek(g::kCpMecCntl) != 0 && r.d.bar.peek(g::kCpMeCntl) != 0);
  CHECK(r.gfx.kiq_ring() == nullptr && r.gfx.gfx_ring() == nullptr && r.gfx.compute_ring(0) == nullptr);
}

void test_restart_and_one_ring() {
  Rig r;
  CHECK(r.start().ok());
  const int live = r.memory.live;
  const uint32_t slots = r.wb.used();
  const GfxResult again = r.start();
  CHECK(again.ok() && r.memory.live == live && r.wb.used() == slots);   // a second start shuts the first down
  if (!again.ok()) printf("  restart: %s: %s\n", gfx_step_name(again.step), gfx_status_name(again.status));
  // One compute ring: the KIQ takes queue 0 of pipe 3, the queue mask has one bit, the ring is normal priority.
  r.setup.compute_rings = 1;
  CHECK(r.start().ok() && r.gfx.compute_ring_count() == 1 && r.gfx.kiq_queue_index() == 0);
  CHECK(r.d.bar.writes_to(g::kRlcCpSchedulers).back() == 0xB8);
  FakeAmdNavi1xCp* kcp = r.cp(kKiqRingIndex);
  CHECK(kcp != nullptr && kcp->of(0xA2).size() == 1 && kcp->of(0xA0).at(0).words.at(2) == 1 && kcp->of(0xA0).at(0).words.at(3) == 0);
  CHECK(r.gfx.compute_ring(1) == nullptr);
  CHECK(r.memory.live == 1 + 3 + 1 + 3);
}

void test_cyan_skillfish_direct() {
  Rig r(Chip::kCyanSkillfish, 0x13F9);
  CHECK(r.firmware_ok && r.setup.path == LoadPath::kDirect);
  r.d.bar.poke(g::kRlcRlcsBootloadStatus, 0);   // nothing autoloads on the direct path: the RLC is not waited for
  const GfxResult result = r.start();
  CHECK(result.ok());
  // Step 2: GPA mode off in both registers (read-modify-write of bit 3).
  CHECK(r.d.bar.peek(g::kCpcPspDebug) == kGpaOverride && r.d.bar.peek(g::kCpgPspDebug) == kGpaOverride);
  // The RLC microcode through the GPM port, its version last (v2.0 image, version 0xD).
  const std::vector<uint64_t> addr = r.d.bar.writes_to(g::kRlcGpmUcodeAddr);
  CHECK(addr.size() == 2 && addr[0] == kRlcGpmLoadAddress && addr[1] == 0xD);
  CHECK(r.d.bar.writes_to(g::kRlcGpmUcodeData).size() == 4096 / 4);
  // Four engines' code in VRAM, each instruction cache pointed at its copy, the code bytes those of the image.
  uint32_t code_buffers = 0;
  for (const FakeMemory::Allocation& a : r.memory.log) code_buffers += a.placement == fw::Placement::Vram && (a.bytes == 0x1000 || a.bytes == 0x2000);
  CHECK(code_buffers == 4);
  const uint64_t pfp = uint64_t{static_cast<uint32_t>(r.d.bar.peek(g::kCpPfpIcBaseHi))} << 32 |
                       static_cast<uint32_t>(r.d.bar.peek(g::kCpPfpIcBaseLo));
  const uint32_t* code = r.memory.host(pfp);
  CHECK(pfp >= kVramGpu && code != nullptr && code[0] == 0x01010101u);
  const uint64_t mec = uint64_t{static_cast<uint32_t>(r.d.bar.peek(g::kCpCpcIcBaseHi))} << 32 |
                       static_cast<uint32_t>(r.d.bar.peek(g::kCpCpcIcBaseLo));
  CHECK(r.memory.host(mec) != nullptr && r.memory.host(mec)[0] == 0x04040404u);
  CHECK(r.d.bar.writes_to(g::kCpHypPfpUcodeAddr).back() == 0x10 && r.d.bar.writes_to(g::kCpMecMe1UcodeAddr).back() == 0x13);
  // No TCP fix-up on Cyan Skillfish; the rings run as on the PSP path.
  CHECK(r.d.bar.writes_to(g::kUtcl1Utcl0InvreqDisable).empty() && r.gfx.compute_ring_count() == 8);
  // A direct path without its images is refused before anything is written.
  Rig s(Chip::kCyanSkillfish, 0x13F9);
  GfxSetup bad = s.setup;
  bad.path = LoadPath::kDirect;
  AmdNavi1xFirmware empty(s.heap);
  bad.firmware = &empty;
  const GfxResult refused = s.gfx.start(bad);
  CHECK(refused.step == GfxStep::kArguments && refused.status == GfxStatus::kBadArgument && s.memory.count == 0 && s.d.cam_data.empty());
}

void test_bad_arguments() {
  Rig r;
  GfxSetup s = r.setup;
  s.chip = nullptr;
  CHECK(r.gfx.start(s).step == GfxStep::kArguments);
  s = r.setup;
  s.firmware = nullptr;
  CHECK(r.gfx.start(s).step == GfxStep::kArguments);
  s = r.setup;
  s.compute_rings = 0;
  CHECK(r.gfx.start(s).step == GfxStep::kArguments);
  s.compute_rings = 9;
  CHECK(r.gfx.start(s).step == GfxStep::kArguments);
  CHECK(r.memory.count == 0 && r.d.bar.writes_to(g::kCpMeCntl).empty());
  // A layout that does not fit: refused at step 5, nothing allocated, the CP untouched.
  s = r.setup;
  s.layout = GcLayout{};
  const GfxResult bad = r.gfx.start(s);
  CHECK(bad.step == GfxStep::kConstants && bad.status == GfxStatus::kBadLayout && r.memory.count == 0);
  CHECK(r.d.bar.writes_to(g::kCpMeCntl).empty() && r.d.bar.writes_to(g::kRlcCsibAddrLo).empty());
}

void test_safe_mode_and_autoload() {
  {
    Rig r;
    r.d.gc.set_gating_enabled(true);   // safe mode is entered only with a gating feature on (6.5)
    r.d.rlc_hangs = true;
    const GfxResult result = r.start();
    CHECK(result.step == GfxStep::kGolden && result.status == GfxStatus::kTimeout && r.memory.count == 0);
  }
  {
    Rig r;
    r.d.bar.poke(g::kRlcRlcsBootloadStatus, 0);   // the RLC never reports BOOTLOAD_COMPLETE
    const uint64_t before = r.d.time.now_us();
    const GfxResult result = r.start();
    CHECK(result.step == GfxStep::kRlc && result.status == GfxStatus::kTimeout);
    CHECK(r.d.time.now_us() - before >= kAutoloadTimeoutUs);
    CHECK(r.memory.live == 0 && r.memory.count == 1);   // the clear-state buffer, given back
    CHECK(r.d.bar.writes_to(g::kCpMeCntl).empty() && !r.gfx.running());
  }
}

void test_cp_never_idle() {
  Rig r;
  r.busy_after_halt = true;
  const GfxResult result = r.start();
  CHECK(result.step == GfxStep::kCpHalt && result.status == GfxStatus::kTimeout);
  CHECK(r.memory.live == 0 && r.wb.used() == 0);
  // Shutdown halted the engines again.
  CHECK(r.d.bar.peek(g::kCpMeCntl) != 0 && r.d.bar.peek(g::kCpMecCntl) != 0);
}

void test_dead_kiq() {
  Rig r;
  r.hang[kKiqRingIndex] = true;
  const GfxResult result = r.start();
  CHECK(result.step == GfxStep::kComputeRings && result.status == GfxStatus::kTimeout);
  CHECK(r.memory.live == 0 && r.wb.used() == 0 && !r.gfx.running());
}

void test_compute_ring_fails() {
  Rig r;
  r.hang[5] = true;
  const GfxResult result = r.start();
  CHECK(result.step == GfxStep::kRingTest && result.status == GfxStatus::kRingFailed && result.ring == 5);
  CHECK(r.memory.live == 0 && r.wb.used() == 0);
  Rig s;
  s.hang[kGfxRingIndex] = true;
  const GfxResult gfx = s.start();
  CHECK(gfx.step == GfxStep::kRingTest && gfx.ring == kGfxRingIndex);
}

void test_every_allocation_fails() {
  Rig full;
  CHECK(full.start().ok());
  const uint32_t total = full.memory.count;
  CHECK(total == 29);
  for (uint32_t n = 0; n < total; ++n) {
    Rig r;
    r.memory.fail_at = n;
    const GfxResult result = r.start();
    CHECK(result.status == GfxStatus::kNoMemory);
    const GfxStep expected = n == 0 ? GfxStep::kClearState : n <= 3 ? GfxStep::kKiq : n == 4 ? GfxStep::kGfxRing : GfxStep::kComputeRings;
    CHECK(result.step == expected);
    if (result.step != expected) printf("  allocation %u: %s\n", n, gfx_step_name(result.step));
    CHECK(r.memory.live == 0 && r.wb.used() == 0 && !r.gfx.running());
  }
}

}  // namespace

int main() {
  test_kiq_queue();
  test_names();
  test_navi10_psp();
  test_restart_and_one_ring();
  test_cyan_skillfish_direct();
  test_bad_arguments();
  test_safe_mode_and_autoload();
  test_cp_never_idle();
  test_dead_kiq();
  test_compute_ring_fails();
  test_every_allocation_fails();
  if (g_failed != 0) {
    printf("AmdNavi1xGfxTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdNavi1xGfxTest: all passed\n");
  return 0;
}
