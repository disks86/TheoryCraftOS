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

// Host test of the Carrizo GPR initialisation of docs/Hardware/AMD/VolcanicIslandsPolaris.md 16.2 against tests/FakeAmdPolarisCp.hpp:
// the GFX8 instruction words of the two shaders (formats and GFX8 opcodes of GcnShaderIsa.md), the register table of each pass, the IB
// layout (commands, then the shaders on 256-byte boundaries), the three dispatches as the CP model records them with the shader they
// point at, the EDC mode and configuration writes and the 25 counter reads, and every refusal and failure (other chips, a ring that is
// not running, small or misaligned memory, a stalled CP).
#include <stdio.h>
#include <string.h>
#include <atomic>
#include <vector>
#include "DmaArena.hpp"
#include "FakeAmdPolarisCp.hpp"
#include "FakeAmdPolarisGpu.hpp"
#include "FakeAmdPolarisVram.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisGprInit.hpp"

using namespace hardware::amd_polaris;
using fakepolaris::FakeAmdPolarisCp;
using fakepolaris::FakeAmdPolarisCpBar;
using fakepolaris::FakeAmdPolarisCpDoorbells;
using fakepolaris::FakeAmdPolarisGpu;
using fakepolaris::FakeAmdPolarisVram;

static std::atomic<int> g_failed{0};
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

constexpr uint64_t kGartStart = 0xFFF0000000ull;
constexpr uint64_t kGartBytes = 256ull << 20;

GfxConfig config_of(Chip chip) {
  GfxConfig config;
  BiosGfxCounts bios{4, 1, 2, 8, 9, 8};
  if (!gfx_config(chip_info(chip), chip_info(chip).apu || chip == Chip::Topaz || chip == Chip::Tonga || chip == Chip::Fiji ? nullptr : &bios,
                  &config)) {
    printf("FAILED: gfx_config\n");
  }
  return config;
}

// As in AmdPolarisCpTest: the register model behind the CP BAR, the GART, the CP model, the driver's CP and its ring memory.
struct Machine {
  explicit Machine(Chip chip)
      : gpu(chip_info(chip).apu),
        cp_model(gpu, gart),
        bar(gpu, cp_model),
        access(bar, time, chip_info(chip)),
        table(kGartBytes / 4096 * 8),
        gart(access, table, 0xF400000000ull, GartPlacement{kGartStart, kGartBytes}, 0x9000),
        doorbells(cp_model),
        cp(access, &doorbells),
        gfx(config_of(chip)) {
    if (!gart.initialize()) printf("FAILED: GART initialize\n");
    gpu.poke(reg::kGrbmStatus2, kGrbmStatus2Idle);
    cp_model.check_mec_range = chip != Chip::Topaz && chip != Chip::Tonga;
  }
  drivertest::FakeDriverTime time;
  FakeAmdPolarisGpu gpu;
  FakeAmdPolarisCp cp_model;
  FakeAmdPolarisCpBar bar;
  AmdPolarisAccess access;
  FakeAmdPolarisVram table;
  AmdPolarisGart gart;
  FakeAmdPolarisCpDoorbells doorbells;
  AmdPolarisCp cp;
  GfxConfig gfx;
  drivertest::DmaArena arena;
  AmdPolarisCpRingMemory graphics_memory, kiq_memory, compute_memory[kMaxKernelComputeRings];
  CpRingConfig compute_configs[kMaxKernelComputeRings];

  CpStatus bring_up() {
    if (cp.assign() != CpStatus::Done) return CpStatus::NoQueue;
    if (graphics_memory.allocate(arena, gart, false) != VmResult::Done || kiq_memory.allocate(arena, gart, true) != VmResult::Done) {
      return CpStatus::BadArgument;
    }
    for (uint32_t i = 0; i < cp.compute_count(); ++i) {
      if (compute_memory[i].allocate(arena, gart, true) != VmResult::Done) return CpStatus::BadArgument;
      compute_configs[i] = compute_memory[i].config();
    }
    CpStartConfig c;
    c.gfx = &gfx;
    c.raster = default_raster_config(access.info().chip);
    c.graphics = &graphics_memory.config();
    c.kiq = &kiq_memory.config();
    c.compute = ArrayView<const CpRingConfig>(compute_configs, cp.compute_count());
    return cp.start(c);
  }
};

void test_shaders() {
  // v_mov_b32 v5, s5: VOP1 0b0111111, vdst 5, op 1, src0 5.
  CHECK_EQ(gfx8_v_mov_b32(5, 5), 0x7E0A0205u);
  CHECK_EQ(gfx8_v_mov_b32(63, 3), 0x7E7E0203u);
  // s_mov_b32 s12, s2: SOP1 0b101111101, sdst 12, op 0, ssrc0 2.
  CHECK_EQ(gfx8_s_mov_b32(12, 2), 0xBE8C0002u);
  CHECK_EQ(kGfx8SEndpgm, 0xBF810000u);
  CHECK_EQ(kGfx8SWaitcntAll, 0xBF8CF000u);
  uint32_t v[kGprInitVgprs + 2];
  CHECK_EQ(gpr_init_vgpr_shader(ArrayView<uint32_t>(v, kGprInitVgprs + 2)), kGprInitVgprs + 2);
  bool written[kGprInitVgprs] = {};
  for (uint32_t i = 0; i < kGprInitVgprs; ++i) {
    CHECK_EQ(v[i] >> 25, 0x3F);
    CHECK_EQ((v[i] >> 9) & 0xFF, 1);
    CHECK((v[i] & 0x1FF) < kGprInitUserSgprs);   // a user-data SGPR
    written[(v[i] >> 17) & 0xFF] = true;
  }
  for (const bool w : written) CHECK(w);
  CHECK_EQ(v[kGprInitVgprs + 1], kGfx8SEndpgm);
  uint32_t small[10];
  CHECK_EQ(gpr_init_vgpr_shader(ArrayView<uint32_t>(small, 10)), 0);
  uint32_t s[kGprInitSgprs + 4];
  CHECK_EQ(gpr_init_sgpr_shader(ArrayView<uint32_t>(s, kGprInitSgprs + 4)), kGprInitSgprs + 4);
  CHECK_EQ(gpr_init_sgpr_shader(ArrayView<uint32_t>(s, kGprInitSgprs + 3)), 0);
  bool sgpr[128] = {};
  for (uint32_t i = 0; i < kGprInitSgprs + 2; ++i) {
    CHECK_EQ(s[i] >> 23, 0x17D);
    sgpr[(s[i] >> 16) & 0x7F] = true;
  }
  for (uint32_t i = 0; i < kGprInitSgprs; ++i) CHECK(sgpr[i]);
  CHECK(sgpr[kGfx8VccLo] && sgpr[kGfx8VccHi]);
  // The user-data registers are copied before they are overwritten.
  CHECK_EQ(s[0] & 0xFF, 0);
  CHECK_EQ((s[kGprInitSgprs - kGprInitUserSgprs] >> 16) & 0x7F, 0);
}

void test_registers() {
  GprPassRegister r[kGprPassRegisters];
  gpr_pass_registers(GprPass::Vgpr, r);
  CHECK(r[0].index == reg::kComputeStaticThreadMgmtSe0 && r[0].value == 0xFFFFFFFFu);
  CHECK(r[1].index == reg::kComputeResourceLimits && r[1].value == 0x1000000);
  CHECK(r[2].index == reg::kComputeNumThreadX && r[2].value == 1024);
  CHECK(r[5].index == reg::kComputePgmRsrc1 && r[5].value == 0x100004F);
  CHECK(r[6].index == reg::kComputePgmRsrc2 && r[6].value == 20);
  CHECK(r[16].index == reg::kComputeUserData0 + 9 && r[16].value == 0xEDCEDC09u);
  gpr_pass_registers(GprPass::Sgpr1, r);
  CHECK(r[0].value == 0x0F && r[2].value == 1280 && r[5].value == 0x240);
  gpr_pass_registers(GprPass::Sgpr2, r);
  CHECK(r[0].value == 0xF0 && r[2].value == 1280 && r[3].value == 1 && r[4].value == 1);
  // RSRC1 allocations: VGPRS field 0xF -> 64 VGPRs; SGPRS field 9 -> 80 SGPRs; RSRC2 USER_SGPR (bits 5:1) 10.
  CHECK_EQ(((kGprInitVgprRsrc1 & 0x3F) + 1) * 4, kGprInitVgprs);
  CHECK_EQ((((kGprInitSgprRsrc1 >> 6) & 0xF) + 1) * 8, kGprInitSgprs);
  CHECK_EQ((kGprInitRsrc2 >> 1) & 0x1F, kGprInitUserSgprs);
}

void test_layout() {
  std::vector<uint32_t> ib(kGprInitIbBytes / 4, 0xDEADDEADu);
  GprInitLayout layout;
  CHECK(!build_gpr_init_ib(ArrayView<uint32_t>(ib.data(), ib.size()), 0x1000080, &layout));   // not 256-byte aligned
  CHECK(!build_gpr_init_ib(ArrayView<uint32_t>(ib.data(), 64), 0x1000000, &layout));          // too small
  CHECK(build_gpr_init_ib(ArrayView<uint32_t>(ib.data(), ib.size()), 0x1000000, &layout));
  CHECK_EQ(layout.command_dwords % kPm4IbAlignDwords, 0);
  CHECK_EQ(layout.vgpr_offset % 256, 0);
  CHECK_EQ(layout.sgpr_offset % 256, 0);
  CHECK(layout.vgpr_offset >= layout.command_dwords * 4 && layout.vgpr_offset - layout.command_dwords * 4 < 256);
  CHECK(layout.sgpr_offset >= layout.vgpr_offset + (kGprInitVgprs + 2) * 4);
  CHECK(layout.total_bytes <= kGprInitIbBytes);
  CHECK_EQ(ib[layout.vgpr_offset / 4], gfx8_v_mov_b32(0, 0));
  CHECK_EQ(ib[layout.sgpr_offset / 4 + kGprInitSgprs + 3], kGfx8SEndpgm);
  for (uint32_t i = layout.command_dwords; i < layout.vgpr_offset / 4; ++i) CHECK_EQ(ib[i], 0);   // a gap before the first shader is zero
  for (uint32_t i = layout.vgpr_offset / 4 + kGprInitVgprs + 2; i < layout.sgpr_offset / 4; ++i) CHECK_EQ(ib[i], 0);
  CHECK(layout.command_dwords == 192 && layout.vgpr_offset == 768 && layout.sgpr_offset == 1280 && layout.total_bytes == 1616);
  CHECK(layout.total_bytes <= kGprInitImageDwords * 4);
  CHECK(build_gpr_init_ib(ArrayView<uint32_t>(ib.data(), kGprInitImageDwords), 0x1000000, &layout));
}

void test_run() {
  Machine m(Chip::Carrizo);
  CHECK(m.bring_up() == CpStatus::Done);
  AmdPolarisGartBuffer ib;
  CHECK(ib.allocate(m.arena, m.gart, kGprInitIbBytes) == VmResult::Done);
  m.gpu.poke(reg::kGbEdcMode, 0x00010000);   // FORCE_SEC_ON_DED kept
  m.gpu.poke(reg::kCcGcEdcConfig, 0x2 | 0x100);
  m.gpu.clear_log();
  CHECK(carrizo_gpr_init(m.access, m.cp.compute(0), ib.view(), ib.gpu_address()) == GprInitStatus::Done);
  // Three dispatches of 8 x 1 x 1 groups with COMPUTE_SHADER_EN, each with its pass's registers and shader.
  const auto d = m.cp_model.dispatches();
  CHECK_EQ(d.size(), 3);
  if (d.size() == 3) {
    const GprPass passes[] = {GprPass::Vgpr, GprPass::Sgpr1, GprPass::Sgpr2};
    for (uint32_t i = 0; i < 3; ++i) {
      CHECK(d[i].x == 8 && d[i].y == 1 && d[i].z == 1 && d[i].initiator == 1);
      GprPassRegister r[kGprPassRegisters];
      gpr_pass_registers(passes[i], r);
      for (const GprPassRegister& x : r) CHECK_EQ(d[i].sh.at(x.index), x.value);
      const uint64_t program = uint64_t{d[i].sh.at(reg::kComputePgmLo)} << 8;
      CHECK_EQ(program % 256, 0);
      CHECK(program >= ib.gpu_address() && program < ib.gpu_address() + kGprInitIbBytes);
      CHECK_EQ(d[i].shader.back(), kGfx8SEndpgm);
      CHECK_EQ(d[i].shader.size(), i == 0 ? kGprInitVgprs + 2 : kGprInitSgprs + 4);
    }
    CHECK_EQ(d[1].sh.at(reg::kComputePgmLo), d[2].sh.at(reg::kComputePgmLo));
  }
  // EDC off during the IB, then on: DED_MODE 2 and PROP_FED over the saved value; DIS_EDC cleared with bit 0 set.
  const auto edc = m.gpu.writes_to(reg::kGbEdcMode);
  CHECK(edc.size() == 2 && edc[0] == 0 && edc[1] == (0x00010000u | (2u << 20) | (1u << 29)));
  CHECK_EQ(m.gpu.peek(reg::kCcGcEdcConfig), 0x101);
  for (const uint32_t counter : kEdcCounters) CHECK_EQ(m.gpu.read_count(counter), 1);
  // The CS partial flush after each dispatch (EVENT_WRITE 0x46 follows DISPATCH_DIRECT 0x15).
  const auto ops = m.cp_model.opcodes();
  uint32_t flushes = 0;
  for (size_t i = 0; i + 1 < ops.size(); ++i) flushes += ops[i] == 0x15 && ops[i + 1] == 0x46;
  CHECK_EQ(flushes, 3);
  CHECK_EQ(m.cp_model.unknown_packets(), 0);
}

void test_failures() {
  // Other chips: nothing.
  for (const Chip chip : {Chip::Stoney, Chip::Tonga, Chip::Polaris10}) {
    Machine m(chip);
    AmdPolarisCpRing ring(m.access, nullptr);
    std::vector<uint8_t> memory(kGprInitIbBytes);
    m.gpu.clear_log();
    CHECK(carrizo_gpr_init(m.access, ring, ByteView(memory.data(), memory.size()), 0x1000000) == GprInitStatus::NotNeeded);
    CHECK(m.gpu.writes().empty());
  }
  Machine m(Chip::Carrizo);
  std::vector<uint8_t> memory(kGprInitIbBytes);
  {
    // The ring is not running: busy, nothing written.
    AmdPolarisCpRing ring(m.access, nullptr);
    m.gpu.clear_log();
    CHECK(carrizo_gpr_init(m.access, ring, ByteView(memory.data(), memory.size()), 0x1000000) == GprInitStatus::Busy);
    CHECK(m.gpu.writes().empty());
  }
  CHECK(m.bring_up() == CpStatus::Done);
  AmdPolarisGartBuffer ib;
  CHECK(ib.allocate(m.arena, m.gart, kGprInitIbBytes) == VmResult::Done);
  m.gpu.clear_log();
  CHECK(carrizo_gpr_init(m.access, m.cp.compute(0), ib.view().first(1024), ib.gpu_address()) == GprInitStatus::BadArgument);
  CHECK(carrizo_gpr_init(m.access, m.cp.compute(0), ib.view(), ib.gpu_address() + 64) == GprInitStatus::BadArgument);
  CHECK(carrizo_gpr_init(m.access, m.cp.graphics(), ib.view(), ib.gpu_address()) == GprInitStatus::Busy);   // not a compute ring
  CHECK(m.gpu.writes_to(reg::kGbEdcMode).empty());
  // A stalled CP: the fence never comes; GB_EDC_MODE is restored and EDC stays off.
  m.gpu.poke(reg::kGbEdcMode, 0x5);
  m.cp_model.stalled = true;
  CHECK(carrizo_gpr_init(m.access, m.cp.compute(0), ib.view(), ib.gpu_address(), 1000) == GprInitStatus::Failed);
  CHECK(m.gpu.writes_to(reg::kGbEdcMode) == std::vector<uint32_t>({0, 0x5}));
  CHECK(m.gpu.writes_to(reg::kCcGcEdcConfig).empty());
  CHECK(strcmp(gpr_init_status_name(GprInitStatus::Busy), "compute ring not ready") == 0);
}

}  // namespace

int main() {
  test_shaders();
  test_registers();
  test_layout();
  test_run();
  test_failures();
  if (g_failed) {
    printf("AmdPolarisGprInitTest: %d failed\n", g_failed.load());
    return 1;
  }
  printf("AmdPolarisGprInitTest: all passed\n");
  return 0;
}
