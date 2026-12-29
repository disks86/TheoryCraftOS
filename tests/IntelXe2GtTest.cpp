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

// One GT of an Xe2/Xe3 device (IntelXe2Gt, docs/Hardware/Intel/Xe2Xe3.md 7.1 step 11, 7.2, 15.3, 15.4) on a Lunar Lake primary GT,
// with the GuC library of the GuCHuC unit as its GuC. BAR 0 is two models joined by a router: the forcewake wells, the steering
// semaphore and the GGTT entries go to tests/FakeIntelXe2Device.hpp, every other register to the GuC shim model of
// tests/FakeIntelUcGuc.hpp (plain storage plus GDRST, the boot ROM and the DMA engine), with the CT model of tests/FakeIntelUcCtGuc.hpp
// answering the GuC's messages. A full GT reset (GRDOM_FULL) resets the GuC model as the hardware does.
//
// Checks: early init and init in the order of 7.2 (PAT before the GuC, MOCS and the engine status pages before the upload, the golden
// images recorded by the client during the load, the migration context, the compute slices, power gating last), the ADS description
// (engines, classes, golden sizes, dss_per_group from the GuC's table), the TLB transport started; every failure undoes what ran (fuses
// all-ones, a well that never wakes, no firmware file, no migration context) and a later init works; GuC events routed to the TLB code
// and the client, unhandled ones counted; a reset requested by the GuC run by the worker; reset(), suspend and resume, fini with nothing
// left (DMA memory, GGTT blocks, wells).
#include <stdint.h>
#include <stdio.h>
#include <atomic>
#include <chrono>
#include <cstring>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <vector>
#include "DmaArena.hpp"
#include "FakeDriverTime.hpp"
#include "FakeIntelUcCtGuc.hpp"
#include "FakeIntelUcGgtt.hpp"
#include "FakeIntelUcGuc.hpp"
#include "FakeIntelUcImages.hpp"
#include "FakeIntelXe2Device.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcAbi.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcInterrupts.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Cache.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Gt.hpp"

using namespace hardware::intel_xe2;
using namespace hardware::intel_uc;
using namespace drivertest;
using hardware::driver::MemoryFirmwareSource;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

namespace {

using Message = FakeIntelUcCtGuc::Message;
using Dwords = std::vector<uint32_t>;
constexpr uint64_t kMiB = 1u << 20;
constexpr uint32_t kGmdId = 0xD8C, kGdrst = 0x941C, kPowergateEnable = 0xA210, kCcsMode = 0x14804, kXehpFuse4 = 0x9114;
constexpr uint32_t kGtRequest = 0xA188;

Xe2Identity lunar_lake() {
  Xe2PciId pci{};
  (void)match_pci(kIntelVendor, 0x64A0, 3, 0, true, &pci);
  Xe2Identity id;
  CHECK(identify(pci, 0, FakeIntelXe2Device::gmd(20, 4, 0), FakeIntelXe2Device::gmd(20, 0, 0), &id) == IdentifyStatus::Ok);
  return id;
}

// BAR 0: the Xe2 device model for the wells, the steering semaphores and the GGTT, the GuC model for everything else of the primary GT.
struct Bar0 final : hardware::driver::IRegisterSpace {
  FakeIntelXe2Device& dev;
  FakeIntelUcGuc& guc;
  std::set<uint64_t> device_registers;
  Bar0(FakeIntelXe2Device& d, FakeIntelUcGuc& g) : dev(d), guc(g) {
    device_registers = {0xFD0, 0xFD4, 0x380FD0, 0x380FD4, 0xA188, 0xDFC, 0xA278, 0xD84, 0x380000 + 0xA188, 0x380000 + 0xDFC,
                        0x380000 + 0xA618, 0x380000 + 0xDF8};
    for (uint32_t n = 0; n < 8; ++n) device_registers.insert({0x380000 + 0xA540 + 4 * n, 0x380000 + 0xD50 + 4 * n});
    for (uint32_t n = 0; n < 4; ++n) device_registers.insert({0x380000 + 0xA560 + 4 * n, 0x380000 + 0xD70 + 4 * n});
  }
  bool to_device(uint64_t offset) const { return offset >= 0x400000 || device_registers.count(offset) != 0; }
  uint64_t read(uint64_t offset, uint8_t bytes) override {
    return to_device(offset) ? dev.regs.read(offset, bytes) : guc.gt.read(offset, bytes);
  }
  void write(uint64_t offset, uint8_t bytes, uint64_t value) override {
    if (to_device(offset)) return dev.regs.write(offset, bytes, value);
    if (offset == kGmdId || offset == 0x380000 + kGmdId) return;   // read-only (the GGTT flush of workaround 22019338487 writes it)
    // GRDOM_FULL resets every domain, the GuC's among them.
    if (offset == kGdrst && (value & 1)) value |= 1u << 3;
    guc.gt.write(offset, bytes, value);
  }
  uint64_t length() const override { return FakeIntelXe2Device::kBar0Bytes; }
};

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

struct Client final : IXe2GtClient {
  std::mutex mutex;
  bool fail_golden = false, fail_migration = false, take_events = true;
  int goldens = 0, migrations = 0, destroyed = 0, stops = 0, restarts = 0, wedges = 0;
  std::vector<uint16_t> events;
  std::vector<uint8_t> golden_classes;
  bool record_golden_contexts(Gt, UcAds& ads) override {
    std::lock_guard<std::mutex> guard(mutex);
    ++goldens;
    golden_classes.clear();
    for (uint32_t c = 0; c < kUcEngineClasses; ++c) {
      const ByteView image = ads.golden_context(static_cast<uint8_t>(c));
      if (image.size() == 0) continue;
      for (uint8_t& b : image) b = static_cast<uint8_t>(0x40 + c);
      ads.golden_written(static_cast<uint8_t>(c));
      golden_classes.push_back(static_cast<uint8_t>(c));
    }
    return !fail_golden;
  }
  bool create_migration(Gt) override {
    std::lock_guard<std::mutex> guard(mutex);
    if (fail_migration) return false;
    ++migrations;
    return true;
  }
  void destroy_migration(Gt) override {
    std::lock_guard<std::mutex> guard(mutex);
    ++destroyed;
  }
  void stop_scheduling(Gt) override {
    std::lock_guard<std::mutex> guard(mutex);
    ++stops;
  }
  void guc_restarted(Gt) override {
    std::lock_guard<std::mutex> guard(mutex);
    ++restarts;
  }
  void wedged(Gt) override {
    std::lock_guard<std::mutex> guard(mutex);
    ++wedges;
  }
  bool on_guc_event(Gt, uint16_t action, uint32_t, ArrayView<const uint32_t>) override {
    std::lock_guard<std::mutex> guard(mutex);
    if (!take_events) return false;
    events.push_back(action);
    return true;
  }
  bool on_fast_request_failed(Gt, uint16_t, uint16_t, uint16_t, uint16_t) override { return false; }
  int get(int Client::*field) {
    std::lock_guard<std::mutex> guard(mutex);
    return this->*field;
  }
};

struct Rig {
  FakeDriverTime time;
  FakeIntelXe2Device dev;
  FakeIntelUcGuc guc{time};
  Bar0 bar{dev, guc};
  FakeIntelUcGgtt uc_ggtt;
  FakeIntelUcCtGuc model{guc, uc_ggtt};
  DmaArena arena;
  Xe2Identity identity = lunar_lake();
  IntelXe2Mmio mmio{bar, false};
  Optional<IntelXe2Forcewake> forcewake;
  Optional<IntelXe2Steering> steering;
  Optional<IntelXe2Ggtt> ggtt;
  Optional<IntelXe2Interrupts> interrupts;
  IntelXe2Tlb tlb{time};
  Client client;
  Files files;
  MemoryFirmwareSource source{ArrayView<const MemoryFirmwareSource::Image>()};
  Optional<IntelXe2Gt> gt;
  std::mutex mutex;
  std::vector<Dwords> sent;
  uint64_t slpc_shared = 0;
  std::vector<uint32_t> hwconfig_table = {70, 1, 8, 1, 1, 2};   // 8 subslices, 2 slices: dss_per_group 4

  Rig() {
    dev.add_xe2_wells();
    dev.add_steering(0);
    dev.add_steering(0x380000);
    dev.add_ggtt(16 * kMiB / 4096);
    dev.set_gmd_ids(FakeIntelXe2Device::gmd(20, 4, 0), FakeIntelXe2Device::gmd(20, 0, 0));
    guc.gt.poke(kGmdId, FakeIntelXe2Device::gmd(20, 4, 0));
    guc.gt.poke(0x380000 + kGmdId, FakeIntelXe2Device::gmd(20, 0, 0));
    guc.gt.poke(kXehpFuse4, 1u << 16);   // CCS_EN: CCS0 only
    guc.gt.poke(FakeIntelUcGuc::kPmintrmsk, 0x201);
    guc.gt.poke(0x138000, 135u | 18u << 16);   // RP0 / RPn for SLPC (GuCHuC.md 5.4)
    guc.gt.poke(0x13800C, 60);
    guc.memory = [this](uint64_t address, uint64_t bytes) -> const uint8_t* { return uc_ggtt.at(address, bytes); };
    model.on_message = [this](const Message& m) { return handle(m); };
    model.other_mmio = [this](const Dwords& r) { return other_mmio(r); };
    forcewake.emplace(mmio, time, identity, media_ip_engines(2000));
    steering.emplace(mmio, time, identity.graphics_version(), identity.media_version());
    Xe2GgttConfig c;
    c.size_bytes = 16 * kMiB;
    c.wopcm_bytes = 1 * kMiB;
    c.scratch_address = 0x7654000;
    c.write_back_pat = pat_indices(2004).write_back;
    ggtt.emplace(mmio, c);
    CHECK(ggtt->init() == GgttStatus::Ok);
    interrupts.emplace(mmio, time, identity.graphics_version(), graphics_ip_engines(2004) | media_ip_engines(2000), false, false);
  }
  void add_files() {
    Xe2UcOptions o;
    o.compute_engines = 1;
    const UcPlatform p = uc_platform(identity, Gt::Primary, o);
    UcFirmware probe(arena, UcFirmwareKind::Guc);
    probe.select(p, false);
    CHECK(probe.name() != nullptr);
    CssSpec spec;
    spec.release = (70u << 16) | (53u << 8);
    if (probe.name()) files.add(probe.name(), make_css(spec));
    UcFirmware huc(arena, UcFirmwareKind::Huc);
    huc.select(p, false);
    if (huc.name()) files.add(huc.name(), huc.candidates().huc_css_inside_cpd ? make_huc_cpd() : make_css());
  }
  IntelXe2Gt& make() {
    source = MemoryFirmwareSource(ArrayView<const MemoryFirmwareSource::Image>(files.images.data(), files.images.size()));
    Xe2GtParts parts;
    parts.mmio = &mmio;
    parts.forcewake = &*forcewake;
    parts.steering = &*steering;
    parts.ggtt = &*ggtt;
    parts.interrupts = &*interrupts;
    parts.tlb = &tlb;
    parts.uc_ggtt = &uc_ggtt;
    parts.time = &time;
    parts.allocator = &arena;
    parts.firmware = &source;
    parts.client = &client;
    Xe2GtConfig config;
    config.identity = &identity;
    config.gt = Gt::Primary;
    config.guc.log.crash_bytes = 16 * 1024;
    config.guc.log.event_bytes = 64 * 1024;
    config.guc.log.capture_bytes = 1024 * 1024;
    return gt.emplace(parts, config);
  }

  uint32_t* slpc_word(uint32_t offset) { return reinterpret_cast<uint32_t*>(uc_ggtt.at(slpc_shared + offset, 4)); }
  std::vector<Message> handle(const Message& m) {
    {
      std::lock_guard<std::mutex> guard(mutex);
      sent.push_back(m.hxg);
    }
    const uint32_t action = m.hxg[0] & 0xFFFF, type = m.hxg[0] >> 28 & 7;
    std::vector<Message> out;
    if (action == 0x3003 && (m.hxg[1] >> 8) == 0) {   // SLPC reset: running
      slpc_shared = m.hxg[2];
      if (uint32_t* w = slpc_word(4)) __atomic_store_n(w, 3u, __ATOMIC_RELEASE);
    }
    if (action == 0x7000 && m.hxg.size() > 1 && m.hxg[1] != 0x100000) out.push_back(FakeIntelUcCtGuc::event(0x7001, {m.hxg[1]}));
    if (action == 0x7002) out.push_back(FakeIntelUcCtGuc::event(0x7001, {m.hxg[1]}));
    if (type == 0) out.push_back(FakeIntelUcCtGuc::reply_success(m.fence, 0));
    return out;
  }
  Dwords other_mmio(const Dwords& r) {
    const uint32_t action = r[0] & 0xFFFF;
    if (action == 0x5507) return Dwords{FakeIntelUcCtGuc::kSuccess};
    if (action == 0x4100) {
      const uint32_t size = static_cast<uint32_t>(hwconfig_table.size() * 4);
      if (r[1] == 0 && r[2] == 0 && r[3] == 0) return {FakeIntelUcCtGuc::kSuccess | size};
      uint8_t* memory = uc_ggtt.at(r[1] | uint64_t{r[2]} << 32, r[3]);
      if (!memory) return {FakeIntelUcCtGuc::kFailure | 1};
      std::memcpy(memory, hwconfig_table.data(), r[3] < size ? r[3] : size);
      return {FakeIntelUcCtGuc::kSuccess | r[3]};
    }
    return {FakeIntelUcCtGuc::kFailure | 0x30};
  }
  // The SLPC parameters set so far, in order (15.1: 6 minimum, 7 maximum).
  std::vector<std::pair<uint32_t, uint32_t>> slpc_params() {
    std::lock_guard<std::mutex> guard(mutex);
    std::vector<std::pair<uint32_t, uint32_t>> out;
    for (const Dwords& m : sent)
      if ((m[0] & 0xFFFF) == 0x3003 && m.size() >= 4 && (m[1] >> 8) == hardware::intel_uc::abi::kSlpcEventParameterSet) out.emplace_back(m[2], m[3]);
    return out;
  }
  uint32_t last_param(uint32_t id) {
    uint32_t value = ~0u;
    for (const auto& p : slpc_params())
      if (p.first == id) value = p.second;
    return value;
  }
  size_t count(uint16_t action) {
    std::lock_guard<std::mutex> guard(mutex);
    size_t n = 0;
    for (const Dwords& m : sent) n += (m[0] & 0xFFFF) == action;
    return n;
  }
  bool wells_released() {
    // No reference left (a released well may stay awake for its hold time, 6.2).
    hardware::intel_mem::IntelMemForcewake& fw = forcewake->gt(Gt::Primary);
    return fw.users(Domain::Gt) == 0 && fw.users(Domain::Render) == 0;
  }
  bool clean() {
    bool ok = true;
    for (const std::string& v : model.violations()) printf("  model: %s\n", v.c_str()), ok = false;
    for (const std::string& v : guc.violations()) printf("  guc: %s\n", v.c_str()), ok = false;
    for (const std::string& v : uc_ggtt.violations()) printf("  ggtt: %s\n", v.c_str()), ok = false;
    for (const std::string& v : dev.regs.violations()) printf("  bar: %s\n", v.c_str()), ok = false;
    if (dev.protocol_errors() != 0) printf("  steering protocol errors: %u\n", dev.protocol_errors()), ok = false;
    if (!wells_released()) printf("  a well is still held\n"), ok = false;
    return ok;
  }
  // The index of the first write to `offset` in the GuC-side register log, or -1.
  long first_write(uint64_t offset) {
    const auto all = guc.gt.writes();
    for (size_t i = 0; i < all.size(); ++i)
      if (all[i].offset == offset) return static_cast<long>(i);
    return -1;
  }
  uint64_t last_value(uint64_t offset) {
    const std::vector<uint64_t> w = guc.gt.writes_to(offset);
    return w.empty() ? ~0ull : w.back();
  }
};

constexpr EngineMask kExpected = engine_bit(EngineId::Rcs0) | engine_bit(EngineId::Bcs0) | engine_bit(EngineId::Bcs8) | engine_bit(EngineId::Ccs0);

// --- 7.1 step 11, 7.2

void test_bring_up() {
  Rig rig;
  rig.add_files();
  IntelXe2Gt& gt = rig.make();
  CHECK(gt.state() == GtState::Off);
  CHECK(!gt.init() && gt.failed_step() == GtStep::WrongState);
  CHECK(gt.early_init() && gt.state() == GtState::EarlyDone && rig.wells_released());
  CHECK(!gt.early_init() && gt.failed_step() == GtStep::WrongState);
  CHECK(gt.init());
  CHECK(gt.state() == GtState::Running && gt.failed_step() == GtStep::None && gt.guc_error() == UcGucError::Ok);
  CHECK(gt.engine_mask() == (kExpected & graphics_ip_engines(2004)) && (gt.engine_mask() & engine_bit(EngineId::Ccs0)) != 0);
  CHECK(gt.guc() != nullptr && gt.guc()->phase() == UcGucPhase::Running);
  // 6.3: n = 8 / 2 from the GuC's table.
  CHECK(gt.steer_targets().dss_per_group == 4);
  // The ADS: one entry per engine, logical instances per class, the first compute engine holds CCS_MODE, golden sizes per class.
  const UcGucGtDescription& d = gt.description();
  CHECK(d.ads.engines.size() == static_cast<size_t>(__builtin_popcount(gt.engine_mask())));
  uint32_t holders = 0, copies = 0;
  for (const UcAdsEngine& e : d.ads.engines) {
    holders += e.holds_ccs_mode ? 1u : 0u;
    if (e.guc_class == kUcClassCopy) {
      CHECK(e.logical == copies);
      ++copies;
    }
    CHECK(d.ads.golden[e.guc_class].context_bytes >= 2 * 4096 && d.ads.golden[e.guc_class].register_state_bytes == 4096);
  }
  CHECK(holders == 1 && copies >= 1);
  CHECK(d.opt_in.exposed_compute_engines == 1 && d.fill.dist_dbs_populated == rig.guc.gt.peek(0xD08));
  // The client recorded every class's golden image during the load; the migration context was made after it.
  CHECK(rig.client.get(&Client::goldens) == 1 && rig.client.get(&Client::migrations) == 1);
  CHECK(rig.client.golden_classes.size() >= 3);
  // Every engine has a status page in the GGTT, written to its HWS register before the GuC was started.
  for (const Xe2Engine& e : engines()) {
    if ((gt.engine_mask() & engine_bit(e.id)) == 0) {
      CHECK(gt.status_page(e.id) == 0);
      continue;
    }
    CHECK(gt.status_page(e.id) >= kMiB && (gt.status_page(e.id) & 4095) == 0);
  }
  // Order: PAT (0x4800) before MOCS... before the upload (DMA_CTRL), the compute slices and power gating after it.
  const long pat = rig.first_write(pat_register(0)), upload = rig.first_write(0xC314), ccs = rig.first_write(kCcsMode),
             powergate = rig.first_write(kPowergateEnable);
  CHECK(pat >= 0 && upload > pat && ccs > upload && powergate > ccs);
  CHECK(rig.last_value(kPowergateEnable) != 0);
  // The TLB transport runs: the GGTT invalidation goes through the GuC.
  CHECK(rig.tlb.running(Gt::Primary));
  const size_t before = rig.count(0x7000);
  CHECK(rig.tlb.invalidate_guc_tlb(Gt::Primary) && rig.count(0x7000) == before + 1);
  // 15.1: the frequency control runs on the GuC's SLPC. SLPC reported no limits (the model writes none), so the start-up rules put
  // RPn (18 -> 300 MHz) and RP0 (135 -> 2250 MHz) in force; a user limit goes to SLPC as parameters 6 and 7.
  CHECK(gt.frequency_status() == FrequencyStatus::Ok && gt.frequency().state().running);
  CHECK(gt.frequency().state().caps.rp0_mhz == 2250 && rig.last_param(6) == 300 && rig.last_param(7) == 2250);
  CHECK(gt.frequency().set_limits(1000, 2000) == FrequencyStatus::Ok && rig.last_param(6) == 1000 && rig.last_param(7) == 2000);
  CHECK(gt.frequency().set_limits(0, 2300) == FrequencyStatus::OutOfRange && rig.last_param(7) == 2000);
  CHECK(rig.clean());

  gt.fini();
  CHECK(gt.state() == GtState::Off && rig.client.get(&Client::destroyed) == 1 && !rig.tlb.running(Gt::Primary));
  CHECK(gt.frequency_status() == FrequencyStatus::NotRunning && !gt.frequency().state().running);
  CHECK(rig.uc_ggtt.live() == 0 && rig.arena.live_device_allocations() == 0 && rig.last_value(kPowergateEnable) == 0);
  CHECK(rig.clean());
  gt.fini();   // twice is harmless
}

// --- Failures undo what ran, and init works afterwards

void test_failures() {
  {
    // The GT reads all-ones (gone from the bus).
    Rig rig;
    rig.add_files();
    IntelXe2Gt& gt = rig.make();
    CHECK(gt.early_init());
    rig.guc.gt.poke(kGmdId, 0xFFFFFFFFu);
    CHECK(!gt.init() && gt.failed_step() == GtStep::Fuses && gt.state() == GtState::EarlyDone && rig.wells_released());
    rig.guc.gt.poke(kGmdId, FakeIntelXe2Device::gmd(20, 4, 0));
    CHECK(gt.init() && gt.state() == GtState::Running);
    gt.fini();
    CHECK(rig.clean() && rig.arena.live_device_allocations() == 0);
  }
  {
    // No firmware file: everything from step 11 on is undone (status pages, GGTT space, wells).
    Rig rig;
    IntelXe2Gt& gt = rig.make();
    CHECK(gt.early_init());
    CHECK(!gt.init() && gt.failed_step() == GtStep::Firmware && gt.guc_error() != UcGucError::Ok);
    CHECK(gt.state() == GtState::EarlyDone && gt.guc() == nullptr && gt.status_page(EngineId::Rcs0) == 0);
    CHECK(rig.arena.live_device_allocations() == 0 && rig.uc_ggtt.live() == 0 && rig.wells_released());
    CHECK(rig.client.get(&Client::migrations) == 0 && !rig.tlb.running(Gt::Primary));
    gt.fini();
  }
  {
    // The client cannot make the migration context: the GuC is unloaded again.
    Rig rig;
    rig.add_files();
    rig.client.fail_migration = true;
    IntelXe2Gt& gt = rig.make();
    CHECK(gt.early_init());
    CHECK(!gt.init() && gt.failed_step() == GtStep::Migration && gt.guc() == nullptr && gt.state() == GtState::EarlyDone);
    CHECK(rig.arena.live_device_allocations() == 0 && rig.uc_ggtt.live() == 0 && !rig.tlb.running(Gt::Primary));
    rig.client.fail_migration = false;
    CHECK(gt.init() && gt.state() == GtState::Running);
    gt.fini();
    CHECK(rig.clean());
  }
  {
    // The client's golden images fail: the load fails at that step.
    Rig rig;
    rig.add_files();
    rig.client.fail_golden = true;
    IntelXe2Gt& gt = rig.make();
    CHECK(gt.early_init());
    CHECK(!gt.init() && gt.failed_step() == GtStep::Firmware && rig.arena.live_device_allocations() == 0);
  }
  {
    // A well that never wakes: early init fails and leaves the state Off.
    Rig rig;
    rig.dev.add_well(kGtRequest, 0xDFC, FakeIntelXe2Device::Mode::Never);
    IntelXe2Gt& gt = rig.make();
    CHECK(!gt.early_init() && gt.failed_step() == GtStep::Forcewake && gt.state() == GtState::Off);
    CHECK(gt_step_name(GtStep::Forcewake)[0] != '?' && gt_state_name(GtState::Wedged)[0] != '?');
  }
}

// --- Events, the GuC's reset request, reset(), suspend and resume

void test_events_reset_suspend() {
  Rig rig;
  rig.add_files();
  IntelXe2Gt& gt = rig.make();
  CHECK(gt.early_init() && gt.init());
  // A submission event goes to the client; a TLB done to the TLB code; one nobody takes is counted.
  CHECK(rig.model.post(FakeIntelUcCtGuc::event(0x1002, {5, 1})));
  gt.guc_interrupt(kGucIntrGuc2Host);
  CHECK(rig.client.events == std::vector<uint16_t>({0x1002}));
  rig.client.take_events = false;
  CHECK(rig.model.post(FakeIntelUcCtGuc::event(0x1003, {5})));
  CHECK(rig.model.post(FakeIntelUcCtGuc::event(0x7001, {0})));
  gt.guc_interrupt(kGucIntrGuc2Host);
  CHECK(gt.counters().unhandled_events == 1 && rig.client.events.size() == 1);
  rig.client.take_events = true;

  // The user's limits survive a GuC reload (SLPC starts from its own after it).
  CHECK(gt.frequency().set_limits(1200, 1800) == FrequencyStatus::Ok);
  const size_t params_before = rig.slpc_params().size();

  // reset(): 15.4 with the GuC reloaded; the golden images are kept (no second recording), the client re-registers.
  const uint32_t resets_before = rig.guc.resets;
  CHECK(gt.reset());
  CHECK(gt.frequency_status() == FrequencyStatus::Ok && rig.slpc_params().size() > params_before);
  CHECK(rig.last_param(6) == 1200 && rig.last_param(7) == 1800);
  CHECK(gt.state() == GtState::Running && gt.counters().resets == 1 && rig.guc.resets > resets_before);
  CHECK(rig.client.get(&Client::restarts) == 1 && rig.client.get(&Client::stops) >= 1 && rig.client.get(&Client::goldens) == 1);
  CHECK(rig.tlb.running(Gt::Primary) && rig.last_value(kPowergateEnable) != 0);
  CHECK(rig.last_value(kCcsMode) != ~0ull && rig.guc.gt.writes_to(kCcsMode).size() >= 2);   // programmed again

  // The GuC reports a fatal error: the worker resets the GT.
  gt.guc_interrupt(kGucIntrFatalError);
  for (int i = 0; i < 2000 && gt.counters().resets < 2; ++i) {
    gt.pump();
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  CHECK(gt.counters().resets == 2 && gt.state() == GtState::Running && rig.client.get(&Client::restarts) == 2);

  // Suspend: the GuC stopped, power gating off, the TLB transport stopped; resume after a power loss: everything again.
  CHECK(gt.suspend() && gt.state() == GtState::Suspended && rig.last_value(kPowergateEnable) == 0 && !rig.tlb.running(Gt::Primary));
  CHECK(gt.frequency().set_limits(1300, 0) == FrequencyStatus::NotRunning);
  CHECK(!gt.suspend() && gt.failed_step() == GtStep::WrongState);
  CHECK(!gt.reset());
  CHECK(gt.resume(true) && gt.state() == GtState::Running && rig.tlb.running(Gt::Primary));
  CHECK(rig.client.get(&Client::restarts) == 3 && rig.last_value(kPowergateEnable) != 0);
  CHECK(gt.frequency_status() == FrequencyStatus::Ok && rig.last_param(6) == 1200 && rig.last_param(7) == 1800);
  CHECK(!gt.resume(false) && gt.failed_step() == GtStep::WrongState);
  CHECK(rig.clean());

  // A reset that cannot complete (GDRST stays set): the GT is wedged and the client told.
  rig.guc.reset_sticks = true;
  CHECK(!gt.reset() && gt.state() == GtState::Wedged && gt.failed_step() == GtStep::GtReset);
  CHECK(rig.client.get(&Client::wedges) == 1 && gt.counters().failed_resets >= 1 && !rig.tlb.running(Gt::Primary));
  CHECK(!gt.frequency().state().running && gt.frequency().set_limits(1300, 0) == FrequencyStatus::NotRunning);
  gt.fini();
  CHECK(gt.state() == GtState::Off && rig.arena.live_device_allocations() == 0 && rig.uc_ggtt.live() == 0 && rig.wells_released());
}

}  // namespace

int main() {
  test_bring_up();
  test_failures();
  test_events_reset_suspend();
  if (g_failed != 0) {
    printf("IntelXe2GtTest: %d check(s) failed\n", g_failed);
    return 1;
  }
  printf("IntelXe2GtTest: all checks passed\n");
  return 0;
}
