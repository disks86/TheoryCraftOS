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

// The FECS/GPCCS start of the Maxwell/Pascal unit against section 7.10 "Start" and 8.1 of docs/Hardware/Nvidia/MaxwellPascal.md, on the
// Falcon unit's FECS/GPCCS model (tests/FakeNvFalconGr.hpp, read only): GM107 with the nouveau-format files and the csdata of the GrInit
// companion (each list's DMEM words checked against an encoder written here from 7.10 steps 1-3), GM204/GP104 after the ACR (no PIO, sizes,
// watchdog, the CPUCTL alias), GM20B with GPCCS by PIO, the file names, and the failures (no ACR, images the chip does not load, a
// missing file, a firmware that never starts).
#include <vector>
#include "FakeNvFalconGr.hpp"
#include "FakeNvMaxwellCheck.hpp"
#include "Hardware/Driver/FirmwareSource.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Falcon/NvFalconChip.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellGrStart.hpp"

using namespace hardware::nv_maxwell;
using namespace hardware::nv_falcon;
using drivertest::FakeNvFalconGr;
using drivertest::FakeNvGpu;
using hardware::driver::MemoryFirmwareSource;
using Image = MemoryFirmwareSource::Image;

namespace {

NvFalconChip chip_of(uint32_t chipset) {
  NvFalconChip chip;
  (void)nv_falcon_chip(chipset, &chip);
  return chip;
}
NvFalconConfig config_for(uint32_t chipset, NvFalconEngine engine) {
  NvFalconConfig config;
  if (nv_falcon_config(chip_of(chipset), engine, {}, &config) != NvFalconStatus::Ok) return NvFalconConfig{};
  return config;
}

std::vector<uint8_t> pattern(size_t n, uint8_t seed) {
  std::vector<uint8_t> out(n);
  for (size_t i = 0; i < n; ++i) out[i] = static_cast<uint8_t>(seed + i * 5);
  return out;
}
ConstByteView view(const std::vector<uint8_t>& v) { return ConstByteView(v.data(), v.size()); }
uint32_t le32(const std::vector<uint8_t>& b, size_t at) {
  return uint32_t{b[at]} | (uint32_t{b[at + 1]} << 8) | (uint32_t{b[at + 2]} << 16) | (uint32_t{b[at + 3]} << 24);
}

struct Rig {
  Rig(uint16_t chipset, FakeNvFalconGr::Firmware firmware)
      : gpu(nvmaxtest::boot0(chipset)),
        model(gpu, firmware, 0x4000),
        c(nvmaxtest::chip(chipset)),
        fecs(gpu.bar, gpu.time, config_for(chipset, NvFalconEngine::Fecs)),
        gpccs(gpu.bar, gpu.time, config_for(chipset, NvFalconEngine::Gpccs)),
        gr(fecs, gpccs, chip_of(chipset)),
        images(gpu.arena) {}
  FakeNvGpu gpu;
  FakeNvFalconGr model;
  NvMaxwellChip c;
  NvFalcon fecs, gpccs;
  NvFalconGr gr;
  NvMaxwellGrFirmwareImages images;
};

bool clean(const FakeNvFalconGr& gr) {
  const auto list = gr.violations();
  for (const auto& v : list) printf("  violation: %s\n", v.c_str());
  return list.empty();
}

// 7.10 csdata steps 2: every register of the lists (count registers, pitch apart) as offsets from `base`, consecutive offsets (4 apart)
// grouped up to 32 per word ((n - 1) << 26 | first).
std::vector<uint32_t> encode(std::initializer_list<ArrayView<const NvMaxwellGrListEntry>> lists, uint32_t base) {
  std::vector<uint32_t> words;
  uint32_t first = 0, n = 0;
  for (ArrayView<const NvMaxwellGrListEntry> list : lists) {
    for (const NvMaxwellGrListEntry& e : list) {
      for (uint32_t i = 0; i < e.count; ++i) {
        const uint32_t offset = e.address + i * uint32_t{e.stride} - base;
        if (n != 0 && offset == first + 4 * n && n < 32) {
          ++n;
          continue;
        }
        if (n != 0) words.push_back((n - 1) << 26 | first);
        first = offset;
        n = 1;
      }
    }
  }
  if (n != 0) words.push_back((n - 1) << 26 | first);
  return words;
}

std::vector<uint32_t> dmem_words(FakeNvFalconGr& m, bool fecs, uint32_t from, uint32_t to) {
  std::vector<uint32_t> out;
  if (to < from) return out;
  const std::vector<uint8_t> bytes = fecs ? m.fecs.dmem(from, to - from) : m.gpccs.dmem(from, to - from);
  for (size_t at = 0; at + 4 <= bytes.size(); at += 4) out.push_back(le32(bytes, at));
  return out;
}

using Entries = ArrayView<const NvMaxwellGrListEntry>;

void test_csdata_lists() {
  CHECK_EQ(kNvMaxwellGm107Csdata.view().size(), 5u);
  CHECK(kNvMaxwellGm107Csdata.lists[0].kind == NvFalconCsdataKind::Hub);
  CHECK(kNvMaxwellGm107Csdata.lists[1].kind == NvFalconCsdataKind::Gpc && kNvMaxwellGm107Csdata.lists[2].kind == NvFalconCsdataKind::Gpc);
  CHECK(kNvMaxwellGm107Csdata.lists[3].kind == NvFalconCsdataKind::Tpc && kNvMaxwellGm107Csdata.lists[4].kind == NvFalconCsdataKind::Ppc);
  CHECK_EQ(kNvMaxwellGm107Csdata.lists[0].rows.size(), sizeof(kNvMaxwellGm107CtxHub) / sizeof(kNvMaxwellGm107CtxHub[0]));
  CHECK_EQ(kNvMaxwellGm107Csdata.lists[3].rows.size(), sizeof(kNvMaxwellGm107CtxTpc) / sizeof(kNvMaxwellGm107CtxTpc[0]));
  uint64_t registers = 0;
  for (const NvFalconCsdataRow& row : kNvMaxwellGm107Csdata.lists[0].rows) registers += row.count;
  CHECK_EQ(registers, uint64_t{kNvMaxwellGm107CtxHubWrites});
  CHECK_EQ(kNvMaxwellGm107Csdata.ppc[0].address, kNvMaxwellGm107CtxPpc[0].address);
  CHECK_EQ(kNvMaxwellGm107Csdata.ppc[0].pitch, uint32_t{kNvMaxwellGm107CtxPpc[0].stride});
}

void test_nouveau_gm107() {
  // The data images begin with the csdata table, as nouveau's firmware data does: FECS {start, end} = 0x200, GPCCS slots 0, 4, 8 and the
  // end = 0x300 (an empty list ends where the next one starts).
  auto fd = pattern(0x100, 0x22), gd = pattern(0x80, 0x44);
  const auto fc = pattern(0x400, 0x11), gc = pattern(0x300, 0x33);
  for (uint32_t i = 0; i < 8; ++i) fd[i] = static_cast<uint8_t>(i % 4 == 1 ? 0x02 : 0);
  for (uint32_t i = 0; i < 16; ++i) gd[i] = static_cast<uint8_t>(i % 4 == 1 ? 0x03 : 0);
  const Image files[] = {{StringView("nouveau/nv117_fuc409c"), view(fc)}, {StringView("nouveau/nv117_fuc409d"), view(fd)},
                         {StringView("nouveau/nv117_fuc41ac"), view(gc)}, {StringView("nouveau/nv117_fuc41ad"), view(gd)}};
  MemoryFirmwareSource source{ArrayView<const Image>(files)};
  Rig rig(0x117, FakeNvFalconGr::Firmware::Builtin);
  rig.model.context_size = 0x5a000;
  CHECK(nvmaxwell_gr_read_firmware(rig.c, &source, rig.images) == NvMaxwellStatus::Ok);
  CHECK_EQ(rig.images.fecs_code.size(), 0x400u);
  CHECK_EQ(rig.images.gpccs_data.size(), 0x80u);
  NvMaxwellGrStartReport report;
  CHECK(nvmaxwell_gr_start(rig.c, rig.gr, rig.images, false, &report) == NvMaxwellStatus::Ok);
  if (report.falcon != NvFalconStatus::Ok) printf("  falcon: %s\n", nv_falcon_status_name(report.falcon));
  CHECK(report.firmware == NvMaxwellCtxswFirmware::Nouveau);
  CHECK_EQ(report.context_size, 0x5a000u);
  CHECK(rig.model.fecs.imem(0, 0x400) == fc);
  // The csdata: FECS slot 0 (start, end); GPCCS slots 0 (gpc_0 then gpc_1), 4 (tpc), 8 (ppc), then the end.
  const std::vector<uint32_t> fecs_ptr = dmem_words(rig.model, true, 0, 8);
  CHECK(fecs_ptr.size() == 2);
  if (fecs_ptr.size() == 2) {
    CHECK(dmem_words(rig.model, true, fecs_ptr[0], fecs_ptr[1]) == encode({Entries(kNvMaxwellGm107CtxHub)}, 0));
  }
  const std::vector<uint32_t> g = dmem_words(rig.model, false, 0, 16);
  CHECK(g.size() == 4);
  if (g.size() == 4) {
    CHECK(dmem_words(rig.model, false, g[0], g[1]) ==
          encode({Entries(kNvMaxwellGm107CtxGpc0), Entries(kNvMaxwellGm107CtxGpc1)}, 0x418000));
    CHECK(dmem_words(rig.model, false, g[1], g[2]) == encode({Entries(kNvMaxwellGm107CtxTpc)}, 0x419800));
    CHECK(dmem_words(rig.model, false, g[2], g[3]) == encode({Entries(kNvMaxwellGm107CtxPpc)}, 0x41be00));
  }
  CHECK(rig.gpu.bar.wrote_in_order({{0x40910c, 0}, {0x409100, 2}}));
  CHECK(rig.gpu.bar.writes_to(0x41a100).empty());   // FECS starts GPCCS itself
  CHECK(clean(rig.model));

  // A missing file empties every buffer; no source.
  const Image three[] = {files[0], files[1], files[2]};
  MemoryFirmwareSource partial{ArrayView<const Image>(three)};
  CHECK(nvmaxwell_gr_read_firmware(rig.c, &partial, rig.images) == NvMaxwellStatus::NoFirmware);
  CHECK(rig.images.fecs_code.size() == 0 && rig.images.gpccs_code.size() == 0);
  CHECK(nvmaxwell_gr_read_firmware(rig.c, nullptr, rig.images) == NvMaxwellStatus::NoFirmware);
  // Starting without the images.
  Rig bare(0x118, FakeNvFalconGr::Firmware::Builtin);
  CHECK(nvmaxwell_gr_start(bare.c, bare.gr, bare.images, false, &report) == NvMaxwellStatus::BadArgument);
  CHECK(bare.gpu.bar.write_count() == 0);
  // GM108's names.
  const Image gm108[] = {{StringView("nouveau/nv118_fuc409c"), view(fc)}, {StringView("nouveau/nv118_fuc409d"), view(fd)},
                         {StringView("nouveau/nv118_fuc41ac"), view(gc)}, {StringView("nouveau/nv118_fuc41ad"), view(gd)}};
  MemoryFirmwareSource gm108_source{ArrayView<const Image>(gm108)};
  CHECK(nvmaxwell_gr_read_firmware(bare.c, &gm108_source, bare.images) == NvMaxwellStatus::Ok);
  CHECK(nvmaxwell_gr_read_firmware(bare.c, &source, bare.images) == NvMaxwellStatus::NoFirmware);   // GM107's files are not GM108's
  // The firmware never answers.
  Rig silent(0x117, FakeNvFalconGr::Firmware::Builtin);
  silent.model.never_starts = true;
  CHECK(nvmaxwell_gr_read_firmware(silent.c, &source, silent.images) == NvMaxwellStatus::Ok);
  CHECK(nvmaxwell_gr_start(silent.c, silent.gr, silent.images, false, &report) == NvMaxwellStatus::Timeout);
}

void test_nvidia() {
  {
    // GP104: everything through the ACR; GPCCS's CPUCTL locked, so the alias.
    Rig rig(0x134, FakeNvFalconGr::Firmware::External);
    rig.model.gpccs.set_alias_locked(true);
    CHECK(nvmaxwell_gr_read_firmware(rig.c, nullptr, rig.images) == NvMaxwellStatus::Ok);   // nothing to read
    NvMaxwellGrStartReport report;
    CHECK(nvmaxwell_gr_start(rig.c, rig.gr, rig.images, false, &report) == NvMaxwellStatus::BadArgument);   // the ACR has not run
    CHECK(rig.gpu.bar.write_count() == 0);
    CHECK(nvmaxwell_gr_start(rig.c, rig.gr, rig.images, true, &report) == NvMaxwellStatus::Ok);
    CHECK(report.firmware == NvMaxwellCtxswFirmware::Nvidia);
    CHECK_EQ(report.sizes.context, 0x2b000u);
    CHECK_EQ(report.sizes.zcull, 0x340u);
    CHECK_EQ(report.sizes.pm, 0x1200u);
    CHECK_EQ(report.context_size, 0x2b000u);
    CHECK_EQ(rig.model.watchdog(), 0x7fffffffu);
    CHECK(rig.model.gpccs.started_through_alias());
    CHECK(clean(rig.model));
  }
  {
    // GM204: images given where the ACR loads them.
    Rig rig(0x124, FakeNvFalconGr::Firmware::External);
    const auto code = pattern(0x100, 1);
    CHECK(rig.images.gpccs_code.append(view(code)) && rig.images.gpccs_data.append(view(code)));
    NvMaxwellGrStartReport report;
    CHECK(nvmaxwell_gr_start(rig.c, rig.gr, rig.images, true, &report) == NvMaxwellStatus::BadArgument);
    rig.images.gpccs_code.clear();
    rig.images.gpccs_data.clear();
    CHECK(rig.images.fecs_data.append(view(code)));
    CHECK(nvmaxwell_gr_start(rig.c, rig.gr, rig.images, true, &report) == NvMaxwellStatus::BadArgument);
    CHECK(rig.gpu.bar.write_count() == 0);
  }
  {
    // GM20B: GPCCS by PIO from nvidia/gm20b/gr/gpccs_inst.bin and gpccs_data.bin.
    const auto gc = pattern(0x1f0, 0x33), gd = pattern(0x44, 0x44);
    const Image files[] = {{StringView("nvidia/gm20b/gr/gpccs_inst.bin"), view(gc)}, {StringView("nvidia/gm20b/gr/gpccs_data.bin"), view(gd)}};
    MemoryFirmwareSource source{ArrayView<const Image>(files)};
    Rig rig(0x12b, FakeNvFalconGr::Firmware::External);
    CHECK(nvmaxwell_gr_read_firmware(rig.c, &source, rig.images) == NvMaxwellStatus::Ok);
    NvMaxwellGrStartReport report;
    CHECK(nvmaxwell_gr_start(rig.c, rig.gr, rig.images, true, &report) == NvMaxwellStatus::Ok);
    CHECK(rig.model.gpccs.imem(0, 0x1f0) == gc);
    CHECK(rig.model.gpccs.dmem(0, 0x44) == gd);
    CHECK(clean(rig.model));
    // Without the GPCCS images.
    Rig bare(0x12b, FakeNvFalconGr::Firmware::External);
    CHECK(nvmaxwell_gr_start(bare.c, bare.gr, bare.images, true, &report) == NvMaxwellStatus::BadArgument);
    const Image one[] = {files[0]};
    MemoryFirmwareSource partial{ArrayView<const Image>(one)};
    CHECK(nvmaxwell_gr_read_firmware(bare.c, &partial, bare.images) == NvMaxwellStatus::NoFirmware);
    CHECK(bare.images.gpccs_code.size() == 0);
  }
  {
    // The firmware never starts; a context size of 0.
    Rig rig(0x134, FakeNvFalconGr::Firmware::External);
    rig.model.never_starts = true;
    NvMaxwellGrStartReport report;
    CHECK(nvmaxwell_gr_start(rig.c, rig.gr, rig.images, true, &report) == NvMaxwellStatus::Timeout);
    Rig zero(0x134, FakeNvFalconGr::Firmware::External);
    zero.model.context_size = 0;
    const NvMaxwellStatus s = nvmaxwell_gr_start(zero.c, zero.gr, zero.images, true, &report);
    CHECK(s == NvMaxwellStatus::FirmwareError || s == NvMaxwellStatus::Timeout);
    CHECK(nvmaxwell_gr_start(zero.c, zero.gr, zero.images, true, nullptr) == NvMaxwellStatus::BadArgument);
  }
}

void test_acr_split() {
  CHECK(!nvmaxwell_acr_boots_fecs(nvmaxtest::chip(0x117)));
  CHECK(nvmaxwell_acr_boots_fecs(nvmaxtest::chip(0x12b)) && !nvmaxwell_acr_boots_gpccs(nvmaxtest::chip(0x12b)));
  for (uint16_t c : {0x120, 0x124, 0x126, 0x130, 0x132, 0x134, 0x136, 0x137, 0x138, 0x13b})
    CHECK(nvmaxwell_acr_boots_fecs(nvmaxtest::chip(c)) && nvmaxwell_acr_boots_gpccs(nvmaxtest::chip(c)));
  CHECK(nvmaxwell_ctxsw_firmware(nvmaxtest::chip(0x118)) == NvMaxwellCtxswFirmware::Nouveau);
  CHECK(nvmaxwell_ctxsw_firmware(nvmaxtest::chip(0x120)) == NvMaxwellCtxswFirmware::Nvidia);
}

}  // namespace

int main() {
  test_csdata_lists();
  test_nouveau_gm107();
  test_nvidia();
  test_acr_split();
  return nvmaxtest::report("NvMaxwellGrStartTest");
}
