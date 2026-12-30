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

// The Sandy Bridge driver instance and its registration (Gen6SandyBridge.md sections 1, 4, 7.1, 7.2 step 2, 9.6, 14, 15.6, 15.7;
// DriverArchitecture.md 3.14) against a fake PCI function (FakeIntelGen6Pci: sizeable BARs, an MSI capability), the GT, interrupt and
// command streamer models lent through the registry's register-space source, and fake interrupt lines: the PCI matches, the factory's
// refusals, start (identification from configuration space, decoding and bus mastering, BAR sizing, the split BAR 0, the firmware
// plane kept, MSI or polling), work submitted and completed through the instance, an interrupt delivered through the MSI line, the i915
// facts, the probe, suspend and resume, every start failure leaving the function as it was found, the CPU-frequency source and the
// configuration-space adapter.
#include <stdio.h>
#include <atomic>
#include <vector>
#include "DmaArena.hpp"
#include "FakeDriverTime.hpp"
#include "FakeIntelGen6Engines.hpp"
#include "FakeIntelGen6Gt.hpp"
#include "FakeIntelGen6Irq.hpp"
#include "FakeIntelGen6Pci.hpp"
#include "FakeIntelGen6Pcode.hpp"
#include "FakeIntelGen6Streamer.hpp"
#include "FakeInterruptLines.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen6SandyBridge/IntelGen6Instance.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen6SandyBridge/IntelGen6VideoDecode.hpp"

using namespace hardware::intel_gen6;
using namespace hardware::intel_mem;
using drivertest::DmaArena;
using drivertest::FakeDriverTime;
using drivertest::FakeIntelGen6Engines;
using drivertest::FakeIntelGen6Ggtt;
using drivertest::FakeIntelGen6Gt;
using drivertest::FakeIntelGen6Irq;
using drivertest::FakeIntelGen6Pci;
using drivertest::FakeIntelGen6Pcode;
using drivertest::FakeIntelGen6Streamer;
using drivertest::FakeInterruptLines;
using hardware::driver::DriverBindContext;
using hardware::driver::DriverRegistry;
using hardware::driver::IRegisterSpace;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

namespace {

constexpr uint64_t KiB = 1024, MiB = 1024 * KiB;
constexpr uint64_t kBar0 = 0xF0000000ull, kBar2 = 0xE0000000ull;
constexpr uint32_t kGdrst = 0x941C, kCap = 0x145998, kCxtSize = 0x21A0;
constexpr uint32_t kStoreDataImm = 0x10000002 | (1u << 22);

uint32_t fixed_mhz() { return 3400; }
uint32_t no_mhz() { return 0; }

// The register windows the instance asks for: BAR 0's register half and its GTT half.
class Spaces final : public hardware::driver::IRegisterSpaceSource {
 public:
  Spaces(IRegisterSpace& registers, IRegisterSpace& gtt) : registers_(registers), gtt_(gtt) {}
  IRegisterSpace* open(uint64_t physical, uint64_t bytes) override {
    opened.push_back({physical, bytes});
    if (refuse) return nullptr;
    if (physical == kBar0 && bytes == 2 * MiB) return &registers_;
    if (physical == kBar0 + 2 * MiB && bytes == 2 * MiB) return &gtt_;
    return nullptr;
  }
  struct Open { uint64_t physical, bytes; };
  std::vector<Open> opened;
  bool refuse = false;

 private:
  IRegisterSpace& registers_;
  IRegisterSpace& gtt_;
};

struct Board {
  explicit Board(uint16_t device = 0x0116, uint8_t revision = 9, uint64_t bar2_bytes = 256 * MiB)
      : pci(device, revision, kBar0, 4 * MiB, kBar2, bar2_bytes), engines(gt), irq(gt), mailbox(gt.regs), gtt(512 * 1024),
        streamer(gt, engines, irq, gtt), spaces(gt.regs, gtt) {
    gt.regs.define(kGdrst).on_write([this](uint64_t v) {
      if (v & 1u) streamer.reset();
    }).on_read([](uint64_t) -> uint64_t { return 0; });
    pci.set_dword(0x50, (2u << 8) | (2u << 3));   // GGMS 2 MiB, GMS 64 MiB
    pci.set_dword(0x5C, 0x80000000u);
    gt.regs.poke(0x1082c0, static_cast<uint32_t>((0x80000000ull + 64 * MiB - 256 * KiB) | (1u << 5) | 1u));
    gt.regs.poke(kCap, 22u | (11u << 8) | (6u << 16));
    gt.regs.poke(kCxtSize, (2u << 18) | (8u << 6) | 0x20u);
    context.services.allocator = &arena;
    context.services.register_spaces = &spaces;
    context.services.time = &time;
    context.services.pci = &pci;
    context.services.interrupts = &lines;
    (void)pci.pci_device(0, &context.pci_device);
    IntelGen6Instance::set_cpu_frequency_source(&fixed_mhz);
    buffers.reserve(8);   // references to the elements are kept
  }
  ~Board() { IntelGen6Instance::set_cpu_frequency_source(nullptr); }

  UniquePointer<IntelGen6Instance> make() {
    UniquePointer<IntelGen6Instance> i = UniquePointer<IntelGen6Instance>::make(arena, context);
    if (i) {
      i->set_message_destination(1);
      i->gt_options().ring_bytes = 16 * KiB;
      i->requests_config().heartbeat_us = 0;
    }
    return i;
  }

  FakeIntelGen6Pci pci;
  FakeIntelGen6Gt gt;
  FakeIntelGen6Engines engines;
  FakeIntelGen6Irq irq;
  FakeIntelGen6Pcode mailbox;
  FakeIntelGen6Ggtt gtt;
  FakeDriverTime time;
  FakeIntelGen6Streamer streamer;
  Spaces spaces;
  FakeInterruptLines lines;
  DmaArena arena{96 * MiB};
  DriverBindContext context;
  std::vector<hardware::driver::DmaBuffer> buffers;
};

// Section 1: seven device IDs, class 0x03, vendor 0x8086; nothing else.
void test_registration() {
  DriverRegistry registry;
  register_intel_gen6(registry);
  CHECK(registry.count() == 1);
  const hardware::driver::DriverDescription* d = registry.by_name("intel-gen6");
  CHECK(d && d->create && d->pci.size() == kDeviceCount && d->kind == hardware::driver::DriverKind::Gpu);
  const uint16_t ids[] = {0x0102, 0x010A, 0x0112, 0x0122, 0x0106, 0x0116, 0x0126};
  for (uint32_t i = 0; i < kDeviceCount; ++i) {
    hardware::PciDeviceInfo info{{0, 2, 0}, 0x8086, ids[i], 0x03, 0x00, 0x00};
    const DriverRegistry::Match m = registry.match_pci(info);
    CHECK(m && m.description == d && m.match_index == i);
    info.class_code = 0x04;
    CHECK(!registry.match_pci(info));
    info.class_code = 0x03;
    info.vendor_id = 0x1002;
    CHECK(!registry.match_pci(info));
  }
  hardware::PciDeviceInfo other{{0, 2, 0}, 0x8086, 0x0162, 0x03, 0x00, 0x00};   // Ivy Bridge
  CHECK(!registry.match_pci(other));
}

// The factory refuses what it cannot drive.
void test_factory() {
  DriverRegistry registry;
  register_intel_gen6(registry);
  const hardware::driver::DriverDescription* d = registry.by_name("intel-gen6");
  if (!d) return;
  Board b;
  {
    UniquePointer<hardware::driver::IDriverInstance> ok = d->create(b.context);
    CHECK(static_cast<bool>(ok));
  }
  DriverBindContext c = b.context;
  c.services.time = nullptr;
  CHECK(!d->create(c));
  c = b.context;
  c.services.pci = nullptr;
  CHECK(!d->create(c));
  c = b.context;
  c.services.register_spaces = nullptr;
  CHECK(!d->create(c));
  c = b.context;
  c.services.allocator = nullptr;
  CHECK(!d->create(c));
  c = b.context;
  c.pci_device.device_id = 0x0162;
  CHECK(!d->create(c));
  c = b.context;
  c.pci_device.class_code = 0x04;
  CHECK(!d->create(c));
}

// 7.1: identification, the command register, BAR sizing, the split BAR 0, MSI; work through the instance; the probe; stop puts the
// function back.
void test_start_stop() {
  Board b;
  const uint16_t command_before = b.pci.command();
  UniquePointer<IntelGen6Instance> i = b.make();
  CHECK(i->probe() == nullptr && !i->gt());
  CHECK(i->start());
  // This board has no PCH behind the GT (no ISA bridge): the GT runs without a display (section 12; IntelGen6DisplayTest has one).
  CHECK(::StringView(i->status()) == ::StringView("running (no display)"));
  CHECK(i->display_error() == Gen6DisplayError::NoPch && i->display() == nullptr && i->display_part() == nullptr);
  CHECK((b.gt.regs.peek(0x4400C) & (1u << 31)) != 0);   // the GT's master enable is on
  CHECK(::StringView(i->name()) == ::StringView(i->identity().name));
  CHECK(i->identity().device_id == 0x0116 && i->identity().revision == 9);
  const uint16_t command = b.pci.command();
  CHECK((command & (kPciCommandMemory | kPciCommandBusMaster | kPciCommandIntxDisable)) ==
        (kPciCommandMemory | kPciCommandBusMaster | kPciCommandIntxDisable));
  CHECK(i->aperture_bytes() == 256 * MiB);
  // The BARs read back unchanged after sizing.
  CHECK((b.pci.dword(0x10) & ~0xFu) == static_cast<uint32_t>(kBar0) && (b.pci.dword(0x18) & ~0xFu) == static_cast<uint32_t>(kBar2));
  bool sized = false;
  for (const auto& w : b.pci.writes()) sized |= w.offset == 0x18 && w.value == 0xFFFFFFFFu;
  CHECK(sized);
  CHECK(b.spaces.opened.size() == 2);
  CHECK(i->interrupt_attached() && b.pci.msi_enabled());
  CHECK(b.pci.dword(FakeIntelGen6Pci::kMsi + 4) == 0xFEE01000u);   // APIC 1
  CHECK(i->gt() && i->requests() && i->requests()->started());
  CHECK(!i->firmware_framebuffer().found);
  CHECK(!i->heartbeat_running());

  // A store through the render engine.
  b.buffers.emplace_back();
  hardware::driver::DmaBuffer& target = b.buffers.back();
  CHECK(target.allocate(b.arena, 4096, 4096, hardware::driver::DmaZone::Below4G));
  uint64_t target_at = 0;
  CHECK(i->gt()->bind_contiguous(target.bus(), target.size(), CacheLevel::Cached, GgttPlacement{}, &target_at) == MemStatus::Ok);
  b.buffers.emplace_back();
  hardware::driver::DmaBuffer& batch = b.buffers.back();
  CHECK(batch.allocate(b.arena, 4096, 4096, hardware::driver::DmaZone::Below4G));
  ArrayView<uint32_t> w = batch.view().cast<uint32_t>();
  w[0] = kStoreDataImm;
  w[1] = 0;
  w[2] = static_cast<uint32_t>(target_at);
  w[3] = 0x5A5A1234u;
  w[4] = 0x05000000u;
  w[5] = 0;
  uint64_t batch_at = 0;
  CHECK(i->gt()->bind_contiguous(batch.bus(), batch.size(), CacheLevel::Cached, GgttPlacement{}, &batch_at) == MemStatus::Ok);
  hardware::intel_gen6::Submission s;
  s.engine = Engine::Render;
  s.batch = batch_at;
  uint64_t fence = 0;
  CHECK(i->requests()->submit(s, &fence) == MemStatus::Ok);
  CHECK(i->requests()->wait(Engine::Render, fence, 100'000) == MemStatus::Ok);
  CHECK(target.view().cast<uint32_t>()[0] == 0x5A5A1234u);

  // An interrupt through the MSI line: the fast routine takes it as the device's own.
  // (GTIIR set directly: with no waiter the user interrupt is masked in GTIMR.)
  b.gt.regs.poke(FakeIntelGen6Irq::kGt + FakeIntelGen6Irq::kIir, gt_irq::kRenderUser);
  CHECK(b.lines.raise(1000));
  CHECK(b.irq.iir(FakeIntelGen6Irq::kGt) == 0);   // acknowledged in the fast routine
  CHECK(!b.lines.raise(1000));                    // nothing pending: not the device's
  for (int spin = 0; spin < 1000 && i->requests()->wait(Engine::Render, fence, 0) != MemStatus::Ok; ++spin) {}

  // The i915 facts and the probe.
  I915DeviceFacts facts;
  CHECK(i->i915(&facts, 8ull << 30, 4ull << 30) == MemStatus::Ok);
  int32_t value = 0;
  CHECK(i915_getparam_value(facts, true, IntelMemCaller{}, static_cast<int32_t>(uapi_i915::kI915ParamChipsetId), &value) == 0 && value == 0x0116);
  hardware::IGpuProbe* probe = i->probe();
  CHECK(probe && probe->start() && probe->resume());
  CHECK(probe->vram_bytes() == i->gt()->stolen().stolen_bytes && probe->vram_bytes() > 0);
  CHECK(probe->temperature_millicelsius() == -1);
  CHECK(::StringView(probe->status()) == ::StringView("identified"));

  i->stop();
  CHECK(b.pci.command() == command_before && !b.pci.msi_enabled());
  CHECK(!i->gt() && !i->requests() && i->probe() == nullptr);
  CHECK(i->i915(&facts) == MemStatus::NotReady);
  CHECK(b.streamer.violations().empty());
}

// Without message lines (or with lines that will not attach) the unit polls, and work still completes.
void test_polling() {
  Board b;
  b.lines.refuse_attach = true;
  UniquePointer<IntelGen6Instance> i = b.make();
  CHECK(i->start());
  CHECK(!i->interrupt_attached() && !b.pci.msi_enabled());
  CHECK(::StringView(i->status()) == ::StringView("running (polling, no display)"));
  hardware::intel_gen6::Submission s;
  s.engine = Engine::Blitter;
  uint64_t fence = 0;
  CHECK(i->requests()->submit(s, &fence) == MemStatus::Ok);
  CHECK(i->requests()->wait(Engine::Blitter, fence, 100'000) == MemStatus::Ok);
  i->stop();

  Board c;
  c.context.services.interrupts = nullptr;
  UniquePointer<IntelGen6Instance> j = c.make();
  j->set_display_wanted(false);   // the GT alone: no display tried, nothing to report
  CHECK(j->start() && !j->interrupt_attached());
  CHECK(::StringView(j->status()) == ::StringView("running (polling)") && j->display_error() == Gen6DisplayError::None);
  j->stop();

  Board d;
  d.pci.drop_msi();   // no MSI capability
  UniquePointer<IntelGen6Instance> k = d.make();
  CHECK(k->start() && !k->interrupt_attached());
}

// 7.2 step 2 and 9.6: a lit firmware plane keeps its GGTT range.
void test_firmware_plane() {
  Board b;
  b.gt.regs.poke(0x70180, (1u << 31) | (6u << 26) | (1u << 10));   // DSPACNTR: on, XRGB8888, X-tiled
  b.gt.regs.poke(0x70188, 7680);                                   // stride
  b.gt.regs.poke(0x7019C, 0x00100000);                             // surface
  b.gt.regs.poke(0x6001C, (1919u << 16) | 1079u);                  // PIPEASRC: 1920 x 1080
  UniquePointer<IntelGen6Instance> i = b.make();
  CHECK(i->start());
  const FirmwareScanout& fw = i->firmware_framebuffer();
  CHECK(fw.found && fw.tiled && fw.ggtt == 0x00100000 && fw.bytes == ((1080u + 7u) & ~7u) * 7680ull);
  i->stop();

  // The decoder alone: pipe B, linear, an offset into the surface; a plane off; a range past the address space.
  drivertest::RegisterModel regs("bar0", 0x200000);
  CHECK(!firmware_scanout(regs, 2ull << 30).found);
  regs.poke(0x71180, 1u << 31);
  regs.poke(0x71188, 4096);
  regs.poke(0x7119C, 0x00200000);
  regs.poke(0x71184, 100);
  regs.poke(0x6101C, (1023u << 16) | 767u);
  FirmwareScanout s = firmware_scanout(regs, 2ull << 30);
  CHECK(s.found && !s.tiled && s.ggtt == 0x00200000 && s.bytes == ((100u + 768u * 4096u + 4095u) & ~4095u));
  CHECK(!firmware_scanout(regs, 0x00200000).found);
  regs.poke(0x71188, 0);
  CHECK(!firmware_scanout(regs, 2ull << 30).found);
  regs.poke(0x71188, 4096);
  regs.poke(0x71180, 0xFFFFFFFFu);   // a dead device
  CHECK(!firmware_scanout(regs, 2ull << 30).found);
}

// 15.7 through the instance: suspend, a power cut that resets the configuration space, resume.
void test_suspend_resume() {
  Board b;
  UniquePointer<IntelGen6Instance> i = b.make();
  CHECK(i->start());
  CHECK(i->suspend());
  CHECK(!i->interrupt_attached() && !b.pci.msi_enabled());
  b.pci.set_dword(0x04, 0x00100000u);   // the power was off: decoding and bus mastering cleared (the capability bit is hardwired)
  b.streamer.reset();
  CHECK(i->resume());
  CHECK((b.pci.command() & (kPciCommandMemory | kPciCommandBusMaster)) == (kPciCommandMemory | kPciCommandBusMaster));
  CHECK(i->interrupt_attached() && b.pci.msi_enabled());
  hardware::intel_gen6::Submission s;
  s.engine = Engine::Video;
  uint64_t fence = 0;
  CHECK(i->requests()->submit(s, &fence) == MemStatus::Ok);
  CHECK(i->requests()->wait(Engine::Video, fence, 100'000) == MemStatus::Ok);
  i->stop();
  CHECK(!i->suspend() && !i->resume());
}

// Every start failure names its cause and leaves the function as it was found.
void test_start_failures() {
  {
    Board b;
    b.context.pci_device.address = {0, 3, 0};
    UniquePointer<IntelGen6Instance> i = b.make();
    CHECK(!i->start() && ::StringView(i->status()) == ::StringView("start failed: not at 00:02.0"));
  }
  {
    Board b;
    b.pci.set_dead(true);
    UniquePointer<IntelGen6Instance> i = b.make();
    CHECK(!i->start() && ::StringView(i->status()) == ::StringView("start failed: the function does not answer"));
  }
  {
    Board b(0x0116, 9);
    b.context.pci_device.device_id = 0x0116;
    b.pci.set_dword(0x00, 0x01628086u);   // read-only in the fake: use a fresh board with another ID
    Board c(0x0162, 9);
    c.context.pci_device.device_id = 0x0116;   // a stale bind context: configuration space wins
    UniquePointer<IntelGen6Instance> i = c.make();
    CHECK(!i->start() && ::StringView(i->status()) == ::StringView("start failed: not a Sandy Bridge graphics function"));
  }
  {
    Board b;
    const uint16_t before = b.pci.command();
    b.spaces.refuse = true;
    UniquePointer<IntelGen6Instance> i = b.make();
    CHECK(!i->start() && ::StringView(i->status()) == ::StringView("start failed: BARs missing or not mappable"));
    CHECK(b.pci.command() == before);
  }
  {
    Board b;
    b.pci.set_dword(0x18, 0);
    b.pci.set_dword(0x1C, 0);   // BAR 2 unassigned
    UniquePointer<IntelGen6Instance> i = b.make();
    CHECK(!i->start() && ::StringView(i->status()) == ::StringView("start failed: BARs missing or not mappable"));
  }
  {
    Board b;
    const uint16_t before = b.pci.command();
    IntelGen6Instance::set_cpu_frequency_source(&no_mhz);
    UniquePointer<IntelGen6Instance> i = b.make();
    CHECK(!i->start() && ::StringView(i->status()) == ::StringView("start failed: CPU frequency unknown (ring frequency table)"));
    CHECK(b.pci.command() == before && !b.pci.msi_enabled());
  }
  {
    Board b;
    const uint16_t before = b.pci.command();
    b.gt.regs.define(kGdrst).on_read([](uint64_t) -> uint64_t { return 1; });   // the reset never completes
    UniquePointer<IntelGen6Instance> i = b.make();
    CHECK(!i->start());
    // A GT that stays in reset fails a bring-up step (which one is the GT's: IntelGen6GtTest); the instance names it and undoes everything.
    CHECK(::StringView(i->status()).starts_with(::StringView("start failed: ")));
    CHECK(b.pci.command() == before && !b.pci.msi_enabled() && !i->gt());
  }
  {
    Board b;
    b.context.services.time = nullptr;
    UniquePointer<IntelGen6Instance> i = b.make();
    CHECK(!i->start() && ::StringView(i->status()) == ::StringView("start failed: missing services"));
  }
}

// The video engine of the running instance (IntelGen6VideoEngine over the real request path and the streamer model): batches run on the
// video ring unprivileged, a hung one is recovered and reported, sessions run whole streams, and a stop takes the device away (sessions
// made before it refuse work, also after the next start).
std::vector<uint8_t> read_data(const char* name) {
  char path[192];
  snprintf(path, sizeof path, "tests/data/%s", name);
  std::vector<uint8_t> out;
  FILE* f = fopen(path, "rb");
  if (!f) return out;
  fseek(f, 0, SEEK_END);
  const long size = ftell(f);
  fseek(f, 0, SEEK_SET);
  out.resize(static_cast<size_t>(size));
  if (size > 0 && fread(out.data(), 1, out.size(), f) != out.size()) out.clear();
  fclose(f);
  return out;
}

hardware::DecoderConfig config_for_h264() {
  hardware::DecoderConfig c;
  c.codec = hardware::VideoCodec::H264;
  c.output = hardware::PixelFormat::I420;
  return c;
}

size_t decode_all(hardware::IVideoDecoder& d, ConstByteView stream, hardware::SubmitResult* last) {
  size_t frames = 0;
  hardware::VideoFrame f;
  hardware::VideoPacket p;
  p.data = stream;
  *last = d.submit(p);
  while (d.receive(&f)) ++frames;
  d.flush();
  while (d.receive(&f)) ++frames;
  return frames;
}

void test_video() {
  Board b;
  UniquePointer<IntelGen6Instance> i = b.make();
  CHECK(i->video_codec() == nullptr);
  CHECK(i->start());
  hardware::IVideoCodecDevice* codec = i->video_codec();
  CHECK(codec != nullptr);
  if (!codec) return;
  CHECK(codec->info().accelerated && codec->initialize());
  IntelGen6VideoEngine* engine = i->video_engine();
  CHECK(engine && engine->usable() && engine->attached() && engine->y_swizzle() == i->gt()->setup_report().swizzle.y);
  const uint32_t generation = engine->generation();

  // A batch of its own: MI_FLUSH_DW, MI_BATCH_BUFFER_END.
  Gen6VideoBuffer batch;
  CHECK(engine->allocate(4096, &batch) == MemStatus::Ok && batch.valid() && batch.generation == generation);
  ArrayView<uint32_t> w = batch.view().cast<uint32_t>();
  const uint32_t words[6] = {0x13000002u, 0, 0, 0, 0x05000000u, 0};
  for (uint32_t k = 0; k < 6; ++k) w[k] = words[k];
  CHECK(engine->run(batch, 6) == MemStatus::Ok);
  bool ran = false;
  for (const auto& r : b.streamer.batches()) ran |= r.engine == 1 && r.address == static_cast<uint32_t>(batch.gpu) && !r.privileged;
  CHECK(ran && engine->batches() == 1);
  CHECK(engine->run(batch, 0) == MemStatus::BadArgument && engine->run(batch, 5) == MemStatus::BadArgument);
  CHECK(engine->run(batch, 2048) == MemStatus::BadArgument);   // more than the buffer
  // A hang: reported, the engine recovered, the next batch runs.
  Gen6VideoBuffer hung;
  CHECK(engine->allocate(4096, &hung) == MemStatus::Ok);
  ArrayView<uint32_t> hw = hung.view().cast<uint32_t>();
  for (uint32_t k = 0; k < 6; ++k) hw[k] = words[k];
  b.streamer.hang_at(static_cast<uint32_t>(hung.gpu));
  CHECK(engine->run(hung, 6) == MemStatus::Timeout);
  CHECK(engine->hangs() == 1);
  CHECK(engine->run(batch, 6) == MemStatus::Ok && engine->usable());
  engine->release(&hung);
  CHECK(!hung.valid());

  // A whole H.264 stream through the codec device.
  uint32_t video_batches = 0;
  b.streamer.on_video_batch = [&](uint32_t) { ++video_batches; };
  const std::vector<uint8_t> stream = read_data("h264_cavlc.h264");
  CHECK(!stream.empty());
  hardware::DecoderConfig config;
  config.codec = hardware::VideoCodec::H264;
  config.output = hardware::PixelFormat::I420;
  UniquePointer<hardware::IVideoDecoder> session = codec->create_decoder(config);
  CHECK(session);
  hardware::SubmitResult result = hardware::SubmitResult::Invalid;
  const size_t frames = session ? decode_all(*session, ConstByteView(stream.data(), stream.size()), &result) : 0;
  CHECK(result == hardware::SubmitResult::Accepted && frames > 0);
  CHECK(session && session->statistics().errors == 0);
  CHECK(video_batches >= frames);
  CHECK(b.streamer.violations().empty());
  for (const auto& v : b.streamer.violations()) printf("  model: %s\n", v.c_str());

  // An MPEG-2 stream too.
  const std::vector<uint8_t> m2v = read_data("mpeg2_ipp.m2v");
  config.codec = hardware::VideoCodec::Mpeg2;
  UniquePointer<hardware::IVideoDecoder> mpeg2 = codec->create_decoder(config);
  CHECK(mpeg2);
  const uint32_t before = video_batches;
  const size_t mframes = mpeg2 ? decode_all(*mpeg2, ConstByteView(m2v.data(), m2v.size()), &result) : 0;
  CHECK(result == hardware::SubmitResult::Accepted && mframes > 0 && video_batches - before >= mframes);   // a batch for every picture handed out
  CHECK(mpeg2 && mpeg2->statistics().errors == 0 && b.streamer.violations().empty());

  // And a VC-1 Advanced profile stream, a packet per frame (a frame starts at a sequence, entry point or frame start code after the
  // previous frame's units).
  const std::vector<uint8_t> vc1 = read_data("vc1_adv_ipb.vc1");
  CHECK(!vc1.empty());
  config.codec = hardware::VideoCodec::Vc1;
  UniquePointer<hardware::IVideoDecoder> vc1_session = codec->create_decoder(config);
  CHECK(vc1_session);
  if (vc1_session && !vc1.empty()) {
    std::vector<size_t> starts;
    bool in_frame = true;
    for (size_t k = 0; k + 4 <= vc1.size(); ++k) {
      if (vc1[k] || vc1[k + 1] || vc1[k + 2] != 1) continue;
      const int code = vc1[k + 3];
      if ((code == 0x0F || code == 0x0E || code == 0x0D) && in_frame) starts.push_back(k);
      if (code == 0x0F || code == 0x0E || code == 0x0D || code == 0x0B) in_frame = code == 0x0D || code == 0x0B;
    }
    const uint32_t vc1_before = video_batches;
    size_t vframes = 0;
    hardware::VideoFrame f;
    for (size_t k = 0; k < starts.size(); ++k) {
      const size_t end = k + 1 < starts.size() ? starts[k + 1] : vc1.size();
      hardware::VideoPacket packet;
      packet.data = ConstByteView(vc1.data() + starts[k], end - starts[k]);
      packet.pts_us = static_cast<int64_t>(k) * 1000;
      hardware::SubmitResult r = vc1_session->submit(packet);
      while (vc1_session->receive(&f)) ++vframes;
      if (r == hardware::SubmitResult::Full) r = vc1_session->submit(packet);
      CHECK(r == hardware::SubmitResult::Accepted);
      while (vc1_session->receive(&f)) ++vframes;
    }
    vc1_session->flush();
    while (vc1_session->receive(&f)) ++vframes;
    CHECK(vframes == starts.size() && vframes > 0 && video_batches - vc1_before == vframes);   // every picture on the engine
    CHECK(vc1_session->statistics().errors == 0 && b.streamer.violations().empty());
  }

  // Stop: no device; the sessions refuse, also after the next start (their addresses belonged to the old GT).
  i->stop();
  CHECK(i->video_codec() == nullptr && !engine->attached() && !engine->usable());
  hardware::VideoPacket p;
  p.data = ConstByteView(stream.data(), stream.size());
  CHECK(session->submit(p) == hardware::SubmitResult::Invalid);
  engine->release(&batch);   // after the stop: only the memory goes
  CHECK(!batch.valid());
  CHECK(i->start());
  CHECK(i->video_codec() == codec && i->video_engine() == engine && engine->generation() != generation);
  CHECK(session->submit(p) == hardware::SubmitResult::Invalid);
  session = codec->create_decoder(config_for_h264());
  CHECK(session);
  const size_t again = session ? decode_all(*session, ConstByteView(stream.data(), stream.size()), &result) : 0;
  CHECK(result == hardware::SubmitResult::Accepted && again == frames);
  b.streamer.on_video_batch = nullptr;
  session = UniquePointer<hardware::IVideoDecoder>();
  mpeg2 = UniquePointer<hardware::IVideoDecoder>();
  vc1_session = UniquePointer<hardware::IVideoDecoder>();
  i->stop();
  CHECK(b.streamer.violations().empty());
}

// The render engine of the running instance (IntelGen6RenderEngine over the real GT, request path and streamer model) and the 3D device
// over it (sections 9.2, 10.3, 10.5, 11, 13.3, 15.5, 16):
//  - attach: the device's own render context, a copy of the golden image; buffers bound at one address in both tables;
//  - run: unprivileged batches on the render ring in that context and on the blitter ring; every refusal; a hang recovered;
//  - the device: a clear and a draw built by IntelGen6GraphicsDevice and walked by the command-streamer model (11.9 PIPE_CONTROL rules,
//    no command off its engine), present by XY_SRC_COPY_BLT whose pixels the model copies into a surface;
//  - stop: the device gone, the engine detached and its context destroyed; a new generation and a new device at the next start.
namespace g = ::graphics;

uint32_t engine_switches_into(FakeIntelGen6Streamer& s, uint32_t image) {
  uint32_t n = 0;
  for (const auto& w : s.switches()) n += (w.image & 0xFFFFF000u) == (image & 0xFFFFF000u);
  return n;
}

void test_render() {
  Board b;
  UniquePointer<IntelGen6Instance> i = b.make();
  CHECK(i->graphics_device() == nullptr && i->render_engine() == nullptr && i->graphics_status() == MemStatus::NotReady);
  CHECK(i->start());
  IntelGen6RenderEngine* engine = i->render_engine();
  CHECK(engine && engine->attached() && engine->usable() && engine->blitter_usable());
  CHECK(i->graphics_status() == MemStatus::Ok);
  g::IGraphicsDevice* device = i->graphics_device();
  CHECK(device != nullptr && device == i->graphics_part());
  if (!engine || !device) return;
  CHECK(&engine->limits() == &i->gt()->identity().limits());
  const uint32_t generation = engine->generation();
  // A second attach while attached is refused.
  CHECK(engine->attach(*i->gt(), *i->requests()) == MemStatus::Busy);

  // A batch of its own: MI_NOOP, MI_BATCH_BUFFER_END.
  Gen6GpuBuffer batch;
  CHECK(engine->allocate(4096, &batch) == MemStatus::Ok && batch.valid() && batch.generation == generation);
  CHECK(batch.gpu != 0 && batch.gpu % 4096 == 0 && batch.gpu < (1ull << 32));
  // 9.2: bound in the GGTT (the model reads the GGTT; the PPGTT aliases it at the same address).
  CHECK(b.gtt.dword(batch.gpu) == reinterpret_cast<uint32_t*>(batch.view().data()));
  ArrayView<uint32_t> w = batch.view().cast<uint32_t>();
  w[0] = 0;
  w[1] = 0x05000000u;
  const size_t before = b.streamer.batches().size();
  const uint64_t switches_before = b.streamer.switches().size();
  CHECK(engine->run(Engine::Render, batch, 2) == MemStatus::Ok);
  bool on_render = false;
  for (size_t k = before; k < b.streamer.batches().size(); ++k) {
    const auto r = b.streamer.batches()[k];
    on_render |= r.engine == 0 && r.address == static_cast<uint32_t>(batch.gpu) && !r.privileged;
  }
  CHECK(on_render && engine->batches() == 1);
  // 10.5: the batch ran in a context of its own: a switch into an image that is neither the default nor the kernel context.
  const auto sw = b.streamer.switches();
  CHECK(sw.size() > switches_before);
  const uint32_t device_image = sw.empty() ? 0 : sw.back().image;
  CHECK(device_image != 0);
  IntelGen6Requests* requests = i->requests();
  const uint64_t kernel_image = requests->kernel_context() ? requests->kernel_context()->ggtt() : 0;
  CHECK((device_image & 0xFFFFF000u) != (requests->default_context()->ggtt() & 0xFFFFF000u));
  CHECK((device_image & 0xFFFFF000u) != (kernel_image & 0xFFFFF000u));
  // The same context again: no new image.
  CHECK(engine->run(Engine::Render, batch, 2) == MemStatus::Ok);
  CHECK(b.streamer.switches().empty() || (b.streamer.switches().back().image & 0xFFFFF000u) == (device_image & 0xFFFFF000u));
  // The blitter ring (no context there).
  CHECK(engine->run(Engine::Blitter, batch, 2) == MemStatus::Ok);
  bool on_blitter = false;
  for (const auto& r : b.streamer.batches()) on_blitter |= r.engine == 2 && r.address == static_cast<uint32_t>(batch.gpu) && !r.privileged;
  CHECK(on_blitter && engine->batches() == 3);
  // Refusals: the video engine, empty, odd and oversized lengths, an empty buffer; nothing submitted.
  Gen6GpuBuffer none;
  CHECK(engine->run(Engine::Video, batch, 2) == MemStatus::BadArgument);
  CHECK(engine->run(Engine::Render, batch, 0) == MemStatus::BadArgument && engine->run(Engine::Render, batch, 3) == MemStatus::BadArgument);
  CHECK(engine->run(Engine::Render, batch, 1026) == MemStatus::BadArgument && engine->run(Engine::Render, none, 2) == MemStatus::BadArgument);
  CHECK(engine->allocate(0, &none) == MemStatus::BadArgument && engine->allocate(1ull << 32, &none) == MemStatus::BadArgument);
  CHECK(engine->batches() == 3);
  // A size that is not a whole page is rounded up.
  Gen6GpuBuffer odd;
  CHECK(engine->allocate(5000, &odd) == MemStatus::Ok && odd.size() == 8192);
  engine->release(&odd);
  CHECK(!odd.valid() && odd.gpu == 0);

  // A hang on the render ring: Timeout, the engine recovered (15.5), the next batch runs in the device's context again.
  Gen6GpuBuffer hung;
  CHECK(engine->allocate(4096, &hung) == MemStatus::Ok);
  ArrayView<uint32_t> hw = hung.view().cast<uint32_t>();
  hw[0] = 0;
  hw[1] = 0x05000000u;
  b.streamer.hang_at(static_cast<uint32_t>(hung.gpu));
  const uint32_t resets = b.streamer.resets();
  CHECK(engine->run(Engine::Render, hung, 2) == MemStatus::Timeout);
  CHECK(engine->hangs() == 1 && b.streamer.resets() > resets);
  CHECK(engine->usable() && engine->run(Engine::Render, batch, 2) == MemStatus::Ok);
  CHECK(engine_switches_into(b.streamer, device_image) >= 2);
  engine->release(&hung);

  // The 3D device: a pass with a colour clear and a draw, walked by the streamer model.
  IntelGen6GraphicsDevice* part = i->graphics_part();
  g::ImageDesc desc;
  desc.extent = {64, 32};
  desc.format = g::Format::B8G8R8A8Unorm;
  desc.usage = g::kImageColorAttachment | g::kImagePresent;
  g::IImage* image = device->create_image(desc);
  g::ShaderModuleDesc vd;
  vd.stage = g::ShaderStage::Vertex;
  vd.tgsi = "VERT\nDCL IN[0]\nDCL IN[1]\nDCL OUT[0], POSITION\nDCL OUT[1], GENERIC[0]\nMOV OUT[0], IN[0]\nMOV OUT[1], IN[1]\nEND\n";
  g::ShaderModuleDesc fd;
  fd.stage = g::ShaderStage::Fragment;
  fd.tgsi = "FRAG\nDCL IN[0], GENERIC[0], PERSPECTIVE\nDCL OUT[0], COLOR[0]\nMOV OUT[0], IN[0]\nEND\n";
  g::IShaderModule* vs = device->create_shader_module(vd);
  g::IShaderModule* fs = device->create_shader_module(fd);
  g::GraphicsPipelineDesc pd;
  pd.vertex_shader = vs;
  pd.fragment_shader = fs;
  pd.vertex_stride = 32;
  pd.attributes[0] = {0, g::VertexFormat::Float4, 0};
  pd.attributes[1] = {1, g::VertexFormat::Float4, 16};
  pd.attribute_count = 2;
  pd.varying_count = 1;
  pd.cull_mode = g::CullMode::None;
  g::IPipeline* pipeline = vs && fs ? device->create_graphics_pipeline(pd) : nullptr;
  const float vertices[24] = {-1, -1, 0.5f, 1, 1, 0, 0, 1, 1, -1, 0.5f, 1, 0, 1, 0, 1, 0, 1, 0.5f, 1, 0, 0, 1, 1};
  g::IBuffer* vb = device->create_buffer(sizeof(vertices), g::kBufferVertex);
  CHECK(image && pipeline && vb);
  if (!image || !pipeline || !vb) return;
  ByteView mapped = vb->map();
  CHECK(mapped.size() >= sizeof(vertices));
  if (mapped.size() >= sizeof(vertices)) mapped.first(sizeof(vertices)).copy_from(ConstByteView(reinterpret_cast<const uint8_t*>(vertices), sizeof(vertices)));
  vb->unmap();
  g::ICommandBuffer* cb = device->create_command_buffer();
  CHECK(cb != nullptr);
  if (!cb) return;
  cb->begin();
  g::RenderPassBegin rp;
  rp.color = image;
  rp.clear_color = true;
  rp.clear_color_value = {0.25f, 0.5f, 0.75f, 1.0f};
  cb->begin_render_pass(rp);
  cb->bind_pipeline(pipeline);
  cb->bind_vertex_buffer(vb);
  cb->draw(3);
  cb->end_render_pass();
  const size_t render_before = b.streamer.batches().size();
  const size_t commands_before = b.streamer.state_commands().size();
  CHECK(device->submit(cb));
  CHECK(part->batches_submitted() >= 1);
  bool device_batch = false;
  const auto runs = b.streamer.batches();
  for (size_t k = render_before; k < runs.size(); ++k)
    device_batch |= runs[k].engine == 0 && runs[k].address == static_cast<uint32_t>(part->command_address()) && !runs[k].privileged;
  CHECK(device_batch);
  // The model walked the whole batch to MI_BATCH_BUFFER_END: the set-up, STATE_BASE_ADDRESS, two 3DPRIMITIVEs (the clear's RECTLIST
  // and the draw), every PIPE_CONTROL by the 11.9 rules.
  const auto commands = b.streamer.state_commands();
  uint32_t primitives = 0, sba = 0;
  for (size_t k = commands_before; k < commands.size(); ++k) {
    primitives += (commands[k] >> 16 & 0xFF00u) == 0x7B00u;
    sba += (commands[k] >> 16) == 0x6101u;
  }
  CHECK(primitives == 2 && sba >= 1);
  CHECK(b.streamer.violations().empty());
  for (const auto& v : b.streamer.violations()) printf("  model: %s\n", v.c_str());

  // Present: none without a display (this board has no PCH); with a surface, XY_SRC_COPY_BLT on the blitter ring, the pixels copied.
  CHECK(!device->present(image));
  Gen6GpuBuffer screen;
  CHECK(engine->allocate(128 * 64 * 4, &screen) == MemStatus::Ok);
  GdPresentSurface surface;
  surface.address = static_cast<uint32_t>(screen.gpu);
  surface.pitch = 128 * 4;
  surface.width = 128;
  surface.height = 64;
  CHECK(part->set_present_surface(surface) == MemStatus::Ok);
  std::vector<uint32_t> pixels(64 * 32);
  for (uint32_t k = 0; k < pixels.size(); ++k) pixels[k] = 0xFF000000u | (k * 2654435761u >> 8);
  CHECK(image->write_pixels(ArrayView<const uint32_t>(pixels.data(), pixels.size())));
  const uint32_t blits = b.streamer.blits();
  CHECK(device->present(image));
  CHECK(b.streamer.blits() == blits + 1 && b.streamer.violations().empty());
  ArrayView<uint32_t> shown = screen.view().cast<uint32_t>();
  bool same = true, outside_clear = true;
  for (uint32_t y = 0; y < 64; ++y)
    for (uint32_t x = 0; x < 128; ++x) {
      if (x < 64 && y < 32) same &= shown[y * 128 + x] == pixels[y * 64 + x];
      else outside_clear &= shown[y * 128 + x] == 0;
    }
  CHECK(same && outside_clear);
  for (const auto& v : b.streamer.violations()) printf("  model: %s\n", v.c_str());
  // graphics_device() without a display points the device at no surface: present refuses again.
  CHECK(i->graphics_device() == device);
  device->destroy_command_buffer(cb);
  device->destroy_buffer(vb);
  device->destroy_pipeline(pipeline);
  device->destroy_shader_module(vs);
  device->destroy_shader_module(fs);
  device->destroy_image(image);

  // Stop: the device gone, the engine detached, its context destroyed, nothing runs.
  i->stop();
  CHECK(i->graphics_device() == nullptr && i->graphics_part() == nullptr && !engine->attached() && !engine->usable());
  CHECK(!engine->blitter_usable() && i->graphics_status() == MemStatus::NotReady);
  CHECK(engine->run(Engine::Render, batch, 2) == MemStatus::NotReady);
  Gen6GpuBuffer late;
  CHECK(engine->allocate(4096, &late) == MemStatus::NotReady && !late.valid());
  engine->release(&batch);   // after the stop: only the memory goes
  engine->release(&screen);
  CHECK(!batch.valid() && !screen.valid());
  // The next start: the same engine, a new generation, a new device that works.
  CHECK(i->start());
  CHECK(i->render_engine() == engine && engine->attached() && engine->generation() != generation);
  g::IGraphicsDevice* again = i->graphics_device();
  CHECK(again != nullptr && i->graphics_status() == MemStatus::Ok);
  CHECK(engine->allocate(4096, &batch) == MemStatus::Ok);
  w = batch.view().cast<uint32_t>();
  w[0] = 0;
  w[1] = 0x05000000u;
  CHECK(engine->run(Engine::Render, batch, 2) == MemStatus::Ok);
  engine->release(&batch);
  i->stop();
  CHECK(b.streamer.violations().empty());
}

// Section 16: a pre-production part (revision below 8) has no blitter for the device: run() refuses it; the 3D device runs (and presents
// through the 3D pipeline: IntelGen6PixelTest).
void test_render_preproduction() {
  Board b(0x0116, 7);
  UniquePointer<IntelGen6Instance> i = b.make();
  CHECK(i->start());
  IntelGen6RenderEngine* engine = i->render_engine();
  CHECK(engine && engine->attached() && !engine->blitter_usable());
  CHECK(i->graphics_device() != nullptr);
  if (!engine) return;
  Gen6GpuBuffer batch;
  CHECK(engine->allocate(4096, &batch) == MemStatus::Ok);
  ArrayView<uint32_t> w = batch.view().cast<uint32_t>();
  w[0] = 0;
  w[1] = 0x05000000u;
  CHECK(engine->run(Engine::Blitter, batch, 2) == MemStatus::Unsupported);
  CHECK(engine->run(Engine::Render, batch, 2) == MemStatus::Ok && engine->batches() == 1);
  engine->release(&batch);
  i->stop();
}

// A device that cannot initialize (command buffer limits out of range): no device, the reason kept, the GT and the video engine run.
void test_render_refused() {
  Board b;
  UniquePointer<IntelGen6Instance> i = b.make();
  i->graphics_limits().command_bytes = 4096;   // below the 8 KiB minimum
  CHECK(i->start());
  CHECK(i->graphics_device() == nullptr && i->graphics_status() == MemStatus::BadArgument);
  CHECK(i->render_engine() && i->render_engine()->attached() && i->video_codec() != nullptr);
  i->stop();
  CHECK(i->render_engine() && !i->render_engine()->attached());
  i->graphics_limits().command_bytes = kGdCommandBytes;
  CHECK(i->start() && i->graphics_device() != nullptr);
  i->stop();
}

// The heartbeat thread runs between waits and ends with stop().
void test_heartbeat_thread() {
  Board b;
  UniquePointer<IntelGen6Instance> i = b.make();
  i->requests_config().heartbeat_us = 20'000;
  CHECK(i->start());
  CHECK(i->heartbeat_running());
  i->stop();
  CHECK(!i->heartbeat_running());
}

// The configuration-space adapter and BAR sizing.
void test_pci_config() {
  FakeIntelGen6Pci pci(0x0126, 9, 0x123400000ull, 4 * MiB, kBar2, 512 * MiB);
  IntelGen6PciConfig config(pci, {0, 2, 0});
  CHECK(config.length() == 256 && IntelGen6PciConfig().length() == 0);
  CHECK(config.read16(0) == 0x8086 && config.read16(2) == 0x0126 && config.read8(8) == 9 && config.read8(0x0B) == 0x03);
  CHECK(config.read(0x10, 8) == (0x123400000ull | 0x4u));
  CHECK(config.read(0x101, 1) == ~uint64_t{0} && config.read(0x03, 2) == ~uint64_t{0} && config.read(0xFC, 8) == ~uint64_t{0});
  pci.set_dword(0x04, 0x00100000u | (1u << 29));   // a status bit set (write one to clear)
  config.write16(0x04, 0x0006);
  CHECK(pci.dword(0x04) == (0x00100000u | (1u << 29) | 0x0006u));   // the status bits survive the narrow write
  config.write8(0x41, 0xAB);
  CHECK(pci.dword(0x40) == 0x0000AB00u);
  PciBar bar;
  CHECK(pci_bar_size(config, kPciBar0, &bar) && bar.memory && bar.is64 && !bar.prefetchable && bar.base == 0x123400000ull && bar.bytes == 4 * MiB);
  CHECK(pci_bar_size(config, kPciBar2, &bar) && bar.prefetchable && bar.base == kBar2 && bar.bytes == 512 * MiB);
  CHECK((pci.dword(0x10) & ~0xFu) == 0x23400000u && pci.dword(0x14) == 1u && pci.command() == 0x0006);
  CHECK(!pci_bar_size(config, 0x0C, &bar) && !pci_bar_size(config, 0x12, &bar) && !pci_bar_size(config, 0x24, &bar));
  CHECK(!pci_bar_size(config, 0x20, &bar));   // unimplemented
  pci.set_dword(0x20, 0xE001u);               // an I/O BAR
  CHECK(!pci_bar_size(config, 0x20, &bar));
  uint64_t address = 0;
  CHECK(msi_address(0x12, &address) && address == 0xFEE12000u && !msi_address(0x100, &address));
}

void test_cpu_frequency() {
  // Whatever the host CPU says, the reading is either unknown or a plausible frequency.
  const uint32_t mhz = cpuid_max_mhz();
  CHECK(mhz == 0 || (mhz >= 100 && mhz <= 10000));
}

}  // namespace

int main() {
  test_registration();
  test_factory();
  test_start_stop();
  test_polling();
  test_firmware_plane();
  test_suspend_resume();
  test_start_failures();
  test_heartbeat_thread();
  test_video();
  test_render();
  test_render_preproduction();
  test_render_refused();
  test_pci_config();
  test_cpu_frequency();
  if (g_failed) {
    printf("IntelGen6InstanceTest: %d FAILED\n", g_failed);
    return 1;
  }
  printf("IntelGen6InstanceTest: all passed\n");
  return 0;
}
