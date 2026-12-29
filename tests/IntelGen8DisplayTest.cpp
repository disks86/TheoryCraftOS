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

// The Gen8 display part (docs/Hardware/Intel/Gen8Broadwell.md 7 step 3, 12, 14.4) on DisplayLegacy's machine model
// (tests/FakeIntelDisplayLegacyMachine.hpp: a Broadwell ULT with a Wildcat Point LP PCH and a DisplayPort monitor on DDI B), with a fake
// GT link: the firmware planes read for 7 step 3 on both platforms (linear, X-tiled with offsets, several pipes, the address-space
// bound, a dead device), the section 12 scan-out rule, the bring-up (the master register taken from the GT, the GT's interrupt half
// handed to the display, one write-through mappable bind), the 14.4 handler order through the GT's half, suspend and resume, stop
// giving the master register back, and every refusal leaving nothing bound and the GT standalone.
#include <stdint.h>
#include <stdio.h>
#include <vector>
#include "FakeIntelDisplayLegacyMachine.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8Display.hpp"

using namespace hardware;
using namespace hardware::intel_gen8;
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

constexpr uint32_t kMasterIrq = 0x44200, kMasterEnable = 1u << 31;
constexpr uint32_t kMasterGt0 = 1u << 0;
constexpr uint16_t kBdwUltGt2 = 0x1616, kChv = 0x22b0;
constexpr uint64_t kPitch3840 = 15360, kBuffer = 15360ull * 2160ull;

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

// The GT's interrupt half: records the master values the display handler passes.
class FakeGtInterrupts final : public dlm::IGtInterrupts {
 public:
  bool gt_interrupt(uint32_t value) override {
    values.push_back(value);
    return (value & 0x7Fu) != 0;
  }
  std::vector<uint32_t> values;
};

// The GT side: binds at `next` (or fails), the master register handed over on the machine's BAR as IntelGen8Interrupts does.
class FakeGt final : public IIntelGen8DisplayGt {
 public:
  explicit FakeGt(drivertest::RegisterModel& mmio) : mmio_(mmio) {}
  MemStatus bind_scanout(uint64_t physical, uint64_t bytes, const intel_mem::GgttPlacement& placement, uint64_t* address) override {
    binds.push_back({physical, bytes, placement});
    if (bind_status != MemStatus::Ok) return bind_status;
    *address = next;
    bound += bytes;
    return MemStatus::Ok;
  }
  MemStatus unbind_scanout(uint64_t address) override {
    unbinds.push_back(address);
    if (!binds.empty()) bound -= binds.back().bytes;
    return MemStatus::Ok;
  }
  dlm::IGtInterrupts& gt_interrupts() override { return irq; }
  MemStatus set_standalone_interrupts(bool on) override {
    calls.push_back(on);
    if (dead) return MemStatus::Dead;
    standalone = on;
    mmio_.poke(kMasterIrq, on ? kMasterEnable : 0);
    return MemStatus::Ok;
  }
  struct Bind {
    uint64_t physical, bytes;
    intel_mem::GgttPlacement placement;
  };
  std::vector<Bind> binds;
  std::vector<uint64_t> unbinds;
  std::vector<bool> calls;
  MemStatus bind_status = MemStatus::Ok;
  uint64_t next = 0x01000000;
  uint64_t bound = 0;
  bool standalone = true, dead = false;
  FakeGtInterrupts irq;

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
  explicit Board(bool monitor = true) : m(dlm::Platform::Broadwell, dlm::Pch::LynxPointLp, true, true), gt(m.rig.mmio) {
    m.pci.add(0, 0x1F, 0, 0x8086, 0x9CC3, 0x06, 0x01);   // the Wildcat Point LP LPC bridge
    m.strap_ddi(true, false, false, false);
    if (monitor) m.attach_dp(1, 4, machine_edid(hd(), false));
    config.allocator = &m.allocator;
    config.registers = &m.rig.mmio;
    config.time = &m.rig.time;
    config.pci = &m.pci;
    config.device = PciAddress{0, 2, 0};
    config.device_id = kBdwUltGt2;
    config.mapper = &mapper;
  }
  FakeDisplayMachine m;
  FakeGt gt;
  FakeMapper mapper;
  Gen8DisplayConfig config;
};

void test_scanout_rule() {
  CHECK(scanout_allowed(CacheLevel::DisplayWriteThrough, ScanoutTiling::Linear, 64));
  CHECK(scanout_allowed(CacheLevel::DisplayWriteThrough, ScanoutTiling::X, 7680));
  CHECK(!scanout_allowed(CacheLevel::DisplayWriteThrough, ScanoutTiling::Y, 7680));   // Y-tiled scan-out arrives with Gen9
  CHECK(!scanout_allowed(CacheLevel::Cached, ScanoutTiling::Linear, 7680));           // not the display level
  CHECK(!scanout_allowed(CacheLevel::Uncached, ScanoutTiling::Linear, 7680));
  CHECK(!scanout_allowed(CacheLevel::DisplayWriteThrough, ScanoutTiling::Linear, 7680 + 32));
  CHECK(!scanout_allowed(CacheLevel::DisplayWriteThrough, ScanoutTiling::Linear, 0));
  CHECK(scanout_pitch(0) == 0 && scanout_pitch(1) == 64 && scanout_pitch(16) == 64 && scanout_pitch(17) == 128);
  CHECK(scanout_pitch(1920) == 7680 && scanout_pitch(3840) == kPitch3840);
  CHECK(scanout_pitch(0xFFFFFFFFu) == (uint64_t{0xFFFFFFFFu} * 4 + 63) / 64 * 64);   // no wrap in 64 bits
  CHECK(::StringView(gen8_display_error_name(Gen8DisplayError::NoPch)) == ::StringView("no PCH"));
  CHECK(::StringView(gen8_display_error_name(Gen8DisplayError::NotGen8)) == ::StringView("not a Broadwell or Cherryview display"));
}

// 7 step 3: the firmware's planes.
void test_firmware_scanout() {
  {  // Broadwell: nothing lit.
    Rig rig(dlm::Platform::Broadwell, dlm::Pch::LynxPointLp, true, true);
    const Gen8FirmwareScanout none = gen8_read_firmware_scanout(rig.mmio, rig.chip, uint64_t{1} << 32);
    CHECK(!none.found && none.planes == 0 && none.bytes == 0);
  }
  {  // Broadwell pipe A linear 1920x1080 at 0x00100000, DSPOFFSET (x 8, y 2); pipe C X-tiled at 0x02000000 with y 3.
    Rig rig(dlm::Platform::Broadwell, dlm::Pch::LynxPointLp, true, true);
    rig.mmio.poke(0x70180, kMasterEnable);
    rig.mmio.poke(0x70188, 7680);
    rig.mmio.poke(0x7019C, 0x00100000);
    rig.mmio.poke(0x6001C, (1919u << 16) | 1079u);
    rig.mmio.poke(0x701A4, (2u << 16) | 8u);
    Gen8FirmwareScanout a = gen8_read_firmware_scanout(rig.mmio, rig.chip, uint64_t{1} << 32);
    const uint64_t a_bytes = (2u * 7680u + 8u * 4u + 1080u * 7680u + 4095u) / 4096u * 4096u;
    CHECK(a.found && a.planes == 1 && a.ggtt == 0x00100000 && a.bytes == a_bytes);
    rig.mmio.poke(0x72180, kMasterEnable | (1u << 10));
    rig.mmio.poke(0x72188, 8192);
    rig.mmio.poke(0x7219C, 0x02000123);   // the low 12 bits are not address bits
    rig.mmio.poke(0x6201C, (1279u << 16) | 719u);
    rig.mmio.poke(0x721A4, (3u << 16) | 16u);
    Gen8FirmwareScanout both = gen8_read_firmware_scanout(rig.mmio, rig.chip, uint64_t{1} << 32);
    const uint64_t c_end = 0x02000000 + (728u * 8192u + 16u * 4u + 4095u) / 4096u * 4096u;   // 720 + 3 rows, whole X tiles: 728
    CHECK(both.found && both.planes == 0x5 && both.ggtt == 0x00100000 && both.bytes == c_end - 0x00100000);
    // A plane outside the address space is skipped; the other one is kept.
    Gen8FirmwareScanout small = gen8_read_firmware_scanout(rig.mmio, rig.chip, 0x01000000);
    CHECK(small.found && small.planes == 1 && small.ggtt == 0x00100000 && small.bytes == a_bytes);
    // A stride of 0 is not a picture.
    rig.mmio.poke(0x70188, 0);
    Gen8FirmwareScanout c = gen8_read_firmware_scanout(rig.mmio, rig.chip, uint64_t{1} << 32);
    CHECK(c.found && c.planes == 4 && c.ggtt == 0x02000000);
    // A device that reads all-ones has nothing lit.
    rig.mmio.poke(0x72180, 0xFFFFFFFFu);
    CHECK(!gen8_read_firmware_scanout(rig.mmio, rig.chip, uint64_t{1} << 32).found);
  }
  {  // Cherryview: the display block at 0x180000, pipe C at 0x74000 and transcoder C at 0x63000 in it; DSPLINOFF for a linear plane.
    Rig rig(dlm::Platform::Cherryview);
    rig.mmio.poke(0x180000 + 0x74180, kMasterEnable);
    rig.mmio.poke(0x180000 + 0x74188, 5504);
    rig.mmio.poke(0x180000 + 0x7419C, 0x00400000);
    rig.mmio.poke(0x180000 + 0x74184, 5504u * 4u);
    rig.mmio.poke(0x180000 + 0x6301C, (1365u << 16) | 767u);   // transcoder C's block is 0x63000 there
    Gen8FirmwareScanout c = gen8_read_firmware_scanout(rig.mmio, rig.chip, uint64_t{1} << 32);
    CHECK(c.found && c.planes == 4 && c.ggtt == 0x00400000 && c.bytes == (5504u * 4u + 768u * 5504u + 4095u) / 4096u * 4096u);
    // Broadwell's offsets mean nothing there: 0x74180 without the block base is not read.
    rig.mmio.poke(0x180000 + 0x74180, 0);
    rig.mmio.poke(0x74180, kMasterEnable);
    CHECK(!gen8_read_firmware_scanout(rig.mmio, rig.chip, uint64_t{1} << 32).found);
  }
  {  // Another platform: nothing is read.
    Rig rig(dlm::Platform::Haswell, dlm::Pch::LynxPointH);
    rig.mmio.poke(0x70180, kMasterEnable);
    rig.mmio.poke(0x70188, 7680);
    rig.mmio.poke(0x6001C, (1919u << 16) | 1079u);
    CHECK(!gen8_read_firmware_scanout(rig.mmio, rig.chip, uint64_t{1} << 32).found);
  }
  {  // Through the part: the configuration's device ID picks the platform.
    Board b;
    b.m.rig.mmio.poke(0x70180, kMasterEnable);
    b.m.rig.mmio.poke(0x70188, 7680);
    b.m.rig.mmio.poke(0x7019C, 0x00200000);
    b.m.rig.mmio.poke(0x6001C, (1919u << 16) | 1079u);
    IntelGen8Display display(b.config);
    const Gen8FirmwareScanout f = display.firmware_scanout();
    CHECK(f.found && f.ggtt == 0x00200000 && f.bytes == 7680u * 1080u);
    Gen8DisplayConfig other = b.config;
    other.device_id = 0x0416;   // Haswell
    IntelGen8Display haswell(other);
    CHECK(!haswell.firmware_scanout().found);
  }
}

void test_bring_up() {
  Board b;
  b.m.rig.mmio.poke(kMasterIrq, kMasterEnable);   // the GT ran standalone until now
  IntelGen8Display display(b.config);
  CHECK(display.device() == nullptr && !display.running());
  const Gen8DisplayError e = display.start_on(b.gt);
  if (e != Gen8DisplayError::None) printf("  start: %s, device %s\n", gen8_display_error_name(e), dlm::legacy_display_error_name(display.device_error()));
  CHECK(e == Gen8DisplayError::None && display.running() && display.device() != nullptr);
  CHECK(display.chip().platform == dlm::Platform::Broadwell && display.chip().pch == dlm::Pch::LynxPointLp && display.chip().ult);
  // 14.4: the master register taken from the GT before the device's bring-up; the device's install set the enable.
  CHECK(b.gt.calls.size() == 1 && !b.gt.calls[0] && !b.gt.standalone);
  CHECK((b.m.rig.mmio.peek(kMasterIrq) & kMasterEnable) != 0);
  // One bind: the display/write-through level (12), mappable, at the plane's alignment, the 3840x2160 buffer at the 64-byte pitch.
  CHECK(b.gt.binds.size() == 1);
  if (!b.gt.binds.empty()) {
    const FakeGt::Bind& bind = b.gt.binds[0];
    CHECK(bind.placement.cache == CacheLevel::DisplayWriteThrough && bind.placement.mappable);
    CHECK(bind.placement.alignment >= 4096 && (bind.placement.alignment & (bind.placement.alignment - 1)) == 0);
    CHECK(bind.bytes == kBuffer && display.scanout_bytes() == bind.bytes);
    CHECK(b.mapper.physical == bind.physical && b.mapper.length == bind.bytes && display.write_combining());
  }
  CHECK(display.scanout_ggtt() == 0x01000000);
  dlm::IntelDisplayLegacyDisplayDevice* device = display.display_device();
  CHECK(device && device->width() == 1920 && device->height() == 1080);
  CHECK(display.device() == device);
  CHECK(b.m.plane_surface(0) == 0x01000000u && b.m.plane_stride(0) == 7680);   // the picture's pitch inside the larger buffer
  CHECK((b.m.plane_control(0) & (1u << 10)) == 0);   // linear
  dlm::ScanoutMemory memory;
  CHECK(display.scanout(&memory) && memory.ggtt == 0x01000000u && memory.cpu.size() == kBuffer && b.gt.binds.size() == 1);

  // 14.4: the display handler reads the master register, turns it off, gives the GT banks to the GT's half, turns it on again.
  b.m.rig.mmio.poke(kMasterIrq, kMasterEnable);
  CHECK(!display.handle_interrupt());   // nothing pending
  CHECK(!display.take_service_request());
  b.gt.irq.values.clear();
  b.m.rig.mmio.poke(kMasterIrq, kMasterEnable | kMasterGt0);
  b.m.rig.mmio.clear_log();
  CHECK(display.handle_interrupt());
  CHECK(b.gt.irq.values.size() == 1 && (b.gt.irq.values.empty() || (b.gt.irq.values[0] & kMasterGt0) != 0));
  bool off = false, on_last = false;
  for (const auto& w : b.m.rig.mmio.writes_to(kMasterIrq)) {
    off |= (w & kMasterEnable) == 0;
    on_last = (w & kMasterEnable) != 0;
  }
  CHECK(off && on_last);
  CHECK(display.take_service_request());
  CHECK(!display.take_service_request());   // once
  (void)display.service();
  b.m.rig.mmio.poke(kMasterIrq, kMasterEnable);

  // Suspend and resume (DisplayLegacy 15.7): the GT is not asked for the master register (it stays display-owned).
  const size_t handovers = b.gt.calls.size();
  CHECK(display.suspend());
  CHECK(display.resume());
  CHECK(b.gt.calls.size() == handovers);
  CHECK((b.m.rig.mmio.peek(kMasterIrq) & kMasterEnable) != 0);
  CHECK(display.running() && device->connected(device->primary_connector()));

  // Stop: the device's uninstall, then the master register back to the GT (standalone); the buffer stays bound while the planes
  // may still read it, and goes with the object.
  display.stop();
  CHECK(!display.running() && display.device() == nullptr && display.display_device() == nullptr);
  CHECK(b.gt.calls.size() == handovers + 1 && b.gt.calls.back() && b.gt.standalone);
  CHECK(b.gt.unbinds.empty() && b.gt.bound == kBuffer);
  CHECK(!display.handle_interrupt());
  CHECK(display.suspend_display() == Gen8DisplayError::WrongState && display.resume_display() == Gen8DisplayError::WrongState);
  display.stop();   // twice: nothing more
  CHECK(b.gt.calls.size() == handovers + 1);
  CHECK(display.start_on(b.gt) == Gen8DisplayError::None);   // and up again on the same buffer
  CHECK(b.gt.binds.size() == 1 && display.running());
  CHECK(display.start_on(b.gt) == Gen8DisplayError::WrongState);
  CHECK(b.m.rig.mmio.violations().empty());
}

void test_buffer_released_on_destruction() {
  Board b;
  {
    IntelGen8Display display(b.config);
    CHECK(display.start_on(b.gt) == Gen8DisplayError::None);
  }
  CHECK(b.gt.binds.size() == 1 && b.gt.unbinds.size() == 1 && b.gt.bound == 0);
  CHECK(b.gt.unbinds.empty() || b.gt.unbinds[0] == 0x01000000);
  CHECK(b.gt.standalone);
}

void test_write_back_view() {
  Board b;
  b.mapper.combine = false;
  IntelGen8Display display(b.config);
  CHECK(display.start_on(b.gt) == Gen8DisplayError::None && !display.write_combining());
  Board c;
  c.config.mapper = nullptr;
  IntelGen8Display other(c.config);
  CHECK(other.start_on(c.gt) == Gen8DisplayError::None && !other.write_combining());
}

void expect_refused(Board& b, Gen8DisplayError wanted, bool handed_over) {
  b.m.rig.mmio.poke(kMasterIrq, kMasterEnable);
  IntelGen8Display display(b.config);
  const Gen8DisplayError e = display.start_on(b.gt);
  CHECK(e == wanted && display.last_error() == wanted);
  if (e != wanted) printf("  got %s, wanted %s\n", gen8_display_error_name(e), gen8_display_error_name(wanted));
  CHECK(!display.running() && display.device() == nullptr && b.gt.bound == 0 && b.gt.unbinds.size() == (b.gt.binds.empty() ? 0u : 1u));
  // The GT owns the master register again (standalone, enable set) whether or not it was taken.
  CHECK(b.gt.standalone && (b.m.rig.mmio.peek(kMasterIrq) & kMasterEnable) != 0);
  CHECK(!b.gt.calls.empty() || !handed_over);
  if (handed_over) CHECK(b.gt.calls.size() == 2 && !b.gt.calls[0] && b.gt.calls[1]);
  CHECK(!display.handle_interrupt());
}

void test_refusals() {
  {  // A missing pointer or a size of 0: nothing touched.
    Board b;
    b.config.pci = nullptr;
    IntelGen8Display display(b.config);
    CHECK(display.start_on(b.gt) == Gen8DisplayError::BadConfig && b.gt.calls.empty() && b.gt.binds.empty());
    Board c;
    c.config.max_height = 0;
    IntelGen8Display other(c.config);
    CHECK(other.start_on(c.gt) == Gen8DisplayError::BadConfig && c.gt.calls.empty());
    Board d;
    d.config.allocator = nullptr;
    IntelGen8Display third(d.config);
    CHECK(third.start_on(d.gt) == Gen8DisplayError::BadConfig);
  }
  for (uint16_t id : {uint16_t{0x0416}, uint16_t{0x1916}, uint16_t{0x1234}}) {   // Haswell, Skylake, unknown
    Board b;
    b.config.device_id = id;
    expect_refused(b, Gen8DisplayError::NotGen8, false);
    CHECK(b.gt.calls.size() == 1 && b.gt.calls[0]);   // only the hand-back (a no-op on a GT that is standalone)
  }
  {  // Broadwell without a known PCH.
    FakeDisplayMachine m(dlm::Platform::Broadwell, dlm::Pch::LynxPointLp, true, true);
    FakeGt gt(m.rig.mmio);
    Gen8DisplayConfig config;
    config.allocator = &m.allocator;
    config.registers = &m.rig.mmio;
    config.time = &m.rig.time;
    config.pci = &m.pci;
    config.device_id = kBdwUltGt2;
    m.pci.add(0, 0x1F, 0, 0x8086, 0x2916, 0x06, 0x01);   // an ICH9 bridge
    IntelGen8Display display(config);
    CHECK(display.start_on(gt) == Gen8DisplayError::NoPch && gt.binds.empty() && gt.standalone);
  }
  {  // No monitor: DisplayLegacy's NoDisplay after the master register was taken; handed back.
    Board b(false);
    expect_refused(b, Gen8DisplayError::Device, true);
  }
  {  // The scan-out cannot be bound (the GGTT is full): the device reports NoScanout.
    Board b;
    b.gt.bind_status = MemStatus::NoSpace;
    IntelGen8Display display(b.config);
    CHECK(display.start_on(b.gt) == Gen8DisplayError::Device && display.device_error() == dlm::LegacyDisplayError::NoScanout);
    CHECK(b.gt.bound == 0 && b.gt.unbinds.empty() && b.gt.standalone);
  }
  {  // A bind at an address the plane cannot fetch from (above 4 GiB, misaligned): unbound again, NoScanout.
    for (uint64_t address : {uint64_t{0x100000000}, uint64_t{0x01000100}}) {
      Board b;
      b.gt.next = address;
      IntelGen8Display display(b.config);
      CHECK(display.start_on(b.gt) == Gen8DisplayError::Device && display.device_error() == dlm::LegacyDisplayError::NoScanout);
      CHECK(b.gt.unbinds.size() == 1 && b.gt.bound == 0 && b.gt.standalone);
    }
  }
  {  // The GT does not answer when the master register is taken: Gt, nothing created.
    Board b;
    b.gt.dead = true;
    IntelGen8Display display(b.config);
    CHECK(display.start_on(b.gt) == Gen8DisplayError::Gt && display.device() == nullptr && b.gt.binds.empty());
  }
  {  // Cherryview without a monitor: the master register taken and given back, nothing bound.
    FakeDisplayMachine m(dlm::Platform::Cherryview);
    FakeGt gt(m.rig.mmio);
    Gen8DisplayConfig config;
    config.allocator = &m.allocator;
    config.registers = &m.rig.mmio;
    config.time = &m.rig.time;
    config.pci = &m.pci;
    config.device_id = kChv;
    IntelGen8Display display(config);
    CHECK(display.start_on(gt) == Gen8DisplayError::Device);
    CHECK(display.chip().platform == dlm::Platform::Cherryview && display.chip().pch == dlm::Pch::None);
    CHECK(gt.calls.size() == 2 && !gt.calls[0] && gt.calls[1] && gt.standalone && gt.bound == 0);
  }
}

void test_factory() {
  Board b;
  Gen8DisplayContext context;
  CHECK(!gen8_make_display(context));   // no allocator
  context.allocator = &b.m.allocator;
  context.registers = &b.m.rig.mmio;
  context.time = &b.m.rig.time;
  context.pci = &b.m.pci;
  context.device_id = kBdwUltGt2;
  UniquePointer<IIntelGen8DisplayPart> part = gen8_make_display(context);
  CHECK(part && !part->running() && part->device() == nullptr && !part->handle_interrupt());
  CHECK(::StringView(part->error()) == ::StringView("none"));
}

}  // namespace

int main() {
  setvbuf(stdout, nullptr, _IONBF, 0);
  test_scanout_rule();
  test_firmware_scanout();
  test_bring_up();
  test_buffer_released_on_destruction();
  test_write_back_view();
  test_refusals();
  test_factory();
  if (g_failed) {
    printf("IntelGen8DisplayTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelGen8DisplayTest: all passed\n");
  return 0;
}
