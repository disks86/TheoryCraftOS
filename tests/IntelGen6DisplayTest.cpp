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

// The Sandy Bridge display part (docs/Hardware/Intel/Gen6SandyBridge.md sections 12 and 14.4, IntelGen6Display) on DisplayLegacy's
// machine model (tests/FakeIntelDisplayLegacyMachine.hpp: a mobile Sandy Bridge with a Cougar Point PCH and an HDMI monitor on port B)
// and a GT stand-in that records the GGTT binds, the interrupt attachment and DEIER's master bit:
//  - the scan-out rule of section 12 (uncached, X or linear, a pitch of a multiple of 64 bytes) and the buffer bound by it;
//  - identification (the device ID, the PCH from the ISA bridge) and every refusal;
//  - the bring-up through DisplayLegacy, the plane scanning the bound GGTT address, the handler attached to the shared interrupt;
//  - the display half of 14.4 step 3 (DEIIR and the PCH behind it handled, the thread half asked for);
//  - the master bit back on after every path where DisplayLegacy writes DEIER = 0 (a failed bring-up, stop, suspend);
//  - a failed bind, a misaligned address, no monitor: the buffer given back, nothing attached.
#include <stdint.h>
#include <stdio.h>
#include <vector>
#include "FakeIntelDisplayLegacyMachine.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen6SandyBridge/IntelGen6Display.hpp"

using namespace hardware;
using namespace hardware::intel_gen6;
using intel_mem::CacheLevel;
using intel_mem::MemStatus;
using namespace intel_display_legacy_test;
namespace dlm = hardware::intel_display_legacy;

static int g_failed = 0;
#define CHECK(...)                                                     \
  do {                                                                 \
    if (!(__VA_ARGS__)) {                                              \
      printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__);          \
      __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED);              \
    }                                                                  \
  } while (0)

namespace {

constexpr uint8_t kPinHdmiB = 5;
constexpr uint32_t kDeier = 0x4400C, kDeiir = 0x44008, kSdeiir = 0xC4008;
constexpr uint32_t kMaster = 1u << 31;
constexpr uint32_t kIlkDePchEvent = 1u << 21;
constexpr uint16_t kSnbMobileGt2 = 0x0126;

dlm::DisplayMode hd() {
  dlm::DisplayMode m;
  m.clock_khz = 148500;
  m.hdisplay = 1920;
  m.hsync_start = 2008;
  m.hsync_end = 2052;
  m.htotal = 2200;
  m.vdisplay = 1080;
  m.vsync_start = 1084;
  m.vsync_end = 1089;
  m.vtotal = 1125;
  m.hsync_positive = m.vsync_positive = true;
  return m;
}

// The GT side: binds at `next` (or fails), the attached handler, DEIER's master bit read-modify-written on the machine's BAR.
class FakeGt final : public IIntelGen6DisplayGt {
 public:
  explicit FakeGt(drivertest::RegisterModel& mmio) : mmio_(mmio) {}
  MemStatus bind_scanout(uint64_t physical, uint64_t bytes, const intel_mem::GgttPlacement& placement, uint64_t* address) override {
    binds.push_back({physical, bytes, placement});
    if (bind_status != MemStatus::Ok) return bind_status;
    *address = next;
    bound += bytes;
    return MemStatus::Ok;
  }
  MemStatus unbind_scanout(uint64_t address, uint64_t bytes) override {
    unbinds.push_back({address, bytes});
    bound -= bytes;
    return MemStatus::Ok;
  }
  void attach_display(IIntelGen6DisplayInterrupt* display) override {
    attached = display;
    ++attach_calls;
  }
  MemStatus set_master(bool on) override {
    const uint32_t v = static_cast<uint32_t>(mmio_.peek(kDeier));
    mmio_.poke(kDeier, on ? (v | kMaster) : (v & ~kMaster));
    ++master_calls;
    return MemStatus::Ok;
  }
  struct Bind {
    uint64_t physical, bytes;
    intel_mem::GgttPlacement placement;
  };
  struct Unbind {
    uint64_t address, bytes;
  };
  std::vector<Bind> binds;
  std::vector<Unbind> unbinds;
  MemStatus bind_status = MemStatus::Ok;
  uint64_t next = 0x01000000;
  uint64_t bound = 0;
  IIntelGen6DisplayInterrupt* attached = nullptr;
  int attach_calls = 0, master_calls = 0;

 private:
  drivertest::RegisterModel& mmio_;
};

class FakeMapper final : public IRegisterMapper {
 public:
  bool map_registers(uint64_t, uint64_t, MmioRegion*) override { return false; }
  bool combine_writes(uint64_t physical, uint64_t length) override {
    this->physical = physical;
    this->length = length;
    return combine;
  }
  bool combine = true;
  uint64_t physical = 0, length = 0;
};

struct Board {
  Board() : m(dlm::Platform::SandyBridge, dlm::Pch::CougarPoint, true), gt(m.rig.mmio) {
    m.pci.add(0, 0x1F, 0, 0x8086, 0x1C49, 0x06, 0x01);   // the Cougar Point LPC bridge (HM65)
    m.strap_pch_hdmi(1);
    m.plug(kPinHdmiB, machine_edid(hd(), true));
    config.allocator = &m.allocator;
    config.registers = &m.rig.mmio;
    config.time = &m.rig.time;
    config.pci = &m.pci;
    config.device = PciAddress{0, 2, 0};
    config.device_id = kSnbMobileGt2;
    config.gt = &gt;
    config.mapper = &mapper;
    config.max_width = 1920;
    config.max_height = 1200;
  }
  FakeDisplayMachine m;
  FakeGt gt;
  FakeMapper mapper;
  Gen6DisplayConfig config;
};

void test_scanout_rule() {
  CHECK(scanout_allowed(CacheLevel::Uncached, ScanoutTiling::Linear, 64));
  CHECK(scanout_allowed(CacheLevel::Uncached, ScanoutTiling::X, 7680));
  CHECK(!scanout_allowed(CacheLevel::Uncached, ScanoutTiling::Y, 7680));       // Y tiling: not for scan-out
  CHECK(!scanout_allowed(CacheLevel::Cached, ScanoutTiling::Linear, 7680));    // the LLC level: the display does not snoop
  CHECK(!scanout_allowed(CacheLevel::DisplayWriteThrough, ScanoutTiling::X, 7680));
  CHECK(!scanout_allowed(CacheLevel::Uncached, ScanoutTiling::Linear, 7680 + 32));
  CHECK(!scanout_allowed(CacheLevel::Uncached, ScanoutTiling::Linear, 0));
  CHECK(scanout_pitch(0) == 0 && scanout_pitch(1) == 64 && scanout_pitch(16) == 64 && scanout_pitch(17) == 128);
  CHECK(scanout_pitch(1366) == 5504 && scanout_pitch(1920) == 7680 && scanout_pitch(2560) == 10240);
  CHECK(scanout_pitch(0xFFFFFFFFu) == (uint64_t{0xFFFFFFFFu} * 4 + 63) / 64 * 64);   // no wrap in 64 bits
  CHECK(::StringView(gen6_display_error_name(Gen6DisplayError::NoPch)) == ::StringView("no PCH"));
}

void test_bring_up() {
  Board b;
  IntelGen6Display display(b.config);
  CHECK(display.device() == nullptr && !display.running());
  const Gen6DisplayError e = display.start();
  if (e != Gen6DisplayError::None) printf("  start: %s, device %s\n", gen6_display_error_name(e), dlm::legacy_display_error_name(display.device_error()));
  CHECK(e == Gen6DisplayError::None && display.running() && display.device() != nullptr);
  CHECK(display.chip().platform == dlm::Platform::SandyBridge && display.chip().pch == dlm::Pch::CougarPoint && display.chip().mobile);
  // One bind: uncached, mappable, linear, the buffer for 1920x1200 at the 64-byte pitch.
  CHECK(b.gt.binds.size() == 1);
  if (!b.gt.binds.empty()) {
    const FakeGt::Bind& bind = b.gt.binds[0];
    CHECK(bind.placement.cache == CacheLevel::Uncached && bind.placement.mappable);
    CHECK(bind.placement.alignment >= 4096 && (bind.placement.alignment & (bind.placement.alignment - 1)) == 0);
    CHECK(bind.bytes == 7680u * 1200u && display.scanout_bytes() == bind.bytes);
    CHECK(b.mapper.physical == bind.physical && b.mapper.length == bind.bytes && display.write_combining());
  }
  CHECK(display.scanout_ggtt() == 0x01000000);
  // The picture: the HDMI monitor's mode, plane A scanning the bound address at the 64-byte pitch.
  dlm::IntelDisplayLegacyDisplayDevice* device = display.device();
  CHECK(device && device->width() == 1920 && device->height() == 1080);
  CHECK((b.m.plane_surface(0) & 0xFFFFF000u) == 0x01000000u && b.m.plane_stride(0) == 7680);
  CHECK((b.m.plane_control(0) & (1u << 10)) == 0);   // linear
  // A second mode set reuses the buffer.
  dlm::ScanoutMemory memory;
  CHECK(display.scanout(&memory) && memory.ggtt == 0x01000000u && memory.cpu.size() == 7680u * 1200u && b.gt.binds.size() == 1);
  // Attached to the shared interrupt, the master on.
  CHECK(b.gt.attached == &display);
  CHECK((b.m.rig.mmio.peek(kDeier) & kMaster) != 0);

  // 14.4 step 3: the GT routine turned the master off; the display handles DEIIR (and the PCH behind it) and asks for its thread half.
  b.m.rig.mmio.poke(kDeier, b.m.rig.mmio.peek(kDeier) & ~uint64_t{kMaster});
  b.m.rig.mmio.poke(kDeiir, 0);
  CHECK(!display.display_interrupt());
  CHECK(!display.take_service_request());
  b.m.rig.mmio.poke(kSdeiir, 1u << 21);   // CPT: port B hotplug
  b.m.rig.mmio.poke(kDeiir, kIlkDePchEvent);
  b.m.rig.mmio.clear_log();
  CHECK(display.display_interrupt());
  CHECK(!b.m.rig.mmio.writes_to(kDeiir).empty() && !b.m.rig.mmio.writes_to(kSdeiir).empty());   // both acknowledged
  CHECK((b.m.rig.mmio.peek(kDeier) & kMaster) == 0);   // the master stays the GT routine's: it was off and stays off
  CHECK(display.take_service_request());
  CHECK(!display.take_service_request());   // once
  (void)display.service();
  CHECK(display.device() != nullptr && device->connected(device->primary_connector()));
  b.m.rig.mmio.poke(kDeier, b.m.rig.mmio.peek(kDeier) | kMaster);

  // Suspend detaches and keeps the master on; resume attaches again.
  const int attaches = b.gt.attach_calls;
  CHECK(display.suspend() == Gen6DisplayError::None);
  CHECK(b.gt.attached == nullptr && b.gt.attach_calls == attaches + 1 && (b.m.rig.mmio.peek(kDeier) & kMaster) != 0);
  CHECK(display.resume() == Gen6DisplayError::None);
  CHECK(b.gt.attached == &display && (b.m.rig.mmio.peek(kDeier) & kMaster) != 0);
  CHECK(display.after_gt_reset() == Gen6DisplayError::None);

  // Stop: detached, DisplayLegacy's DEIER = 0 followed by the master on again; the buffer stays bound while the planes may read it.
  display.stop();
  CHECK(!display.running() && display.device() == nullptr && b.gt.attached == nullptr);
  CHECK((b.m.rig.mmio.peek(kDeier) & kMaster) != 0);
  CHECK(b.gt.unbinds.empty() && b.gt.bound == 7680u * 1200u);
  CHECK(display.suspend() == Gen6DisplayError::WrongState && display.resume() == Gen6DisplayError::WrongState);
  CHECK(display.after_gt_reset() == Gen6DisplayError::WrongState);
  CHECK(b.m.rig.mmio.violations().empty());
}

void test_buffer_released_on_destruction() {
  Board b;
  {
    IntelGen6Display display(b.config);
    CHECK(display.start() == Gen6DisplayError::None);
  }
  CHECK(b.gt.binds.size() == 1 && b.gt.unbinds.size() == 1 && b.gt.bound == 0);
  CHECK(b.gt.unbinds.empty() || b.gt.unbinds[0].address == 0x01000000);
}

void test_write_back_view() {
  Board b;
  b.mapper.combine = false;
  IntelGen6Display display(b.config);
  CHECK(display.start() == Gen6DisplayError::None && !display.write_combining());
  Board c;
  c.config.mapper = nullptr;
  IntelGen6Display other(c.config);
  CHECK(other.start() == Gen6DisplayError::None && !other.write_combining());
}

void test_refusals() {
  {  // A missing pointer or a size of 0: nothing touched.
    Board b;
    b.config.gt = nullptr;
    IntelGen6Display display(b.config);
    CHECK(display.start() == Gen6DisplayError::BadConfig && display.last_error() == Gen6DisplayError::BadConfig);
    Board c;
    c.config.max_height = 0;
    IntelGen6Display other(c.config);
    CHECK(other.start() == Gen6DisplayError::BadConfig && c.gt.master_calls == 0 && c.gt.binds.empty());
    Board d;
    d.config.pci = nullptr;
    IntelGen6Display third(d.config);
    CHECK(third.start() == Gen6DisplayError::BadConfig);
  }
  {  // Not a Sandy Bridge display: an Ivy Bridge ID, an unknown ID.
    for (uint16_t id : {uint16_t{0x0166}, uint16_t{0x1234}}) {
      Board b;
      b.config.device_id = id;
      IntelGen6Display display(b.config);
      CHECK(display.start() == Gen6DisplayError::NotSandyBridge && b.gt.binds.empty() && b.gt.attached == nullptr);
      CHECK(b.gt.master_calls == 1);
    }
  }
  {  // No PCH: the ISA bridge is not a known one.
    FakeDisplayMachine m(dlm::Platform::SandyBridge, dlm::Pch::CougarPoint, true);
    FakeGt gt(m.rig.mmio);
    Gen6DisplayConfig config;
    config.allocator = &m.allocator;
    config.registers = &m.rig.mmio;
    config.time = &m.rig.time;
    config.pci = &m.pci;
    config.device_id = kSnbMobileGt2;
    config.gt = &gt;
    m.pci.add(0, 0x1F, 0, 0x8086, 0x2916, 0x06, 0x01);   // an ICH9 bridge
    IntelGen6Display display(config);
    CHECK(display.start() == Gen6DisplayError::NoPch && gt.binds.empty() && gt.attached == nullptr);
  }
  {  // No monitor: DisplayLegacy's NoDisplay; nothing attached, the master on again after its DEIER = 0.
    FakeDisplayMachine m(dlm::Platform::SandyBridge, dlm::Pch::CougarPoint, true);
    m.pci.add(0, 0x1F, 0, 0x8086, 0x1C49, 0x06, 0x01);
    FakeGt gt(m.rig.mmio);
    Gen6DisplayConfig config;
    config.allocator = &m.allocator;
    config.registers = &m.rig.mmio;
    config.time = &m.rig.time;
    config.pci = &m.pci;
    config.device_id = kSnbMobileGt2;
    config.gt = &gt;
    m.rig.mmio.poke(kDeier, kMaster);
    IntelGen6Display display(config);
    CHECK(display.start() == Gen6DisplayError::Device && display.device_error() == dlm::LegacyDisplayError::NoDisplay);
    CHECK(!display.running() && display.device() == nullptr && gt.attached == nullptr);
    CHECK((m.rig.mmio.peek(kDeier) & kMaster) != 0);
    CHECK(gt.bound == 0);
  }
  {  // The bind fails: NoScanout, nothing left bound.
    Board b;
    b.gt.bind_status = MemStatus::NoSpace;
    IntelGen6Display display(b.config);
    CHECK(display.start() == Gen6DisplayError::Device && display.device_error() == dlm::LegacyDisplayError::NoScanout);
    CHECK(b.gt.binds.size() >= 1 && b.gt.bound == 0 && b.gt.attached == nullptr && (b.m.rig.mmio.peek(kDeier) & kMaster) != 0);
  }
  {  // An address off the plane's alignment (an IOMMU in use asks for 256 KiB), or past 4 GiB: refused and unbound.
    for (uint64_t address : {uint64_t{0x01001000}, uint64_t{0x1'0000'0000}}) {
      Board b;
      b.config.vtd = true;
      b.gt.next = address;
      IntelGen6Display display(b.config);
      CHECK(display.start() == Gen6DisplayError::Device && display.device_error() == dlm::LegacyDisplayError::NoScanout);
      CHECK(!b.gt.binds.empty() && b.gt.bound == 0 && b.gt.unbinds.size() == b.gt.binds.size());
    }
  }
  {  // Started twice: refused, the first stays.
    Board b;
    IntelGen6Display display(b.config);
    CHECK(display.start() == Gen6DisplayError::None);
    CHECK(display.start() == Gen6DisplayError::WrongState && display.running() && b.gt.attached == &display);
  }
}

}  // namespace

int main() {
  test_scanout_rule();
  test_bring_up();
  test_buffer_released_on_destruction();
  test_write_back_view();
  test_refusals();
  if (g_failed) {
    printf("IntelGen6DisplayTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelGen6DisplayTest: all passed\n");
  return 0;
}
