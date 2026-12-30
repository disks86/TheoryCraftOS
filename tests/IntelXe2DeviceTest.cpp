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

// The bring-up of a whole Xe2/Xe3 device (IntelXe2Device, docs/Hardware/Intel/Xe2Xe3.md 7.1) on a Lunar Lake with both GTs and their
// GuCs, and the discrete early exits on a Battlemage. BAR 0 joins three models: tests/FakeIntelXe2Device.hpp (forcewake wells, steering
// semaphores, the pcode mailbox, GU_CNTL and the FLR, the GGTT entries), and one GuC shim model (tests/FakeIntelUcGuc.hpp) per GT with
// a CT model each, the media GT's at its 0x380000 displacement and its own doorbell and scratch registers.
//
// Checks: the PCI match, step 7 identification, both GTs brought up in order (primary first), flat CCS from the steered register,
// pre-production detection from FUSE2, stolen memory absent without a valid GGC; a media GT that fails undoes the primary GT and every
// device object (memory, GGTT, wells) and a second probe works; suspend, resume, resume after a power loss (GGTT restored); fini with the FLR;
// on a discrete part: memory not trained (GU_CNTL bit 7) fails step 6, the forced survivability mode ends the probe before any GT.
#include <stdint.h>
#include <stdio.h>
#include <atomic>
#include <cstring>
#include <mutex>
#include <set>
#include <string>
#include <vector>
#include "DmaArena.hpp"
#include "FakeDriverTime.hpp"
#include "FakeIntelUcCtGuc.hpp"
#include "FakeIntelUcGgtt.hpp"
#include "FakeIntelUcGuc.hpp"
#include "FakeIntelUcImages.hpp"
#include "FakeIntelXe2Device.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Device.hpp"

using namespace hardware::intel_xe2;
using namespace hardware::intel_uc;
using namespace drivertest;
using hardware::driver::MemoryFirmwareSource;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

namespace {

using Message = FakeIntelUcCtGuc::Message;
using Dwords = std::vector<uint32_t>;
constexpr uint32_t kMedia = 0x380000;
constexpr uint32_t kGmdId = 0xD8C, kFuse2 = 0x9120, kXehpFuse4 = 0x9114, kGtVeboxVdboxDisable = 0x9140, kFlatCcsLower = 0x8800;
constexpr uint32_t kPowergateEnable = 0xA210, kGuCntl = 0x101010;

// BAR 0 routed to the device model, the primary GuC model and the media GuC model.
struct Bar0 final : hardware::driver::IRegisterSpace {
  FakeIntelXe2Device& dev;
  FakeIntelUcGuc& primary;
  FakeIntelUcGuc& media;
  std::set<uint64_t> device_registers;
  Bar0(FakeIntelXe2Device& d, FakeIntelUcGuc& p, FakeIntelUcGuc& m) : dev(d), primary(p), media(m) {
    device_registers = {0xFD0, 0xFD4, kMedia + 0xFD0, kMedia + 0xFD4, 0xA188, 0xDFC, 0xA278, 0xD84, kMedia + 0xA188, kMedia + 0xDFC,
                        kMedia + 0xA618, kMedia + 0xDF8, 0x138124, 0x138128, 0x13812C, 0x10100C, 0x101010, 0x101018};
    for (uint32_t n = 0; n < 8; ++n) device_registers.insert({kMedia + 0xA540 + 4 * n, kMedia + 0xD50 + 4 * n});
    for (uint32_t n = 0; n < 4; ++n) device_registers.insert({kMedia + 0xA560 + 4 * n, kMedia + 0xD70 + 4 * n});
  }
  // 0: device, 1: primary GuC model, 2: media GuC model (with the offset it sees).
  int route(uint64_t offset, uint64_t* local) const {
    *local = offset;
    if (offset >= 0x400000 || device_registers.count(offset) != 0) return 0;
    if (offset >= kMedia && offset < kMedia + 0x40000) {
      *local = offset - kMedia;
      return 2;
    }
    if (offset >= 0x190300 && offset < 0x190340) return 2;   // the media GuC's doorbell and VF_SW_FLAG registers
    return 1;
  }
  uint64_t read(uint64_t offset, uint8_t bytes) override {
    uint64_t local = 0;
    switch (route(offset, &local)) {
      case 0: return dev.regs.read(local, bytes);
      case 1: return primary.gt.read(local, bytes);
      default: return media.gt.read(local, bytes);
    }
  }
  void write(uint64_t offset, uint8_t bytes, uint64_t value) override {
    uint64_t local = 0;
    const int r = route(offset, &local);
    if (r == 0) return dev.regs.write(local, bytes, value);
    if (local == kGmdId) return;   // read-only (the GGTT flush of workaround 22019338487 writes 0 to it)
    if (local == 0x941C && (value & 1)) value |= 1u << 3;   // GRDOM_FULL resets the GT's GuC too
    (r == 1 ? primary : media).gt.write(local, bytes, value);
  }
  uint64_t length() const override { return FakeIntelXe2Device::kBar0Bytes; }
};

struct Files {
  std::vector<std::string> names;
  std::vector<std::vector<uint8_t>> data;
  std::vector<MemoryFirmwareSource::Image> images;
  void add(const char* name, std::vector<uint8_t> bytes) {
    for (const std::string& n : names)
      if (n == name) return;
    names.emplace_back(name);
    data.push_back(std::move(bytes));
    images.clear();
    for (size_t i = 0; i < data.size(); ++i) images.push_back({StringView(names[i].c_str()), ConstByteView(data[i].data(), data[i].size())});
  }
};

struct Client final : IXe2GtClient {
  std::mutex mutex;
  int fail_migration_at = 0;   // the n-th create_migration fails (0: none)
  int migrations = 0, destroyed = 0, goldens = 0;
  std::vector<Gt> order;
  bool record_golden_contexts(Gt, UcAds& ads) override {
    std::lock_guard<std::mutex> guard(mutex);
    ++goldens;
    for (uint32_t c = 0; c < kUcEngineClasses; ++c) {
      if (ads.golden_context(static_cast<uint8_t>(c)).size() != 0) ads.golden_written(static_cast<uint8_t>(c));
    }
    return true;
  }
  bool create_migration(Gt gt) override {
    std::lock_guard<std::mutex> guard(mutex);
    ++migrations;
    if (migrations == fail_migration_at) return false;
    order.push_back(gt);
    return true;
  }
  void destroy_migration(Gt) override {
    std::lock_guard<std::mutex> guard(mutex);
    ++destroyed;
  }
  void stop_scheduling(Gt) override {}
  void guc_restarted(Gt) override {}
  void wedged(Gt) override {}
  bool on_guc_event(Gt, uint16_t, uint32_t, ArrayView<const uint32_t>) override { return true; }
  bool on_fast_request_failed(Gt, uint16_t, uint16_t, uint16_t, uint16_t) override { return false; }
};

// One GuC: its shim and CT model, answering SLPC, TLB requests, the hardware configuration and CLIENT_SOFT_RESET.
struct GucSide {
  FakeIntelUcGuc guc;
  FakeIntelUcCtGuc model;
  FakeIntelUcGgtt& ggtt;
  uint64_t slpc_shared = 0;
  std::vector<uint32_t> hwconfig = {70, 1, 8, 1, 1, 2};
  GucSide(FakeDriverTime& time, FakeIntelUcGgtt& memory, bool media) : guc(time, false, media), model(guc, memory), ggtt(memory) {
    guc.memory = [this](uint64_t address, uint64_t bytes) -> const uint8_t* { return ggtt.at(address, bytes); };
    guc.gt.poke(FakeIntelUcGuc::kPmintrmsk, 0x201);
    model.on_message = [this](const Message& m) {
      const uint32_t action = m.hxg[0] & 0xFFFF, type = m.hxg[0] >> 28 & 7;
      std::vector<Message> out;
      if (action == 0x3003 && (m.hxg[1] >> 8) == 0) {
        slpc_shared = m.hxg[2];
        if (uint8_t* p = ggtt.at(slpc_shared + 4, 4)) __atomic_store_n(reinterpret_cast<uint32_t*>(p), 3u, __ATOMIC_RELEASE);
      }
      if (action == 0x7000 && m.hxg.size() > 1 && m.hxg[1] != 0x100000) out.push_back(FakeIntelUcCtGuc::event(0x7001, {m.hxg[1]}));
      if (action == 0x7002) out.push_back(FakeIntelUcCtGuc::event(0x7001, {m.hxg[1]}));
      if (type == 0) out.push_back(FakeIntelUcCtGuc::reply_success(m.fence, 0));
      return out;
    };
    model.other_mmio = [this](const Dwords& r) -> Dwords {
      const uint32_t action = r[0] & 0xFFFF;
      if (action == 0x5507) return Dwords{FakeIntelUcCtGuc::kSuccess};
      if (action == 0x4100) {
        const uint32_t size = static_cast<uint32_t>(hwconfig.size() * 4);
        if (r[1] == 0 && r[2] == 0 && r[3] == 0) return {FakeIntelUcCtGuc::kSuccess | size};
        uint8_t* memory = ggtt.at(r[1] | uint64_t{r[2]} << 32, r[3]);
        if (!memory) return {FakeIntelUcCtGuc::kFailure | 1};
        std::memcpy(memory, hwconfig.data(), r[3] < size ? r[3] : size);
        return {FakeIntelUcCtGuc::kSuccess | r[3]};
      }
      return {FakeIntelUcCtGuc::kFailure | 0x30};
    };
  }
};

struct Rig {
  FakeDriverTime time;
  FakeIntelXe2Device dev;
  FakeIntelUcGgtt uc_ggtt;
  GucSide primary{time, uc_ggtt, false};
  GucSide media{time, uc_ggtt, true};
  Bar0 bar{dev, primary.guc, media.guc};
  DmaArena arena;
  Client client;
  Files files;
  MemoryFirmwareSource source{ArrayView<const MemoryFirmwareSource::Image>()};
  Xe2DeviceOptions options;
  Optional<IntelXe2Device> device;

  explicit Rig(uint32_t graphics_gmd = FakeIntelXe2Device::gmd(20, 4, 0), uint32_t media_gmd = FakeIntelXe2Device::gmd(20, 0, 0)) {
    dev.add_xe2_wells();
    dev.add_steering(0);
    dev.add_steering(kMedia);
    dev.add_ggtt(16u << 20 >> 12);
    dev.add_flr(FakeIntelXe2Device::FlrBehaviour{});
    primary.guc.gt.poke(kGmdId, graphics_gmd);
    media.guc.gt.poke(kGmdId, media_gmd);
    primary.guc.gt.poke(kXehpFuse4, 1u << 16);                 // CCS0
    media.guc.gt.poke(kGtVeboxVdboxDisable, 3u | 1u << 16);    // VCS0, VCS1, VECS0
    primary.guc.gt.poke(kFuse2, 1u << 2);                      // production hardware
    primary.guc.gt.poke(kFlatCcsLower, 1);                     // the firmware left flat CCS on
    primary.guc.gt.poke(0x138000, 135u | 18u << 16);           // RP0/RPn and RPe of both GTs for SLPC
    primary.guc.gt.poke(0x13800C, 60);
    primary.guc.gt.poke(0x138020, 75u | 12u << 16);
    primary.guc.gt.poke(0x13802C, 30);
    options.ggtt_bytes = 16u << 20;
    options.gsc_firmware = false;
    options.guc.log.crash_bytes = 16 * 1024;
    options.guc.log.event_bytes = 64 * 1024;
    options.guc.log.capture_bytes = 1024 * 1024;
  }
  void add_files(const Xe2Identity& identity) {
    for (Gt gt : {Gt::Primary, Gt::Media}) {
      Xe2UcOptions o;
      o.compute_engines = gt == Gt::Primary ? 1 : 0;
      const UcPlatform p = uc_platform(identity, gt, o);
      UcFirmware guc(arena, UcFirmwareKind::Guc);
      guc.select(p, false);
      CssSpec spec;
      spec.release = (70u << 16) | (53u << 8);
      if (guc.name()) files.add(guc.name(), make_css(spec));
      UcFirmware huc(arena, UcFirmwareKind::Huc);
      huc.select(p, false);
      if (huc.name()) files.add(huc.name(), huc.candidates().huc_css_inside_cpd ? make_huc_cpd() : make_css());
    }
  }
  IntelXe2Device& make(bool own_uc_ggtt = false) {
    source = MemoryFirmwareSource(ArrayView<const MemoryFirmwareSource::Image>(files.images.data(), files.images.size()));
    Xe2DeviceParts parts;
    parts.bar0 = &bar;
    parts.time = &time;
    parts.allocator = &arena;
    parts.firmware = &source;
    parts.client = &client;
    parts.uc_ggtt = own_uc_ggtt ? nullptr : &uc_ggtt;
    return device.emplace(parts, options);
  }
  bool clean() {
    bool ok = true;
    for (GucSide* side : {&primary, &media}) {
      for (const std::string& v : side->model.violations()) printf("  model: %s\n", v.c_str()), ok = false;
      for (const std::string& v : side->guc.violations()) printf("  guc: %s\n", v.c_str()), ok = false;
    }
    for (const std::string& v : uc_ggtt.violations()) printf("  ggtt: %s\n", v.c_str()), ok = false;
    for (const std::string& v : dev.regs.violations()) printf("  bar: %s\n", v.c_str()), ok = false;
    if (dev.protocol_errors() != 0) printf("  steering protocol errors\n"), ok = false;
    return ok;
  }
};

Xe2PciInfo lunar_lake_pci() {
  Xe2PciInfo pci;
  pci.vendor = 0x8086;
  pci.device = 0x64A0;
  pci.revision = 4;
  pci.class_code = 3;
  pci.subclass = 0;
  return pci;
}

Xe2Identity lunar_lake() {
  Xe2PciId pci{};
  (void)match_pci(kIntelVendor, 0x64A0, 3, 0, true, &pci);
  Xe2Identity id;
  CHECK(identify(pci, 4, FakeIntelXe2Device::gmd(20, 4, 0), FakeIntelXe2Device::gmd(20, 0, 0), &id) == IdentifyStatus::Ok);
  return id;
}

void test_lunar_lake() {
  Rig rig;
  rig.add_files(lunar_lake());
  IntelXe2Device& device = rig.make();
  CHECK(device.state() == DeviceState::Off && device.gt(Gt::Primary) == nullptr);
  CHECK(device.probe(lunar_lake_pci()));
  CHECK(device.state() == DeviceState::Running && device.failed_step() == DeviceStep::None);
  CHECK(device.identity().graphics_version() == 2004 && device.identity().media_version() == 2000 && !device.discrete());
  CHECK(device.gt_count() == 2 && device.gt(Gt::Primary) != nullptr && device.gt(Gt::Media) != nullptr);
  CHECK(device.gt(Gt::Primary)->state() == GtState::Running && device.gt(Gt::Media)->state() == GtState::Running);
  CHECK(device.gt(Gt::Media)->engine_mask() != 0 && (device.gt(Gt::Media)->engine_mask() & engine_bit(EngineId::Gsccs0)) == 0);
  CHECK(rig.client.order == std::vector<Gt>({Gt::Primary, Gt::Media}));
  CHECK(device.flat_ccs() && !device.preproduction() && device.stolen_memory().size == 0);
  CHECK(device.dma_address_bits() == device.identity().properties().dma_address_bits);
  CHECK(device.ggtt() != nullptr && device.ggtt()->usable_start() >= (1u << 20));
  CHECK(rig.primary.guc.gt.writes_to(kPowergateEnable).size() >= 1 && rig.media.guc.gt.writes_to(kPowergateEnable).size() >= 1);
  CHECK(!device.handle_interrupt());   // nothing pending
  CHECK(!device.probe(lunar_lake_pci()) && device.failed_step() == DeviceStep::WrongState);
  CHECK(rig.clean());

  // Suspend and resume without a power loss; after a power loss (15.3) the GGTT is written again from its copies and the GTs restart.
  CHECK(device.suspend() && device.state() == DeviceState::Suspended);
  CHECK(device.gt(Gt::Primary)->state() == GtState::Suspended && device.gt(Gt::Media)->state() == GtState::Suspended);
  CHECK(device.resume(false) && device.state() == DeviceState::Running && device.gt(Gt::Media)->state() == GtState::Running);
  CHECK(device.suspend());
  CHECK(device.resume(true) && device.state() == DeviceState::Running && device.ggtt_restores() == 1);
  CHECK(device.gt(Gt::Primary)->state() == GtState::Running && device.gt(Gt::Media)->state() == GtState::Running);
  CHECK(device.suspend() && device.state() == DeviceState::Suspended);

  // Removal: everything given back, then the FLR (GU_CNTL bit 31).
  device.fini();
  CHECK(device.state() == DeviceState::Off && device.gt(Gt::Primary) == nullptr && device.mmio() == nullptr);
  CHECK(rig.arena.live_device_allocations() == 0 && rig.uc_ggtt.live() == 0 && rig.client.destroyed == 2);
  bool flr = false;
  for (const auto& w : rig.dev.regs.writes()) flr = flr || (w.offset == kGuCntl && (w.value & 0x80000000u));
  CHECK(flr);
  CHECK(rig.clean());
}

void test_failures() {
  {
    // The media GT fails at step 17: the primary GT and the device objects are undone; a second probe works.
    Rig rig;
    rig.add_files(lunar_lake());
    rig.client.fail_migration_at = 2;
    IntelXe2Device& device = rig.make();
    CHECK(!device.probe(lunar_lake_pci()));
    CHECK(device.state() == DeviceState::Failed && device.failed_step() == DeviceStep::Gt && device.gt_failed() == Gt::Media);
    CHECK(device.gt(Gt::Primary) == nullptr && device.ggtt() == nullptr && device_step_name(device.failed_step())[0] != '?');
    CHECK(rig.arena.live_device_allocations() == 0 && rig.uc_ggtt.live() == 0 && rig.client.destroyed == 1);
    const bool again = device.probe(lunar_lake_pci());
    if (!again) printf("  second probe: %s gt %d\n", device_step_name(device.failed_step()), int(device.gt_failed()));
    CHECK(again && device.state() == DeviceState::Running);
    device.fini();
    CHECK(rig.arena.live_device_allocations() == 0 && rig.uc_ggtt.live() == 0 && rig.clean());
  }
  {
    // Not a device of this unit.
    Rig rig;
    IntelXe2Device& device = rig.make();
    Xe2PciInfo pci = lunar_lake_pci();
    pci.vendor = 0x1002;
    CHECK(!device.probe(pci) && device.failed_step() == DeviceStep::Match && device.state() == DeviceState::Failed);
    pci = lunar_lake_pci();
    pci.class_code = 4;
    CHECK(!device.probe(pci) && device.failed_step() == DeviceStep::Match);
    device.fini();
    CHECK(device.state() == DeviceState::Off);
  }
  {
    // GMD_ID reads all-ones: step 7.
    Rig rig(0xFFFFFFFFu);
    IntelXe2Device& device = rig.make();
    CHECK(!device.probe(lunar_lake_pci()) && device.failed_step() == DeviceStep::Identify && device.identify_status() == IdentifyStatus::Dead);
    CHECK(device.mmio() == nullptr);
  }
  {
    // No firmware: the primary GT fails at the GuC load; nothing is left.
    Rig rig;
    IntelXe2Device& device = rig.make(true);
    CHECK(!device.probe(lunar_lake_pci()) && device.failed_step() == DeviceStep::Gt && device.gt_failed() == Gt::Primary);
    CHECK(rig.arena.live_device_allocations() == 0);
  }
  {
    // An invalid WOPCM code in STOLEN_RESERVED: the GGTT cannot be set up.
    Rig rig;
    rig.primary.guc.gt.poke(0x1082C0, 4u << 7);
    IntelXe2Device& device = rig.make();
    CHECK(!device.probe(lunar_lake_pci()) && device.failed_step() == DeviceStep::Ggtt && rig.arena.live_device_allocations() == 0);
  }
  {
    // Pre-production hardware is reported, not refused.
    Rig rig;
    rig.add_files(lunar_lake());
    rig.primary.guc.gt.poke(kFuse2, 0);
    IntelXe2Device& device = rig.make();
    CHECK(device.probe(lunar_lake_pci()) && device.preproduction() == device.identity().properties().preproduction_detection);
    device.fini();
  }
}

void test_discrete_exits() {
  Xe2PciInfo pci;
  pci.vendor = 0x8086;
  pci.device = 0xE20B;
  pci.class_code = 3;
  pci.subclass = 0;
  pci.bar2_size = 8ull << 30;
  {
    // Battlemage: the power controller is ready, but GU_CNTL bit 7 is clear: local memory was never trained.
    Rig rig(FakeIntelXe2Device::gmd(20, 1, 0), FakeIntelXe2Device::gmd(13, 1, 0));
    rig.dev.set_pcode_handler([](const FakeIntelXe2Device::PcodeRequest&) {
      FakeIntelXe2Device::PcodeAnswer a;
      a.data0 = 1;   // init complete
      return a;
    });
    rig.dev.regs.poke(kGuCntl, 0);
    IntelXe2Device& device = rig.make();
    CHECK(!device.probe(pci) && device.failed_step() == DeviceStep::LocalMemory && device.state() == DeviceState::Failed);
    CHECK(rig.dev.pcode_commands() >= 1);
  }
  {
    // Forced survivability mode: the probe ends there, no GT exists, fini does not reset the function.
    Rig rig(FakeIntelXe2Device::gmd(20, 1, 0), FakeIntelXe2Device::gmd(13, 1, 0));
    rig.dev.set_pcode_handler([](const FakeIntelXe2Device::PcodeRequest&) {
      FakeIntelXe2Device::PcodeAnswer a;
      a.data0 = 1;
      return a;
    });
    rig.options.force_survivability = true;
    IntelXe2Device& device = rig.make();
    CHECK(device.probe(pci) && device.state() == DeviceState::Survivability && device.gt(Gt::Primary) == nullptr);
    CHECK(device.survivability() != nullptr && device.survivability()->state() == SurvivabilityState::Boot);
    const size_t before = rig.dev.regs.writes_to(kGuCntl).size();
    device.fini();
    CHECK(device.state() == DeviceState::Off && rig.dev.regs.writes_to(kGuCntl).size() == before);
    CHECK(device_state_name(DeviceState::Survivability)[0] != '?');
  }
}

}  // namespace

int main() {
  test_lunar_lake();
  test_failures();
  test_discrete_exits();
  if (g_failed != 0) {
    printf("IntelXe2DeviceTest: %d check(s) failed\n", g_failed);
    return 1;
  }
  printf("IntelXe2DeviceTest: all checks passed\n");
  return 0;
}
