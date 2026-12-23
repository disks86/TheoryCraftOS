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

// The booter boot (GspRm.md 7.2 steps 3 to 7, 8.2.4, 8.3, 8.5.4) against falcon models (tests/FakeNvGspFalcon.hpp): FWSEC-FRTS on Turing
// through the generic bootloader (the mirror image read back from DMA memory, the 0x54-byte DMEM descriptor, TRANSCFG, the boot vector) and
// on GA10x through the boot ROM (IMEM/DMEM contents and tags, the patched signature chosen by the GSP fuse, the BROM registers); FWSEC-SB;
// the FRTS result and WPR2 checks; booter_load on SEC2 in both load layouts (PIO with tags on Turing, DMA of app 0 on GA10x), the signature
// by the SEC2 fuse, the mailboxes; the AD10x scrubber (skipped, run, hand-off missing); the RISC-V switch, OS and the active poll; the whole
// sequence in order, and a failure at every step (with the step reported). Every DMA buffer is given back on every path.
#include <stdio.h>
#include <string.h>
#include <string>
#include <vector>
#include "DmaArena.hpp"
#include "FakeDriverTime.hpp"
#include "FakeNvGspFalcon.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/GspRm/NvGspBoot.hpp"
#include "RegisterModel.hpp"

using namespace hardware::nv_gsp;
using drivertest::DmaArena;
using drivertest::FakeDriverTime;
using drivertest::FakeNvGspFalcon;
using drivertest::RegisterModel;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

using B = NvGspBootStatus;
using Bytes = std::vector<uint8_t>;

constexpr uint32_t G = 0x110000;
constexpr uint32_t G2 = 0x111000;
constexpr uint32_t SEC = 0x840000;
constexpr uint32_t SEC2_2 = 0x841000;

void w8(Bytes& b, size_t at, uint8_t v) { b.at(at) = v; }
void w16(Bytes& b, size_t at, uint16_t v) { for (int i = 0; i < 2; ++i) b.at(at + i) = uint8_t(v >> (8 * i)); }
void w32(Bytes& b, size_t at, uint32_t v) { for (int i = 0; i < 4; ++i) b.at(at + i) = uint8_t(v >> (8 * i)); }
uint32_t r32(const uint8_t* p) { uint32_t v; memcpy(&v, p, 4); return v; }
ConstByteView view(const Bytes& b) { return ConstByteView(b.data(), b.size()); }
Bytes fill(size_t n, uint8_t seed) { Bytes v(n); for (size_t i = 0; i < n; ++i) v[i] = uint8_t(seed + i * 7); return v; }
bool same(const uint8_t* a, const uint8_t* b, size_t n) { return memcmp(a, b, n) == 0; }

const NvGspChip& chip(uint16_t id) { return *nv_gsp_chip_by_id(id); }

// --- a FWSEC section (8.2.1 to 8.2.3)

constexpr uint32_t kPcat = 0x9800, kTable = 0x40, kDesc = 0x100;
constexpr uint32_t kImem = 0x600, kDmem = 0x300;
constexpr uint32_t kIfTable = 0x20, kMapper = 0x60, kCmdIn = 0x100, kPkc = 0x160;
constexpr uint32_t kSecBase = 0x800;   // v2: secure code goes to IMEM 0x800, so the mirror has a gap

struct Fwsec {
  Bytes section;
  uint32_t image = 0;
  NvGspFwsecDescriptor descriptor;
};

Fwsec build_fwsec(int version) {
  Fwsec f;
  const uint32_t desc_size = version == 2 ? 0x3c : 0x2c + 3 * 384u;
  f.image = kDesc + desc_size;
  Bytes& s = f.section;
  s.assign(f.image + kImem + kDmem, 0);
  w8(s, kTable, 2); w8(s, kTable + 1, 4); w8(s, kTable + 2, 6); w8(s, kTable + 3, 1);
  w8(s, kTable + 4, 0x85); w32(s, kTable + 6, kPcat + kDesc);
  const uint32_t d = kDesc;
  w32(s, d, 1u | (uint32_t(version) << 8) | (desc_size << 16));
  w32(s, d + 4, kImem + kDmem);
  if (version == 2) {
    w32(s, d + 0x10, kIfTable);
    w32(s, d + 0x14, 0);         // IMEMPhysBase
    w32(s, d + 0x18, kImem);     // IMEMLoadSize
    w32(s, d + 0x20, kSecBase);  // IMEMSecBase
    w32(s, d + 0x24, 0x200);     // IMEMSecSize
    w32(s, d + 0x28, kImem);     // DMEMOffset
    w32(s, d + 0x30, kDmem);     // DMEMLoadSize
  } else {
    w32(s, d + 0x08, kPkc);
    w32(s, d + 0x0c, kIfTable);
    w32(s, d + 0x10, 0x200);     // IMEMPhysBase
    w32(s, d + 0x14, kImem);
    w32(s, d + 0x18, 0);         // IMEMVirtBase
    w32(s, d + 0x1c, 0x100);     // DMEMPhysBase
    w32(s, d + 0x20, kDmem - 0x10);
    w16(s, d + 0x24, 0x400);
    w8(s, d + 0x26, 2);
    w8(s, d + 0x27, 3);
    w16(s, d + 0x28, 0x16);      // fuse versions 1, 2, 4
    for (uint32_t i = 0; i < 3; ++i) for (uint32_t b = 0; b < 384; ++b) w8(s, d + 0x2c + i * 384 + b, uint8_t(0x10 * (i + 1) + (b & 0xf)));
  }
  for (uint32_t i = 0; i < kImem; ++i) w8(s, f.image + i, uint8_t(i * 7 + 3));
  const uint32_t dm = f.image + kImem;
  w8(s, dm + kIfTable, 1); w8(s, dm + kIfTable + 1, 4); w8(s, dm + kIfTable + 2, 8); w8(s, dm + kIfTable + 3, 1);
  w32(s, dm + kIfTable + 4, 4); w32(s, dm + kIfTable + 8, kMapper);
  w16(s, dm + kMapper + 4, 3);
  w32(s, dm + kMapper + 8, kCmdIn);
  w32(s, dm + kMapper + 0xc, 0x40);
  if (nv_gsp_fwsec_find(view(s), kPcat, kPcat + kTable, &f.descriptor) != NvGspFwsecStatus::Ok) {
    printf("FAILED: test FWSEC section not accepted\n");
    ++g_failed;
  }
  return f;
}

struct Bootloader {
  Bytes code = fill(0x1c0, 0x5a);   // not a multiple of 256: placed at 64 KiB - 0x200
  NvGspGenericBootloader bl;
  Bootloader() {
    bl.start_tag = 0xfd;
    bl.code = view(code);
  }
};

NvGspWprLayout booter_layout(uint64_t frts) {
  NvGspWprLayout layout;
  layout.host_placed = true;
  layout.fb_size = 8ull << 30;
  layout.frts_offset = frts;
  layout.frts_size = frts ? kMiB : 0;
  return layout;
}

struct Rig {
  DmaArena arena;
  RegisterModel bar0{"bar0", 16u << 20};
  FakeDriverTime time;
  FakeNvGspFalcon gsp_model{bar0, G};
  FakeNvGspFalcon sec2_model{bar0, SEC};
  NvGspFalcon gsp, sec2;
  std::vector<std::string> events;
  explicit Rig(bool ga102) : gsp(bar0, time, G, ga102), sec2(bar0, time, SEC, ga102) {
    if (ga102) {
      bar0.define(G + 0x0f4).reset_value(1u << 31);
      bar0.define(SEC + 0x0f4).reset_value(1u << 31);
    }
  }
  // FWSEC succeeds: FRTS made WPR2 at `frts`.
  void fwsec_succeeds(uint64_t frts) {
    gsp_model.on_start = [this, frts](FakeNvGspFalcon&) {
      events.push_back("gsp");
      bar0.poke(0x001438, 0);
      bar0.poke(0x1fa824, uint32_t(frts >> 12) << 4);
      bar0.poke(0x1fa828, uint32_t((frts + kMiB) >> 12) << 4);
    };
  }
};

// --- FWSEC

void test_mirror() {
  const Fwsec f = build_fwsec(2);
  NvGspFwsecMirror m;
  CHECK(nv_gsp_fwsec_mirror(f.descriptor, 0x1c0, &m));
  CHECK_EQ(m.non_secure_offset, 0);
  CHECK_EQ(m.non_secure_size, 0x400);
  CHECK_EQ(m.secure_offset, kSecBase);
  CHECK_EQ(m.secure_size, 0x200);
  CHECK_EQ(m.data_offset, 0xa00);
  CHECK_EQ(m.data_size, kDmem);
  CHECK_EQ(m.total, 0xa00 + kDmem);
  // The descriptor, byte by byte.
  uint8_t desc[kBlDmemDescBytes];
  memset(desc, 0xcc, sizeof(desc));
  nv_gsp_fill_bl_dmem_desc(m, 0x123456700ull, ByteView(desc, sizeof(desc)));
  for (uint32_t i = 0; i < 0x20; ++i) CHECK_EQ(desc[i], 0);
  CHECK_EQ(r32(desc + 0x20), 4);
  CHECK_EQ(r32(desc + 0x24), 0x23456700);
  CHECK_EQ(r32(desc + 0x28), 0x1);
  CHECK_EQ(r32(desc + 0x2c), 0);
  CHECK_EQ(r32(desc + 0x30), 0x400);
  CHECK_EQ(r32(desc + 0x34), kSecBase);
  CHECK_EQ(r32(desc + 0x38), 0x200);
  CHECK_EQ(r32(desc + 0x3c), 0);
  CHECK_EQ(r32(desc + 0x40), 0x23457100);
  CHECK_EQ(r32(desc + 0x44), 0x1);
  CHECK_EQ(r32(desc + 0x48), kDmem);
  CHECK_EQ(r32(desc + 0x4c), 0);
  CHECK_EQ(r32(desc + 0x50), 0);
  // Rules: overlapping code parts, code reaching into the bootloader, unaligned bases, a v3 descriptor.
  NvGspFwsecDescriptor d = f.descriptor;
  d.imem_sec_base = 0x300;
  CHECK(!nv_gsp_fwsec_mirror(d, 0x1c0, &m));
  d = f.descriptor;
  d.imem_sec_base = 0xfe00 - 0x100;
  CHECK(!nv_gsp_fwsec_mirror(d, 0x1c0, &m));
  d.imem_sec_base = 0xfe00 - 0x200;
  CHECK(nv_gsp_fwsec_mirror(d, 0x1c0, &m));
  CHECK(!nv_gsp_fwsec_mirror(d, 0x201, &m));
  CHECK(!nv_gsp_fwsec_mirror(f.descriptor, 0x10001, &m));
  d = f.descriptor;
  d.imem_sec_base = 0x880;
  CHECK(!nv_gsp_fwsec_mirror(d, 0x1c0, &m));
  d = f.descriptor;
  d.imem_sec_size = d.imem_load_size + 1;
  CHECK(!nv_gsp_fwsec_mirror(d, 0x1c0, &m));
  d = f.descriptor;
  d.version = 3;
  CHECK(!nv_gsp_fwsec_mirror(d, 0x1c0, &m));
  // All secure, all non-secure.
  d = f.descriptor;
  d.imem_sec_size = 0;
  CHECK(nv_gsp_fwsec_mirror(d, 0x1c0, &m) && m.non_secure_size == kImem && m.data_offset == kImem);
}

void test_frts_turing() {
  Rig rig(false);
  const Fwsec f = build_fwsec(2);
  Bootloader bl;
  const uint64_t frts = 0x1fe00000;
  const NvGspWprLayout layout = booter_layout(frts);
  bool checked = false;
  rig.gsp_model.on_start = [&](FakeNvGspFalcon& m) {
    checked = true;
    // The bootloader at the top of IMEM, tagged from start_tag, not secure; booted at start_tag << 8.
    CHECK(same(m.imem().data() + 0xfe00, bl.code.data(), bl.code.size()));
    CHECK_EQ(m.tag(0xfe00), 0xfd);
    CHECK_EQ(m.tag(0xff00), 0xfe);
    CHECK(!m.secure(0xfe00));
    CHECK_EQ(m.reg(0x104), 0xfd00);
    CHECK_EQ(m.reg(0x040), 0);   // mailbox0 = 0
    // TRANSCFG(4) = coherent sysmem, physical; physical DMA allowed without a context.
    CHECK_EQ(m.reg(0x610) & 7, 5);
    CHECK((m.reg(0x624) & 0x80) != 0);
    // The descriptor and the mirror it names.
    CHECK_EQ(m.dmem32(0x20), 4);
    const uint64_t code = m.dmem64(0x24);
    CHECK_EQ(code & 0xfff, 0);
    CHECK_EQ(m.dmem32(0x2c), 0);
    CHECK_EQ(m.dmem32(0x30), 0x400);
    CHECK_EQ(m.dmem32(0x34), kSecBase);
    CHECK_EQ(m.dmem32(0x38), 0x200);
    CHECK_EQ(m.dmem64(0x40), code + 0xa00);
    CHECK_EQ(m.dmem32(0x48), kDmem);
    const uint8_t* mirror = reinterpret_cast<const uint8_t*>(code);
    CHECK(same(mirror, f.section.data() + f.image, 0x400));
    CHECK(same(mirror + kSecBase, f.section.data() + f.image + 0x400, 0x200));
    const uint8_t* data = mirror + 0xa00;
    CHECK_EQ(r32(data + kMapper + 0x2c), kFwsecCommandFrts);
    CHECK_EQ(r32(data + kCmdIn + 0x20), frts >> 12);
    CHECK_EQ(r32(data + kCmdIn + 0x24), kMiB >> 12);
    CHECK_EQ(r32(data + kCmdIn + 0x28), 2);
    rig.bar0.poke(0x001438, 0);
    rig.bar0.poke(0x1fa824, uint32_t(frts >> 12) << 4);
    rig.bar0.poke(0x1fa828, uint32_t((frts + kMiB) >> 12) << 4);
  };
  NvGspFwsecInputs in{view(f.section), &f.descriptor, &bl.bl};
  const NvGspBootResult r = nv_gsp_fwsec_frts(chip(0x162), rig.gsp, rig.bar0, in, layout, rig.arena);
  CHECK(r.ok() && !r.skipped && checked);
  CHECK_EQ(rig.gsp_model.starts, 1);
  CHECK_EQ(rig.arena.live_device_allocations(), 0);
  CHECK_EQ(rig.arena.live_heap_allocations(), 0);
  CHECK_EQ(rig.gsp_model.overflows, 0);
}

void test_frts_results() {
  const Fwsec f = build_fwsec(2);
  Bootloader bl;
  const uint64_t frts = 0x1fe00000;
  const NvGspWprLayout layout = booter_layout(frts);
  NvGspFwsecInputs in{view(f.section), &f.descriptor, &bl.bl};
  {  // FWSEC error code in SW_SCRATCH(0x0e) 31:16.
    Rig rig(false);
    rig.gsp_model.on_start = [&](FakeNvGspFalcon&) { rig.bar0.poke(0x001438, 0x00120034); };
    const NvGspBootResult r = nv_gsp_fwsec_frts(chip(0x162), rig.gsp, rig.bar0, in, layout, rig.arena);
    CHECK(r.status == B::FwsecError && r.code == 0x12);
    CHECK_EQ(rig.arena.live_device_allocations(), 0);
  }
  {  // WPR2 not created.
    Rig rig(false);
    const NvGspBootResult r = nv_gsp_fwsec_frts(chip(0x162), rig.gsp, rig.bar0, in, layout, rig.arena);
    CHECK(r.status == B::Wpr2Missing);
  }
  {  // WPR2 elsewhere.
    Rig rig(false);
    rig.fwsec_succeeds(frts + 0x100000);
    const NvGspBootResult r = nv_gsp_fwsec_frts(chip(0x162), rig.gsp, rig.bar0, in, layout, rig.arena);
    CHECK(r.status == B::Wpr2Mismatch && r.code == (frts + 0x100000) >> 12);
  }
  {  // The falcon never halts.
    Rig rig(false);
    rig.gsp_model.halt_on_start = false;
    const NvGspBootResult r = nv_gsp_fwsec_frts(chip(0x162), rig.gsp, rig.bar0, in, layout, rig.arena);
    CHECK(r.status == B::HaltTimeout && r.falcon == NvGspFalconStatus::Timeout);
    CHECK(rig.time.total_delay_us() >= NvGspFalcon::kHaltTimeoutUs);
    CHECK_EQ(rig.arena.live_device_allocations(), 0);
  }
  {  // A dead device.
    Rig rig(false);
    rig.gsp_model.on_start = [&](FakeNvGspFalcon&) { rig.bar0.poke(0x001438, 0xffffffff); };
    CHECK(nv_gsp_fwsec_frts(chip(0x162), rig.gsp, rig.bar0, in, layout, rig.arena).status == B::DeviceDead);
  }
  {  // Reset fails (scrubbing never ends): nothing is started.
    Rig rig(false);
    rig.bar0.define(G + 0x10c).reset_value(0x6);
    const NvGspBootResult r = nv_gsp_fwsec_frts(chip(0x162), rig.gsp, rig.bar0, in, layout, rig.arena);
    CHECK(r.status == B::FalconFailed && r.falcon == NvGspFalconStatus::Timeout && rig.gsp_model.starts == 0);
    CHECK_EQ(rig.arena.live_device_allocations(), 0);
  }
  {  // Wrong inputs: no bootloader on Turing, a v3 descriptor on Turing, a v2 descriptor on GA102, no descriptor; a FRTS region not 4 KiB.
    Rig rig(false);
    NvGspFwsecInputs no_bl{view(f.section), &f.descriptor, nullptr};
    CHECK(nv_gsp_fwsec_frts(chip(0x162), rig.gsp, rig.bar0, no_bl, layout, rig.arena).status == B::BadImage);
    const Fwsec f3 = build_fwsec(3);
    NvGspFwsecInputs v3{view(f3.section), &f3.descriptor, &bl.bl};
    CHECK(nv_gsp_fwsec_frts(chip(0x162), rig.gsp, rig.bar0, v3, layout, rig.arena).status == B::BadImage);
    CHECK(nv_gsp_fwsec_frts(chip(0x172), rig.gsp, rig.bar0, in, layout, rig.arena).status == B::BadImage);
    NvGspFwsecInputs none{view(f.section), nullptr, &bl.bl};
    CHECK(nv_gsp_fwsec_frts(chip(0x162), rig.gsp, rig.bar0, none, layout, rig.arena).status == B::BadImage);
    NvGspWprLayout odd = layout;
    odd.frts_offset += 0x800;
    CHECK(nv_gsp_fwsec_frts(chip(0x162), rig.gsp, rig.bar0, in, odd, rig.arena).status == B::BadImage);
    // An FSP chip has no FWSEC.
    CHECK(nv_gsp_fwsec_frts(chip(0x180), rig.gsp, rig.bar0, in, layout, rig.arena).status == B::BadImage);
    CHECK_EQ(rig.gsp_model.starts, 0);
  }
  {  // Out of memory at every allocation.
    for (uint32_t n = 0; n < 4; ++n) {
      Rig rig(false);
      rig.fwsec_succeeds(frts);
      rig.arena.fail_after(n);
      const NvGspBootResult r = nv_gsp_fwsec_frts(chip(0x162), rig.gsp, rig.bar0, in, layout, rig.arena);
      rig.arena.clear_failures();
      CHECK(r.ok() || r.status == B::OutOfMemory);
      if (r.status == B::OutOfMemory) CHECK_EQ(rig.gsp_model.starts, 0);
      CHECK_EQ(rig.arena.live_device_allocations(), 0);
      CHECK_EQ(rig.arena.live_heap_allocations(), 0);
    }
  }
  {  // GA100: no FRTS region, nothing runs.
    Rig rig(false);
    const NvGspBootResult r = nv_gsp_fwsec_frts(chip(0x170), rig.gsp, rig.bar0, in, booter_layout(0), rig.arena);
    CHECK(r.ok() && r.skipped && rig.gsp_model.starts == 0);
  }
}

void test_frts_ga102() {
  Rig rig(true);
  const Fwsec f = build_fwsec(3);
  const uint64_t frts = 0x3fe00000;
  rig.bar0.poke(0x8241c0 + 4 * (2 - 1), 0x2);   // GSP fuse for ucode ID 2: fuse version 2 -> index 1 of versions {1, 2, 4}
  bool checked = false;
  rig.gsp_model.on_start = [&](FakeNvGspFalcon& m) {
    checked = true;
    // IMEM at IMEMPhysBase, secure, tagged from the virtual base 0; DMEM at DMEMPhysBase with the signature and the command.
    CHECK(same(m.imem().data() + 0x200, f.section.data() + f.image, kImem));
    CHECK(m.secure(0x200) && m.secure(0x700));
    CHECK_EQ(m.tag(0x200), 0);
    CHECK_EQ(m.tag(0x700), 5);
    const uint8_t* dmem = m.dmem().data() + 0x100;
    for (uint32_t b = 0; b < 384; ++b) {
      if (dmem[kPkc + b] != uint8_t(0x20 + (b & 0xf))) {
        CHECK(!"signature 1 patched");
        break;
      }
    }
    CHECK_EQ(r32(dmem + kMapper + 0x2c), kFwsecCommandFrts);
    CHECK_EQ(r32(dmem + kCmdIn + 0x20), frts >> 12);
    // The boot ROM registers, boot vector 0.
    CHECK_EQ(rig.bar0.peek(G2 + 0x210), kPkc);
    CHECK_EQ(rig.bar0.peek(G2 + 0x19c), 0x400);
    CHECK_EQ(rig.bar0.peek(G2 + 0x198), 2);
    CHECK_EQ(rig.bar0.peek(G2 + 0x180), 1);
    CHECK_EQ(m.reg(0x104), 0);
    CHECK_EQ(m.dma_transfers, 0);
    rig.bar0.poke(0x1fa824, uint32_t(frts >> 12) << 4);
    rig.bar0.poke(0x1fa828, uint32_t((frts + kMiB) >> 12) << 4);
  };
  NvGspFwsecInputs in{view(f.section), &f.descriptor, nullptr};
  const NvGspBootResult r = nv_gsp_fwsec_frts(chip(0x172), rig.gsp, rig.bar0, in, booter_layout(frts), rig.arena);
  CHECK(r.ok() && checked);
  // A fuse with no signature.
  Rig other(true);
  other.bar0.poke(0x8241c4, 0x4);   // fuse version 3: not in {1, 2, 4}
  const NvGspBootResult none = nv_gsp_fwsec_frts(chip(0x172), other.gsp, other.bar0, in, booter_layout(frts), other.arena);
  CHECK(none.status == B::NoSignature && none.code == 0x4 && other.gsp_model.starts == 0);
  CHECK_EQ(other.arena.live_heap_allocations(), 0);
}

void test_sb() {
  const Fwsec f = build_fwsec(2);
  Bootloader bl;
  NvGspFwsecInputs in{view(f.section), &f.descriptor, &bl.bl};
  {
    Rig rig(false);
    uint32_t command = 0;
    rig.gsp_model.on_start = [&](FakeNvGspFalcon& m) {
      const uint8_t* data = reinterpret_cast<const uint8_t*>(m.dmem64(0x40));
      command = r32(data + kMapper + 0x2c);
      CHECK_EQ(r32(data + kCmdIn + 0x14), 2);
      rig.bar0.poke(0x001454, 0xabcd0000);   // only 15:0 is the SB result
    };
    CHECK(nv_gsp_fwsec_sb(chip(0x164), rig.gsp, rig.bar0, in, rig.arena).ok());
    CHECK_EQ(command, kFwsecCommandSb);
    // GA100 runs SB through the generic bootloader as well.
    CHECK(nv_gsp_fwsec_sb(chip(0x170), rig.gsp, rig.bar0, in, rig.arena).ok());
    CHECK_EQ(rig.gsp_model.starts, 2);
  }
  {
    Rig rig(false);
    rig.gsp_model.on_start = [&](FakeNvGspFalcon&) { rig.bar0.poke(0x001454, 0x0000beef); };
    const NvGspBootResult r = nv_gsp_fwsec_sb(chip(0x164), rig.gsp, rig.bar0, in, rig.arena);
    CHECK(r.status == B::FwsecError && r.code == 0xbeef);
  }
}

// --- heavy-secure images on SEC2

struct Hs {
  Bytes image = fill(0x400, 0x21);
  Bytes sigs;
  NvGspHsImage hs;
  explicit Hs(bool meta, uint32_t count = 3) {
    sigs.resize(count * 16);
    for (uint32_t i = 0; i < count; ++i) for (uint32_t b = 0; b < 16; ++b) sigs[i * 16 + b] = uint8_t(0x80 + i * 0x10 + b);
    hs.image = view(image);
    hs.patch_location = 0x240;
    hs.signatures = view(sigs);
    hs.signature_count = count;
    hs.signature_bytes = 16;
    hs.os_code_offset = 0;
    hs.os_code_size = 0x100;
    hs.os_data_offset = 0x200;
    hs.os_data_size = 0x100;
    hs.app_count = 1;
    hs.app0_offset = 0x100;
    hs.app0_size = 0x100;
    hs.app0_data_offset = 0x200;
    hs.app0_data_size = 0x100;
    hs.has_metadata = meta;
    hs.fuse_version = 3;
    hs.engine_mask = 1;
    hs.ucode_id = 0x0d;
  }
};

void test_booter_turing() {
  Rig rig(false);
  Hs b(false);
  bool checked = false;
  rig.sec2_model.on_start = [&](FakeNvGspFalcon& m) {
    checked = true;
    CHECK_EQ(m.reg(0x040), 0x23456000);
    CHECK_EQ(m.reg(0x044), 0x1);
    CHECK_EQ(m.reg(0x104), 0);   // os_code_offset
    CHECK(same(m.imem().data(), b.image.data(), 0x100));
    CHECK(!m.secure(0) && m.tag(0) == 0);
    CHECK(same(m.imem().data() + 0x100, b.image.data() + 0x100, 0x100));
    CHECK(m.secure(0x100) && m.tag(0x100) == 1);
    // DMEM: the OS data with signature 0 at 0x240 - 0x200.
    CHECK(same(m.dmem().data(), b.image.data() + 0x200, 0x40));
    CHECK(same(m.dmem().data() + 0x40, b.sigs.data(), 16));
    CHECK(same(m.dmem().data() + 0x50, b.image.data() + 0x250, 0xb0));
    CHECK(rig.bar0.writes_to(SEC2_2 + 0x210).empty());
    m.set(0x040, 0);
  };
  CHECK(nv_gsp_run_booter(chip(0x162), rig.sec2, rig.bar0, b.hs, 0x123456000ull, rig.arena).ok() && checked);
  CHECK_EQ(rig.arena.live_heap_allocations(), 0);
  // The booter's error code.
  rig.sec2_model.on_start = [](FakeNvGspFalcon& m) { m.set(0x040, 0x1234); };
  const NvGspBootResult r = nv_gsp_run_booter(chip(0x162), rig.sec2, rig.bar0, b.hs, 0x1000, rig.arena);
  CHECK(r.status == B::BooterError && r.code == 0x1234);
  // A misaligned secure-code address cannot be PIO-loaded.
  Hs odd(false);
  odd.hs.app0_offset = 0x180;
  CHECK(nv_gsp_run_booter(chip(0x162), rig.sec2, rig.bar0, odd.hs, 0x1000, rig.arena).status == B::FalconFailed);
  // Halt timeout.
  Rig slow(false);
  slow.sec2_model.halt_on_start = false;
  CHECK(nv_gsp_run_booter(chip(0x162), slow.sec2, slow.bar0, b.hs, 0x1000, slow.arena).status == B::HaltTimeout);
  // An FSP chip has no booter.
  CHECK(nv_gsp_run_booter(chip(0x180), slow.sec2, slow.bar0, b.hs, 0x1000, slow.arena).status == B::BadImage);
}

void test_booter_ga102() {
  Rig rig(true);
  Hs b(true);
  rig.bar0.poke(0x824140 + 4 * (0x0d - 1), 0x1);   // SEC2 fuse version 1: index 3 - 1 = 2
  bool checked = false;
  rig.sec2_model.on_start = [&](FakeNvGspFalcon& m) {
    checked = true;
    // App 0 by DMA to IMEM 0, tagged by its image offset, secure; booted at that offset.
    CHECK_EQ(m.dma_transfers, 1);
    CHECK(same(m.imem().data(), b.image.data() + 0x100, 0x100));
    CHECK(m.secure(0) && m.tag(0) == 1);
    CHECK_EQ(m.reg(0x104), 0x100);
    CHECK(same(m.dmem().data() + 0x40, b.sigs.data() + 2 * 16, 16));
    CHECK_EQ(rig.bar0.peek(SEC2_2 + 0x210), 0x40);
    CHECK_EQ(rig.bar0.peek(SEC2_2 + 0x19c), 1);
    CHECK_EQ(rig.bar0.peek(SEC2_2 + 0x198), 0x0d);
    CHECK_EQ(rig.bar0.peek(SEC2_2 + 0x180), 1);
    CHECK_EQ(m.reg(0x600) & 7, 5);   // TRANSCFG(0) for the physical DMA
    m.set(0x040, 0);
  };
  CHECK(nv_gsp_run_booter(chip(0x194), rig.sec2, rig.bar0, b.hs, 0x2000, rig.arena).ok() && checked);
  CHECK_EQ(rig.arena.live_device_allocations(), 0);
  // The fuse is newer than the image: no signature.
  rig.bar0.poke(0x824170, 0x10);
  const NvGspBootResult r = nv_gsp_run_booter(chip(0x194), rig.sec2, rig.bar0, b.hs, 0x2000, rig.arena);
  CHECK(r.status == B::NoSignature && r.code == 0x10);
  // Fuse 0: the last signature.
  rig.bar0.poke(0x824170, 0);
  rig.sec2_model.on_start = [&](FakeNvGspFalcon& m) {
    CHECK(same(m.dmem().data() + 0x40, b.sigs.data() + 2 * 16, 16));
    m.set(0x040, 0);
  };
  CHECK(nv_gsp_run_booter(chip(0x194), rig.sec2, rig.bar0, b.hs, 0x2000, rig.arena).ok());
  // No metadata, a bad ucode ID, an unaligned app 0.
  Hs none(false);
  CHECK(nv_gsp_run_booter(chip(0x194), rig.sec2, rig.bar0, none.hs, 0x2000, rig.arena).status == B::BadImage);
  Hs id(true);
  id.hs.ucode_id = 17;
  CHECK(nv_gsp_run_booter(chip(0x194), rig.sec2, rig.bar0, id.hs, 0x2000, rig.arena).status == B::BadImage);
  Hs odd(true);
  odd.hs.app0_offset = 0x180;
  CHECK(nv_gsp_run_booter(chip(0x194), rig.sec2, rig.bar0, odd.hs, 0x2000, rig.arena).status == B::BadImage);
  // The patch location outside the image.
  Hs far(true);
  far.hs.patch_location = 0x3f8;
  CHECK(nv_gsp_run_booter(chip(0x194), rig.sec2, rig.bar0, far.hs, 0x2000, rig.arena).status == B::BadImage);
  // Out of memory at every allocation.
  for (uint32_t n = 0; n < 3; ++n) {
    Rig oom(true);
    oom.sec2_model.on_start = [](FakeNvGspFalcon& m) { m.set(0x040, 0); };
    oom.arena.fail_after(n);
    const NvGspBootResult result = nv_gsp_run_booter(chip(0x194), oom.sec2, oom.bar0, b.hs, 0x2000, oom.arena);
    oom.arena.clear_failures();
    CHECK(result.ok() || result.status == B::OutOfMemory);
    CHECK_EQ(oom.arena.live_device_allocations(), 0);
    CHECK_EQ(oom.arena.live_heap_allocations(), 0);
  }
}

void test_scrubber() {
  Hs s(true);
  {  // Already run since the last reset.
    Rig rig(true);
    rig.bar0.poke(0x1180fc, 3u << 29);
    const NvGspBootResult r = nv_gsp_run_scrubber(chip(0x192), rig.sec2, rig.bar0, s.hs, rig.arena);
    CHECK(r.ok() && r.skipped && rig.sec2_model.starts == 0);
  }
  {  // Runs, without a mailbox argument, and hands off.
    Rig rig(true);
    rig.bar0.poke(0x1180fc, 2u << 29 | 0x1234);
    rig.sec2_model.on_start = [&](FakeNvGspFalcon& m) {
      CHECK_EQ(m.reg(0x040), kMailboxSentinel);
      rig.bar0.poke(0x1180fc, 4u << 29);
    };
    const NvGspBootResult r = nv_gsp_run_scrubber(chip(0x192), rig.sec2, rig.bar0, s.hs, rig.arena);
    CHECK(r.ok() && !r.skipped && rig.sec2_model.starts == 1);
  }
  {  // Runs but the hand-off stays below 3.
    Rig rig(true);
    const NvGspBootResult r = nv_gsp_run_scrubber(chip(0x192), rig.sec2, rig.bar0, s.hs, rig.arena);
    CHECK(r.status == B::ScrubberFailed && r.code == 0);
  }
  {
    Rig rig(true);
    rig.bar0.poke(0x1180fc, 0xffffffff);
    CHECK(nv_gsp_run_scrubber(chip(0x192), rig.sec2, rig.bar0, s.hs, rig.arena).status == B::DeviceDead);
  }
}

void test_gsp_core() {
  {  // GA102: engine reset, BCR_CTRL 0x111, mailboxes; OS, then active after 3 ms.
    Rig rig(true);
    CHECK(nv_gsp_prepare_riscv(rig.gsp, 0x0000001234567000ull).ok());
    CHECK_EQ(rig.bar0.peek(G2 + 0x668), 0x111);
    CHECK_EQ(rig.bar0.peek(G + 0x040), 0x34567000);
    CHECK_EQ(rig.bar0.peek(G + 0x044), 0x12);
    CHECK(rig.gsp_model.starts == 0);
    rig.time.at(3000, [&] { rig.bar0.poke(G2 + 0x388, 1u << 7); });
    CHECK(nv_gsp_start_rm(rig.gsp, rig.time, 0x5a5a0001).ok());
    CHECK_EQ(rig.bar0.peek(G + 0x080), 0x5a5a0001);
  }
  {  // Turing: the core-switch status bit; never active: 5 s.
    Rig rig(false);
    CHECK(nv_gsp_prepare_riscv(rig.gsp, 0x1000).ok());
    CHECK(rig.bar0.writes_to(G2 + 0x668).empty());
    const NvGspBootResult r = nv_gsp_start_rm(rig.gsp, rig.time, 1);
    CHECK(r.status == B::NotActive);
    CHECK(rig.time.total_delay_us() >= kRiscvActiveTimeoutUs);
    rig.bar0.poke(G2 + 0x240, 1);
    CHECK(nv_gsp_start_rm(rig.gsp, rig.time, 1).ok());
  }
}

// --- the whole sequence

struct Full {
  Rig rig{true};
  Fwsec f = build_fwsec(3);
  Hs booter{true};
  Hs scrubber{true};
  NvGspWprLayout layout = booter_layout(0x3fe00000);
  NvGspBooterBootInputs in;
  Full() {
    layout.needs_scrubber = true;
    in.chip = &chip(0x194);
    in.fwsec = {view(f.section), &f.descriptor, nullptr};
    in.layout = &layout;
    in.booter_load = &booter.hs;
    in.scrubber = &scrubber.hs;
    in.wpr_meta_address = 0xabc000;
    in.libos_address = 0x77000;
    in.app_version = 0x1234;
    rig.bar0.poke(0x8241c4, 0x2);
    rig.fwsec_succeeds(layout.frts_offset);
    rig.sec2_model.on_start = [this](FakeNvGspFalcon& m) {
      if (m.reg(0x040) == kMailboxSentinel) {
        rig.events.push_back("scrubber");
        rig.bar0.poke(0x1180fc, 3u << 29);
      } else {
        rig.events.push_back("booter " + std::to_string(m.reg(0x040)));
        // The GSP is in RISC-V mode with the libos address when the booter runs.
        if (rig.bar0.peek(G2 + 0x668) == 0x111 && rig.bar0.peek(G + 0x040) == 0x77000) rig.events.push_back("gsp ready");
        m.set(0x040, 0);
        rig.bar0.poke(G2 + 0x388, 1u << 7);
      }
    };
  }
  NvGspBootResult run(NvGspBooterStep* step) { return nv_gsp_booter_boot(in, rig.gsp, rig.sec2, rig.bar0, rig.time, rig.arena, step); }
};

void test_booter_boot() {
  {
    Full full;
    NvGspBooterStep step = NvGspBooterStep::Frts;
    CHECK(full.run(&step).ok());
    CHECK(step == NvGspBooterStep::None);
    CHECK(full.rig.events == std::vector<std::string>({"gsp", "scrubber", "booter " + std::to_string(0xabc000), "gsp ready"}));
    CHECK_EQ(full.rig.bar0.peek(G + 0x080), 0x1234);
    CHECK_EQ(full.rig.arena.live_device_allocations(), 0);
    CHECK_EQ(full.rig.arena.live_heap_allocations(), 0);
  }
  {  // No scrubber needed.
    Full full;
    full.layout.needs_scrubber = false;
    full.in.scrubber = nullptr;
    CHECK(full.run(nullptr).ok());
    CHECK(full.rig.events.size() == 3 && full.rig.events[1] != "scrubber");
  }
  {  // FRTS fails.
    Full full;
    full.rig.gsp_model.on_start = nullptr;
    NvGspBooterStep step;
    CHECK(full.run(&step).status == B::Wpr2Missing && step == NvGspBooterStep::Frts);
    CHECK(full.rig.sec2_model.starts == 0);
    CHECK(strcmp(nv_gsp_booter_step_name(step), "FWSEC-FRTS") == 0);
  }
  {  // The RISC-V reset fails (engine scrubbing never ends after FWSEC).
    Full full;
    full.rig.gsp_model.on_start = [&full](FakeNvGspFalcon&) {
      full.rig.bar0.poke(0x1fa824, uint32_t(full.layout.frts_offset >> 12) << 4);
      full.rig.bar0.poke(0x1fa828, 1);
      full.rig.bar0.define(G + 0x0f4).reset_value(1u << 12);
    };
    NvGspBooterStep step;
    CHECK(full.run(&step).status == B::FalconFailed && step == NvGspBooterStep::PrepareRiscv);
  }
  {  // Scrubber needed but absent; scrubber fails.
    Full full;
    full.in.scrubber = nullptr;
    NvGspBooterStep step;
    CHECK(full.run(&step).status == B::BadImage && step == NvGspBooterStep::Scrubber);
    Full again;
    again.rig.sec2_model.on_start = nullptr;
    CHECK(again.run(&step).status == B::ScrubberFailed && step == NvGspBooterStep::Scrubber);
  }
  {  // The booter fails.
    Full full;
    full.rig.bar0.poke(0x1180fc, 3u << 29);
    full.rig.sec2_model.on_start = [](FakeNvGspFalcon& m) { m.set(0x040, 0x55); };
    NvGspBooterStep step;
    const NvGspBootResult r = full.run(&step);
    CHECK(r.status == B::BooterError && r.code == 0x55 && step == NvGspBooterStep::BooterLoad);
  }
  {  // GSP-RM never starts.
    Full full;
    full.rig.bar0.poke(0x1180fc, 3u << 29);
    full.rig.sec2_model.on_start = [](FakeNvGspFalcon& m) { m.set(0x040, 0); };
    NvGspBooterStep step;
    CHECK(full.run(&step).status == B::NotActive && step == NvGspBooterStep::StartRm);
  }
  {  // Bad inputs.
    Full full;
    full.in.booter_load = nullptr;
    CHECK(full.run(nullptr).status == B::BadImage);
    Full fmc;
    fmc.layout.host_placed = false;
    CHECK(fmc.run(nullptr).status == B::BadImage);
    CHECK(fmc.rig.gsp_model.starts == 0);
  }
  {  // GA100: no FWSEC, booter by PIO.
    Rig rig(false);
    Hs b(false);
    NvGspWprLayout layout = booter_layout(0);
    NvGspBooterBootInputs in;
    in.chip = &chip(0x170);
    in.layout = &layout;
    in.booter_load = &b.hs;
    in.libos_address = 0x5000;
    rig.sec2_model.on_start = [&](FakeNvGspFalcon& m) {
      m.set(0x040, 0);
      rig.bar0.poke(G2 + 0x240, 1);
    };
    CHECK(nv_gsp_booter_boot(in, rig.gsp, rig.sec2, rig.bar0, rig.time, rig.arena, nullptr).ok());
    CHECK(rig.gsp_model.starts == 0 && rig.sec2_model.starts == 1);
  }
  for (uint32_t s = 0; s <= static_cast<uint32_t>(B::DeviceDead); ++s) CHECK(strcmp(nv_gsp_boot_status_name(static_cast<B>(s)), "unknown") != 0);
}

}  // namespace

int main() {
  test_mirror();
  test_frts_turing();
  test_frts_results();
  test_frts_ga102();
  test_sb();
  test_booter_turing();
  test_booter_ga102();
  test_scrubber();
  test_gsp_core();
  test_booter_boot();
  if (g_failed) {
    printf("NvGspBootTest: %d failed\n", g_failed);
    return 1;
  }
  printf("NvGspBootTest: all passed\n");
  return 0;
}
