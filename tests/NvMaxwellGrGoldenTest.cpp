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

// The golden-context generation of the Maxwell/Pascal unit against section 7.10 "Golden context" of docs/Hardware/Nvidia/MaxwellPascal.md,
// on the Falcon unit's FECS/GPCCS model (tests/FakeNvFalconGr.hpp, read only) for NVIDIA's firmware and on a mailbox model written here for
// nouveau's (command 1 through 0x409500/0x409504, the 0x409000 = 0x100 save): the step order of the dGPU generation (GM204, GP102), the
// GM107 order with the generated lists and the GM107 fix-ups, the GM20B order (0x408908 from 0x410108, no 0x406500, the skip table
// cleared, the page pool and bundle buffer last), the image copied and the instance words cleared, and the failures (bad inputs with
// nothing written, the FE power wait, a refused bind, a failed save, a GR idle timeout with 0x404154 restored, a lost GPU, and the copy
// out of memory).
#include <algorithm>
#include <vector>
#include "DmaArena.hpp"
#include "FakeNvFalconGr.hpp"
#include "FakeNvMaxwellCheck.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Falcon/NvFalconChip.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellGrGolden.hpp"

using namespace hardware::nv_maxwell;
using namespace hardware::nv_falcon;
using drivertest::FakeNvFalconGr;
using drivertest::FakeNvGpu;
using W = drivertest::RegisterModel::Write;

namespace {

constexpr uint32_t kGrEngine = 0;
constexpr uint64_t kInstanceAddress = 0x0012'3000;
constexpr uint64_t kContextVa = 0x0040'0000;
constexpr uint32_t kContextSize = 0x2000;

NvFalconChip falcon_chip(uint32_t chipset) {
  NvFalconChip chip;
  (void)nv_falcon_chip(chipset, &chip);
  return chip;
}
NvFalconConfig config_for(uint32_t chipset, NvFalconEngine engine) {
  NvFalconConfig config;
  if (nv_falcon_config(falcon_chip(chipset), engine, {}, &config) != NvFalconStatus::Ok) return NvFalconConfig{};
  return config;
}

NvMaxwellGrTopology topology(const NvMaxwellChip& c) {
  NvMaxwellGrTopology t;
  if (c.gr == NvMaxwellGr::Gm20b) {
    t.gpc_nr = 1;
    t.rop_nr = 1;
    t.ppc_nr = c.ppc_per_gpc;
    t.tpc_nr[0] = 2;
    t.tpc_max = 2;
    t.tpc_total = 2;
    t.ppc_tpc_mask[0][0] = 0x3;
    t.ppc_tpc_nr[0][0] = 2;
    t.ppc_tpc_min = t.ppc_tpc_max = 2;
  } else {
    t.gpc_nr = 2;
    t.rop_nr = 2;
    t.ppc_nr = c.ppc_per_gpc;
    t.tpc_nr[0] = 3;
    t.tpc_nr[1] = 2;
    t.tpc_max = 3;
    t.tpc_total = 5;
    t.ppc_tpc_mask[0][0] = 0x7;
    t.ppc_tpc_mask[1][0] = 0x3;
    t.ppc_tpc_nr[0][0] = 3;
    t.ppc_tpc_nr[1][0] = 2;
    t.ppc_tpc_min = 2;
    t.ppc_tpc_max = 3;
    t.pes_mask[0] = 0x1;
    t.pes_mask[1] = 0x3;
  }
  if (nvmaxwell_gr_build_maps(c, &t) != NvMaxwellStatus::Ok) {
    printf("test set-up: build_maps failed\n");
    ++nvmaxtest::g_failed;
  }
  return t;
}

// Small firmware lists in the parsed form (the parsers are NvMaxwellGrFirmwareTest's).
constexpr NvMaxwellGrListEntry kCtx[] = {{0x404000, 0x11, 1, 4, 0}, {0x418800, 0x22, 2, 4, 0}};
constexpr NvMaxwellGrListEntry kBundles[] = {{0x00001000, 0x33, 1, 4, 0}, {0x0000e100, 0x0, 1, 4, 0}, {0x00001010, 0x44, 1, 4, 0}};
constexpr NvMaxwellGrListEntry kMethods[] = {{0x0200, 0x55, 2, 4, 0xb197}, {0x0400, 0x66, 1, 4, 0xb1c0}};

struct Rig {
  Rig(uint16_t chipset, bool nouveau)
      : gpu(nvmaxtest::boot0(chipset)),
        model(gpu, nouveau ? FakeNvFalconGr::Firmware::Builtin : FakeNvFalconGr::Firmware::External, 0x4000),
        c(nvmaxtest::chip(chipset)),
        fecs(gpu.bar, gpu.time, config_for(chipset, NvFalconEngine::Fecs)),
        gpccs(gpu.bar, gpu.time, config_for(chipset, NvFalconEngine::Gpccs)),
        gr(fecs, gpccs, falcon_chip(chipset)),
        topo(topology(c)),
        instance(0x1000, 0xee),
        context(kGrGoldenReserved + kContextSize, 0),
        golden(arena) {
    in.topology = &topo;
    in.scratch = &scratch;
    in.gr_engine = kGrEngine;
    in.context_size = kContextSize;
    in.nouveau_firmware = nouveau;
    if (c.gr != NvMaxwellGr::Gm107) {
      in.ctx = ArrayView<const NvMaxwellGrListEntry>(kCtx);
      in.bundles = ArrayView<const NvMaxwellGrListEntry>(kBundles);
      in.methods = ArrayView<const NvMaxwellGrListEntry>(kMethods);
    }
    mem.instance = ByteView(instance.data(), instance.size());
    mem.instance_address = kInstanceAddress;
    mem.context = ByteView(context.data(), context.size());
    mem.context_va = kContextVa;
    mem.buffers = {0x0100'0000, 0x0110'0000, 0x0120'0000};
    // The FE power mode: bit 4 (busy) of a written mode clears once the FE has switched (5.9).
    gpu.bar.define(0x404170).self_clearing(0x10);
    // GR enabled in PMC, idle, no context switch on the GR engine.
    gpu.bar.poke(0x000200, 1u << 12);
    gpu.bar.poke(0x410108, 0x5);
    // What FECS leaves in the image when it saves (the test's own pattern).
    for (uint32_t i = 0; i < kContextSize; ++i) context[kGrGoldenReserved + i] = static_cast<uint8_t>(i * 7 + 1);
    if (nouveau) {
      gpu.bar.define(0x409504).on_write([this](uint64_t command) {
        commands.push_back(static_cast<uint32_t>(command));
        bound_word = static_cast<uint32_t>(gpu.bar.peek(0x409500));
        if (command == 1 && !refuse_load) gpu.bar.poke(0x409800, gpu.bar.peek(0x409800) | 0x80000000u);
      });
      gpu.bar.define(0x409000).on_write([this](uint64_t v) {
        if (v == 0x100 && !refuse_save) gpu.bar.poke(0x409b00, gpu.bar.peek(0x409b00) & ~uint64_t{0x80000000u});
      });
      gpu.bar.poke(0x409b00, 0x80000000u);
    } else {
      // The firmware runs before the golden context (7.10 "Start"; the ACR loaded it, so only the start).
      NvFalconGrSizes sizes;
      if (gr.start_external(NvFalconGrImages{}, &sizes) != NvFalconStatus::Ok) {
        printf("test set-up: FECS did not start\n");
        ++nvmaxtest::g_failed;
      }
      model.clear_methods();
    }
    gpu.bar.clear_log();
  }
  NvMaxwellStatus run(NvMaxwellGoldenReport* report = nullptr) {
    return nvmaxwell_gr_golden(c, gpu.bar, gpu.time, gr, in, mem, golden, report);
  }
  // Position of the first write of `value` to `offset` from `from` on (SIZE_MAX: none).
  size_t at(uint64_t offset, uint64_t value, size_t from = 0) const {
    const std::vector<W> w = gpu.bar.writes();
    for (size_t i = from; i < w.size(); ++i)
      if (w[i].offset == offset && w[i].value == value) return i;
    return SIZE_MAX;
  }
  size_t first(uint64_t offset) const {
    const std::vector<W> w = gpu.bar.writes();
    for (size_t i = 0; i < w.size(); ++i)
      if (w[i].offset == offset) return i;
    return SIZE_MAX;
  }
  size_t last(uint64_t offset) const {
    const std::vector<W> w = gpu.bar.writes();
    for (size_t i = w.size(); i-- > 0;)
      if (w[i].offset == offset) return i;
    return SIZE_MAX;
  }
  uint32_t instance_word(uint32_t at) const {
    return uint32_t{instance[at]} | uint32_t{instance[at + 1]} << 8 | uint32_t{instance[at + 2]} << 16 | uint32_t{instance[at + 3]} << 24;
  }
  bool image_copied() const {
    if (golden.size() != kContextSize) return false;
    const ConstByteView g = golden.view();
    for (uint32_t i = 0; i < kContextSize; ++i)
      if (g[i] != context[kGrGoldenReserved + i]) return false;
    return true;
  }

  FakeNvGpu gpu;
  FakeNvFalconGr model;
  NvMaxwellChip c;
  NvFalcon fecs, gpccs;
  NvFalconGr gr;
  NvMaxwellGrTopology topo;
  NvMaxwellRegWrites scratch;
  std::vector<uint8_t> instance, context;
  drivertest::DmaArena arena;
  ByteBuffer golden;
  NvMaxwellGoldenInputs in;
  NvMaxwellGoldenMemory mem;
  std::vector<uint32_t> commands;
  uint32_t bound_word = 0;
  bool refuse_load = false, refuse_save = false;
};

bool clean(const FakeNvFalconGr& gr) {
  const auto list = gr.violations();
  for (const auto& v : list) printf("  violation: %s\n", v.c_str());
  return list.empty();
}

void test_reset() {
  Rig r(0x124, false);
  CHECK(nvmaxwell_gr_golden_reset(r.gpu.bar, r.gpu.time, r.gr) == NvMaxwellStatus::Ok);
  const size_t on = r.at(0x404170, 0x12), fecs = r.at(0x409614, 0x70), autom = r.at(0x404170, 0x10), scc = r.at(0x40802c, 1);
  CHECK(on != SIZE_MAX && fecs != SIZE_MAX && autom != SIZE_MAX && scc != SIZE_MAX);
  CHECK(on < fecs && fecs < autom && autom < scc);

  // The FE never leaves its busy state: Timeout, FECS not reset.
  Rig busy(0x124, false);
  busy.gpu.bar.define(0x404170).on_read([](uint64_t v) { return v | 0x10; });
  CHECK(nvmaxwell_gr_golden_reset(busy.gpu.bar, busy.gpu.time, busy.gr) == NvMaxwellStatus::Timeout);
  CHECK(busy.first(0x409614) == SIZE_MAX);
}

// GM204 with NVIDIA's firmware: steps 1-6 in order.
void test_gm204() {
  Rig r(0x124, false);
  NvMaxwellGoldenReport report;
  r.gpu.bar.poke(0x404154, 0x400);
  r.gpu.bar.poke(0x419a3c, 0xff);
  CHECK(r.run(&report) == NvMaxwellStatus::Ok);
  CHECK(clean(r.model));
  CHECK(report.bound && report.saved);
  CHECK_EQ(report.idle_timeout, 0x400u);
  const uint32_t word = 0x80000000u | static_cast<uint32_t>(kInstanceAddress >> 12);
  CHECK_EQ(report.instance_word, word);
  // Bind (method 3) and save (method 9) with the instance word.
  const std::vector<uint32_t> methods = r.model.methods(), args = r.model.arguments();
  CHECK(methods.size() == 2 && methods[0] == 0x03 && methods[1] == 0x09);
  CHECK(args.size() == 2 && args[0] == word && args[1] == word);
  CHECK_EQ(r.model.bound(), word);

  // Step order.
  const size_t scc = r.at(0x40802c, 1);
  const size_t ctx = r.at(0x404000, 0x11);
  const size_t idle_off = r.at(0x404154, 0);
  const size_t pool = r.first(0x40800c);
  const size_t enable = r.first(0x418c6c);
  const size_t sweep = r.first(0x405870);
  const size_t bundle_on = r.at(0x400208, 0x80000000u);
  const size_t bundle_off = r.at(0x400208, 0, bundle_on);
  const size_t restore = r.at(0x404154, 0x400);
  const size_t method_default = r.first(0x404488);
  const size_t fix = r.first(0x418e94);
  const size_t fix2 = r.last(0x419a3c);
  CHECK(scc < ctx && ctx < idle_off && idle_off < pool && pool < enable && enable < sweep && sweep < bundle_on);
  CHECK(bundle_on < bundle_off && bundle_off < restore && restore < method_default && method_default < fix && fix < fix2);
  CHECK_EQ(r.gpu.bar.peek(0x418e94), 0xc4230000u);
  CHECK_EQ(r.gpu.bar.peek(0x418e4c), 0x70000000u);
  CHECK_EQ(r.gpu.bar.peek(0x419a3c), 0xebu);   // bits 4 and 2 cleared
  CHECK_EQ(r.first(0x408840), SIZE_MAX);       // GP102 only
  // The unit enables are set.
  CHECK((r.gpu.bar.peek(0x4064c0) & 0x80000000u) != 0);
  CHECK((r.gpu.bar.peek(0x405800) & (1u << 27)) != 0);
  // Step 5: 0x409b00 bit 31 cleared after the save.
  CHECK((r.gpu.bar.peek(0x409b00) & 0x80000000u) == 0);
  // The ZCULL / PM words of the image written at the bind (before FECS saved over them, which the model does not do).
  CHECK(r.image_copied());
  CHECK(r.golden.size() > 0x1c && r.golden.view()[0x1c] == 1u);
  // The instance words are cleared again.
  CHECK_EQ(r.instance_word(0x210), 0u);
  CHECK_EQ(r.instance_word(0x214), 0u);
  CHECK_EQ(report.image_bytes, kContextSize);
}

// The context pointer is in the instance block while FECS binds: VA + CB_RESERVED | 4.
void test_context_pointer_during_bind() {
  Rig r(0x124, false);
  uint32_t low = 0, high = 0xdead;
  r.gpu.bar.define(0x409504).on_write([&](uint64_t method) {
    if (method == 0x03) {
      low = r.instance_word(0x210);
      high = r.instance_word(0x214);
      r.gpu.bar.poke(0x409800, r.gpu.bar.peek(0x409800) | 0x10);
    } else if (method == 0x09) {
      r.gpu.bar.poke(0x409800, r.gpu.bar.peek(0x409800) | 0x1);
    }
  });
  CHECK(r.run() == NvMaxwellStatus::Ok);
  CHECK_EQ(low, static_cast<uint32_t>(kContextVa + kGrGoldenReserved) | 4u);
  CHECK_EQ(high, 0u);
}

void test_gp102() {
  Rig r(0x132, false);
  r.gpu.bar.poke(0x408840, 0xf);
  CHECK(r.run() == NvMaxwellStatus::Ok);
  CHECK(clean(r.model));
  CHECK_EQ(r.gpu.bar.peek(0x408840), 0xcu);
  CHECK_EQ(r.first(0x418e94), SIZE_MAX);   // GM200..GM206 only
  CHECK(r.first(0x419a3c) != SIZE_MAX);
  CHECK(r.image_copied());
}

// GM107 with nouveau's firmware: the generated lists, command 1, the 0x409000 save, the GM107 fix-ups.
void test_gm107_nouveau() {
  Rig r(0x117, true);
  CHECK(r.run() == NvMaxwellStatus::Ok);
  const uint32_t word = 0x80000000u | static_cast<uint32_t>(kInstanceAddress >> 12);
  CHECK(r.commands.size() == 1 && r.commands[0] == 1);
  CHECK_EQ(r.bound_word, word);
  const size_t clr = r.at(0x409840, 0x80000000u), push = r.at(0x409504, 1);
  CHECK(clr < push);
  // The hub list is first, then gpc_0, zcull, gpc_1, tpc, ppc.
  const NvMaxwellGrListEntry& hub = kNvMaxwellGm107CtxHub[0];
  const NvMaxwellGrListEntry& ppc = kNvMaxwellGm107CtxPpc[0];
  const size_t h = r.at(hub.address, hub.value, push), p = r.at(ppc.address, ppc.value, push);
  CHECK(h != SIZE_MAX && p != SIZE_MAX && h < p);
  // Bundles and method defaults from the generated tables.
  CHECK(r.first(0x400200) != SIZE_MAX);
  CHECK(r.first(0x404488) != SIZE_MAX);
  // Fix-ups.
  CHECK((r.gpu.bar.peek(0x419e00) & 0x00808080u) == 0x00808080u);
  CHECK((r.gpu.bar.peek(0x419ccc) & 0x80000000u) != 0);
  CHECK((r.gpu.bar.peek(0x419f80) & 0x80000000u) != 0);
  CHECK((r.gpu.bar.peek(0x419f88) & 0x80000000u) != 0);
  // GM107's floorsweep writes 0x406500 = 1 and clears 0x419f78 bit 3.
  CHECK_EQ(r.gpu.bar.peek(0x406500), 1u);
  // The save: 0x409b04 bit 31 cleared, 0x409000 = 0x100, 0x409b00 bit 31 clear.
  const size_t save = r.at(0x409000, 0x100);
  CHECK(save != SIZE_MAX && r.last(0x409b04) < save);
  CHECK(r.image_copied());
  CHECK(r.model.methods().empty());   // no NVIDIA method
}

// GM20B: its own order.
void test_gm20b() {
  Rig r(0x12b, false);
  r.gpu.bar.poke(0x404154, 0x123);
  CHECK(r.run() == NvMaxwellStatus::Ok);
  CHECK(clean(r.model));
  CHECK_EQ(r.gpu.bar.peek(0x408908), 0x80000005u);
  const size_t b00 = r.first(0x405b00), b908 = r.first(0x408908);
  CHECK(b00 != SIZE_MAX && b00 < b908);
  CHECK_EQ(r.first(0x406500), SIZE_MAX);
  for (uint32_t i = 0; i < 8; ++i) CHECK_EQ(r.gpu.bar.peek(0x4064d0 + 4 * i), 0u);
  // Attribute setup early, page pool and bundle buffer last (after the bundles), method defaults before the bundles.
  const size_t attrib = r.first(0x418810), enable = r.first(0x418c6c);
  const size_t method_default = r.first(0x404488), bundle = r.first(0x400200);
  const size_t pool = r.first(0x40800c), bundle_buf = r.first(0x408004);
  CHECK(attrib < enable && enable < b00 && b00 < method_default && method_default < bundle && bundle < pool && pool < bundle_buf);
  const size_t restore = r.at(0x404154, 0x123);
  CHECK(b908 < restore && restore < method_default);
  CHECK_EQ(r.first(0x419a3c), SIZE_MAX);   // no fix-ups in the GM20B order
  CHECK(r.image_copied());
}

void test_buffer_parts() {
  CHECK_EQ(nvmaxwell_gr_buffer_write_part(0x40800c), 0u);
  CHECK_EQ(nvmaxwell_gr_buffer_write_part(0x418e30), 0u);
  CHECK_EQ(nvmaxwell_gr_buffer_write_part(0x408008), 1u);
  CHECK_EQ(nvmaxwell_gr_buffer_write_part(0x4064c8), 1u);
  CHECK_EQ(nvmaxwell_gr_buffer_write_part(0x418810), 2u);
  CHECK_EQ(nvmaxwell_gr_buffer_write_part(0x405830), 2u);
}

// Bad inputs: nothing is written.
void test_bad_inputs() {
  struct Case {
    const char* name;
    void (*spoil)(Rig&);
    NvMaxwellStatus expected;
  };
  const Case cases[] = {
      {"no topology", [](Rig& r) { r.in.topology = nullptr; }, NvMaxwellStatus::BadArgument},
      {"no scratch", [](Rig& r) { r.in.scratch = nullptr; }, NvMaxwellStatus::BadArgument},
      {"tiny context", [](Rig& r) { r.in.context_size = 0x80; }, NvMaxwellStatus::BadArgument},
      {"buffer short", [](Rig& r) { r.mem.context = r.mem.context.first(kGrGoldenReserved + kContextSize - 1); }, NvMaxwellStatus::BadArgument},
      {"instance short", [](Rig& r) { r.mem.instance = r.mem.instance.first(0x214); }, NvMaxwellStatus::BadArgument},
      {"instance unaligned", [](Rig& r) { r.mem.instance_address += 0x100; }, NvMaxwellStatus::BadArgument},
      {"instance high", [](Rig& r) { r.mem.instance_address = 1ull << 40; }, NvMaxwellStatus::BadArgument},
      {"target bits", [](Rig& r) { r.mem.instance_target = 1; }, NvMaxwellStatus::BadArgument},
      {"va unaligned", [](Rig& r) { r.mem.context_va += 0x10; }, NvMaxwellStatus::BadArgument},
      {"va high", [](Rig& r) { r.mem.context_va = (1ull << 40) - 0x1000; }, NvMaxwellStatus::BadArgument},
      {"no ctx list", [](Rig& r) { r.in.ctx = {}; }, NvMaxwellStatus::BadArgument},
      {"bad method", [](Rig& r) {
         static constexpr NvMaxwellGrListEntry bad[] = {{0x4000, 1, 1, 4, 0xb197}};
         r.in.methods = ArrayView<const NvMaxwellGrListEntry>(bad);
       }, NvMaxwellStatus::BadArgument},
      {"method without class", [](Rig& r) {
         static constexpr NvMaxwellGrListEntry bad[] = {{0x100, 1, 1, 4, 0}};
         r.in.methods = ArrayView<const NvMaxwellGrListEntry>(bad);
       }, NvMaxwellStatus::BadArgument},
      {"bundle count 0", [](Rig& r) {
         static constexpr NvMaxwellGrListEntry bad[] = {{0x100, 1, 0, 4, 0}};
         r.in.bundles = ArrayView<const NvMaxwellGrListEntry>(bad);
       }, NvMaxwellStatus::BadArgument},
      {"ctx unaligned", [](Rig& r) {
         static constexpr NvMaxwellGrListEntry bad[] = {{0x404001, 1, 1, 4, 0}};
         r.in.ctx = ArrayView<const NvMaxwellGrListEntry>(bad);
       }, NvMaxwellStatus::BadArgument},
      {"nouveau on Pascal", [](Rig& r) { r.in.nouveau_firmware = true; }, NvMaxwellStatus::Unsupported},
  };
  for (const Case& test : cases) {
    Rig r(test.expected == NvMaxwellStatus::Unsupported ? 0x134 : 0x124, false);
    test.spoil(r);
    r.gpu.bar.clear_log();
    const NvMaxwellStatus s = r.run();
    if (s != test.expected || r.gpu.bar.write_count() != 0) printf("  case %s: status %s, %zu writes\n", test.name, nvmaxwell_status_name(s), (size_t)r.gpu.bar.write_count());
    CHECK(s == test.expected);
    CHECK_EQ(r.gpu.bar.write_count(), 0u);
  }
  // GM107 takes the generated lists: firmware lists are refused.
  Rig gm107(0x117, true);
  gm107.in.ctx = ArrayView<const NvMaxwellGrListEntry>(kCtx);
  gm107.gpu.bar.clear_log();
  CHECK(gm107.run() == NvMaxwellStatus::BadArgument);
  CHECK_EQ(gm107.gpu.bar.write_count(), 0u);
}

void test_failures() {
  // FECS refuses the bind: FirmwareError, no generation, instance cleared, golden empty.
  {
    Rig r(0x124, false);
    r.model.answer = FakeNvFalconGr::Answer::Error;
    NvMaxwellGoldenReport report;
    CHECK(r.run(&report) == NvMaxwellStatus::FirmwareError);
    CHECK(!report.bound);
    CHECK_EQ(r.first(0x404154), SIZE_MAX);
    CHECK_EQ(r.instance_word(0x210), 0u);
    CHECK_EQ(r.golden.size(), 0u);
  }
  // The bind never answers: Timeout.
  {
    Rig r(0x124, false);
    r.model.answer = FakeNvFalconGr::Answer::Silent;
    CHECK(r.run() == NvMaxwellStatus::Timeout);
    CHECK_EQ(r.instance_word(0x214), 0u);
  }
  // nouveau's firmware does not load the channel: Timeout.
  {
    Rig r(0x117, true);
    r.refuse_load = true;
    CHECK(r.run() == NvMaxwellStatus::Timeout);
    CHECK_EQ(r.first(0x404154), SIZE_MAX);
  }
  // nouveau's firmware never finishes the save: Timeout, nothing copied.
  {
    Rig r(0x117, true);
    r.refuse_save = true;
    CHECK(r.run() == NvMaxwellStatus::Timeout);
    CHECK_EQ(r.golden.size(), 0u);
    CHECK_EQ(r.instance_word(0x210), 0u);
  }
  // GR never idles after the bundles: Timeout, 0x404154 restored, no save.
  {
    Rig r(0x124, false);
    r.gpu.bar.poke(0x404154, 0x400);
    int reads = 0;
    r.gpu.bar.define(0x40060c).on_read([&](uint64_t v) { return ++reads > 2 ? (v | 1) : v; });
    CHECK(r.run() == NvMaxwellStatus::Timeout);
    CHECK_EQ(r.gpu.bar.peek(0x404154), 0x400u);
    const std::vector<uint32_t> methods = r.model.methods();
    CHECK(std::find(methods.begin(), methods.end(), 0x09u) == methods.end());
    CHECK_EQ(r.golden.size(), 0u);
  }
  // The save fails.
  {
    Rig r(0x124, false);
    r.gpu.bar.define(0x409504).on_write([&](uint64_t method) {
      if (method == 0x03) r.gpu.bar.poke(0x409800, r.gpu.bar.peek(0x409800) | 0x10);
      if (method == 0x09) r.gpu.bar.poke(0x409800, r.gpu.bar.peek(0x409800) | 0x2);
    });
    NvMaxwellGoldenReport report;
    CHECK(r.run(&report) == NvMaxwellStatus::FirmwareError);
    CHECK(report.bound && !report.saved);
    CHECK_EQ(r.golden.size(), 0u);
  }
  // The GPU is gone: DeviceLost from the first wait.
  {
    Rig r(0x124, false);
    r.gpu.bar.set_dead(true);
    CHECK(r.run() == NvMaxwellStatus::DeviceLost);
  }
  // The copy cannot allocate: OutOfMemory, nothing kept.
  {
    Rig r(0x124, false);
    r.arena.fail_after(0);
    CHECK(r.run() == NvMaxwellStatus::OutOfMemory);
    CHECK_EQ(r.golden.size(), 0u);
    CHECK_EQ(r.instance_word(0x210), 0u);
    CHECK_EQ(r.arena.live_heap_allocations(), 0u);
  }
}

}  // namespace

int main() {
  test_reset();
  test_gm204();
  test_context_pointer_during_bind();
  test_gp102();
  test_gm107_nouveau();
  test_gm20b();
  test_buffer_parts();
  test_bad_inputs();
  test_failures();
  return nvmaxtest::report("NvMaxwellGrGoldenTest");
}
