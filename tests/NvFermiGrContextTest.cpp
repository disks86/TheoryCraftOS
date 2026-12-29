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

// NvFermiGrContext against register models: the global-buffer sizes, the patch list of NVC0Fermi.md 11.2 in all three attribute forms
// (values worked out by hand from the formulas), the channel context image with both header forms, the golden-context generation of 11.3
// for both firmware kinds with a FECS that answers its host interface and a "hardware" save that writes the image, every failure path
// (stuck front-end power, a binding that fails, a channel that never becomes current, PGRAPH that never idles, a save that never ends),
// and 7.6 step 17.
#include <vector>
#include "FakeDriverTime.hpp"
#include "FakeNvFermiCheck.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiGrContext.hpp"
#include "RegisterModel.hpp"

using namespace hardware::nv_fermi;
using drivertest::FakeDriverTime;
using drivertest::RegisterModel;

namespace {

constexpr uint64_t kBar0 = 16u << 20;
constexpr uint32_t kHwcfg = 0x00010040;
constexpr uint32_t kCtx = 0x2000;
// The hub golden list writes 0x404154 = 0x400 (GoldenContext.md): the value step 7.3 saves and 7.8 restores.
constexpr uint32_t kListTimeout = 0x400;

uint32_t get32(const std::vector<uint8_t>& v, uint64_t offset) {
  return uint32_t{v[offset]} | uint32_t{v[offset + 1]} << 8 | uint32_t{v[offset + 2]} << 16 | uint32_t{v[offset + 3]} << 24;
}
uint32_t last(RegisterModel& b, uint32_t offset) {
  const auto values = b.writes_to(offset);
  return values.empty() ? 0xdeadbeefu : static_cast<uint32_t>(values.back());
}

NvFermiGrTopology topology_of(std::initializer_list<uint8_t> tpcs, uint8_t ppc_mask = 0) {
  NvFermiGrTopology t;
  t.gpc_nr = static_cast<uint8_t>(tpcs.size());
  t.rop_nr = 1;
  uint32_t g = 0;
  for (uint8_t n : tpcs) {
    t.tpc_nr[g] = n;
    t.ppc_tpc_mask[g] = ppc_mask;
    ++g;
  }
  CHECK(nvf_gr_compute_layout(&t));
  return t;
}

const NvFermiGrGlobals kGlobals{0x1000000, 0x1008000, 0x1010000};

void sizes() {
  const NvFermiChip gf100 = nvfermitest::chip(0xc0), gf108 = nvfermitest::chip(0xc1), gf117 = nvfermitest::chip(0xd7),
                    gf119 = nvfermitest::chip(0xd9), gf114 = nvfermitest::chip(0xce);
  CHECK(nvf_gr_attrib_params(gf100).form == NvFermiAttribForm::Basic && nvf_gr_attrib_params(gf114).form == NvFermiAttribForm::Basic);
  CHECK(nvf_gr_attrib_params(gf108).form == NvFermiAttribForm::Alpha && nvf_gr_attrib_params(gf119).form == NvFermiAttribForm::Alpha);
  const NvFermiAttribParams p117 = nvf_gr_attrib_params(gf117);
  CHECK(p117.form == NvFermiAttribForm::Ppc && p117.alpha_nr == 0x324 && p117.alpha_nr_max == 0x7ff);
  CHECK(nvf_gr_attrib_buffer_bytes(gf100, topology_of({4, 4, 4, 3})) == 0x20u * 0x324 * 15);
  CHECK(nvf_gr_attrib_buffer_bytes(gf108, topology_of({2})) == 0x20u * (0x324 + 0x324) * 2);
  CHECK(nvf_gr_attrib_buffer_bytes(gf117, topology_of({2}, 3)) == 0x20u * (0x324 + 0x7ff) * 2);
}

void patch_basic() {
  const NvFermiChip chip = nvfermitest::chip(0xc0);
  const NvFermiGrTopology t = topology_of({4, 4, 4, 3});
  NvFermiPatchList list;
  CHECK(nvf_gr_patch_list(chip, t, kGlobals, &list) == NvFermiStatus::Ok);
  CHECK(list.count == 10 + 1 + 15);
  const NvFermiPatchPair head[] = {{0x40800c, 0x10000}, {0x408010, 0x80000000u}, {0x419004, 0x10000}, {0x419008, 0},
                                   {0x408004, 0x10080}, {0x408008, 0x80000018u}, {0x418808, 0x10080}, {0x41880c, 0x80000018u},
                                   {0x418810, 0x80001010u}, {0x419848, 0x10001010u}, {0x405830, 0x02180000u}};
  for (uint32_t i = 0; i < 11; ++i) CHECK(list.pairs[i].address == head[i].address && list.pairs[i].value == head[i].value);
  // GPC-major: GPC 0 TPC 0..3, GPC 1 ..., bo growing by 0x324.
  CHECK(list.pairs[11].address == nvf_tpc_unit(0, 0, 0x520) && list.pairs[11].value == 0x02180000u);
  CHECK(list.pairs[12].address == nvf_tpc_unit(0, 1, 0x520) && list.pairs[12].value == (0x02180000u | 0x324));
  CHECK(list.pairs[15].address == nvf_tpc_unit(1, 0, 0x520) && list.pairs[15].value == (0x02180000u | 0x324 * 4));
  CHECK(list.pairs[25].address == nvf_tpc_unit(3, 2, 0x520) && list.pairs[25].value == (0x02180000u | 0x324 * 14));
  // Written straight to the registers.
  RegisterModel bar0("bar0", kBar0);
  nvf_gr_write_patch_direct(bar0, list);
  CHECK(bar0.write_count() == list.count && last(bar0, 0x408008) == 0x80000018u && last(bar0, nvf_tpc_unit(3, 2, 0x520)) == list.pairs[25].value);
  // Bad addresses and topologies.
  NvFermiPatchList untouched;
  CHECK(nvf_gr_patch_list(chip, t, {0x1000080, 0x1008000, 0x1010000}, &untouched) == NvFermiStatus::BadArgument);
  CHECK(nvf_gr_patch_list(chip, t, {0x1000000, 0x1008010, 0x1010000}, &untouched) == NvFermiStatus::BadArgument);
  CHECK(nvf_gr_patch_list(chip, t, {0x1000000, 0x1008000, 0x1010100}, &untouched) == NvFermiStatus::BadArgument);
  CHECK(nvf_gr_patch_list(chip, t, {uint64_t{1} << 40, 0x1008000, 0x1010000}, &untouched) == NvFermiStatus::BadArgument);
  CHECK(nvf_gr_patch_list(chip, NvFermiGrTopology{}, kGlobals, &untouched) == NvFermiStatus::BadArgument);
  CHECK(nvf_gr_patch_list(chip, t, kGlobals, nullptr) == NvFermiStatus::BadArgument);
  CHECK(untouched.count == 0);
}

void patch_alpha_and_ppc() {
  {
    const NvFermiChip chip = nvfermitest::chip(0xc1);   // GF108: 1 GPC, 2 TPCs
    const NvFermiGrTopology t = topology_of({2});
    NvFermiPatchList list;
    CHECK(nvf_gr_patch_list(chip, t, kGlobals, &list) == NvFermiStatus::Ok);
    CHECK(list.count == 10 + 2 + 4);
    CHECK(list.pairs[10].address == 0x405830 && list.pairs[10].value == (0x218u << 16 | 0x218));
    CHECK(list.pairs[11].address == 0x4064c4 && list.pairs[11].value == ((0x218u / 4) << 16 | 0xffff));
    CHECK(list.pairs[12].address == nvf_tpc_unit(0, 0, 0x520) && list.pairs[12].value == (1u << 28 | 0x218u << 16));
    CHECK(list.pairs[13].address == nvf_tpc_unit(0, 0, 0x544) && list.pairs[13].value == (0x218u << 16 | 0x324 * 2));
    CHECK(list.pairs[14].address == nvf_tpc_unit(0, 1, 0x520) && list.pairs[14].value == (1u << 28 | 0x218u << 16 | 0x324));
    CHECK(list.pairs[15].address == nvf_tpc_unit(0, 1, 0x544) && list.pairs[15].value == (0x218u << 16 | (0x324 * 2 + 0x324)));
  }
  {
    const NvFermiChip chip = nvfermitest::chip(0xd7);   // GF117: 1 GPC, PPC 0 with 2 TPCs
    const NvFermiGrTopology t = topology_of({2}, 0x3);
    NvFermiPatchList list;
    CHECK(nvf_gr_patch_list(chip, t, kGlobals, &list) == NvFermiStatus::Ok);
    CHECK(list.count == 10 + 2 + 2);
    CHECK(list.pairs[10].value == (0x218u << 16 | 0x324) && list.pairs[11].value == ((0x324u / 4) << 16 | 0xffff));
    CHECK(list.pairs[12].address == nvf_ppc_unit(0, 0, 0xc0) && list.pairs[12].value == (1u << 28 | (0x218u * 2) << 16));
    CHECK(list.pairs[13].address == nvf_ppc_unit(0, 0, 0xe4) && list.pairs[13].value == ((0x324u * 2) << 16 | 0x324 * 2));
    // A GPC whose PPC has no TPCs gets no writes.
    const NvFermiGrTopology t0 = topology_of({2}, 0);
    CHECK(nvf_gr_patch_list(chip, t0, kGlobals, &list) == NvFermiStatus::Ok && list.count == 12);
  }
}

void channel_context() {
  const NvFermiChip chip = nvfermitest::chip(0xc0);
  NvFermiPatchList list;
  CHECK(nvf_gr_patch_list(chip, topology_of({4, 4, 4, 3}), kGlobals, &list) == NvFermiStatus::Ok);
  std::vector<uint8_t> golden(kCtx);
  for (uint32_t i = 0; i < kCtx; ++i) golden[i] = static_cast<uint8_t>(i * 13 + 5);
  for (NvFermiCtxFirmware fw : {NvFermiCtxFirmware::BuiltIn, NvFermiCtxFirmware::Nvidia}) {
    std::vector<uint8_t> image(kCtx, 0xee), patch(kNvfPatchListBytes, 0xee);
    const uint64_t va = 0x12'3456'7800ull;
    CHECK(nvf_gr_fill_channel_context(fw, ConstByteView(golden.data(), golden.size()), list, va, ByteView(image.data(), image.size()),
                                      ByteView(patch.data(), patch.size())) == NvFermiStatus::Ok);
    if (fw == NvFermiCtxFirmware::BuiltIn) {
      CHECK(get32(image, 0) == list.count && get32(image, 4) == static_cast<uint32_t>(va >> 8));
      CHECK(get32(image, 0x10) == get32(golden, 0x10));
    } else {
      CHECK(get32(image, 0x10) == list.count && get32(image, 0x14) == 0x34567800u && get32(image, 0x18) == 0x12);
      CHECK(get32(image, 0x1c) == 1 && get32(image, 0x20) == 0 && get32(image, 0x28) == 0 && get32(image, 0x2c) == 0);
      CHECK(get32(image, 0xf4) == 0 && get32(image, 0xf8) == 0);
      CHECK(get32(image, 0) == get32(golden, 0) && get32(image, 0x24) == get32(golden, 0x24));
    }
    CHECK(get32(image, 0x100) == get32(golden, 0x100) && image[kCtx - 1] == golden[kCtx - 1]);
    CHECK(get32(patch, 0) == 0x40800c && get32(patch, 4) == 0x10000);
    CHECK(get32(patch, (list.count - 1) * 8) == list.pairs[list.count - 1].address);
    CHECK(get32(patch, list.count * 8) == 0 && patch[kNvfPatchListBytes - 1] == 0);
  }
  std::vector<uint8_t> image(kCtx), small(kCtx - 4), patch(kNvfPatchListBytes), short_patch(0x800);
  const ConstByteView g(golden.data(), golden.size());
  CHECK(nvf_gr_fill_channel_context(NvFermiCtxFirmware::BuiltIn, g, list, 0x1000, ByteView(small.data(), small.size()),
                                    ByteView(patch.data(), patch.size())) == NvFermiStatus::BadArgument);
  CHECK(nvf_gr_fill_channel_context(NvFermiCtxFirmware::BuiltIn, g, list, 0x1000, ByteView(image.data(), image.size()),
                                    ByteView(short_patch.data(), short_patch.size())) == NvFermiStatus::BadArgument);
  CHECK(nvf_gr_fill_channel_context(NvFermiCtxFirmware::BuiltIn, g, list, 0x1080, ByteView(image.data(), image.size()),
                                    ByteView(patch.data(), patch.size())) == NvFermiStatus::BadArgument);
  CHECK(nvf_gr_fill_channel_context(NvFermiCtxFirmware::BuiltIn, g, list, uint64_t{1} << 40, ByteView(image.data(), image.size()),
                                    ByteView(patch.data(), patch.size())) == NvFermiStatus::BadArgument);
  CHECK(nvf_gr_fill_channel_context(NvFermiCtxFirmware::BuiltIn, g.first(0x80), list, 0x1000, ByteView(image.data(), 0x80),
                                    ByteView(patch.data(), patch.size())) == NvFermiStatus::BadArgument);
}

// ---- Golden context ----

struct Binding final : INvFermiGrContextBinding {
  std::vector<uint64_t> binds;
  int unbinds = 0;
  NvFermiStatus bind_result = NvFermiStatus::Ok;
  NvFermiStatus bind_graph_context(uint64_t va) override {
    binds.push_back(va);
    return bind_result;
  }
  NvFermiStatus unbind_graph_context() override {
    ++unbinds;
    return NvFermiStatus::Ok;
  }
};

// A FECS that answers the commands the generation uses, and a context save that writes `pattern` into the image.
struct Gpu {
  bool nvidia = false;
  bool answer = true;
  bool save_answers = true;
  bool power_stuck = false;
  uint8_t pattern = 0x5a;
  std::vector<uint8_t>* buffer = nullptr;
  std::vector<uint32_t> commands;
};
void attach(RegisterModel& b, Gpu& g) {
  b.poke(0x000200, 0xffffffffu);
  b.poke(0x409108, kHwcfg);
  b.poke(0x41a108, kHwcfg);
  b.poke(0x409b00, 0x80000000u);
  b.poke(0x404154, 0x1234);
  b.poke(0x022430, 1);   // the SM-to-GPC fuse counts of the 1 x 2 shape (11.4)
  b.poke(0x022434, 2);
  b.define(0x404170).on_write([&b, &g](uint64_t v) { b.poke(0x404170, g.power_stuck ? (v | 0x10) : (v & ~uint64_t{0x10})); });
  auto save = [&b, &g]() {
    if (!g.save_answers) return;
    if (g.buffer) {
      for (uint32_t i = 0x40; i < kCtx; ++i) (*g.buffer)[kNvfGoldenDummyBytes + i] = static_cast<uint8_t>(g.pattern + i);
    }
    b.poke(0x409b00, b.peek(0x409b00) & ~uint64_t{0x80000000u});
  };
  b.define(0x409000).on_write([save](uint64_t v) {
    if (v == 0x100) save();
  });
  b.define(0x409504).on_write([&b, &g, save](uint64_t v) {
    const uint32_t cmd = static_cast<uint32_t>(v);
    g.commands.push_back(cmd);
    if (!g.answer) return;
    if (!g.nvidia) {
      if (cmd == 1 || cmd == 2) b.poke(0x409800, b.peek(0x409800) | 0x80000000u);
      return;
    }
    if (cmd == 0x03) b.poke(0x409800, b.peek(0x409800) | 0x10u);
    if (cmd == 0x09 && g.save_answers) {
      save();
      b.poke(0x409800, b.peek(0x409800) | 0x1u);
    }
  });
}

struct Setup {
  explicit Setup(bool nvidia) : buffer(kNvfGoldenDummyBytes + kCtx, 0), golden(kCtx, 0), fecs(bar0, time, nvidia ? NvFermiCtxFirmware::Nvidia : NvFermiCtxFirmware::BuiltIn) {
    gpu.nvidia = nvidia;
    gpu.buffer = &buffer;
    attach(bar0, gpu);
    params.firmware = fecs.firmware();
    params.context_bytes = kCtx;
    params.instance = 0x40000;
    params.buffer_va = 0x2000000;
    params.buffer = ByteView(buffer.data(), buffer.size());
    params.globals = kGlobals;
  }
  RegisterModel bar0{"bar0", kBar0};
  FakeDriverTime time;
  Gpu gpu;
  std::vector<uint8_t> buffer, golden;
  NvFermiFecs fecs;
  Binding binding;
  NvFermiGoldenParams params;
  NvFermiGoldenReport report;
  NvFermiStatus run(const NvFermiChip& chip, const NvFermiGrTopology& t) {
    return nvf_gr_golden_generate(chip, t, params, binding, fecs, bar0, time, ByteView(golden.data(), golden.size()), &report);
  }
};

void golden() {
  const NvFermiChip chip = nvfermitest::chip(0xc1);
  const NvFermiGrTopology t = topology_of({2});
  for (bool nvidia : {false, true}) {
    Setup s(nvidia);
    CHECK(s.run(chip, t) == NvFermiStatus::Ok);
    CHECK(s.report.step == NvFermiGoldenReport::Step::Done);
    CHECK(s.binding.binds == (std::vector<uint64_t>{0x2000000 + kNvfGoldenDummyBytes}) && s.binding.unbinds == 1);
    // The saved image is the golden image.
    CHECK(s.golden[0x40] == static_cast<uint8_t>(0x5a + 0x40) && s.golden[kCtx - 1] == static_cast<uint8_t>(0x5a + kCtx - 1));
    if (nvidia) {
      CHECK(get32(s.golden, 0x1c) == 1);   // the header words of step 6
      CHECK(s.gpu.commands == (std::vector<uint32_t>{0x03, 0x09}));
      CHECK(s.bar0.writes_to(0x409000).empty());
    } else {
      CHECK(s.gpu.commands == (std::vector<uint32_t>{0x01}));
      CHECK(s.bar0.wrote_in_order({{0x409000, 0x100}}));
    }
    // The order of 11.3.
    const tables::ChipLists& lists = *chip.lists;
    const tables::Row& hub0 = lists.golden[0][0]->rows[0];
    CHECK(s.bar0.wrote_in_order({{0x404170, 0x12}, {0x409614, 0x70}, {0x404170, 0x10}, {0x40802c, 1}, {0x409500, 0x80000040u},
                                 {0x000260, 0}, {hub0.address, hub0.value}, {0x404154, 0}, {0x40800c, 0x10000},
                                 {0x405830, 0x218u << 16 | 0x218}, {0x418c6c, 1}, {0x400208, 0x80000000u}, {0x400208, 0},
                                 {0x404154, kListTimeout}, {0x000260, 1}}));
    CHECK(!s.bar0.writes_to(0x404488).empty() && !s.bar0.writes_to(0x400200).empty());
    CHECK((s.bar0.peek(0x419cb8) & 0x7c00) == 0);
    CHECK((s.bar0.peek(0x409b00) & 0x80000000u) == 0);
  }
}

void golden_failures() {
  const NvFermiChip chip = nvfermitest::chip(0xc1);
  const NvFermiGrTopology t = topology_of({2});
  // Front-end power never settles: nothing bound.
  {
    Setup s(false);
    s.gpu.power_stuck = true;
    CHECK(s.run(chip, t) == NvFermiStatus::Timeout && s.report.step == NvFermiGoldenReport::Step::Power);
    CHECK(s.binding.binds.empty() && s.time.total_delay_us() >= kNvfWaitUs);
  }
  // The binding fails: reported as is, no unbind of a binding that did not happen.
  {
    Setup s(false);
    s.binding.bind_result = NvFermiStatus::DeviceError;
    CHECK(s.run(chip, t) == NvFermiStatus::DeviceError && s.report.step == NvFermiGoldenReport::Step::Bind && s.binding.unbinds == 0);
    CHECK(s.bar0.writes_to(0x000260).empty());
  }
  // The channel never becomes current: unbound, the gate never closed.
  {
    Setup s(false);
    s.gpu.answer = false;
    CHECK(s.run(chip, t) == NvFermiStatus::Timeout && s.report.step == NvFermiGoldenReport::Step::Current && s.binding.unbinds == 1);
    CHECK(s.bar0.writes_to(0x000260).empty());
  }
  // PGRAPH never idles after the lists: the gate opened again, the idle timeout untouched.
  {
    Setup s(false);
    s.bar0.poke(0x40060c, 1);
    CHECK(s.run(chip, t) == NvFermiStatus::Timeout && s.report.step == NvFermiGoldenReport::Step::Idle && s.binding.unbinds == 1);
    CHECK(last(s.bar0, 0x000260) == 1 && s.bar0.writes_to(0x404154) == (std::vector<uint64_t>{kListTimeout}));   // only the list's own write
  }
  // The save never ends (both kinds): unbound, 0x404154 as it was.
  for (bool nvidia : {false, true}) {
    Setup s(nvidia);
    s.gpu.save_answers = false;
    CHECK(s.run(chip, t) == NvFermiStatus::Timeout && s.report.step == NvFermiGoldenReport::Step::Save && s.binding.unbinds == 1);
    CHECK(last(s.bar0, 0x404154) == kListTimeout && last(s.bar0, 0x000260) == 1);
    CHECK(s.golden[0x40] == 0);   // nothing copied
  }
  // Arguments, checked before any write.
  {
    Setup s(false);
    s.params.firmware = NvFermiCtxFirmware::Nvidia;   // not the FECS object's kind
    CHECK(s.run(chip, t) == NvFermiStatus::BadArgument);
    s.params.firmware = NvFermiCtxFirmware::BuiltIn;
    s.params.instance = 0x40080;
    CHECK(s.run(chip, t) == NvFermiStatus::BadArgument);
    s.params.instance = 0x40000;
    s.params.buffer_va = 0x2000100;
    CHECK(s.run(chip, t) == NvFermiStatus::BadArgument);
    s.params.buffer_va = 0x2000000;
    s.params.buffer = ByteView(s.buffer.data(), s.buffer.size() - 1);
    CHECK(s.run(chip, t) == NvFermiStatus::BadArgument);
    s.params.buffer = ByteView(s.buffer.data(), s.buffer.size());
    CHECK(nvf_gr_golden_generate(chip, t, s.params, s.binding, s.fecs, s.bar0, s.time, ByteView(s.golden.data(), kCtx - 4)) ==
          NvFermiStatus::BadArgument);
    NvFermiChip no_lists = chip;
    no_lists.lists = nullptr;
    CHECK(s.run(no_lists, t) == NvFermiStatus::BadArgument);
    CHECK(s.run(chip, NvFermiGrTopology{}) == NvFermiStatus::BadArgument);
    CHECK(s.bar0.write_count() == 0 && s.binding.binds.empty());
  }
}

void bring_up() {
  const NvFermiChip chip = nvfermitest::chip(0xc1);
  std::vector<uint8_t> fc(256, 1), fd(64, 2), gc(256, 3), gd(64, 4);
  const NvFermiCtxImages images{ConstByteView(fc.data(), fc.size()), ConstByteView(fd.data(), fd.size()), ConstByteView(gc.data(), gc.size()),
                                ConstByteView(gd.data(), gd.size())};
  RegisterModel bar0("bar0", kBar0);
  FakeDriverTime time;
  bar0.poke(0x409108, kHwcfg);
  bar0.poke(0x41a108, kHwcfg);
  bar0.define(0x4091c4).on_read([](uint64_t) { return uint64_t{0x100}; });
  bar0.define(0x41a1c4).on_read([](uint64_t) { return uint64_t{0x100}; });
  uint32_t ctx = kCtx;
  bar0.define(0x409100).on_write([&bar0, &ctx](uint64_t v) {
    if (v != 2) return;
    bar0.poke(0x409800, 0x80000000u);
    bar0.poke(0x409804, ctx);
  });
  const NvFermiGrTopology t = topology_of({2});
  NvFermiZbc zbc;
  zbc.set_defaults();
  NvFermiGrInitParams params;
  params.mmu_wr = 0x10000;
  params.mmu_rd = 0x20000;
  NvFermiCtxInfo info;
  CHECK(nvf_gr_bring_up(chip, t, zbc, params, images, 0, bar0, time, &info) == NvFermiStatus::Ok && info.context_bytes == kCtx);
  CHECK(bar0.wrote_in_order({{0x400500, 0x00010001}, {0x000260, 0}, {0x000260, 1}, {0x409100, 2}}));
  CHECK(nvf_gr_bring_up(chip, t, zbc, params, images, kCtx, bar0, time, &info) == NvFermiStatus::Ok);
  ctx = kCtx + 0x100;   // another size than the golden image
  CHECK(nvf_gr_bring_up(chip, t, zbc, params, images, kCtx, bar0, time, &info) == NvFermiStatus::DeviceError);
  params.mmu_wr = 0x10080;   // steps 1-16 refuse it: the firmware is not touched
  bar0.clear_log();
  CHECK(nvf_gr_bring_up(chip, t, zbc, params, images, 0, bar0, time, &info) == NvFermiStatus::BadArgument && bar0.writes_to(0x409100).empty());
  CHECK(nvf_gr_bring_up(chip, t, zbc, params, images, 0, bar0, time, nullptr) == NvFermiStatus::BadArgument);
}

}  // namespace

int main() {
  sizes();
  patch_basic();
  patch_alpha_and_ppc();
  channel_context();
  golden();
  golden_failures();
  bring_up();
  return nvfermitest::report("NvFermiGrContextTest");
}
