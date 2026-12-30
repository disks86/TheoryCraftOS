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


// The PGRAPH stage of the device (docs/Hardware/Nvidia/MaxwellPascal.md 7 step 8: 7.8 topology, 7.9 PGRAPH init, 7.10 FECS/GPCCS start
// and golden context, 11.2 buffers, 14.2 interrupts, 15 the kept golden image and the ZBC reload) on the board model with its GR registers
// and the Falcon unit's FECS/GPCCS model (FakeNvMaxwellBoard::model_gr) and a BIT image in the PROM window (install_vbios): a GM107 with
// nouveau's firmware files runs PGRAPH end to end (init, csdata, the 0x409100 start, the mailbox bind with the coherent system-memory
// instance word, the save, the image kept); a second device lent the same kept state (a resume) keeps the image and reloads the ZBC
// tables, and generates again when FECS reports another size; a PGRAPH interrupt is serviced; boards that cannot run PGRAPH (no GR
// files, no VBIOS image, no ACR files on GP104) run without it and say why; a refused bind, a FECS that never starts and memory running
// out at every allocation fail the start with everything given back. A GP104 with linux-firmware's files and the board's ACR falcons
// (FakeNvMaxwellAcr) runs PGRAPH end to end on NVIDIA's firmware: the ACR load, SEC2's BOOTSTRAP_FALCON for FECS then GPCCS (7.10 "Start"
// step 1), the register lists of 8.1, the FECS method interface (sizes, watchdog, context pointer bind and golden save), the image kept.
#include <stdio.h>
#include <string>
#include <vector>
#include "FakeNvMaxwellAcr.hpp"
#include "FakeNvMaxwellBoard.hpp"
#include "FakeNvMaxwellFirmware.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellDevice.hpp"

using namespace hardware;
using namespace hardware::nv_maxwell;
using hardware::driver::MemoryFirmwareSource;
using nvmtest::FakeNvMaxwellAcr;
using nvmtest::FakeNvMaxwellBoard;
using Image = MemoryFirmwareSource::Image;

namespace {

constexpr uint16_t kGm107Device = 0x1380;   // GeForce GTX 750 Ti
constexpr uint32_t kContextSize = 0x6000;

bool starts(const char* a, const char* prefix) { return std::string(a).rfind(prefix, 0) == 0; }

NvMaxwellDeviceConfig config_for(FakeNvMaxwellBoard& b, uint16_t device, NvMaxwellPgraphKept* kept = nullptr, bool resumed = false) {
  NvMaxwellDeviceConfig c;
  c.allocator = &b.arena;
  c.bar0 = &b.bar0;
  c.time = &b.time;
  c.firmware = &b.firmware;
  c.pci_device = device;
  c.subsystem_vendor = 0x1043;
  c.subsystem_device = 0x8517;
  c.bar1_bytes = nvmtest::kBoardBar1Bytes;
  c.bar2_bytes = nvmtest::kBoardBar2Bytes;
  c.kept = kept;
  c.resumed = resumed;
  return c;
}

std::vector<uint8_t> pattern(size_t n, uint8_t seed) {
  std::vector<uint8_t> out(n);
  for (size_t i = 0; i < n; ++i) out[i] = static_cast<uint8_t>(seed + i * 5);
  return out;
}
ConstByteView view(const std::vector<uint8_t>& v) { return ConstByteView(v.data(), v.size()); }

// nouveau's four GM107 files (8.1). The data images begin with the csdata table, as nouveau's firmware data does: FECS slot 0, GPCCS
// slots 0, 4 and 8 (7.10).
struct NouveauFiles {
  NouveauFiles() : fc(pattern(0x400, 0x11)), fd(pattern(0x100, 0x22)), gc(pattern(0x300, 0x33)), gd(pattern(0x80, 0x44)) {
    for (uint32_t i = 0; i < 8; ++i) fd[i] = static_cast<uint8_t>(i % 4 == 1 ? 0x02 : 0);
    for (uint32_t i = 0; i < 16; ++i) gd[i] = static_cast<uint8_t>(i % 4 == 1 ? 0x03 : 0);
    images[0] = {StringView("nouveau/nv117_fuc409c"), view(fc)};
    images[1] = {StringView("nouveau/nv117_fuc409d"), view(fd)};
    images[2] = {StringView("nouveau/nv117_fuc41ac"), view(gc)};
    images[3] = {StringView("nouveau/nv117_fuc41ad"), view(gd)};
  }
  void use(FakeNvMaxwellBoard& b, uint32_t count = 4) { b.firmware = MemoryFirmwareSource{ArrayView<const Image>(images, count)}; }
  std::vector<uint8_t> fc, fd, gc, gd;
  Image images[4];
};

// A GM107 board that can run PGRAPH.
void prepare(FakeNvMaxwellBoard& b, NouveauFiles& files, uint32_t context_size = kContextSize) {
  b.model_gr(context_size);
  b.install_vbios();
  files.use(b);
}

bool clean(const FakeNvMaxwellBoard& b) {
  bool ok = true;
  for (const std::string& v : b.bar0.violations()) {
    printf("  bar0 violation: %s\n", v.c_str());
    ok = false;
  }
  if (b.gr) {
    for (const std::string& v : b.gr->violations()) {
      printf("  gr violation: %s\n", v.c_str());
      ok = false;
    }
  }
  return ok;
}

size_t position(const FakeNvMaxwellBoard& b, uint64_t offset, uint64_t value) {
  const auto w = b.bar0.writes();
  for (size_t i = 0; i < w.size(); ++i)
    if (w[i].offset == offset && w[i].value == value) return i;
  return SIZE_MAX;
}

void test_gm107_end_to_end() {
  FakeNvMaxwellBoard b(0x117, kGm107Device);
  NouveauFiles files;
  prepare(b, files);
  {
    NvMaxwellDevice d(config_for(b, kGm107Device));
    CHECK(d.start() == NvMaxwellStatus::Ok);
    if (!d.running() || !d.pgraph().running()) printf("  status: %s (%s)\n", d.status(), d.gr_missing());
    CHECK(d.running() && d.pgraph().running());
    CHECK(starts(d.status(), "running (FB, MMU and BARs, PFIFO, CE, PGRAPH"));
    CHECK(d.gr_missing()[0] == '\0');
    // 7.8: the board's topology.
    const NvMaxwellGrTopology& t = d.pgraph().topology();
    CHECK(t.gpc_nr == 2 && t.tpc_total == 5 && t.tpc_nr[0] == 3 && t.tpc_nr[1] == 2);
    // 7.9 in order: FIFO access stopped, ..., 0x400500 = 0x00010001, FECS exceptions for nouveau's firmware on GM107 (step 14), then
    // the start of 7.10 (0x40910c = 0, 0x409100 = 2) after the init.
    const size_t stop_fifo = position(b, 0x400500, 0), on = position(b, 0x400500, 0x00010001), exceptions = position(b, 0x409c24, 0x000e0001);
    const size_t dmactl = position(b, 0x40910c, 0), go = position(b, 0x409100, 2);
    CHECK(stop_fifo != SIZE_MAX && on != SIZE_MAX && exceptions != SIZE_MAX && go != SIZE_MAX);
    CHECK(stop_fifo < on && on < exceptions && exceptions < dmactl && dmactl < go);
    CHECK(b.gr->fecs.imem(0, 0x400) == files.fc);
    CHECK(d.pgraph().report().start.context_size == kContextSize);
    // 7.10 golden: the FE power and FECS reset after the start, then the mailbox bind with the instance word of a coherent system-memory
    // block (0x80000000 | 2 << 28 | address >> 12), then the save.
    const uint64_t instance = d.pgraph().report().instance_bus;
    CHECK(instance != 0 && (instance & 0xfff) == 0);
    const uint32_t word = 0x80000000u | 0x20000000u | static_cast<uint32_t>(instance >> 12);
    CHECK_EQ(b.mailbox_word, word);
    CHECK(b.mailbox_commands == 1 && b.saves == 1);
    CHECK(position(b, 0x404170, 0x12) > go);
    CHECK(d.pgraph().report().golden.bound && d.pgraph().report().golden.saved);
    // The instance words of the context pointer are cleared after the save (7.10 step 6), the image kept.
    CHECK(d.kept().golden.size() == kContextSize && d.kept().context_size == kContextSize && d.kept().golden_runs == 1);
    CHECK(!d.pgraph().report().golden_kept);
    // 11.2: the three buffers and the context buffer in the GR space, in order and aligned.
    const NvMaxwellPgraphReport& r = d.pgraph().report();
    CHECK(r.sizes.page_pool == 0x8000 && r.sizes.bundle == 0x3000);
    CHECK(r.buffers.page_pool >= kNvMaxwellGrFirstVa && r.buffers.page_pool < r.buffers.bundle && r.buffers.bundle < r.buffers.attrib);
    CHECK((r.buffers.attrib & 0xfff) == 0 && r.context_va > r.buffers.attrib);
    // 11.5 / 7.9 step 23: the defaults went into the kept manager.
    CHECK(d.kept().zbc.has_value() && d.kept().zbc.value().used(NvMaxwellZbcKind::Color) == 4);
    // GR's PTOP bit (12) in the stall tree.
    CHECK(d.gr_interrupt() == 0x1000u);
    CHECK((b.bar0.peek(0x000640) & 0x1000u) != 0);

    // 14.2: a NOTIFY interrupt is serviced (acknowledged, 0x400500 re-enabled last).
    b.bar0.clear_log();
    b.bar0.poke(0x400100, 0x1);
    b.pend(0x1000);
    CHECK(d.service() == NvMaxwellStatus::Ok);
    b.bar0.poke(0x000100, 0);
    CHECK(d.counters().gr_events == 1 && d.counters().gr_unknown == 0);
    CHECK((d.last_gr().handled & 0x1) != 0);
    const auto writes = b.bar0.writes();
    CHECK(!writes.empty());
    CHECK(clean(b));
  }
  CHECK(b.untouched());
}

// GP104 (7.9, 7.10 with NVIDIA's firmware after the ACR, 8.8 BOOTSTRAP_FALCON, 11.2).
void test_gp104_end_to_end() {
  FakeNvMaxwellBoard b(0x134, 0x1b80);
  b.model_gr(kContextSize);
  FakeNvMaxwellAcr acr(b);
  nvmfw::FirmwareSet fw("gp104", true, false, true, true, true);
  fw.add_gr_lists("gp104", 0xc197);
  b.firmware = *fw.source;
  {
    NvMaxwellDevice d(config_for(b, 0x1b80));
    const NvMaxwellStatus s = d.start();
    if (s != NvMaxwellStatus::Ok || !d.pgraph().running()) printf("  gp104: %s (%s) (%s)\n", nvmaxwell_status_name(s), d.status(), d.gr_missing());
    CHECK(s == NvMaxwellStatus::Ok);
    CHECK(d.running() && d.pgraph().running());
    CHECK(d.acr_state() == NvMaxwellAcrState::Loaded);
    CHECK(d.pgraph().report().acr_booted);
    // 8.8: BOOTSTRAP_FALCON for FECS, then GPCCS, with no flags (8.8 step 3).
    CHECK_EQ(acr.bootstraps.size(), 2u);
    if (acr.bootstraps.size() == 2) {
      const auto id = [](const std::vector<uint8_t>& c) { return uint32_t{c[12]} | uint32_t{c[13]} << 8 | uint32_t{c[14]} << 16 | uint32_t{c[15]} << 24; };
      CHECK_EQ(id(acr.bootstraps[0]), nvmfw::kLsfFecs);
      CHECK_EQ(id(acr.bootstraps[1]), nvmfw::kLsfGpccs);
    }
    // The register lists of 8.1 went out: sw_nonctx's register (7.9 step 4) and sw_ctx's (7.10 golden step 4.1).
    CHECK(position(b, 0x404000, 0xc0000000u) != SIZE_MAX);
    CHECK(position(b, 0x405830, 0x00000a51u) != SIZE_MAX);
    // 7.10 with NVIDIA's firmware: GPCCS started before FECS, the size queries, the watchdog, the bind (method 3) and the save (9).
    CHECK(b.gr->gpccs_started() && b.gr->fecs_started());
    const std::vector<uint32_t> m = b.gr->methods();
    const auto has = [&m](uint32_t n) {
      for (uint32_t x : m)
        if (x == n) return true;
      return false;
    };
    CHECK(has(0x10) && has(0x21) && has(0x03) && has(0x09));
    CHECK_EQ(b.gr->watchdog(), 0x7fffffffu);
    CHECK_EQ(d.pgraph().report().start.context_size, kContextSize);
    CHECK(d.pgraph().report().golden.bound && d.pgraph().report().golden.saved);
    CHECK(d.kept().golden.size() == kContextSize && d.kept().golden_runs == 1);
    // The main image's magic (11.2 word 0xfc) that the firmware's save left in the context buffer was copied with the image.
    CHECK_EQ(b.golden_images, 1u);
    const ConstByteView golden = d.kept().golden.view();
    CHECK(golden.size() > 0x100 && (uint32_t{golden[0xfc]} | uint32_t{golden[0xfd]} << 8 | uint32_t{golden[0xfe]} << 16 |
                                    uint32_t{golden[0xff]} << 24) == 0x600dc0deu);
    // GR's PTOP bit (12) and SEC2's (15) in the stall tree (Pascal EN_SET).
    CHECK(d.gr_interrupt() == 0x1000u);
    d.stop();
    CHECK(d.last_acr_unload() == NvMaxwellStatus::Ok);
  }
  CHECK(clean(b));
  for (const std::string& v : b.golden_violations) printf("  golden violation: %s\n", v.c_str());
  CHECK(b.golden_violations.empty());
  for (const std::string& v : acr.violations()) printf("  acr violation: %s\n", v.c_str());
  CHECK(acr.violations().empty());
  CHECK(b.untouched());
}

// 15: a device that is lent the kept state of an earlier one (what the instance does over suspend / resume) keeps the golden image (no
// second generation, no mailbox command) and reloads the ZBC tables; another context size makes the image useless, so it is generated
// again. (The forced devinit of a resume needs a VBIOS init table, which the board's image does not have: the instance-level resume is
// NvMaxwellRegistrationTest's.)
void test_resume_keeps_golden() {
  FakeNvMaxwellBoard b(0x117, kGm107Device);
  NouveauFiles files;
  prepare(b, files);
  NvMaxwellPgraphKept kept(b.arena);
  {
    NvMaxwellDevice d(config_for(b, kGm107Device, &kept));
    CHECK(d.start() == NvMaxwellStatus::Ok && d.pgraph().running());
    // User space added a colour (17 item 5): the manager remembers it.
    uint32_t index = 0;
    NvMaxwellZbcColor colour;
    colour.format = 0x28;
    for (uint32_t i = 0; i < 4; ++i) colour.ds[i] = colour.l2[i] = 0x3f000000u + i;
    CHECK(kept.zbc.value().add_color(b.bar0, colour, &index) == NvMaxwellStatus::Ok);
    CHECK(index == 5);
    d.stop();
  }
  CHECK(kept.golden_runs == 1 && kept.golden.size() == kContextSize);
  b.mailbox_commands = 0;
  b.bar0.clear_log();
  {
    NvMaxwellDevice d(config_for(b, kGm107Device, &kept));
    CHECK(d.start() == NvMaxwellStatus::Ok && d.pgraph().running());
    if (!d.pgraph().running()) printf("  resume: %s (%s)\n", d.status(), d.gr_missing());
    CHECK(d.pgraph().report().golden_kept);
    CHECK(kept.golden_runs == 1 && b.mailbox_commands == 0);
    // The ZBC reload of 7.9 step 23: entry 5 written again through the Maxwell port (0x405820 = 5, 0x405824 = 4).
    CHECK(position(b, 0x405820, 5) != SIZE_MAX);
    CHECK(!d.pgraph().report().init.zbc_defaults_added);
  }
  // FECS now reports another size: the kept image does not fit and is generated again.
  b.gr->context_size = 2 * kContextSize;
  {
    NvMaxwellDevice d(config_for(b, kGm107Device, &kept));
    CHECK(d.start() == NvMaxwellStatus::Ok && d.pgraph().running());
    CHECK(!d.pgraph().report().golden_kept);
    CHECK(kept.golden_runs == 2 && kept.golden.size() == 2 * kContextSize && b.mailbox_commands == 1);
  }
  CHECK(clean(b));
}

// Boards that cannot run PGRAPH: the device runs without it, says why and wrote nothing to PGRAPH.
void test_skipped() {
  {
    FakeNvMaxwellBoard b(0x117, kGm107Device);
    NouveauFiles files;
    prepare(b, files);
    files.use(b, 3);   // nouveau/nv117_fuc41ad missing
    NvMaxwellDevice d(config_for(b, kGm107Device));
    CHECK(d.start() == NvMaxwellStatus::Ok && d.running() && !d.pgraph().running());
    CHECK(starts(d.gr_missing(), "missing GR firmware"));
    CHECK(starts(d.status(), "running without PGRAPH: missing GR firmware"));
    CHECK(b.bar0.writes_to(0x400500).empty() && b.bar0.writes_to(0x409100).empty());
    CHECK(d.gr_interrupt() == 0 && (b.bar0.peek(0x000640) & 0x1000u) == 0);
    CHECK(d.kept().golden.size() == 0);
  }
  {
    FakeNvMaxwellBoard b(0x117, kGm107Device);
    NouveauFiles files;
    b.model_gr();
    files.use(b);   // no VBIOS image: 7.9 steps 6 and 11 cannot run
    NvMaxwellDevice d(config_for(b, kGm107Device));
    CHECK(d.start() == NvMaxwellStatus::Ok && !d.pgraph().running());
    CHECK(starts(d.gr_missing(), "no VBIOS image"));
    CHECK(b.bar0.writes_to(0x400500).empty());
  }
  {
    // GP104 without linux-firmware's files: no ACR, so nothing can boot FECS.
    FakeNvMaxwellBoard b(0x134, 0x1b80);
    b.model_gr();
    NvMaxwellDevice d(config_for(b, 0x1b80));
    CHECK(d.start() == NvMaxwellStatus::Ok && !d.pgraph().running());
    CHECK(starts(d.gr_missing(), "no ACR: missing nvidia/gp104/"));
    if (!starts(d.gr_missing(), "no ACR")) printf("  gp104: %s\n", d.gr_missing());
    CHECK(b.bar0.writes_to(0x400500).empty());
  }
}

// Failures inside PGRAPH fail the start with everything undone.
void test_failures() {
  {
    // nouveau's firmware does not load the generation channel: the bind's poll times out (7.10 step 3).
    FakeNvMaxwellBoard b(0x117, kGm107Device);
    NouveauFiles files;
    prepare(b, files);
    b.refuse_load = true;
    {
      NvMaxwellDevice d(config_for(b, kGm107Device));
      CHECK(d.start() == NvMaxwellStatus::Timeout);
      CHECK(starts(d.status(), "PGRAPH: "));
      CHECK(!d.running() && d.stage() == NvMaxwellStage::None);
      CHECK(d.kept().golden.size() == 0);
    }
    CHECK(b.untouched());
  }
  {
    // FECS never reports its start (7.10 nouveau start: 0x409800 bit 31).
    FakeNvMaxwellBoard b(0x117, kGm107Device);
    NouveauFiles files;
    prepare(b, files);
    b.gr->never_starts = true;
    {
      NvMaxwellDevice d(config_for(b, kGm107Device));
      CHECK(d.start() == NvMaxwellStatus::Timeout);
      CHECK(starts(d.status(), "PGRAPH: "));
      CHECK(position(b, 0x404170, 0x12) == SIZE_MAX);   // no golden context after a failed start
    }
    CHECK(b.untouched());
  }
  {
    // The save never completes: the start fails, 0x404154 is restored and nothing is kept.
    FakeNvMaxwellBoard b(0x117, kGm107Device);
    NouveauFiles files;
    prepare(b, files);
    b.refuse_save = true;
    {
      NvMaxwellDevice d(config_for(b, kGm107Device));
      CHECK(d.start() == NvMaxwellStatus::Timeout);
      CHECK(d.kept().golden.size() == 0 && d.kept().golden_runs == 0);
      // 0x404154 holds what the generation saved (the PGRAPH init's list set it), not the 0 of the generation.
      const auto idle = b.bar0.writes_to(0x404154);
      CHECK(idle.size() >= 2 && idle.back() == d.pgraph().report().golden.idle_timeout);
    }
    CHECK(b.untouched());
  }
}

// DriverArchitecture 7.3: memory running out at every allocation of a GM107 start with PGRAPH; the start either succeeds (an allocation
// whose failure is soft) or fails with OutOfMemory, and everything is given back.
void test_out_of_memory() {
  uint32_t failed = 0;
  bool done = false;
  for (uint32_t n = 0; n < 2000 && !done; ++n) {
    FakeNvMaxwellBoard b(0x117, kGm107Device);
    NouveauFiles files;
    prepare(b, files);
    {
      NvMaxwellDevice d(config_for(b, kGm107Device));
      b.arena.fail_after(n);
      const NvMaxwellStatus s = d.start();
      b.arena.clear_failures();
      if (s == NvMaxwellStatus::Ok && d.pgraph().running()) {
        done = true;
      } else if (s != NvMaxwellStatus::Ok) {
        ++failed;
        if (s != NvMaxwellStatus::OutOfMemory) printf("  allocation %u: %s (%s)\n", n, nvmaxwell_status_name(s), d.status());
        CHECK(s == NvMaxwellStatus::OutOfMemory);
      } else if (!starts(d.gr_missing(), "missing GR firmware")) {
        // A file buffer that could not grow reads as a missing file (R4): the only soft way to run without PGRAPH here.
        printf("  allocation %u: running without PGRAPH: %s\n", n, d.gr_missing());
        CHECK(false);
      }
    }
    if (!b.untouched()) printf("  allocation %u: board not left as it was\n", n);
    CHECK(b.untouched());
  }
  CHECK(done);
  CHECK(failed > 10);
}

}  // namespace

int main() {
  test_gm107_end_to_end();
  test_gp104_end_to_end();
  test_resume_keeps_golden();
  test_skipped();
  test_failures();
  test_out_of_memory();
  return nvmaxtest::report("NvMaxwellDeviceGrTest");
}
