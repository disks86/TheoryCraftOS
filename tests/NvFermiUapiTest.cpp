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

// The section 17 facts of NVC0Fermi.md through NvFermiUapiDevice and the MemoryAndFifo uAPI, against the board of FakeNvFermiGpu.hpp:
//  - every GETPARAM ID of 17 with the value the document gives (vendor, device, bus type, FB/AGP size, chipset, VM_VRAM_BASE 0,
//    GRAPH_UNITS from 0x409604 and GPC_UNIT(g, 0x2608), PTIMER, the generic answers, EXEC_PUSH_MAX 510, the BAR1 size, VRAM_USED);
//  - VRAM_USED following allocate_vram/release_vram exactly, and a release of an address never handed out refused;
//  - failures: before start (Enodev), an unknown ID (Einval), a topology outside the die (Einval), a dead bus (Enodev for PTIMER and
//    GRAPH_UNITS), the topology cached once read and read again after a failure;
//  - the classes of 1.4 for each GR implementation, narrowed to the engines that are up.
#include "FakeNvFermiCheck.hpp"
#include "FakeNvFermiGpu.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiUapi.hpp"

using namespace hardware;
using namespace hardware::nv_fermi;
using nvfermitest::FakeFermiBoard;
namespace mf = hardware::nv_memfifo;
using E = mf::NvMemFifoErrno;

namespace {

constexpr uint32_t kTopology = 0x409604;
constexpr uint32_t gpc_tpcs(uint32_t g) { return 0x500000u + g * 0x8000u + 0x2608u; }

// GF100: 4 GPCs with 4, 4, 4 and 3 TPCs (one fused off), 6 ROP partitions.
void set_topology(FakeFermiBoard& board) {
  board.bar0.regs.poke(kTopology, 4u | 6u << 16);
  for (uint32_t g = 0; g < 4; ++g) board.bar0.regs.poke(gpc_tpcs(g), g == 3 ? 3 : 4);
}

uint64_t param(NvFermiUapiDevice& uapi, uint64_t id, E expected = E::Ok) {
  uint64_t value = 0xdeadbeef;
  const E error = uapi.getparam(id, &value);
  CHECK(error == expected);
  if (error != expected) printf("  param %llu: errno %d\n", static_cast<unsigned long long>(id), static_cast<int>(error));
  return value;
}

void getparam_values() {
  FakeFermiBoard board(0xc0, 0x06c0);
  set_topology(board);
  NvFermiDevice device(board.arena, board.bar0, board.time);
  board.host.device = &device;
  NvFermiUapiDevice uapi(device);
  // Before start: no device.
  (void)param(uapi, mf::kNvmfParamChipsetId, E::Enodev);

  NvFermiDeviceConfig config = board.device_config();
  config.vbios.ids.vendor = 0x10de;
  config.vbios.ids.device = 0x06c0;
  CHECK(device.start(config) == NvFermiStatus::Ok && device.tier() == NvFermiTier::Driving);
  CHECK(param(uapi, mf::kNvmfParamPciVendor) == 0x10de);
  CHECK(param(uapi, mf::kNvmfParamPciDevice) == 0x06c0);
  CHECK(param(uapi, mf::kNvmfParamBusType) == 2);
  CHECK(param(uapi, mf::kNvmfParamFbSize) == nvfermitest::kVramBytes);
  CHECK(param(uapi, mf::kNvmfParamAgpSize) == 0);
  CHECK(param(uapi, mf::kNvmfParamChipsetId) == 0xc0);
  CHECK(param(uapi, mf::kNvmfParamVmVramBase) == 0);
  CHECK(param(uapi, mf::kNvmfParamGraphUnits) == (4u | 15u << 8 | uint64_t{6} << 32));
  board.bar0.regs.poke(0x009410, 0x12);
  board.bar0.regs.poke(0x009400, 0x34567890);
  CHECK(param(uapi, mf::kNvmfParamPtimerTime) == 0x1234567890ull);
  CHECK(param(uapi, mf::kNvmfParamHasBoUsage) == 1);
  CHECK(param(uapi, mf::kNvmfParamHasPageflip) == 1);
  CHECK(param(uapi, mf::kNvmfParamHasVmaTilemode) == 1);
  CHECK(param(uapi, mf::kNvmfParamExecPushMax) == 510);
  CHECK(param(uapi, mf::kNvmfParamVramBarSize) == nvfermitest::kBar1Bytes);
  // Unknown and deprecated-but-undefined IDs.
  for (uint64_t id : {0ull, 1ull, 2ull, 6ull, 7ull, 10ull, 21ull, 0xffffffffull}) (void)param(uapi, id, E::Einval);

  // VRAM_USED: the instance range (16 MiB, the BAR2 size here), the comptag RAM and PFIFO's USERD array at least; then exactly the
  // blocks handed out on top.
  const uint64_t base = param(uapi, mf::kNvmfParamVramUsed);
  CHECK(base >= nvfermitest::kBar2Bytes + device.memory_under_lock()->comptag_plan().bytes + kNvfChannels * kNvfUserdBytes);
  CHECK(base == device.vram_in_use());
  mf::NvMemFifoVramRequest request;
  request.bytes = 0x30000;
  request.page_bytes = 0x10000;
  const Optional<mf::NvMemFifoVramBlock> a = device.allocate_vram(request);
  request.bytes = 0x1000;
  request.page_bytes = 0x1000;
  const Optional<mf::NvMemFifoVramBlock> b = device.allocate_vram(request);
  CHECK(a.has_value() && b.has_value());
  CHECK(param(uapi, mf::kNvmfParamVramUsed) == base + a.value().bytes + b.value().bytes);
  CHECK(!device.release_vram(a.value().address + 0x1000));   // inside a block, not its start
  CHECK(device.release_vram(a.value().address));
  CHECK(!device.release_vram(a.value().address));            // twice
  CHECK(param(uapi, mf::kNvmfParamVramUsed) == base + b.value().bytes);
  CHECK(device.release_vram(b.value().address));
  CHECK(param(uapi, mf::kNvmfParamVramUsed) == base);

  // The topology is read once: a later change of the registers does not show.
  board.bar0.regs.poke(kTopology, 1u | 1u << 16);
  CHECK(param(uapi, mf::kNvmfParamGraphUnits) == (4u | 15u << 8 | uint64_t{6} << 32));

  // A dead bus: PTIMER_TIME reports no device.
  board.bar0.regs.poke(0x009410, 0xffffffffu);
  board.bar0.regs.poke(0x009400, 0xffffffffu);
  (void)param(uapi, mf::kNvmfParamPtimerTime, E::Enodev);

  device.stop();
  (void)param(uapi, mf::kNvmfParamFbSize, E::Enodev);
  CHECK(device.vram_in_use() == 0);
  CHECK(board.arena.live_heap_allocations() == 0 && board.arena.live_device_allocations() == 0);
}

void probe_tier_and_topology_failures() {
  FakeFermiBoard board(0xc0, 0x06c0);
  NvFermiDevice device(board.arena, board.bar0, board.time);
  NvFermiUapiDevice uapi(device);
  CHECK(device.start(NvFermiDeviceConfig{}) == NvFermiStatus::Ok && device.tier() == NvFermiTier::Probe);
  // The probe tier answers what it read; nothing is allocated, so VRAM_USED is 0, and BAR1 is not known without a layout.
  CHECK(param(uapi, mf::kNvmfParamChipsetId) == 0xc0);
  CHECK(param(uapi, mf::kNvmfParamVramUsed) == 0);
  CHECK(param(uapi, mf::kNvmfParamVramBarSize) == 0);
  // GPC count 0, above the die (GF100: 4), a ROP count of 0 or above the die, a TPC count above the die: Einval, not cached.
  const uint32_t bad[] = {0u | 6u << 16, 5u | 6u << 16, 4u | 0u << 16, 4u | 7u << 16};
  for (uint32_t v : bad) {
    board.bar0.regs.poke(kTopology, v);
    for (uint32_t g = 0; g < 4; ++g) board.bar0.regs.poke(gpc_tpcs(g), 4);
    (void)param(uapi, mf::kNvmfParamGraphUnits, E::Einval);
  }
  board.bar0.regs.poke(kTopology, 4u | 6u << 16);
  board.bar0.regs.poke(gpc_tpcs(2), 5);
  (void)param(uapi, mf::kNvmfParamGraphUnits, E::Einval);
  // All-ones: the GPU is gone.
  board.bar0.regs.poke(kTopology, 0xffffffffu);
  (void)param(uapi, mf::kNvmfParamGraphUnits, E::Enodev);
  // After the failures, a sane topology is read.
  set_topology(board);
  CHECK(param(uapi, mf::kNvmfParamGraphUnits) == (4u | 15u << 8 | uint64_t{6} << 32));
  // No engines are up below the driving tier: the channel class only.
  const NvFermiClassList list = uapi.classes();
  CHECK(list.count == 1 && list.classes[0] == kNvfClassChannel);
  device.stop();
}

NvFermiChip chip_of(uint16_t chipset) {
  NvFermiChip chip;
  CHECK(nvf_describe_chip(chipset, 0xa1, &chip));
  return chip;
}

bool same(const NvFermiClassList& list, std::initializer_list<uint16_t> expected) {
  if (list.count != expected.size()) return false;
  uint8_t i = 0;
  for (uint16_t cls : expected) {
    if (list.classes[i++] != cls) return false;
  }
  return true;
}

void classes_per_chip() {
  const NvFermiEnginesUp all{true, kNvfCopyEngine0 | kNvfCopyEngine1, 7};
  // gf100 / gf104 GR: FERMI_A and FERMI_COMPUTE_A; GF100 and GF104 have both copy engines.
  CHECK(same(nvf_channel_classes(chip_of(0xc0), all),
             {0x906f, 0x902d, 0x9039, 0x9097, 0x90c0, 0x90b5, 0x90b8, 0x90b1, 0x90b2, 0x90b3}));
  CHECK(same(nvf_channel_classes(chip_of(0xc4), all),
             {0x906f, 0x902d, 0x9039, 0x9097, 0x90c0, 0x90b5, 0x90b8, 0x90b1, 0x90b2, 0x90b3}));
  // GF106 (gf104 GR) has CE0 only: CE1's class is not offered even when asked for.
  CHECK(same(nvf_channel_classes(chip_of(0xc3), all), {0x906f, 0x902d, 0x9039, 0x9097, 0x90c0, 0x90b5, 0x90b1, 0x90b2, 0x90b3}));
  // gf108: FERMI_B as well.
  CHECK(same(nvf_channel_classes(chip_of(0xc1), all),
             {0x906f, 0x902d, 0x9039, 0x9097, 0x9197, 0x90c0, 0x90b5, 0x90b1, 0x90b2, 0x90b3}));
  // gf110 / gf117 / gf119: FERMI_C and FERMI_COMPUTE_B.
  CHECK(same(nvf_channel_classes(chip_of(0xc8), all),
             {0x906f, 0x902d, 0x9039, 0x9097, 0x9197, 0x9297, 0x90c0, 0x91c0, 0x90b5, 0x90b8, 0x90b1, 0x90b2, 0x90b3}));
  for (uint16_t chipset : {0xd7, 0xd9}) {
    CHECK(same(nvf_channel_classes(chip_of(chipset), all),
               {0x906f, 0x902d, 0x9039, 0x9097, 0x9197, 0x9297, 0x90c0, 0x91c0, 0x90b5, 0x90b1, 0x90b2, 0x90b3}));
  }
  // Narrowed: GR down, CE0 up, MSPDEC only.
  CHECK(same(nvf_channel_classes(chip_of(0xc8), NvFermiEnginesUp{false, kNvfCopyEngine0, 2}), {0x906f, 0x90b5, 0x90b2}));
  CHECK(same(nvf_channel_classes(chip_of(0xc8), NvFermiEnginesUp{}), {0x906f}));
  const NvFermiClassList list = nvf_channel_classes(chip_of(0xc8), all);
  CHECK(list.contains(0x9297) && !list.contains(0x9197 + 0x1000) && !list.contains(0));
}

void driving_device_offers_channel_only() {
  // Until C9 brings PGRAPH and the engines up, a driving device offers the channel class only.
  FakeFermiBoard board(0xc8, 0x1080);
  NvFermiDevice device(board.arena, board.bar0, board.time);
  board.host.device = &device;
  NvFermiUapiDevice uapi(device);
  CHECK(device.start(board.device_config()) == NvFermiStatus::Ok && device.tier() == NvFermiTier::Driving);
  const NvFermiClassList list = uapi.classes();
  CHECK(list.count == 1 && list.classes[0] == kNvfClassChannel);
  device.stop();
}

}  // namespace

int main() {
  getparam_values();
  probe_tier_and_topology_failures();
  classes_per_chip();
  driving_device_offers_channel_only();
  return nvfermitest::report("NvFermiUapiTest");
}
