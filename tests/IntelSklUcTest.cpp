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

// The GuC and HuC of a Gen9 GT (Gen9Skylake/IntelSklUc, docs/Hardware/Intel/Gen9Skylake.md 8 and 15.9, checklist I7) against the GuC
// model of the GuCHuC unit's tests (tests/FakeIntelUcGuc.hpp in its Gen9 form: GDRST bit 5, the boot ROM, DMA, the MMIO transport on
// SOFT_SCRATCH(0..3) with the doorbell 0xC4C8; tests/FakeIntelUcCtGuc.hpp: the CT channel) with the HuC-authentication answer of this file
// (HUC_STATUS2 bit 7). Checks the facts of section 8 as the hardware sees them: the files of the table (with the Coffee Lake and Comet Lake
// rules), the shim, PM-configuration, MISCCPCTL and ARAT values written before the upload (big core and LP), the WOPCM partition of steps 2
// to 5 computed here from the document and compared with the two registers (the 24 KiB LP reserve, the HuC agent bit), the registers taken
// as they are when found locked (step 1), the three upload attempts with the GuC reset between them, the GGTT range of the GuC's objects;
// then what the unit supplies: the engines and their save/restore lists, the golden images, the reset path, suspend and resume, and every
// way the load can fail leaving nothing allocated.
#include <stdint.h>
#include <stdio.h>
#include <atomic>
#include <cstring>
#include <mutex>
#include <string>
#include <vector>
#include "DmaArena.hpp"
#include "FakeDriverTime.hpp"
#include "FakeIntelSklGt.hpp"
#include "FakeIntelUcCtGuc.hpp"
#include "FakeIntelUcGgtt.hpp"
#include "FakeIntelUcGuc.hpp"
#include "FakeIntelUcImages.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklDiagnostics.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklEngines.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklUc.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklWorkarounds.hpp"

using namespace hardware::intel_skl;
using namespace hardware::intel_uc;
using namespace drivertest;
using hardware::driver::MemoryFirmwareSource;
using hardware::intel_mem::MemStatus;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

namespace {

using Message = FakeIntelUcCtGuc::Message;
using Dwords = std::vector<uint32_t>;

// Typed in from Gen9Skylake.md 8 and GuCHuC.md 5.1, 5.4.
constexpr uint32_t kDocShim = 0xC064, kDocShimValue = 0x8607;
constexpr uint32_t kDocPmConfig = 0x13816C, kDocPmConfigLp = 0x138140;
constexpr uint32_t kDocMisccpctl = 0x9424, kDocArat = 0xA178, kDocAratValue = 0x1FF;
constexpr uint32_t kDocWopcmSize = 0xC050, kDocWopcmOffset = 0xC340;
constexpr uint32_t kDocHucStatus2 = 0xD3B0, kDocHucVerified = 1u << 7;
constexpr uint32_t kDocGdrst = 0x941C, kDocGucReset = 1u << 5;
constexpr uint32_t kDocSendInterrupt = 0xC4C8, kDocScratch0 = 0xC180;
constexpr uint64_t kDocGgttTop = 0xFEE00000u;
constexpr uint32_t kKiB = 1024, kMiB = 1024 * 1024;

constexpr uint32_t slices(uint32_t mask) { return mask << 25; }
constexpr uint32_t disabled_subslices(uint32_t mask) { return mask << 20; }
constexpr uint32_t media(uint32_t value) { return value << 18; }

IntelSklTopology topology_of(const IntelSklIdentity& id, uint32_t fuse2) {
  const uint32_t eu[3] = {0, 0, 0};
  IntelSklTopology t;
  CHECK(decode_topology(id, fuse2, eu, &t) == MemStatus::Ok);
  return t;
}

uint32_t fuse_for(const IntelSklIdentity& id) {
  if (id.lp()) return slices(1);
  if (id.gt3_or_gt4()) return slices(3) | disabled_subslices(0x8);
  return slices(1) | disabled_subslices(0x8);
}

// Section 8, WOPCM partition steps 2 and 3, from the document (sizes in bytes).
struct Partition {
  uint32_t base = 0, size = 0;
};
Partition partition_from_document(bool lp, uint32_t huc_bytes) {
  const uint32_t reserve = lp ? 24 * kKiB : 0;
  uint32_t base = ((huc_bytes + 16 * kKiB) + 16 * kKiB - 1) / (16 * kKiB) * (16 * kKiB);
  if (base > kMiB - reserve) base = kMiB - reserve;
  Partition p;
  p.base = base;
  p.size = (kMiB - reserve - base) / (4 * kKiB) * (4 * kKiB);
  return p;
}

struct Files {
  std::vector<std::string> names;
  std::vector<std::vector<uint8_t>> data;
  std::vector<MemoryFirmwareSource::Image> images;
  void add(const char* name, std::vector<uint8_t> bytes) {
    names.emplace_back(name);
    data.push_back(std::move(bytes));
    images.clear();
    for (size_t i = 0; i < data.size(); ++i) images.push_back({StringView(names[i].c_str()), ConstByteView(data[i].data(), data[i].size())});
  }
};

struct Forcewake final : IUcForcewake {
  std::atomic<int> gets{0}, puts{0}, depth{0};
  bool refuse = false;
  bool get_all() override {
    ++gets;
    if (refuse) return false;
    ++depth;
    return true;
  }
  void put_all() override {
    ++puts;
    --depth;
  }
};

struct Host final : IIntelSklUcHost {
  IntelSklIdentity identity;
  std::atomic<int> resets{0}, work{0};
  bool refuse_image = false;
  explicit Host(const IntelSklIdentity& id) : identity(id) {}
  // A recognisable image per engine: byte 0x40 + engine everywhere.
  bool uc_default_image(Engine engine, ByteView out) const override {
    if (refuse_image || out.size() != skl_golden_image_bytes(identity, engine)) return false;
    out.fill(static_cast<uint8_t>(0x40 + static_cast<uint32_t>(engine)));
    return true;
  }
  void uc_reset_wanted() override { ++resets; }
  void uc_work_wanted() override { ++work; }
};

struct Rig {
  FakeDriverTime time;
  FakeIntelUcGuc guc;
  FakeIntelUcGgtt ggtt;
  FakeIntelUcCtGuc model;
  DmaArena arena;
  Forcewake forcewake;
  IntelSklIdentity identity;
  IntelSklTopology topology;
  Host host;
  Files files;
  IntelSklUcOptions options;
  MemoryFirmwareSource source{ArrayView<const MemoryFirmwareSource::Image>()};
  bool no_source = false;
  bool huc_auth_sets_bit = true;
  int failing_boots = 0;   // the first n GuC boots end in an error (the spurious failures of section 8)
  int boots = 0;
  std::mutex mutex;
  std::vector<Dwords> sent, mmio_requests;
  Optional<IntelSklUc> uc;

  Rig(uint16_t id, uint8_t revision, uint32_t extra_fuse = 0)
      : guc(time, /*gen9*/ true), model(guc, ggtt), identity(skl_identity(id, revision)),
        topology(topology_of(identity, fuse_for(identity) | extra_fuse)), host(identity) {
    model.on_message = [this](const Message& m) { return handle(m); };
    model.other_mmio = [this](const Dwords& r) { return other_mmio(r); };
    guc.memory = [this](uint64_t address, uint64_t bytes) -> const uint8_t* { return ggtt.at(address, bytes); };
    // Every GuC reset precedes a boot: decide here whether this boot works.
    std::function<void()> model_reset = guc.on_reset;
    guc.on_reset = [this, model_reset] {
      if (model_reset) model_reset();
      ++boots;
      guc.boot_ukernel = boots <= failing_boots ? 0x20 : 0xF0;   // 0x20: never "ready" (the boot times out)
    };
    options.load = true;
    options.log.crash_bytes = 16 * 1024;
    options.log.event_bytes = 64 * 1024;
    options.log.capture_bytes = 1024 * 1024;
  }
  void add_files(bool huc = true) {
    const SklUcFiles f = skl_uc_files(identity);
    CssSpec guc_spec;
    guc_spec.release = (70u << 16) | (1u << 8) | 1;
    files.add(f.guc, make_css(guc_spec));
    if (huc) {
      CssSpec huc_spec;
      const bool v4 = std::strstr(f.huc, "4.0.0") != nullptr;
      huc_spec.release = (v4 ? 4u : 2u) << 16;
      huc_spec.module_type = 6;
      huc_spec.ucode_dwords = 2048;   // an 8 KiB HuC: base = 32 KiB in the partition
      files.add(f.huc, make_css(huc_spec));
    }
  }
  IntelSklUc& make() {
    source = MemoryFirmwareSource(ArrayView<const MemoryFirmwareSource::Image>(files.images.data(), files.images.size()));
    IntelSklUcResources r;
    r.mmio = &guc.gt;
    r.time = &time;
    r.allocator = &arena;
    r.ggtt = &ggtt;
    r.forcewake = &forcewake;
    r.firmware = no_source ? nullptr : &source;
    return uc.emplace(r, host, identity, topology, options);
  }
  std::vector<Message> handle(const Message& m) {
    {
      std::lock_guard<std::mutex> guard(mutex);
      sent.push_back(m.hxg);
    }
    const uint32_t action = m.hxg[0] & 0xFFFF, type = m.hxg[0] >> 28 & 7;
    if (action == 0x4000 && huc_auth_sets_bit) guc.gt.poke_bits(kDocHucStatus2, kDocHucVerified);   // AUTHENTICATE_HUC
    std::vector<Message> out;
    if (type == 0) out.push_back(FakeIntelUcCtGuc::reply_success(m.fence, 0));
    return out;
  }
  Dwords other_mmio(const Dwords& r) {
    {
      std::lock_guard<std::mutex> guard(mutex);
      mmio_requests.push_back(r);
    }
    if ((r[0] & 0xFFFF) == 0x5507) return Dwords{FakeIntelUcCtGuc::kSuccess};   // CLIENT_SOFT_RESET
    return {FakeIntelUcCtGuc::kFailure | 0x30};
  }
  size_t count(uint16_t action) {
    std::lock_guard<std::mutex> guard(mutex);
    size_t n = 0;
    for (const Dwords& m : sent) n += (m[0] & 0xFFFF) == action;
    return n;
  }
  size_t mmio_count(uint16_t action) {
    std::lock_guard<std::mutex> guard(mutex);
    size_t n = 0;
    for (const Dwords& m : mmio_requests) n += (m[0] & 0xFFFF) == action;
    return n;
  }
  uint32_t copies(uint32_t flag) const {
    uint32_t n = 0;
    for (const FakeIntelUcGuc::Copy& c : guc.copies) n += (c.flags & flag) != 0;
    return n;
  }
  uint32_t guc_resets_written() const {
    uint32_t n = 0;
    for (uint64_t v : guc.gt.writes_to(kDocGdrst)) n += (v & kDocGucReset) != 0;
    return n;
  }
  bool clean() {
    bool ok = true;
    for (const std::string& v : model.violations()) printf("  model: %s\n", v.c_str()), ok = false;
    for (const std::string& v : guc.violations()) printf("  guc: %s\n", v.c_str()), ok = false;
    for (const std::string& v : ggtt.violations()) printf("  ggtt: %s\n", v.c_str()), ok = false;
    if (forcewake.depth != 0) printf("  forcewake still held\n"), ok = false;
    return ok;
  }
};

const UcMmioReg* find(ArrayView<const UcMmioReg> list, uint32_t offset) {
  for (const UcMmioReg& r : list)
    if (r.offset == offset) return &r;
  return nullptr;
}

bool report_failure(IntelSklUc& uc) {
  if (uc.guc()) return true;
  const UcGucFailure& f = uc.failure();
  printf("FAILED: the load stopped at %s (boot error %u, ct %u, ads %u, wopcm %u)\n", uc_guc_step_name(f.step),
         static_cast<unsigned>(f.boot.error), static_cast<unsigned>(f.ct), static_cast<unsigned>(f.ads), static_cast<unsigned>(f.wopcm));
  ++g_failed;
  return false;
}

// --- Section 8 on Skylake GT2: the whole load

void test_skylake_load() {
  Rig rig(0x1912, 0x7);
  rig.add_files();
  IntelSklUc& uc = rig.make();
  CHECK(uc.state() == SklUcState::Off && !uc.huc_authenticated() && uc.huc_user_status() == -95);   // -EOPNOTSUPP before
  const UcPlatform& p = uc.platform();
  CHECK(p.platform == UcPlatformId::Skylake && p.graphics_ip == 900 && p.media_ip == 900 && uc_is_gen9(p) && !uc_is_gen9_lp(p));
  CHECK(p.pci_device == 0x1912 && p.pci_revision == 0x7 && !p.discrete && !p.media_gt && p.has_render && p.compute_engines == 0);
  CHECK(p.graphics_stepping == 0x70);   // revision 7 is H0 (1.2)
  CHECK(uc_huc_auth_scheme(p) == UcHucAuthScheme::Guc);

  CHECK(uc.start() == SklUcState::Running && uc.attempts() == 1);
  if (!report_failure(uc)) return;
  UcGuc& guc = *uc.guc();
  CHECK(guc.phase() == UcGucPhase::Running && guc.loads() == 1);
  CHECK(std::strcmp(guc.guc_firmware().name(), "i915/skl_guc_70.1.1.bin") == 0);
  CHECK(std::strcmp(guc.huc_firmware().name(), "i915/skl_huc_2.0.0.bin") == 0);
  // GDRST bit 5 before each boot (the minimal and the full load), the HuC copied before the GuC in the full load.
  CHECK(rig.guc.resets == 2 && rig.guc_resets_written() == 2 && rig.copies(0x10) == 2 && rig.copies(0x200) == 1);
  // 8: the values before the upload.
  CHECK(guc::kShimControl == kDocShim && guc::kShimControlGen9 == kDocShimValue);
  CHECK(rig.guc.gt.writes_to(kDocShim).size() == 2 && rig.guc.gt.writes_to(kDocShim).back() == kDocShimValue);
  CHECK(guc::kGtPmConfigBigCore == kDocPmConfig && (rig.guc.gt.peek(kDocPmConfig) & 1) == 1 && rig.guc.gt.writes_to(kDocPmConfigLp).empty());
  CHECK(guc::kMisccpctl == kDocMisccpctl && (rig.guc.gt.peek(kDocMisccpctl) & (1u << 4)) != 0);
  CHECK(guc::kAratC6dis == kDocArat && rig.guc.gt.peek(kDocArat) == kDocAratValue);
  // The WOPCM partition of steps 2 and 3, from the document: written once each, locked, the HuC agent bit set.
  const uint32_t huc_bytes = guc.huc_firmware().css().upload_size();
  const Partition expected = partition_from_document(false, huc_bytes);
  CHECK(expected.base == 32 * kKiB && guc.wopcm().guc_base == expected.base && guc.wopcm().guc_size == expected.size);
  CHECK(rig.guc.gt.writes_to(kDocWopcmSize).size() == 1 && rig.guc.gt.peek(kDocWopcmSize) == (expected.size | 1u));
  CHECK(rig.guc.gt.writes_to(kDocWopcmOffset).size() == 1 && rig.guc.gt.peek(kDocWopcmOffset) == (expected.base | 2u | 1u));
  // Step 4: the Gen9 layout checks hold for this partition.
  CHECK(uint64_t{expected.size} >= uint64_t{expected.base} + 16 * kKiB + 128 * kKiB + 4 && huc_bytes <= expected.size - 16 * kKiB);
  // The MMIO transport on SOFT_SCRATCH(0..3) and the Gen9 doorbell 0xC4C8 (not the Gen11 one).
  CHECK(!rig.guc.gt.writes_to(kDocSendInterrupt).empty() && rig.guc.doorbells > 0 && rig.guc.gt.writes_to(0x1901F0).empty());
  CHECK(!rig.guc.gt.writes_to(kDocScratch0).empty());
  CHECK(rig.model.enabled() && guc.ct().enabled());
  // The HuC: authenticated by the GuC, HUC_STATUS2 bit 7.
  CHECK(guc::kHucStatus2 == kDocHucStatus2 && guc::kHucVerified == kDocHucVerified);
  CHECK(rig.count(0x4000) == 1 && uc.huc_state() == UcFirmwareState::Running && uc.huc_authenticated() && uc.huc_user_status() == 1);
  // No SLPC (15.3: the host runs RPS).
  CHECK(rig.count(0x3003) == 0 && (guc.slpc() == nullptr || !guc.slpc()->running()));
  // Every object the GuC reads lies at or above the 1 MiB WOPCM and below 0xFEE00000.
  bool inside = true;
  for (const FakeIntelUcGgtt::Block& b : rig.ggtt.blocks()) inside = inside && (!b.live || (b.ggtt >= kMiB && b.ggtt + b.bytes <= kDocGgttTop));
  CHECK(inside && guc.ggtt_floor() >= kMiB && skl_guc_ggtt_floor(rig.identity) == guc.ggtt_floor() && guc::kGgttTop == kDocGgttTop);
  CHECK(rig.forcewake.gets == rig.forcewake.puts);
  CHECK(uc.start() == SklUcState::Running && guc.loads() == 1);   // twice: nothing happens
  CHECK(rig.clean());
  uc.stop();
  CHECK(uc.state() == SklUcState::Off && uc.guc() == nullptr && rig.ggtt.live() == 0 && rig.mmio_count(0x5507) == 1);
  uc.stop();
  for (uint32_t s = 0; s <= static_cast<uint32_t>(SklUcState::Failed); ++s) CHECK(skl_uc_state_name(static_cast<SklUcState>(s))[0] != '?');
}

// --- LP: the PM configuration register moves, 24 KiB of the WOPCM are the RC6 context's

void test_lp_parts() {
  for (const uint16_t id : {uint16_t{0x5A84}, uint16_t{0x3185}}) {
    Rig rig(id, 0xA);
    rig.add_files();
    IntelSklUc& uc = rig.make();
    CHECK(uc_is_gen9_lp(uc.platform()));
    CHECK(uc.start() == SklUcState::Running);
    if (!report_failure(uc)) return;
    UcGuc& guc = *uc.guc();
    const bool broxton = id == 0x5A84;
    CHECK(std::strcmp(guc.guc_firmware().name(), broxton ? "i915/bxt_guc_70.1.1.bin" : "i915/glk_guc_70.1.1.bin") == 0);
    CHECK(std::strcmp(guc.huc_firmware().name(), broxton ? "i915/bxt_huc_2.0.0.bin" : "i915/glk_huc_4.0.0.bin") == 0);
    CHECK(guc::kGtPmConfigLp == kDocPmConfigLp && (rig.guc.gt.peek(kDocPmConfigLp) & 1) == 1 && rig.guc.gt.writes_to(kDocPmConfig).empty());
    const Partition expected = partition_from_document(true, guc.huc_firmware().css().upload_size());
    CHECK(guc.wopcm().guc_base == expected.base && guc.wopcm().guc_size == expected.size);
    CHECK(expected.base + expected.size <= kMiB - guc::kLpContextReserve && guc::kLpContextReserve == 24 * kKiB);
    CHECK(rig.guc.gt.peek(kDocWopcmSize) == (expected.size | 1u) && uc.huc_authenticated());
    CHECK(rig.clean());
  }
}

// --- The file table of section 8

void test_files() {
  struct Row {
    uint16_t id;
    uint8_t revision;
    const char *guc, *huc;
  };
  const Row rows[] = {
      {0x1912, 7, "i915/skl_guc_70.1.1.bin", "i915/skl_huc_2.0.0.bin"},
      {0x5A84, 0xA, "i915/bxt_guc_70.1.1.bin", "i915/bxt_huc_2.0.0.bin"},
      {0x5912, 2, "i915/kbl_guc_70.1.1.bin", "i915/kbl_huc_4.0.0.bin"},
      {0x3185, 3, "i915/glk_guc_70.1.1.bin", "i915/glk_huc_4.0.0.bin"},
      {0x3E92, 0, "i915/kbl_guc_70.1.1.bin", "i915/kbl_huc_4.0.0.bin"},     // Coffee Lake: the kbl files
      {0x9BC5, 5, "i915/cml_guc_70.1.1.bin", "i915/cml_huc_4.0.0.bin"},     // Comet Lake from revision 5: its own
      {0x9BC5, 3, "i915/kbl_guc_70.1.1.bin", "i915/kbl_huc_4.0.0.bin"},     // below: the kbl files
  };
  for (const Row& row : rows) {
    const SklUcFiles f = skl_uc_files(skl_identity(row.id, row.revision));
    CHECK(std::strcmp(f.guc, row.guc) == 0 && std::strcmp(f.huc, row.huc) == 0);
    // The GuCHuC unit's own selection is the same file (a source with only these names loads).
    Rig rig(row.id, row.revision);
    rig.add_files();
    IntelSklUc& uc = rig.make();
    CHECK(uc.start() == SklUcState::Running);
    if (!report_failure(uc)) continue;
    CHECK(std::strcmp(uc.guc()->guc_firmware().name(), row.guc) == 0 && std::strcmp(uc.guc()->huc_firmware().name(), row.huc) == 0);
    CHECK(uc.huc_authenticated());
  }
}

// --- 8 "try up to 3 times, resetting the GuC between attempts"

void test_attempts() {
  {
    // The first boot fails: the second attempt (from the GuC reset again) loads.
    Rig rig(0x1912, 7);
    rig.add_files();
    rig.failing_boots = 1;
    IntelSklUc& uc = rig.make();
    CHECK(uc.start() == SklUcState::Running && uc.attempts() == 2);
    if (!report_failure(uc)) return;
    // Attempt 1: reset, boot (fails). Attempt 2: reset, minimal boot, reset, full boot.
    CHECK(rig.guc.resets == 3 && rig.guc_resets_written() == 3 && uc.huc_authenticated());
    // The WOPCM registers were written once; the second attempt found them locked and kept them (8 step 1).
    CHECK(rig.guc.gt.writes_to(kDocWopcmSize).size() == 1 && rig.guc.gt.writes_to(kDocWopcmOffset).size() == 1);
    CHECK(uc.guc()->wopcm().was_locked);
    CHECK(rig.clean());
  }
  {
    // Two failures: the third attempt loads.
    Rig rig(0x1912, 7);
    rig.add_files();
    rig.failing_boots = 2;
    IntelSklUc& uc = rig.make();
    CHECK(uc.start() == SklUcState::Running && uc.attempts() == 3 && rig.guc.resets == 4);
    CHECK(rig.clean());
  }
  {
    // Three failures: no fourth attempt, the GT runs without the GuC, nothing kept.
    Rig rig(0x1912, 7);
    rig.add_files();
    rig.failing_boots = 3;
    IntelSklUc& uc = rig.make();
    CHECK(uc.start() == SklUcState::Failed && uc.attempts() == 3 && rig.guc.resets == 3);
    CHECK(uc.failure().step == UcGucStep::MinimalBoot && uc.guc() == nullptr && rig.ggtt.live() == 0);
    CHECK(uc.huc_user_status() == -5);   // the HuC went with the GuC: -EIO
    CHECK(rig.forcewake.depth == 0);
  }
  {
    // A failure in the full load's boot is retried as well.
    Rig rig(0x1912, 7);
    rig.add_files();
    rig.failing_boots = 0;
    int resets = 0;
    std::function<void()> chained = rig.guc.on_reset;
    rig.guc.on_reset = [&rig, &resets, chained] {
      chained();
      ++resets;
      if (resets == 2) rig.guc.boot_ukernel = 0x20;   // the first full boot
    };
    IntelSklUc& uc = rig.make();
    CHECK(uc.start() == SklUcState::Running && uc.attempts() == 2);
    CHECK(rig.clean());
  }
  {
    // One attempt only when the options say so.
    Rig rig(0x1912, 7);
    rig.add_files();
    rig.failing_boots = 1;
    rig.options.attempts = 1;
    IntelSklUc& uc = rig.make();
    CHECK(uc.start() == SklUcState::Failed && uc.attempts() == 1 && rig.guc.resets == 1);
  }
  {
    // More than three asked: three made (8).
    Rig rig(0x1912, 7);
    rig.add_files();
    rig.failing_boots = 5;
    rig.options.attempts = 9;
    IntelSklUc& uc = rig.make();
    CHECK(uc.start() == SklUcState::Failed && uc.attempts() == 3);
  }
  {
    // A failure that is not the upload's (a missing GuC file) is not retried.
    Rig rig(0x1912, 7);
    IntelSklUc& uc = rig.make();
    CHECK(uc.start() == SklUcState::Missing && uc.attempts() == 1 && rig.guc.resets == 0);
  }
}

// --- 8 step 1: registers already locked (a warm reboot) are used as they are

void test_locked_wopcm() {
  Rig rig(0x1912, 7);
  rig.add_files();
  const uint32_t base = 64 * kKiB, size = 768 * kKiB;
  rig.guc.gt.poke(kDocWopcmSize, size | 1u);
  rig.guc.gt.poke(kDocWopcmOffset, base | 2u | 1u);
  IntelSklUc& uc = rig.make();
  CHECK(uc.start() == SklUcState::Running);
  if (!report_failure(uc)) return;
  CHECK(uc.guc()->wopcm().was_locked && uc.guc()->wopcm().guc_base == base && uc.guc()->wopcm().guc_size == size);
  CHECK(rig.guc.gt.writes_to(kDocWopcmSize).empty() && rig.guc.gt.writes_to(kDocWopcmOffset).empty());
  CHECK(uc.huc_authenticated());
  // A locked layout that breaks the Gen9 rule (size not above base + 144 KiB): the GuC cannot be used.
  Rig bad(0x1912, 7);
  bad.add_files();
  bad.guc.gt.poke(kDocWopcmSize, (160 * kKiB) | 1u);
  bad.guc.gt.poke(kDocWopcmOffset, (32 * kKiB) | 2u | 1u);
  IntelSklUc& refused = bad.make();
  CHECK(refused.start() == SklUcState::Failed && refused.failure().step == UcGucStep::Wopcm && refused.attempts() == 1);
  CHECK(bad.ggtt.live() == 0 && bad.guc.resets == 0);
}

// --- GuCHuC.md 8.4: engines, save/restore lists, golden images

void test_engines_and_ads() {
  Rig rig(0x1926, 0);   // SKL GT3: VCS1 as well
  rig.add_files();
  CHECK((rig.topology.engines & engine_bit(Engine::Vcs1)) != 0);
  IntelSklUc& uc = rig.make();
  CHECK(uc.start() == SklUcState::Running);
  if (!report_failure(uc)) return;
  const UcAds& ads = uc.guc()->ads();
  for (uint32_t i = 0; i < kEngineCount; ++i) {
    const Engine engine = static_cast<Engine>(i);
    const ArrayView<const UcMmioReg> list = uc.engine_registers(engine);
    IntelSklWaList wa;
    engine_workarounds(rig.identity, engine, wa);
    CHECK(list.size() == wa.size() + kNonPrivSlots);
    for (uint32_t n = 0; n < wa.size(); ++n) {
      const UcMmioReg* r = find(list, wa[n].reg);
      CHECK(r != nullptr);
      if (!r) continue;
      CHECK(((r->flags & kUcRegMasked) != 0) == (wa[n].kind == WaKind::Masked));
      CHECK(((r->flags & kUcRegSteeringNeeded) != 0) == steered_register(wa[n].reg));
      if (steered_register(wa[n].reg)) CHECK(r->flags == ((r->flags & kUcRegMasked) | uc_reg_steering(0, 0)));
    }
    for (uint32_t slot = 0; slot < kNonPrivSlots; ++slot) CHECK(find(list, engine_info(engine).base + 0x4D0 + 4 * slot) != nullptr);
  }
  // A render workaround on a steered register exists on Gen9 (16.3 L3 rows): it carries the steering of slice 0, subslice 0.
  bool any_steered = false;
  for (const UcMmioReg& r : uc.engine_registers(Engine::Rcs0)) any_steered = any_steered || (r.flags & kUcRegSteeringNeeded) != 0;
  CHECK(any_steered);
  // The golden images, one per class, from the GT: render 22 pages, the others 2 (7.3); the video class's is VCS0's.
  const ByteView render = ads.golden_context(kUcClassRender);
  CHECK(render.size() >= 22 * 4096 && render[0] == 0x40 && render[22 * 4096 - 1] == 0x40);
  CHECK(ads.golden_context(kUcClassCopy).size() >= 2 * 4096 && ads.golden_context(kUcClassCopy)[7] == 0x41);
  CHECK(ads.golden_context(kUcClassVideoDecode)[7] == 0x42);
  CHECK(ads.golden_context(kUcClassVideoEnhance)[7] == 0x44);
  CHECK(ads.golden_context(kUcClassCompute).empty());
  CHECK(skl_golden_image_bytes(rig.identity, Engine::Rcs0) == 22 * 4096 && skl_golden_image_bytes(rig.identity, Engine::Bcs0) == 2 * 4096);
  CHECK(kSklRegisterStateBytes == 2 * 4096);
  CHECK(rig.clean());
  // The media fuse removes the second pair: no VCS1 list.
  Rig one(0x1926, 0, media(2));
  one.add_files();
  IntelSklUc& single = one.make();
  CHECK(single.engine_registers(Engine::Vcs1).empty() && !single.engine_registers(Engine::Vcs0).empty());
  CHECK(single.start() == SklUcState::Running);
}

// --- Interrupts, events, the log, resets

void test_events_and_reset() {
  Rig rig(0x1912, 7);
  rig.add_files();
  IntelSklUc& uc = rig.make();
  CHECK(uc.start() == SklUcState::Running);
  if (!report_failure(uc)) return;
  CHECK(guc::kInterruptVector == kGucIntrGuc2Host);   // bank 2 bit 31 (14)
  // A submission event: Gen9 does not use GuC submission; counted.
  CHECK(rig.model.post(FakeIntelUcCtGuc::event(0x1002, {5, 1})));
  uc.interrupt(kGucIntrGuc2Host);
  CHECK(uc.unexpected_events() == 1);
  // Polling without a delivered interrupt drains the G2H ring too.
  CHECK(rig.model.post(FakeIntelUcCtGuc::event(0x1002, {6, 1})));
  uc.poll(true);
  CHECK(uc.unexpected_events() == 1);
  uc.poll(false);
  CHECK(uc.unexpected_events() == 2);
  // A log event: the host is asked for its worker once; service() flushes.
  CHECK(rig.model.post(FakeIntelUcCtGuc::event(0x8003, {})));
  uc.interrupt(kGucIntrGuc2Host);
  CHECK(uc.guc()->log().flush_pending() && rig.host.work == 1);
  uc.service();
  CHECK(!uc.guc()->log().flush_pending());
  uc.service();
  // A refused fast request is counted.
  CHECK(rig.model.post(FakeIntelUcCtGuc::reply_failure(0x8000 | 9, 0x30, 0)));
  uc.interrupt(kGucIntrGuc2Host);
  CHECK(uc.refused_requests() == 1);
  // A crash: the host is asked once for a full GT reset.
  CHECK(rig.model.post(FakeIntelUcCtGuc::event(0x8004, {})));
  CHECK(rig.model.post(FakeIntelUcCtGuc::event(0x8005, {})));
  uc.interrupt(kGucIntrGuc2Host);
  uc.interrupt(kGucIntrFatalError);
  CHECK(rig.host.resets == 1 && uc.resets_asked() >= 1);
  // Nobody but the GT may reset it.
  CHECK(uc.guc()->recover() == UcGucError::Owner && uc.guc()->failure().step == UcGucStep::GtReset);
  // The GT's full reset (GDRST bit 0) took the GuC and the HuC's authentication with it; after_gt_reset() loads both again.
  rig.guc.gt.write32(kDocGdrst, 0x1u | kDocGucReset);
  rig.guc.gt.poke(kDocHucStatus2, 0);
  CHECK(uc.after_gt_reset() == SklUcState::Running && uc.reloads() == 1 && uc.attempts() == 1);
  CHECK(uc.guc()->loads() == 2 && uc.guc()->ads().golden_context(kUcClassRender)[3] == 0x40);
  CHECK(uc.huc_authenticated() && rig.count(0x4000) == 2);
  // A crash before CT exists is seen in SOFT_SCRATCH(15) by poll().
  rig.guc.gt.poke(0xC180 + 4 * 15, 1u << 1);
  uc.poll(true);
  CHECK(rig.host.resets == 2);
  // A recovery whose boot fails once is retried (8).
  rig.failing_boots = rig.boots + 1;
  CHECK(uc.after_gt_reset() == SklUcState::Running && uc.attempts() == 2);
  CHECK(rig.clean());
}

// --- 15.3 suspend and resume

void test_suspend_resume() {
  Rig rig(0x5912, 2);   // Kaby Lake
  rig.add_files();
  IntelSklUc& uc = rig.make();
  CHECK(uc.start() == SklUcState::Running);
  if (!report_failure(uc)) return;
  uc.suspend();
  CHECK(rig.mmio_count(0x5507) == 1 && uc.guc()->phase() == UcGucPhase::Suspended && !uc.huc_authenticated());
  rig.guc.gt.poke(kDocHucStatus2, 0);   // the GT lost power
  CHECK(uc.resume() == SklUcState::Running && uc.guc()->loads() == 2 && uc.huc_authenticated());
  // A resume whose first boot fails spuriously: the second attempt loads.
  uc.suspend();
  rig.failing_boots = rig.boots + 1;
  CHECK(uc.resume() == SklUcState::Running && uc.attempts() == 2);
  // A load that fails every time on resume: the GT runs on without the GuC, everything given back.
  uc.suspend();
  rig.failing_boots = rig.boots + 10;
  CHECK(uc.resume() == SklUcState::Failed && uc.attempts() == 3 && uc.guc() == nullptr && rig.ggtt.live() == 0);
  CHECK(uc.failure().step == UcGucStep::Boot);
  CHECK(uc.resume() == SklUcState::Failed);   // nothing left to resume
  uc.suspend();
  CHECK(rig.forcewake.depth == 0);
}

// --- What the GT runs without

void test_without() {
  {
    Rig rig(0x1912, 7);
    rig.add_files();
    rig.options.load = false;
    IntelSklUc& uc = rig.make();
    CHECK(uc.start() == SklUcState::Off && rig.guc.resets == 0 && rig.ggtt.allocations() == 0);
  }
  {
    // No firmware source (no file system yet): Missing, the hardware untouched.
    Rig rig(0x1912, 7);
    rig.no_source = true;
    IntelSklUc& uc = rig.make();
    CHECK(uc.start() == SklUcState::Missing && uc.failure().step == UcGucStep::Fetch && rig.guc.resets == 0 && uc.huc_user_status() == -65);
    CHECK(rig.ggtt.live() == 0 && rig.guc.gt.writes_to(kDocShim).empty());
  }
  {
    // No GuC file: Missing; a later start() with the file works.
    Rig rig(0x1912, 7);
    IntelSklUc& uc = rig.make();
    CHECK(uc.start() == SklUcState::Missing && uc.guc() == nullptr && rig.ggtt.live() == 0 && rig.guc.resets == 0);
    rig.add_files();
    rig.source = MemoryFirmwareSource(ArrayView<const MemoryFirmwareSource::Image>(rig.files.images.data(), rig.files.images.size()));
    CHECK(uc.start() == SklUcState::Running);
    CHECK(rig.clean());
  }
  {
    // A GuC file of another version (8 names exact versions): refused, not retried.
    Rig rig(0x1912, 7);
    CssSpec spec;
    spec.release = (70u << 16) | (2u << 8);
    rig.files.add("i915/skl_guc_70.1.1.bin", make_css(spec));
    IntelSklUc& uc = rig.make();
    const SklUcState state = uc.start();
    CHECK((state == SklUcState::Failed || state == SklUcState::Missing) && uc.guc() == nullptr && rig.ggtt.live() == 0);
    CHECK(rig.guc.resets == 0 && uc.attempts() == 1);
  }
  {
    // The GuC alone: no HuC copy, no authentication, the HuC agent bit clear in the WOPCM offset.
    Rig rig(0x1912, 7);
    rig.add_files();
    rig.options.huc = false;
    IntelSklUc& uc = rig.make();
    CHECK(uc.start() == SklUcState::Running && rig.copies(0x200) == 0 && rig.count(0x4000) == 0 && !uc.huc_authenticated());
    CHECK((rig.guc.gt.peek(kDocWopcmOffset) & 2u) == 0 && uc.huc_user_status() == -95);
    CHECK(rig.clean());
  }
  {
    // No HuC file: the GuC runs alone (-ENOPKG for the HuC).
    Rig rig(0x1912, 7);
    rig.add_files(false);
    IntelSklUc& uc = rig.make();
    CHECK(uc.start() == SklUcState::Running && uc.huc_state() == UcFirmwareState::Missing && !uc.huc_authenticated());
    CHECK(uc.huc_user_status() == -65);
  }
  {
    // The GuC does not authenticate the HuC: running, degraded, bit 7 clear.
    Rig rig(0x1912, 7);
    rig.add_files();
    rig.huc_auth_sets_bit = false;
    IntelSklUc& uc = rig.make();
    CHECK(uc.start() == SklUcState::Running && uc.degraded() && uc.degraded()->huc_auth && !uc.huc_authenticated());
  }
  {
    // The boot ROM refuses the image (the signature cannot be read): three attempts, then Failed, nothing kept.
    Rig rig(0x1912, 7);
    rig.add_files();
    rig.guc.memory = [&rig](uint64_t address, uint64_t bytes) -> const uint8_t* {
      const uint8_t* p = rig.ggtt.at(address, bytes);
      return bytes == 256 ? nullptr : p;
    };
    IntelSklUc& uc = rig.make();
    CHECK(uc.start() == SklUcState::Failed && uc.failure().step == UcGucStep::MinimalBoot && uc.attempts() == 3 && rig.ggtt.live() == 0);
  }
  {
    // The GuC's reset never completes (GDRST bit 5 stays set).
    Rig rig(0x1912, 7);
    rig.add_files();
    rig.guc.reset_sticks = true;
    IntelSklUc& uc = rig.make();
    CHECK(uc.start() == SklUcState::Failed && rig.ggtt.live() == 0);
  }
  {
    Rig rig(0x1912, 7);
    rig.add_files();
    rig.forcewake.refuse = true;
    IntelSklUc& uc = rig.make();
    CHECK(uc.start() == SklUcState::Failed && rig.ggtt.live() == 0);
  }
  {
    // The GT has no default image to give: Failed at the golden step, not retried.
    Rig rig(0x1912, 7);
    rig.add_files();
    rig.host.refuse_image = true;
    IntelSklUc& uc = rig.make();
    CHECK(uc.start() == SklUcState::Failed && uc.failure().step == UcGucStep::Golden && uc.attempts() == 1 && rig.ggtt.live() == 0);
  }
  // Out of GGTT memory at every allocation of the load: never a leak.
  for (int n = 0; n < 24; ++n) {
    Rig rig(0x1912, 7);
    rig.add_files();
    rig.ggtt.fail_after(n);
    IntelSklUc& uc = rig.make();
    const SklUcState state = uc.start();
    if (state == SklUcState::Running) {
      uc.stop();
      CHECK(rig.ggtt.live() == 0);
      break;
    }
    CHECK(state == SklUcState::Failed && rig.ggtt.live() == 0 && rig.forcewake.depth == 0);
  }
}

}  // namespace

int main() {
  setvbuf(stdout, nullptr, _IONBF, 0);
  test_skylake_load();
  test_lp_parts();
  test_files();
  test_attempts();
  test_locked_wopcm();
  test_engines_and_ads();
  test_events_and_reset();
  test_suspend_resume();
  test_without();
  if (g_failed) {
    printf("IntelSklUcTest: %d FAILED\n", g_failed);
    return 1;
  }
  printf("IntelSklUcTest: all passed\n");
  return 0;
}
