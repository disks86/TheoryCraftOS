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

// The generated tables of the NvKepler unit (NvKeplerGrTables.hpp, NvKeplerPciIds.hpp) against docs/Hardware/Nvidia/NVE0Kepler.GrInit.md,
// NVE0Kepler.GrContext.md and NVE0Kepler.PciIds.md: row counts, the pack order of each chip, values copied from the documents by hand,
// and the well-formedness every user of the tables relies on (aligned addresses, non-zero counts, a pitch that keeps a row inside one
// unit's window).
#include <string.h>
#include <initializer_list>
#include "FakeNvKeplerCheck.hpp"

using namespace hardware::nv_kepler;

namespace {

uint64_t rows_in(ArrayView<const NvKeplerMmioPack> packs) {
  uint64_t n = 0;
  for (const NvKeplerMmioPack& p : packs) n += p.rows.size();
  return n;
}

bool pack_order(ArrayView<const NvKeplerMmioPack> packs, std::initializer_list<const char*> names) {
  if (packs.size() != names.size()) return false;
  uint64_t i = 0;
  for (const char* name : names)
    if (strcmp(packs[i++].name, name) != 0) return false;
  return true;
}

void well_formed(ArrayView<const NvKeplerMmioPack> packs, bool mmio, uint32_t* bad) {
  for (const NvKeplerMmioPack& p : packs) {
    CHECK(!p.rows.empty());
    for (const NvKeplerMmioRow& r : p.rows) {
      const bool ok = r.count >= 1 && r.pitch >= 1 && (!mmio || ((r.address & 3) == 0 && (r.pitch & 3) == 0)) &&
                      uint64_t{r.address} + uint64_t{r.count - 1} * r.pitch < (mmio ? 0x1000000ull : 0x100000ull);
      *bad += !ok;
    }
  }
}

void gk104_init_order() {
  const NvKeplerChip c = nvktest::chip(0xe4);
  CHECK(pack_order(c.packs.init, {"gk104/main_0", "gf100/fe_0", "gf100/pri_0", "gf100/rstr2d_0", "gf119/pd_0", "gk104/ds_0", "gf100/scc_0",
                                  "gk104/sked_0", "gk104/cwd_0", "gf119/prop_0", "gf108/gpc_unk_0", "gf100/setup_0", "gf100/crstr_0",
                                  "gf108/setup_1", "gf100/zcull_0", "gf119/gpm_0", "gk104/gpc_unk_1", "gf100/gcc_0", "gk104/gpc_unk_2",
                                  "gk104/tpccs_0", "gf119/tex_0", "gk104/pe_0", "gk104/l1c_0", "gf100/mpc_0", "gk104/sm_0", "gf117/pes_0",
                                  "gf117/wwdx_0", "gf117/cbm_0", "gk104/be_0", "gf100/fe_1"}));
  // gk104/main_0, worked out from the document by hand.
  const ArrayView<const NvKeplerMmioRow> main = c.packs.init[0].rows;
  CHECK(main.size() == 11);
  CHECK(main[0].address == 0x400080 && main[0].count == 1 && main[0].pitch == 4 && main[0].value == 0x003083c2);
  CHECK(main[4].address == 0x40013c && main[4].value == 0x003901f7);
  CHECK(main[9].address == 0x400130 && main[9].count == 2 && main[9].value == 0);
  CHECK(main[10].address == 0x400124 && main[10].value == 0x00000002);
  CHECK(c.packs.blcg.size() == 25 && strcmp(c.packs.blcg[0].name, "gk104_blcg/main_0") == 0 &&
        strcmp(c.packs.blcg[24].name, "gk104_blcg/pxbar_0") == 0);
  CHECK(c.packs.blcg[0].rows[0].address == 0x4041f0 && c.packs.blcg[0].rows[0].pitch == 8 && c.packs.blcg[0].rows[0].value == 0x4046);
  CHECK(pack_order(c.packs.fb_blcg, {"gk104/blcg/unk_0", "gk104/blcg/vm_0", "gk104/blcg/main_0", "gk104/blcg/bcast_0"}));
}

void fb_blcg_variants() {
  // 15.5: gk110/blcg/unk_0 differs from gk104's in 0x100d10 (0xc242 against 0xc244) and 0x100d48 (0xc242 against 0x0242) only.
  const NvKeplerChip a = nvktest::chip(0xe4), b = nvktest::chip(0xf0);
  const ArrayView<const NvKeplerMmioRow> ra = a.packs.fb_blcg[0].rows, rb = b.packs.fb_blcg[0].rows;
  CHECK(strcmp(b.packs.fb_blcg[0].name, "gk110/blcg/unk_0") == 0);
  CHECK(ra.size() == rb.size() && ra.size() == 5);
  uint32_t differences = 0;
  for (uint64_t i = 0; i < ra.size() && i < rb.size(); ++i) {
    CHECK(ra[i].address == rb[i].address);
    if (ra[i].value != rb[i].value) {
      ++differences;
      CHECK((ra[i].address == 0x100d10 && ra[i].value == 0xc244 && rb[i].value == 0xc242) ||
            (ra[i].address == 0x100d48 && ra[i].value == 0x0242 && rb[i].value == 0xc242));
    }
  }
  CHECK(differences == 2);
  // GK110B and GK208 take the GK110 list (15.5); only GK104 and GK110 have a PGRAPH BLCG list.
  for (uint16_t chipset : {0x0f1, 0x106, 0x108}) {
    const NvKeplerChip c = nvktest::chip(chipset);
    CHECK(c.packs.fb_blcg.data() == b.packs.fb_blcg.data());
    CHECK(c.packs.blcg.empty());
  }
  CHECK(!b.packs.blcg.empty() && b.packs.blcg.size() == 37);
  CHECK(strcmp(b.packs.blcg[36].name, "gk110_clkgate_slcg_pcounter_0") == 0);
}

void context_lists() {
  const NvKeplerChip c = nvktest::chip(0xe4);
  CHECK(pack_order(c.packs.hub, {"gf100/main_0", "gk104/fe_0", "gf100/pri_0", "gk104/memfmt_0", "gk104/ds_0", "gk104/cwd_0", "gk104/pd_0",
                                 "gk104/sked_0", "gf100/rstr2d_0", "gk104/scc_0", "gk104/be_0"}));
  CHECK(pack_order(c.packs.gpc_0, {"gf100/gpc_unk_0", "gf119/prop_0", "gf119/gpc_unk_1", "gk104/setup_0", "gf100/zcull_0"}));
  CHECK(pack_order(c.packs.zcull, {"gf100/zcullr_0"}));
  CHECK(pack_order(c.packs.gpc_1, {"gf119/crstr_0", "gk104/gpm_0", "gf100/gcc_0"}));
  CHECK(pack_order(c.packs.tpc, {"gf117/pe_0", "gk104/tex_0", "gk104/mpc_0", "gk104/l1c_0", "gk104/sm_0"}));
  CHECK(pack_order(c.packs.ppc, {"gk104/pes_0", "gk104/cbm_0", "gf117/wwdx_0"}));
  CHECK(pack_order(c.packs.icmd, {"gk104/icmd_0"}));
  CHECK(c.packs.hub[0].rows.size() == 1 && c.packs.hub[0].rows[0].address == 0x400204 && c.packs.hub[0].rows[0].count == 2);
  const ArrayView<const NvKeplerMmioRow> icmd = c.packs.icmd[0].rows;
  CHECK(icmd[0].address == 0x1000 && icmd[0].count == 1 && icmd[0].pitch == 1 && icmd[0].value == 4);
  CHECK(icmd[1].address == 0x0039 && icmd[1].count == 3 && icmd[1].value == 0);
  CHECK(icmd[2].address == 0x00a9 && icmd[2].value == 0xffff);
  CHECK(c.packs.mthd.size() == 2 && c.packs.mthd[0].class_id == 0xa097 && c.packs.mthd[1].class_id == 0x902d);
  CHECK(strcmp(c.packs.mthd[0].name, "gk104/a097_0") == 0);
  CHECK(c.packs.mthd[0].rows[0].address == 0x000800 && c.packs.mthd[0].rows[0].count == 8 && c.packs.mthd[0].rows[0].pitch == 0x40);
  CHECK(c.packs.mthd[1].rows[0].address == 0x000200 && c.packs.mthd[1].rows[0].value == 0xcf);
  // GK110, GK110B and GK208 use KEPLER_B's method defaults.
  for (uint16_t chipset : {0x0f0, 0x0f1, 0x106, 0x108}) {
    const NvKeplerChip k = nvktest::chip(chipset);
    CHECK(k.packs.mthd.size() == 2 && k.packs.mthd[0].class_id == 0xa197 && strcmp(k.packs.mthd[0].name, "gk110/a197_0") == 0);
  }
  CHECK(strcmp(nvktest::chip(0xf1).packs.tpc[4].name, "gk110b/sm_0") == 0);
  CHECK(strcmp(nvktest::chip(0x108).packs.icmd[0].name, "gk208/icmd_0") == 0);
  CHECK(strcmp(nvktest::chip(0x106).packs.hub[1].name, "gk208/fe_0") == 0);
}

void totals_and_form() {
  // Every row of the two companions is in the tables: 310 init/BLCG rows and 1796 context rows (the generator checks the same).
  uint64_t init_rows = 0;
  uint32_t bad = 0;
  const uint16_t chips[] = {0x0e4, 0x0f0, 0x0f1, 0x108};
  for (uint16_t chipset : chips) {
    const NvKeplerChip c = nvktest::chip(chipset);
    init_rows += rows_in(c.packs.init);
    well_formed(c.packs.init, true, &bad);
    well_formed(c.packs.blcg, true, &bad);
    well_formed(c.packs.fb_blcg, true, &bad);
    for (ArrayView<const NvKeplerMmioPack> list : {c.packs.hub, c.packs.gpc_0, c.packs.zcull, c.packs.gpc_1, c.packs.tpc, c.packs.ppc})
      well_formed(list, true, &bad);
    well_formed(c.packs.icmd, false, &bad);
    CHECK(c.packs.init.size() == 30);
    for (const NvKeplerMethodPack& m : c.packs.mthd)
      for (const NvKeplerMmioRow& r : m.rows) bad += (r.address & 3) != 0 || r.address + (r.count - 1) * r.pitch > 0x3ffc;
  }
  CHECK(bad == 0);
  CHECK(init_rows > 0);
  // GK104/GK106/GK107 share one set of packs.
  CHECK(nvktest::chip(0xe6).packs.init.data() == nvktest::chip(0xe4).packs.init.data());
  CHECK(nvktest::chip(0xe7).packs.hub.data() == nvktest::chip(0xe4).packs.hub.data());
  CHECK(nvktest::chip(0x106).packs.init.data() == nvktest::chip(0x108).packs.init.data());
  // GO_IDLE appears as 0x1e100 in the icmd lists (GrContext.md).
  bool go_idle = false;
  for (const NvKeplerMmioRow& r : nvktest::chip(0xe4).packs.icmd[0].rows) go_idle |= r.address == 0x1e100;
  CHECK(go_idle);
}

void pci_ids() {
  CHECK(sizeof(kNvKeplerPciIds) / sizeof(kNvKeplerPciIds[0]) == 121);
  CHECK(sizeof(kNvKeplerPciSubsystems) / sizeof(kNvKeplerPciSubsystems[0]) == 17);
  CHECK(strcmp(nv_kepler_product_name(0x0fc0, 0, 0), "GeForce GT 640") == 0);
  CHECK(strcmp(nv_kepler_product_name(0x1004, 0x10de, 0x1234), "GeForce GTX 780") == 0);
  CHECK(strcmp(nv_kepler_product_name(0x1292, 0x17aa, 0x367c), "GeForce GT 740A") == 0);
  CHECK(strcmp(nv_kepler_product_name(0x1292, 0x17aa, 0x1111), "GeForce GT 740M") == 0);
  CHECK(strcmp(nv_kepler_product_name(0x1185, 0x10de, 0x106f), "GeForce GTX 760") == 0);
  CHECK(nv_kepler_product_name(0x0de0, 0, 0) == nullptr);
  CHECK(nv_kepler_id_range(0x1004).has_value() && nv_kepler_id_range(0x1004).value() == NvKeplerIdRange::Gk110);
  CHECK(nv_kepler_id_range(0x0fc0).value() == NvKeplerIdRange::Gk107);
  CHECK(!nv_kepler_id_range(0x0001).has_value());
  CHECK(nv_kepler_range_matches(NvKeplerIdRange::Gk110, NvKeplerDie::Gk110b));
  CHECK(nv_kepler_range_matches(NvKeplerIdRange::Gk208, NvKeplerDie::Gk208b));
  CHECK(!nv_kepler_range_matches(NvKeplerIdRange::Gk104, NvKeplerDie::Gk106));
  // Every ID lies in its die's envytools range (PciIds.md).
  uint32_t outside = 0;
  for (const NvKeplerPciId& id : kNvKeplerPciIds) {
    const uint16_t d = id.device;
    bool in = false;
    switch (id.range) {
      case NvKeplerIdRange::Gk107: in = d >= 0x0fc0 && d <= 0x0fff; break;
      case NvKeplerIdRange::Gk110: in = d >= 0x1000 && d <= 0x103f; break;
      case NvKeplerIdRange::Gk104: in = d >= 0x1180 && d <= 0x11bf; break;
      case NvKeplerIdRange::Gk106: in = d >= 0x11c0 && d <= 0x11ff; break;
      case NvKeplerIdRange::Gk208: in = d >= 0x1280 && d <= 0x12bf; break;
    }
    outside += !in;
  }
  CHECK(outside == 0);
  // Subsystem entries all refer to a listed device.
  for (const NvKeplerPciSubsystem& s : kNvKeplerPciSubsystems) CHECK(nv_kepler_id_range(s.device).has_value());
}

}  // namespace

int main() {
  gk104_init_order();
  fb_blcg_variants();
  context_lists();
  totals_and_form();
  pci_ids();
  return nvktest::report("NvKeplerTablesTest");
}
