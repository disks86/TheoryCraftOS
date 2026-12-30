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

// NvTuringGrCtx (the golden context without GSP-RM, TuringAndLater.md 7.2 step 8 on MaxwellPascal.md 7.10, 11.1-11.3) against register
// models: the per-family constants, the attribute buffer size and every 11.2 write worked by hand for a two-GPC topology with a harvested
// PPC (whose PES numbering differs from its TPC numbering), the patch list and its overflow, the bundle and method-default ports (data only
// when it changes, the GO_IDLE wait, a port that never drains), main on TU104 and GA102 in write order with the family differences, every
// refusal before the first write, the whole golden sequence against a FECS model that saves an image into the context buffer through the
// memory interface (pointer, bind, header words, save, read-back, magic, pointer cleared) with a failure at every step, the adapter over the
// Falcon unit's NvFalconGr against its FECS model, and a new channel's image.
#include <string.h>
#include <vector>
#include "DmaArena.hpp"
#include "FakeDriverTime.hpp"
#include "FakeNvFalconGr.hpp"
#include "FakeNvTuringCheck.hpp"
#include "RegisterModel.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringGrCtx.hpp"

using namespace hardware::nv_turing;
using drivertest::DmaArena;
using drivertest::RegisterModel;
using S = NvTuringGrStatus;
using G = NvTuringGoldenStep;
using Write = RegisterModel::Write;

namespace {

const NvTuringChip& chip(uint16_t chipset) { return *nv_turing_find_chip(chipset); }

void put32(std::vector<uint8_t>& out, uint32_t v) {
  for (int i = 0; i < 4; ++i) out.push_back(static_cast<uint8_t>(v >> (8 * i)));
}
std::vector<uint8_t> pairs(std::initializer_list<std::pair<uint32_t, uint32_t>> entries) {
  std::vector<uint8_t> out;
  for (const auto& [a, v] : entries) {
    put32(out, a);
    put32(out, v);
  }
  return out;
}
std::vector<uint8_t> triples(std::initializer_list<std::pair<uint32_t, uint64_t>> entries) {
  std::vector<uint8_t> out;
  for (const auto& [a, v] : entries) {
    put32(out, a);
    put32(out, static_cast<uint32_t>(v >> 32));
    put32(out, static_cast<uint32_t>(v));
  }
  return out;
}
std::vector<uint8_t> ctx_list(std::initializer_list<std::pair<uint32_t, uint32_t>> entries) {
  std::vector<uint8_t> out;
  for (const auto& [a, v] : entries) {
    put32(out, a);
    put32(out, 0);
    put32(out, v);
  }
  return out;
}
ConstByteView view(const std::vector<uint8_t>& v) { return ConstByteView(v.data(), v.size()); }
uint32_t le32(const std::vector<uint8_t>& b, size_t at) {
  return uint32_t{b[at]} | (uint32_t{b[at + 1]} << 8) | (uint32_t{b[at + 2]} << 16) | (uint32_t{b[at + 3]} << 24);
}
void set32(std::vector<uint8_t>& b, size_t at, uint32_t v) {
  for (int i = 0; i < 4; ++i) b[at + i] = static_cast<uint8_t>(v >> (8 * i));
}

// The topology of NvTuringGrTest: GPC0 four TPCs, PPC0 {0,1} and PPC1 {2,3}; GPC1 three, PPC0 {1} and PPC1 {0,2}.
void define_topology(RegisterModel& bar0) {
  bar0.define(0x409604).reset_value(0x00030002u);
  bar0.define(0x12006c).reset_value(5);
  bar0.define(0x502608).reset_value(4);
  bar0.define(0x50a608).reset_value(3);
  bar0.define(0x500c30).reset_value(0x3);
  bar0.define(0x500c34).reset_value(0xc);
  bar0.define(0x500c38).reset_value(0);
  bar0.define(0x508c30).reset_value(0x2);
  bar0.define(0x508c34).reset_value(0x5);
  bar0.define(0x508c38).reset_value(0);
}
NvTuringGrTopology topology(uint16_t chipset) {
  RegisterModel bar0("bar0", 0x1000000);
  define_topology(bar0);
  NvTuringGrTopology topo;
  CHECK(nv_turing_gr_read_topology(chip(chipset), bar0, &topo) == S::Ok);
  return topo;
}

// The pairs of 11.2 for the topology above with page pool 0x100000, bundle 0x120000, attribute 0x200000 and the fourth buffer 0x400000,
// worked by hand. `token`, `attrib` and `gfxp` are the family's constants: bs = attrib * 2, gs = gfxp * 2 (ppc_tpc_max 2).
std::vector<Write> expected_globals(uint32_t token, uint32_t attrib, uint32_t gfxp, uint32_t attrib_bytes) {
  const uint32_t bs = attrib * 2, gs = gfxp * 2;
  std::vector<Write> w = {
      {0x40800c, 0x1000}, {0x408010, 0x8007d800}, {0x419004, 0x1000}, {0x419008, 0},
      {0x408004, 0x1200}, {0x408008, 0x80000030}, {0x418e24, 0x1200}, {0x418e28, 0x80000030}, {0x4064c8, 0x01800000u | token},
      {0x418810, 0x80000200}, {0x419848, 0x10000200}, {0x419c2c, 0x10000200}, {0x419e00, 0x200}, {0x419e04, 0x80000000u | (attrib_bytes >> 7)},
      {0x405830, attrib}, {0x40585c, 0x800}, {0x4064c4, 0x0200ffff},
  };
  // alpha areas from 0, beta areas from alpha_nr_max * tpc_total = 0xc00 * 7 = 0x5400.
  struct Ppc {
    uint32_t base, n, tpcs;
  };
  const Ppc ppcs[] = {{0x503000, 0, 2}, {0x503200, 1, 2}, {0x50b000, 3, 1}, {0x50b200, 4, 2}};
  uint32_t ao = 0, bo = 0x5400;
  for (const Ppc& p : ppcs) {
    w.push_back({p.base + 0xc0, gs});
    w.push_back({p.base + 0xf4, bo});
    w.push_back({p.base + 0xf0, bs});
    bo += gs;
    w.push_back({p.base + 0xe4, 0x800 * p.tpcs});
    w.push_back({p.base + 0xf8, ao});
    ao += 0xc00 * p.tpcs;
    w.push_back({0x418ea0 + 4 * p.n, bs});
  }
  w.push_back({0x4181e4, 0x100});
  w.push_back({0x41befc, 0x100});
  w.push_back({0x408070, 0x4000});
  w.push_back({0x408074, 0x800});
  w.push_back({0x419034, 0x4000});
  w.push_back({0x408078, 0});
  return w;
}
NvTuringGrCtxBuffers buffers() {
  NvTuringGrCtxBuffers b;
  b.pagepool = 0x100000;
  b.bundle = 0x120000;
  b.attrib = 0x200000;
  b.unknown = 0x400000;
  return b;
}

void params_and_sizes() {
  NvTuringGrCtxParams tu, ga, other;
  CHECK(nv_turing_grctx_params(chip(0x164), &tu) == S::Ok);
  CHECK(tu.bundle_size == 0x3000 && tu.bundle_min_gpm_fifo_depth == 0x180 && tu.bundle_token_limit == 0xa80 && tu.pagepool_size == 0x20000);
  CHECK(tu.attrib_nr_max == 0x800 && tu.attrib_nr == 0x700 && tu.alpha_nr_max == 0xc00 && tu.alpha_nr == 0x800 && tu.gfxp_nr == 0xfa8);
  CHECK(tu.unknown_size == 0x80000 && tu.sm_id_tpc088 && tu.all_unit_enables && tu.r419c0c && !tu.r419ea8 && tu.builtin_bundle64);
  CHECK(nv_turing_grctx_params(chip(0x168), &other) == S::Ok && other.gfxp_nr == 0xfa8);   // TU116 as TU10x
  CHECK(nv_turing_grctx_params(chip(0x172), &ga) == S::Ok);
  CHECK(ga.bundle_token_limit == 0x1140 && ga.attrib_nr == 0x4a1 && ga.gfxp_nr == 0xd28 && ga.attrib_nr_max == 0x800 && ga.unknown_size == 0x80000);
  CHECK(!ga.sm_id_tpc088 && !ga.all_unit_enables && !ga.r419c0c && ga.r419ea8 && !ga.builtin_bundle64);
  CHECK(nv_turing_grctx_params(chip(0x170), &other) == S::Unsupported);   // GA100: no graphics
  CHECK(nv_turing_grctx_params(chip(0x194), &other) == S::Unsupported);   // AD104: GSP-RM only
  CHECK(nv_turing_grctx_params(chip(0x164), nullptr) == S::Unsupported);

  // s = 0xc00 * 7 + 2 GPCs * 0xfa8 * 3 PPCs * 2 = 21504 + 48096 = 69600; 69600 * 32 = 2227200 = 0x21fc00 (already a multiple of 128).
  NvTuringGrCtxSizes sizes;
  CHECK(nv_turing_grctx_sizes(tu, topology(0x164), &sizes) == S::Ok);
  CHECK(sizes.pagepool == 0x20000 && sizes.bundle == 0x3000 && sizes.attrib == 0x21fc00 && sizes.unknown == 0x80000);
  // GA102: 21504 + 2 * 0xd28 * 3 * 2 = 21504 + 40416 = 61920; * 32 = 1981440 = 0x1e3c00.
  CHECK(nv_turing_grctx_sizes(ga, topology(0x172), &sizes) == S::Ok && sizes.attrib == 0x1e3c00);
  // A 6-GPC TU104 with 24 TPCs, 2 per PPC: 0xc00 * 24 + 6 * 0xfa8 * 3 * 2 = 73728 + 144288 = 218016; * 32 = 6976512 = 0x6a7400.
  NvTuringGrTopology big;
  big.gpc_nr = 6, big.tpc_total = 24, big.ppc_nr = 3, big.ppc_tpc_max = 2;
  CHECK(nv_turing_grctx_sizes(tu, big, &sizes) == S::Ok && sizes.attrib == 0x6a7400);
  // Rounding: one TPC, alpha only: 0xc00 * 32 = 0x18000 plus 1 * 0xfa8 * 1 * 1 * 32 = 0x1f500 -> 0x37500 (a multiple of 128).
  NvTuringGrTopology one;
  one.gpc_nr = 1, one.tpc_total = 1, one.ppc_nr = 1, one.ppc_tpc_max = 1;
  CHECK(nv_turing_grctx_sizes(tu, one, &sizes) == S::Ok && sizes.attrib == 0x37500);
  NvTuringGrTopology empty;
  CHECK(nv_turing_grctx_sizes(tu, empty, &sizes) == S::BadTopology);
  CHECK(nv_turing_grctx_sizes(tu, one, nullptr) == S::BadTopology);
}

void globals() {
  for (uint16_t chipset : {uint16_t{0x164}, uint16_t{0x172}}) {
    NvTuringGrCtxParams params;
    CHECK(nv_turing_grctx_params(chip(chipset), &params) == S::Ok);
    const NvTuringGrTopology topo = topology(chipset);
    NvTuringGrCtxSizes sizes;
    CHECK(nv_turing_grctx_sizes(params, topo, &sizes) == S::Ok);
    // Into a patch list.
    std::vector<uint32_t> words(2 * kNvTuringGrPatchListPairs, 0xdeadbeef);
    NvTuringGrPatchList list(ArrayView<uint32_t>(words.data(), words.size()));
    CHECK(nv_turing_grctx_globals(chip(chipset), params, topo, sizes, buffers(), list) == S::Ok);
    const std::vector<Write> want = expected_globals(params.bundle_token_limit, params.attrib_nr, params.gfxp_nr, sizes.attrib);
    CHECK(list.pairs() == want.size() && !list.overflowed());
    for (size_t i = 0; i < want.size() && i < list.pairs(); ++i) {
      CHECK(words[2 * i] == want[i].offset && words[2 * i + 1] == want[i].value);
    }
    CHECK(words[2 * want.size()] == 0xdeadbeef);
    // Straight to BAR0: the same writes in the same order.
    RegisterModel bar0("bar0", 0x1000000);
    NvTuringGrDirectPatch direct(bar0);
    CHECK(nv_turing_grctx_globals(chip(chipset), params, topo, sizes, buffers(), direct) == S::Ok);
    CHECK(bar0.wrote_exactly(want));
    // A list too short keeps what fits and says so.
    std::vector<uint32_t> small(10, 0);
    NvTuringGrPatchList short_list(ArrayView<uint32_t>(small.data(), small.size()));
    CHECK(nv_turing_grctx_globals(chip(chipset), params, topo, sizes, buffers(), short_list) == S::Ok);
    CHECK(short_list.pairs() == 5 && short_list.overflowed() && small[8] == 0x408004 && small[9] == 0x1200);
    // Refusals, nothing written.
    RegisterModel quiet("bar0", 0x1000000);
    NvTuringGrDirectPatch none(quiet);
    NvTuringGrCtxBuffers b = buffers();
    b.attrib = 0x200800;   // not 4 KiB aligned
    CHECK(nv_turing_grctx_globals(chip(chipset), params, topo, sizes, b, none) == S::BadArgument);
    b = buffers();
    b.pagepool = 0x100080;   // not 256-byte aligned
    CHECK(nv_turing_grctx_globals(chip(chipset), params, topo, sizes, b, none) == S::BadArgument);
    b = buffers();
    b.unknown = (uint64_t{1} << 40) - 0x1000;   // the buffer runs past 2^40
    CHECK(nv_turing_grctx_globals(chip(chipset), params, topo, sizes, b, none) == S::BadArgument);
    NvTuringGrCtxSizes zero = sizes;
    zero.bundle = 0;
    CHECK(nv_turing_grctx_globals(chip(chipset), params, topo, zero, buffers(), none) == S::BadArgument);
    NvTuringGrTopology bad = topo;
    bad.sm_nr = 3;
    CHECK(nv_turing_grctx_globals(chip(chipset), params, bad, sizes, buffers(), none) == S::BadTopology);
    bad = topo;
    bad.ppc_nr = 4;   // more PPC slots than the chip has
    CHECK(nv_turing_grctx_globals(chip(chipset), params, bad, sizes, buffers(), none) == S::BadTopology);
    CHECK(quiet.write_count() == 0);
  }
}

void bundle_and_method_ports() {
  DmaArena arena;
  drivertest::FakeDriverTime time;
  // A 32-bit list: the data only when it changes; GO_IDLE waits for GR idle (0x40060c read) before the port drain.
  const std::vector<uint8_t> bytes = pairs({{0x1000, 5}, {0x1001, 5}, {0x1e100, 1}, {0x1002, 7}});
  NvTuringRegisterList list;
  CHECK(NvTuringRegisterList::parse(view(bytes), NvTuringListLayout::AddressValue, NvTuringListUse::Bundles, &list) == NvTuringFirmwareStatus::Ok);
  {
    RegisterModel bar0("bar0", 0x1000000);
    CHECK(nv_turing_gr_send_bundles(bar0, time, list, false, 0) == S::Ok);
    CHECK(bar0.wrote_exactly({{0x400208, 0x80000000}, {0x400204, 5}, {0x400200, 0x1000}, {0x400200, 0x1001}, {0x400204, 1}, {0x400200, 0x1e100},
                              {0x400204, 7}, {0x400200, 0x1002}, {0x400208, 0}}));
    CHECK(bar0.read_count(0x40060c) == 1);    // only the GO_IDLE bundle waited for idle
    CHECK(bar0.read_count(0x400700) >= 5);    // every bundle drained the port, and the idle wait read it once
  }
  {  // The 64-bit list of region 34: the high word after the low one.
    const std::vector<uint8_t> wide = triples({{0x2000, 0x0000000100000002ull}, {0x2001, 0x0000000100000002ull}});
    NvTuringRegisterList list64;
    CHECK(NvTuringRegisterList::parse(view(wide), NvTuringListLayout::AddressValue64, NvTuringListUse::Bundles, &list64) == NvTuringFirmwareStatus::Ok);
    RegisterModel bar0("bar0", 0x1000000);
    CHECK(nv_turing_gr_send_bundles(bar0, time, list64, true, 0) == S::Ok);
    CHECK(bar0.wrote_exactly({{0x400208, 0x80000000}, {0x400204, 2}, {0x40020c, 1}, {0x400200, 0x2000}, {0x400200, 0x2001}, {0x400208, 0}}));
  }
  {  // Turing's built-in 64-bit rows: 0x1000 with 4, 64 bundles from 0x2020 with 0, GO_IDLE with 1.
    RegisterModel bar0("bar0", 0x1000000);
    const auto rows = nv_turing_builtin_bundles64();
    CHECK(rows.size() == 3);
    CHECK(nv_turing_gr_send_bundle_rows(bar0, time, rows, true, 0) == S::Ok);
    const auto addresses = bar0.writes_to(0x400200);
    CHECK(addresses.size() == 66 && addresses[0] == 0x1000 && addresses[1] == 0x2020 && addresses[64] == 0x205f && addresses[65] == 0x1e100);
    CHECK(bar0.writes_to(0x400204) == (std::vector<uint64_t>{4, 0, 1}) && bar0.writes_to(0x40020c) == (std::vector<uint64_t>{0, 0, 0}));
    CHECK(bar0.read_count(0x40060c) == 1);
  }
  {  // A port that never drains: Timeout after 2 s, the port closed again, nothing sent after it.
    RegisterModel bar0("bar0", 0x1000000);
    bar0.define(0x400700).reset_value(0x4);
    const uint64_t start = time.now_us();
    CHECK(nv_turing_gr_send_bundles(bar0, time, list, false, 0) == S::Timeout);
    CHECK(time.now_us() - start >= 2'000'000);
    CHECK(bar0.writes_to(0x400200).size() == 1 && bar0.writes_to(0x400208).back() == 0);
  }
  {  // GR never idle after GO_IDLE.
    RegisterModel bar0("bar0", 0x1000000);
    bar0.define(0x40060c).reset_value(1);
    CHECK(nv_turing_gr_send_bundles(bar0, time, list, false, 0) == S::Timeout);
    CHECK(bar0.writes_to(0x400200).size() == 3 && bar0.writes_to(0x400208).back() == 0);
  }
  {  // A GPU that is gone.
    RegisterModel bar0("bar0", 0x1000000);
    bar0.set_dead(true);
    CHECK(nv_turing_gr_send_bundles(bar0, time, list, false, 0) == S::Dead);
  }
  {  // Method defaults: (index << 16) | class with bit 31, the data only when it changes.
    const std::vector<uint8_t> m = pairs({{(0x0204u << 16) | 0xc597u, 9}, {(0x0205u << 16) | 0xc597u, 9}, {(0x0010u << 16) | 0xc5c0u, 3}});
    NvTuringRegisterList methods;
    CHECK(NvTuringRegisterList::parse(view(m), NvTuringListLayout::AddressValue, NvTuringListUse::Methods, &methods) == NvTuringFirmwareStatus::Ok);
    RegisterModel bar0("bar0", 0x1000000);
    nv_turing_gr_send_methods(bar0, methods);
    CHECK(bar0.wrote_exactly({{0x40448c, 9}, {0x404488, 0x8204c597}, {0x404488, 0x8205c597}, {0x40448c, 3}, {0x404488, 0x8010c5c0}}));
  }
  (void)arena;
}

struct Lists {
  std::vector<uint8_t> nonctx = pairs({{0x404000, 1}});
  std::vector<uint8_t> ctx = ctx_list({{0x405000, 0x11}, {0x405004, 0x12}});
  std::vector<uint8_t> bundle = pairs({{0x3000, 0x21}});
  std::vector<uint8_t> method = pairs({{(0x0100u << 16) | 0xc597u, 0x31}});
  std::vector<uint8_t> veid = pairs({{0x1000, 8}});
};

// A NET_img.bin with every region GA10x requires; the context lists carry one entry each.
std::vector<uint8_t> net_image() {
  struct Region {
    uint32_t id;
    std::vector<uint8_t> bytes;
  };
  const std::vector<Region> regions = {
      {0, std::vector<uint8_t>(16, 1)}, {1, std::vector<uint8_t>(16, 2)}, {2, std::vector<uint8_t>(16, 3)}, {3, std::vector<uint8_t>(16, 4)},
      {4, pairs({{0x3000, 0x21}})}, {5, ctx_list({{0x405000, 0x11}})}, {7, pairs({{(0x0100u << 16) | 0xc797u, 0x31}})},
      {28, pairs({{0x1000, 8}})}, {34, triples({{0x2000, 0x500000006ull}})},
      {48, pairs({{0x404000, 0x48}})}, {49, pairs({{0x404004, 0x49}})}, {50, pairs({{0x404008, 0x50}})}, {51, pairs({{0x40400c, 0x51}})},
  };
  std::vector<uint8_t> out;
  put32(out, 1);
  put32(out, static_cast<uint32_t>(regions.size()));
  uint32_t offset = 8 + 12 * static_cast<uint32_t>(regions.size());
  for (const Region& r : regions) {
    put32(out, r.id);
    put32(out, static_cast<uint32_t>(r.bytes.size()));
    put32(out, offset);
    offset += static_cast<uint32_t>(r.bytes.size());
  }
  for (const Region& r : regions) out.insert(out.end(), r.bytes.begin(), r.bytes.end());
  return out;
}

struct MainRig {
  explicit MainRig(uint16_t chipset) : id(chipset), firmware(arena), topo(topology(chipset)), bar0("bar0", 0x1000000) {
    if (chip(chipset).turing()) {
      CHECK(firmware.load_turing(view(lists.nonctx), view(lists.ctx), view(lists.bundle), view(lists.method), view(lists.veid)) ==
            NvTuringFirmwareStatus::Ok);
    } else {
      net = net_image();
      CHECK(firmware.load_net_image(view(net)) == NvTuringFirmwareStatus::Ok);
    }
    CHECK(nv_turing_grctx_params(chip(chipset), &params) == S::Ok);
    CHECK(nv_turing_grctx_sizes(params, topo, &main.sizes) == S::Ok);
    main.firmware = &firmware;
    main.topology = &topo;
    main.params = &params;
    main.buffers = buffers();
    bar0.define(0x404154).reset_value(0x1234);
    bar0.define(0x419bd8).reset_value(0x00000701);
    bar0.define(0x504728).reset_value(0x10);
    bar0.define(0x400088).reset_value(0x1);
    bar0.define(0x404170).self_clearing(0x10);   // FE_PWR_MODE: the request bit drops once the mode is reached
  }
  uint16_t id;
  DmaArena arena;
  Lists lists;
  std::vector<uint8_t> net;
  NvTuringGrFirmware firmware;
  NvTuringGrTopology topo;
  NvTuringGrCtxParams params;
  NvTuringGrCtxMain main;
  RegisterModel bar0;
  drivertest::FakeDriverTime time;
};

void main_turing() {
  MainRig rig(0x164);
  CHECK(nv_turing_grctx_main(chip(0x164), rig.bar0, rig.time, rig.main) == S::Ok);
  const RegisterModel& b = rig.bar0;
  // The order of 7.10 step 4 with Turing's rows; SM IDs by the PES-aware TPC (GPC1: TPC0 -> 1, TPC1 -> 0, TPC2 -> 2).
  CHECK(b.wrote_in_order({{0x405000, 0x11}, {0x405004, 0x12}, {0x419bd8, 0x1}, {0x404154, 0}, {0x40800c, 0x1000}, {0x408078, 0},
                          {0x41980c, 0x10}, {0x41be08, 0x4}, {0x4064c0, 0x80000000}, {0x405800, 0x08000000}, {0x419c00, 0x8},
                          {0x504608, 0}, {0x504088, 0}, {0x50ce08, 1}, {0x50c888, 1}, {0x504e08, 2}, {0x504888, 2}, {0x50c608, 3}, {0x50c088, 3},
                          {0x505608, 4}, {0x505088, 4}, {0x50d608, 5}, {0x50d088, 5}, {0x505e08, 6}, {0x505888, 6},
                          {0x405870, 0x34}, {0x405874, 0}, {0x405878, 0}, {0x40587c, 0},
                          {0x418bb8, 0x701}, {0x418b08, 0x8020}, {0x41bf00, 0x8020}, {0x40780c, 0x8020}, {0x418b0c, 1},
                          {0x41bfd0, 0x701}, {0x41bfb0, 0x02010402}, {0x41bfb4, 0x04020104}, {0x41bfb8, 0x01040201}, {0x41bfbc, 0x02010402},
                          {0x41bfc0, 0x04020104}, {0x4078bc, 0x701}, {0x406500, 0},
                          {0x400088, 0x1}, {0x400208, 0x80000000}, {0x400204, 0x21}, {0x400200, 0x3000}, {0x400208, 0},
                          {0x400208, 0x80000000}, {0x400204, 8}, {0x400200, 0x1000}, {0x400208, 0},
                          {0x400208, 0x80000000}, {0x400204, 4}, {0x40020c, 0}, {0x400200, 0x1000}, {0x400200, 0x1e100}, {0x400208, 0},
                          {0x400088, 0x60001}, {0x404154, 0x1234}, {0x40448c, 0x31}, {0x404488, 0x8100c597},
                          {0x419c0c, 0x80000000}, {0x40584c, 0}, {0x400080, 0}}));
  // Six tile registers on TU104 (6 x 6 tiles), the rest of the tiles zero.
  CHECK(b.writes_to(0x418b1c).size() == 1 && b.writes_to(0x418b20).empty());
  CHECK(b.writes_to(0x419ea8).empty());   // GA10x only
  CHECK(b.writes_to(0x404000).empty());   // sw_nonctx is the GR init's, not main's
}

void main_ga10x() {
  MainRig rig(0x172);
  CHECK(nv_turing_grctx_main(chip(0x172), rig.bar0, rig.time, rig.main) == S::Ok);
  const RegisterModel& b = rig.bar0;
  CHECK(b.wrote_in_order({{0x405000, 0x11}, {0x419bd8, 0x1}, {0x419ea8, 0x08000010}, {0x404154, 0}, {0x4064c8, 0x01801140},
                          {0x41980c, 0x10}, {0x41be08, 0x4}, {0x504608, 0}, {0x50ce08, 1}, {0x418bb8, 0x701}, {0x418b20, 0}, {0x406500, 0},
                          {0x400088, 0x1}, {0x400204, 0x21}, {0x400204, 8}, {0x400204, 6}, {0x40020c, 5}, {0x400200, 0x2000},
                          {0x400088, 0x60001}, {0x404154, 0x1234}, {0x404488, 0x8100c797}}));
  CHECK(b.writes_to(0x4064c0).empty() && b.writes_to(0x405800).empty() && b.writes_to(0x419c00).empty());   // the three Turing enables
  CHECK(b.writes_to(0x504088).empty());   // no TPC + 0x088 SM ID
  CHECK(b.writes_to(0x419c0c).empty());
  CHECK(b.writes_to(0x418b24).empty());   // seven tile registers (7 x 6 tiles)
}

void main_failures() {
  {  // Refusals before the first write.
    MainRig rig(0x164);
    NvTuringGrCtxMain m = rig.main;
    m.firmware = nullptr;
    CHECK(nv_turing_grctx_main(chip(0x164), rig.bar0, rig.time, m) == S::BadArgument);
    m = rig.main;
    m.buffers.attrib = 0x200100;
    CHECK(nv_turing_grctx_main(chip(0x164), rig.bar0, rig.time, m) == S::BadArgument);
    NvTuringGrTopology bad = rig.topo;
    bad.ppc_tpc_mask[1][1] = 0x1;   // GPC1 TPC2 is in no PPC now
    bad.ppc_tpc_nr[1][1] = 1;
    m = rig.main;
    m.topology = &bad;
    CHECK(nv_turing_grctx_main(chip(0x164), rig.bar0, rig.time, m) == S::BadTopology);
    CHECK(nv_turing_grctx_main(chip(0x194), rig.bar0, rig.time, rig.main) == S::Unsupported);
    DmaArena arena;
    NvTuringGrFirmware unloaded(arena);
    m = rig.main;
    m.firmware = &unloaded;
    CHECK(nv_turing_grctx_main(chip(0x164), rig.bar0, rig.time, m) == S::BadArgument);
    CHECK(rig.bar0.write_count() == 0);
  }
  {  // GR never idle: the first wait, before the idle timeout is touched.
    MainRig rig(0x164);
    rig.bar0.define(0x40060c).reset_value(1);
    CHECK(nv_turing_grctx_main(chip(0x164), rig.bar0, rig.time, rig.main) == S::Timeout);
    CHECK(rig.bar0.writes_to(0x404154).empty() && rig.bar0.writes_to(0x40800c).empty());
  }
  {  // A bundle port that never drains: the idle timeout and 0x400088 put back, no method defaults.
    MainRig rig(0x164);
    rig.bar0.define(0x400700).reset_value(0x4);
    CHECK(nv_turing_grctx_main(chip(0x164), rig.bar0, rig.time, rig.main) == S::Timeout);
    CHECK(rig.bar0.peek(0x404154) == 0x1234 && rig.bar0.peek(0x400088) == 0x60001);
    CHECK(rig.bar0.writes_to(0x404488).empty());
  }
  {  // A dead GPU at the golden-context write of 7.3.
    MainRig rig(0x164);
    rig.bar0.set_dead(true);
    CHECK(nv_turing_grctx_main(chip(0x164), rig.bar0, rig.time, rig.main) == S::Dead);
  }
}

// The golden channel's memory as vectors, and a FECS that checks what must be in place and saves an image there.
class FakeMemory final : public INvTuringGrCtxMemory {
 public:
  explicit FakeMemory(uint32_t image) : instance(0x1000, 0), context(kNvTuringGrCtxReserved + image, 0) {}
  bool write_instance(uint32_t offset, uint32_t value) override {
    if (fail_instance || offset + 4 > instance.size()) return false;
    set32(instance, offset, value);
    return true;
  }
  bool write_context(uint32_t offset, uint32_t value) override {
    if (fail_context || offset + 4 > context.size()) return false;
    set32(context, offset, value);
    return true;
  }
  bool read_context(uint32_t offset, ByteView out) override {
    if (fail_read || offset + out.size() > context.size()) return false;
    memcpy(out.data(), context.data() + offset, out.size());
    return true;
  }
  std::vector<uint8_t> instance, context;
  bool fail_instance = false, fail_context = false, fail_read = false;
};

class FakeFecs final : public INvTuringGrCtxFecs {
 public:
  FakeFecs(FakeMemory& memory, RegisterModel& bar0, uint64_t va) : memory_(memory), bar0_(bar0), va_(va) {}
  hardware::nv_falcon::NvFalconStatus bind_pointer(uint32_t word) override {
    bind_word = word;
    // The pointer is in place, the power mode is back to auto, SCC RAM was initialised, main has not run yet.
    pointer_ok = le32(memory_.instance, 0x210) == (static_cast<uint32_t>(va_ + kNvTuringGrCtxReserved) | 4u) &&
                 le32(memory_.instance, 0x214) == static_cast<uint32_t>((va_ + kNvTuringGrCtxReserved) >> 32);
    order_ok = !bar0_.writes_to(0x404170).empty() && bar0_.writes_to(0x404170).back() == 0x10 && bar0_.peek(0x40802c) == 1 && bar0_.writes_to(0x406500).empty();
    return bind;
  }
  hardware::nv_falcon::NvFalconStatus wfi_golden_save(uint32_t word) override {
    save_word = word;
    main_ran = !bar0_.writes_to(0x406500).empty();
    header_ok = le32(memory_.context, kNvTuringGrCtxReserved + 0x1c) == 1 && le32(memory_.context, 0x1c) == 0;   // in the image, not the reserved area
    if (save == hardware::nv_falcon::NvFalconStatus::Ok && write_magic) {
      for (uint32_t i = 0; i + 4 <= memory_.context.size() - kNvTuringGrCtxReserved; i += 4) {
        set32(memory_.context, kNvTuringGrCtxReserved + i, 0xa0000000u + i);
      }
      set32(memory_.context, kNvTuringGrCtxReserved + kNvTuringGrImageMagicOffset, kNvTuringGrImageMagic);
    }
    return save;
  }
  hardware::nv_falcon::NvFalconStatus bind = hardware::nv_falcon::NvFalconStatus::Ok, save = hardware::nv_falcon::NvFalconStatus::Ok;
  bool write_magic = true;
  uint32_t bind_word = 0, save_word = 0;
  bool pointer_ok = false, order_ok = false, main_ran = false, header_ok = false;

 private:
  FakeMemory& memory_;
  RegisterModel& bar0_;
  uint64_t va_;
};

constexpr uint32_t kImage = 0x2000;
constexpr uint64_t kInstance = 0x7f000;
constexpr uint64_t kContextVa = 0x30000000;

struct GoldenRig {
  explicit GoldenRig(uint16_t chipset) : main(chipset), memory(kImage), fecs(memory, main.bar0, kContextVa), golden(kImage, 0) {
    main.bar0.define(0x409b00).reset_value(0x80000123);
    setup.main = &main.main;
    setup.fecs = &fecs;
    setup.memory = &memory;
    setup.instance = kInstance;
    setup.context_va = kContextVa;
    setup.golden = ByteView(golden.data(), golden.size());
  }
  NvTuringGoldenResult run() { return nv_turing_golden_generate(chip(main.id), main.bar0, main.time, setup); }
  bool pointer_cleared() const { return le32(memory.instance, 0x210) == 0 && le32(memory.instance, 0x214) == 0; }
  MainRig main;
  FakeMemory memory;
  FakeFecs fecs;
  std::vector<uint8_t> golden;
  NvTuringGoldenSetup setup;
};

void golden() {
  for (uint16_t chipset : {uint16_t{0x164}, uint16_t{0x172}}) {
    GoldenRig rig(chipset);
    const uint64_t start = rig.main.time.now_us();
    const NvTuringGoldenResult r = rig.run();
    CHECK(r.ok() && r.status == S::Ok && r.step == G::Done);
    CHECK(rig.fecs.bind_word == 0x8000007f && rig.fecs.save_word == 0x8000007f);   // 0x80000000 | (0x7f000 >> 12)
    CHECK(rig.fecs.pointer_ok && rig.fecs.order_ok && rig.fecs.main_ran && rig.fecs.header_ok);
    CHECK(rig.pointer_cleared());
    CHECK(rig.main.bar0.peek(0x409b00) == 0x123);   // the current context's valid bit cleared
    // The image is what FECS saved.
    CHECK(le32(rig.golden, kNvTuringGrImageMagicOffset) == kNvTuringGrImageMagic && le32(rig.golden, 0) == 0xa0000000u &&
          le32(rig.golden, kImage - 4) == 0xa0000000u + kImage - 4);
    // 7.10 step 1 in order: power on, the FECS reset of the family, power auto, SCC RAM.
    if (chipset == 0x164) {
      CHECK(rig.main.bar0.wrote_in_order({{0x404170, 0x12}, {0x409614, 0x70}, {0x409614, 0x770}, {0x404170, 0x10}, {0x40802c, 1}}));
      CHECK(rig.main.bar0.writes_to(0x41a614).empty());
    } else {
      CHECK(rig.main.bar0.wrote_in_order({{0x404170, 0x12}, {0x409614, 0x10}, {0x41a614, 0x20}, {0x409614, 0x110}, {0x41a614, 0xa20},
                                          {0x404170, 0x10}, {0x40802c, 1}}));
    }
    CHECK(rig.main.bar0.writes_to(0x41a610).empty());   // the GPCCS pulse is not part of it
    CHECK(rig.main.time.now_us() - start >= 20);
  }
}

void golden_failures() {
  using FS = hardware::nv_falcon::NvFalconStatus;
  {  // The power mode never settles.
    GoldenRig rig(0x164);
    rig.main.bar0.define(0x404170).on_read([](uint64_t) { return uint64_t{0x10}; });
    const NvTuringGoldenResult r = rig.run();
    CHECK(r.step == G::PowerOn && r.status == S::Timeout && rig.fecs.bind_word == 0);
    CHECK(le32(rig.memory.instance, 0x210) == 0);
  }
  {  // A GPU that is gone.
    GoldenRig rig(0x164);
    rig.main.bar0.set_dead(true);
    CHECK(rig.run().step == G::PowerOn && rig.run().status == S::Dead);
  }
  {  // The instance block cannot be written.
    GoldenRig rig(0x164);
    rig.memory.fail_instance = true;
    const NvTuringGoldenResult r = rig.run();
    CHECK(r.step == G::Pointer && r.status == S::Dead && rig.fecs.bind_word == 0);
  }
  {  // FECS refuses the bind: the pointer is cleared, main does not run.
    GoldenRig rig(0x164);
    rig.fecs.bind = FS::FirmwareError;
    const NvTuringGoldenResult r = rig.run();
    CHECK(r.step == G::Bind && r.status == S::Firmware && r.fecs == FS::FirmwareError);
    CHECK(rig.pointer_cleared() && rig.main.bar0.writes_to(0x406500).empty());
  }
  {  // FECS does not answer the bind (timeout).
    GoldenRig rig(0x164);
    rig.fecs.bind = FS::Timeout;
    CHECK(rig.run().status == S::Firmware && rig.pointer_cleared());
  }
  {  // The header words cannot be written.
    GoldenRig rig(0x164);
    rig.memory.fail_context = true;
    CHECK(rig.run().step == G::Bind && rig.pointer_cleared());
  }
  {  // Main fails (a bundle port that never drains).
    GoldenRig rig(0x164);
    rig.main.bar0.define(0x400700).reset_value(0x4);
    const NvTuringGoldenResult r = rig.run();
    CHECK(r.step == G::Main && r.status == S::Timeout && rig.fecs.save_word == 0 && rig.pointer_cleared());
  }
  {  // The save fails.
    GoldenRig rig(0x164);
    rig.fecs.save = FS::FirmwareError;
    const NvTuringGoldenResult r = rig.run();
    CHECK(r.step == G::Save && r.status == S::Firmware && rig.pointer_cleared() && rig.main.bar0.peek(0x409b00) == 0x80000123);
  }
  {  // The image cannot be read back.
    GoldenRig rig(0x164);
    rig.memory.fail_read = true;
    CHECK(rig.run().step == G::ReadBack && rig.pointer_cleared());
  }
  {  // FECS "saved" without writing an image: no magic.
    GoldenRig rig(0x164);
    rig.fecs.write_magic = false;
    const NvTuringGoldenResult r = rig.run();
    CHECK(r.step == G::ReadBack && r.status == S::BadImage && rig.pointer_cleared());
  }
  {  // Bad arguments, nothing written.
    GoldenRig rig(0x164);
    NvTuringGoldenSetup s = rig.setup;
    s.instance = kInstance + 0x200;
    CHECK(nv_turing_golden_generate(chip(0x164), rig.main.bar0, rig.main.time, s).status == S::BadArgument);
    s = rig.setup;
    s.context_va = kContextVa + 0x100;
    CHECK(nv_turing_golden_generate(chip(0x164), rig.main.bar0, rig.main.time, s).status == S::BadArgument);
    s = rig.setup;
    s.context_va = (uint64_t{1} << 40) - 0x1000;   // the buffer would cross 2^40
    CHECK(nv_turing_golden_generate(chip(0x164), rig.main.bar0, rig.main.time, s).status == S::BadArgument);
    s = rig.setup;
    s.golden = ByteView(rig.golden.data(), 0x80);   // shorter than the header
    CHECK(nv_turing_golden_generate(chip(0x164), rig.main.bar0, rig.main.time, s).status == S::BadArgument);
    s = rig.setup;
    s.golden = ByteView(rig.golden.data(), 0x102);   // not whole words
    CHECK(nv_turing_golden_generate(chip(0x164), rig.main.bar0, rig.main.time, s).status == S::BadArgument);
    s = rig.setup;
    s.fecs = nullptr;
    CHECK(nv_turing_golden_generate(chip(0x164), rig.main.bar0, rig.main.time, s).status == S::BadArgument);
    CHECK(nv_turing_golden_generate(chip(0x194), rig.main.bar0, rig.main.time, rig.setup).status == S::Unsupported);
    CHECK(rig.main.bar0.write_count() == 0);
  }
  CHECK(nv_turing_golden_step_name(G::Save)[0] != '?' && nv_turing_golden_step_name(G::Done)[0] != '?');
  CHECK(nv_turing_gr_status_name(S::BadImage)[0] != '?' && nv_turing_gr_status_name(S::Firmware)[0] != '?');
}

// The adapter over the Falcon unit's NvFalconGr against its FECS model (Falcon.md 8.11).
void falcon_adapter() {
  using namespace hardware::nv_falcon;
  drivertest::FakeNvGpu gpu(0x164u << 20);
  drivertest::FakeNvFalconGr model(gpu, drivertest::FakeNvFalconGr::Firmware::External);
  NvFalconChip fchip;
  CHECK(nv_falcon_chip(0x164, &fchip));
  NvFalconConfig fecs_config, gpccs_config;
  CHECK(nv_falcon_config(fchip, NvFalconEngine::Fecs, {}, &fecs_config) == NvFalconStatus::Ok);
  CHECK(nv_falcon_config(fchip, NvFalconEngine::Gpccs, {}, &gpccs_config) == NvFalconStatus::Ok);
  NvFalcon fecs(gpu.bar, gpu.time, fecs_config), gpccs(gpu.bar, gpu.time, gpccs_config);
  NvFalconGr gr(fecs, gpccs, fchip);
  NvFalconGrSizes sizes;
  CHECK(gr.start_external(NvFalconGrImages{}, &sizes) == NvFalconStatus::Ok && sizes.context == model.context_size);
  NvTuringGrCtxFalcon adapter(gr);
  CHECK(adapter.bind_pointer(0x8000007f) == NvFalconStatus::Ok && model.bound() == 0x8000007f);
  CHECK(adapter.wfi_golden_save(0x8000007f) == NvFalconStatus::Ok);
  const auto methods = model.methods();
  CHECK(methods.size() >= 2 && methods[methods.size() - 2] == 0x03 && methods.back() == 0x09);
  CHECK(model.arguments().back() == 0x8000007f);
  model.answer = drivertest::FakeNvFalconGr::Answer::Error;
  CHECK(adapter.wfi_golden_save(0x8000007f) == NvFalconStatus::FirmwareError);
  model.answer = drivertest::FakeNvFalconGr::Answer::Error;
  CHECK(adapter.bind_pointer(0x8000007f) == NvFalconStatus::FirmwareError);
  model.answer = drivertest::FakeNvFalconGr::Answer::Silent;
  CHECK(adapter.bind_pointer(0x8000007f) == NvFalconStatus::Timeout);
  for (const auto& v : model.violations()) printf("  violation: %s\n", v.c_str());
  CHECK(model.violations().empty());
}

void channel_image() {
  std::vector<uint8_t> golden(0x400);
  for (size_t i = 0; i < golden.size(); ++i) golden[i] = static_cast<uint8_t>(i * 3 + 1);
  std::vector<uint8_t> out(golden.size(), 0);
  CHECK(nv_turing_grctx_channel_image(view(golden), ByteView(out.data(), out.size()), 0x0000001234567000ull, 21) == S::Ok);
  CHECK(le32(out, 0x10) == 21 && le32(out, 0x14) == 0x34567000 && le32(out, 0x18) == 0x12 && le32(out, 0x1c) == 1);
  CHECK(le32(out, 0x20) == 0 && le32(out, 0x28) == 0 && le32(out, 0x2c) == 0 && le32(out, 0xf4) == 0 && le32(out, 0xf8) == 0);
  // Every other word is the golden image's.
  for (uint32_t at = 0; at < golden.size(); at += 4) {
    const bool patched = (at >= 0x10 && at <= 0x20) || at == 0x28 || at == 0x2c || at == 0xf4 || at == 0xf8;
    if (!patched) CHECK(le32(out, at) == le32(golden, at));
  }
  CHECK(le32(out, 0x24) == le32(golden, 0x24) && le32(out, 0xfc) == le32(golden, 0xfc));
  std::vector<uint8_t> other(0x200);
  CHECK(nv_turing_grctx_channel_image(view(golden), ByteView(other.data(), other.size()), 0x1000, 1) == S::BadArgument);   // sizes differ
  CHECK(nv_turing_grctx_channel_image(view(golden), ByteView(out.data(), out.size()), 0x1080, 1) == S::BadArgument);      // unaligned list
  CHECK(nv_turing_grctx_channel_image(view(golden), ByteView(out.data(), out.size()), 0x1000, 513) == S::BadArgument);    // more than 512 pairs
  CHECK(nv_turing_grctx_channel_image(view(golden), ByteView(out.data(), out.size()), uint64_t{1} << 40, 1) == S::BadArgument);
  std::vector<uint8_t> tiny(0x80), tiny_out(0x80);
  CHECK(nv_turing_grctx_channel_image(view(tiny), ByteView(tiny_out.data(), tiny_out.size()), 0x1000, 1) == S::BadArgument);
}

}  // namespace

int main() {
  params_and_sizes();
  globals();
  bundle_and_method_ports();
  main_turing();
  main_ga10x();
  main_failures();
  golden();
  golden_failures();
  falcon_adapter();
  channel_image();
  return nvturingtest::report("NvTuringGrCtxTest");
}
