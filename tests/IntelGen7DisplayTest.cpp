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

// The Gen7 display part (docs/Hardware/Intel/Gen7IvyBridgeHaswell.md sections 1, 9, 12 and 14, IntelGen7Display) on DisplayLegacy's
// machine model (tests/FakeIntelDisplayLegacyMachine.hpp) with a GT stand-in that records the scan-out allocations, the handler
// attachment and the interrupt tree, and lends DisplayLegacy a GT step that counts its calls:
//  - the scan-out rule of sections 9 and 12 per chip (uncached on Ivy Bridge, Bay Trail and Haswell without eDRAM, write-through on
//    Haswell eDRAM parts; linear or X; a pitch of a multiple of 64 bytes) and the buffer allocated by it;
//  - Ivy Bridge (Panther Point, HDMI on port B) and Haswell (Lynx Point, DisplayPort on DDI B) brought up through DisplayLegacy, the
//    plane scanning the GGTT address, the handler attached after the bring-up;
//  - DisplayLegacy's handler run from the GT's thread half: the master off and on again around it, the GT step called once, DEIIR and
//    the PCH behind it acknowledged, the service request raised once;
//  - the tree back to the GT after every path where DisplayLegacy writes DEIER = 0 (a failed bring-up, stop, suspend), and attached
//    again on resume;
//  - every refusal: a missing pointer, the Quanta board, an ID DisplayLegacy does not know, no PCH, Bay Trail's unshared sideband,
//    a failed allocation, a misaligned address, no monitor, the GT refusing the attachment, starting twice.
#include <stdint.h>
#include <stdio.h>
#include <vector>
#include "FakeIntelDisplayLegacyMachine.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Display.hpp"

using namespace hardware;
using namespace hardware::intel_gen7;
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
constexpr uint32_t kIvbDePchEvent = 1u << 28;
constexpr uint16_t kIvbMobileGt2 = 0x0166, kHswDesktopGt2 = 0x0412, kQuanta = 0x016A, kBytMesaExtra = 0x0155, kByt = 0x0F31;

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

Gen7Variant variant(uint16_t id, bool edram = false) {
  Gen7Variant v;
  CHECK(variant_of_device(id, &v));
  v.edram = edram;
  return v;
}

// DisplayLegacy's GT step: counts the calls.
class FakeGtStep final : public dlm::IGtInterrupts {
 public:
  bool gt_interrupt(uint32_t value) override {
    ++calls;
    last = value;
    return gt_event;
  }
  int calls = 0;
  uint32_t last = 0xFFFFFFFFu;
  bool gt_event = false;
};

// The GT side: allocates at `next` (or fails), the attached handler, the tree (release_tree() turns DEIER's master on).
class FakeGt final : public IIntelGen7DisplayGt {
 public:
  explicit FakeGt(drivertest::RegisterModel& mmio) : mmio_(mmio) {}
  MemStatus allocate_scanout(uint32_t bytes, uint64_t alignment, Gen7GgttObject* out, uint64_t* bus) override {
    allocations.push_back({bytes, alignment});
    if (allocate_status != MemStatus::Ok) return allocate_status;
    memory.assign(bytes, 0);
    out->ggtt = next;
    out->cpu = ByteView(memory.data(), memory.size());
    out->handle = 7;
    *bus = 0x80000000ull;
    allocated += bytes;
    return MemStatus::Ok;
  }
  void release_scanout(const Gen7GgttObject& object) override {
    releases.push_back(object.ggtt);
    allocated -= object.cpu.size();
  }
  MemStatus attach(IIntelGen7DisplayHandler& handler) override {
    ++attach_calls;
    if (attach_status != MemStatus::Ok) return attach_status;
    attached = &handler;
    display_tree = true;
    return MemStatus::Ok;
  }
  void detach() override {
    attached = nullptr;
    ++detach_calls;
  }
  MemStatus release_tree() override {
    ++release_calls;
    display_tree = false;
    mmio_.poke(kDeier, kMaster);
    return MemStatus::Ok;
  }
  dlm::IGtInterrupts* gt_interrupts() override { return &step; }

  struct Allocation {
    uint32_t bytes;
    uint64_t alignment;
  };
  std::vector<Allocation> allocations;
  std::vector<uint64_t> releases;
  std::vector<uint8_t> memory;
  MemStatus allocate_status = MemStatus::Ok, attach_status = MemStatus::Ok;
  uint32_t next = 0x01000000;
  uint64_t allocated = 0;
  IIntelGen7DisplayHandler* attached = nullptr;
  bool display_tree = false;
  int attach_calls = 0, detach_calls = 0, release_calls = 0;
  FakeGtStep step;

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

Gen7DisplayConfig base_config(FakeDisplayMachine& m, FakeGt& gt, const Gen7Variant& v) {
  Gen7DisplayConfig c;
  c.allocator = &m.allocator;
  c.registers = &m.rig.mmio;
  c.time = &m.rig.time;
  c.pci = &m.pci;
  c.device = PciAddress{0, 2, 0};
  c.variant = v;
  c.gt = &gt;
  c.max_width = 1920;
  c.max_height = 1200;
  return c;
}

// Ivy Bridge mobile with a Panther Point PCH (QM77) and an HDMI monitor on port B.
struct IvbBoard {
  IvbBoard() : m(dlm::Platform::IvyBridge, dlm::Pch::CougarPoint, true), gt(m.rig.mmio) {
    m.pci.add(0, 0x1F, 0, 0x8086, 0x1E55, 0x06, 0x01);
    m.strap_pch_hdmi(1);
    m.plug(kPinHdmiB, machine_edid(hd(), true));
    config = base_config(m, gt, variant(kIvbMobileGt2));
    config.mapper = &mapper;
  }
  FakeDisplayMachine m;
  FakeGt gt;
  FakeMapper mapper;
  Gen7DisplayConfig config;
};

void test_scanout_rule() {
  const Gen7Variant ivb = variant(kIvbMobileGt2), hsw = variant(kHswDesktopGt2), hsw_edram = variant(kHswDesktopGt2, true);
  const Gen7Variant byt = variant(kByt);
  CHECK(scanout_cache_level(ivb) == CacheLevel::Uncached && scanout_cache_level(byt) == CacheLevel::Uncached);
  CHECK(scanout_cache_level(hsw) == CacheLevel::Uncached && scanout_cache_level(hsw_edram) == CacheLevel::DisplayWriteThrough);
  CHECK(scanout_allowed(ivb, CacheLevel::Uncached, ScanoutTiling::Linear, 64));
  CHECK(scanout_allowed(ivb, CacheLevel::Uncached, ScanoutTiling::X, 7680));
  CHECK(!scanout_allowed(ivb, CacheLevel::Uncached, ScanoutTiling::Y, 7680));        // Y tiling: not for scan-out
  CHECK(!scanout_allowed(ivb, CacheLevel::Cached, ScanoutTiling::Linear, 7680));     // the LLC level: the display does not snoop
  CHECK(!scanout_allowed(ivb, CacheLevel::DisplayWriteThrough, ScanoutTiling::X, 7680));
  CHECK(!scanout_allowed(hsw, CacheLevel::DisplayWriteThrough, ScanoutTiling::X, 7680));   // write-through needs the eDRAM
  CHECK(scanout_allowed(hsw_edram, CacheLevel::DisplayWriteThrough, ScanoutTiling::X, 7680));
  CHECK(!scanout_allowed(hsw_edram, CacheLevel::Uncached, ScanoutTiling::Linear, 7680));
  CHECK(scanout_allowed(byt, CacheLevel::Uncached, ScanoutTiling::Linear, 5504));
  CHECK(!scanout_allowed(ivb, CacheLevel::Uncached, ScanoutTiling::Linear, 7680 + 32));
  CHECK(!scanout_allowed(ivb, CacheLevel::Uncached, ScanoutTiling::Linear, 0));
  CHECK(scanout_pitch(0) == 0 && scanout_pitch(1) == 64 && scanout_pitch(16) == 64 && scanout_pitch(17) == 128);
  CHECK(scanout_pitch(1366) == 5504 && scanout_pitch(1920) == 7680 && scanout_pitch(2560) == 10240);
  CHECK(scanout_pitch(0xFFFFFFFFu) == (uint64_t{0xFFFFFFFFu} * 4 + 63) / 64 * 64);   // no wrap in 64 bits
  CHECK(display_platform(ivb) == dlm::Platform::IvyBridge && display_platform(hsw) == dlm::Platform::Haswell);
  CHECK(display_platform(byt) == dlm::Platform::Valleyview);
  CHECK(::StringView(gen7_display_error_name(Gen7DisplayError::SharedSideband)) == ::StringView("sideband not shared"));
  CHECK(::StringView(gen7_display_error_name(Gen7DisplayError::NoOutputs)) == ::StringView("no display outputs"));
}

void test_ivy_bridge() {
  IvbBoard b;
  IntelGen7Display display(b.config);
  CHECK(display.device() == nullptr && !display.running());
  const Gen7DisplayError e = display.start();
  if (e != Gen7DisplayError::None) printf("  start: %s, device %s\n", gen7_display_error_name(e), dlm::legacy_display_error_name(display.device_error()));
  CHECK(e == Gen7DisplayError::None && display.running() && display.device() != nullptr);
  CHECK(display.chip().platform == dlm::Platform::IvyBridge && display.chip().pch == dlm::Pch::CougarPoint && display.chip().mobile);
  // One allocation: the buffer for 1920x1200 at the 64-byte pitch, at least page aligned, uncached on Ivy Bridge.
  CHECK(b.gt.allocations.size() == 1);
  if (!b.gt.allocations.empty()) {
    CHECK(b.gt.allocations[0].bytes == 7680u * 1200u && display.scanout_bytes() == 7680u * 1200u);
    CHECK(b.gt.allocations[0].alignment >= 4096 && (b.gt.allocations[0].alignment & (b.gt.allocations[0].alignment - 1)) == 0);
  }
  CHECK(display.scanout_cache() == CacheLevel::Uncached);
  CHECK(b.mapper.physical == 0x80000000ull && b.mapper.length == 7680u * 1200u && display.write_combining());
  CHECK(display.scanout_ggtt() == 0x01000000);
  // The picture: the HDMI monitor's mode, plane A scanning the allocated address at the 64-byte pitch, linear.
  dlm::IntelDisplayLegacyDisplayDevice* device = display.device();
  CHECK(device && device->width() == 1920 && device->height() == 1080);
  CHECK((b.m.plane_surface(0) & 0xFFFFF000u) == 0x01000000u && b.m.plane_stride(0) == 7680);
  CHECK((b.m.plane_control(0) & (1u << 10)) == 0);
  // A second mode set reuses the buffer.
  dlm::ScanoutMemory memory;
  CHECK(display.scanout(&memory) && memory.ggtt == 0x01000000u && memory.cpu.size() == 7680u * 1200u && b.gt.allocations.size() == 1);
  // The handler attached after the bring-up (DEIER with the master on).
  CHECK(b.gt.attached == &display && b.gt.display_tree && b.gt.attach_calls == 1 && b.gt.release_calls == 0);
  CHECK((b.m.rig.mmio.peek(kDeier) & kMaster) != 0);

  // Section 14's handler in DisplayLegacy's order from the GT's thread half: nothing pending, the GT step still called once.
  b.m.rig.mmio.poke(kDeiir, 0);
  CHECK(!display.display_interrupt());
  CHECK(b.gt.step.calls == 1 && b.gt.step.last == 0);
  CHECK(!display.take_service_request());
  // A GT event alone: the interrupt is the device's, no display service needed... but DisplayLegacy reports it as ours.
  b.gt.step.gt_event = true;
  CHECK(display.display_interrupt());
  b.gt.step.gt_event = false;
  (void)display.take_service_request();
  // A port B hotplug through the PCH: DEIIR and SDEIIR acknowledged, the master turned off and back on, the service asked for once.
  b.m.rig.mmio.poke(kSdeiir, 1u << 21);   // CPT: port B hotplug
  b.m.rig.mmio.poke(kDeiir, kIvbDePchEvent);
  b.m.rig.mmio.clear_log();
  CHECK(display.display_interrupt());
  CHECK(!b.m.rig.mmio.writes_to(kDeiir).empty() && !b.m.rig.mmio.writes_to(kSdeiir).empty());
  const auto deier_writes = b.m.rig.mmio.writes_to(kDeier);
  CHECK(deier_writes.size() >= 2);
  if (deier_writes.size() >= 2) {
    CHECK((deier_writes.front() & kMaster) == 0);   // step 1: the master off
    CHECK((deier_writes.back() & kMaster) != 0);    // step 5: restored
  }
  CHECK(b.gt.step.calls == 3);
  CHECK(display.take_service_request());
  CHECK(!display.take_service_request());   // once
  (void)display.service();
  CHECK(display.device() != nullptr && device->connected(device->primary_connector()));

  // Suspend: detached, DisplayLegacy's interrupts off, the tree back to the GT. Resume: attached again.
  CHECK(display.suspend() == Gen7DisplayError::None);
  CHECK(b.gt.attached == nullptr && !b.gt.display_tree && b.gt.release_calls == 1);
  CHECK(display.suspend() == Gen7DisplayError::WrongState);   // already
  CHECK(display.resume() == Gen7DisplayError::None);
  CHECK(b.gt.attached == &display && b.gt.display_tree && b.gt.attach_calls == 2);
  CHECK(display.resume() == Gen7DisplayError::WrongState);    // already
  CHECK(display.after_gt_reset() == Gen7DisplayError::None);

  // Stop: detached, DisplayLegacy's DEIER = 0, the tree back; the buffer stays allocated while the planes may read it.
  display.stop();
  CHECK(!display.running() && display.device() == nullptr && b.gt.attached == nullptr && !b.gt.display_tree);
  CHECK(b.gt.release_calls == 2 && (b.m.rig.mmio.peek(kDeier) & kMaster) != 0);
  CHECK(b.gt.releases.empty() && b.gt.allocated == 7680u * 1200u);
  CHECK(display.suspend() == Gen7DisplayError::WrongState && display.resume() == Gen7DisplayError::WrongState);
  CHECK(display.after_gt_reset() == Gen7DisplayError::WrongState);
  CHECK(!display.service());
  CHECK(b.m.rig.mmio.violations().empty());
}

// Haswell with a Lynx Point PCH and a DisplayPort monitor on DDI B; with eDRAM the buffer is write-through.
void test_haswell() {
  for (const bool edram : {false, true}) {
    FakeDisplayMachine m(dlm::Platform::Haswell, dlm::Pch::LynxPointH);
    m.pci.add(0, 0x1F, 0, 0x8086, 0x8C4F, 0x06, 0x01);   // QM87
    m.strap_ddi(true, false, false, false);
    m.attach_dp(1, 4, machine_edid(hd(), false));
    FakeGt gt(m.rig.mmio);
    Gen7DisplayConfig config = base_config(m, gt, variant(kHswDesktopGt2, edram));
    IntelGen7Display display(config);
    const Gen7DisplayError e = display.start();
    if (e != Gen7DisplayError::None) printf("  hsw start: %s, device %s\n", gen7_display_error_name(e), dlm::legacy_display_error_name(display.device_error()));
    CHECK(e == Gen7DisplayError::None);
    CHECK(display.chip().platform == dlm::Platform::Haswell && display.chip().pch == dlm::Pch::LynxPointH);
    CHECK(display.scanout_cache() == (edram ? CacheLevel::DisplayWriteThrough : CacheLevel::Uncached));
    dlm::IntelDisplayLegacyDisplayDevice* device = display.device();
    CHECK(device && device->width() == 1920);
    CHECK((m.plane_surface(0) & 0xFFFFF000u) == 0x01000000u);
    CHECK(gt.attached == &display && !display.write_combining());   // no mapper: the view stays write-back
    display.stop();
    CHECK(gt.release_calls == 1 && gt.attached == nullptr);
  }
}

void test_buffer_released_on_destruction() {
  IvbBoard b;
  {
    IntelGen7Display display(b.config);
    CHECK(display.start() == Gen7DisplayError::None);
  }
  CHECK(b.gt.allocations.size() == 1 && b.gt.releases.size() == 1 && b.gt.allocated == 0);
  CHECK(b.gt.releases.empty() || b.gt.releases[0] == 0x01000000);
  CHECK(b.gt.attached == nullptr && b.gt.release_calls == 1);
}

void test_refusals() {
  {  // A missing pointer or a size of 0: nothing touched.
    IvbBoard b;
    b.config.gt = nullptr;
    IntelGen7Display display(b.config);
    CHECK(display.start() == Gen7DisplayError::BadConfig && display.last_error() == Gen7DisplayError::BadConfig);
    IvbBoard c;
    c.config.max_height = 0;
    IntelGen7Display other(c.config);
    CHECK(other.start() == Gen7DisplayError::BadConfig && c.gt.release_calls == 0 && c.gt.allocations.empty());
    IvbBoard d;
    d.config.pci = nullptr;
    IntelGen7Display third(d.config);
    CHECK(third.start() == Gen7DisplayError::BadConfig);
    IvbBoard f;
    f.config.registers = nullptr;
    IntelGen7Display fourth(f.config);
    CHECK(fourth.start() == Gen7DisplayError::BadConfig);
  }
  {  // The Quanta board (section 1): no outputs, nothing touched.
    IvbBoard b;
    Gen7Variant quanta = variant(kQuanta);
    quanta.no_display = true;
    b.config.variant = quanta;
    IntelGen7Display display(b.config);
    CHECK(display.start() == Gen7DisplayError::NoOutputs && b.gt.allocations.empty() && b.gt.attach_calls == 0);
    CHECK(b.gt.release_calls == 0);
  }
  {  // Mesa's extra Bay Trail ID is not in DisplayLegacy's table; Bay Trail without a shared sideband is refused.
    IvbBoard b;
    b.config.variant = variant(kBytMesaExtra);
    IntelGen7Display display(b.config);
    CHECK(display.start() == Gen7DisplayError::NotIdentified && b.gt.allocations.empty());
    IvbBoard c;
    c.config.variant = variant(kByt);
    IntelGen7Display other(c.config);
    CHECK(other.start() == Gen7DisplayError::SharedSideband && c.gt.attach_calls == 0 && c.gt.release_calls == 0);
  }
  {  // No PCH: the ISA bridge is not a known one.
    FakeDisplayMachine m(dlm::Platform::IvyBridge, dlm::Pch::CougarPoint, true);
    m.pci.add(0, 0x1F, 0, 0x8086, 0x2916, 0x06, 0x01);   // an ICH9 bridge
    FakeGt gt(m.rig.mmio);
    IntelGen7Display display(base_config(m, gt, variant(kIvbMobileGt2)));
    CHECK(display.start() == Gen7DisplayError::NoPch && gt.allocations.empty() && gt.attached == nullptr);
  }
  {  // No monitor: DisplayLegacy's NoDisplay; nothing attached, the tree back to the GT after its DEIER = 0.
    FakeDisplayMachine m(dlm::Platform::IvyBridge, dlm::Pch::CougarPoint, true);
    m.pci.add(0, 0x1F, 0, 0x8086, 0x1E55, 0x06, 0x01);
    FakeGt gt(m.rig.mmio);
    m.rig.mmio.poke(kDeier, kMaster);
    IntelGen7Display display(base_config(m, gt, variant(kIvbMobileGt2)));
    CHECK(display.start() == Gen7DisplayError::Device && display.device_error() == dlm::LegacyDisplayError::NoDisplay);
    CHECK(!display.running() && display.device() == nullptr && gt.attached == nullptr && gt.attach_calls == 0);
    CHECK(gt.release_calls == 1 && (m.rig.mmio.peek(kDeier) & kMaster) != 0);
    CHECK(gt.allocated == 0);
  }
  {  // The allocation fails: NoScanout, nothing left allocated, the tree restored.
    IvbBoard b;
    b.gt.allocate_status = MemStatus::NoSpace;
    IntelGen7Display display(b.config);
    CHECK(display.start() == Gen7DisplayError::Device && display.device_error() == dlm::LegacyDisplayError::NoScanout);
    CHECK(b.gt.allocations.size() >= 1 && b.gt.allocated == 0 && b.gt.attached == nullptr && b.gt.release_calls == 1);
  }
  {  // An address off the plane's alignment (an IOMMU in use asks for more than a page): refused and released.
    IvbBoard b;
    b.config.vtd = true;
    b.gt.next = 0x01001000;
    IntelGen7Display display(b.config);
    CHECK(display.start() == Gen7DisplayError::Device && display.device_error() == dlm::LegacyDisplayError::NoScanout);
    CHECK(!b.gt.allocations.empty() && b.gt.allocated == 0 && b.gt.releases.size() == b.gt.allocations.size());
    CHECK(b.gt.allocations.empty() || b.gt.allocations[0].alignment > 4096);
  }
  {  // A picture too large for a 32-bit object: refused before the GT is asked.
    IvbBoard b;
    b.config.max_width = 65536;
    b.config.max_height = 65536;
    IntelGen7Display display(b.config);
    CHECK(display.start() == Gen7DisplayError::Device && b.gt.allocations.empty());
  }
  {  // The GT refuses the attachment: the device shut down, the tree restored, the buffer kept for nobody... and released.
    IvbBoard b;
    b.gt.attach_status = MemStatus::Busy;
    IntelGen7Display display(b.config);
    CHECK(display.start() == Gen7DisplayError::Gt && display.gt_status() == MemStatus::Busy);
    CHECK(!display.running() && b.gt.attached == nullptr && b.gt.release_calls == 1 && b.gt.allocated == 0);
    CHECK((b.m.rig.mmio.peek(kDeier) & kMaster) != 0);
  }
  {  // Started twice: refused, the first stays.
    IvbBoard b;
    IntelGen7Display display(b.config);
    CHECK(display.start() == Gen7DisplayError::None);
    CHECK(display.start() == Gen7DisplayError::WrongState && display.running() && b.gt.attached == &display);
  }
  {  // The GT refuses the attachment on resume: the tree stays the GT's, the display keeps running without its handler.
    IvbBoard b;
    IntelGen7Display display(b.config);
    CHECK(display.start() == Gen7DisplayError::None);
    CHECK(display.suspend() == Gen7DisplayError::None);
    b.gt.attach_status = MemStatus::NotReady;
    CHECK(display.resume() == Gen7DisplayError::Gt && display.gt_status() == MemStatus::NotReady);
    CHECK(b.gt.attached == nullptr && !b.gt.display_tree && b.gt.release_calls == 2);
    b.gt.attach_status = MemStatus::Ok;
    CHECK(display.suspend() == Gen7DisplayError::None && b.gt.release_calls == 3);   // without its handler: no detach needed
    CHECK(display.resume() == Gen7DisplayError::None && b.gt.attached == &display);
  }
}

}  // namespace

int main() {
  test_scanout_rule();
  test_ivy_bridge();
  test_haswell();
  test_buffer_released_on_destruction();
  test_refusals();
  if (g_failed) {
    printf("IntelGen7DisplayTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelGen7DisplayTest: all passed\n");
  return 0;
}
