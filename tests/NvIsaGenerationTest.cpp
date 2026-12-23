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

// Host test of the NVIDIA shader ISA generation model (NvIsaGeneration, NvIsaSystemRegisters): every row of docs/Hardware/Nvidia/ShaderIsa.md
// 1.1 at its edges, the ids no row covers, the register files and limits of 5.1, the per-SM resources of 1.2 with NAK's occupancy, the guard
// fields of 5.2, the condition codes of 6.1/6.2 and the system-register fields of 5.3.
#include <stdio.h>
#include "Hardware/GraphicsProcessingUnit/NVIDIA/ShaderIsa/NvIsaGeneration.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/ShaderIsa/NvIsaSystemRegisters.hpp"

using namespace hardware::nv_isa;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

Generation gen(uint32_t chipset) {
  Generation g;
  CHECK(generation_for_chipset(chipset, &g));
  return g;
}

void test_chipset_table() {
  struct Row {
    uint32_t chipset;
    uint8_t sm;
    Family family;
    Encoder encoder;
    Framing framing;
    CodegenEmitter codegen;
  };
  static constexpr Row kRows[] = {
      {0x050, 10, Family::Tesla, Encoder::Nv50, Framing::None, CodegenEmitter::Nv50},
      {0x084, 11, Family::Tesla, Encoder::Nv50, Framing::None, CodegenEmitter::Nv50},
      {0x09f, 11, Family::Tesla, Encoder::Nv50, Framing::None, CodegenEmitter::Nv50},
      {0x0a0, 13, Family::Tesla, Encoder::Nv50, Framing::None, CodegenEmitter::Nv50},
      {0x0a2, 13, Family::Tesla, Encoder::Nv50, Framing::None, CodegenEmitter::Nv50},
      {0x0a3, 12, Family::Tesla, Encoder::Nv50, Framing::None, CodegenEmitter::Nv50},
      {0x0af, 12, Family::Tesla, Encoder::Nv50, Framing::None, CodegenEmitter::Nv50},
      {0x0c0, 20, Family::Fermi, Encoder::Sm20, Framing::None, CodegenEmitter::Nvc0},
      {0x0c1, 21, Family::Fermi, Encoder::Sm20, Framing::None, CodegenEmitter::Nvc0},
      {0x0c8, 20, Family::Fermi, Encoder::Sm20, Framing::None, CodegenEmitter::Nvc0},   // GF110 is SM 2.0
      {0x0c9, 21, Family::Fermi, Encoder::Sm20, Framing::None, CodegenEmitter::Nvc0},
      {0x0df, 21, Family::Fermi, Encoder::Sm20, Framing::None, CodegenEmitter::Nvc0},
      {0x0e0, 30, Family::KeplerA, Encoder::Sm20, Framing::KeplerSm30, CodegenEmitter::Nvc0},
      {0x0e9, 30, Family::KeplerA, Encoder::Sm20, Framing::KeplerSm30, CodegenEmitter::Nvc0},
      {0x0ea, 32, Family::KeplerB, Encoder::Sm32, Framing::KeplerSm32, CodegenEmitter::Gk110},
      {0x0f0, 35, Family::KeplerB, Encoder::Sm32, Framing::KeplerSm32, CodegenEmitter::Gk110},
      {0x10f, 35, Family::KeplerB, Encoder::Sm32, Framing::KeplerSm32, CodegenEmitter::Gk110},
      {0x110, 50, Family::Maxwell, Encoder::Sm50, Framing::Maxwell, CodegenEmitter::Gm107},
      {0x12a, 52, Family::Maxwell, Encoder::Sm50, Framing::Maxwell, CodegenEmitter::Gm107},
      {0x12b, 53, Family::Maxwell, Encoder::Sm50, Framing::Maxwell, CodegenEmitter::Gm107},
      {0x130, 60, Family::Pascal, Encoder::Sm50, Framing::Maxwell, CodegenEmitter::Gm107},
      {0x13a, 61, Family::Pascal, Encoder::Sm50, Framing::Maxwell, CodegenEmitter::Gm107},
      {0x13b, 62, Family::Pascal, Encoder::Sm50, Framing::Maxwell, CodegenEmitter::Gm107},
      {0x140, 70, Family::Volta, Encoder::Sm70, Framing::Volta, CodegenEmitter::Gv100},
      {0x14b, 72, Family::Volta, Encoder::Sm70, Framing::Volta, CodegenEmitter::Gv100},
      {0x164, 75, Family::Turing, Encoder::Sm70, Framing::Volta, CodegenEmitter::Gv100},
      {0x170, 80, Family::Ampere, Encoder::Sm70, Framing::Volta, CodegenEmitter::Gv100},
      {0x172, 86, Family::Ampere, Encoder::Sm70, Framing::Volta, CodegenEmitter::Gv100},
      {0x17a, 86, Family::Ampere, Encoder::Sm70, Framing::Volta, CodegenEmitter::Gv100},
      {0x17b, 87, Family::Ampere, Encoder::Sm70, Framing::Volta, CodegenEmitter::Gv100},   // GA10B
      {0x17c, 86, Family::Ampere, Encoder::Sm70, Framing::Volta, CodegenEmitter::Gv100},
      {0x180, 90, Family::Hopper, Encoder::Sm70, Framing::Volta, CodegenEmitter::None},    // GH100 between Ampere and Ada
      {0x194, 89, Family::Ada, Encoder::Sm70, Framing::Volta, CodegenEmitter::Gv100},
      {0x1a2, 100, Family::BlackwellA, Encoder::Sm70, Framing::Volta, CodegenEmitter::None},
      {0x1b7, 120, Family::BlackwellB, Encoder::Sm70, Framing::Volta, CodegenEmitter::None},
  };
  for (const Row& row : kRows) {
    const Generation g = gen(row.chipset);
    CHECK(g.chipset == row.chipset);
    CHECK(g.sm == row.sm);
    CHECK(g.family == row.family);
    CHECK(g.encoder == row.encoder);
    CHECK(g.framing == row.framing);
    CHECK(g.codegen == row.codegen);
    CHECK(g.nak == (row.sm >= 20));
    CHECK(g.instruction_bytes == (row.sm >= 70 ? 16 : 8));
  }
  // Ids no row covers.
  static constexpr uint32_t kNone[] = {0x00, 0x40, 0x4f, 0x51, 0x7f, 0xb0, 0xbf, 0x200, 0xffffffff};
  for (const uint32_t chipset : kNone) {
    Generation g;
    CHECK(!generation_for_chipset(chipset, &g));
  }
  // Framing details and the feature switches.
  CHECK(gen(0x0e4).group_instructions == 7 && gen(0x0e4).group_bytes == 64);
  CHECK(gen(0x118).group_instructions == 3 && gen(0x118).group_bytes == 32);
  CHECK(gen(0x0c3).group_instructions == 0 && gen(0x162).group_instructions == 0);
  CHECK(!gen(0x14b).uniform_datapath && gen(0x162).uniform_datapath);
  CHECK(!gen(0x164).ampere_memory_order && gen(0x170).ampere_memory_order);
  CHECK(!gen(0x194).wide_uniform_registers && gen(0x1a0).wide_uniform_registers);
  CHECK(!gen(0x0f0).control_yield_reuse && gen(0x118).control_yield_reuse && gen(0x1a0).control_yield_reuse && !gen(0x1b0).control_yield_reuse);
  Family f;
  CHECK(!family_for_sm(14, &f) && !family_for_sm(40, &f) && !family_for_sm(110, &f) && !family_for_sm(130, &f));
  CHECK(family_for_sm(73, &f) && f == Family::Turing);
  CHECK(family_for_sm(31, &f) && f == Family::KeplerA);
  CHECK(family_for_sm(88, &f) && f == Family::Ampere);
  CHECK(family_name(Family::BlackwellB)[0] == 'B');
}

void test_register_files() {
  const RegisterFiles nv50 = register_files(gen(0x050));
  CHECK(nv50.gprs == 127 && nv50.zero_register == kNoRegister && nv50.discard_register == 127);
  CHECK(nv50.predicates == 0 && nv50.condition_codes == 4 && nv50.address_registers == 4 && !nv50.carry);
  const RegisterFiles fermi = register_files(gen(0x0c0));
  CHECK(fermi.gprs == 63 && fermi.zero_register == 63 && fermi.predicates == 7 && fermi.true_predicate == 7 && fermi.carry);
  CHECK(register_files(gen(0x0e4)).gprs == 63);   // Kepler A keeps the Fermi file
  const RegisterFiles kepler = register_files(gen(0x0f0));
  CHECK(kepler.gprs == 255 && kepler.zero_register == 255 && kepler.carry && kepler.barriers == 0);
  const RegisterFiles volta = register_files(gen(0x140));
  CHECK(volta.gprs == 253 && volta.reserved_gprs == 2 && volta.barriers == 16 && !volta.carry && volta.uniform_gprs == 0);
  const RegisterFiles turing = register_files(gen(0x164));
  CHECK(turing.uniform_gprs == 63 && turing.uniform_zero == 63 && turing.uniform_predicates == 7);
  const RegisterFiles blackwell = register_files(gen(0x1b0));
  CHECK(blackwell.uniform_gprs == 80 && blackwell.uniform_zero == 255);

  uint32_t count = 0;
  CHECK(hardware_register_count(gen(0x0c0), 0, &count) && count == 4);
  CHECK(hardware_register_count(gen(0x0c0), 63, &count) && count == 63);
  CHECK(!hardware_register_count(gen(0x0c0), 64, &count));
  CHECK(hardware_register_count(gen(0x140), 1, &count) && count == 4);
  CHECK(hardware_register_count(gen(0x140), 10, &count) && count == 12);
  CHECK(hardware_register_count(gen(0x140), 253, &count) && count == 255);
  CHECK(!hardware_register_count(gen(0x140), 254, &count));
  CHECK(register_alignment(1) == 1 && register_alignment(2) == 2 && register_alignment(3) == 4 && register_alignment(4) == 4);
  CHECK(register_alignment(0) == 0 && register_alignment(5) == 0);
}

void test_resources() {
  SmResources r;
  CHECK(sm_resources(gen(0x0f0), 35, &r));
  CHECK(r.max_warps == 64 && r.max_workgroups == 16 && r.register_file == 65536 && r.shared_configurations.size() == 3);
  // 1.2: a 63-register, 256-thread workgroup reaches 32 warps on GK110 and 64 on GK210 (64 registers counted in multiples of 8).
  CHECK(occupancy_warps(r, 64) == 32);
  CHECK(sm_resources(gen(0x0f0), 37, &r));
  CHECK(r.register_file == 131072 && r.max_workgroup_shared_kib == 48 && r.shared_configurations[2] == 112);
  CHECK(occupancy_warps(r, 64) == 64);
  CHECK(sm_resources(gen(0x0c0), 20, &r) && r.register_file == 32768 && r.max_warps == 48 && r.shared_configurations.size() == 2);
  CHECK(sm_resources(gen(0x050), 10, &r) && r.register_file == 0 && r.max_warps == 24 && occupancy_warps(r, 16) == 0);
  CHECK(sm_resources(gen(0x130), 60, &r) && r.sms_per_tpc == 2 && r.shared_configurations[0] == 64);   // GP100
  CHECK(sm_resources(gen(0x132), 61, &r) && r.sms_per_tpc == 1 && r.shared_configurations[0] == 96);
  CHECK(sm_resources(gen(0x17b), 87, &r) && r.max_warps == 48 && r.max_workgroups == 16 && r.shared_configurations.size() == 8);
  CHECK(sm_resources(gen(0x170), 80, &r) && r.max_warps == 64 && r.max_workgroups == 32 && r.shared_configurations[7] == 164);
  CHECK(sm_resources(gen(0x164), 75, &r) && r.max_warps == 32 && r.sms_per_tpc == 2);
  // Occupancy: 255 registers round to 256: (2048 / 256) = 8 warps; 24 registers: 2048 / 24 = 85, down to 84, then the cap of 32 on Turing.
  CHECK(occupancy_warps(r, 255) == 8);
  CHECK(occupancy_warps(r, 24) == 32);
  CHECK(occupancy_warps(r, 0) == 0);
  CHECK(sm_resources(gen(0x1a0), 100, &r) && r.shared_configurations[9] == 228);
  CHECK(sm_resources(gen(0x1b0), 120, &r) && r.max_warps == 48 && r.max_workgroups == 24);
  CHECK(!sm_resources(gen(0x0f0), 36, &r) && r.max_warps == 0);
}

void test_guard_and_conditions() {
  GuardField g;
  CHECK(!guard_field(gen(0x050), &g));
  CHECK(guard_field(gen(0x0c0), &g) && g.predicate_bit == 10 && g.invert_bit == 13);
  CHECK(guard_field(gen(0x0e4), &g) && g.predicate_bit == 10);   // Kepler A: Fermi encodings
  CHECK(guard_field(gen(0x0f0), &g) && g.predicate_bit == 18 && g.invert_bit == 21);
  CHECK(guard_field(gen(0x124), &g) && g.predicate_bit == 16 && g.invert_bit == 19);
  CHECK(guard_field(gen(0x1b0), &g) && g.predicate_bit == 12 && g.invert_bit == 15);
  uint8_t c = 0;
  CHECK(nvc0_condition(Nv50Condition::Tr, &c) && c == 0xf);
  CHECK(nvc0_condition(Nv50Condition::Geu, &c) && c == 0xe);
  CHECK(nvc0_condition(Nv50Condition::A, &c) && c == 0x14);
  CHECK(nvc0_condition(Nv50Condition::Na, &c) && c == 0x13);
  CHECK(nvc0_condition(Nv50Condition::S, &c) && c == 0x15);
  CHECK(nvc0_condition(Nv50Condition::Ns, &c) && c == 0x12);
  CHECK(nvc0_condition(Nv50Condition::C, &c) && c == 0x16);
  CHECK(nvc0_condition(Nv50Condition::Nc, &c) && c == 0x11);
  CHECK(nvc0_condition(Nv50Condition::O, &c) && c == 0x17);
  CHECK(nvc0_condition(Nv50Condition::No, &c) && c == 0x10);
  CHECK(!nvc0_condition(static_cast<Nv50Condition>(7), &c) && !nvc0_condition(static_cast<Nv50Condition>(0x18), &c));
}

void test_system_registers() {
  CHECK(sysreg::prim_type_vertices(0x00000300) == 3);
  CHECK(sysreg::variable_rate_width(0x00040200) == 2 && sysreg::variable_rate_height(0x00040200) == 4);
  CHECK(sysreg::virtcfg_sm_count(0x1ff00000) == 0x1ff && sysreg::virtcfg_sm_count(0x20100000) == 0x001);
  CHECK(sysreg::virtid_warp(0x00007f00) == 0x7f && sysreg::virtid_warp(0x00008000) == 0 && sysreg::virtid_sm(0x02a00000) == 0x2a);
  CHECK(sysreg::invocation_info_isbe_index(0x00030004, 2) == 14);
  CHECK(sysreg::warp_uniform(sysreg::kCtaIdY) && sysreg::warp_uniform(sysreg::kClockHi) && !sysreg::warp_uniform(sysreg::kTidX));
  CHECK(!sysreg::warp_uniform(sysreg::kLaneId) && sysreg::warp_uniform(sysreg::kVariableRate));
  uint64_t clock = 0;
  CHECK(!sysreg::combine_clock(1, 5, 2, &clock) && clock == 0);
  CHECK(sysreg::combine_clock(2, 5, 2, &clock) && clock == 0x0000000200000005ull);
}

bool same(const char* a, const char* b) {
  if (a == nullptr || b == nullptr) return a == b;
  while (*a != 0 && *a == *b) {
    ++a;
    ++b;
  }
  return *a == *b;
}

// The envydis names of 5.3 ("the complete index space") per column, with the model-dependent entries at their edges.
void test_system_register_names() {
  const Generation fermi = gen(0x0c0), kepler30 = gen(0x0e4), kepler32 = gen(0x0ea), kepler35 = gen(0x0f0);
  const Generation maxwell = gen(0x117), pascal = gen(0x134), volta = gen(0x140), tesla = gen(0x050);

  // SM 2.x / 3.x column.
  struct Name { uint8_t index; const char* name; };
  static constexpr Name kFermi[] = {
      {0x00, "laneid"}, {0x01, nullptr}, {0x02, "nphysid"}, {0x03, "physid"}, {0x04, "pm0"}, {0x0b, "pm7"}, {0x0c, nullptr}, {0x0f, nullptr},
      {0x10, "vtxcnt"}, {0x11, "invoc"}, {0x12, "ydir"}, {0x13, "thread_kill"}, {0x14, nullptr}, {0x1f, nullptr}, {0x20, "tid"},
      {0x23, "tid.z"}, {0x24, "launcharg"}, {0x25, "ctaid.x"}, {0x27, "ctaid.z"}, {0x28, "ntid"}, {0x29, "ntid.x"}, {0x2b, "ntid.z"},
      {0x2c, "gridid"}, {0x2d, "nctaid.x"}, {0x2f, "nctaid.z"}, {0x30, "swinbase"}, {0x31, "swinsz"}, {0x32, "smemsz"},
      {0x33, "smembanks"}, {0x34, "lwinbase"}, {0x35, "lwinsz"}, {0x36, "lpossz"}, {0x37, "lnegstart"}, {0x38, "lanemask_eq"},
      {0x3c, "lanemask_ge"}, {0x3d, nullptr}, {0x3e, nullptr}, {0x40, "trapstat"}, {0x41, nullptr}, {0x42, "warperr"}, {0x43, nullptr},
      {0x48, nullptr}, {0x51, "clockhi"}, {0x54, nullptr}, {0x60, nullptr}, {0x84, nullptr}, {0xff, nullptr},
  };
  for (const Name& n : kFermi) {
    CHECK(same(sysreg::s2r_name(fermi, n.index), n.name));
    CHECK(same(sysreg::s2r_name(kepler35, n.index), n.name));
  }
  CHECK(same(sysreg::s2r_name(fermi, 0x50), "clock") && same(sysreg::s2r_name(kepler30, 0x50), "clock"));   // gf100.c
  CHECK(same(sysreg::s2r_name(kepler32, 0x50), "clocklo") && same(sysreg::s2r_name(kepler35, 0x50), "clocklo"));   // gk110.c
  CHECK(sysreg::s2r_name(fermi, 0x52) == nullptr && sysreg::s2r_name(fermi, 0x53) == nullptr);   // global timer: SM 3.x only
  CHECK(same(sysreg::s2r_name(kepler30, 0x52), "globaltimerlo") && same(sysreg::s2r_name(kepler35, 0x53), "globaltimerhi"));

  // SM 5.x / 6.x column.
  static constexpr Name kMaxwell[] = {
      {0x00, "laneid"}, {0x01, "clock"}, {0x02, "virtcfg"}, {0x03, "virtid"}, {0x04, "pm0"}, {0x0b, "pm7"}, {0x0c, nullptr},
      {0x10, "prim_type"}, {0x11, "invocation_id"}, {0x12, "y_direction"}, {0x13, "thread_kill"}, {0x14, "shader_type"},
      {0x15, "directbewriteaddresslow"}, {0x16, "directbewriteaddresshigh"}, {0x17, "directbewriteenabled"}, {0x18, "machine_id_0"},
      {0x1b, "machine_id_3"}, {0x1c, "affinity"}, {0x1d, "invocation_info"}, {0x1e, "wscalefactor_xy"}, {0x1f, "wscalefactor_z"},
      {0x20, "tid"}, {0x23, "tid.z"}, {0x24, "cta_param"}, {0x27, "ctaid.z"}, {0x28, "ntid"}, {0x29, "cirqueueincrminusone"},
      {0x2a, "nlatc"}, {0x2b, nullptr}, {0x30, "swinlo"}, {0x31, "swinsz"}, {0x32, "smemsz"}, {0x33, "smembanks"}, {0x34, "lwinlo"},
      {0x35, "lwinsz"}, {0x36, "lmemlosz"}, {0x37, "lmemhioff"}, {0x38, "eqmask"}, {0x3c, "gemask"}, {0x3d, "regalloc"}, {0x3f, nullptr},
      {0x40, "globalerrorstatus"}, {0x41, nullptr}, {0x42, "warperrorstatus"}, {0x43, "warperrorstatusclear"}, {0x44, nullptr},
      {0x48, "pm_hi0"}, {0x4f, "pm_hi7"}, {0x50, "clocklo"}, {0x51, "clockhi"}, {0x52, "globaltimerlo"}, {0x53, "globaltimerhi"},
      {0x54, nullptr}, {0x5f, nullptr}, {0x60, "hwtaskid"}, {0x61, "circularqueueentryindex"}, {0x62, "circularqueueentryaddresslow"},
      {0x63, "circularqueueentryaddresshigh"}, {0x64, nullptr}, {0x84, nullptr}, {0xff, nullptr},
  };
  for (const Name& n : kMaxwell) {
    CHECK(same(sysreg::s2r_name(maxwell, n.index), n.name));
    CHECK(same(sysreg::s2r_name(pascal, n.index), n.name));
  }
  // The entries the table marks "SM 6.0 and later", and 0x3e.
  static constexpr Name kPascalOnly[] = {
      {0x0f, "ordering_ticket"}, {0x2c, "sm_spa_version"}, {0x2d, "multipassshaderinfo"}, {0x2e, "lwinhi"}, {0x2f, "swinhi"},
  };
  for (const Name& n : kPascalOnly) {
    CHECK(sysreg::s2r_name(maxwell, n.index) == nullptr);
    CHECK(same(sysreg::s2r_name(pascal, n.index), n.name));
  }
  CHECK(same(sysreg::s2r_name(maxwell, 0x3e), "ctxaddr") && same(sysreg::s2r_name(pascal, 0x3e), "barrieralloc"));

  // SM 7.0 and later: the NAK registers only.
  CHECK(same(sysreg::s2r_name(volta, 0x84), "variable_rate") && same(sysreg::s2r_name(volta, 0x1d), "invocation_info"));
  CHECK(same(sysreg::s2r_name(volta, 0x0f), "ordering_ticket") && same(sysreg::s2r_name(volta, 0x50), "clocklo"));
  CHECK(sysreg::s2r_name(volta, 0x01) == nullptr && sysreg::s2r_name(volta, 0x14) == nullptr && sysreg::s2r_name(volta, 0x52) == nullptr);

  // NV50: no S2R; the `mov $sr` space instead.
  CHECK(sysreg::s2r_name(tesla, 0x00) == nullptr);
  CHECK(same(sysreg::nv50_sr_name(tesla, 0), "physid") && same(sysreg::nv50_sr_name(tesla, 1), "clock"));
  CHECK(sysreg::nv50_sr_name(tesla, 2) == nullptr && same(sysreg::nv50_sr_name(tesla, 3), "vstride"));
  CHECK(same(sysreg::nv50_sr_name(tesla, 4), "pm0") && same(sysreg::nv50_sr_name(tesla, 7), "pm3"));
  CHECK(sysreg::nv50_sr_name(tesla, 8) == nullptr && sysreg::nv50_sr_name(tesla, 9) == nullptr);
  CHECK(same(sysreg::nv50_sr_name(gen(0x0a3), 8), "sampleid") && same(sysreg::nv50_sr_name(gen(0x0af), 8), "sampleid"));
  CHECK(sysreg::nv50_sr_name(gen(0x0a0), 8) == nullptr);
  CHECK(sysreg::nv50_sr_name(fermi, 0) == nullptr);
}

}  // namespace

int main() {
  test_chipset_table();
  test_register_files();
  test_resources();
  test_guard_and_conditions();
  test_system_registers();
  test_system_register_names();
  if (g_failed) {
    printf("NvIsaGenerationTest: %d failed\n", g_failed);
    return 1;
  }
  printf("NvIsaGenerationTest: all passed\n");
  return 0;
}
