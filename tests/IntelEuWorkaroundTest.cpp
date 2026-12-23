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

// Host test of the section 16 workarounds (docs/Hardware/Intel/ExecutionUnitIsa.md; checklist item J1):
//   - the platform table and the per-platform traits;
//   - workaround_applies for every row and every platform, against the platform lists of the document typed here by hand;
//   - each program rewrite: what is inserted, where, with which operands, new_index, that every produced instruction encodes, and the
//     failure paths (EOT payload range, missing scratch registers or flag, a predicated NoMask send, the Xe2 region restriction);
//   - the dword multiply lowering and Wa_1604601757 executed on the EU model of FakeIntelEuMachine.hpp against the exact product, for
//     random values, SIMD8 and SIMD16, scalar and immediate sources, on Gen6, Gen7.5 and Cherryview; the plain MUL gives the wrong product
//     there, as the part would;
//   - the scoreboard options (Wa_14013672992, Wa_14010017096, Wa_1407528679) applied by assign_scoreboard;
//   - the compiler decisions and the Wa_1805992985 end-of-thread code.
#include <initializer_list>
#include <stdio.h>
#include "DmaArena.hpp"
#include "FakeIntelEuMachine.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuLsc.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuSend.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuWorkarounds.hpp"

using namespace hardware::intel_eu;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

namespace {

uint32_t g_seed = 0x1234567u;
uint32_t rnd() {
  g_seed = g_seed * 1103515245u + 12345u;
  return g_seed >> 1;
}
uint32_t rnd32() { return (rnd() << 16) ^ rnd(); }

DeviceTraits traits(Platform p, uint8_t stepping = kSteppingProduction) {
  const Optional<DeviceTraits> t = platform_device_traits(p, stepping);
  CHECK(t.has_value());
  return t.has_value() ? t.value() : DeviceTraits{};
}

Instruction alu(Mnemonic op, Operand dst, Operand a, Operand b = Operand{}, uint8_t exec = 8) {
  Instruction i;
  i.op = op;
  i.exec_size = exec;
  i.dst = dst;
  i.src[0] = a;
  i.src[1] = b;
  return i;
}

// An EOT message from r112 (or an MRF on Gen6).
Instruction eot(const DeviceTraits& d) {
  Operand payload = grf(d.generation >= Generation::Xe3 ? 240 : 112, 0, Type::UD);
  const Optional<Instruction> e = end_of_thread(d, payload);
  CHECK(e.has_value());
  return e.has_value() ? e.value() : Instruction{};
}

bool all_encode(const DeviceTraits& d, ArrayView<const Instruction> code) {
  for (const Instruction& i : code) {
    Word128 w;
    const EncodeStatus s = encode(d, i, w);
    if (s != EncodeStatus::Ok) {
      printf("  encode %s: %s\n", mnemonic_name(i.op), encode_status_name(s));
      return false;
    }
  }
  return true;
}

// --- Platforms --------------------------------------------------------------------------------------------------------------------------

const Platform kAll[] = {Platform::Cherryview, Platform::Broxton, Platform::GeminiLake, Platform::IceLake, Platform::ElkhartLake,
                         Platform::TigerLake, Platform::RocketLake, Platform::Dg1, Platform::AlderLake, Platform::RaptorLake,
                         Platform::Dg2, Platform::AtsM, Platform::MeteorLake, Platform::ArrowLakeS, Platform::ArrowLakeH,
                         Platform::ArrowLakeU, Platform::LunarLake, Platform::Battlemage, Platform::PantherLake, Platform::WildcatLake,
                         Platform::NovaLakeU};

void test_platforms() {
  CHECK(!platform_generation(Platform::Unknown).has_value());
  CHECK(!platform_device_traits(Platform::Unknown).has_value());
  struct Row {
    Platform p;
    const char* name;
    Generation g;
  };
  const Row rows[] = {{Platform::Cherryview, "CHV", Generation::Gen8}, {Platform::Broxton, "BXT", Generation::Gen9},
                      {Platform::GeminiLake, "GLK", Generation::Gen9}, {Platform::IceLake, "ICL", Generation::Gen11},
                      {Platform::ElkhartLake, "EHL", Generation::Gen11}, {Platform::TigerLake, "TGL", Generation::Gen12},
                      {Platform::RocketLake, "RKL", Generation::Gen12}, {Platform::Dg1, "DG1", Generation::Gen12},
                      {Platform::AlderLake, "ADL", Generation::Gen12}, {Platform::RaptorLake, "RPL", Generation::Gen12},
                      {Platform::Dg2, "DG2", Generation::Gen12_5}, {Platform::AtsM, "ATS-M", Generation::Gen12_5},
                      {Platform::MeteorLake, "MTL", Generation::Gen12_5}, {Platform::ArrowLakeS, "ARL-S", Generation::Gen12_5},
                      {Platform::ArrowLakeH, "ARL-H", Generation::Gen12_5}, {Platform::ArrowLakeU, "ARL-U", Generation::Gen12_5},
                      {Platform::LunarLake, "LNL", Generation::Xe2}, {Platform::Battlemage, "BMG", Generation::Xe2},
                      {Platform::PantherLake, "PTL", Generation::Xe3}, {Platform::WildcatLake, "WCL", Generation::Xe3},
                      {Platform::NovaLakeU, "NVL-U", Generation::Xe3}};
  for (const Row& r : rows) {
    CHECK(platform_generation(r.p).has_value() && platform_generation(r.p).value() == r.g);
    const char* n = platform_name(r.p);
    bool same = true;
    for (uint32_t i = 0; r.name[i] || n[i]; ++i) same &= r.name[i] == n[i];
    CHECK(same);
    const DeviceTraits t = traits(r.p, 0x23);
    CHECK(t.platform == r.p && t.generation == r.g && t.stepping == 0x23);
  }
  const DeviceTraits chv = traits(Platform::Cherryview);
  CHECK(chv.restricted_64bit && !chv.dword_multiply && chv.cherryview_three_source_compaction);
  const DeviceTraits bxt = traits(Platform::Broxton);
  CHECK(bxt.restricted_64bit && !bxt.dword_multiply && !bxt.cherryview_three_source_compaction);
  CHECK(!traits(Platform::Dg2).float64_in_math_pipe && traits(Platform::MeteorLake).float64_in_math_pipe);
  CHECK(traits(Platform::TigerLake).dword_multiply && !traits(Platform::TigerLake).restricted_64bit);
}

// --- workaround_applies -----------------------------------------------------------------------------------------------------------------

bool in(Platform p, std::initializer_list<Platform> list) {
  for (Platform q : list)
    if (q == p) return true;
  return false;
}

void test_applies() {
  using P = Platform;
  for (Platform p : kAll) {
    for (uint8_t step : {uint8_t(kSteppingA0), uint8_t(0x05), uint8_t(kSteppingB0), uint8_t(kSteppingProduction)}) {
      const DeviceTraits d = traits(p, step);
      const Generation g = d.generation;
      const bool tgl = in(p, {P::TigerLake, P::RocketLake, P::Dg1, P::AlderLake, P::RaptorLake});
      const bool dg2 = in(p, {P::Dg2, P::AtsM});
      const bool arl = in(p, {P::ArrowLakeS, P::ArrowLakeH, P::ArrowLakeU});
      const bool xe2list = in(p, {P::LunarLake, P::Battlemage, P::PantherLake, P::WildcatLake, P::NovaLakeU});
      const bool early = step < kSteppingB0;
      CHECK(workaround_applies(d, Workaround::EotRegisterRange));
      CHECK(workaround_applies(d, Workaround::Wa220160235) == (g == Generation::Gen8 || g == Generation::Gen9));
      CHECK(workaround_applies(d, Workaround::ClearArfDependenciesBeforeEot) == (p == P::Cherryview || g == Generation::Gen9));
      CHECK(workaround_applies(d, Workaround::Restricted64Bit) == in(p, {P::Cherryview, P::Broxton, P::GeminiLake}));
      CHECK(workaround_applies(d, Workaround::NoReplicatedRenderTargetWrite) == (g >= Generation::Gen12));
      CHECK(workaround_applies(d, Workaround::Wa1407528679) == tgl);
      CHECK(workaround_applies(d, Workaround::Wa14015360517) == (tgl || dg2 || p == P::MeteorLake || arl));
      CHECK(workaround_applies(d, Workaround::Wa22012725308) == (g == Generation::Gen12_5));
      CHECK(workaround_applies(d, Workaround::Wa22013689345) == (dg2 || p == P::ArrowLakeU));
      CHECK(workaround_applies(d, Workaround::Wa14012437816) == (dg2 || p == P::ArrowLakeU));
      CHECK(workaround_applies(d, Workaround::Wa18035690555) == xe2list);
      CHECK(workaround_applies(d, Workaround::Wa14010017096) == tgl);
      CHECK(workaround_applies(d, Workaround::Wa14013672992) == (tgl || dg2));
      CHECK(workaround_applies(d, Workaround::Wa22016140776) == xe2list);
      CHECK(workaround_applies(d, Workaround::Wa1604601757) == (g >= Generation::Gen12));
      CHECK(workaround_applies(d, Workaround::Wa16012383669) == (g >= Generation::Xe2));
      CHECK(workaround_applies(d, Workaround::Wa18019110168) == (dg2 || (p == P::ArrowLakeU && early)));
      CHECK(workaround_applies(d, Workaround::Wa16020916187) == (p == P::Battlemage || (p == P::LunarLake && early)));
      CHECK(workaround_applies(d, Workaround::Wa1805992985) == in(p, {P::IceLake, P::ElkhartLake}));
      CHECK(workaround_applies(d, Workaround::Wa14012688258) == dg2);
      CHECK(workaround_applies(d, Workaround::Wa14014063774) == (dg2 || p == P::MeteorLake || arl));
      CHECK(workaround_applies(d, Workaround::Wa14017468336) == (g >= Generation::Gen11 && g <= Generation::Gen12_5));
      CHECK(workaround_applies(d, Workaround::Wa22012766191) == (g < Generation::Xe2));
      CHECK(workaround_applies(d, Workaround::LongPipeSwsbCode) == (g == Generation::Gen12_5));
      CHECK(workaround_applies(d, Workaround::Cr0Access));
      CHECK(!workaround_applies(d, Workaround::Gen4ScratchWriteCommit));
      CHECK(!workaround_applies(d, Workaround::Gen6Math));
      CHECK(workaround_applies(d, Workaround::DwordMultiply) == in(p, {P::Cherryview, P::Broxton, P::GeminiLake}));
      CHECK(workaround_applies(d, Workaround::SamplerHeaderDw2));
      CHECK(workaround_applies(d, Workaround::SamplerStatePointerMask) == (g >= Generation::Gen11));
    }
  }
  // Generation-wide rows on devices without a platform.
  CHECK(workaround_applies(default_device_traits(Generation::Gen6), Workaround::Gen6Math));
  CHECK(workaround_applies(default_device_traits(Generation::Gen5), Workaround::Gen4ScratchWriteCommit));
  CHECK(!workaround_applies(default_device_traits(Generation::Gen6), Workaround::Gen4ScratchWriteCommit));
  CHECK(workaround_applies(default_device_traits(Generation::Gen7_5), Workaround::DwordMultiply));
  CHECK(!workaround_applies(default_device_traits(Generation::Gen8), Workaround::DwordMultiply));
  CHECK(!workaround_applies(default_device_traits(Generation::Gen5), Workaround::EotRegisterRange));
  CHECK(!workaround_applies(default_device_traits(Generation::Gen12), Workaround::Wa1407528679));
  for (uint32_t w = 0; w < kWorkaroundCount; ++w) CHECK(workaround_name(static_cast<Workaround>(w))[0] != '?');
}

// --- Program rewrites -------------------------------------------------------------------------------------------------------------------

struct Run {
  explicit Run(allocators::IAllocator& a) : out(a), index(a) {}
  List<Instruction> out;
  List<uint32_t> index;
  WorkaroundReport report;
  WorkaroundStatus status = WorkaroundStatus::Ok;
};

void run(allocators::IAllocator& a, const DeviceTraits& d, std::initializer_list<Instruction> code, const WorkaroundOptions& o, Run& r) {
  r.status = apply_workarounds(d, ArrayView<const Instruction>(code.begin(), code.size()), o, a, r.out, r.index, &r.report);
}

WorkaroundOptions scratch_options(uint8_t width = 8) {
  WorkaroundOptions o;
  o.dispatch_width = width;
  o.scratch_first = 60;
  o.scratch_count = 8;
  o.scratch_flag_available = true;
  o.scratch_flag_nr = 1;
  o.scratch_flag_subnr = 0;
  return o;
}

void test_clear_arf(allocators::IAllocator& a) {
  for (Platform p : {Platform::Broxton, Platform::Cherryview}) {
    const DeviceTraits d = traits(p);
    Instruction cmp0 = alu(Mnemonic::Cmp, null_operand(Type::UD), grf(10, 0, Type::UD), grf(11, 0, Type::UD));
    cmp0.cond_modifier = enums::kConditionNe;
    cmp0.flag_nr = 0;
    Instruction cmp1 = cmp0;
    cmp1.flag_nr = 1;
    Instruction pred = alu(Mnemonic::Mov, grf_dst(12, 0, Type::UD), grf(10, 0, Type::UD));
    pred.pred_control = 1;
    pred.flag_nr = 1;
    Run r(a);
    run(a, d, {cmp0, cmp1, pred, eot(d)}, WorkaroundOptions{}, r);
    CHECK(r.status == WorkaroundStatus::Ok);
    // f0 written and never read: MOV null, f0.0 before the EOT.
    CHECK(r.out.count() == 5);
    if (r.out.count() == 5) {
      const Instruction& m = r.out[3];
      CHECK(m.op == Mnemonic::Mov && m.exec_size == 1 && m.no_mask && m.src[0].file == RegFile::Arf && m.src[0].nr == arf::kFlag0 &&
            m.src[0].type == Type::UD && m.dst.nr == arf::kNull);
      CHECK(r.out[4].send.eot);
    }
    CHECK(r.index[3] == 3 && r.index[4] == 5);
    CHECK(r.report.applied_row(Workaround::ClearArfDependenciesBeforeEot));
    CHECK(all_encode(d, r.out.view()));
    // Both unread: two MOVs.
    Run r2(a);
    run(a, d, {cmp0, cmp1, eot(d)}, WorkaroundOptions{}, r2);
    CHECK(r2.status == WorkaroundStatus::Ok && r2.out.count() == 5 && r2.out[3].src[0].nr == (arf::kFlag0 | 1));
  }
  // Not on a Gen8 part other than Cherryview.
  const DeviceTraits bdw = default_device_traits(Generation::Gen8);
  Instruction cmp = alu(Mnemonic::Cmp, null_operand(Type::UD), grf(10, 0, Type::UD), grf(11, 0, Type::UD));
  cmp.cond_modifier = enums::kConditionNe;
  Run r(a);
  run(a, bdw, {cmp, eot(bdw)}, WorkaroundOptions{}, r);
  CHECK(r.status == WorkaroundStatus::Ok && r.out.count() == 2 && r.report.applied == 0);
}

void test_eot_range(allocators::IAllocator& a) {
  const DeviceTraits d = default_device_traits(Generation::Gen9);
  Instruction e = eot(d);
  e.src[0].nr = 100;
  Run r(a);
  run(a, d, {alu(Mnemonic::Mov, grf_dst(1, 0, Type::UD), grf(2, 0, Type::UD)), e}, WorkaroundOptions{}, r);
  CHECK(r.status == WorkaroundStatus::EotPayloadRange && r.report.failed_index == 1);
  CHECK(workaround_status_name(r.status)[0] != '?');
}

void test_tgl_eot_and_first(allocators::IAllocator& a) {
  const DeviceTraits d = traits(Platform::TigerLake);
  Instruction mac = alu(Mnemonic::Mac, grf_dst(20, 0, Type::F), grf(21, 0, Type::F), grf(22, 0, Type::F), 16);
  Run r(a);
  run(a, d, {mac, eot(d)}, scratch_options(16), r);
  CHECK(r.status == WorkaroundStatus::Ok);
  // MOV(8) null 0 prepended (MAC is masked and narrower... it is SIMD16 = dispatch: no), acc clear before EOT.
  CHECK(r.out.count() == 3);
  if (r.out.count() == 3) {
    const Instruction& clr = r.out[1];
    CHECK(clr.op == Mnemonic::Mov && clr.exec_size == 16 && clr.no_mask && clr.dst.file == RegFile::Arf && clr.dst.nr == arf::kAcc0 &&
          clr.dst.type == Type::F && clr.src[0].file == RegFile::Immediate && clr.src[0].imm == 0);
  }
  CHECK(r.report.applied_row(Workaround::Wa14010017096) && !r.report.applied_row(Workaround::Wa14015360517));
  CHECK(all_encode(d, r.out.view()));
  // A masked SIMD8 first instruction of a SIMD16 kernel: MOV(8) null, 0 NoMask first; every index moves by one, the first stays 0.
  Instruction add = alu(Mnemonic::Add, grf_dst(20, 0, Type::UD), grf(21, 0, Type::UD), grf(22, 0, Type::UD), 8);
  Run r2(a);
  run(a, d, {add, add, eot(d)}, scratch_options(16), r2);
  CHECK(r2.status == WorkaroundStatus::Ok && r2.out.count() == 4);
  if (r2.out.count() == 4) {
    CHECK(r2.out[0].op == Mnemonic::Mov && r2.out[0].exec_size == 8 && r2.out[0].no_mask && r2.out[0].dst.nr == arf::kNull &&
          r2.out[0].src[0].imm == 0);
    CHECK(r2.out[1] == add);
  }
  CHECK(r2.index[0] == 0 && r2.index[1] == 2 && r2.index[2] == 3 && r2.index[3] == 4);
  CHECK(r2.report.applied_row(Workaround::Wa14015360517) && !r2.report.applied_row(Workaround::Wa14010017096));
  // A NoMask first instruction needs nothing; neither does a platform without the row.
  Instruction nm = add;
  nm.no_mask = true;
  Run r3(a);
  run(a, d, {nm, eot(d)}, scratch_options(16), r3);
  CHECK(r3.status == WorkaroundStatus::Ok && r3.out.count() == 2);
  Run r4(a);
  run(a, traits(Platform::LunarLake), {add, eot(traits(Platform::LunarLake))}, scratch_options(32), r4);
  CHECK(r4.status == WorkaroundStatus::Ok && r4.out.count() == 2);
}

Instruction ugm_send(const DeviceTraits& d, uint8_t opcode, uint8_t cache, bool returns, bool no_mask = false) {
  LscMessage m;
  m.sfid = enums::kSfidUgm;
  m.opcode = opcode;
  m.cache = cache;
  m.channels = 16;
  m.atomic_returns = returns;
  const Optional<Descriptor> desc = lsc_descriptor(d.generation, m);
  CHECK(desc.has_value());
  SendRequest r;
  r.sfid = enums::kSfidUgm;
  r.desc = desc.value_or(Descriptor{});
  r.payload.src0 = grf(30, 0, Type::UD);
  r.payload.src1 = grf(40, 0, Type::UD);
  r.payload.ex_mlen = 2;
  r.response = (desc.has_value() && desc.value().rlen) ? grf_dst(50, 0, Type::UD) : null_operand(Type::UW);
  r.exec_size = 16;
  r.no_mask = no_mask;
  const Optional<Instruction> s = build_send(d, r);
  CHECK(s.has_value());
  return s.value_or(Instruction{});
}

void test_ugm_fence(allocators::IAllocator& a) {
  const DeviceTraits d = traits(Platform::Dg2);
  struct Case {
    uint8_t opcode, cache;
    bool returns, fence;
  };
  const Case cases[] = {{enums::kLscOpStore, enums::kLscCacheStoreL1stateL3mocs, false, true},
                        {enums::kLscOpStore, enums::kLscCacheStoreL1ucL3uc, false, true},
                        {enums::kLscOpStore, enums::kLscCacheStoreL1wbL3wb, false, true},
                        {enums::kLscOpStore, enums::kLscCacheStoreL1wtL3wb, false, false},
                        {enums::kLscOpStore, enums::kLscCacheStoreL1sL3uc, false, false},
                        {enums::kLscOpAtomicAdd, 0, false, true},
                        {enums::kLscOpAtomicAdd, 0, true, false},
                        {enums::kLscOpLoad, 0, true, false}};
  for (const Case& c : cases) {
    Run r(a);
    run(a, d, {ugm_send(d, c.opcode, c.cache, c.returns), eot(d)}, scratch_options(16), r);
    CHECK(r.status == WorkaroundStatus::Ok);
    CHECK(r.report.applied_row(Workaround::Wa22013689345) == c.fence);
    if (!c.fence) {
      CHECK(r.out.count() == 2);
      continue;
    }
    CHECK(r.out.count() == 4);
    if (r.out.count() != 4) continue;
    const Instruction& f = r.out[1];
    CHECK(f.op == Mnemonic::Send && f.send.sfid == enums::kSfidUgm && f.exec_size == 1 && f.no_mask && f.src[0].nr == 0 &&
          f.dst.file == RegFile::Grf && f.dst.nr == 60);
    const LscDescriptorFields fd = parse_lsc_descriptor(d.generation, f.send.desc);
    CHECK(fd.opcode == enums::kLscOpFence && fd.rlen == 1 && fd.mlen == 1);
    CHECK(((f.send.desc >> 9) & 7u) == enums::kLscFenceTile && ((f.send.desc >> 12) & 7u) == enums::kLscFlushTypeNone6);
    const Instruction& use = r.out[2];
    CHECK(use.op == Mnemonic::Mov && use.src[0].nr == 60 && use.dst.nr == arf::kNull && use.no_mask);
    CHECK(all_encode(d, r.out.view()));
  }
  // Without a scratch register.
  Run r(a);
  run(a, d, {ugm_send(d, enums::kLscOpStore, 0, false), eot(d)}, WorkaroundOptions{}, r);
  CHECK(r.status == WorkaroundStatus::NeedsScratch && r.report.failed_index == 1);
  // MTL is not in the row.
  const DeviceTraits mtl = traits(Platform::MeteorLake);
  Run r2(a);
  run(a, mtl, {ugm_send(mtl, enums::kLscOpStore, 0, false), eot(mtl)}, scratch_options(16), r2);
  CHECK(r2.status == WorkaroundStatus::Ok && !r2.report.applied_row(Workaround::Wa22013689345));
}

void test_slm_fence(allocators::IAllocator& a) {
  for (Platform p : {Platform::Dg2, Platform::MeteorLake, Platform::ArrowLakeH, Platform::LunarLake}) {
    const DeviceTraits d = traits(p);
    LscFence f;
    f.sfid = enums::kSfidSlm;
    const Optional<Descriptor> desc = lsc_fence_descriptor(d.generation, lsc_fence_for_device(d, f));
    CHECK(desc.has_value());
    SendRequest req;
    req.sfid = enums::kSfidSlm;
    req.desc = desc.value_or(Descriptor{});
    req.payload.src0 = grf(0, 0, Type::UD);
    req.response = grf_dst(70, 0, Type::UD);
    req.exec_size = 1;
    req.no_mask = true;
    const Optional<Instruction> fence = build_send(d, req);
    CHECK(fence.has_value());
    Run r(a);
    run(a, d, {fence.value_or(Instruction{}), eot(d)}, scratch_options(16), r);
    const bool wa = p != Platform::LunarLake;
    CHECK(r.status == WorkaroundStatus::Ok && r.report.applied_row(Workaround::Wa14014063774) == wa);
    CHECK(r.out.count() == (wa ? 3u : 2u));
    if (wa && r.out.count() == 3) {
      CHECK(r.out[0].op == Mnemonic::Sync && r.out[0].sync_function == enums::kSyncAllwr && r.out[1].send.sfid == enums::kSfidSlm);
      CHECK(r.index[0] == 0 && r.index[1] == 2);
    }
    CHECK(all_encode(d, r.out.view()));
  }
}

void test_any_live(allocators::IAllocator& a) {
  const DeviceTraits d = traits(Platform::TigerLake);
  Instruction iff;
  iff.op = Mnemonic::If;
  iff.exec_size = 16;
  iff.pred_control = 1;
  Instruction endif;
  endif.op = Mnemonic::Endif;
  endif.exec_size = 16;
  const Instruction send = ugm_send(traits(Platform::Dg2), enums::kLscOpLoad, 0, true, true);   // the shape only; TGL uses the data port
  SendRequest req;
  req.sfid = enums::kSfidHdc1;
  req.desc.mlen = 2;
  req.desc.rlen = 2;
  req.desc.function_control = 0x4000;
  req.payload.src0 = grf(30, 0, Type::UD);
  req.response = grf_dst(50, 0, Type::UD);
  req.exec_size = 16;
  req.no_mask = true;
  const Optional<Instruction> s = build_send(d, req);
  CHECK(s.has_value() && send.op == Mnemonic::Send);
  const Instruction nm = s.value_or(Instruction{});
  for (uint8_t width : {uint8_t(8), uint8_t(16), uint8_t(32)}) {
    WorkaroundOptions o = scratch_options(width);
    if (width == 32) o.scratch_flag_subnr = 0;
    Instruction wide_if = iff, wide_endif = endif;
    wide_if.exec_size = wide_endif.exec_size = width;
    Run r(a);
    run(a, d, {wide_if, nm, wide_endif, eot(d)}, o, r);
    CHECK(r.status == WorkaroundStatus::Ok && r.report.applied_row(Workaround::Wa1407528679));
    CHECK(r.out.count() == 6);
    if (r.out.count() != 6) continue;
    CHECK(r.out[1].op == Mnemonic::Mov && r.out[1].no_mask && r.out[1].dst.nr == (arf::kFlag0 | 1));
    CHECK(r.out[2].op == Mnemonic::Cmp && r.out[2].exec_size == width && r.out[2].flag_nr == 1 && !r.out[2].no_mask);
    const Instruction& p = r.out[3];
    const uint32_t want = width == 8 ? enums::kPredicateAny8h : (width == 16 ? enums::kPredicateAny16h : enums::kPredicateAny32h);
    CHECK(p.op == Mnemonic::Send && p.pred_control == want && p.flag_nr == 1 && p.flag_subnr == 0 && !p.pred_inv);
    CHECK(r.index[1] == 1 && r.index[2] == 4);
    CHECK(all_encode(d, r.out.view()));
  }
  // Outside control flow, or masked, nothing changes.
  Run r(a);
  run(a, d, {nm, eot(d)}, scratch_options(16), r);
  CHECK(r.status == WorkaroundStatus::Ok && r.out.count() == 2 && !r.report.applied_row(Workaround::Wa1407528679));
  Instruction masked = nm;
  masked.no_mask = false;
  Run r2(a);
  run(a, d, {iff, masked, endif, eot(d)}, scratch_options(16), r2);
  CHECK(r2.status == WorkaroundStatus::Ok && r2.out.count() == 4);
  // No flag to use; an already predicated send.
  WorkaroundOptions noflag = scratch_options(16);
  noflag.scratch_flag_available = false;
  Run r3(a);
  run(a, d, {iff, nm, endif, eot(d)}, noflag, r3);
  CHECK(r3.status == WorkaroundStatus::NeedsScratch && r3.report.failed_index == 1);
  Instruction pred = nm;
  pred.pred_control = 1;
  Run r4(a);
  run(a, d, {iff, pred, endif, eot(d)}, scratch_options(16), r4);
  CHECK(r4.status == WorkaroundStatus::PredicatedNoMaskSend && r4.report.failed_index == 1);
}

void test_mul_pairs(allocators::IAllocator& a) {
  const DeviceTraits d = traits(Platform::LunarLake);
  Instruction mul = alu(Mnemonic::Mul, grf_dst(20, 0, Type::D), grf(21, 0, Type::D, {16, 16, 1}), grf(22, 0, Type::UW, {16, 16, 1}), 16);
  Instruction mach = alu(Mnemonic::Mach, grf_dst(23, 0, Type::D), grf(24, 0, Type::D, {16, 16, 1}), grf(22, 0, Type::D, {16, 16, 1}), 16);
  Run r(a);
  run(a, d, {mul, mach}, WorkaroundOptions{}, r);
  CHECK(r.status == WorkaroundStatus::Ok && r.out.count() == 3 && r.report.applied_row(Workaround::Wa18035690555));
  if (r.out.count() == 3) CHECK(r.out[1].op == Mnemonic::Mov && r.out[1].dst.nr == arf::kNull && r.out[1].src[0].imm == 0);
  CHECK(r.index[1] == 1);
  // Another source 1: nothing.
  Instruction mach2 = mach;
  mach2.src[1].nr = 25;
  Run r2(a);
  run(a, d, {mul, mach2}, WorkaroundOptions{}, r2);
  CHECK(r2.status == WorkaroundStatus::Ok && r2.out.count() == 2);
  // Rule (b): an ADD with a scalar source 1, then a MUL with a flat source 1 (same subregister as its destination).
  Instruction add = alu(Mnemonic::Add, grf_dst(30, 0, Type::D), grf(31, 0, Type::D, {16, 16, 1}), grf(32, 0, Type::D, kScalarRegion), 16);
  Instruction mul2 = alu(Mnemonic::Mul, grf_dst(33, 0, Type::D), grf(34, 0, Type::D, {16, 16, 1}), grf(32, 0, Type::D, {16, 16, 1}), 16);
  Run r3(a);
  run(a, d, {add, mul2}, WorkaroundOptions{}, r3);
  CHECK(r3.status == WorkaroundStatus::Ok && r3.out.count() == 3);
  // ... not when the ADD's source 1 is flat too, and not on a platform without the row.
  Instruction add_flat = add;
  add_flat.src[1].region = {16, 16, 1};
  Run r4(a);
  run(a, d, {add_flat, mul2}, WorkaroundOptions{}, r4);
  CHECK(r4.status == WorkaroundStatus::Ok && r4.out.count() == 2);
  Run r5(a);
  run(a, traits(Platform::MeteorLake), {add, mul2}, WorkaroundOptions{}, r5);
  CHECK(r5.status == WorkaroundStatus::Ok && r5.out.count() == 2);
}

void test_half_math(allocators::IAllocator& a) {
  const DeviceTraits d = traits(Platform::Battlemage);
  Instruction m = alu(Mnemonic::Math, grf_dst(20, 0, Type::HF), grf(21, 6, Type::HF, kScalarRegion), Operand{}, 32);
  m.math_function = enums::kMathInv;
  Run r(a);
  run(a, d, {m}, scratch_options(32), r);
  CHECK(r.status == WorkaroundStatus::Ok && r.out.count() == 2 && r.report.applied_row(Workaround::Wa22016140776));
  if (r.out.count() == 2) {
    CHECK(r.out[0].op == Mnemonic::Mov && r.out[0].exec_size == 32 && r.out[0].dst.nr == 60 && r.out[0].src[0] == m.src[0]);
    CHECK(r.out[1].src[0].nr == 60 && r.out[1].src[0].region == (Region{16, 16, 1}));
  }
  CHECK(all_encode(d, r.out.view()));
  // A float source, or a platform without the row: unchanged.
  Instruction mf = m;
  mf.dst.type = Type::F;
  mf.src[0].type = Type::F;
  mf.exec_size = 16;
  Run r2(a);
  run(a, d, {mf}, scratch_options(32), r2);
  CHECK(r2.out.count() == 1);
  Run r3(a);
  run(a, traits(Platform::MeteorLake), {m}, scratch_options(32), r3);
  CHECK(r3.out.count() == 1);
  Run r4(a);
  run(a, d, {m}, WorkaroundOptions{}, r4);
  CHECK(r4.status == WorkaroundStatus::NeedsScratch);
}

void test_subdword(allocators::IAllocator& a) {
  // The predicate.
  Instruction x = alu(Mnemonic::Add, grf_dst(20, 0, Type::W), grf(21, 0, Type::W, {16, 8, 2}), grf(22, 0, Type::W, {16, 16, 1}), 16);
  CHECK(has_subdword_integer_region_restriction(x));   // W source, byte stride 4
  x.src[0].region = {16, 16, 1};
  CHECK(!has_subdword_integer_region_restriction(x));
  x.dst.hstride = 2;                                   // a 4-byte destination stride: not narrow
  x.src[0].region = {16, 8, 2};
  CHECK(!has_subdword_integer_region_restriction(x));
  Instruction b = alu(Mnemonic::Mov, grf_dst(20, 0, Type::UB), grf(21, 0, Type::UB, {16, 8, 2}), Operand{}, 16);
  CHECK(has_subdword_integer_region_restriction(b));   // byte to byte, stride 2
  b.src[0].region = {16, 16, 1};
  CHECK(!has_subdword_integer_region_restriction(b));
  Instruction f = alu(Mnemonic::Add, grf_dst(20, 0, Type::HF), grf(21, 0, Type::HF, {16, 8, 2}), grf(22, 0, Type::HF, {16, 16, 1}), 16);
  CHECK(!has_subdword_integer_region_restriction(f));
  Instruction scalar = alu(Mnemonic::Add, grf_dst(20, 0, Type::W), grf(21, 0, Type::W, kScalarRegion), immediate(Type::W, 3), 16);
  CHECK(!has_subdword_integer_region_restriction(scalar));
  // The pass refuses it from Xe2 and passes it before.
  Instruction bad = alu(Mnemonic::Add, grf_dst(20, 0, Type::W), grf(21, 0, Type::W, {16, 8, 2}), grf(22, 0, Type::W, {16, 16, 1}), 16);
  Run r(a);
  run(a, traits(Platform::LunarLake), {alu(Mnemonic::Mov, grf_dst(1, 0, Type::UD), grf(2, 0, Type::UD), Operand{}, 16), bad}, WorkaroundOptions{}, r);
  CHECK(r.status == WorkaroundStatus::RegionRestricted && r.report.failed_index == 1);
  Run r2(a);
  run(a, traits(Platform::MeteorLake), {bad}, WorkaroundOptions{}, r2);
  CHECK(r2.status == WorkaroundStatus::Ok);
}

void test_cr0(allocators::IAllocator& a) {
  const DeviceTraits d = default_device_traits(Generation::Gen9);
  Instruction w = alu(Mnemonic::And, arf_reg(arf::kControl, 0, Type::UD), arf_reg(arf::kControl, 0, Type::UD), immediate(Type::UD, ~0x30u), 1);
  w.dst.hstride = 1;
  w.no_mask = true;
  Run r(a);
  run(a, d, {w}, WorkaroundOptions{}, r);
  CHECK(r.status == WorkaroundStatus::Ok && r.out.count() == 1 && r.out[0].thread_control == 2 && r.report.applied_row(Workaround::Cr0Access));
  CHECK(all_encode(d, r.out.view()));
  // Gen12 and later: the scoreboard's rule 7 handles it; the instruction is unchanged.
  const DeviceTraits t = default_device_traits(Generation::Gen12);
  Run r2(a);
  run(a, t, {w}, WorkaroundOptions{}, r2);
  CHECK(r2.status == WorkaroundStatus::Ok && r2.out.count() == 1 && r2.out[0].thread_control == 0);
}

// --- The dword multiply, executed --------------------------------------------------------------------------------------------------------

void fill(fake_intel_eu::Machine& m, uint32_t first, uint32_t regs) {
  for (uint32_t r = first; r < first + regs; ++r)
    for (uint32_t i = 0; i < m.reg_bytes / 4; ++i) m.set_dword(r, i, rnd32());
}

bool execute(fake_intel_eu::Machine& m, ArrayView<const Instruction> code) {
  for (const Instruction& i : code)
    if (!m.step(i)) return false;
  return true;
}

void test_dword_multiply(allocators::IAllocator& a) {
  struct Device {
    DeviceTraits d;
  };
  const DeviceTraits devices[] = {default_device_traits(Generation::Gen6), default_device_traits(Generation::Gen7),
                                  default_device_traits(Generation::Gen7_5), traits(Platform::Cherryview), traits(Platform::Broxton)};
  for (const DeviceTraits& d : devices) {
    const Generation g = d.generation;
    for (uint8_t exec : {uint8_t(1), uint8_t(8), uint8_t(16)}) {
      for (uint32_t form = 0; form < 6; ++form) {
        // form 0: two vectors; 1: scalar second source; 2: 32-bit immediate; 3: 16-bit immediate; 4: negated split source;
        // 5: unsigned types with a condition modifier.
        const Region vec = exec == 1 ? kScalarRegion : Region{8, 8, 1};
        Type t = form == 5 ? Type::UD : Type::D;
        Instruction mul = alu(Mnemonic::Mul, grf_dst(10, 0, t), grf(4, 0, t, vec), grf(6, 0, t, vec), exec);
        if (exec == 16 && g <= Generation::Gen6) mul.compression = 2;
        if (form == 1) mul.src[1].region = kScalarRegion;
        if (form == 2) mul.src[1] = immediate(t, 0x12345678u);
        if (form == 3) mul.src[1] = immediate(t, static_cast<uint32_t>(-1234));
        const uint32_t split = g >= Generation::Gen7 ? 1u : 0u;
        if (form == 4 && mul.src[split].file == RegFile::Grf) mul.src[split].negate = true;
        if (form == 5) {
          mul.cond_modifier = enums::kConditionNe;
          mul.flag_nr = 0;
        }
        if (g <= Generation::Gen6 && mul.src[0].file == RegFile::Immediate) continue;
        Run r(a);
        WorkaroundOptions o = scratch_options(exec < 8 ? 8 : exec);
        o.scratch_first = 40;
        run(a, d, {mul}, o, r);
        CHECK(r.status == WorkaroundStatus::Ok && r.report.applied_row(Workaround::DwordMultiply));
        if (r.status != WorkaroundStatus::Ok) continue;
        if (form == 3 && g >= Generation::Gen7) {
          CHECK(r.out.count() == 1 && r.out[0].src[1].type == Type::W && r.out[0].src[1].imm == 0xFB2Eu);
        } else {
          CHECK(r.out.count() == 4);
        }
        CHECK(all_encode(d, r.out.view()));
        for (uint32_t trial = 0; trial < 20; ++trial) {
          fake_intel_eu::Machine m(g, false), plain(g, false);
          fill(m, 0, 64);
          memcpy(plain.grf, m.grf, sizeof(m.grf));
          CHECK(execute(m, r.out.view()));
          for (uint32_t c = 0; c < exec; ++c) {
            int64_t x = 0, y = 0;
            CHECK(plain.read(mul.src[0], c, x) && plain.read(mul.src[1], c, y));
            const uint32_t want = static_cast<uint32_t>(static_cast<uint64_t>(x) * static_cast<uint64_t>(y));
            CHECK(m.dword(10 + c / 8, c % 8) == want);
            if (form == 5) CHECK(((m.flag[0] >> c) & 1u) == (want != 0 ? 1u : 0u));
          }
        }
        // The plain MUL on the model of the part is wrong for most values (the reason for the lowering).
        if (form == 0) {
          fake_intel_eu::Machine m(g, false);
          fill(m, 0, 64);
          bool any_wrong = false;
          fake_intel_eu::Machine copy = m;
          CHECK(m.step(mul));
          for (uint32_t c = 0; c < exec; ++c) {
            int64_t x = 0, y = 0;
            CHECK(copy.read(mul.src[0], c, x) && copy.read(mul.src[1], c, y));
            any_wrong |= m.dword(10 + c / 8, c % 8) != static_cast<uint32_t>(static_cast<uint64_t>(x) * static_cast<uint64_t>(y));
          }
          CHECK(any_wrong);
        }
      }
    }
  }
  // Failure paths: saturation, abs on the split source, no scratch, and nothing on a part with a full multiply.
  const DeviceTraits d = default_device_traits(Generation::Gen7_5);
  Instruction mul = alu(Mnemonic::Mul, grf_dst(10, 0, Type::D), grf(4, 0, Type::D), grf(6, 0, Type::D));
  Instruction sat = mul;
  sat.saturate = true;
  Run r(a);
  run(a, d, {sat}, scratch_options(), r);
  CHECK(r.status == WorkaroundStatus::Unsupported && r.report.failed_index == 0);
  Instruction ab = mul;
  ab.src[1].abs = true;
  Run r2(a);
  run(a, d, {ab}, scratch_options(), r2);
  CHECK(r2.status == WorkaroundStatus::Unsupported);
  Run r3(a);
  run(a, d, {mul}, WorkaroundOptions{}, r3);
  CHECK(r3.status == WorkaroundStatus::NeedsScratch);
  Run r4(a);
  run(a, default_device_traits(Generation::Gen9), {mul}, scratch_options(), r4);
  CHECK(r4.status == WorkaroundStatus::Ok && r4.out.count() == 1 && r4.out[0] == mul);
  // A word source already in the 16-bit position needs nothing.
  Instruction word = mul;
  word.src[1].type = Type::UW;
  word.src[1].region = {16, 8, 2};
  Run r5(a);
  run(a, d, {word}, scratch_options(), r5);
  CHECK(r5.status == WorkaroundStatus::Ok && r5.out.count() == 1);
}

void test_mul_modifiers(allocators::IAllocator& a) {
  for (Platform p : {Platform::TigerLake, Platform::Dg2, Platform::LunarLake}) {
    const DeviceTraits d = traits(p);
    const Generation g = d.generation;
    const uint8_t exec = 16;
    const Region dvec = g >= Generation::Xe2 ? Region{16, 16, 1} : Region{8, 8, 1};
    Instruction mul = alu(Mnemonic::Mul, grf_dst(10, 0, Type::D), grf(4, 0, Type::D, dvec), grf(6, 0, Type::W, {16, 16, 1}), exec);
    mul.src[1].negate = true;
    mul.src[0].abs = true;
    Run r(a);
    run(a, d, {mul}, scratch_options(exec), r);
    CHECK(r.status == WorkaroundStatus::Ok && r.report.applied_row(Workaround::Wa1604601757) && r.out.count() == 3);
    if (r.out.count() != 3) continue;
    const Instruction& last = r.out[2];
    CHECK(last.op == Mnemonic::Mul && !last.src[0].negate && !last.src[0].abs && !last.src[1].negate && !last.src[1].abs);
    CHECK(all_encode(d, r.out.view()));
    for (uint32_t trial = 0; trial < 20; ++trial) {
      fake_intel_eu::Machine m(g), ref(g);
      fill(m, 0, 32);
      memcpy(ref.grf, m.grf, sizeof(m.grf));
      CHECK(execute(m, r.out.view()));
      CHECK(ref.step(mul));
      for (uint32_t c = 0; c < exec; ++c) CHECK(m.dword(10 + c / (m.reg_bytes / 4), c % (m.reg_bytes / 4)) ==
                                              ref.dword(10 + c / (ref.reg_bytes / 4), c % (ref.reg_bytes / 4)));
    }
  }
  // D x D, or no modifiers: unchanged; Gen11 not in the row.
  const DeviceTraits t = traits(Platform::TigerLake);
  Instruction dd = alu(Mnemonic::Mul, grf_dst(10, 0, Type::D), grf(4, 0, Type::D), grf(6, 0, Type::D));
  dd.src[1].negate = true;
  Run r(a);
  run(a, t, {dd}, scratch_options(), r);
  CHECK(r.status == WorkaroundStatus::Ok && r.out.count() == 1);
  Instruction dw = alu(Mnemonic::Mul, grf_dst(10, 0, Type::D), grf(4, 0, Type::D), grf(6, 0, Type::W, {16, 8, 2}));
  dw.src[1].negate = true;
  Run r2(a);
  run(a, traits(Platform::IceLake), {dw}, scratch_options(), r2);
  CHECK(r2.status == WorkaroundStatus::Ok && r2.out.count() == 1);
}

void test_gen6_math(allocators::IAllocator& a) {
  const DeviceTraits d = default_device_traits(Generation::Gen6);
  // SIMD16 with a scalar source 1 and a negated source 0: copies of both halves, then two SIMD8 halves.
  Instruction m = alu(Mnemonic::Math, grf_dst(20, 0, Type::F), grf(4, 0, Type::F, {8, 8, 1}), grf(8, 4, Type::F, kScalarRegion), 16);
  m.math_function = enums::kMathPow;
  m.compression = 2;
  m.src[0].negate = true;
  Run r(a);
  run(a, d, {m}, scratch_options(16), r);
  CHECK(r.status == WorkaroundStatus::Ok && r.report.applied_row(Workaround::Gen6Math));
  CHECK(r.out.count() == 6);
  if (r.out.count() == 6) {
    for (uint32_t i = 0; i < 4; ++i) CHECK(r.out[i].op == Mnemonic::Mov && r.out[i].exec_size <= 8);
    const Instruction& h0 = r.out[4];
    const Instruction& h1 = r.out[5];
    CHECK(h0.op == Mnemonic::Math && h0.exec_size == 8 && h0.compression == 0 && h0.dst.nr == 20);
    CHECK(h1.op == Mnemonic::Math && h1.exec_size == 8 && h1.compression == 1 && h1.dst.nr == 21);
    for (const Instruction* h : {&h0, &h1})
      for (uint32_t s = 0; s < 2; ++s) {
        CHECK(!h->src[s].negate && !h->src[s].abs && h->src[s].file == RegFile::Grf);
        CHECK(h->src[s].region == (Region{8, 8, 1}) || h->src[s].region == kScalarRegion);
      }
    // The negated source's halves are r4 and r5.
    CHECK(r.out[0].src[0].nr == 4 && r.out[0].src[0].negate && r.out[2].src[0].nr == 5 && r.out[2].src[0].negate);
  }
  CHECK(all_encode(d, r.out.view()));
  // A SIMD8 MATH with packed sources is left alone; an immediate source is copied.
  Instruction ok = alu(Mnemonic::Math, grf_dst(20, 0, Type::F), grf(4, 0, Type::F), Operand{}, 8);
  ok.math_function = enums::kMathInv;
  Run r2(a);
  run(a, d, {ok}, scratch_options(), r2);
  CHECK(r2.status == WorkaroundStatus::Ok && r2.out.count() == 1 && r2.out[0] == ok);
  Instruction imm = ok;
  imm.op = Mnemonic::Math;
  imm.math_function = enums::kMathPow;
  imm.src[1] = immediate(Type::F, 0x40000000u);
  Run r3(a);
  run(a, d, {imm}, scratch_options(), r3);
  CHECK(r3.status == WorkaroundStatus::Ok && r3.out.count() == 2 && r3.out[1].src[1].file == RegFile::Grf);
  // The first half overwriting a source of the second: refused.
  Instruction clash = alu(Mnemonic::Math, grf_dst(5, 0, Type::F), grf(4, 0, Type::F, {8, 8, 1}), grf(8, 0, Type::F, kScalarRegion), 16);
  clash.math_function = enums::kMathPow;
  clash.compression = 2;
  Run r4(a);
  run(a, d, {clash}, scratch_options(16), r4);
  CHECK(r4.status == WorkaroundStatus::Unsupported);
  // Not on Gen7.
  Run r5(a);
  run(a, default_device_traits(Generation::Gen7), {imm}, scratch_options(), r5);
  CHECK(r5.status == WorkaroundStatus::Ok && r5.out.count() == 1);
}

// --- The scoreboard options -----------------------------------------------------------------------------------------------------------

void test_scoreboard_options(allocators::IAllocator& a) {
  const ScoreboardOptions tgl = scoreboard_workaround_options(traits(Platform::TigerLake));
  CHECK(tgl.eot_regdist_one && tgl.eot_writes_accumulator && tgl.masked_waits_on_sync);
  const ScoreboardOptions dg2 = scoreboard_workaround_options(traits(Platform::Dg2));
  CHECK(dg2.eot_regdist_one && !dg2.eot_writes_accumulator && !dg2.masked_waits_on_sync);
  const ScoreboardOptions mtl = scoreboard_workaround_options(traits(Platform::MeteorLake));
  CHECK(!mtl.eot_regdist_one && !mtl.eot_writes_accumulator && !mtl.masked_waits_on_sync);

  for (Platform p : {Platform::TigerLake, Platform::Dg2}) {
    const DeviceTraits d = traits(p);
    const Generation g = d.generation;
    // A load whose result an ADD reads, then the EOT: the ADD waits on the load's token; the EOT carries RegDist 1 and its own token,
    // and any token wait goes on a SYNC.nop before it.
    SendRequest req;
    req.sfid = g >= Generation::Gen12_5 ? enums::kSfidUgm : enums::kSfidHdc1;
    if (g >= Generation::Gen12_5) {
      LscMessage m;
      m.channels = 16;
      req.desc = lsc_descriptor(g, m).value_or(Descriptor{});
    } else {
      req.desc.mlen = 2;
      req.desc.rlen = 2;
      req.desc.function_control = 0x4000;
    }
    req.payload.src0 = grf(30, 0, Type::UD);
    req.response = grf_dst(50, 0, Type::UD);
    req.exec_size = 16;
    const Instruction load = build_send(d, req).value_or(Instruction{});
    Instruction add = alu(Mnemonic::Add, grf_dst(112, 0, Type::UD), grf(50, 0, Type::UD), grf(51, 0, Type::UD), 16);
    add.src[0].region = {8, 8, 1};
    add.src[1].region = {8, 8, 1};
    Instruction e = eot(d);
    e.src[0].nr = 112;
    const Instruction code[] = {load, add, e};
    List<Instruction> out(a);
    List<uint32_t> idx(a);
    ScoreboardOptions o = scoreboard_workaround_options(d);
    CHECK(assign_scoreboard(d, ArrayView<const Instruction>(code, 3), ArrayView<const ScoreboardBlock>(), a, out, idx, o) == ScoreboardStatus::Ok);
    const Instruction& last = out[out.count() - 1];
    CHECK(last.send.eot);
    const Optional<Swsb> s = decode_swsb(g, last.swsb, swsb_class(d, last));
    CHECK(s.has_value() && s.value().regdist == 1);
    if (p == Platform::TigerLake) {
      // Masked ADD: its token wait is on a SYNC.nop of its own.
      CHECK(out.count() >= 4 && out[1].op == Mnemonic::Sync && out[1].no_mask);
      const Optional<Swsb> as = decode_swsb(g, out[2].swsb, SwsbClass::Ordered);
      CHECK(out[2].op == Mnemonic::Add && as.has_value() && as.value().mode == SbidMode::None);
    }
    // Without the options the ADD carries its token wait itself.
    List<Instruction> plain(a);
    CHECK(assign_scoreboard(d, ArrayView<const Instruction>(code, 3), ArrayView<const ScoreboardBlock>(), a, plain, idx) == ScoreboardStatus::Ok);
    CHECK(plain[1].op == Mnemonic::Add);
    const Optional<Swsb> ps = decode_swsb(g, plain[1].swsb, SwsbClass::Ordered);
    CHECK(ps.has_value() && ps.value().mode == SbidMode::Dst);
  }
}

// --- Compiler decisions ----------------------------------------------------------------------------------------------------------------

void test_decisions() {
  LscFence f;
  f.scope = enums::kLscFenceGpu;
  f.flush = enums::kLscFlushTypeNone;
  CHECK(lsc_fence_for_device(traits(Platform::Dg2), f).wa_14012437816);
  CHECK(lsc_fence_flush(lsc_fence_for_device(traits(Platform::Dg2), f)) == enums::kLscFlushTypeNone6);
  CHECK(lsc_fence_flush(lsc_fence_for_device(traits(Platform::ArrowLakeU), f)) == enums::kLscFlushTypeNone6);
  CHECK(lsc_fence_flush(lsc_fence_for_device(traits(Platform::MeteorLake), f)) == enums::kLscFlushTypeNone);
  CHECK(sampler_keeps_cube_coordinates(traits(Platform::Dg2), true) && !sampler_keeps_cube_coordinates(traits(Platform::Dg2), false));
  CHECK(!sampler_keeps_cube_coordinates(traits(Platform::MeteorLake), true));
  CHECK(fragment_max_dispatch_width(traits(Platform::IceLake), true) == 8);
  CHECK(fragment_max_dispatch_width(traits(Platform::Dg2), true) == 8);
  CHECK(fragment_max_dispatch_width(traits(Platform::Dg2), false) == 32);
  CHECK(fragment_max_dispatch_width(traits(Platform::LunarLake), true) == 32);
  CHECK(fragment_max_dispatch_width(default_device_traits(Generation::Gen9), true) == 32);
  CHECK(!coarse_pixel_allowed(traits(Platform::Dg2), true, true) && coarse_pixel_allowed(traits(Platform::Dg2), true, false));
  CHECK(coarse_pixel_allowed(traits(Platform::Dg2), false, true) && coarse_pixel_allowed(traits(Platform::LunarLake), true, true));
  CHECK(mesh_needs_flat_per_primitive_attributes(traits(Platform::AtsM), true, true));
  CHECK(!mesh_needs_flat_per_primitive_attributes(traits(Platform::AtsM), true, false));
  CHECK(mesh_needs_flat_per_primitive_attributes(traits(Platform::ArrowLakeU, kSteppingA0), true, true));
  CHECK(!mesh_needs_flat_per_primitive_attributes(traits(Platform::ArrowLakeU, kSteppingB0), true, true));
  CHECK(!mesh_needs_flat_per_primitive_attributes(traits(Platform::ArrowLakeU), true, true));
  CHECK(mesh_needs_layer_viewport_for_shading_rate(traits(Platform::Battlemage), true));
  CHECK(mesh_needs_layer_viewport_for_shading_rate(traits(Platform::LunarLake, 0x01), true));
  CHECK(!mesh_needs_layer_viewport_for_shading_rate(traits(Platform::LunarLake), true));
  CHECK(!mesh_needs_layer_viewport_for_shading_rate(traits(Platform::Battlemage), false));
}

void test_tes_end() {
  const DeviceTraits icl = traits(Platform::IceLake);
  const Optional<Wa1805992985Code> c = tes_end_of_thread_wa_1805992985(icl, grf(3, 0, Type::UD), grf(40, 0, Type::UD), grf(118, 0, Type::UD));
  CHECK(c.has_value());
  if (c.has_value()) {
    const Wa1805992985Code& k = c.value();
    CHECK(k.count == 10);
    CHECK(k.items[0].op == Mnemonic::Fbl && k.items[0].src[0].nr == arf::kMask);
    CHECK(k.items[2].op == Mnemonic::Add && k.items[2].src[1].imm == 3u * 32u);
    CHECK(k.items[3].op == Mnemonic::Mov && k.items[3].src[0].indirect && k.items[3].dst.nr == 118);
    CHECK(k.items[4].src[0].imm == 0x10000u && k.items[4].dst.nr == 119);
    for (uint32_t r = 0; r < 4; ++r) CHECK(k.items[5 + r].dst.nr == 120 + r && k.items[5 + r].src[0].imm == 0);
    const Instruction& s = k.items[9];
    CHECK(s.op == Mnemonic::Send || s.op == Mnemonic::Sends);
    CHECK(s.send.eot && s.send.sfid == enums::kSfidUrb && s.no_mask && s.exec_size == 8 && s.src[0].nr == 118);
    const Descriptor dd = parse_descriptor(icl.generation, s.send.desc);
    CHECK(dd.mlen == 6 && dd.rlen == 0);
    for (uint32_t i = 0; i < k.count; ++i) CHECK(k.items[i].no_mask);
    CHECK(eot_payload_ok(icl, s));
  }
  CHECK(tes_end_of_thread_wa_1805992985(traits(Platform::ElkhartLake), grf(3, 0, Type::UD), grf(40, 0, Type::UD), grf(118, 0, Type::UD)).has_value());
  // Not on other platforms; a payload outside r112 to r127, or overlapping the handles or temporary.
  CHECK(!tes_end_of_thread_wa_1805992985(traits(Platform::TigerLake), grf(3, 0, Type::UD), grf(40, 0, Type::UD), grf(118, 0, Type::UD)).has_value());
  CHECK(!tes_end_of_thread_wa_1805992985(icl, grf(3, 0, Type::UD), grf(40, 0, Type::UD), grf(100, 0, Type::UD)).has_value());
  CHECK(!tes_end_of_thread_wa_1805992985(icl, grf(3, 0, Type::UD), grf(40, 0, Type::UD), grf(124, 0, Type::UD)).has_value());
  CHECK(!tes_end_of_thread_wa_1805992985(icl, grf(120, 0, Type::UD), grf(40, 0, Type::UD), grf(118, 0, Type::UD)).has_value());
  CHECK(!tes_end_of_thread_wa_1805992985(icl, grf(3, 0, Type::UD), grf(3, 0, Type::UD), grf(118, 0, Type::UD)).has_value());
}

}  // namespace

int main() {
  drivertest::DmaArena arena;
  test_platforms();
  test_applies();
  test_clear_arf(arena);
  test_eot_range(arena);
  test_tgl_eot_and_first(arena);
  test_ugm_fence(arena);
  test_slm_fence(arena);
  test_any_live(arena);
  test_mul_pairs(arena);
  test_half_math(arena);
  test_subdword(arena);
  test_cr0(arena);
  test_dword_multiply(arena);
  test_mul_modifiers(arena);
  test_gen6_math(arena);
  test_scoreboard_options(arena);
  test_decisions();
  test_tes_end();
  if (g_failed) {
    printf("IntelEuWorkaroundTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelEuWorkaroundTest: all passed\n");
  return 0;
}
