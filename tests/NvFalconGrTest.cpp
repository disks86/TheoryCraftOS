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

// FECS and GPCCS (Falcon.md 8.11; checklist items K1 and K2) against tests/FakeNvFalconGr.hpp: the resets by generation, the start with
// external firmware (PIO and ACR-bootstrapped), the start with nouveau's firmware and its csdata lists (with the word layout worked out
// by hand from NVC0Fermi.md 8.2), every FECS method with its success, error, refusal and timeout, and the error decode.
#include <stdio.h>
#include <string.h>
#include <vector>
#include "FakeNvFalconGr.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Falcon/NvFalconGr.hpp"

using namespace hardware::nv_falcon;
using drivertest::FakeNvFalcon;
using drivertest::FakeNvFalconGr;
using drivertest::FakeNvGpu;

static int g_failed;
#define CHECK(cond)                                                    \
  do {                                                                 \
    if (!(cond)) {                                                     \
      printf("FAILED line %d: %s\n", __LINE__, #cond);                 \
      ++g_failed;                                                      \
    }                                                                  \
  } while (0)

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
uint32_t boot0_of(uint32_t chipset) { return chipset << 20; }

bool clean(const FakeNvFalconGr& gr) {
  const auto list = gr.violations();
  for (const auto& v : list) printf("  violation: %s\n", v.c_str());
  return list.empty();
}

std::vector<uint8_t> pattern(size_t n, uint8_t seed) {
  std::vector<uint8_t> out(n);
  for (size_t i = 0; i < n; ++i) out[i] = static_cast<uint8_t>(seed + i * 7);
  return out;
}
ConstByteView view(const std::vector<uint8_t>& v) { return ConstByteView(v.data(), v.size()); }
uint32_t le32(const std::vector<uint8_t>& b, size_t at) {
  return uint32_t{b[at]} | (uint32_t{b[at + 1]} << 8) | (uint32_t{b[at + 2]} << 16) | (uint32_t{b[at + 3]} << 24);
}
std::vector<uint8_t> words(std::initializer_list<uint32_t> list) {
  std::vector<uint8_t> out;
  for (uint32_t w : list)
    for (int i = 0; i < 4; ++i) out.push_back(static_cast<uint8_t>(w >> (8 * i)));
  return out;
}

// A GPU with FECS and GPCCS of `chipset` and the driver objects for them.
struct Rig {
  explicit Rig(uint32_t chipset, FakeNvFalconGr::Firmware firmware, uint32_t dmem = 0x2000)
      : gpu(boot0_of(chipset)),
        model(gpu, firmware, dmem),
        chip(chip_of(chipset)),
        fecs(gpu.bar, gpu.time, config_for(chipset, NvFalconEngine::Fecs)),
        gpccs(gpu.bar, gpu.time, config_for(chipset, NvFalconEngine::Gpccs)),
        gr(fecs, gpccs, chip) {}
  FakeNvGpu gpu;
  FakeNvFalconGr model;
  NvFalconChip chip;
  NvFalcon fecs, gpccs;
  NvFalconGr gr;
};

void test_reset() {
  {  // GF100..TU1xx: 0x409614 = 0x70, 10 us, | 0x700, 10 us, read back
    Rig rig(0x0c0, FakeNvFalconGr::Firmware::External);
    const uint64_t before = rig.gpu.time.now_us();
    CHECK(rig.gr.reset() == NvFalconStatus::Ok);
    const auto w = rig.gpu.bar.writes_to(0x409614);
    CHECK(w.size() == 2 && w[0] == 0x70 && w[1] == 0x770);
    CHECK(rig.gpu.time.now_us() - before >= 20);
    CHECK(rig.gpu.bar.read_count(0x409614) >= 2);   // the read of the RMW and the read back
    CHECK(rig.gpu.bar.writes_to(0x41a610).empty());
  }
  {  // TU102 uses the same sequence
    Rig rig(0x162, FakeNvFalconGr::Firmware::External);
    CHECK(rig.gr.reset() == NvFalconStatus::Ok);
    CHECK(rig.gpu.bar.writes_to(0x41a614).empty());
  }
  {  // GA102+: the FECS pair, then the GPCCS pulse with 1 ms between
    Rig rig(0x172, FakeNvFalconGr::Firmware::External);
    const uint64_t before = rig.gpu.time.now_us();
    CHECK(rig.gr.reset() == NvFalconStatus::Ok);
    CHECK(rig.gpu.bar.wrote_exactly({{0x409614, 0x10}, {0x41a614, 0x20}, {0x409614, 0x110}, {0x41a614, 0xa20}, {0x41a610, 0}, {0x41a610, 1}}));
    CHECK(rig.gpu.time.now_us() - before >= 1020);
    CHECK(rig.gpu.bar.read_count(0x409614) == 1 && rig.gpu.bar.read_count(0x41a614) == 1);
  }
  {  // a dead GPU, a blocked register
    Rig rig(0x0e4, FakeNvFalconGr::Firmware::External);
    rig.gpu.bar.define(0x409614).on_read([](uint64_t) { return 0xffffffffull; });
    CHECK(rig.gr.reset() == NvFalconStatus::DeviceLost);
    Rig ga(0x174, FakeNvFalconGr::Firmware::External);
    ga.gpu.bar.define(0x41a614).on_read([](uint64_t) { return 0xbadf1201ull; });
    CHECK(ga.gr.reset() == NvFalconStatus::PrivBlocked);
    CHECK(ga.gpu.bar.writes_to(0x41a610).empty());   // the GPCCS pulse does not follow a failed FECS reset
  }
  {  // chips where the host must not touch FECS
    Rig ga100(0x170, FakeNvFalconGr::Firmware::External);
    CHECK(ga100.gr.reset() == NvFalconStatus::Unsupported);
    Rig ad(0x192, FakeNvFalconGr::Firmware::External);
    CHECK(ad.gr.reset() == NvFalconStatus::Unsupported);
    CHECK(ga100.gpu.bar.write_count() == 0);
  }
}

void test_start_external() {
  const auto fecs_code = pattern(0x300, 0x11), fecs_data = pattern(0x80, 0x22);
  const auto gpccs_code = pattern(0x1f0, 0x33), gpccs_data = pattern(0x44, 0x44);
  {  // GK104: PIO with unk260 around it
    Rig rig(0x0e4, FakeNvFalconGr::Firmware::External);
    NvFalconGrImages images{view(fecs_code), view(fecs_data), view(gpccs_code), view(gpccs_data)};
    NvFalconGrSizes sizes;
    CHECK(rig.gr.start_external(images, &sizes) == NvFalconStatus::Ok);
    CHECK(sizes.context == 0x2b000 && sizes.zcull == 0x340 && sizes.pm == 0x1200);
    CHECK(rig.model.fecs.dmem(0, 0x80) == fecs_data);
    CHECK(rig.model.fecs.imem(0, 0x300) == fecs_code);
    CHECK(rig.model.fecs.imem_tag(0) == 0 && rig.model.fecs.imem_tag(1) == 1 && rig.model.fecs.imem_tag(2) == 2);
    CHECK(rig.model.gpccs.dmem(0, 0x44) == gpccs_data);
    CHECK(rig.model.gpccs.imem(0, 0x1f0) == gpccs_code);
    CHECK(rig.model.gpccs.imem(0x1f0, 0x10) == std::vector<uint8_t>(0x10, 0));   // the last block padded
    const auto unk = rig.gpu.bar.writes_to(0x260);
    CHECK(unk.size() == 2 && unk[0] == 0 && unk[1] == 1);
    CHECK(rig.gpu.bar.wrote_in_order({{0x260, 0}, {0x4091c4, le32(fecs_data, 0)}, {0x409184, le32(fecs_code, 0)}, {0x41a1c4, le32(gpccs_data, 0)},
                                      {0x41a184, le32(gpccs_code, 0)}, {0x260, 1}, {0x409800, 0}, {0x41a10c, 0}, {0x40910c, 0}, {0x41a100, 2},
                                      {0x409100, 2}}));
    CHECK(rig.model.watchdog() == 0x7fffffff);
    const auto m = rig.model.methods();
    CHECK(m.size() == 4 && m[0] == 0x21 && m[1] == 0x10 && m[2] == 0x16 && m[3] == 0x25);
    CHECK(clean(rig.model));
  }
  {  // GK208: no unk260
    Rig rig(0x106, FakeNvFalconGr::Firmware::External);
    NvFalconGrImages images{view(fecs_code), view(fecs_data), view(gpccs_code), view(gpccs_data)};
    CHECK(rig.gr.start_external(images, nullptr) == NvFalconStatus::Ok);
    CHECK(rig.gpu.bar.writes_to(0x260).empty());
    CHECK(clean(rig.model));
  }
  {  // GM200, both bootstrapped by the ACR: only the start; GPCCS's CPUCTL locked, so it is started through the alias
    Rig rig(0x120, FakeNvFalconGr::Firmware::External);
    rig.model.gpccs.set_alias_locked(true);
    NvFalconGrSizes sizes;
    CHECK(rig.gr.start_external(NvFalconGrImages{}, &sizes) == NvFalconStatus::Ok);
    CHECK(rig.model.gpccs.started_through_alias());
    CHECK(!rig.model.fecs.started_through_alias());
    CHECK(rig.gpu.bar.writes_to(0x260).empty() && rig.gpu.bar.writes_to(0x409184).empty());
    CHECK(sizes.context == 0x2b000);
    CHECK(clean(rig.model));
  }
  {  // GM20B: FECS from the ACR, GPCCS by PIO
    Rig rig(0x12b, FakeNvFalconGr::Firmware::External);
    NvFalconGrImages images{{}, {}, view(gpccs_code), view(gpccs_data)};
    CHECK(rig.gr.start_external(images, nullptr) == NvFalconStatus::Ok);
    CHECK(rig.model.gpccs.imem(0, 0x1f0) == gpccs_code);
    CHECK(rig.gpu.bar.writes_to(0x409184).empty());
    CHECK(clean(rig.model));
  }
  {  // data without code
    Rig rig(0x0e4, FakeNvFalconGr::Firmware::External);
    CHECK(rig.gr.start_external(NvFalconGrImages{{}, view(fecs_data), {}, {}}, nullptr) == NvFalconStatus::BadArgument);
    CHECK(rig.gpu.bar.write_count() == 0);
  }
  {  // an image larger than IMEM: unk260 is restored, nothing is started
    Rig rig(0x0e4, FakeNvFalconGr::Firmware::External);
    const auto huge = pattern(0x9000, 1);
    CHECK(rig.gr.start_external(NvFalconGrImages{view(huge), view(fecs_data), {}, {}}, nullptr) == NvFalconStatus::OutOfRange);
    const auto unk = rig.gpu.bar.writes_to(0x260);
    CHECK(unk.size() == 2 && unk[1] == 1);
    CHECK(!rig.model.fecs_started());
  }
  {  // the firmware never reports the start: 2 s
    Rig rig(0x0e4, FakeNvFalconGr::Firmware::External);
    rig.model.never_starts = true;
    const uint64_t before = rig.gpu.time.now_us();
    CHECK(rig.gr.start_external(NvFalconGrImages{}, nullptr) == NvFalconStatus::Timeout);
    CHECK(rig.gpu.time.now_us() - before >= kGrStartTimeoutUs);
    CHECK(rig.model.methods().empty());
  }
  {  // GA100: the host leaves GR to GSP-RM
    Rig rig(0x170, FakeNvFalconGr::Firmware::External);
    CHECK(rig.gr.start_external(NvFalconGrImages{}, nullptr) == NvFalconStatus::Unsupported);
  }
}

void test_csdata_and_builtin() {
  const auto fecs_code = pattern(0x200, 0x51), gpccs_code = pattern(0x100, 0x61);
  // The firmware's tables: FECS hub list at 0x200; GPCCS gpc/tpc/ppc lists chained from 0x300 (every slot starts equal).
  const auto fecs_data = words({0x200, 0x200, 0, 0});
  const auto gpccs_data = words({0x300, 0x300, 0x300, 0x300});
  // hub: a run of 3, then 40 consecutive registers (a run of 32 and one of 8), two registers 8 apart (two runs of 1), and two rows that
  // continue each other (one run of 2).
  const NvFalconCsdataRow hub[] = {{0x400000, 3, 4}, {0x400100, 40, 4}, {0x400400, 2, 8}, {0x400500, 1, 0}, {0x400504, 1, 0}};
  const NvFalconCsdataRow gpc0[] = {{0x418000, 2, 4}};
  const NvFalconCsdataRow gpc1[] = {{0x418880, 1, 0}};
  const NvFalconCsdataRow tpc[] = {{0x419800, 4, 4}, {0x419a00, 1, 0}};
  const NvFalconCsdataRow ppc[] = {{0x41be00, 1, 0}};
  const NvFalconCsdataList lists[] = {{NvFalconCsdataKind::Hub, ArrayView<const NvFalconCsdataRow>(hub, 5)},
                                      {NvFalconCsdataKind::Gpc, ArrayView<const NvFalconCsdataRow>(gpc0, 1)},
                                      {NvFalconCsdataKind::Gpc, ArrayView<const NvFalconCsdataRow>(gpc1, 1)},
                                      {NvFalconCsdataKind::Tpc, ArrayView<const NvFalconCsdataRow>(tpc, 2)},
                                      {NvFalconCsdataKind::Ppc, ArrayView<const NvFalconCsdataRow>(ppc, 1)}};
  {
    Rig rig(0x0c0, FakeNvFalconGr::Firmware::Builtin);
    rig.model.context_size = 0x4321;
    NvFalconGrImages images{view(fecs_code), view(fecs_data), view(gpccs_code), view(gpccs_data)};
    uint32_t size = 0;
    CHECK(rig.gr.start_builtin(images, ArrayView<const NvFalconCsdataList>(lists, 5), &size) == NvFalconStatus::Ok);
    CHECK(size == 0x4321);
    // FECS: six words at 0x200, end pointer 0x218 at slot 4.
    CHECK(rig.model.fecs.dmem(0x200, 24) == words({(2u << 26) | 0x400000, (31u << 26) | 0x400100, (7u << 26) | 0x400180, 0x400400, 0x400408,
                                                    (1u << 26) | 0x400500}));
    CHECK(rig.model.fecs.dmem(0, 8) == words({0x200, 0x218}));
    // GPCCS: gpc_0 at 0x300 (1 word), gpc_1 after it at 0x304, tpc at 0x308 (2 words), ppc at 0x310.
    CHECK(rig.model.gpccs.dmem(0x300, 20) == words({(1u << 26) | 0x000, 0x880, (3u << 26) | 0x000, 0x200, 0x000}));
    CHECK(rig.model.gpccs.dmem(0, 16) == words({0x300, 0x308, 0x310, 0x314}));
    // The start: unk260 around the uploads, then DMACTL = 0 and CPUCTL = 2 written directly.
    CHECK(rig.gpu.bar.wrote_in_order({{0x260, 0}, {0x260, 1}, {0x4091c0, 0x02000000}, {0x40910c, 0}, {0x409100, 2}}));
    CHECK(rig.gpu.bar.writes_to(0x41a100).empty());
    CHECK(clean(rig.model));
  }
  {  // GM107 (no unk260), the firmware does not answer
    Rig rig(0x117, FakeNvFalconGr::Firmware::Builtin);
    rig.model.never_starts = true;
    NvFalconGrImages images{view(fecs_code), view(fecs_data), view(gpccs_code), view(gpccs_data)};
    uint32_t size = 7;
    CHECK(rig.gr.start_builtin(images, ArrayView<const NvFalconCsdataList>(lists, 1), &size) == NvFalconStatus::Timeout);
    CHECK(size == 7);
    CHECK(rig.gpu.bar.writes_to(0x260).empty());
  }
  {  // a secure-boot chip, a missing image
    Rig gm200(0x120, FakeNvFalconGr::Firmware::Builtin);
    NvFalconGrImages images{view(fecs_code), view(fecs_data), view(gpccs_code), view(gpccs_data)};
    CHECK(gm200.gr.start_builtin(images, {}, nullptr) == NvFalconStatus::Unsupported);
    Rig rig(0x0e4, FakeNvFalconGr::Firmware::Builtin);
    NvFalconGrImages partial{view(fecs_code), view(fecs_data), view(gpccs_code), {}};
    CHECK(rig.gr.start_builtin(partial, {}, nullptr) == NvFalconStatus::BadArgument);
    CHECK(rig.gpu.bar.write_count() == 0);
  }
  {  // lists that cannot be encoded write nothing
    Rig rig(0x0e4, FakeNvFalconGr::Firmware::Builtin);
    rig.model.gpccs.fill_dmem(0, words({0x300, 0x300, 0x300, 0x300}));
    const NvFalconCsdataRow below[] = {{0x418000, 1, 0}, {0x400000, 1, 0}};
    CHECK(rig.gr.upload_csdata({NvFalconCsdataKind::Gpc, ArrayView<const NvFalconCsdataRow>(below, 2)}) == NvFalconStatus::BadArgument);
    const NvFalconCsdataRow far[] = {{0x418000 + (1u << 26), 1, 0}};
    CHECK(rig.gr.upload_csdata({NvFalconCsdataKind::Gpc, ArrayView<const NvFalconCsdataRow>(far, 1)}) == NvFalconStatus::BadArgument);
    const NvFalconCsdataRow wraps[] = {{0xfffffff0u, 8, 4}};
    CHECK(rig.gr.upload_csdata({NvFalconCsdataKind::Hub, ArrayView<const NvFalconCsdataRow>(wraps, 1)}) == NvFalconStatus::BadArgument);
    const NvFalconCsdataRow empty[] = {{0x418000, 0, 4}};
    CHECK(rig.gr.upload_csdata({NvFalconCsdataKind::Gpc, ArrayView<const NvFalconCsdataRow>(empty, 1)}) == NvFalconStatus::BadArgument);
    CHECK(rig.gr.upload_csdata({NvFalconCsdataKind::Gpc, {}}) == NvFalconStatus::BadArgument);
    CHECK(rig.gpu.bar.writes_to(0x41a1c4).empty() && rig.gpu.bar.writes_to(0x4091c4).empty());
  }
  {  // a list that does not fit after the table's end, and a table that holds no word address
    Rig rig(0x0e4, FakeNvFalconGr::Firmware::Builtin, 0x400);
    rig.model.gpccs.fill_dmem(0, words({0x3f8, 0x3f8, 0, 0}));
    const NvFalconCsdataRow three[] = {{0x418000, 3, 8}};
    CHECK(rig.gr.upload_csdata({NvFalconCsdataKind::Gpc, ArrayView<const NvFalconCsdataRow>(three, 1)}) == NvFalconStatus::OutOfRange);
    CHECK(rig.gpu.bar.writes_to(0x41a1c4).empty());
    const NvFalconCsdataRow two[] = {{0x418000, 2, 8}};
    CHECK(rig.gr.upload_csdata({NvFalconCsdataKind::Gpc, ArrayView<const NvFalconCsdataRow>(two, 1)}) == NvFalconStatus::Ok);
    CHECK(rig.model.gpccs.dmem(0x3f8, 8) == words({0, 8}));
    CHECK(rig.model.gpccs.dmem(4, 4) == words({0x400}));
    rig.model.fecs.fill_dmem(0, words({0x202, 0}));
    CHECK(rig.gr.upload_csdata({NvFalconCsdataKind::Hub, ArrayView<const NvFalconCsdataRow>(hub, 1)}) == NvFalconStatus::BadImage);
  }
  CHECK(nv_falcon_csdata_target(NvFalconCsdataKind::Ppc).slot == 8 && nv_falcon_csdata_target(NvFalconCsdataKind::Ppc).base == 0x41be00);
  CHECK(nv_falcon_csdata_target(NvFalconCsdataKind::Hub).falcon == NvFalconEngine::Fecs);
}

// A started GK104 with external firmware and its method log cleared.
struct Started : Rig {
  Started() : Rig(0x0e4, FakeNvFalconGr::Firmware::External) {
    if (gr.start_external(NvFalconGrImages{}, nullptr) != NvFalconStatus::Ok) printf("  start failed\n");
    gpu.bar.clear_log();
    model.clear_methods();
  }
};

void test_methods() {
  {
    Started s;
    s.gpu.bar.poke(0x409800, 0x31);   // stale completion bits: the method clears bits 5:4 first
    CHECK(s.gr.bind_pointer(0x80012345) == NvFalconStatus::Ok);
    CHECK(s.model.bound() == 0x80012345);
    CHECK(s.gpu.bar.wrote_exactly({{0x409840, 0x30}, {0x409500, 0x80012345}, {0x409504, 3}}));
    s.model.answer = FakeNvFalconGr::Answer::Error;
    CHECK(s.gr.bind_pointer(0x80000001) == NvFalconStatus::FirmwareError);
    CHECK(clean(s.model));
  }
  {
    Started s;
    CHECK(s.gr.halt_pipeline() == NvFalconStatus::Ok);
    CHECK(s.gpu.bar.wrote_exactly({{0x409804, 0xffffffff}, {0x409800, 0}, {0x409500, 0xffffffff}, {0x409504, 4}}));
    s.model.answer = FakeNvFalconGr::Answer::Error;
    CHECK(s.gr.halt_pipeline() == NvFalconStatus::FirmwareError);
    CHECK(s.gr.stop_context_switching() == NvFalconStatus::Ok);
    CHECK(s.gr.start_context_switching() == NvFalconStatus::Ok);
    const auto m = s.model.methods();
    CHECK(m.size() == 4 && m[2] == 0x38 && m[3] == 0x39);
    s.model.answer = FakeNvFalconGr::Answer::Silent;
    const uint64_t before = s.gpu.time.now_us();
    CHECK(s.gr.stop_context_switching() == NvFalconStatus::Timeout);
    CHECK(s.gpu.time.now_us() - before >= kGrMethodTimeoutUs);
    CHECK(clean(s.model));
  }
  {
    Started s;
    s.gpu.bar.poke(0x409800, 0x3);
    CHECK(s.gr.wfi_golden_save(0x80000abc) == NvFalconStatus::Ok);
    CHECK(s.gpu.bar.wrote_exactly({{0x409840, 0x3}, {0x409500, 0x80000abc}, {0x409504, 9}}));
    s.model.answer = FakeNvFalconGr::Answer::Error;
    CHECK(s.gr.wfi_golden_save(0x80000abc) == NvFalconStatus::FirmwareError);
    CHECK(clean(s.model));
  }
  {
    Started s;
    uint32_t v = 0;
    CHECK(s.gr.query_context_size(&v) == NvFalconStatus::Ok && v == 0x2b000);
    CHECK(s.gr.query_zcull_size(&v) == NvFalconStatus::Ok && v == 0x340);
    CHECK(s.gr.query_pm_size(&v) == NvFalconStatus::Ok && v == 0x1200);
    CHECK(s.gr.query_register_list_size(&v) == NvFalconStatus::Ok && v == 0x800);
    const auto a = s.model.arguments();
    CHECK(a.size() == 4 && a[0] == 0 && a[3] == 1);
    s.gr.set_watchdog(0x1234);
    CHECK(s.model.watchdog() == 0x1234);
    CHECK(clean(s.model));
  }
  {
    Started s;
    CHECK(s.gr.bind_register_list(0x80000777) == NvFalconStatus::Ok);
    CHECK(s.model.reglist_instance() == 0x80000777);
    CHECK(s.gr.set_register_list_address(0x12345600) == NvFalconStatus::Ok);
    CHECK(s.model.reglist_address() == 0x123456);
    CHECK(s.gpu.bar.wrote_in_order({{0x409810, 0x123456}, {0x409800, 0}, {0x409500, 1}, {0x409504, 0x32}}));
    CHECK(s.gr.set_register_list_address(0x12345680) == NvFalconStatus::BadArgument);
    CHECK(s.gr.set_register_list_address(uint64_t{1} << 40) == NvFalconStatus::BadArgument);
    s.model.answer = FakeNvFalconGr::Answer::Error;
    CHECK(s.gr.bind_register_list(1) == NvFalconStatus::FirmwareError);
    CHECK(clean(s.model));
  }
  {  // a method FECS refuses ends at once with its error instead of after 2 s
    Started s;
    s.model.answer = FakeNvFalconGr::Answer::Refuse;
    const uint64_t before = s.gpu.time.now_us();
    uint32_t v = 0;
    CHECK(s.gr.query_context_size(&v) == NvFalconStatus::FirmwareError);
    CHECK(s.gpu.time.now_us() - before < 1000);
    NvFalconFecsError error;
    CHECK(s.gr.read_error(&error, true) == NvFalconStatus::Ok);
    CHECK(error.firmware_error && error.code == 1 && !error.has_method);
    CHECK(strcmp(nv_falcon_fecs_error_name(error.code), "BAD_COMMAND") == 0);
    CHECK(s.gpu.bar.peek(0x409c18) == 0);
  }
  {  // a dead GPU
    Started s;
    s.gpu.bar.define(0x409800).on_read([](uint64_t) { return 0xffffffffull; });
    s.gpu.bar.define(0x409804).on_read([](uint64_t) { return 0xffffffffull; });
    uint32_t v = 0;
    CHECK(s.gr.query_pm_size(&v) == NvFalconStatus::DeviceLost);
    CHECK(s.gr.halt_pipeline() == NvFalconStatus::DeviceLost);
  }
  {
    Started s;
    s.gpu.bar.poke(0x409b00, 0x80004321);
    CHECK(s.gr.current_instance() == 0x80004321);
  }
}

void test_errors() {
  Started s;
  s.gpu.bar.poke(0x409c18, 0x00080101);   // error, watchdog and an unrelated bit
  s.gpu.bar.poke(0x409814, 3);
  s.gpu.bar.poke(0x409808, 0x9097);
  s.gpu.bar.poke(0x40980c, (5u << 16) | 0x1a34 | 0x3);
  s.gpu.bar.poke(0x409810, 0xdeadbeef);
  NvFalconFecsError error;
  CHECK(s.gr.read_error(&error, false) == NvFalconStatus::Ok);
  CHECK(error.firmware_error && error.watchdog && error.code == 3 && error.has_method);
  CHECK(error.class_id == 0x9097 && error.subchannel == 5 && error.method == 0x1a34 && error.data == 0xdeadbeef);
  CHECK(strcmp(nv_falcon_fecs_error_name(3), "BAD_FWMTHD") == 0 && strcmp(nv_falcon_fecs_error_name(9), "unknown") == 0);
  CHECK(s.gpu.bar.writes_to(0x409c20).empty());
  CHECK(s.gr.read_error(&error, true) == NvFalconStatus::Ok);
  const auto ack = s.gpu.bar.writes_to(0x409c20);
  CHECK(ack.size() == 1 && ack[0] == 0x00080001);
  CHECK(s.gpu.bar.peek(0x409c18) == 0x100);
  // Only the watchdog: no code is read.
  s.gpu.bar.poke(0x409c18, 0x80000);
  CHECK(s.gr.read_error(&error, true) == NvFalconStatus::Ok);
  CHECK(!error.firmware_error && error.watchdog && error.code == 0);
  s.gpu.bar.poke(0x409c18, 0xffffffff);
  CHECK(s.gr.read_error(&error, true) == NvFalconStatus::DeviceLost);
}

}  // namespace

int main() {
  setvbuf(stdout, nullptr, _IONBF, 0);
  test_reset();
  test_start_external();
  test_csdata_and_builtin();
  test_methods();
  test_errors();
  if (g_failed) {
    printf("NvFalconGrTest: %d failed\n", g_failed);
    return 1;
  }
  printf("NvFalconGrTest: all passed\n");
  return 0;
}
