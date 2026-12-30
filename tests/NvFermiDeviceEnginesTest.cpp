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

// The copy and video engines in a driving NvFermiDevice (NVC0Fermi.md 7.1 step 8, 8.1, 8.5, 13.1, 13.3, 14.2, 10.11) against the board of
// FakeNvFermiGpu.hpp with its engine falcons, single-threaded:
//  - bring-up: CE0/CE1 from the owner's images by PIO with their instance index, MSVLD and MSPPP from NVIDIA's self-bootstrapping images
//    placed in VRAM (256-byte aligned, the image's bytes there, the DMA naming that address), MSPDEC from the d/c pair by PIO; the PMC
//    bits armed and the classes offered;
//  - without firmware, on a chip without CE1 and with fused engines: those engines down with the reason, their classes and interrupts
//    not offered;
//  - engine contexts of 13.3: the zeroed object mapped at a 4 KiB page of the channel's space, RAMFC VA | 4; an engine that is not up
//    refuses the channel (nothing created); destroying the channel gives the objects back;
//  - interrupts of 14.2: a copy-engine error kills its channel through 10.11 with the engine's PMC pulse and its firmware started
//    again; a halt takes an engine down; a restart that fails takes it away; firmware-defined bits are acknowledged;
//  - stop() shutting every falcon down and giving back every allocation.
#include <vector>
#include "FakeNvFermiCheck.hpp"
#include "FakeNvFermiGpu.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiUapi.hpp"

using namespace hardware;
using namespace hardware::nv_fermi;
using nvfermitest::FakeFermiBoard;
using nvfermitest::FakeFermiEngines;

namespace {

std::vector<uint8_t> pattern(uint32_t n, uint8_t seed) {
  std::vector<uint8_t> v(n);
  for (uint32_t i = 0; i < n; ++i) v[i] = static_cast<uint8_t>(seed + i * 7);
  return v;
}
ConstByteView view(const std::vector<uint8_t>& v) { return ConstByteView(v.data(), v.size()); }

// NVIDIA's video images for GF100 (8.5): MSVLD and MSPPP self-bootstrapping, MSPDEC as the d/c pair.
struct VideoFirmware {
  std::vector<uint8_t> vld = pattern(0x300, 0x10), pdec_data = pattern(0x80, 0x20), pdec_code = pattern(0x200, 0x30), ppp = pattern(0x180, 0x40);
  driver::MemoryFirmwareSource::Image images[4] = {{StringView("nouveau/nvc0_fuc084"), view(vld)},
                                                   {StringView("nouveau/nvc0_fuc085d"), view(pdec_data)},
                                                   {StringView("nouveau/nvc0_fuc085c"), view(pdec_code)},
                                                   {StringView("nouveau/nvc0_fuc086"), view(ppp)}};
  driver::MemoryFirmwareSource all{ArrayView<const driver::MemoryFirmwareSource::Image>(images, 4)};
  driver::MemoryFirmwareSource pdec_data_only{ArrayView<const driver::MemoryFirmwareSource::Image>(images + 1, 1)};
};

struct Rig {
  explicit Rig(uint16_t chipset = 0xc0, uint16_t device_id = 0x06c0) : board(chipset, device_id) {
    board.with_engines();
    board.host.device = &device;
    config = board.device_config();
    config.firmware = &video.all;
    config.copy.code = view(ce_code);
    config.copy.data = view(ce_data);
    // 10.8: every engine's status names channel 0x7f (none of the test's), so a recovery resets only the engine that faulted.
    for (uint32_t e = 0; e < kNvfFifoEngines; ++e) board.bar0.regs.poke(0x002640 + e * 4, 0x7f);
  }
  FakeFermiBoard board;
  NvFermiDevice device{board.arena, board.bar0, board.time};
  VideoFirmware video;
  std::vector<uint8_t> ce_code = pattern(0x200, 0x50), ce_data = pattern(0x40, 0x60);
  NvFermiDeviceConfig config;
};

constexpr uint32_t kEngineIntr = (1u << 0) | (1u << 5) | (1u << 6) | (1u << 15) | (1u << 17);

void bring_up() {
  Rig rig;
  CHECK(rig.device.start(rig.config) == NvFermiStatus::Ok && rig.device.tier() == NvFermiTier::Driving);
  const NvFermiEnginesUp up = rig.device.engines_up();
  CHECK(!up.gr && up.copy == (kNvfCopyEngine0 | kNvfCopyEngine1) && up.video == 7);
  for (uint32_t i = 0; i < kNvfEngineFalcons; ++i) {
    CHECK(rig.device.engine_status(static_cast<NvFermiFalconId>(i)) == NvFermiStatus::Ok);
    CHECK(rig.board.engines.falcons[i].starts == 1);
  }
  const drivertest::RegisterModel& r = rig.board.bar0.regs;
  // 8.5: the copy engines' instance index after the start; their code by PIO (0x200 bytes = 128 words).
  CHECK(r.writes_to(0x104084) == (std::vector<uint64_t>{0}) && r.writes_to(0x105084) == (std::vector<uint64_t>{1}));
  CHECK(r.writes_to(0x104184).size() == 0x200 / 4 && r.writes_to(0x105184).size() == 0x200 / 4);
  // MSPDEC by PIO from the pair: code words to IMEM, the data then zeros to the 4 KiB limit; no DMA.
  CHECK(r.writes_to(0x085184).size() == 0x200 / 4 && r.writes_to(0x0851c4).size() == 0x1000 / 4);
  CHECK(rig.board.engines.falcons[3].dma_loads == 0);
  // MSVLD and MSPPP by DMA from VRAM: the image's bytes at a 256-byte aligned address, the tail of the last 256 bytes zeroed.
  NvFermiEngineSet* set = rig.device.engines_under_lock();
  for (uint32_t i : {2u, 4u}) {
    const NvFermiFalconId id = static_cast<NvFermiFalconId>(i);
    const uint64_t at = set->boot_address(id);
    CHECK(set->self_bootstrapped(id) && at != 0 && (at & 0xff) == 0);
    CHECK(rig.board.engines.falcons[i].dma_loads == 1 && rig.board.engines.falcons[i].dma_address == at);
    const std::vector<uint8_t>& image = i == 2 ? rig.video.vld : rig.video.ppp;
    bool same = true;
    for (uint32_t b = 0; b < image.size(); ++b) same &= rig.board.bar0.vram[at + b] == image[b];
    CHECK(same);
    CHECK(r.writes_to(FakeFermiEngines::kBase[i] + 0x618) == (std::vector<uint64_t>{0x114}));
  }
  CHECK(rig.board.bar0.vram[set->boot_address(NvFermiFalconId::Msppp) + 0x180] == 0 &&
        rig.board.bar0.vram[set->boot_address(NvFermiFalconId::Msppp) + 0x1ff] == 0);
  // 8.5: the video engines' interrupt enables and routing.
  CHECK(r.writes_to(0x084010) == (std::vector<uint64_t>{0xfff2}) && r.writes_to(0x08601c) == (std::vector<uint64_t>{0xfff2}));
  // 14.1: the five engine bits armed.
  CHECK((rig.device.armed_units() & kEngineIntr) == kEngineIntr && (r.peek(0x000640) & kEngineIntr) == kEngineIntr);
  // Section 17 / 1.4: their classes offered (PGRAPH is not up: the source has no context-switch images).
  NvFermiUapiDevice uapi(rig.device);
  const NvFermiClassList classes = uapi.classes();
  for (uint16_t cls : {uint16_t{0x90b5}, uint16_t{0x90b8}, uint16_t{0x90b1}, uint16_t{0x90b2}, uint16_t{0x90b3}}) CHECK(classes.contains(cls));
  CHECK(!classes.contains(0x9097));
  // stop(): the shutdown of 8.1 on every falcon, nothing left allocated.
  rig.board.bar0.regs.clear_log();
  rig.device.stop();
  for (uint32_t base : FakeFermiEngines::kBase) {
    CHECK((r.peek(base + 0x048) & 3) == 0 && r.writes_to(base + 0x014) == (std::vector<uint64_t>{0xffffffffu}));
  }
  CHECK(rig.board.arena.live_heap_allocations() == 0 && rig.board.arena.live_device_allocations() == 0);
  CHECK(rig.device.engines_up().copy == 0 && rig.device.engine_status(NvFermiFalconId::Ce0) == NvFermiStatus::NoFirmware);
}

void without_firmware() {
  {
    // No copy-engine images (the ordinary case, G6) and no firmware source: every engine down, nothing armed, only the channel class.
    Rig rig;
    rig.config.firmware = nullptr;
    rig.config.copy = NvFermiCopyImages{};
    CHECK(rig.device.start(rig.config) == NvFermiStatus::Ok);
    for (uint32_t i = 0; i < kNvfEngineFalcons; ++i) {
      CHECK(rig.device.engine_status(static_cast<NvFermiFalconId>(i)) == NvFermiStatus::NoFirmware);
      CHECK(rig.board.engines.falcons[i].starts == 0);
    }
    CHECK((rig.device.armed_units() & kEngineIntr) == 0 && (rig.board.bar0.regs.peek(0x000640) & kEngineIntr) == 0);
    NvFermiUapiDevice uapi(rig.device);
    CHECK(uapi.classes().count == 1 && uapi.classes().contains(kNvfClassChannel));
    // A channel asking for an engine that is not up is refused before anything is made.
    NvFermiChannelConfig c;
    c.engines = nvf_falcon_bit(NvFermiFalconId::Ce0);
    uint32_t id = 99;
    CHECK(rig.device.create_channel(c, &id) == NvFermiStatus::Unsupported && id == 99);
    CHECK(rig.device.fifo_under_lock()->channel_state(0) == NvFermiChannelState::Free);
  }
  {
    // MSPDEC's data image without its code: that name reported; the self-bootstrapping names were tried first.
    Rig rig;
    rig.config.firmware = &rig.video.pdec_data_only;
    CHECK(rig.device.start(rig.config) == NvFermiStatus::Ok);
    CHECK(rig.device.engine_status(NvFermiFalconId::Mspdec) == NvFermiStatus::NoFirmware);
    CHECK(rig.device.engine_missing_firmware(NvFermiFalconId::Mspdec).view() == StringView("nouveau/nvc0_fuc085c"));
    CHECK(rig.device.engine_missing_firmware(NvFermiFalconId::Msvld).view() == StringView("nouveau/nvc0_fuc084d"));
    CHECK(rig.device.engines_up().video == 0 && rig.device.engines_up().copy == 3);
    CHECK((rig.device.armed_units() & kEngineIntr) == ((1u << 5) | (1u << 6)));
  }
  {
    // A copy-engine image above the falcon's 16 KiB code limit: the engines report NoSpace and stay down; nothing is loaded.
    Rig rig;
    std::vector<uint8_t> huge(0x4100, 1);
    rig.config.copy.code = view(huge);
    CHECK(rig.device.start(rig.config) == NvFermiStatus::Ok);
    CHECK(rig.device.engine_status(NvFermiFalconId::Ce0) == NvFermiStatus::NoSpace && rig.device.engines_up().copy == 0);
    CHECK(rig.board.bar0.regs.writes_to(0x104184).empty() && rig.board.engines.falcons[0].starts == 0);
    rig.device.stop();
    CHECK(rig.board.arena.live_heap_allocations() == 0);
  }
}

void chips_and_fuses() {
  {
    // GF106 has no CE1 (13.1): Unsupported, its class and interrupt not offered.
    Rig rig(0xc3, 0x0dc0);
    CHECK(rig.device.start(rig.config) == NvFermiStatus::Ok);
    CHECK(rig.device.engine_status(NvFermiFalconId::Ce1) == NvFermiStatus::Unsupported && rig.device.engines_up().copy == kNvfCopyEngine0);
    CHECK((rig.device.armed_units() & (1u << 6)) == 0 && rig.board.engines.falcons[1].starts == 0);
    NvFermiUapiDevice uapi(rig.device);
    CHECK(uapi.classes().contains(0x90b5) && !uapi.classes().contains(0x90b8));
  }
  {
    // 7.2: MSVLD (0x004) and CE0 (0x100) fused off.
    Rig rig;
    rig.board.bar0.regs.poke(0x022500, 0x104);
    CHECK(rig.device.start(rig.config) == NvFermiStatus::Ok);
    CHECK(rig.device.engine_status(NvFermiFalconId::Msvld) == NvFermiStatus::Unsupported);
    CHECK(rig.device.engine_status(NvFermiFalconId::Ce0) == NvFermiStatus::Unsupported);
    CHECK(rig.device.engines_up().copy == kNvfCopyEngine1 && rig.device.engines_up().video == 6);
    CHECK((rig.device.armed_units() & ((1u << 5) | (1u << 15))) == 0);
  }
}

void contexts() {
  Rig rig;
  CHECK(rig.device.start(rig.config) == NvFermiStatus::Ok);
  NvFermiFifo* fifo = rig.device.fifo_under_lock();
  NvFermiEngineSet* set = rig.device.engines_under_lock();
  NvFermiChannelConfig c;
  c.engines = nvf_falcon_bit(NvFermiFalconId::Ce0) | nvf_falcon_bit(NvFermiFalconId::Msvld) | nvf_falcon_bit(NvFermiFalconId::Msppp);
  uint32_t id = 99, plain = 99;
  CHECK(rig.device.create_channel(c, &id) == NvFermiStatus::Ok);
  CHECK(rig.device.create_channel({}, &plain) == NvFermiStatus::Ok);
  CHECK(set->contexts_of(id) == c.engines && set->contexts_of(plain) == 0 && set->live_contexts() == 3);
  const uint64_t inst = fifo->channel_instance(id);
  struct Pointer {
    NvFermiFalconId id;
    uint32_t ramfc;
  };
  for (const Pointer& p : {Pointer{NvFermiFalconId::Ce0, 0x230}, Pointer{NvFermiFalconId::Msvld, 0x270}, Pointer{NvFermiFalconId::Msppp, 0x260}}) {
    const uint64_t va = set->context_va(id, p.id), vram = set->context_vram(id, p.id);
    CHECK(va != 0 && (va & 0xfff) == 0 && vram != 0 && (vram & 0xfff) == 0);
    // 13.3: VA | 4, low word then high word.
    CHECK(rig.board.bar0.vram32(inst + p.ramfc) == (static_cast<uint32_t>(va) | 4u));
    CHECK(rig.board.bar0.vram32(inst + p.ramfc + 4) == static_cast<uint32_t>(va >> 32));
    // Mapped with a 4 KiB page onto the zeroed object.
    const Optional<nv_memfifo::NvMemFifoTranslation> t = fifo->channel_vm(id)->space.translate(va);
    CHECK(t.has_value() && t.value().physical == vram && t.value().pte.aperture == nv_memfifo::NvMemFifoAperture::Vram);
    bool zero = true;
    for (uint32_t b = 0; b < kNvfEngineContextUsed; ++b) zero &= rig.board.bar0.vram[vram + b] == 0;
    CHECK(zero);
  }
  // MSPDEC and CE1 have no context on this channel: their RAMFC pointers stay 0.
  CHECK(rig.board.bar0.vram32(inst + 0x250) == 0 && rig.board.bar0.vram32(inst + 0x240) == 0);
  // A second context of the same engine on the same channel is refused.
  CHECK(set->attach(id, nvf_falcon_bit(NvFermiFalconId::Ce0)) == NvFermiStatus::BadArgument);
  CHECK(set->attach(id, 0x20) == NvFermiStatus::BadArgument);
  // Destroying the channel gives the objects back: the next channel gets the same instance memory.
  const uint64_t first = set->context_vram(id, NvFermiFalconId::Ce0);
  CHECK(rig.device.destroy_channel(id) == NvFermiStatus::Ok && set->live_contexts() == 0 && set->contexts_of(id) == 0);
  uint32_t again = 99;
  NvFermiChannelConfig one;
  one.engines = nvf_falcon_bit(NvFermiFalconId::Ce0);
  CHECK(rig.device.create_channel(one, &again) == NvFermiStatus::Ok && set->live_contexts() == 1);
  CHECK(rig.device.destroy_channel(again) == NvFermiStatus::Ok);
  CHECK(rig.device.destroy_channel(plain) == NvFermiStatus::Ok);
  (void)first;
  rig.device.stop();
  CHECK(rig.board.arena.live_heap_allocations() == 0 && rig.board.arena.live_device_allocations() == 0);
}

void copy_error_recovery() {
  Rig rig;
  CHECK(rig.device.start(rig.config) == NvFermiStatus::Ok);
  NvFermiChannelConfig c;
  c.engines = nvf_falcon_bit(NvFermiFalconId::Ce0);
  uint32_t id = 99, other = 99;
  CHECK(rig.device.create_channel(c, &id) == NvFermiStatus::Ok);
  CHECK(rig.device.create_channel(c, &other) == NvFermiStatus::Ok);
  const uint64_t inst = rig.device.fifo_under_lock()->channel_instance(id);
  // 8.5: INVALID_BITFIELD on SRC_YSIZE (0x0208) of subchannel 4.
  rig.board.engines.ce_error(0, 3, 0x0208, 4, 0x12345678, inst);
  drivertest::RegisterModel& r = rig.board.bar0.regs;
  r.clear_log();
  rig.device.poll();
  const NvFermiInterruptStats stats = rig.device.interrupt_stats();
  CHECK(stats.copy == 1 && stats.engine_channel_errors == 1 && stats.recoveries == 1 && stats.channels_killed == 1);
  CHECK(stats.last_engine.error && stats.last_engine.ce.error_code == 3 && stats.last_engine.ce.method == 0x0208 &&
        stats.last_engine.ce.subchannel == 4 && stats.last_engine.ce.data == 0x12345678 && stats.last_engine.channel == id);
  CHECK(StringView(nvf_ce_error_name(stats.last_engine.ce.error_code)) == StringView("INVALID_BITFIELD"));
  // Acknowledged (14.2), the channel killed and the other left alone (10.11).
  CHECK((r.peek(0x104008) & 0x40) == 0);
  CHECK(rig.device.fifo_under_lock()->channel_state(id) == NvFermiChannelState::Dead);
  CHECK(rig.device.fifo_under_lock()->channel_state(other) == NvFermiChannelState::Live);
  // 10.11 step 3: CE0's PMC pulse (bit 6 cleared, then set), then its firmware again: a second start with the instance index.
  bool cleared = false, set_again = false;
  for (uint64_t v : r.writes_to(0x000200)) {
    if ((v & 0x40) == 0) cleared = true;
    else if (cleared) set_again = true;
  }
  CHECK(cleared && set_again);
  CHECK(rig.board.engines.falcons[0].starts == 2 && stats.engine_restarts == 1 && r.writes_to(0x104084) == (std::vector<uint64_t>{0}));
  CHECK(rig.device.engines_up().copy == 3 && rig.device.engine_status(NvFermiFalconId::Ce0) == NvFermiStatus::Ok);
  CHECK((rig.device.armed_units() & (1u << 5)) != 0);
  // An error naming no channel of this device is acknowledged and recovers nothing.
  rig.board.engines.ce_error(1, 1, 0x0400, 0, 0, 0x7fff000);
  rig.device.poll();
  const NvFermiInterruptStats later = rig.device.interrupt_stats();
  CHECK(later.copy == 2 && later.engine_channel_errors == 1 && later.recoveries == 1 && (r.peek(0x105008) & 0x40) == 0);
  CHECK(!later.last_engine.channel_queued && later.last_engine.ce.error_code == 1);
}

void halts_and_failures() {
  Rig rig;
  CHECK(rig.device.start(rig.config) == NvFermiStatus::Ok);
  drivertest::RegisterModel& r = rig.board.bar0.regs;
  // A firmware-defined bit on MSPDEC: acknowledged, the engine stays up.
  rig.board.engines.raise(3, 0x100);
  rig.device.poll();
  NvFermiInterruptStats stats = rig.device.interrupt_stats();
  CHECK(stats.video == 1 && stats.last_engine.pending == 0x100 && (r.peek(0x085008) & 0x100) == 0);
  CHECK(rig.device.engines_up().video == 7);
  // 14.2 bit 4 on MSVLD: the firmware stopped. The engine goes down: its interrupt leaves 0x000640, its class is withdrawn, its VRAM
  // image is given back, and a channel can no longer ask for it.
  NvFermiEngineSet* set = rig.device.engines_under_lock();
  CHECK(set->self_bootstrapped(NvFermiFalconId::Msvld));
  rig.board.engines.raise(2, 0x10);
  rig.device.poll();
  stats = rig.device.interrupt_stats();
  CHECK(stats.video == 2 && stats.engines_halted == 1 && stats.last_engine.halted);
  CHECK(rig.device.engine_status(NvFermiFalconId::Msvld) == NvFermiStatus::DeviceError && rig.device.engines_up().video == 6);
  CHECK((rig.device.armed_units() & (1u << 15)) == 0 && (r.peek(0x000640) & (1u << 15)) == 0 && !set->self_bootstrapped(NvFermiFalconId::Msvld));
  NvFermiUapiDevice uapi(rig.device);
  CHECK(!uapi.classes().contains(0x90b1) && uapi.classes().contains(0x90b2));
  NvFermiChannelConfig c;
  c.engines = nvf_falcon_bit(NvFermiFalconId::Msvld);
  uint32_t id = 99;
  CHECK(rig.device.create_channel(c, &id) == NvFermiStatus::Unsupported);
  // A restart that fails (CE1 reads all-ones in its version register after the pulse): CE1 is taken away.
  c.engines = nvf_falcon_bit(NvFermiFalconId::Ce1);
  CHECK(rig.device.create_channel(c, &id) == NvFermiStatus::Ok);
  r.poke(0x10512c, 0xffffffffu);
  rig.board.engines.ce_error(1, 2, 0x0300, 4, 7, rig.device.fifo_under_lock()->channel_instance(id));
  rig.device.poll();
  stats = rig.device.interrupt_stats();
  CHECK(stats.engine_channel_errors == 1 && stats.recoveries == 1 && stats.channels_killed == 1);
  CHECK(rig.device.engine_status(NvFermiFalconId::Ce1) == NvFermiStatus::NoDevice && rig.device.engines_up().copy == kNvfCopyEngine0);
  CHECK((rig.device.armed_units() & (1u << 6)) == 0 && (r.peek(0x000640) & (1u << 6)) == 0);
  CHECK(!uapi.classes().contains(0x90b8) && uapi.classes().contains(0x90b5));
  // The killed channel goes; everything is given back at stop.
  CHECK(rig.device.destroy_channel(id) == NvFermiStatus::Ok);
  rig.device.stop();
  CHECK(rig.board.arena.live_heap_allocations() == 0 && rig.board.arena.live_device_allocations() == 0);
}

void restart_after_stop() {
  // A second start brings the engines up again from the beginning (the images read again).
  Rig rig;
  CHECK(rig.device.start(rig.config) == NvFermiStatus::Ok);
  rig.device.stop();
  CHECK(rig.device.start(rig.config) == NvFermiStatus::Ok);
  CHECK(rig.device.engines_up().copy == 3 && rig.device.engines_up().video == 7);
  for (uint32_t i = 0; i < kNvfEngineFalcons; ++i) CHECK(rig.board.engines.falcons[i].starts == 2);
  rig.device.stop();
  CHECK(rig.board.arena.live_heap_allocations() == 0 && rig.board.arena.live_device_allocations() == 0);
}

}  // namespace

int main() {
  bring_up();
  without_firmware();
  chips_and_fuses();
  contexts();
  copy_error_recovery();
  halts_and_failures();
  restart_after_stop();
  return nvfermitest::report("NvFermiDeviceEnginesTest");
}
