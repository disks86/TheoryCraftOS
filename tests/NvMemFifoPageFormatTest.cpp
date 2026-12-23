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

// The page-table formats of the NvMemFifo unit against docs/Hardware/Nvidia/MemoryAndFifo.md 9.5 (and the Tables companion, sections 1
// and 3): every PDE, dual PDE and PTE field of the NV50, GF100, VER2 and VER3 formats as values worked out by hand from the field tables,
// the refusals of values a field cannot hold, the invalid-entry markers, round trips through the decoders, the level geometry, the kind
// rules of 9.5.5 and the compression tag lines.
#include <random>
#include "FakeNvMemFifoCheck.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoKinds.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoMmuVer3.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoPageFormat.hpp"

using namespace hardware::nv_memfifo;
using A = NvMemFifoAperture;
using namespace hardware::nv_memfifo::ver3;

namespace {

constexpr uint64_t KiB = 1024;
constexpr uint64_t MiB = 1024 * KiB;

uint64_t pte(uint16_t chipset, const NvMemFifoPte& p, bool* ok) {
  uint64_t e = 0x5a5a5a5a5a5a5a5aull;
  *ok = nvmf_encode_pte(nvmftest::chip(chipset), p, &e);
  return e;
}
bool refused(uint16_t chipset, const NvMemFifoPte& p) {
  uint64_t e = 0x77;
  const bool ok = nvmf_encode_pte(nvmftest::chip(chipset), p, &e);
  return !ok && e == 0x77;   // nothing written
}
bool same(const NvMemFifoPte& a, const NvMemFifoPte& b) {
  return a.valid == b.valid && a.aperture == b.aperture && a.address == b.address && a.kind == b.kind && a.peer == b.peer &&
         a.read_only == b.read_only && a.privileged == b.privileged && a.volatile_ == b.volatile_ && a.encrypted == b.encrypted &&
         a.atomic_disable == b.atomic_disable && a.access_counting == b.access_counting && a.lock == b.lock &&
         a.read_disable == b.read_disable && a.write_disable == b.write_disable && a.comptag == b.comptag && a.comp_mode == b.comp_mode &&
         a.contiguous_log2 == b.contiguous_log2 && a.sparse == b.sparse && a.use_small_table == b.use_small_table &&
         a.mapped_nowhere == b.mapped_nowhere;
}
bool round_trip(uint16_t chipset, const NvMemFifoPte& p) {
  bool ok = false;
  const uint64_t e = pte(chipset, p, &ok);
  return ok && same(nvmf_decode_pte(nvmftest::chip(chipset), e), p);
}

// ---- NV50 (9.5.1) ----

void nv50_pte() {
  NvMemFifoPte p;
  p.valid = true;
  p.read_only = true;                 // bit 3
  p.aperture = A::SystemCoherent;     // [5:4] = 2
  p.privileged = true;                // bit 6
  p.contiguous_log2 = 4;              // [9:7]
  p.address = 0x12345000;             // [39:12]
  p.kind = 0x70;                      // [46:40]
  p.comp_mode = 2;                    // [48:47]
  p.comptag = 0x123;                  // [63:49]
  bool ok = false;
  CHECK(pte(0x50, p, &ok) == 0x0247700012345269ull && ok);
  CHECK(round_trip(0x84, p));
  NvMemFifoPte q = p;
  q.aperture = A::SystemNonCoherent;
  q.address = 0xfffffff000ull;        // the highest 40-bit page
  q.comptag = 0x7fff;
  CHECK(pte(0xaa, q, &ok) == (1 | 8 | (3u << 4) | 0x40 | (4u << 7) | 0xfffffff000ull | (0x70ull << 40) | (2ull << 47) | (0x7fffull << 49)) && ok);

  NvMemFifoPte bad = p;
  bad.aperture = A::Peer;             // no peer target before GF100
  CHECK(refused(0x50, bad));
  bad = p; bad.address += 0x800; CHECK(refused(0x50, bad));
  bad = p; bad.address = 1ull << 40; CHECK(refused(0x50, bad));
  bad = p; bad.kind = 0x80; CHECK(refused(0x50, bad));
  bad = p; bad.comp_mode = 3; CHECK(refused(0x50, bad));
  bad = p; bad.comptag = 0x8000; CHECK(refused(0x50, bad));
  bad = p; bad.contiguous_log2 = 8; CHECK(refused(0x50, bad));
  bad = p; bad.volatile_ = true; CHECK(refused(0x50, bad));
  bad = p; bad.peer = 1; CHECK(refused(0x50, bad));
  bad = p; bad.lock = true; CHECK(refused(0x50, bad));
  NvMemFifoPte none;
  CHECK(pte(0x50, none, &ok) == 0 && ok);
  none.sparse = true;                 // no markers on NV50
  CHECK(refused(0x50, none));
}

void nv50_pde() {
  const NvMemFifoChip nv50 = nvmftest::chip(0x50);
  NvMemFifoPde d;
  d.table.present = true;
  d.table.address = 0x20000;
  uint64_t e = 0;
  CHECK(nvmf_encode_pde(nv50, d, &e) && e == 0x20003);                         // 4 KiB pages: 0x3, VRAM
  d.nv50_page = NvMemFifoNv50PageSize::Large64K;
  d.table.aperture = A::SystemNonCoherent;
  CHECK(nvmf_encode_pde(nv50, d, &e) && e == (0x20000 | 0xc | 0x1));
  d.nv50_page = NvMemFifoNv50PageSize::Small4K;
  d.table.aperture = A::SystemCoherent;
  d.nv50_table_size = 3;                                                         // 64 KiB table (0x2000 entries)
  CHECK(nvmf_encode_pde(nv50, d, &e) && e == (0x20000 | 0x60 | 0x8 | 0x3));
  NvMemFifoPde back = nvmf_decode_pde(nv50, e);
  CHECK(back.table.present && back.table.aperture == A::SystemCoherent && back.table.address == 0x20000 && back.nv50_table_size == 3 &&
        back.nv50_page == NvMemFifoNv50PageSize::Small4K);
  d.nv50_page = NvMemFifoNv50PageSize::Medium16K;                                // GT215+ only
  CHECK(!nvmf_encode_pde(nv50, d, &e));
  CHECK(nvmf_encode_pde(nvmftest::chip(0xa3), d, &e) && (e & 3) == 2);
  d.nv50_page = NvMemFifoNv50PageSize::None;
  CHECK(!nvmf_encode_pde(nv50, d, &e));
  d.nv50_page = NvMemFifoNv50PageSize::Small4K;
  d.table.address = 0x20800;
  CHECK(!nvmf_encode_pde(nv50, d, &e));
  d.table.address = 1ull << 40;
  CHECK(!nvmf_encode_pde(nv50, d, &e));
  d.table.address = 0x1000;
  d.table.aperture = A::Peer;
  CHECK(!nvmf_encode_pde(nv50, d, &e));
  d.table.aperture = A::Vram;
  d.nv50_table_size = 4;
  CHECK(!nvmf_encode_pde(nv50, d, &e));
  NvMemFifoPde unused;
  CHECK(nvmf_encode_pde(nv50, unused, &e) && e == 0xdeadcafe00000000ull);
  CHECK(!nvmf_decode_pde(nv50, e).table.present);
  NvMemFifoDualPde dual;
  NvMemFifoEntry128 e128;
  CHECK(!nvmf_encode_dual_pde(nv50, dual, &e128));                               // no dual PDEs on NV50

  NvMemFifoAperture ap;
  uint64_t address = 0;
  CHECK(nvmf_nv50_vram_target(nvmftest::chip(0xaa), 0x80000000, 0x1000, &ap, &address));
  CHECK(ap == A::SystemNonCoherent && address == 0x80001000);                    // stolen base added, aperture 3
  CHECK(nvmf_nv50_vram_target(nv50, 0x80000000, 0x1000, &ap, &address) && ap == A::Vram && address == 0x1000);
  CHECK(!nvmf_nv50_vram_target(nvmftest::chip(0xaa), 0xff00000000ull, 0x100000000ull, &ap, &address));
  CHECK(!nvmf_nv50_vram_target(nvmftest::chip(0xc0), 0, 0, &ap, &address));
}

// ---- GF100 (9.5.2) ----

void gf100_pte() {
  NvMemFifoPte p;
  p.valid = true;
  p.privileged = true;            // bit 1
  p.address = 0x123456000;        // VRAM: [28:4] = address >> 12
  p.peer = 5;                     // [31:29]
  p.volatile_ = true;             // bit 32
  p.kind = 0xfe;                  // [43:36]
  p.comptag = 0x1abcd;            // [60:44]
  p.write_disable = true;         // bit 63
  bool ok = false;
  CHECK(pte(0xc0, p, &ok) == 0x9abcdfe1a1234563ull && ok);
  CHECK(round_trip(0xe4, p));
  NvMemFifoPte s;
  s.valid = true;
  s.aperture = A::SystemNonCoherent;
  s.address = 0xfffffff000ull;    // system: [31:4], 28 bits
  s.kind = 1;
  CHECK(pte(0xc0, s, &ok) == 0x16fffffff1ull && ok);
  NvMemFifoPte all = s;
  all.read_only = all.encrypted = all.lock = all.read_disable = true;
  CHECK(pte(0xc0, all, &ok) == (0x16fffffff1ull | 4 | 8 | (1ull << 35) | (1ull << 62)) && ok);
  CHECK(round_trip(0x117, all));

  NvMemFifoPte bad = p;
  bad.address = 1ull << 37; CHECK(refused(0xc0, bad));      // VRAM frame is 25 bits
  bad = s; bad.address = 1ull << 40; CHECK(refused(0xc0, bad));
  bad = s; bad.peer = 1; CHECK(refused(0xc0, bad));          // no peer id for system memory
  bad = p; bad.comptag = 1u << 17; CHECK(refused(0xc0, bad));
  bad = p; bad.address |= 0x100; CHECK(refused(0xc0, bad));
  bad = p; bad.atomic_disable = true; CHECK(refused(0xc0, bad));
  bad = p; bad.comp_mode = 1; CHECK(refused(0xc0, bad));
  bad = p; bad.access_counting = true; CHECK(refused(0xc0, bad));

  // Markers: GM200+ sparse (bit 32 with valid clear), GK104+ "use the SPT" (0x2).
  NvMemFifoPte m;
  m.sparse = true;
  CHECK(refused(0xc0, m) && refused(0x117, m));
  CHECK(pte(0x124, m, &ok) == (1ull << 32) && ok);
  CHECK(nvmf_decode_pte(nvmftest::chip(0x124), 1ull << 32).sparse);
  CHECK(!nvmf_decode_pte(nvmftest::chip(0xc0), 1ull << 32).sparse);
  m.sparse = false;
  m.use_small_table = true;
  CHECK(refused(0xc0, m));
  CHECK(pte(0xe4, m, &ok) == 0x2 && ok);
  CHECK(nvmf_decode_pte(nvmftest::chip(0xe4), 0x2).use_small_table);
  m.sparse = true;
  CHECK(refused(0x124, m));                                  // one marker at a time
  m = NvMemFifoPte{};
  m.mapped_nowhere = true;
  CHECK(refused(0x124, m));                                  // VER3 only

  // Tegra: GK20A keeps the encoding but has no VRAM; GM20B takes only non-coherent memory, encoded as 0.
  NvMemFifoPte t = s;
  CHECK(pte(0xea, t, &ok) == 0x16fffffff1ull && ok);
  t.aperture = A::Vram;
  CHECK(refused(0xea, t));
  t.aperture = A::SystemNonCoherent;
  CHECK(pte(0x12b, t, &ok) == (1 | (0xfffffffull << 4) | (1ull << 36)) && ok);   // aperture [34:33] = 0
  CHECK(((pte(0x12b, t, &ok) >> 33) & 3) == 0);
  CHECK(nvmf_decode_pte(nvmftest::chip(0x12b), pte(0x12b, t, &ok)).aperture == A::SystemNonCoherent);
  t.aperture = A::SystemCoherent;
  CHECK(refused(0x12b, t));
}

void gf100_pde() {
  const NvMemFifoChip fermi = nvmftest::chip(0xc0);
  const NvMemFifoChip gm200 = nvmftest::chip(0x124);
  NvMemFifoDualPde d;
  d.big.present = true;
  d.big.address = 0x100000;       // [31:4] = address >> 12, aperture [1:0] = 1 (VRAM)
  d.big.peer = 15;                // VRAM peer [31:28]
  d.small.present = true;
  d.small.aperture = A::SystemCoherent;   // [33:32] = 2
  d.small.volatile_ = true;               // bit 34
  d.small.address = 0x200000;             // [63:36]
  d.gf100_size = 2;                       // [3:2]
  NvMemFifoEntry128 e;
  CHECK(nvmf_encode_dual_pde(fermi, d, &e));
  CHECK(e.lo == (1 | (2u << 2) | (0x100ull << 4) | (15ull << 28) | (2ull << 32) | (1ull << 34) | (0x200ull << 36)) && e.hi == 0);
  NvMemFifoDualPde back = nvmf_decode_dual_pde(fermi, e);
  CHECK(back.big.present && back.big.aperture == A::Vram && back.big.address == 0x100000 && back.big.peer == 15 && back.gf100_size == 2);
  CHECK(back.small.present && back.small.aperture == A::SystemCoherent && back.small.volatile_ && back.small.address == 0x200000);
  d.big.peer = 0;
  d.big.aperture = A::SystemNonCoherent;
  d.big.volatile_ = true;                 // bit 35
  d.big.address = 0xfffffff000ull;
  CHECK(nvmf_encode_dual_pde(fermi, d, &e) && (e.lo & 0xffffffffull) == (3 | (2u << 2) | (0xfffffffull << 4)) && ((e.lo >> 35) & 1));
  d.big.address = 1ull << 40;
  CHECK(!nvmf_encode_dual_pde(fermi, d, &e));
  d.big.aperture = A::Vram;
  d.big.volatile_ = false;
  d.big.address = 1ull << 36;             // VRAM big table: 24-bit frame
  CHECK(!nvmf_encode_dual_pde(fermi, d, &e));
  d.big.address = 0x1000;
  d.small.peer = 1;
  CHECK(!nvmf_encode_dual_pde(fermi, d, &e));
  d.small.peer = 0;
  d.gf100_size = 4;
  CHECK(!nvmf_encode_dual_pde(fermi, d, &e));
  d.gf100_size = 0;
  d.is_pte = true;
  CHECK(!nvmf_encode_dual_pde(fermi, d, &e));
  d.is_pte = false;
  d.big.aperture = A::Peer;
  CHECK(!nvmf_encode_dual_pde(fermi, d, &e));

  NvMemFifoDualPde sparse;
  sparse.sparse = true;
  CHECK(!nvmf_encode_dual_pde(fermi, sparse, &e));
  CHECK(nvmf_encode_dual_pde(gm200, sparse, &e) && e.lo == (1ull << 35));
  CHECK(nvmf_decode_dual_pde(gm200, e).sparse && !nvmf_decode_dual_pde(fermi, e).sparse);
  sparse.big.present = true;
  sparse.big.address = 0x1000;
  CHECK(!nvmf_encode_dual_pde(gm200, sparse, &e));
  NvMemFifoDualPde empty;
  CHECK(nvmf_encode_dual_pde(fermi, empty, &e) && e.lo == 0);
  NvMemFifoPde single;
  uint64_t v = 0;
  CHECK(!nvmf_encode_pde(fermi, single, &v));   // GF100 PDEs are all dual
}

// ---- VER2 (9.5.3) ----

void ver2_pte() {
  NvMemFifoPte p;
  p.valid = true;
  p.aperture = A::SystemCoherent;     // [2:1]
  p.volatile_ = true;                 // bit 3
  p.address = 1ull << 48;             // [53:8] = address >> 12: the value is address >> 4
  p.kind = 0xfe;                      // [63:56]
  bool ok = false;
  CHECK(pte(0x132, p, &ok) == (1 | (2u << 1) | 8 | (1ull << 44) | (0xfeull << 56)) && ok);
  CHECK(round_trip(0x140, p));
  NvMemFifoPte v;
  v.valid = true;
  v.address = (1ull << 37) - 4096;    // the highest VRAM page: [32:8]
  v.peer = 7;                         // [35:33]
  v.comptag = 0x3ffff;                // [53:36]
  v.encrypted = v.privileged = v.read_only = v.atomic_disable = true;   // bits 4, 5, 6, 7
  CHECK(pte(0x130, v, &ok) == (1 | 0x10 | 0x20 | 0x40 | 0x80 | (0x1ffffffull << 8) | (7ull << 33) | (0x3ffffull << 36)) && ok);
  CHECK(round_trip(0x162, v));
  NvMemFifoPte bad = v;
  bad.address = 1ull << 37; CHECK(refused(0x130, bad));
  bad = v; bad.comptag = 1u << 18; CHECK(refused(0x130, bad));
  bad = p; bad.comptag = 1; CHECK(refused(0x130, bad));      // tag lines only in VRAM
  bad = p; bad.peer = 1; CHECK(refused(0x130, bad));
  bad = p; bad.address = 1ull << 58; CHECK(refused(0x130, bad));
  bad = p; bad.lock = true; CHECK(refused(0x130, bad));
  NvMemFifoPte m;
  m.sparse = true;
  CHECK(pte(0x130, m, &ok) == 0x8 && ok);
  CHECK(nvmf_decode_pte(nvmftest::chip(0x130), 0x8).sparse);
  m.sparse = false;
  m.use_small_table = true;
  CHECK(pte(0x130, m, &ok) == 0x20 && ok);
  CHECK(nvmf_decode_pte(nvmftest::chip(0x130), 0x20).use_small_table);
  NvMemFifoPte t;                     // GP10B: non-coherent only, encoded as 0
  t.valid = true;
  t.aperture = A::SystemNonCoherent;
  t.address = 0x5000;
  CHECK(pte(0x13b, t, &ok) == (1 | (5ull << 8)) && ok);
  CHECK(round_trip(0x13b, t));
  t.aperture = A::Vram;
  CHECK(refused(0x13b, t));
}

void ver2_pde() {
  const NvMemFifoChip gp100 = nvmftest::chip(0x130);
  NvMemFifoPde d;
  d.table.present = true;
  d.table.address = 0x7f000;          // VRAM: aperture 1, [32:8] = address >> 12
  uint64_t e = 0;
  CHECK(nvmf_encode_pde(gp100, d, &e) && e == ((1u << 1) | (0x7fu << 8)));
  d.table.peer = 3;
  CHECK(nvmf_encode_pde(gp100, d, &e) && e == ((1u << 1) | (0x7fu << 8) | (3ull << 33)));
  CHECK(nvmf_decode_pde(gp100, e).table.peer == 3);
  d.table.peer = 0;
  d.table.aperture = A::SystemCoherent;
  d.table.volatile_ = true;
  d.table.address = 1ull << 40;
  CHECK(nvmf_encode_pde(gp100, d, &e) && e == ((2u << 1) | 8 | (1ull << 36)));
  NvMemFifoPde back = nvmf_decode_pde(gp100, e);
  CHECK(back.table.present && back.table.aperture == A::SystemCoherent && back.table.volatile_ && back.table.address == 1ull << 40);
  d.table.aperture = A::Vram;
  d.table.volatile_ = false;
  CHECK(!nvmf_encode_pde(gp100, d, &e));                     // VRAM tables below 2^37
  d.table.address = 0x1800;
  CHECK(!nvmf_encode_pde(gp100, d, &e));
  d.table.address = 0x1000;
  d.table.aperture = A::Peer;
  CHECK(!nvmf_encode_pde(gp100, d, &e));
  NvMemFifoPde sparse;
  sparse.sparse = true;
  CHECK(nvmf_encode_pde(gp100, sparse, &e) && e == 0x8 && nvmf_decode_pde(gp100, e).sparse);
  sparse.table.present = true;
  CHECK(!nvmf_encode_pde(gp100, sparse, &e));
  NvMemFifoPde empty;
  CHECK(nvmf_encode_pde(gp100, empty, &e) && e == 0);

  NvMemFifoDualPde dual;
  dual.big.present = true;
  dual.big.address = 0x12300;          // the LPT may be 256-byte aligned: [32:4] = address >> 8
  dual.small.present = true;
  dual.small.aperture = A::SystemCoherent;
  dual.small.volatile_ = true;
  dual.small.address = 0x5000;         // [117:72] = address >> 12
  NvMemFifoEntry128 e128;
  CHECK(nvmf_encode_dual_pde(gp100, dual, &e128));
  CHECK(e128.lo == ((1u << 1) | (0x123u << 4)) && e128.hi == ((2u << 1) | 8 | (5u << 8)));
  NvMemFifoDualPde db = nvmf_decode_dual_pde(gp100, e128);
  CHECK(db.big.present && db.big.address == 0x12300 && db.small.present && db.small.address == 0x5000 && db.small.volatile_);
  dual.big.address = 0x12380;
  CHECK(!nvmf_encode_dual_pde(gp100, dual, &e128));
  dual.big.address = 0x12300;
  dual.small.peer = 1;                 // no peer field in the small half
  CHECK(!nvmf_encode_dual_pde(gp100, dual, &e128));

  NvMemFifoDualPde two;                 // a 2 MiB PTE in PD0
  two.is_pte = true;
  two.pte.valid = true;
  two.pte.address = 0x200000;
  CHECK(nvmf_encode_dual_pde(gp100, two, &e128) && e128.lo == (1 | (0x200u << 8)) && e128.hi == 0);
  NvMemFifoDualPde tb = nvmf_decode_dual_pde(gp100, e128);
  CHECK(tb.is_pte && tb.pte.valid && tb.pte.address == 0x200000);
  two.pte.address = 0x201000;
  CHECK(!nvmf_encode_dual_pde(gp100, two, &e128));
  two.pte.address = 0x200000;
  two.pte.valid = false;
  CHECK(!nvmf_encode_dual_pde(gp100, two, &e128));
  NvMemFifoDualPde ds;
  ds.sparse = true;
  CHECK(nvmf_encode_dual_pde(gp100, ds, &e128) && e128.lo == 0x8 && e128.hi == 0 && nvmf_decode_dual_pde(gp100, e128).sparse);
}

// ---- VER3 (9.5.4) ----

void ver3_pte() {
  const NvMemFifoChip gh100 = nvmftest::chip(0x180);
  NvMemFifoPte p;                     // nouveau's read-write VRAM mapping: PCF 0x10 (cached, atomics, ACD)
  p.valid = true;
  p.kind = 6;
  p.address = 0x1000;
  bool ok = false;
  CHECK(pte(0x180, p, &ok) == (1 | (0x10u << 3) | (6u << 8) | 0x1000) && ok);
  CHECK(NV_MMU_VER3_PTE_PCF.take(pte(0x180, p, &ok)) == NV_MMU_VER3_PTE_PCF_REGULAR_RW_ATOMIC_CACHED_ACD);
  // Every valid PCF from its five bits, against the names of the Tables companion.
  const uint64_t named[32] = {
      NV_MMU_VER3_PTE_PCF_REGULAR_RW_ATOMIC_CACHED_ACE,        NV_MMU_VER3_PTE_PCF_REGULAR_RW_ATOMIC_UNCACHED_ACE,
      NV_MMU_VER3_PTE_PCF_PRIVILEGE_RW_ATOMIC_CACHED_ACE,      NV_MMU_VER3_PTE_PCF_PRIVILEGE_RW_ATOMIC_UNCACHED_ACE,
      NV_MMU_VER3_PTE_PCF_REGULAR_RO_ATOMIC_CACHED_ACE,        NV_MMU_VER3_PTE_PCF_REGULAR_RO_ATOMIC_UNCACHED_ACE,
      NV_MMU_VER3_PTE_PCF_PRIVILEGE_RO_ATOMIC_CACHED_ACE,      NV_MMU_VER3_PTE_PCF_PRIVILEGE_RO_ATOMIC_UNCACHED_ACE,
      NV_MMU_VER3_PTE_PCF_REGULAR_RW_NO_ATOMIC_CACHED_ACE,     NV_MMU_VER3_PTE_PCF_REGULAR_RW_NO_ATOMIC_UNCACHED_ACE,
      NV_MMU_VER3_PTE_PCF_PRIVILEGE_RW_NO_ATOMIC_CACHED_ACE,   NV_MMU_VER3_PTE_PCF_PRIVILEGE_RW_NO_ATOMIC_UNCACHED_ACE,
      NV_MMU_VER3_PTE_PCF_REGULAR_RO_NO_ATOMIC_CACHED_ACE,     NV_MMU_VER3_PTE_PCF_REGULAR_RO_NO_ATOMIC_UNCACHED_ACE,
      NV_MMU_VER3_PTE_PCF_PRIVILEGE_RO_NO_ATOMIC_CACHED_ACE,   NV_MMU_VER3_PTE_PCF_PRIVILEGE_RO_NO_ATOMIC_UNCACHED_ACE,
      NV_MMU_VER3_PTE_PCF_REGULAR_RW_ATOMIC_CACHED_ACD,        NV_MMU_VER3_PTE_PCF_REGULAR_RW_ATOMIC_UNCACHED_ACD,
      NV_MMU_VER3_PTE_PCF_PRIVILEGE_RW_ATOMIC_CACHED_ACD,      NV_MMU_VER3_PTE_PCF_PRIVILEGE_RW_ATOMIC_UNCACHED_ACD,
      NV_MMU_VER3_PTE_PCF_REGULAR_RO_ATOMIC_CACHED_ACD,        NV_MMU_VER3_PTE_PCF_REGULAR_RO_ATOMIC_UNCACHED_ACD,
      NV_MMU_VER3_PTE_PCF_PRIVILEGE_RO_ATOMIC_CACHED_ACD,      NV_MMU_VER3_PTE_PCF_PRIVILEGE_RO_ATOMIC_UNCACHED_ACD,
      NV_MMU_VER3_PTE_PCF_REGULAR_RW_NO_ATOMIC_CACHED_ACD,     NV_MMU_VER3_PTE_PCF_REGULAR_RW_NO_ATOMIC_UNCACHED_ACD,
      NV_MMU_VER3_PTE_PCF_PRIVILEGE_RW_NO_ATOMIC_CACHED_ACD,   NV_MMU_VER3_PTE_PCF_PRIVILEGE_RW_NO_ATOMIC_UNCACHED_ACD,
      NV_MMU_VER3_PTE_PCF_REGULAR_RO_NO_ATOMIC_CACHED_ACD,     NV_MMU_VER3_PTE_PCF_REGULAR_RO_NO_ATOMIC_UNCACHED_ACD,
      NV_MMU_VER3_PTE_PCF_PRIVILEGE_RO_NO_ATOMIC_CACHED_ACD,   NV_MMU_VER3_PTE_PCF_PRIVILEGE_RO_NO_ATOMIC_UNCACHED_ACD,
  };
  for (uint32_t pcf = 0; pcf < 32; ++pcf) {
    NvMemFifoPte q;
    q.valid = true;
    q.aperture = A::SystemCoherent;
    q.address = 0xfffffffffff000ull & ((1ull << 52) - 1);    // the highest 52-bit page
    q.volatile_ = pcf & 1;
    q.privileged = (pcf >> 1) & 1;
    q.read_only = (pcf >> 2) & 1;
    q.atomic_disable = (pcf >> 3) & 1;
    q.access_counting = ((pcf >> 4) & 1) == 0;
    const uint64_t e = pte(0x180, q, &ok);
    CHECK(ok && NV_MMU_VER3_PTE_PCF.take(e) == named[pcf] && named[pcf] == pcf);
    CHECK(((e >> 1) & 3) == 2 && ((e >> 12) & 0xffffffffffull) == 0xffffffffffull);
    CHECK(same(nvmf_decode_pte(gh100, e), q));
  }
  NvMemFifoPte peer;
  peer.valid = true;
  peer.aperture = A::Peer;
  peer.peer = 5;                     // [63:61]
  peer.address = 0x3000;
  CHECK(pte(0x1b2, peer, &ok) == (1 | (1u << 1) | (0x10u << 3) | 0x3000 | (5ull << 61)) && ok);
  CHECK(round_trip(0x1a0, peer));
  NvMemFifoPte bad = p;
  bad.address = 1ull << 40; CHECK(refused(0x180, bad));      // VRAM: [39:12]
  bad = p; bad.kind = 16; CHECK(refused(0x180, bad));
  bad = p; bad.comptag = 1; CHECK(refused(0x180, bad));
  bad = p; bad.encrypted = true; CHECK(refused(0x180, bad));
  bad = p; bad.lock = true; CHECK(refused(0x180, bad));
  bad = peer; bad.peer = 8; CHECK(refused(0x180, bad));
  bad = peer; bad.aperture = A::SystemNonCoherent; CHECK(refused(0x180, bad));   // a peer id only for VRAM or peer
  // Invalid PCFs: 0 invalid, 1 sparse, 2 mapped nowhere, 3 no valid 4 KiB page.
  NvMemFifoPte m;
  CHECK(pte(0x180, m, &ok) == 0 && ok);
  m.sparse = true;
  CHECK(pte(0x180, m, &ok) == (NV_MMU_VER3_PTE_PCF_SPARSE << 3) && ok && nvmf_decode_pte(gh100, 1u << 3).sparse);
  m.sparse = false;
  m.mapped_nowhere = true;
  CHECK(pte(0x180, m, &ok) == (2u << 3) && ok && nvmf_decode_pte(gh100, 2u << 3).mapped_nowhere);
  m.mapped_nowhere = false;
  m.use_small_table = true;
  CHECK(pte(0x180, m, &ok) == (NV_MMU_VER3_PTE_PCF_NO_VALID_4KB_PAGE << 3) && ok && nvmf_decode_pte(gh100, 3u << 3).use_small_table);
  m.sparse = true;
  CHECK(refused(0x180, m));
}

void ver3_pde() {
  const NvMemFifoChip gh100 = nvmftest::chip(0x180);
  uint64_t e = 0;
  NvMemFifoPde d;
  d.table = nvmf_ver3_default_pde(A::Vram, 0x1000);            // PCF 2
  CHECK(nvmf_encode_pde(gh100, d, &e) && e == ((1u << 1) | (2u << 3) | 0x1000));
  d.table = nvmf_ver3_default_pde(A::SystemCoherent, 0x2000);  // PCF 1
  CHECK(nvmf_encode_pde(gh100, d, &e) && e == ((2u << 1) | (1u << 3) | 0x2000));
  d.table = nvmf_ver3_default_pde(A::SystemNonCoherent, (1ull << 52) - 4096);   // PCF 0, the top of [51:12]
  CHECK(nvmf_encode_pde(gh100, d, &e) && e == ((3u << 1) | ((1ull << 52) - 4096)));
  NvMemFifoPde back = nvmf_decode_pde(gh100, e);
  CHECK(back.table.present && back.table.aperture == A::SystemNonCoherent && !back.table.volatile_ && back.table.ats_allowed &&
        back.table.address == (1ull << 52) - 4096);
  d.table.address = 1ull << 52;
  CHECK(!nvmf_encode_pde(gh100, d, &e));
  d.table.address = 0x1100;
  CHECK(!nvmf_encode_pde(gh100, d, &e));
  NvMemFifoPde sparse;
  sparse.sparse = true;
  CHECK(nvmf_encode_pde(gh100, sparse, &e) && e == (NV_MMU_VER3_PDE_PCF_SPARSE_ATS_ALLOWED << 3));
  CHECK(nvmf_decode_pde(gh100, e).sparse);
  sparse.table.ats_allowed = false;
  CHECK(nvmf_encode_pde(gh100, sparse, &e) && e == (NV_MMU_VER3_PDE_PCF_SPARSE_ATS_NOT_ALLOWED << 3));

  NvMemFifoDualPde dual;
  dual.big = nvmf_ver3_default_pde(A::Vram, 0x12300);
  dual.small = nvmf_ver3_default_pde(A::SystemNonCoherent, 0x5000);
  NvMemFifoEntry128 e128;
  CHECK(nvmf_encode_dual_pde(gh100, dual, &e128));
  // Big: aperture [2:1] = 1, PCF [5:3] = 2, [51:8] = address >> 8. Small: aperture [66:65] = 3, PCF [69:67] = 0, [115:76] = address >> 12.
  CHECK(e128.lo == ((1u << 1) | (2u << 3) | (0x123u << 8)) && e128.hi == ((3u << 1) | (5u << 12)));
  NvMemFifoDualPde db = nvmf_decode_dual_pde(gh100, e128);
  CHECK(db.big.present && db.big.address == 0x12300 && db.big.aperture == A::Vram && !db.big.ats_allowed);
  CHECK(db.small.present && db.small.address == 0x5000 && db.small.aperture == A::SystemNonCoherent);
  dual.big.address = 0x12380;
  CHECK(!nvmf_encode_dual_pde(gh100, dual, &e128));
  NvMemFifoDualPde ds;
  ds.sparse = true;
  CHECK(nvmf_encode_dual_pde(gh100, ds, &e128) && e128.lo == (1u << 3) && e128.hi == 0 && nvmf_decode_dual_pde(gh100, e128).sparse);
  NvMemFifoDualPde two;
  two.is_pte = true;
  two.pte.valid = true;
  two.pte.address = 0x400000;
  CHECK(nvmf_encode_dual_pde(gh100, two, &e128) && e128.lo == (1 | (0x10u << 3) | 0x400000));
  CHECK(nvmf_decode_dual_pde(gh100, e128).is_pte);
}

// Random entries of each format survive encode and decode unchanged.
void random_round_trips() {
  std::mt19937_64 rng(11);
  for (uint16_t chipset : {0x50, 0xc0, 0x124, 0x130, 0x180}) {
    const NvMemFifoChip chip = nvmftest::chip(chipset);
    uint32_t encoded = 0;
    for (int i = 0; i < 4000; ++i) {
      NvMemFifoPte p;
      p.valid = true;
      p.aperture = static_cast<A>(rng() & 3);
      p.address = (rng() & ((1ull << 36) - 1)) & ~0xfffull;
      p.kind = static_cast<uint8_t>(rng());
      p.read_only = rng() & 1;
      p.privileged = rng() & 1;
      if (chip.mmu != NvMemFifoMmuFormat::Nv50) p.volatile_ = rng() & 1;
      if (chip.mmu == NvMemFifoMmuFormat::Nv50) {
        p.comp_mode = rng() % 3;
        p.comptag = rng() & 0x7fff;
        p.contiguous_log2 = rng() & 7;
        p.kind &= 0x7f;
      }
      if (chip.mmu == NvMemFifoMmuFormat::Gf100) {
        p.lock = rng() & 1;
        p.comptag = (p.aperture == A::Vram) ? (rng() & 0x1ffff) : 0;
      }
      if (chip.mmu == NvMemFifoMmuFormat::Ver2) {
        p.atomic_disable = rng() & 1;
        p.comptag = (p.aperture == A::Vram || p.aperture == A::Peer) ? (rng() & 0x3ffff) : 0;
      }
      if (chip.mmu == NvMemFifoMmuFormat::Ver3) {
        p.kind &= 0xf;
        p.atomic_disable = rng() & 1;
      }
      if (p.aperture == A::Vram || p.aperture == A::Peer) p.peer = (chip.mmu == NvMemFifoMmuFormat::Nv50) ? 0 : static_cast<uint8_t>(rng() & 7);
      uint64_t e = 0;
      if (!nvmf_encode_pte(chip, p, &e)) continue;   // a combination the format cannot hold (VRAM above 2^37, NV50 peer)
      ++encoded;
      CHECK(same(nvmf_decode_pte(chip, e), p));
    }
    CHECK(encoded > 1000);
    // Decoders take any pattern.
    for (int i = 0; i < 4000; ++i) {
      const uint64_t raw = rng();
      (void)nvmf_decode_pte(chip, raw);
      (void)nvmf_decode_pde(chip, raw);
      (void)nvmf_decode_dual_pde(chip, NvMemFifoEntry128{raw, rng()});
    }
  }
}

// ---- Geometry, kinds, tag lines ----

void levels() {
  NvMemFifoLevels l;
  CHECK(nvmf_page_levels(nvmftest::chip(0x50), 0, &l) && l.count == 2 && l.va_bits == 40);
  CHECK(l.levels[0].coverage() == 1ull << 40 && l.levels[0].table_bytes() == 0x4000);   // 2^11 PDEs of 512 MiB
  CHECK(l.levels[1].coverage() == 512 * MiB && l.big.coverage() == 512 * MiB && l.big.entries() == 1u << 13);
  CHECK(nvmf_page_levels(nvmftest::chip(0xc0), 128 * KiB, &l) && l.levels[0].entries() == 1u << 13 && l.levels[0].dual);
  CHECK(l.levels[0].coverage() == 1ull << 40 && l.levels[1].entries() == 1u << 15 && l.big.entries() == 1u << 10);
  CHECK(l.levels[1].coverage() == 128 * MiB && l.big.coverage() == 128 * MiB);
  CHECK(nvmf_page_levels(nvmftest::chip(0x124), 64 * KiB, &l) && l.levels[0].entries() == 1u << 14);
  CHECK(l.levels[1].coverage() == 64 * MiB && l.big.coverage() == 64 * MiB && l.big.va_shift == 16);
  CHECK(!nvmf_page_levels(nvmftest::chip(0xc0), 4 * KiB, &l));
  CHECK(nvmf_page_levels(nvmftest::chip(0x130), 0, &l) && l.count == 5 && l.va_bits == 49);
  CHECK(l.levels[0].coverage() == 1ull << 49 && l.levels[3].entry_bytes == 16 && l.levels[3].may_be_pte && l.levels[3].table_bytes() == 4096);
  CHECK(l.levels[4].coverage() == 2 * MiB && l.big.coverage() == 2 * MiB && l.big.table_bytes() == 0x100 && l.big.table_align == 0x100);
  const uint64_t va = 0x1234567890abcull;
  CHECK(l.levels[0].index(va) == ((va >> 47) & 3) && l.levels[3].index(va) == ((va >> 21) & 0xff) && l.big.index(va) == ((va >> 16) & 31));
  CHECK(nvmf_page_levels(nvmftest::chip(0x180), 0, &l) && l.count == 6 && l.va_bits == 57 && l.levels[0].coverage() == 1ull << 57);
  CHECK(l.levels[0].entries() == 2 && l.levels[4].dual && l.levels[5].va_shift == 12);
  CHECK(!nvmf_page_levels(nvmftest::chip(0x40), 0, &l));

  NvMemFifoLevel t;   // NV50 PDE table size: 4 KiB pages 0x20000, 0x8000, 0x4000, 0x2000 entries (envytools)
  const uint64_t entries[4] = {0x20000, 0x8000, 0x4000, 0x2000};
  for (uint8_t s = 0; s < 4; ++s) CHECK(nvmf_nv50_page_table(nvmftest::chip(0x50), 12, s, &t) && t.entries() == entries[s]);
  CHECK(nvmf_nv50_page_table(nvmftest::chip(0x50), 16, 0, &t) && t.entries() == 0x2000);
  CHECK(!nvmf_nv50_page_table(nvmftest::chip(0x50), 14, 0, &t));
  CHECK(nvmf_nv50_page_table(nvmftest::chip(0xa5), 14, 0, &t) && t.entries() == 0x8000);
  CHECK(!nvmf_nv50_page_table(nvmftest::chip(0x50), 12, 4, &t));
  CHECK(!nvmf_nv50_page_table(nvmftest::chip(0xc0), 12, 0, &t));
}

void kind_rules() {
  using K = NvMemFifoKindStatus;
  NvMemFifoKindChoice c;
  const NvMemFifoChip nv50 = nvmftest::chip(0x50);
  CHECK(nvmf_choose_kind(nv50, 0x00, A::Vram, 12, false, 0, &c) == K::Ok && c.swizzle_class == 1 && !c.compressed);
  CHECK(nvmf_choose_kind(nv50, 0x18, A::Vram, 16, true, 2, &c) == K::Ok && c.swizzle_class == 2 && c.compressed && c.kind == 0x18);
  CHECK(nvmf_choose_kind(nv50, 0x01, A::Vram, 12, false, 0, &c) == K::Invalid);
  CHECK(nvmf_choose_kind(nv50, 0x80, A::Vram, 12, false, 0, &c) == K::Invalid);
  CHECK(nvmf_choose_kind(nv50, 0x18, A::Vram, 12, true, 1, &c) == K::CompressionRefused);        // 4 KiB pages
  CHECK(nvmf_choose_kind(nv50, 0x18, A::SystemCoherent, 16, true, 1, &c) == K::SystemKindRefused);
  CHECK(nvmf_choose_kind(nvmftest::chip(0x84), 0x18, A::SystemCoherent, 16, true, 1, &c) == K::CompressionRefused);
  CHECK(nvmf_choose_kind(nvmftest::chip(0x84), 0x18, A::SystemCoherent, 12, false, 0, &c) == K::Ok);   // G84 kind_sys
  CHECK(nvmf_choose_kind(nv50, 0x18, A::Vram, 16, false, 1, &c) == K::CompressionRefused);       // no tags
  CHECK(nvmf_choose_kind(nvmftest::chip(0xaa), 0x18, A::Vram, 16, true, 1, &c) == K::CompressionRefused);   // MCP77
  CHECK(nvmf_choose_kind(nv50, 0x18, A::Vram, 16, true, 3, &c) == K::CompressionRefused);
  CHECK(!nvmf_kind_compressed(nv50, 0x18) && nvmf_kind_valid(nv50, 0x18));

  // GF100+: the first compressed kind of each table falls back unless VRAM, 64 KiB+ pages and tags.
  struct T { uint16_t chipset; const uint8_t* table; uint32_t size; uint8_t invalid; };
  const T tables[] = {{0xc0, kinds::kGf100, 256, kinds::kGf100Invalid}, {0x117, kinds::kGf100, 256, kinds::kGf100Invalid},
                      {0x124, kinds::kGm200, 256, kinds::kGm200Invalid}, {0x132, kinds::kGm200, 256, kinds::kGm200Invalid},
                      {0x140, kinds::kGm200, 256, kinds::kGm200Invalid}, {0x162, kinds::kTu102, 16, kinds::kTu102Invalid},
                      {0x180, kinds::kTu102, 16, kinds::kTu102Invalid}};
  for (const T& t : tables) {
    const NvMemFifoChip chip = nvmftest::chip(t.chipset);
    uint32_t compressed_kinds = 0;
    for (uint32_t k = 0; k < 256; ++k) {
      const uint8_t kind = static_cast<uint8_t>(k);
      if (k >= t.size || t.table[k] == t.invalid) {
        CHECK(nvmf_choose_kind(chip, kind, A::Vram, 16, true, 0, &c) == K::Invalid && !nvmf_kind_valid(chip, kind));
        continue;
      }
      const uint8_t fallback = t.table[k];
      CHECK(nvmf_choose_kind(chip, kind, A::Vram, 16, true, 0, &c) == K::Ok && c.kind == kind && c.compressed == (fallback != kind));
      CHECK(nvmf_choose_kind(chip, kind, A::Vram, 12, true, 0, &c) == K::Ok && c.kind == fallback && !c.compressed);
      CHECK(nvmf_choose_kind(chip, kind, A::SystemCoherent, 16, true, 0, &c) == K::Ok && c.kind == fallback && !c.compressed);
      CHECK(nvmf_choose_kind(chip, kind, A::Vram, 21, false, 0, &c) == K::Ok && c.kind == fallback && !c.compressed);
      CHECK(nvmf_kind_compressed(chip, kind) == (fallback != kind));
      compressed_kinds += fallback != kind;
    }
    CHECK(compressed_kinds > 0);
    CHECK(nvmf_choose_kind(chip, 0, A::Vram, 16, true, 1, &c) == K::CompressionRefused);   // the NV50 mode field does not exist here
  }
  CHECK(nvmf_choose_kind(nvmftest::chip(0x162), 0x08, A::Vram, 12, true, 0, &c) == K::Ok && c.kind == 0x06);   // Tables: 0x08 -> 0x06
  CHECK(nvmf_choose_kind(nvmftest::chip(0x40), 0, A::Vram, 12, true, 0, &c) == K::Invalid);   // no MMU
}

void comptaglines() {
  const NvMemFifoChip fermi = nvmftest::chip(0xc0), gm200 = nvmftest::chip(0x124), gp100 = nvmftest::chip(0x130);
  CHECK(nvmf_comptagline(fermi, 128 * KiB, 10, 256 * KiB, 0).value() == 12);
  CHECK(nvmf_comptagline(fermi, 64 * KiB, 10, 128 * KiB, 0).value() == 12);      // 64 KiB big pages before GM20x: one line per page
  CHECK(!nvmf_comptagline(fermi, 4 * KiB, 10, 0, 0).has_value());
  CHECK(!nvmf_comptagline(fermi, 128 * KiB, (1u << 17) - 1, 128 * KiB, 0).has_value());
  // GM20x 64 KiB pages: the line of the 128 KiB unit, field bit 16 (PTE bit 60) from physical bit 16.
  CHECK(nvmf_comptagline(gm200, 64 * KiB, 10, 0, 0x100000).value() == 10);
  CHECK(nvmf_comptagline(gm200, 64 * KiB, 10, 64 * KiB, 0x110000).value() == (10u | (1u << 16)));
  CHECK(nvmf_comptagline(gm200, 64 * KiB, 10, 192 * KiB, 0x130000).value() == (11u | (1u << 16)));
  CHECK(!nvmf_comptagline(gm200, 64 * KiB, 0xffff, 128 * KiB, 0).has_value());
  CHECK(nvmf_comptagline(gm200, 128 * KiB, 10, 256 * KiB, 0).value() == 12);
  NvMemFifoPte p;                    // the line lands at PTE bit 44, its top bit at 60
  p.valid = true;
  p.comptag = nvmf_comptagline(gm200, 64 * KiB, 10, 64 * KiB, 0x110000).value();
  uint64_t e = 0;
  CHECK(nvmf_encode_pte(gm200, p, &e) && ((e >> 60) & 1) == 1 && ((e >> 44) & 0xffff) == 10);
  CHECK(nvmf_comptagline(gp100, 0, 1, 3 * 64 * KiB, 0).value() == 4);
  CHECK(!nvmf_comptagline(gp100, 0, (1u << 18) - 1, 64 * KiB, 0).has_value());
  CHECK(nvmf_comptagline(nvmftest::chip(0x50), 0, 5, 128 * KiB, 0, 2).value() == 9);   // 2 pages x mode 2
  CHECK(!nvmf_comptagline(nvmftest::chip(0x50), 0, 5, 128 * KiB, 0, 0).has_value());
  CHECK(!nvmf_comptagline(nvmftest::chip(0x180), 0, 5, 0, 0).has_value());   // VER3 has no tag field
}

}  // namespace

int main() {
  nv50_pte();
  nv50_pde();
  gf100_pte();
  gf100_pde();
  ver2_pte();
  ver2_pde();
  ver3_pte();
  ver3_pde();
  random_round_trips();
  levels();
  kind_rules();
  comptaglines();
  return nvmftest::report("NvMemFifoPageFormatTest");
}
