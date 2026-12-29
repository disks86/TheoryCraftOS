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

// Host test of the GC 10.3 direct firmware path (AmdNavi2xDirectLoad; docs/Hardware/AMD/Navi2x.md 7.3 step 3, Navi1x.md 7.6, 7.8 and
// 10.8) against a register model. Register offsets are the MMIO byte offsets of Navi2x.KernelRegisters.md, written here by hand: GPA mode
// off only with the SMU running, the RLC load order, the instruction-cache load of PFP, CE, ME and MEC (invalidate and its completion,
// BASE_CNTL fields with the other bits kept, the buffer address, the jump table through the port), SDMA per instance in the hypervisor
// block (instances 2 and 3 of Navi 21 in segment 2 for F32_CNTL), and the failure paths.
#include <stdio.h>
#include <string.h>
#include <memory>
#include <string>
#include <vector>
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xDirectLoad.hpp"
#include "RegisterModel.hpp"

using namespace hardware::amd_navi2x;
using drivertest::RegisterModel;
namespace fw = hardware::amd_fw;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

using Bytes = std::vector<uint8_t>;

// Navi2x.KernelRegisters.md MMIO offsets.
constexpr uint64_t kCpgPspDebug = 0x3F040, kCpcPspDebug = 0x3F044;
constexpr uint64_t kRlcCntl = 0x3B000, kRlcPgCntl = 0x3B10C, kRlcCgcgCglsCtrl = 0x3B124, kRlcSpmMcCntl = 0x3B1C4;
constexpr uint64_t kCsibLo = 0x3B288, kCsibHi = 0x3B28C, kCsibLength = 0x3B290;
constexpr uint64_t kGpmUcodeAddr = 0x3ED84, kGpmUcodeData = 0x3ED88;
constexpr uint64_t kCpMeCntl = 0x086D8, kCpMecCntl = 0x086D4;
struct Engine {
  CpEngine engine;
  uint64_t base_lo, base_hi, base_cntl, op_cntl, ucode_addr, ucode_data;
};
constexpr Engine kEngines[] = {
    {CpEngine::kPfp, 0x3E100, 0x3E104, 0x3E108, 0x3E10C, 0x3E050, 0x3E054},
    {CpEngine::kCe, 0x3E120, 0x3E124, 0x3E128, 0x3E12C, 0x3E060, 0x3E064},
    {CpEngine::kMe, 0x3E110, 0x3E114, 0x3E118, 0x3E11C, 0x3E058, 0x3E05C},
    {CpEngine::kMec, 0x3E130, 0x3E134, 0x3E138, 0x3E13C, 0x3E068, 0x3E06C},
};
// SDMA: F32_CNTL segment 0 offset 0x2A (instance 1 + 0x600 dwords; Navi 21 instances 2 and 3 in segment 2 base 0x1C000, + 0x400);
// UCODE_ADDR / DATA segment 1 0x5880 / 0x5881 + 0x20 per instance (5.2).
uint64_t sdma_f32(uint32_t instance) {
  static const uint64_t kWord[] = {0x1260 + 0x2A, 0x1260 + 0x2A + 0x600, 0x1C000 + 0x2A, 0x1C000 + 0x2A + 0x400};
  return kWord[instance] * 4;
}
uint64_t sdma_ucode_addr(uint32_t instance) { return (0xA000 + 0x5880 + 0x20 * uint64_t{instance}) * 4; }

class Memory final : public IFwMemory {
 public:
  void hdp_flush() override { ++flushes; }
  void hdp_invalidate() override {}
  bool allocate(uint64_t bytes, uint64_t alignment, fw::Placement placement, fw::GpuBuffer* out) override {
    if (fail) return false;
    auto b = std::make_unique<Bytes>(bytes, 0xEE);
    out->cpu = ByteView(b->data(), b->size());
    out->gpu_address = next;
    out->in_vram = placement == fw::Placement::Vram;
    out->cookie = buffers.size();
    next += (bytes + alignment - 1) & ~(alignment - 1);
    placements.push_back(placement);
    alignments.push_back(alignment);
    buffers.push_back(std::move(b));
    live++;
    return true;
  }
  void release(fw::GpuBuffer& buffer) override {
    if (!buffer.valid()) return;
    live--;
    buffer = fw::GpuBuffer{};
  }
  uint64_t vram_bytes() const override { return 8ull << 30; }
  int flushes = 0, live = 0;
  bool fail = false;
  uint64_t next = 0x0000008012340000ull;
  std::vector<std::unique_ptr<Bytes>> buffers;
  std::vector<fw::Placement> placements;
  std::vector<uint64_t> alignments;
};

Navi2xIdentity navi21() {
  Navi2xIdentity id;
  id.chip = Chip::kNavi21;
  id.info = chip_info(Chip::kNavi21);
  id.sdma_instances = 4;
  return id;
}

struct Rig {
  Rig() : bar("bar", 0x80000), mmio(bar, time), gfx(mmio, *id.info), loader(gfx, id, memory) {
    // Every instruction cache reports the invalidation complete when it is asked for.
    for (const Engine& e : kEngines) {
      const uint64_t op = e.op_cntl;
      bar.define(op).on_write([this, op](uint64_t value) {
        if ((value & 1) && complete_caches) bar.poke(op, value | 2);
      });
    }
  }
  Navi2xIdentity id = navi21();
  RegisterModel bar;
  drivertest::FakeDriverTime time;
  hardware::amd_core::AmdCoreMmio mmio;
  AmdNavi2xGfx gfx;
  Memory memory;
  AmdNavi2xDirectLoad loader;
  bool complete_caches = true;
};

Bytes words(std::initializer_list<uint32_t> values) {
  Bytes b;
  for (uint32_t v : values) {
    for (int i = 0; i < 4; ++i) b.push_back(static_cast<uint8_t>(v >> (8 * i)));
  }
  return b;
}
ConstByteView view(const Bytes& b) { return ConstByteView(b.data(), b.size()); }
void put32(Bytes& b, size_t at, uint32_t value) {
  for (int i = 0; i < 4; ++i) b[at + i] = static_cast<uint8_t>(value >> (8 * i));
}
Bytes make_file(uint16_t major, uint16_t minor, uint32_t version, const std::vector<uint32_t>& ext, const Bytes& payload) {
  Bytes f(256, 0);
  f.insert(f.end(), payload.begin(), payload.end());
  put32(f, 0, static_cast<uint32_t>(f.size()));
  put32(f, 4, 256);
  f[8] = static_cast<uint8_t>(major);
  f[10] = static_cast<uint8_t>(minor);
  put32(f, 16, version);
  put32(f, 20, static_cast<uint32_t>(payload.size()));
  put32(f, 24, 256);
  for (size_t i = 0; i < ext.size(); ++i) put32(f, 32 + 4 * i, ext[i]);
  return f;
}

void test_gpa_mode() {
  Rig rig;
  rig.bar.poke(kCpcPspDebug, 0x11);
  rig.bar.poke(kCpgPspDebug, 0x40);
  CHECK(rig.loader.disable_gpa_mode(false) == DirectLoadStatus::kSmuNotRunning);
  CHECK_EQ(rig.bar.write_count(), 0);
  CHECK(rig.loader.disable_gpa_mode(true) == DirectLoadStatus::kOk);
  CHECK(rig.bar.wrote_in_order({{kCpcPspDebug, 0x19}, {kCpgPspDebug, 0x48}}));   // bit 3 set, the rest kept; CPC first
  CHECK(std::string(direct_load_status_name(DirectLoadStatus::kSmuNotRunning)) == "SMU not running");
}

void test_rlc() {
  Rig rig;
  rig.bar.poke(kRlcCntl, 1);           // running
  rig.bar.poke(kRlcPgCntl, 0x1234);
  rig.bar.poke(kRlcCgcgCglsCtrl, 0x3F);
  const Bytes code = words({0x11111111, 0x22222222, 0x33333333});
  const uint64_t csb = 0x0000008000123400ull;
  CHECK(rig.loader.load_rlc(view(code), 0x80, csb, 0x2000, false) == DirectLoadStatus::kOk);
  CHECK(rig.bar.wrote_in_order({{kCsibHi, 0x80}, {kCsibLo, 0x00123400}, {kCsibLength, 0x2000}, {kRlcCntl, 0}, {kRlcCgcgCglsCtrl, 0},
                                {kRlcPgCntl, 0}, {kGpmUcodeAddr, 0x2000}, {kGpmUcodeData, 0x11111111}, {kGpmUcodeData, 0x22222222},
                                {kGpmUcodeData, 0x33333333}, {kGpmUcodeAddr, 0x80}, {kCsibHi, 0x80}, {kCsibLo, 0x00123400},
                                {kCsibLength, 0x2000}}));
  CHECK_EQ(rig.bar.peek(kRlcSpmMcCntl) & 0xF, 0xF);     // the SPM VMID
  CHECK_EQ(rig.bar.peek(kRlcCntl) & 1, 1);              // started again
  CHECK_EQ(rig.bar.peek(kRlcPgCntl), 1u << 23);         // GFXOFF not used: the SMU handshake disable, after PG_CNTL = 0
  CHECK_EQ(rig.bar.writes_to(kGpmUcodeData).size(), 3);
  // Refusals write nothing.
  rig.bar.clear_log();
  CHECK(rig.loader.load_rlc(view(code), 0x80, csb, 0, false) == DirectLoadStatus::kBadArgument);
  CHECK(rig.loader.load_rlc(view(code), 0x80, 1ull << 48, 0x100, false) == DirectLoadStatus::kBadArgument);
  const Bytes odd = {1, 2, 3, 4, 5};
  CHECK(rig.loader.load_rlc(view(odd), 0x80, csb, 0x100, false) == DirectLoadStatus::kBadImage);
  CHECK(rig.loader.load_rlc(ConstByteView(), 0x80, csb, 0x100, false) == DirectLoadStatus::kBadImage);
  CHECK_EQ(rig.bar.write_count(), 0);
  // From its file (RLC v2.0: the payload is the microcode, the version from the common header).
  std::vector<uint32_t> ext(18, 0);
  const Bytes file = make_file(2, 0, 0x5B, ext, code);
  CHECK(rig.loader.load_rlc_file(view(file), csb, 0x100, true) == DirectLoadStatus::kOk);
  CHECK(rig.bar.writes_to(kGpmUcodeAddr) == (std::vector<uint64_t>{0x2000, 0x5B}));
  Bytes cut = file;
  cut.pop_back();
  rig.bar.clear_log();
  CHECK(rig.loader.load_rlc_file(view(cut), csb, 0x100, true) == DirectLoadStatus::kBadImage);
  CHECK_EQ(rig.bar.write_count(), 0);
}

void test_cp_engines() {
  for (const Engine& e : kEngines) {
    Rig rig;
    rig.bar.poke(e.base_cntl, 0x0280010Fu | (1u << 23));   // VMID 0xF, EXE_DISABLE, CACHE_POLICY 2, and bit 8 that must survive
    Bytes code(0x1100, 0);
    for (size_t i = 0; i < code.size(); ++i) code[i] = static_cast<uint8_t>(i * 7 + static_cast<int>(e.engine));
    const Bytes jt = words({0xA0, 0xA1, 0xA2, 0xA3});
    CHECK(rig.loader.load_cp(e.engine, view(code), view(jt), 0x1234) == DirectLoadStatus::kOk);
    const fw::GpuBuffer& b = rig.loader.cache_buffer(e.engine);
    CHECK(b.valid() && b.cpu.size() == 0x2000 && (b.gpu_address & 0xFFF) == 0);   // rounded up to whole pages
    CHECK(memcmp(b.cpu.data(), code.data(), code.size()) == 0);
    CHECK(rig.memory.placements.back() == fw::Placement::Vram && rig.memory.alignments.back() == 4096);
    CHECK(rig.memory.flushes == 1);
    CHECK_EQ(rig.bar.peek(e.op_cntl) & 3, 3);   // invalidated, completed
    CHECK_EQ(rig.bar.peek(e.base_cntl), 0x00000110u);   // VMID 0, policy 0, execution on, clamp on; bit 8 kept
    CHECK_EQ(rig.bar.peek(e.base_lo), static_cast<uint32_t>(b.gpu_address) & 0xFFFFF000u);
    CHECK_EQ(rig.bar.peek(e.base_hi), b.gpu_address >> 32);
    CHECK(rig.bar.writes_to(e.ucode_addr) == (std::vector<uint64_t>{0, 0x1234}));
    CHECK(rig.bar.writes_to(e.ucode_data) == (std::vector<uint64_t>{0xA0, 0xA1, 0xA2, 0xA3}));
    CHECK(rig.bar.wrote_in_order({{e.op_cntl, 1}, {e.base_lo, static_cast<uint32_t>(b.gpu_address) & 0xFFFFF000u},
                                  {e.ucode_addr, 0}, {e.ucode_data, 0xA0}, {e.ucode_addr, 0x1234}}));
    // A second load gives the first buffer back.
    CHECK(rig.loader.load_cp(e.engine, view(code), view(jt), 0x1235) == DirectLoadStatus::kOk);
    CHECK_EQ(rig.memory.live, 1);
    // The cache never completes the invalidation: a time-out, no address programmed.
    rig.complete_caches = false;
    rig.bar.poke(e.op_cntl, 0);
    rig.bar.clear_log();
    CHECK(rig.loader.load_cp(e.engine, view(code), view(jt), 1) == DirectLoadStatus::kTimeout);
    CHECK(rig.bar.writes_to(e.base_lo).empty() && rig.bar.writes_to(e.ucode_addr).empty());
    // A device that is gone.
    rig.bar.set_dead(true);
    CHECK(rig.loader.load_cp(e.engine, view(code), view(jt), 1) == DirectLoadStatus::kDeviceLost);
    rig.bar.set_dead(false);
    // No memory; images that are not whole dwords.
    rig.memory.fail = true;
    CHECK(rig.loader.load_cp(e.engine, view(code), view(jt), 1) == DirectLoadStatus::kNoMemory);
    rig.memory.fail = false;
    const Bytes odd = {1, 2, 3};
    CHECK(rig.loader.load_cp(e.engine, view(odd), view(jt), 1) == DirectLoadStatus::kBadImage);
    CHECK(rig.loader.load_cp(e.engine, view(code), view(odd), 1) == DirectLoadStatus::kBadImage);
  }
  // The engine helpers: halts first, then each file (gfx v1.0: feature, jt offset, jt size; the jump table is the payload's tail).
  Rig rig;
  const Bytes payload = words({1, 2, 3, 4, 0xB0, 0xB1});
  const Bytes pfp = make_file(1, 0, 0x62, {0x20, 4, 2}, payload);
  const Bytes ce = make_file(1, 0, 0x25, {0x20, 4, 2}, payload);
  const Bytes me = make_file(1, 0, 0x40, {0x20, 4, 2}, payload);
  CHECK(rig.loader.load_graphics(view(pfp), view(ce), view(me)) == DirectLoadStatus::kOk);
  const uint32_t halts = (1u << 24) | (1u << 26) | (1u << 28);
  CHECK_EQ(rig.bar.peek(kCpMeCntl) & halts, halts);
  CHECK(rig.bar.writes_to(kEngines[0].ucode_data) == (std::vector<uint64_t>{0xB0, 0xB1}));
  CHECK(rig.bar.writes_to(kEngines[1].ucode_addr) == (std::vector<uint64_t>{0, 0x25}));
  CHECK(rig.bar.writes_to(kEngines[2].ucode_addr) == (std::vector<uint64_t>{0, 0x40}));
  CHECK(memcmp(rig.loader.cache_buffer(CpEngine::kPfp).cpu.data(), payload.data(), payload.size()) == 0);   // the whole payload
  const Bytes mec = make_file(1, 0, 0x6B, {0x20, 4, 2}, payload);
  CHECK(rig.loader.load_compute(view(mec)) == DirectLoadStatus::kOk);
  CHECK_EQ(rig.bar.peek(kCpMecCntl), (1u << 28) | (1u << 30));   // MEC_ME1_HALT and MEC_ME2_HALT
  CHECK(rig.bar.writes_to(kEngines[3].ucode_addr) == (std::vector<uint64_t>{0, 0x6B}));
  // A malformed file stops the graphics sequence at that engine.
  Bytes bad_ce = ce;
  put32(bad_ce, 32 + 8, 100);   // jt_size past the payload
  rig.bar.clear_log();
  CHECK(rig.loader.load_graphics(view(pfp), view(bad_ce), view(me)) == DirectLoadStatus::kBadImage);
  CHECK(rig.bar.writes_to(kEngines[2].ucode_addr).empty());   // ME was not reached
}

void test_sdma() {
  Rig rig;
  const Bytes image = words({0xC0, 0xC1, 0xC2});
  for (uint32_t instance = 0; instance < 4; ++instance) {
    rig.bar.poke(sdma_f32(instance), 0x100);
    rig.bar.clear_log();
    CHECK(rig.loader.load_sdma(instance, view(image), 0x4C) == DirectLoadStatus::kOk);
    CHECK_EQ(rig.bar.peek(sdma_f32(instance)), 0x101);   // HALT set, the rest kept
    CHECK(rig.bar.writes_to(sdma_ucode_addr(instance)) == (std::vector<uint64_t>{0, 0x4C}));
    CHECK(rig.bar.writes_to(sdma_ucode_addr(instance) + 4) == (std::vector<uint64_t>{0xC0, 0xC1, 0xC2}));
    CHECK(rig.bar.wrote_in_order({{sdma_f32(instance), 0x101}, {sdma_ucode_addr(instance), 0}, {sdma_ucode_addr(instance) + 4, 0xC0},
                                  {sdma_ucode_addr(instance), 0x4C}}));
  }
  rig.bar.clear_log();
  CHECK(rig.loader.load_sdma(4, view(image), 1) == DirectLoadStatus::kBadArgument);
  const Bytes odd = {1, 2};
  CHECK(rig.loader.load_sdma(0, view(odd), 1) == DirectLoadStatus::kBadImage);
  CHECK_EQ(rig.bar.write_count(), 0);
  // A two-instance chip has no instance 2.
  Rig two;
  two.id.sdma_instances = 2;
  CHECK(two.loader.load_sdma(2, view(image), 1) == DirectLoadStatus::kBadArgument);
  // The file form: the common header's payload and version.
  const Bytes file = make_file(1, 0, 0x50, {0, 0, 0, 0}, image);
  CHECK(rig.loader.load_sdma_file(1, view(file)) == DirectLoadStatus::kOk);
  CHECK(rig.bar.writes_to(sdma_ucode_addr(1)) == (std::vector<uint64_t>{0, 0x50}));
  Bytes cut = file;
  cut.resize(20);
  CHECK(rig.loader.load_sdma_file(1, view(cut)) == DirectLoadStatus::kBadImage);
}

// The file forms take untrusted firmware files: every truncation is refused, and every single-bit flip either loads or is refused
// without a read outside the file (the sanitizers watch).
void test_file_truncation_and_flips() {
  const Bytes payload = words({1, 2, 3, 4, 0xB0, 0xB1});
  const Bytes cp = make_file(1, 0, 0x62, {0x20, 4, 2}, payload);
  const Bytes sdma = make_file(1, 0, 0x50, {0, 0, 0, 0}, words({0xC0, 0xC1, 0xC2}));
  for (size_t n = 0; n < cp.size(); ++n) {
    Rig rig;
    Bytes cut(cp.begin(), cp.begin() + static_cast<long>(n));
    CHECK(rig.loader.load_cp_file(CpEngine::kPfp, view(cut)) != DirectLoadStatus::kOk);
  }
  for (size_t n = 0; n < sdma.size(); ++n) {
    Rig rig;
    Bytes cut(sdma.begin(), sdma.begin() + static_cast<long>(n));
    CHECK(rig.loader.load_sdma_file(0, view(cut)) != DirectLoadStatus::kOk);
  }
  for (size_t bit = 0; bit < 64 * 8; ++bit) {
    Rig rig;
    Bytes a = cp, b = sdma;
    if (bit / 8 < a.size()) a[bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
    if (bit / 8 < b.size()) b[bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
    (void)rig.loader.load_cp_file(CpEngine::kMec, view(a));
    (void)rig.loader.load_sdma_file(0, view(b));
  }
}

}  // namespace

int main() {
  test_gpa_mode();
  test_rlc();
  test_cp_engines();
  test_sdma();
  test_file_truncation_and_flips();
  if (g_failed) {
    printf("AmdNavi2xDirectLoadTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdNavi2xDirectLoadTest: all passed\n");
  return 0;
}
