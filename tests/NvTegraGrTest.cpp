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

// Host test of the Tegra K1/X1/X2 graphics engine (NvTegraGr; docs/Hardware/Nvidia/Tegra.md 11.4 and 8.5, MaxwellPascal.md 7.3, 7.8 to 7.10,
// 11.1 to 11.5, NVE0Kepler.md 11.5, 11.6, 11.8) on the register model of FakeNvTegraGr.hpp with NVIDIA's FECS/GPCCS firmware modelled by
// FakeNvFalconGr.hpp. Register offsets and values are written here from the documents.
//
// Covered: initialize and discover with their refusals; GR init of GK20A, GM20B (with and without secure boot) and GP10B, the default ZBC
// tables of both schemes (GR side and L2 side); the falcon start per boot mode and the size checks; the golden context (order of the steps per
// chip, the bundle and method ports, the instance block's context pointer set and cleared on every path, the image copied out); the patch list,
// the channel context header words and the context pointer encoding; timeouts and allocation failures.
//
// Run: tests/run_host_tests.sh NvTegraGrTest
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <atomic>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <vector>
#include "DmaArena.hpp"
#include "FakeNvTegraGr.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Falcon/NvFalcon.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraGr.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraUapi.hpp"

using namespace hardware::nv_tegra;
using namespace hardware::nv_falcon;
using drivertest::DmaArena;
using drivertest::FakeNvGpu;
using drivertest::FakeNvTegraGr;
using drivertest::RegisterModel;
namespace E = uapi_err;
using Chip = NvTegraGpuChip;
using Bytes = std::vector<uint8_t>;

static std::atomic<int> g_failed{0};
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

uint32_t chipset_of(Chip chip) { return chip == Chip::Gk20a ? 0xea : chip == Chip::Gm20b ? 0x12b : 0x13b; }
NvFalconConfig config_for(Chip chip, NvFalconEngine engine) {
  NvFalconChip c;
  (void)nv_falcon_chip(chipset_of(chip), &c);
  NvFalconConfig config;
  if (nv_falcon_config(c, engine, {}, &config) != NvFalconStatus::Ok) return NvFalconConfig{};
  return config;
}
void put32(Bytes& b, uint32_t v) {
  for (uint32_t i = 0; i < 4; ++i) b.push_back(static_cast<uint8_t>(v >> (8 * i)));
}
uint32_t le32(ConstByteView b, uint64_t at) {
  return uint32_t{b[at]} | (uint32_t{b[at + 1]} << 8) | (uint32_t{b[at + 2]} << 16) | (uint32_t{b[at + 3]} << 24);
}
ConstByteView view(const Bytes& b) { return ConstByteView(b.data(), b.size()); }

// The netlist of these tests: two nonctx registers, one ctx register, three bundles (the second GO_IDLE), two methods of one class.
struct Netlist {
  Bytes nonctx, ctx, bundles, methods, fecs_inst = Bytes(0x200, 0x11), fecs_data = Bytes(0x100, 0x22), gpccs_inst = Bytes(0x100, 0x33),
                                        gpccs_data = Bytes(0x100, 0x44);
  Netlist() {
    put32(nonctx, 0x400500), put32(nonctx, 0x0), put32(nonctx, 0x405900), put32(nonctx, 0xabc);
    put32(ctx, 0x418800), put32(ctx, 0), put32(ctx, 0x1234);
    put32(bundles, 0x1000), put32(bundles, 0x7);
    put32(bundles, 0xe100), put32(bundles, 0x7);
    put32(bundles, 0x1004), put32(bundles, 0x9);
    put32(methods, 0x0204b197), put32(methods, 0x5);
    put32(methods, 0x0001b197), put32(methods, 0x5);
  }
  int load(NvTegraGrNetlist& n, uint32_t falcons) const {
    const ConstByteView files[kGrFileCount] = {view(nonctx),    view(ctx),       view(bundles),    view(methods),
                                               view(fecs_inst), view(fecs_data), view(gpccs_inst), view(gpccs_data)};
    return n.load_from(ArrayView<const ConstByteView>(files, kGrFileCount), falcons);
  }
};

struct Rig {
  explicit Rig(Chip c, FakeNvTegraGr::Topology t = {}, bool secure = true)
      : chip(c),
        gpu(chipset_of(c) << 20),
        model(gpu, c == Chip::Gk20a, t),
        fecs(gpu.bar, gpu.time, config_for(c, NvFalconEngine::Fecs)),
        gpccs(gpu.bar, gpu.time, config_for(c, NvFalconEngine::Gpccs)),
        netlist(gpu.arena),
        memory(gpu.arena) {
    NvTegraGpuUnits::Config u;
    u.bar0 = &gpu.bar;
    u.time = &gpu.time;
    u.chip = c;
    ok = units.initialize(u) && units.ltc_init() == 0;
    config.bar0 = &gpu.bar;
    config.time = &gpu.time;
    config.chip = c;
    config.units = &units;
    config.fecs = &fecs;
    config.gpccs = &gpccs;
    config.secure_boot = secure;
    NvTegraGpuMemory::Config m;
    m.chip = c;
    ok = ok && memory.initialize(m);
  }
  uint32_t falcons() const {
    if (chip == Chip::Gk20a || !config.secure_boot) return NvTegraGrNetlist::kAllFalcons;
    return chip == Chip::Gm20b ? NvTegraGrNetlist::kGpccsOnly : 0;
  }
  bool bring_up() {
    return gr.initialize(config) && gr.discover() == 0 && files.load(netlist, falcons()) == 0 && gr.init(netlist) == 0 && gr.start(netlist) == 0;
  }
  bool clean() const {
    const auto list = model.violations();
    for (const auto& v : list) printf("  violation: %s\n", v.c_str());
    return list.empty();
  }
  uint32_t reg(uint32_t offset) const { return static_cast<uint32_t>(gpu.bar.peek(offset)); }

  Chip chip;
  FakeNvGpu gpu;
  FakeNvTegraGr model;
  NvFalcon fecs, gpccs;
  NvTegraGpuUnits units;
  NvTegraGr::Config config;
  NvTegraGr gr;
  Netlist files;
  NvTegraGrNetlist netlist;
  NvTegraGpuMemory memory;
  bool ok = false;
};

FakeNvTegraGr::Topology two_tpcs() {
  FakeNvTegraGr::Topology t;
  t.tpcs[0] = 2;
  t.ppc_masks[0] = 3;
  return t;
}

void test_initialize() {
  Rig rig(Chip::Gm20b);
  CHECK(rig.ok);
  NvTegraGr::Config c = rig.config;
  NvTegraGr gr;
  CHECK(gr.discover() == E::kEperm && gr.wait_idle() == E::kEperm);
  c.units = nullptr;
  CHECK(!gr.initialize(c));
  c = rig.config;
  c.fecs = &rig.gpccs, c.gpccs = &rig.fecs;   // the falcons the wrong way round
  CHECK(!gr.initialize(c));
  c = rig.config;
  c.chip = Chip::Gv11b;
  CHECK(!gr.initialize(c));
  {
    Rig p(Chip::Gp10b);
    NvTegraGr::Config pc = p.config;
    pc.secure_boot = false;   // GP10B requires the ACR
    NvTegraGr pgr;
    CHECK(!pgr.initialize(pc));
    CHECK(pgr.initialize(p.config));
  }
  CHECK(gr.initialize(rig.config) && !gr.initialize(rig.config));
  CHECK(gr.init(rig.netlist) == E::kEperm);   // before discover
  uint32_t pairs = 0;
  ByteBuffer list(rig.gpu.arena);
  CHECK(gr.write_patch_list({0x100000, 0x200000, 0x300000}, list.writable_view(), &pairs) == E::kEperm);
}

void test_discover() {
  {
    FakeNvTegraGr::Topology t;
    t.rops = 1;
    Rig rig(Chip::Gk20a, t);
    CHECK(rig.gr.initialize(rig.config) && rig.gr.discover() == 0);
    CHECK(rig.gr.topology().gpc_count == 1 && rig.gr.topology().tpc_total == 1 && rig.gr.topology().rop_count == 1);
    CHECK(rig.gr.attrib_bytes() == 0x19980 && rig.gr.page_pool_bytes() == 0x8000 && rig.gr.bundle_bytes() == 0x1800);
  }
  {
    Rig rig(Chip::Gm20b, two_tpcs());
    CHECK(rig.gr.initialize(rig.config) && rig.gr.discover() == 0 && rig.gr.topology().tpc_total == 2 && rig.gr.discovered());
  }
  {
    // A priv error pattern instead of counts.
    Rig rig(Chip::Gm20b);
    rig.gpu.bar.poke(0x409604, 0xbadf1100);
    CHECK(rig.gr.initialize(rig.config) && rig.gr.discover() == E::kEio && !rig.gr.discovered());
    rig.gpu.bar.poke(0x409604, 1);
    rig.gpu.bar.poke(0x500c30, 1);   // GPC 0's PPC misses TPC 1
    rig.gpu.bar.poke(0x502608, 2);
    CHECK(rig.gr.discover() == E::kEio);
  }
  {
    Rig rig(Chip::Gp10b, two_tpcs());
    rig.gpu.bar.poke(0x12006c, 0x31);   // only bits 3:0 are the ROP count on GP10B
    CHECK(rig.gr.initialize(rig.config) && rig.gr.discover() == 0 && rig.gr.topology().rop_count == 1);
    CHECK(rig.gr.attrib_bytes() == 0x49880 && rig.gr.page_pool_bytes() == 0x20000);
  }
}

void test_init_gk20a() {
  Rig rig(Chip::Gk20a);
  CHECK(rig.ok && rig.gr.initialize(rig.config) && rig.gr.discover() == 0 && rig.files.load(rig.netlist, rig.falcons()) == 0);
  rig.gpu.bar.clear_log();
  CHECK(rig.gr.init(rig.netlist) == 0);
  CHECK(rig.gpu.bar.wrote_in_order({{0x40802c, 1},
                                    {0x400500, 0},
                                    {0x405900, 0xabc},
                                    {0x503018, 1},
                                    {0x418980, 0},
                                    {0x500914, 0x101},
                                    {0x500910, 0x40001},
                                    {0x500918, 0x800000},
                                    {0x41bfd4, 0x800000},
                                    {0x400500, 0x10001},
                                    {0x400100, 0xffffffff},
                                    {0x40013c, 0xffffffff},
                                    {0x409c24, 0xf0000},
                                    {0x404000, 0xc0000000},
                                    {0x404600, 0xc0000000},
                                    {0x419e44, 0x1ffffe},
                                    {0x419e4c, 0x7f},
                                    {0x419d0c, 2},
                                    {0x41ac94, 0x10000},
                                    {0x400108, 0xffffffff},
                                    {0x400134, 0xffffffff}}));
  // The ZBC port (NVE0Kepler.md 11.8): colour 1 zero, 2 unorm one, 3 and 4 float; then depth 1 0.0 and 2 1.0, the rest invalid.
  CHECK(rig.gpu.bar.wrote_in_order({{0x405804, 0}, {0x405814, 1}, {0x405820, 1}, {0x405824, 4},
                                    {0x405804, 0x3f800000}, {0x405810, 0x3f800000}, {0x405814, 2}, {0x405820, 2}, {0x405824, 4},
                                    {0x405814, 4}, {0x405820, 3}, {0x405824, 4},
                                    {0x405814, 0}, {0x405820, 15}, {0x405824, 4},
                                    {0x405818, 0}, {0x40581c, 1}, {0x405820, 1}, {0x405824, 5},
                                    {0x405818, 0x3f800000}, {0x40581c, 1}, {0x405820, 2}, {0x405824, 5},
                                    {0x40581c, 0}, {0x405820, 15}, {0x405824, 5}}));
  // The L2 side of the same tables (GK104 registers): entry 2 colour all ones, entry 2 depth 1.0.
  CHECK(rig.gpu.bar.wrote_in_order({{0x17ea48, 0xffffffff}, {0x17ea54, 0xffffffff}}));
  CHECK(rig.gpu.bar.wrote_in_order({{0x17ea58, 0x3f800000}}));
  CHECK(rig.gpu.bar.writes_to(0x100ce4).empty() && rig.gpu.bar.writes_to(0x418880).empty());   // no GPC MMU set-up on GK20A
  // ZBC entry bounds.
  const uint32_t four[4] = {1, 2, 3, 4};
  CHECK(rig.gr.zbc_color(0, 1, ArrayView<const uint32_t>(four, 4), ArrayView<const uint32_t>(four, 4)) == E::kEinval);
  CHECK(rig.gr.zbc_color(16, 1, ArrayView<const uint32_t>(four, 4), ArrayView<const uint32_t>(four, 4)) == E::kEinval);
  CHECK(rig.gr.zbc_color(5, 1, ArrayView<const uint32_t>(four, 3), ArrayView<const uint32_t>(four, 4)) == E::kEinval);
  CHECK(rig.gr.zbc_color(5, 0x80, ArrayView<const uint32_t>(four, 4), ArrayView<const uint32_t>(four, 4)) == E::kEinval);
  CHECK(rig.gr.zbc_depth(0, 1, 0) == E::kEinval && rig.gr.zbc_depth(16, 1, 0) == E::kEinval);
  CHECK(rig.gr.zbc_color(5, zbc_format::kA8B8G8R8, ArrayView<const uint32_t>(four, 4), ArrayView<const uint32_t>(four, 4)) == 0);
  CHECK(rig.reg(0x40580c) == 3 && rig.reg(0x405814) == 0x28 && rig.reg(0x405820) == 5 && rig.reg(0x17ea44) == 5 && rig.reg(0x17ea4c) == 2);
  CHECK(rig.clean());
}

void test_init_gm20b() {
  {
    // Secure boot: no WPR opening; the GPC MMU copies the FB MMU set-up.
    Rig rig(Chip::Gm20b, two_tpcs());
    rig.gpu.bar.poke(0x100c80, 0xffffffff);
    rig.gpu.bar.poke(0x100cc4, 0x11), rig.gpu.bar.poke(0x100cc8, 0x22), rig.gpu.bar.poke(0x100ccc, 0x33), rig.gpu.bar.poke(0x100800, 1);
    rig.gpu.bar.poke(0x120074, 1);
    CHECK(rig.ok && rig.gr.initialize(rig.config) && rig.gr.discover() == 0 && rig.files.load(rig.netlist, rig.falcons()) == 0);
    CHECK(rig.gr.init(rig.netlist) == 0);
    CHECK(rig.gpu.bar.writes_to(0x100ce4).empty());
    CHECK(rig.gpu.bar.wrote_in_order({{0x418880, 0xf000187f}, {0x418890, 0}, {0x418894, 0}, {0x4188b0, 0x11}, {0x4188b4, 0x22}, {0x4188b8, 0x33},
                                      {0x4188ac, 1}, {0x503018, 1}, {0x500914, 0x102}, {0x500910, 0x40002}, {0x500918, 0x400000},
                                      {0x408850, 1}, {0x408958, 1}, {0x419e44, 0xdffffe}, {0x419e4c, 5}, {0x41ac94, 0x30000}}));
    // Zcull: two tiles of GPC 0, banks 0 and 1.
    CHECK(rig.reg(0x418980) == 0x10 && rig.reg(0x418984) == 0);
    // The GM107 L2 ZBC registers.
    CHECK(rig.gpu.bar.wrote_in_order({{0x17e33c, 0xffffffff}}) && rig.gpu.bar.wrote_in_order({{0x17e34c, 0x3f800000}}));
    CHECK(rig.clean());
  }
  {
    // Without the ACR the WPR is opened first; a register that does not take the value fails the init.
    Rig rig(Chip::Gm20b, {}, false);
    CHECK(rig.gr.initialize(rig.config) && rig.gr.discover() == 0 && rig.files.load(rig.netlist, rig.falcons()) == 0);
    CHECK(rig.gr.init(rig.netlist) == 0 && rig.gpu.bar.writes_to(0x100ce4).size() == 1 && rig.reg(0x100ce4) == 0xffffffff);
    rig.gpu.bar.define(0x100ce4).read_only();
    rig.gpu.bar.poke(0x100ce4, 0);
    CHECK(rig.gr.init(rig.netlist) == E::kEio);
    CHECK(rig.gr.start(rig.netlist) == E::kEperm);   // a failed init leaves the engine not ready
  }
  {
    // Timeouts: GR never idle; the context switch never ends.
    Rig rig(Chip::Gm20b);
    CHECK(rig.gr.initialize(rig.config) && rig.gr.discover() == 0 && rig.files.load(rig.netlist, rig.falcons()) == 0);
    rig.model.gr_busy = true;
    const uint64_t before = rig.gpu.time.now_us();
    CHECK(rig.gr.init(rig.netlist) == E::kEtimedout && rig.gpu.time.now_us() - before >= kGrIdleTimeoutUs);
    rig.model.gr_busy = false;
    rig.model.ctxsw_busy = true;
    CHECK(rig.gr.wait_idle() == E::kEtimedout);
    rig.model.ctxsw_busy = false;
    CHECK(rig.gr.wait_idle() == 0);
    // GR held in reset counts as idle.
    rig.model.gr_busy = true;
    rig.gpu.bar.poke(0x200, 0);
    CHECK(rig.gr.wait_idle() == 0);
    // No netlist.
    NvTegraGrNetlist empty(rig.gpu.arena);
    CHECK(rig.gr.init(empty) == E::kEinval);
  }
}

void test_init_gp10b() {
  Rig rig(Chip::Gp10b, two_tpcs());
  rig.gpu.bar.poke(0x100c80, 0xffffffff);
  rig.gpu.bar.poke(0x100804, 0x77);
  rig.gpu.bar.poke(0x400500, 0x10001);
  CHECK(rig.ok && rig.gr.initialize(rig.config) && rig.gr.discover() == 0 && rig.files.load(rig.netlist, rig.falcons()) == 0);
  rig.gpu.bar.clear_log();
  CHECK(rig.gr.init(rig.netlist) == 0);
  CHECK(rig.gpu.bar.wrote_in_order({{0x400500, 0}, {0x418880, 0xf0001fff}, {0x405900, 0xabc}, {0x503018, 1}, {0x418980, 0x10},
                                    {0x41833c, 0x77}, {0x408850, 1}, {0x400500, 0x10001}, {0x400124, 2}, {0x409c24, 0xe0002},
                                    {0x405848, 0xc0000000}, {0x407020, 0x40000000}, {0x405844, 0xffffff}, {0x503038, 0xc0000000},
                                    {0x500420, 0xc0000000}, {0x504508, 0xffffffff}, {0x504644, 0xdffffe}, {0x504e44, 0xdffffe},
                                    {0x504e4c, 0x105}, {0x502c90, 0xffffffff}, {0x410144, 0x40000000}, {0x410208, 0xffffffff}}));
  CHECK(rig.gpu.bar.writes_to(0x40802c).empty());   // the GK20A scheme's SCC RAM step is not GP10B's
  // Only the first GPC's PPC and the two TPCs are written.
  CHECK(rig.gpu.bar.writes_to(0x505644).empty() && rig.gpu.bar.writes_to(0x505644 - 0x800 + 0x1000).empty());
  // Pascal's direct ZBC tables: formats packed seven bits per entry.
  CHECK(rig.reg(0x418010) == 0 && rig.reg(0x418014) == 0x3f800000 && rig.reg(0x4180c8) == 0x3f800000);
  CHECK(rig.reg(0x418100) == (1u | (2u << 7) | (4u << 14) | (4u << 21)) && rig.reg(0x418104) == 0);
  CHECK(rig.reg(0x418110) == 0 && rig.reg(0x418114) == 0x3f800000 && rig.reg(0x41814c) == (1u | (1u << 7)));
  CHECK(rig.gpu.bar.writes_to(0x405824).empty());   // not the GK104 port
  // A later entry changes only its own field.
  const uint32_t c[4] = {5, 6, 7, 8};
  CHECK(rig.gr.zbc_color(6, 0x28, ArrayView<const uint32_t>(c, 4), ArrayView<const uint32_t>(c, 4)) == 0);
  CHECK(rig.reg(0x418104) == (0x28u << 7) && rig.reg(0x418024) == 5 && rig.reg(0x4180d8) == 8 && rig.reg(0x418100) == (1u | (2u << 7) | (4u << 14) | (4u << 21)));
  CHECK(rig.gr.zbc_color(6, 0, ArrayView<const uint32_t>(c, 4), ArrayView<const uint32_t>(c, 4)) == 0 && rig.reg(0x418104) == 0);
  CHECK(rig.clean());
}

void test_start() {
  {
    // GK20A: all four images by PIO, then the size queries.
    Rig rig(Chip::Gk20a);
    CHECK(rig.bring_up());
    CHECK(rig.gr.started() && rig.gr.context_size() == 0x2b000 && rig.gr.sizes().zcull == 0x340 && rig.gr.sizes().pm == 0x1200);
    CHECK(rig.model.firmware.fecs_started() && rig.model.firmware.gpccs_started());
    const std::vector<uint32_t> m = rig.model.firmware.methods();
    CHECK(m.size() >= 4 && m[m.size() - 3] == 0x10 && m[m.size() - 2] == 0x16 && m[m.size() - 1] == 0x25);
    CHECK(rig.clean());
  }
  {
    // GM20B with secure boot: GPCCS only; GP10B: nothing loaded, both started.
    Rig gm(Chip::Gm20b);
    CHECK(gm.bring_up() && gm.clean());
    Rig gp(Chip::Gp10b, two_tpcs());
    CHECK(gp.bring_up() && gp.clean() && gp.model.firmware.fecs_started());
  }
  {
    // Missing images, a bad context size, a firmware that never starts.
    Rig rig(Chip::Gk20a);
    CHECK(rig.gr.initialize(rig.config) && rig.gr.discover() == 0);
    CHECK(rig.gr.start(rig.netlist) == E::kEperm);
    CHECK(rig.files.load(rig.netlist, NvTegraGrNetlist::kGpccsOnly) == 0 && rig.gr.init(rig.netlist) == 0);
    CHECK(rig.gr.start(rig.netlist) == E::kEinval);   // GK20A needs the FECS images
    CHECK(rig.files.load(rig.netlist, NvTegraGrNetlist::kAllFalcons) == 0);
    rig.model.firmware.context_size = 0x2b002;   // not a whole number of words
    CHECK(rig.gr.start(rig.netlist) == E::kEio && !rig.gr.started());
  }
  {
    Rig rig(Chip::Gm20b);
    rig.model.firmware.never_starts = true;
    CHECK(rig.gr.initialize(rig.config) && rig.gr.discover() == 0 && rig.files.load(rig.netlist, 0) == 0 && rig.gr.init(rig.netlist) == 0);
    CHECK(rig.gr.start(rig.netlist) == E::kEinval);   // GM20B's GPCCS images are needed
    CHECK(rig.files.load(rig.netlist, rig.falcons()) == 0);
    CHECK(rig.gr.start(rig.netlist) == E::kEtimedout);
  }
}

// The golden context target: an instance block, the context buffer (identity-mapped: VA = bus address, as without an IOMMU), the buffers.
struct Golden {
  explicit Golden(Rig& rig, uint32_t context_bytes = 0) : memory(rig.memory) {
    ok = memory.allocate(0x1000, 0x1000, &instance) == 0 &&
         memory.allocate(context_bytes ? context_bytes : kGrContextReserved + rig.gr.context_size(), 0x1000, &context) == 0 &&
         memory.allocate(rig.gr.page_pool_bytes(), 0x1000, &page_pool) == 0 && memory.allocate(rig.gr.bundle_bytes(), 0x1000, &bundle) == 0 &&
         memory.allocate(rig.gr.attrib_bytes(), 0x1000, &attrib) == 0;
    if (!ok) return;
    target.memory = &memory;
    target.instance = instance;
    target.context = context;
    target.context_va = context->gpu_address;
    target.buffers = {page_pool->gpu_address, bundle->gpu_address, attrib->gpu_address};
  }
  uint64_t pointer() const { return (uint64_t{le32(instance->view, 0x214)} << 32) | le32(instance->view, 0x210); }
  NvTegraGpuMemory& memory;
  NvTegraGpuObject *instance = nullptr, *context = nullptr, *page_pool = nullptr, *bundle = nullptr, *attrib = nullptr;
  NvTegraGrGoldenTarget target;
  bool ok = false;
};

void check_golden_image(Rig& rig, const Golden& g, const ByteBuffer& golden) {
  CHECK(golden.size() == rig.gr.context_size());
  CHECK(le32(golden.view(), 0x1c) == 1 && le32(golden.view(), 0x20) == 0);
  bool pattern = true;
  for (uint32_t i = 0x100; i < golden.size(); i += 0x3f1) pattern &= golden.view()[i] == static_cast<uint8_t>(rig.model.golden_seed + i);
  CHECK(pattern);
  CHECK(rig.model.saves() == 1 && rig.model.firmware.bound() == NvTegraGr::instance_word(g.instance->gpu_address));
  CHECK(g.pointer() == 0);   // cleared after the save
  CHECK((rig.reg(0x409b00) & 0x80000000u) == 0);
  // The bundles through the port, the methods through the method-default port.
  const auto bundles = rig.model.bundles();
  CHECK(bundles.size() == 3 && bundles[0].address == 0x1000 && bundles[0].data == 7 && bundles[1].address == 0xe100 && bundles[2].data == 9);
  const auto methods = rig.model.methods();
  CHECK(methods.size() == 2 && methods[0].address == (0x80000000u | 0xb197u | (0x810u << 14)) && methods[0].data == 5);
  CHECK(methods[1].address == (0x80000000u | 0xb197u | (0x4u << 14)));
  CHECK(rig.gpu.bar.writes_to(0x40448c).size() == 1);   // equal data is written once
  CHECK(rig.gpu.bar.writes_to(0x400204).size() == 2);
}

void test_golden() {
  {
    Rig rig(Chip::Gm20b, two_tpcs());
    CHECK(rig.ok && rig.bring_up());
    Golden g(rig);
    CHECK(g.ok);
    rig.gpu.bar.poke(0x409b00, 0x80000001);
    rig.gpu.bar.poke(0x410108, 0x5);
    rig.gpu.bar.clear_log();
    ByteBuffer golden(rig.gpu.arena);
    CHECK(rig.gr.generate_golden(rig.netlist, g.target, golden) == 0);
    check_golden_image(rig, g, golden);
    CHECK(rig.reg(0x409b00) == 1);
    if (getenv("GR_DUMP")) rig.gpu.bar.dump_writes();
    // The steps: front end forced on, falcons reset, automatic, SCC RAM; then the context (ctx registers), attributes, floorsweeping, methods,
    // bundles and last the page pool and bundle buffers (GM20B order).
    const uint32_t pp = static_cast<uint32_t>(g.page_pool->gpu_address >> 8), b = static_cast<uint32_t>(g.bundle->gpu_address >> 8);
    const uint32_t a = static_cast<uint32_t>(g.attrib->gpu_address >> 12);
    CHECK(rig.gpu.bar.wrote_in_order({{0x404170, 0x12}, {0x409614, 0x70}, {0x404170, 0x10}, {0x40802c, 1}, {0x418800, 0x1234}, {0x404154, 0},
                                      {0x418810, 0x80000000u | a}, {0x419848, 0x10000000u | a}, {0x419c2c, 0x10000000u | a},
                                      {0x405830, (0x400u << 16) | 0x800u}, {0x4064c4, (0x200u << 16) | 0xffffu}, {0x5030c0, 0x800},
                                      {0x5030f4, 0}, {0x5030e4, 0x1000}, {0x5030f8, 0xc00}, {0x418ea0, (0x2aau << 16) | 0x800u},
                                      {0x418c6c, 1}, {0x504698, 0}, {0x504e98, 1}, {0x405870, 2}, {0x418bb8, 0x201}, {0x405b00, 0x201},
                                      {0x408908, 0x80000005}, {0x4041c4, 0x3}, {0x405b60, 0x100}, {0x405ba0, 0x100},
                                      {0x404488, 0x80000000u | 0xb197u | (0x810u << 14)}, {0x400208, 0x80000000}, {0x400200, 0x1000},
                                      {0x400208, 0}, {0x40800c, pp}, {0x408010, 0x80000000}, {0x418e30, 0x80000000}, {0x408004, b},
                                      {0x408008, 0x80000018}, {0x418e24, b}, {0x418e28, 0x80000018}, {0x4064c8, (0xc0u << 16) | 0x1c0u}}));
    CHECK(rig.clean());
    // The patch list of a channel: the same buffer registers as pairs.
    ByteBuffer list(rig.gpu.arena);
    CHECK(list.put_zeros(kGrPatchListBytes));
    uint32_t pairs = 0;
    const NvTegraGrBuffers buffers = {0x100000, 0x200000, 0x300000};
    CHECK(rig.gr.write_patch_list(buffers, list.writable_view(), &pairs) == 0 && pairs == 21);
    CHECK(le32(list.view(), 0) == 0x40800c && le32(list.view(), 4) == 0x1000 && le32(list.view(), 6 * 8) == 0x408004);
    CHECK(le32(list.view(), 6 * 8 + 4) == 0x2000 && le32(list.view(), 11 * 8) == 0x418810 && le32(list.view(), 11 * 8 + 4) == 0x80000300);
    CHECK(le32(list.view(), 20 * 8) == 0x418ea0 && le32(list.view(), 21 * 8) == 0);
    CHECK(rig.gr.write_patch_list(buffers, list.writable_view().first(16), &pairs) == E::kEinval);
    CHECK(rig.gr.write_patch_list({0x100080, 0x200000, 0x300000}, list.writable_view(), &pairs) == E::kEinval);
    CHECK(rig.gr.write_patch_list({0x100000, 0x200000, 0x300800}, list.writable_view(), &pairs) == E::kEinval);
    CHECK(rig.gr.write_patch_list({0, 0x200000, 0x300000}, list.writable_view(), &pairs) == E::kEinval);
    CHECK(rig.gr.write_patch_list(buffers, list.writable_view(), nullptr) == E::kEinval);
    // A channel's context from the golden image.
    ByteBuffer image(rig.gpu.arena);
    CHECK(image.put_zeros(golden.size()));
    CHECK(NvTegraGr::write_channel_context(image.writable_view(), golden.view(), 0x12345678000ull, pairs) == 0);
    CHECK(le32(image.view(), 0x10) == 21 && le32(image.view(), 0x14) == 0x45678000 && le32(image.view(), 0x18) == 0x123);
    CHECK(le32(image.view(), 0x1c) == 1 && le32(image.view(), 0xf4) == 0 && image.view()[0x200] == golden.view()[0x200]);
    CHECK(NvTegraGr::write_channel_context(image.writable_view().first(0x80), golden.view(), 0, 0) == E::kEinval);
    CHECK(NvTegraGr::write_channel_context(image.writable_view(), golden.view().first(0x80), 0, 0) == E::kEinval);
    CHECK(NvTegraGr::write_channel_context(image.writable_view(), golden.view(), 0, 513) == E::kEinval);
  }
  {
    // GP10B: buffers first, then floorsweeping (skip table, 0x406500), bundles, methods.
    Rig rig(Chip::Gp10b, two_tpcs());
    CHECK(rig.ok && rig.bring_up());
    Golden g(rig);
    CHECK(g.ok);
    rig.gpu.bar.clear_log();
    ByteBuffer golden(rig.gpu.arena);
    CHECK(rig.gr.generate_golden(rig.netlist, g.target, golden) == 0);
    check_golden_image(rig, g, golden);
    const uint32_t pp = static_cast<uint32_t>(g.page_pool->gpu_address >> 8), a = static_cast<uint32_t>(g.attrib->gpu_address >> 12);
    CHECK(rig.gpu.bar.wrote_in_order({{0x40800c, pp}, {0x408010, 0x8007d800}, {0x408008, 0x80000030}, {0x4064c8, (0x180u << 16) | 0x1080u},
                                      {0x418810, 0x80000000u | a}, {0x419b00, a}, {0x419b04, 0x80000000u | (0x49880u >> 7)},
                                      {0x405830, 0x440}, {0x40585c, 0x800}, {0x5030c0, 0x880}, {0x5030f4, 0x1800}, {0x5030f0, 0x880},
                                      {0x5030e4, 0x1000}, {0x5030f8, 0}, {0x418ea0, 0x880}, {0x418eec, 0}, {0x41befc, 0},
                                      {0x4064d0, 0}, {0x406500, 0}, {0x4041c4, 0x3}, {0x405ba0, 0x100}, {0x405bdc, 0},
                                      {0x400200, 0x1000}, {0x404488, 0x80000000u | 0xb197u | (0x810u << 14)}}));
    CHECK(rig.gpu.bar.writes_to(0x4064cc).empty() && rig.gpu.bar.writes_to(0x408908).empty());
    CHECK(rig.clean());
  }
  {
    // GK20A: GK104 floorsweeping extras and the alpha/beta tables.
    Rig rig(Chip::Gk20a);
    CHECK(rig.ok && rig.bring_up());
    Golden g(rig);
    rig.gpu.bar.poke(0x419f78, 0xff);
    rig.gpu.bar.poke(0x17e91c, 0x91c), rig.gpu.bar.poke(0x17e920, 0x920);
    ByteBuffer golden(rig.gpu.arena);
    CHECK(g.ok && rig.gr.generate_golden(rig.netlist, g.target, golden) == 0);
    check_golden_image(rig, g, golden);
    CHECK(rig.reg(0x419f78) == 0xf6 && (rig.reg(0x5044b0) & 0x08000000u) != 0 && rig.reg(0x5044e8) == 0 && rig.reg(0x500c08) == 1);
    CHECK(rig.reg(0x406800) == 1 && rig.reg(0x406c00) == 0 && rig.reg(0x406be0) == 1 && rig.reg(0x406fe0) == 0);   // one TPC: alpha takes it
    CHECK(rig.reg(0x418808) == static_cast<uint32_t>(g.bundle->gpu_address >> 8) && rig.reg(0x4064cc) == 0x80000000u);
    CHECK(rig.gpu.bar.wrote_in_order({{0x5030c0, (1u << 28) | (0x240u << 16)}, {0x5030e4, (0x648u << 16) | 0x360u}, {0x17e91c, 0x91c}}));
    CHECK(rig.gpu.bar.writes_to(0x419c2c).empty() && rig.gpu.bar.writes_to(0x4041c4).empty());
    CHECK(rig.clean());
  }
}

void test_golden_failures() {
  {
    Rig rig(Chip::Gm20b);
    CHECK(rig.gr.initialize(rig.config) && rig.gr.discover() == 0 && rig.files.load(rig.netlist, rig.falcons()) == 0 && rig.gr.init(rig.netlist) == 0);
    Golden early(rig, 0x100000);
    ByteBuffer golden(rig.gpu.arena);
    CHECK(rig.gr.generate_golden(rig.netlist, early.target, golden) == E::kEperm);
  }
  Rig rig(Chip::Gm20b);
  CHECK(rig.bring_up());
  ByteBuffer golden(rig.gpu.arena);
  {
    Golden g(rig);
    NvTegraGrGoldenTarget t = g.target;
    t.buffers.attrib += 0x100;
    CHECK(rig.gr.generate_golden(rig.netlist, t, golden) == E::kEinval);
    t = g.target;
    t.context_va += 0x80;
    CHECK(rig.gr.generate_golden(rig.netlist, t, golden) == E::kEinval);
    t = g.target;
    t.memory = nullptr;
    CHECK(rig.gr.generate_golden(rig.netlist, t, golden) == E::kEinval);
    NvTegraGrNetlist empty(rig.gpu.arena);
    CHECK(rig.gr.generate_golden(empty, g.target, golden) == E::kEinval);
  }
  {
    Golden small(rig, kGrContextReserved + 0x1000);   // smaller than the reported context
    CHECK(small.ok && rig.gr.generate_golden(rig.netlist, small.target, golden) == E::kEinval);
  }
  {
    // The front end never reports power: nothing is written to the instance.
    Golden g(rig);
    rig.model.fe_stuck = true;
    CHECK(rig.gr.generate_golden(rig.netlist, g.target, golden) == E::kEtimedout && g.pointer() == 0);
    rig.model.fe_stuck = false;
  }
  {
    // A bundle that never completes: the pointer is cleared again, nothing is saved.
    Golden g(rig);
    rig.model.bundle_stuck = true;
    CHECK(rig.gr.generate_golden(rig.netlist, g.target, golden) == E::kEtimedout && g.pointer() == 0 && rig.model.saves() == 0);
    CHECK(rig.reg(0x400208) == 0);   // the port is closed again
    rig.model.bundle_stuck = false;
  }
  {
    // The firmware refuses the bind, or fails the save.
    Golden g(rig);
    rig.model.firmware.answer = drivertest::FakeNvFalconGr::Answer::Error;
    CHECK(rig.gr.generate_golden(rig.netlist, g.target, golden) != 0 && g.pointer() == 0);
    // The image cannot be copied out: out of memory.
    DmaArena tiny;
    ByteBuffer starved(tiny);
    tiny.fail_after(0);
    Golden h(rig);
    CHECK(rig.gr.generate_golden(rig.netlist, h.target, starved) == E::kEnomem && starved.size() == 0 && h.pointer() == 0);
    tiny.clear_failures();
  }
}

void test_encodings() {
  Bytes block(0x1000, 0xee);
  const ByteView b(block.data(), block.size());
  CHECK(NvTegraGr::write_context_pointer(b, 0x1234567000ull) == 0);
  CHECK(le32(b, 0x210) == 0x34567004 && le32(b, 0x214) == 0x12 && block[0x20f] == 0xee && block[0x218] == 0xee);
  CHECK(NvTegraGr::write_context_pointer(b, 0x1234567800ull) == E::kEinval);
  CHECK(NvTegraGr::write_context_pointer(b, 1ull << 40) == E::kEinval);
  CHECK(NvTegraGr::write_context_pointer(b.first(0x214), 0x1000) == E::kEinval);
  NvTegraGr::clear_context_pointer(b);
  CHECK(le32(b, 0x210) == 0 && le32(b, 0x214) == 0 && block[0x218] == 0xee);
  NvTegraGr::clear_context_pointer(b.first(0x100));   // too small: nothing happens
  CHECK(NvTegraGr::instance_word(0x81234000ull) == 0xb0081234u);
  CHECK(nv_tegra_falcon_errno(NvFalconStatus::Ok) == 0 && nv_tegra_falcon_errno(NvFalconStatus::Timeout) == E::kEtimedout);
  CHECK(nv_tegra_falcon_errno(NvFalconStatus::BadImage) == E::kEinval && nv_tegra_falcon_errno(NvFalconStatus::NoFirmware) == E::kEnoent);
  CHECK(nv_tegra_falcon_errno(NvFalconStatus::OutOfMemory) == E::kEnomem && nv_tegra_falcon_errno(NvFalconStatus::Protocol) == E::kEproto);
  CHECK(nv_tegra_falcon_errno(NvFalconStatus::FirmwareError) == E::kEio && nv_tegra_falcon_errno(NvFalconStatus::OutOfRange) == E::kErange);
}

// Several threads at once (real threads, tests/HostThreads.cpp): four fill ZBC entries through the GK104 port (an index/data/command
// sequence), one writes patch lists, one waits for idle. The mutex keeps every port sequence whole: each command (0x405824) sees the data
// words and the index of one call, and every patch list is the same.
void test_threads() {
  Rig rig(Chip::Gk20a);
  CHECK(rig.ok && rig.bring_up());
  std::mutex m;
  std::vector<std::vector<uint32_t>> entries;
  rig.gpu.bar.define(0x405824).on_write([&](uint64_t v) {
    if (v != 4) return;
    std::vector<uint32_t> e = {rig.reg(0x405820), rig.reg(0x405804), rig.reg(0x405808), rig.reg(0x40580c), rig.reg(0x405810), rig.reg(0x405814)};
    std::lock_guard<std::mutex> guard(m);
    entries.push_back(e);
  });
  constexpr uint32_t kRounds = 150;
  std::vector<std::thread> threads;
  for (uint32_t t = 0; t < 4; ++t) {
    threads.emplace_back([&rig, t] {
      for (uint32_t r = 0; r < kRounds; ++r) {
        const uint32_t index = 1 + t + 4 * (r % 3);
        const uint32_t words[4] = {(index << 24) | (r << 4) | 0, (index << 24) | (r << 4) | 1, (index << 24) | (r << 4) | 2, (index << 24) | (r << 4) | 3};
        CHECK(rig.gr.zbc_color(index, zbc_format::kA8B8G8R8, ArrayView<const uint32_t>(words, 4), ArrayView<const uint32_t>(words, 4)) == 0);
      }
    });
  }
  threads.emplace_back([&rig] {
    ByteBuffer first(rig.gpu.arena), list(rig.gpu.arena);
    CHECK(first.put_zeros(kGrPatchListBytes) && list.put_zeros(kGrPatchListBytes));
    uint32_t pairs = 0, again = 0;
    const NvTegraGrBuffers buffers = {0x100000, 0x200000, 0x300000};
    CHECK(rig.gr.write_patch_list(buffers, first.writable_view(), &pairs) == 0);
    for (uint32_t r = 0; r < kRounds; ++r) {
      CHECK(rig.gr.write_patch_list(buffers, list.writable_view(), &again) == 0 && again == pairs);
      CHECK(list.view().first(uint64_t{pairs} * 8).equals(first.view().first(uint64_t{pairs} * 8)));
    }
  });
  threads.emplace_back([&rig] {
    for (uint32_t r = 0; r < kRounds; ++r) CHECK(rig.gr.wait_idle() == 0);
  });
  for (std::thread& t : threads) t.join();
  std::lock_guard<std::mutex> guard(m);
  CHECK(entries.size() == 4 * kRounds);
  for (const auto& e : entries) {
    const uint32_t index = e[0];
    bool whole = e[5] == zbc_format::kA8B8G8R8;
    for (uint32_t i = 0; i < 4; ++i) whole &= (e[1 + i] >> 24) == index && (e[1 + i] & 0xf) == i && (e[1 + i] >> 4) == (e[1] >> 4);
    CHECK(whole);
  }
  CHECK(rig.clean());
}

}  // namespace

int main() {
  test_initialize();
  test_discover();
  test_init_gk20a();
  test_init_gm20b();
  test_init_gp10b();
  test_start();
  test_golden();
  test_golden_failures();
  test_encodings();
  test_threads();
  if (g_failed) {
    printf("NvTegraGrTest: %d check(s) failed\n", g_failed.load());
    return 1;
  }
  printf("NvTegraGrTest: all passed\n");
  return 0;
}
