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

// Host tests only: a Raspberry Pi display for the whole Vc4Display unit (docs/Hardware/DriverArchitecture.md 7.2): device models of the HVS, the pixel
// valves, the HDMI controllers (FakeVc4DisplayHdmi), the VEC, the `brcm,l2-intc` controllers and the firmware mailbox, a devicetree made of
// FakePlatformBus nodes at the CPU addresses of section 4 of docs/Hardware/Broadcom/Vc4Display.md, FakeResourceControl with the clock rates of the
// pretend firmware, FakeInterruptLines (GIC INTIDs), FakeDriverTime and DMA memory low enough for every chip's DMA window. services() lends the models
// through register_spaces, so a DriverHost finds everything as on the machine; native_setup() builds the description the registration would, for tests of
// the backend and the device by themselves.
//
// Assumptions of this model (each from the document; none checked on hardware):
// - The register blocks answer as plain registers except: SCALER_DISPSTAT and PV_INTSTAT are write-one-to-clear; SCALER_DISPSTATx reads EMPTY; GEN6
//   SCALER6_CXM_SIZE reads 8192 and SCALER6_VERSION reads the stepping (0x54 D0); PV_V_CONTROL.VIDEN reads back what was written (the 1 ms poll ends at
//   once); the HDMI behaviour is FakeVc4DisplayHdmi's.
// - A `brcm,l2-intc` (section 4): CPU_STATUS holds raised inputs, CPU_CLEAR clears them, MASK_SET / MASK_CLEAR set and clear bits of CPU_MASK_STATUS,
//   which starts all unmasked (so that the driver's quiesce is what masks them). Its GIC line is raised when an unmasked input is raised.
// - The mailbox (section 8): MAIL1_STA never reads FULL; a write to MAIL1_WRT is a property message at that bus address, answered at once: MAIL0_RD then
//   holds the same word and MAIL0_STA clears EMPTY until MAIL0_RD is read. The firmware answers NOTIFY_DISPLAY_DONE and GET_MAX_CLOCK_RATE(CORE) itself
//   and hands any other message to FakeVc4FirmwareKms.
// - The firmware's clocks: the HSM runs at 216 MHz before any mode, `cec` at 27 MHz and `audio` at 216 MHz.
#pragma once
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>
#include "DriverEventLog.hpp"
#include "FakeDriverTime.hpp"
#include "FakeInterruptLines.hpp"
#include "FakePlatformBus.hpp"
#include "FakeResourceControl.hpp"
#include "FakeVc4DisplayFirmwareKms.hpp"
#include "FakeVc4DisplayHdmi.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/Driver/DriverRegistry.hpp"
#include "Hardware/GraphicsProcessingUnit/Broadcom/Vc4Display/Vc4DisplayFirmware.hpp"
#include "Hardware/GraphicsProcessingUnit/Broadcom/Vc4Display/Vc4DisplayL2Intc.hpp"
#include "Hardware/GraphicsProcessingUnit/Broadcom/Vc4Display/Vc4DisplayNative.hpp"
#include "Hardware/GraphicsProcessingUnit/Broadcom/Vc4Display/Vc4DisplayRegisters.hpp"
#include "RegisterModel.hpp"

namespace drivertest {

// Device memory below 1 GiB (the BCM2711 HVS reaches only the low 1 GiB, the BCM2835 512 MiB: section 4), heap memory from malloc. Failures can be
// planned at any allocation; the live counts show leaks.
class Vc4LowArena final : public allocators::IAllocator {
 public:
  static constexpr uint64_t kBytes = 64ull << 20;
  Vc4LowArena() {
    for (uint64_t hint = 0x10000000; hint < 0x1c000000 && !base_; hint += kBytes) {
      void* region = mmap(reinterpret_cast<void*>(hint), kBytes, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE | MAP_NORESERVE, -1, 0);
      if (region != MAP_FAILED) base_ = static_cast<uint8_t*>(region);
    }
    if (!base_) abort();
  }
  ~Vc4LowArena() {
    munmap(base_, kBytes);
    for (auto& [pointer, size] : heap_) free(pointer);
  }
  Vc4LowArena(const Vc4LowArena&) = delete;
  Vc4LowArena& operator=(const Vc4LowArena&) = delete;

  void* allocate(uint64_t size) override { return heap(size, 16); }
  void* allocate_aligned(uint64_t size, uint64_t alignment) override { return heap(size, alignment); }
  void* allocate_dma(uint64_t size, uint64_t alignment) override { return device(size, alignment); }
  void* allocate_device(uint64_t size, uint64_t alignment) override { return device(size, alignment); }
  void deallocate(void* pointer) override {
    if (!pointer) return;
    std::lock_guard<std::mutex> guard(mutex_);
    if (auto found = device_.find(static_cast<uint8_t*>(pointer)); found != device_.end()) {
      memset(found->first, 0xa5, found->second);   // (poison: a device model reading freed memory sees garbage)
      free_.push_back({found->first, found->second});
      device_.erase(found);
      return;
    }
    auto found = heap_.find(pointer);
    if (found == heap_.end()) abort();   // not from this arena, or freed twice
    free(pointer);
    heap_.erase(found);
  }

  void fail_after(uint32_t allocations) {
    std::lock_guard<std::mutex> guard(mutex_);
    fail_in_ = allocations;
    failing_ = true;
  }
  void clear_failures() {
    std::lock_guard<std::mutex> guard(mutex_);
    failing_ = false;
  }
  uint64_t live() const {
    std::lock_guard<std::mutex> guard(mutex_);
    return device_.size() + heap_.size();
  }
  bool device_range_ok(uint64_t address, uint64_t size) const {
    std::lock_guard<std::mutex> guard(mutex_);
    for (const auto& [pointer, bytes] : device_) {
      const uint64_t start = reinterpret_cast<uint64_t>(pointer);
      if (address >= start && size <= bytes && address - start <= bytes - size) return true;
    }
    return false;
  }

 private:
  bool should_fail() {
    if (!failing_) return false;
    if (fail_in_ == 0) return true;
    --fail_in_;
    return false;
  }
  void* heap(uint64_t size, uint64_t alignment) {
    std::lock_guard<std::mutex> guard(mutex_);
    if (size == 0 || should_fail()) return nullptr;
    if (alignment < 16) alignment = 16;
    void* pointer = aligned_alloc(alignment, (size + alignment - 1) & ~(alignment - 1));
    if (pointer) heap_[pointer] = size;
    return pointer;
  }
  void* device(uint64_t size, uint64_t alignment) {
    std::lock_guard<std::mutex> guard(mutex_);
    if (size == 0 || should_fail()) return nullptr;
    if (alignment < 64) alignment = 64;
    for (auto it = free_.begin(); it != free_.end(); ++it) {
      if (it->second == size && (reinterpret_cast<uint64_t>(it->first) & (alignment - 1)) == 0) {
        uint8_t* pointer = it->first;
        free_.erase(it);
        device_[pointer] = size;
        return pointer;
      }
    }
    const uint64_t at = (next_ + alignment - 1) & ~(alignment - 1);
    if (at > kBytes || size > kBytes - at) return nullptr;
    next_ = at + size;
    device_[base_ + at] = size;
    return base_ + at;
  }

  mutable std::mutex mutex_;
  uint8_t* base_ = nullptr;
  uint64_t next_ = 0;
  std::map<uint8_t*, uint64_t> device_;
  std::vector<std::pair<uint8_t*, uint64_t>> free_;
  std::map<void*, uint64_t> heap_;
  uint32_t fail_in_ = 0;
  bool failing_ = false;
};

// One `brcm,l2-intc` with its GIC line.
class FakeVc4L2Intc {
 public:
  FakeVc4L2Intc(const std::string& name, FakeInterruptLines& lines, uint32_t gic) : regs(name, 0x30), lines_(lines), gic_(gic) {
    using namespace hardware::vc4_display;
    regs.define(kL2CpuClear).clears(kL2CpuStatus);
    regs.define(kL2CpuMaskStatus).read_only();
    regs.define(kL2CpuMaskSet).on_write([this](uint64_t v) { regs.poke_bits(kL2CpuMaskStatus, v); });
    regs.define(kL2CpuMaskClear).on_write([this](uint64_t v) { regs.poke_bits(kL2CpuMaskStatus, 0, v); });
  }
  RegisterModel regs;
  // Raises an input; the GIC line goes off when the input is not masked.
  void raise(uint32_t input) {
    using namespace hardware::vc4_display;
    regs.poke_bits(kL2CpuStatus, uint64_t{1} << input);
    if (!(regs.peek(kL2CpuMaskStatus) & (uint64_t{1} << input))) (void)lines_.raise(gic_);
  }
  bool masked(uint32_t input) const { return (regs.peek(hardware::vc4_display::kL2CpuMaskStatus) >> input) & 1; }

 private:
  FakeInterruptLines& lines_;
  uint32_t gic_;
};

// The mailbox registers and the firmware behind them.
class FakeVc4Mailbox {
 public:
  FakeVc4Mailbox(Vc4LowArena& arena, uint64_t bus_offset) : regs("mbox", 0x40), arena_(arena), bus_offset_(bus_offset) {
    using Port = hardware::vc4_display::RegisterMailboxPort;
    regs.define(Port::kReadStatus).reset_value(Port::kEmpty);
    regs.define(Port::kRead).on_read([this](uint64_t v) {
      regs.poke(Port::kReadStatus, Port::kEmpty);
      return v;
    });
    regs.define(Port::kWrite).on_write([this](uint64_t v) {
      if (!answers) return;   // a dead firmware: the receive times out
      answer(static_cast<uint32_t>(v));
      regs.poke(Port::kRead, v);
      regs.poke(Port::kReadStatus, 0);
    });
  }
  RegisterModel regs;
  FakeVc4FirmwareKms kms;
  bool answers = true;
  uint32_t max_core_hz = 600'000'000;
  bool max_clock_fails = false;
  std::vector<std::string> tags;   // "notify", "max_clock", "fkms"
  uint32_t bad_messages = 0;

 private:
  void answer(uint32_t value) {
    const uint64_t bus = value & ~0xfu;
    if ((value & 0xf) != hardware::kVcMailboxPropertyChannel || bus < bus_offset_) {
      ++bad_messages;
      return;
    }
    const uint64_t physical = bus - bus_offset_;
    if (!arena_.device_range_ok(physical, 64 * 4)) {   // the firmware reads memory only through the DMA window: the message must be device memory
      ++bad_messages;
      return;
    }
    uint32_t* words = reinterpret_cast<uint32_t*>(hardware::driver::dma_pointer(physical));
    const uint32_t first = words[2];
    if (first == hardware::vc4_display::kTagNotifyDisplayDone) {
      tags.push_back("notify");
      words[4] = 0x80000000;
      words[1] = 0x80000000;
      return;
    }
    if (first == 0x00030004) {
      tags.push_back("max_clock");
      words[4] = 0x80000008;
      words[6] = max_core_hz;
      words[1] = (words[5] == 4 && !max_clock_fails) ? 0x80000000 : 0x80000001;
      return;
    }
    tags.push_back("fkms");
    for (uint32_t i = 0; i < 64; ++i) kms.words_[i] = words[i];
    (void)kms.send(hardware::kVcMailboxPropertyChannel, FakeVc4FirmwareKms::kBus);
    uint32_t ignored = 0;
    (void)kms.receive(hardware::kVcMailboxPropertyChannel, &ignored);
    for (uint32_t i = 0; i < 64; ++i) words[i] = kms.words_[i];
  }

  Vc4LowArena& arena_;
  uint64_t bus_offset_;
};

enum class BoardChip : uint8_t { Bcm2837, Bcm2711, Bcm2712D0 };

class FakeVc4DisplayBoard {
 public:
  using Kind = hardware::driver::PlatformReferenceKind;
  using HdmiVariant = hardware::vc4_display::HdmiVariant;
  using PlatformDevice = hardware::driver::PlatformDevice;

  // GIC INTIDs of the board (SPI + 32), arbitrary but distinct.
  static constexpr uint32_t kHvsLine = 129, kAonLine = 128, kDispLine = 130, kPvLineBase = 140;

  struct Options {
    bool hdmi1 = true;          // the second HDMI node (BCM2711/2712)
    bool vec = true;            // the VEC node (BCM2837/BCM2711)
    bool firmware_kms = false;  // a `raspberrypi,rpi-firmware-kms*` node, enabled
    bool top_node = true;
    bool mailbox = true;
  };

  explicit FakeVc4DisplayBoard(BoardChip which) : FakeVc4DisplayBoard(which, Options{}) {}
  FakeVc4DisplayBoard(BoardChip which, const Options& options) : chip_(which), options_(options), spaces_(*this) {
    const bool b2711 = which == BoardChip::Bcm2711, b2712 = which == BoardChip::Bcm2712D0;
    info = &hardware::vc4_display::chip_info(b2712 ? hardware::vc4_display::Chip::Bcm2712D0
                                                   : (b2711 ? hardware::vc4_display::Chip::Bcm2711 : hardware::vc4_display::Chip::Bcm2837));
    const uint64_t periph = b2712 ? 0x1000000000ull : (b2711 ? 0xfe000000ull : 0x3f000000ull);
    mailbox = std::make_unique<FakeVc4Mailbox>(arena, info->dma.bus_offset);
    // The top node, the SoC (for the GEN4 DMA alias) and the firmware's mailbox.
    if (options.top_node) add_node(FakePlatformBus::make("gpu", b2712 ? "brcm,bcm2712-vc6" : (b2711 ? "brcm,bcm2711-vc5" : "brcm,bcm2835-vc4")));
    if (!b2712 && !b2711) add_node(FakePlatformBus::make("soc", "brcm,bcm2837"));
    if (options.mailbox) {
      PlatformDevice d = FakePlatformBus::make("mailbox@7e00b880", "brcm,bcm2835-mbox");
      lend(d, "", periph + (b2712 ? 0x7c013880 : 0xb880), 0x40, &mailbox->regs);
      add_node(d);
    }
    // HVS.
    hvs = std::make_unique<RegisterModel>("hvs", info->hvs_window_bytes, &log);
    {
      namespace reg = hardware::vc4_display::reg;
      if (!b2712) {
        hvs->define(reg::kScalerDispstat).write_one_to_clear();
        for (uint32_t x = 0; x < hardware::vc4_display::kFifoCount; ++x) hvs->define(reg::scaler_dispstatx(x)).reset_value(reg::kScalerDispstatxEmpty);
      } else {
        hvs->define(reg::kScaler6CxmSize).reset_value(8192).read_only();
        hvs->define(0x000).reset_value(hardware::vc4_display::kVersionD0).read_only();
      }
      PlatformDevice d = FakePlatformBus::make("hvs@7e400000", b2712 ? "brcm,bcm2712-hvs" : (b2711 ? "brcm,bcm2711-hvs" : "brcm,bcm2835-hvs"));
      lend(d, "", periph + (b2712 ? 0x7c580000 : 0x400000), info->hvs_window_bytes, hvs.get());
      if (!b2712) FakePlatformBus::add_interrupt(d, "", kHvsLine);
      if (b2711) FakePlatformBus::add_reference(d, Kind::Clock, "", 1);
      if (b2712) {
        FakePlatformBus::add_reference(d, Kind::Clock, "core", 1);
        FakePlatformBus::add_reference(d, Kind::Clock, "disp", 1);
      }
      hvs_node = add_node(d);
    }
    // Pixel valves.
    static const uint64_t kPv2711[5] = {0x206000, 0x207000, 0x20a000, 0xc12000, 0x216000};
    static const uint64_t kPv2837[3] = {0x206000, 0x207000, 0x807000};
    static const uint64_t kPv2712[2] = {0x7c410000, 0x7c411000};
    for (uint32_t p = 0; p < info->pixel_valve_count; ++p) {
      pv[p] = std::make_unique<RegisterModel>("pv" + std::to_string(p), 0x100, &log);
      pv[p]->define(hardware::vc4_display::reg::kPvIntstat).write_one_to_clear();
      PlatformDevice d = FakePlatformBus::make(("pixelvalve@" + std::to_string(p)).c_str(), info->pixel_valves[p].compatible);
      lend(d, "", periph + (b2712 ? kPv2712[p] : (b2711 ? kPv2711[p] : kPv2837[p])), 0x100, pv[p].get());
      FakePlatformBus::add_interrupt(d, "", kPvLineBase + p);
      add_node(d);
    }
    // HDMI.
    const uint32_t ports = b2712 || b2711 ? (options.hdmi1 ? 2 : 1) : 1;
    for (uint32_t port = 0; port < ports; ++port) {
      const HdmiVariant v = b2712 ? (port ? HdmiVariant::Bcm2712Hdmi1 : HdmiVariant::Bcm2712Hdmi0)
                                  : (b2711 ? (port ? HdmiVariant::Bcm2711Hdmi1 : HdmiVariant::Bcm2711Hdmi0) : HdmiVariant::Bcm2835);
      hdmi[port] = std::make_unique<FakeVc4DisplayHdmi>(v, &log, port == 1 ? &hdmi[0]->block(HdmiBlock::Hd) : nullptr);
      const char* compatible = b2712 ? (port ? "brcm,bcm2712-hdmi1" : "brcm,bcm2712-hdmi0")
                                     : (b2711 ? (port ? "brcm,bcm2711-hdmi1" : "brcm,bcm2711-hdmi0") : "brcm,bcm2835-hdmi");
      PlatformDevice d = FakePlatformBus::make(("hdmi@" + std::to_string(port)).c_str(), compatible);
      const uint32_t used = hardware::vc4_display::hdmi_blocks_used(v);
      for (uint32_t b = 1; b < hardware::vc4_display::reg::kHdmiBlockCount; ++b) {
        if (!(used & (1u << b))) continue;
        const HdmiBlock block = static_cast<HdmiBlock>(b);
        RegisterModel& model = port == 1 && block == HdmiBlock::Hd ? hdmi[0]->block(HdmiBlock::Hd) : hdmi[port]->block(block);
        // The shared `hd` block at one address; the others at made-up addresses inside the peripheral window (the driver finds them by name).
        const uint64_t base = block == HdmiBlock::Hd ? periph + 0xf20000 : periph + 0xf00000 + port * 0x8000 + b * 0x800;
        const StringView name = hardware::vc4_display::hdmi_block_name(block);
        lend(d, std::string(name.data(), name.size()).c_str(), base, model.length(), &model);
      }
      if (v == HdmiVariant::Bcm2835) {
        FakePlatformBus::add_reference(d, Kind::Clock, "pixel", 1);
        FakePlatformBus::add_reference(d, Kind::Clock, "hdmi", 1);
      } else {
        for (const char* c : {"hdmi", "bvb", "audio", "cec"}) FakePlatformBus::add_reference(d, Kind::Clock, c, 1);
        FakePlatformBus::add_reference(d, Kind::Reset, "", 2);
      }
      hdmi_node[port] = add_node(d);
    }
    // VEC.
    if (options.vec && !b2712) {
      vec = std::make_unique<RegisterModel>("vec", 0x1000, &log);
      PlatformDevice d = FakePlatformBus::make("vec@7e806000", b2711 ? "brcm,bcm2711-vec" : "brcm,bcm2835-vec");
      lend(d, "", periph + (b2711 ? 0xc13000 : 0x806000), 0x1000, vec.get());
      FakePlatformBus::add_reference(d, Kind::Clock, "", 1);
      FakePlatformBus::add_reference(d, Kind::PowerDomain, "", 3);
      vec_node = add_node(d);
    }
    // The interrupt controllers in front of the display.
    if (b2711 || b2712) {
      aon = std::make_unique<FakeVc4L2Intc>("aon", lines, kAonLine);
      PlatformDevice d = FakePlatformBus::make("interrupt-controller@aon", "brcm,l2-intc");
      lend(d, "", b2712 ? 0x107d510600ull : 0xfef00100ull, 0x30, &aon->regs);
      FakePlatformBus::add_interrupt(d, "", kAonLine);
      add_node(d);
    }
    if (b2712) {
      disp = std::make_unique<FakeVc4L2Intc>("disp", lines, kDispLine);
      PlatformDevice d = FakePlatformBus::make("interrupt-controller@disp", "brcm,l2-intc");
      lend(d, "", 0x107c502000ull, 0x30, &disp->regs);
      FakePlatformBus::add_interrupt(d, "", kDispLine);
      add_node(d);
    }
    if (options.firmware_kms) {
      smi = std::make_unique<RegisterModel>("smi", 0x100, &log);
      PlatformDevice d = FakePlatformBus::make("firmwarekms@7e600000",
                                               b2712 ? "raspberrypi,rpi-firmware-kms-2712" : (b2711 ? "raspberrypi,rpi-firmware-kms-2711" : "raspberrypi,rpi-firmware-kms"));
      if (!b2712) lend(d, "", periph + 0x600000, 0x100, smi.get());
      FakePlatformBus::add_interrupt(d, "", 150);
      add_node(d);
    }
    for (uint32_t i = 0; i < bus.device_count(); ++i) {
      const PlatformDevice& d = *bus.device(i);
      resources.set_rate(d, "hdmi", 216'000'000);
      resources.set_rate(d, "cec", 27'000'000);
      resources.set_rate(d, "audio", 216'000'000);
    }
  }

  // --- What a DriverHost is given (`platform` is set by DriverHost::start_platform_devices).
  hardware::driver::DriverServices services() {
    hardware::driver::DriverServices s;
    s.allocator = &arena;
    s.register_spaces = &spaces_;
    s.time = &time;
    s.interrupts = &lines;
    s.resources = with_resources ? &resources : nullptr;
    return s;
  }

  // The description the registration builds, for the backend by itself (with a DDC bus the registration cannot lend yet).
  hardware::vc4_display::NativeSetup native_setup(hardware::II2cBus* ddc0 = nullptr, hardware::II2cBus* ddc1 = nullptr) {
    namespace v = hardware::vc4_display;
    v::NativeSetup s;
    s.allocator = &arena;
    s.time = &time;
    s.interrupts = &lines;
    s.resources = &resources;
    s.chip = info;
    s.dma = info->dma;
    s.hvs = hvs.get();
    s.hvs_device = bus.device(hvs_node);
    if (chip_ != BoardChip::Bcm2712D0) s.hvs_line = v::LineSetup{true, kHvsLine, true, true};
    for (uint32_t p = 0; p < info->pixel_valve_count; ++p) {
      s.pixel_valves[p].regs = pv[p].get();
      s.pixel_valves[p].info = &info->pixel_valves[p];
      s.pixel_valves[p].line = v::LineSetup{true, kPvLineBase + p, true, true};
      ++s.pixel_valve_count;
    }
    for (uint32_t port = 0; port < 2; ++port) {
      if (!hdmi[port]) continue;
      v::NativeSetup::HdmiSetup& h = s.hdmi[s.hdmi_count++];
      h.port = static_cast<uint8_t>(port);
      h.device = bus.device(hdmi_node[port]);
      h.ddc = port == 0 ? ddc0 : ddc1;
      const uint32_t used = v::hdmi_blocks_used(hdmi[port]->regs.variant());
      for (uint32_t b = 1; b < v::reg::kHdmiBlockCount; ++b)
        if (used & (1u << b)) h.blocks[b] = port == 1 && b == static_cast<uint32_t>(HdmiBlock::Hd) ? &hdmi[0]->block(HdmiBlock::Hd) : &hdmi[port]->block(static_cast<HdmiBlock>(b));
    }
    if (vec) {
      s.vec = vec.get();
      s.vec_device = bus.device(vec_node);
    }
    if (aon) {
      s.aon_intr = &aon->regs;
      s.aon_line = v::LineSetup{true, kAonLine, true, true};
    }
    if (disp) s.disp_intr = &disp->regs;
    return s;
  }

  // --- Events
  // A vblank at pixel valve `p` (VFP_START raised, its line raised if enabled).
  void vblank(uint32_t p) {
    namespace reg = hardware::vc4_display::reg;
    if (!(pv[p]->peek(reg::kPvInten) & reg::kPvIntVfpStart)) return;
    pv[p]->poke_bits(reg::kPvIntstat, reg::kPvIntVfpStart);
    (void)lines.raise(kPvLineBase + p);
  }
  // The HDMI port's hotplug input of `aon_intr` (section 4 table): connected or removed.
  void hotplug(uint32_t port, bool connected) {
    hdmi[port]->connected = connected;
    if (!aon) return;
    const auto inputs = hardware::vc4_display::hdmi_intc_inputs(info->chip, static_cast<uint8_t>(port));
    if (inputs) aon->raise(connected ? inputs->hpd_connected : inputs->hpd_removed);
  }
  bool pv_running(uint32_t p) const {
    namespace reg = hardware::vc4_display::reg;
    return (pv[p]->peek(reg::kPvControl) & reg::kPvControlEn) && (pv[p]->peek(reg::kPvVControl) & reg::kPvVcontrolViden);
  }
  bool pv_off(uint32_t p) const {
    namespace reg = hardware::vc4_display::reg;
    return !(pv[p]->peek(reg::kPvControl) & reg::kPvControlEn) && !(pv[p]->peek(reg::kPvVControl) & reg::kPvVcontrolViden) && pv[p]->peek(reg::kPvInten) == 0;
  }
  // Whether display-list SRAM holds `value` somewhere past the reserved words (a framebuffer address in a plane entry).
  bool dlist_holds(uint32_t value) const {
    const uint32_t words = info->generation == hardware::vc4_display::Generation::Gen6 ? 8192 : info->dlist_words;
    for (uint32_t w = 32; w < words; ++w)
      if (info->dlist_offset + w * 4 + 4 <= hvs->length() && static_cast<uint32_t>(hvs->peek(info->dlist_offset + w * 4)) == value) return true;
    return false;
  }
  uint64_t violations() const {
    uint64_t n = hvs->violations().size() + mailbox->bad_messages;
    for (const auto& p : pv)
      if (p) n += p->violations().size();
    for (const auto& h : hdmi)
      if (h) n += h->clean() ? 0 : 1;
    if (vec) n += vec->violations().size();
    return n;
  }
  const PlatformDevice& hvs_device() const { return *const_cast<FakePlatformBus&>(bus).device(hvs_node); }
  const PlatformDevice& hdmi_device(uint32_t port) const { return *const_cast<FakePlatformBus&>(bus).device(hdmi_node[port]); }

  EventLog log;
  Vc4LowArena arena;
  FakeDriverTime time{nullptr};
  FakeInterruptLines lines;
  FakeResourceControl resources{log};
  bool with_resources = true;
  FakePlatformBus bus;
  const hardware::vc4_display::ChipInfo* info = nullptr;
  std::unique_ptr<FakeVc4Mailbox> mailbox;
  std::unique_ptr<RegisterModel> hvs;
  std::unique_ptr<RegisterModel> pv[hardware::vc4_display::kMaxPixelValves];
  std::unique_ptr<FakeVc4DisplayHdmi> hdmi[2];
  std::unique_ptr<RegisterModel> vec;
  std::unique_ptr<FakeVc4L2Intc> aon, disp;
  std::unique_ptr<RegisterModel> smi;
  uint32_t hvs_node = 0, hdmi_node[2] = {}, vec_node = 0;

 private:
  class Spaces final : public hardware::driver::IRegisterSpaceSource {
   public:
    explicit Spaces(FakeVc4DisplayBoard& board) : board_(board) {}
    hardware::driver::IRegisterSpace* open(uint64_t physical, uint64_t) override {
      const auto found = board_.windows_.find(physical);
      return found == board_.windows_.end() ? nullptr : found->second;
    }

   private:
    FakeVc4DisplayBoard& board_;
  };

  uint32_t add_node(const PlatformDevice& d) { return bus.add(d); }
  void lend(PlatformDevice& d, const char* name, uint64_t base, uint64_t bytes, hardware::driver::IRegisterSpace* space) {
    FakePlatformBus::add_range(d, name, base, bytes);
    windows_[base] = space;
  }

  BoardChip chip_;
  Options options_;
  Spaces spaces_;
  std::map<uint64_t, hardware::driver::IRegisterSpace*> windows_;
};

// A 128-byte EDID with the detailed timings given (each: clock in kHz, h active, h blank, h sync offset, h sync width, v active, v blank, v offset, v width,
// positive syncs), and an optional CTA extension carrying an HDMI vendor block.
struct EdidTiming {
  uint32_t clock_khz, ha, hb, hso, hsw, va, vb, vso, vsw;
};
inline std::vector<uint8_t> make_edid(std::initializer_list<EdidTiming> timings, bool cta_hdmi = false) {
  std::vector<uint8_t> e(cta_hdmi ? 256 : 128, 0);
  const uint8_t header[8] = {0x00, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0x00};
  for (int i = 0; i < 8; ++i) e[i] = header[i];
  e[18] = 1;
  e[19] = 4;
  uint32_t at = 54;
  for (const EdidTiming& t : timings) {
    uint8_t* d = &e[at];
    const uint32_t c = t.clock_khz / 10;
    d[0] = c & 0xff;
    d[1] = c >> 8;
    d[2] = t.ha & 0xff;
    d[3] = t.hb & 0xff;
    d[4] = static_cast<uint8_t>(((t.ha >> 8) << 4) | (t.hb >> 8));
    d[5] = t.va & 0xff;
    d[6] = t.vb & 0xff;
    d[7] = static_cast<uint8_t>(((t.va >> 8) << 4) | (t.vb >> 8));
    d[8] = t.hso & 0xff;
    d[9] = t.hsw & 0xff;
    d[10] = static_cast<uint8_t>(((t.vso & 0xf) << 4) | (t.vsw & 0xf));
    d[11] = static_cast<uint8_t>(((t.hso >> 8) << 6) | ((t.hsw >> 8) << 4) | ((t.vso >> 4) << 2) | (t.vsw >> 4));
    d[17] = 0x1e;   // digital separate sync, both positive
    at += 18;
  }
  for (; at < 126; at += 18) {   // display descriptors (a dummy tag) in the rest
    e[at + 3] = 0x10;
  }
  if (cta_hdmi) e[126] = 1;
  uint32_t sum = 0;
  for (int i = 0; i < 127; ++i) sum += e[i];
  e[127] = static_cast<uint8_t>(0x100 - (sum & 0xff));
  if (cta_hdmi) {
    uint8_t* x = &e[128];
    x[0] = 0x02;
    x[1] = 0x03;
    x[2] = 4 + 6;   // one 6-byte data block, then no detailed timings
    x[4] = (3 << 5) | 5;   // vendor-specific block, 5 bytes: the HDMI OUI 00-0C-03 and the physical address 1.0.0.0
    x[5] = 0x03;
    x[6] = 0x0c;
    x[7] = 0x00;
    x[8] = 0x10;
    x[9] = 0x00;
    sum = 0;
    for (int i = 0; i < 127; ++i) sum += x[i];
    x[127] = static_cast<uint8_t>(0x100 - (sum & 0xff));
  }
  return e;
}
inline constexpr EdidTiming k1080p60{148500, 1920, 280, 88, 44, 1080, 45, 4, 5};
inline constexpr EdidTiming k720p60{74250, 1280, 370, 110, 40, 720, 30, 5, 5};

}  // namespace drivertest
