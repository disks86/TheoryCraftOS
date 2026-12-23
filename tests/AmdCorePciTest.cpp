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

// Host test of the amdgpu core's PCI configuration (AmdgpuCore.md 4.1, 4.3, 15.3) against a PCI Express hierarchy model: memory decoding
// and bus mastering, the AtomicOp request walked up through switches to the root port (every refusal and nothing written then), the
// frame-buffer BAR resize in place (every reason to leave it alone, the decode-off order, the read-back failure and its rollback), and the
// configuration space saved and restored around a reset. Bit flips of the topology's configuration words must never hang or crash.
#include <stdio.h>
#include "FakeAmdCorePci.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCorePci.hpp"

using namespace hardware::amd_core;
using amdcoretest::FakeAmdCorePci;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint64_t kGiB = 1ull << 30;
constexpr uint64_t kMiB = 1ull << 20;
constexpr uint32_t kComp = pcicfg::kDevCap2Completer32 | pcicfg::kDevCap2Completer64;
constexpr uint16_t kGpuPcie = 0x64;
constexpr uint16_t kGpuPm = 0x50;
constexpr uint16_t kGpuRebar = 0x200;

// Root port 0:1.0 -> switch upstream 1:0.0 -> switch downstream 2:0.0 -> GPU 3:0.0, plus a sibling downstream port 2:1.0 with an
// NVMe drive behind it on bus 4.
struct Topology {
  FakeAmdCorePci pci;
  FakeAmdCorePci::Function* root;
  FakeAmdCorePci::Function* up;
  FakeAmdCorePci::Function* down;
  FakeAmdCorePci::Function* sibling;
  FakeAmdCorePci::Function* gpu;
  explicit Topology(bool with_switch = true, uint64_t bar0_base = 0x8000000000ull, uint64_t bar0_size = 256 * kMiB) {
    root = &pci.add(0, 1, 0, 0x1022, 0x1483, 1, 0x06);
    pci.pcie(*root, 0x58, 4, 2, kComp | pcicfg::kDevCap2AtomicRouting);
    pci.prefetch_window(*root, 0x7000000000ull, 0x8FFFFFFFFFull);
    pci.memory_window(*root, 0xF0000000u, 0xF07FFFFFu);
    uint8_t gpu_bus = 1;
    if (with_switch) {
      pci.bridge(*root, 1, 4);
      up = &pci.add(1, 0, 0, 0x1002, 0x1478, 1, 0x06);
      pci.pcie(*up, 0x58, 5, 2, pcicfg::kDevCap2AtomicRouting);
      pci.bridge(*up, 2, 4);
      pci.prefetch_window(*up, 0x7000000000ull, 0x8FFFFFFFFFull);
      down = &pci.add(2, 0, 0, 0x1002, 0x1479, 1, 0x06);
      pci.pcie(*down, 0x58, 6, 2, pcicfg::kDevCap2AtomicRouting);
      pci.bridge(*down, 3, 3);
      pci.prefetch_window(*down, 0x7000000000ull, 0x8FFFFFFFFFull);
      sibling = &pci.add(2, 1, 0, 0x1022, 0x1483, 1, 0x06);
      pci.pcie(*sibling, 0x58, 6, 2, 0);
      pci.bridge(*sibling, 4, 4);
      pci.memory_window(*sibling, 0xF0400000u, 0xF04FFFFFu);
      pci.window_closed(*sibling);
      pci.memory_window(*sibling, 0xF0400000u, 0xF04FFFFFu);
      FakeAmdCorePci::Function& nvme = pci.add(4, 0, 0, 0x144D, 0xA808, 0, 0x01);
      pci.bar(nvme, 0, 0xF0400000u, 16 * 1024, true, false);
      gpu_bus = 3;
    } else {
      pci.bridge(*root, 1, 1);
      up = down = sibling = nullptr;
    }
    gpu = &pci.add(gpu_bus, 0, 0, 0x1002, 0x744C, 0);
    pci.pm(*gpu, kGpuPm);
    pci.pcie(*gpu, kGpuPcie, 0, 2, pcicfg::kDevCap2Completer32 | pcicfg::kDevCap2Completer64);
    pci.bar(*gpu, 0, bar0_base, bar0_size, true, true);
    pci.bar(*gpu, 2, 0x7000000000ull, 2 * kMiB, true, true);
    pci.bar(*gpu, 5, 0xF0000000u, 1 * kMiB, false, false);
    pci.extended(*gpu, 0x100, 0x000B);   // a vendor-specific capability first
    pci.rebar(*gpu, kGpuRebar, 0xFF00, 8);  // 256 MiB to 32 GiB, now 256 MiB
    gpu->space[0x2C / 4] = 0x1EAE | (0x7901u << 16);
    pci.freeze();
  }
};

void test_command() {
  Topology t;
  t.gpu->space[1] = 0x80000000u;   // a detected parity error in the status half
  AmdCorePciFunction f(t.pci, t.gpu->address);
  CHECK(f.present());
  CHECK(f.enable_device() == PciStatus::kOk);
  CHECK((t.pci.peek(*t.gpu, 4) & 0xFFFF) == 0x6);
  CHECK((t.pci.peek(*t.gpu, 4) & 0x80000000u) != 0);   // the status half was written as zero, so the error bit stays
  CHECK(t.pci.writes.back().value == 0x6);
  CHECK(f.bus_master());
  size_t before = t.pci.writes.size();
  CHECK(f.enable_device() == PciStatus::kOk);          // already on: nothing written
  CHECK(t.pci.writes.size() == before);
  CHECK(f.set_bus_master(false) == PciStatus::kOk);
  CHECK((t.pci.peek(*t.gpu, 4) & 0xFFFF) == 0x2);
  CHECK(!f.bus_master());
  CHECK(f.set_memory_decode(false) == PciStatus::kOk);
  CHECK((t.pci.peek(*t.gpu, 4) & 0xFFFF) == 0x0);

  t.gpu->write_mask[1] = 0x2;    // bus mastering cannot be set
  CHECK(f.enable_device() == PciStatus::kVerifyFailed);
  t.gpu->dead = true;
  CHECK(!f.present());
  CHECK(f.enable_device() == PciStatus::kDeviceGone);
  CHECK(f.set_bus_master(true) == PciStatus::kDeviceGone);
  CHECK(f.set_memory_decode(true) == PciStatus::kDeviceGone);
  CHECK(!f.bus_master());
  AmdCorePciFunction absent(t.pci, {9, 9, 0});
  CHECK(!absent.present());
  CHECK(absent.enable_device() == PciStatus::kDeviceGone);
}

void test_atomics_ok() {
  Topology t;
  t.gpu->space[kGpuPcie / 4 + 10] = 0x0010;   // another DEVCTL2 bit is kept
  AmdCorePciFunction f(t.pci, t.gpu->address);
  CHECK(f.port_type().has_value() && f.port_type().value() == pcicfg::PortType::kEndpoint);
  CHECK(!f.atomics_requester_enabled());
  CHECK(f.enable_atomics_to_root() == PciStatus::kOk);
  CHECK(f.atomics_requester_enabled());
  CHECK(t.pci.peek(*t.gpu, kGpuPcie + 0x28) == (0x0010u | pcicfg::kDevCtl2AtomicRequester));
  CHECK(t.pci.writes_to(*t.root, 0x58 + 0x28) == 0);   // only the GPU is written
  CHECK(t.pci.writes.size() == 1);

  // Into the plan of A7: a dGPU on bare metal requests, and the grant makes atomics supported.
  AtomicsDevice device;
  device.family = Family::kGc11_0_0;
  device.gc = IpVersion{11, 0, 0};
  AtomicsPlan plan = pcie_atomics_plan(device);
  CHECK(plan.request);
  CHECK(pcie_atomics_supported(plan, true));
  AtomicsCompleter c = f.completers();
  CHECK(c.completer32 && c.completer64);
  AtomicsLinkFlags flags = atomics_link_flags(device, true, c.completer32, c.completer64, false);
  CHECK(!flags.cpu_link_no_atomics);
  CHECK(!flags.gpu_link_no_atomics);

  // Straight below the root port.
  Topology direct(false);
  AmdCorePciFunction g(direct.pci, direct.gpu->address);
  CHECK(g.enable_atomics_to_root() == PciStatus::kOk);
}

void test_atomics_refused() {
  {
    Topology t;
    t.root->space[0x58 / 4 + 9] = pcicfg::kDevCap2Completer32;   // no 64-bit completer
    AmdCorePciFunction f(t.pci, t.gpu->address);
    CHECK(f.enable_atomics_to_root() == PciStatus::kNoCompleter);
    CHECK(t.pci.writes.empty());
    CHECK(!f.atomics_requester_enabled());
  }
  {
    Topology t;
    t.down->space[0x58 / 4 + 9] = 0;   // the downstream port does not route
    AmdCorePciFunction f(t.pci, t.gpu->address);
    CHECK(f.enable_atomics_to_root() == PciStatus::kNoRouting);
    CHECK(t.pci.writes.empty());
  }
  {
    Topology t;
    t.up->space[0x58 / 4 + 10] = pcicfg::kDevCtl2AtomicEgressBlocking;
    AmdCorePciFunction f(t.pci, t.gpu->address);
    CHECK(f.enable_atomics_to_root() == PciStatus::kEgressBlocked);
    CHECK(t.pci.writes.empty());
  }
  {
    Topology t;
    t.up->space[0x58 / 4 + 9] = 0;   // an upstream port's routing bit is not what decides (the downstream port routes)
    AmdCorePciFunction f(t.pci, t.gpu->address);
    CHECK(f.enable_atomics_to_root() == PciStatus::kOk);
  }
  {
    Topology t;
    t.down->space[0x58 / 4] = (t.down->space[0x58 / 4] & ~0x00F00000u) | (7u << 20);   // a PCIe-to-PCI bridge
    AmdCorePciFunction f(t.pci, t.gpu->address);
    CHECK(f.enable_atomics_to_root() == PciStatus::kNoRouting);
  }
  {
    Topology t;
    t.down->space[1] &= ~(1u << 20);   // a bridge without a PCI Express capability
    AmdCorePciFunction f(t.pci, t.gpu->address);
    CHECK(f.enable_atomics_to_root() == PciStatus::kNoRouting);
  }
  {
    Topology t;
    t.root->space[0x58 / 4] = (t.root->space[0x58 / 4] & ~0x000F0000u) | (1u << 16);   // a version 1 root port: no DEVCAP2
    AmdCorePciFunction f(t.pci, t.gpu->address);
    CHECK(f.enable_atomics_to_root() == PciStatus::kNoCompleter);
  }
  {
    Topology t;
    t.gpu->space[1] &= ~(1u << 20);   // no capability list at all
    AmdCorePciFunction f(t.pci, t.gpu->address);
    CHECK(f.enable_atomics_to_root() == PciStatus::kNotPcie);
    CHECK(!f.port_type().has_value());
    CHECK(!f.completers().completer32 && !f.completers().completer64);
  }
  {
    Topology t;
    t.gpu->space[kGpuPcie / 4] = (t.gpu->space[kGpuPcie / 4] & ~0x000F0000u) | (1u << 16);
    AmdCorePciFunction f(t.pci, t.gpu->address);
    CHECK(f.enable_atomics_to_root() == PciStatus::kNotPcie);
    CHECK(!f.completers().completer32);
  }
  {
    Topology t;
    t.gpu->space[kGpuPcie / 4] = (t.gpu->space[kGpuPcie / 4] & ~0x00F00000u) | (5u << 20);
    AmdCorePciFunction f(t.pci, t.gpu->address);
    CHECK(f.enable_atomics_to_root() == PciStatus::kNotEndpoint);
  }
  {
    // An endpoint with nothing above it; and the same function as a root-complex integrated endpoint.
    FakeAmdCorePci pci;
    FakeAmdCorePci::Function& gpu = pci.add(0, 8, 0, 0x1002, 0x150E, 0);
    pci.pcie(gpu, 0x64, 0, 2, 0);
    AmdCorePciFunction f(pci, gpu.address);
    CHECK(f.enable_atomics_to_root() == PciStatus::kNoRootPort);
    CHECK(pci.writes.empty());
    gpu.space[0x64 / 4] = (gpu.space[0x64 / 4] & ~0x00F00000u) | (9u << 20);
    CHECK(f.enable_atomics_to_root() == PciStatus::kOk);
  }
  {
    // A bridge whose secondary bus is its own is not followed (the walk ends).
    FakeAmdCorePci pci;
    FakeAmdCorePci::Function& loop = pci.add(1, 0, 0, 0x1022, 0x1, 1, 0x06);
    pci.pcie(loop, 0x58, 6, 2, pcicfg::kDevCap2AtomicRouting);
    pci.bridge(loop, 1, 1);
    FakeAmdCorePci::Function& gpu = pci.add(1, 1, 0, 0x1002, 0x744C, 0);
    pci.pcie(gpu, 0x64, 0, 2, 0);
    AmdCorePciFunction f(pci, gpu.address);
    CHECK(f.enable_atomics_to_root() == PciStatus::kNoRootPort);
  }
  {
    Topology t;
    t.gpu->write_mask[kGpuPcie / 4 + 10] &= ~pcicfg::kDevCtl2AtomicRequester;   // the bit does not stick
    AmdCorePciFunction f(t.pci, t.gpu->address);
    CHECK(f.enable_atomics_to_root() == PciStatus::kVerifyFailed);
  }
  {
    Topology t;
    t.gpu->dead = true;
    AmdCorePciFunction f(t.pci, t.gpu->address);
    CHECK(f.enable_atomics_to_root() == PciStatus::kDeviceGone);
    CHECK(!f.atomics_requester_enabled());
  }
}

void test_size_index() {
  CHECK(!rebar_size_index(0).has_value());
  CHECK(rebar_size_index(1).value() == 0);
  CHECK(rebar_size_index(kMiB).value() == 0);
  CHECK(rebar_size_index(kMiB + 1).value() == 1);
  CHECK(rebar_size_index(256 * kMiB).value() == 8);
  CHECK(rebar_size_index(8 * kGiB).value() == 13);
  CHECK(rebar_size_index(12 * kGiB).value() == 14);
  CHECK(rebar_size_index(1ull << 63).value() == 43);
  CHECK(!rebar_size_index((1ull << 63) + 1).has_value());
  CHECK(!rebar_size_index(~0ull).has_value());
  CHECK(rebar_size_bytes(14) == 16 * kGiB);
}

void test_resize_ok() {
  Topology t;
  AmdCorePciFunction f(t.pci, t.gpu->address);
  CHECK(f.enable_device() == PciStatus::kOk);
  t.pci.writes.clear();
  CHECK(f.extended_capability(0x15) == kGpuRebar);
  CHECK(f.rebar_size().value() == 256 * kMiB);
  BarResizeRequest req;
  req.vram_bytes = 12 * kGiB;
  BarResizeResult r = f.resize_frame_buffer_bar(req);
  CHECK(r.status == PciStatus::kOk);
  CHECK(r.old_bytes == 256 * kMiB);
  CHECK(r.new_bytes == 16 * kGiB);
  CHECK(r.base == 0x8000000000ull);
  CHECK(f.rebar_size().value() == 16 * kGiB);
  CHECK(t.pci.memory_bar(t.gpu->address, 0) == 0x8000000000ull);
  CHECK((t.pci.peek(*t.gpu, 4) & 0xFFFF) == 0x6);
  // Decoding off, the size, the BAR, decoding back on.
  CHECK(t.pci.writes.size() == 5);
  CHECK(t.pci.writes[0].offset == 0x04 && t.pci.writes[0].value == 0x4);
  CHECK(t.pci.writes[1].offset == kGpuRebar + 8 && ((t.pci.writes[1].value >> 8) & 0x3F) == 14);
  CHECK(t.pci.writes[2].offset == 0x10 && t.pci.writes[2].value == 0x0000000Cu);
  CHECK(t.pci.writes[3].offset == 0x14 && t.pci.writes[3].value == 0x80u);
  CHECK(t.pci.writes[4].offset == 0x04 && t.pci.writes[4].value == 0x6);
  // A second call: already as large as VRAM.
  t.pci.writes.clear();
  CHECK(f.resize_frame_buffer_bar(req).status == PciStatus::kNotNeeded);
  CHECK(t.pci.writes.empty());
}

void test_resize_size_choice() {
  {
    // Only 256 MiB and 32 GiB offered: the smallest of at least 16 GiB is 32 GiB.
    Topology t;
    t.gpu->space[kGpuRebar / 4 + 1] = uint32_t((0x8100ull) << 4);
    AmdCorePciFunction f(t.pci, t.gpu->address);
    BarResizeRequest req;
    req.vram_bytes = 16 * kGiB;
    BarResizeResult r = f.resize_frame_buffer_bar(req);
    CHECK(r.status == PciStatus::kOk);
    CHECK(r.new_bytes == 32 * kGiB);
  }
  {
    // At most 4 GiB offered: that is what VRAM gets.
    Topology t;
    t.gpu->space[kGpuRebar / 4 + 1] = uint32_t((0x1F00ull) << 4);
    AmdCorePciFunction f(t.pci, t.gpu->address);
    BarResizeRequest req;
    req.vram_bytes = 24 * kGiB;
    BarResizeResult r = f.resize_frame_buffer_bar(req);
    CHECK(r.status == PciStatus::kOk);
    CHECK(r.new_bytes == 4 * kGiB);
  }
  {
    // Nothing larger than now.
    Topology t;
    t.gpu->space[kGpuRebar / 4 + 1] = uint32_t((0x0100ull) << 4);
    AmdCorePciFunction f(t.pci, t.gpu->address);
    BarResizeRequest req;
    req.vram_bytes = 16 * kGiB;
    CHECK(f.resize_frame_buffer_bar(req).status == PciStatus::kNotNeeded);
    t.gpu->space[kGpuRebar / 4 + 1] = 0;
    CHECK(f.resize_frame_buffer_bar(req).status == PciStatus::kNoRebar);
    CHECK(t.pci.writes.empty());
  }
}

void test_resize_refused() {
  BarResizeRequest req;
  req.vram_bytes = 16 * kGiB;
  auto status_with = [&](auto change, BarResizeRequest r) {
    Topology t;
    change(t);
    AmdCorePciFunction f(t.pci, t.gpu->address);
    PciStatus s = f.resize_frame_buffer_bar(r).status;
    bool untouched = t.pci.writes.empty();
    return untouched ? s : PciStatus::kVerifyFailed;   // a refusal must write nothing
  };
  auto none = [](Topology&) {};
  BarResizeRequest vf = req;
  vf.virtual_function = true;
  CHECK(status_with(none, vf) == PciStatus::kNotAllowed);
  BarResizeRequest xgmi = req;
  xgmi.xgmi_cpu_attached = true;
  CHECK(status_with(none, xgmi) == PciStatus::kNotAllowed);
  BarResizeRequest off = req;
  off.enabled = false;
  CHECK(status_with(none, off) == PciStatus::kNotAllowed);
  BarResizeRequest small = req;
  small.vram_bytes = 128 * kMiB;
  CHECK(status_with(none, small) == PciStatus::kNotNeeded);
  BarResizeRequest zero = req;
  zero.vram_bytes = 0;
  CHECK(status_with(none, zero) == PciStatus::kNotNeeded);

  auto dell = [](Topology& t) {
    t.gpu->space[0] = 0x1002u | (0x731Fu << 16);
    t.gpu->space[0x2C / 4] = 0x1028u | (0x09E1u << 16);
  };
  BarResizeRequest rpm = req;
  rpm.runtime_pm = true;
  CHECK(status_with(dell, rpm) == PciStatus::kNotAllowed);
  {
    Topology t;
    dell(t);
    AmdCorePciFunction f(t.pci, t.gpu->address);
    CHECK(f.resize_frame_buffer_bar(req).status == PciStatus::kOk);   // without runtime power management it is resized
  }

  // No Resizable BAR capability (or the extended space unreadable).
  CHECK(status_with([](Topology& t) { t.gpu->space[kGpuRebar / 4] = 0; }, req) == PciStatus::kNoRebar);
  CHECK(status_with([](Topology& t) { t.gpu->space[0x100 / 4] = 0; }, req) == PciStatus::kNoRebar);
  CHECK(status_with([](Topology& t) { t.gpu->space[kGpuRebar / 4 + 2] |= 0x3u; }, req) == PciStatus::kNoRebar);  // entry for BAR 3

  // No room where the BAR is.
  CHECK(status_with([](Topology& t) { t.pci.bar(*t.gpu, 2, 0x8100000000ull, 2 * kMiB, true, true); }, req) == PciStatus::kNoRoom);
  CHECK(status_with([](Topology& t) { t.pci.prefetch_window(*t.down, 0x7000000000ull, 0x80FFFFFFFFull); }, req) == PciStatus::kNoRoom);
  CHECK(status_with([](Topology& t) { t.pci.prefetch_window(*t.root, 0x7000000000ull, 0x80FFFFFFFFull); }, req) == PciStatus::kNoRoom);
  CHECK(status_with([](Topology& t) { t.pci.prefetch_window(*t.sibling, 0x8200000000ull, 0x82FFFFFFFFull); }, req) ==
        PciStatus::kNoRoom);
  CHECK(status_with([](Topology& t) { t.pci.window_closed(*t.down); }, req) == PciStatus::kNoRoom);
  CHECK(status_with([](Topology& t) {
          FakeAmdCorePci::Function& other = t.pci.add(4, 0, 1, 0x8086, 0x1, 0, 0x02);
          t.pci.bar(other, 0, 0x8300000000ull, 1 * kMiB, true, true);
        }, req) == PciStatus::kNoRoom);
  {
    Topology t(true, 0x8010000000ull);   // not aligned to 16 GiB
    AmdCorePciFunction f(t.pci, t.gpu->address);
    CHECK(f.resize_frame_buffer_bar(req).status == PciStatus::kNoRoom);
    CHECK(t.pci.writes.empty());
  }
  {
    Topology t(true, 0);   // not assigned
    AmdCorePciFunction f(t.pci, t.gpu->address);
    CHECK(f.resize_frame_buffer_bar(req).status == PciStatus::kNoRoom);
  }
  {
    // A 32-bit BAR cannot grow past 4 GiB.
    Topology t;
    t.pci.bar(*t.gpu, 0, 0xC0000000u, 256 * kMiB, false, true);
    t.gpu->bar_size[0] = 256 * kMiB;
    AmdCorePciFunction f(t.pci, t.gpu->address);
    CHECK(f.resize_frame_buffer_bar(req).status == PciStatus::kNoRoom);
  }
  {
    // Nothing above the GPU: the host bridge's windows are not in configuration space.
    FakeAmdCorePci pci;
    FakeAmdCorePci::Function& gpu = pci.add(0, 8, 0, 0x1002, 0x744C, 0);
    pci.bar(gpu, 0, 0x8000000000ull, 256 * kMiB, true, true);
    pci.rebar(gpu, 0x100, 0xFF00, 8);
    AmdCorePciFunction f(pci, gpu.address);
    CHECK(f.resize_frame_buffer_bar(req).status == PciStatus::kNoRoom);
  }
  {
    // The size does not stick: everything is put back.
    Topology t;
    t.gpu->refuse_rebar = true;
    AmdCorePciFunction f(t.pci, t.gpu->address);
    CHECK(f.enable_device() == PciStatus::kOk);
    BarResizeResult r = f.resize_frame_buffer_bar(req);
    CHECK(r.status == PciStatus::kVerifyFailed);
    CHECK(r.new_bytes == 256 * kMiB);
    CHECK(f.rebar_size().value() == 256 * kMiB);
    CHECK((t.pci.peek(*t.gpu, 4) & 0xFFFF) == 0x6);
    CHECK(t.pci.memory_bar(t.gpu->address, 0) == 0x8000000000ull);
  }
  {
    Topology t;
    t.gpu->dead = true;
    AmdCorePciFunction f(t.pci, t.gpu->address);
    CHECK(f.resize_frame_buffer_bar(req).status == PciStatus::kDeviceGone);
    CHECK(!f.rebar_size().has_value());
  }
}

void test_extended_walk() {
  Topology t;
  AmdCorePciFunction f(t.pci, t.gpu->address);
  CHECK(f.extended_capability(0x000B) == 0x100);
  CHECK(f.extended_capability(0x0001) == 0);
  t.gpu->space[kGpuRebar / 4] |= uint32_t(kGpuRebar) << 20;   // the last capability points at itself
  CHECK(f.extended_capability(0x0001) == 0);
  t.gpu->space[kGpuRebar / 4] = (t.gpu->space[kGpuRebar / 4] & 0x000FFFFFu) | (0x40u << 20);   // into the standard space
  CHECK(f.extended_capability(0x0001) == 0);
}

void test_save_restore() {
  Topology t;
  AmdCorePciFunction f(t.pci, t.gpu->address);
  CHECK(f.restore_config() == PciStatus::kNotSaved);
  CHECK(f.enable_device() == PciStatus::kOk);
  BarResizeRequest req;
  req.vram_bytes = 16 * kGiB;
  CHECK(f.resize_frame_buffer_bar(req).status == PciStatus::kOk);
  CHECK(f.enable_atomics_to_root() == PciStatus::kOk);
  t.gpu->space[15] = 0x1Bu;                                    // interrupt line
  t.gpu->space[kGpuPcie / 4 + 2] = 0x00012810u;                // DEVCTL with a correctable-error status bit
  t.gpu->space[kGpuPm / 4 + 1] = 0x00008100u;                  // PME enabled, PME status set
  t.gpu->space[3] |= pcicfg::kBistStart;                       // a BIST bit that must never be written back as 1
  CHECK(f.save_config());
  CHECK(f.has_saved_config());

  t.pci.reset(*t.gpu);                                         // MODE1: power-on values
  CHECK(f.rebar_size().value() == 256 * kMiB);
  CHECK((t.pci.peek(*t.gpu, 4) & 0xFFFF) == 0);
  t.pci.writes.clear();
  CHECK(f.restore_config() == PciStatus::kOk);
  CHECK(f.rebar_size().value() == 16 * kGiB);
  CHECK(t.pci.memory_bar(t.gpu->address, 0) == 0x8000000000ull);
  CHECK(t.pci.memory_bar(t.gpu->address, 2) == 0x7000000000ull);
  CHECK((t.pci.peek(*t.gpu, 4) & 0xFFFF) == 0x6);
  CHECK(f.atomics_requester_enabled());
  CHECK(t.pci.peek(*t.gpu, 0x3C) == 0x1Bu);
  CHECK((t.pci.peek(*t.gpu, kGpuPcie + 8) & 0xFFFF) == 0x2810u);
  CHECK((t.pci.peek(*t.gpu, kGpuPm + 4) & 0xFFFF) == 0x0100u);
  // Order: the Resizable BAR size first, the command register last; status halves and BIST written as zero.
  CHECK(!t.pci.writes.empty());
  CHECK(t.pci.writes.front().offset == kGpuRebar + 8);
  CHECK(t.pci.writes.back().offset == 0x04 && t.pci.writes.back().value == 0x6);
  for (const FakeAmdCorePci::Write& w : t.pci.writes) {
    if (w.offset == kGpuPcie + 8) CHECK((w.value >> 16) == 0);
    if (w.offset == kGpuPm + 4) CHECK((w.value & pcicfg::kPmcsrPmeStatus) == 0);
    if (w.offset == 0x0C) CHECK((w.value & pcicfg::kBistStart) == 0);
    CHECK(w.offset != 0x00 && w.offset != 0x08);   // IDs and class are read-only
    CHECK(w.offset != kGpuPcie + 0x20);            // root status is not restored
  }
  // Restored twice: only the command register is written again.
  t.pci.writes.clear();
  CHECK(f.restore_config() == PciStatus::kOk);
  CHECK(t.pci.writes.size() == 1);

  // Failures.
  t.pci.reset(*t.gpu);
  t.gpu->write_mask[1] = 0;   // the command register does not take the value
  CHECK(f.restore_config() == PciStatus::kVerifyFailed);
  t.gpu->dead = true;
  CHECK(f.restore_config() == PciStatus::kDeviceGone);
  AmdCorePciFunction g(t.pci, t.gpu->address);
  CHECK(!g.save_config());
  CHECK(!g.has_saved_config());
}

// Every single-bit flip of the words the topology walk, the window checks and the capability walks read: the calls end and stay in
// bounds whatever they return.
void test_bit_flips() {
  struct Target {
    int function;    // 0 root, 1 up, 2 down, 3 sibling, 4 gpu
    uint16_t offset;
  };
  const Target targets[] = {
      {4, 0x0C}, {4, 0x04}, {4, 0x10}, {4, 0x14}, {4, 0x34}, {4, kGpuPcie}, {4, kGpuPcie + 0x24}, {4, kGpuPcie + 0x28}, {4, kGpuPm},
      {4, 0x100}, {4, kGpuRebar}, {4, kGpuRebar + 4}, {4, kGpuRebar + 8}, {2, 0x0C}, {2, 0x18}, {2, 0x24}, {2, 0x28}, {2, 0x2C},
      {2, 0x58}, {2, 0x58 + 0x24}, {1, 0x18}, {1, 0x58}, {1, 0x58 + 0x28}, {0, 0x18}, {0, 0x24}, {0, 0x58 + 0x24}, {3, 0x20},
      {3, 0x24},
  };
  uint32_t ok = 0;
  for (const Target& target : targets) {
    for (uint32_t bit = 0; bit < 32; ++bit) {
      Topology t;
      FakeAmdCorePci::Function* fs[] = {t.root, t.up, t.down, t.sibling, t.gpu};
      fs[target.function]->space[target.offset / 4] ^= 1u << bit;
      AmdCorePciFunction f(t.pci, t.gpu->address);
      (void)f.enable_device();
      ok += f.enable_atomics_to_root() == PciStatus::kOk;
      BarResizeRequest req;
      req.vram_bytes = 16 * kGiB;
      BarResizeResult r = f.resize_frame_buffer_bar(req);
      CHECK(r.new_bytes >= r.old_bytes || r.status != PciStatus::kOk);
      if (f.save_config()) (void)f.restore_config();
    }
  }
  CHECK(ok > 0);
}

}  // namespace

int main() {
  test_command();
  test_atomics_ok();
  test_atomics_refused();
  test_size_index();
  test_resize_ok();
  test_resize_size_choice();
  test_resize_refused();
  test_extended_walk();
  test_save_restore();
  test_bit_flips();
  if (g_failed) {
    printf("AmdCorePciTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdCorePciTest: all passed\n");
  return 0;
}
