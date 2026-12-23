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

// The register file and identify() (Svga.md 6.1, 6.3, 7.1 steps 2-13, 7.3, 7.4) against the SVGA device model: port and MMIO access, ID negotiation
// and its refusals, a dead device, the capability-driven decisions (pitch lock, GMR/MOB use, shader model, display back end), the devcap select-read,
// and the FIFO capability-record parser with truncation and bit-flip cases. Threads hammer the index/value pair to show it is never interleaved.
#include <stdint.h>
#include <stdio.h>
#include <thread>
#include <vector>
#include "FakeVmwSvgaDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaIdentify.hpp"

using namespace hardware::vmw_svga;
using namespace vmwsvgatest;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

namespace {

DeviceConfig gb_config() {
  DeviceConfig c;
  c.personality = Personality::Svga3;
  c.max_id = reg::kId3;
  c.capabilities = reg::kCapGbobjects | reg::kCapCommandBuffers | reg::kCapCmdBuffers2 | reg::kCapDx | reg::kCapCap2Register | reg::kCap3d |
                   reg::kCapIrqmask | reg::kCapDisplayTopology | reg::kCapGmr2 | reg::kCapScreenObject2;
  c.capabilities2 = reg::kCap2Dx2 | reg::kCap2Dx3 | reg::kCap2GbMemsize2;
  c.fifo_bytes = 0;
  c.gb_memory_kib = 8u << 20;   // 8 GiB: the byte count does not fit 32 bits
  c.devcaps.assign(reg::kDevcapMax, 0);
  c.devcaps[reg::kDevcap3d] = 1;
  c.devcaps[reg::kDevcapDxcontext] = 1;
  c.devcaps[reg::kDevcapSm41] = 1;
  c.devcaps[reg::kDevcapSm5] = 1;
  c.devcaps[reg::kDevcapGl43] = 1;
  c.devcaps[reg::kDevcapMaxTextureWidth] = 16384;
  c.devcaps[reg::kDevcapMaxTextureHeight] = 8192;
  return c;
}

void test_svga2_identify() {
  DeviceConfig c;
  FakeVmwSvgaDevice device(c);
  VmwSvgaRegisterFile registers(Personality::Svga2, device);
  CHECK(registers.space_fits());
  VmwSvgaDeviceInfo info;
  CHECK(identify(registers, &device.fifo(), true, info) == IdentifyStatus::Ok);
  CHECK(info.id == reg::kId2);
  CHECK(info.capabilities == c.capabilities);
  CHECK(info.capabilities2 == 0);   // no CAP2_REGISTER: register 59 is not read
  CHECK(info.vram_bytes == c.vram_bytes);
  CHECK(info.fifo_bytes == c.fifo_bytes);
  CHECK(info.initial_width == 1280 && info.initial_height == 800);   // max(1024, 1280) x max(768, 800)
  CHECK(info.gmr_max_ids == 64 && info.gmr_max_pages == 65536 && info.gmr_max_descriptor_length == 4096);
  CHECK(info.gmr_memory_bytes == uint64_t{c.memory_size} - c.vram_bytes);
  CHECK(info.max_primary_bytes == c.vram_bytes);
  CHECK(info.max_texture_width == 8192);
  CHECK(info.fifo_capabilities_early == c.fifo_capabilities);
  CHECK(info.pitch_lock);
  CHECK(info.gmrs_usable && !info.mobs_usable);
  CHECK(info.shader_model == ShaderModel::None);
  CHECK(info.backend == DisplayBackend::ScreenObjects);
  CHECK(info.has_command_path);
  CHECK(info.devcaps.count_present() == 0);
  // The ID register saw exactly one write, of ID_2.
  uint32_t id_writes = 0;
  for (auto& w : device.register_writes) id_writes += w.first == reg::kRegId;
  CHECK(id_writes == 1);
  // CAP2 register untouched: nothing read through it.
  for (auto& w : device.register_writes) CHECK(w.first != reg::kRegCap2);
}

void test_svga2_variants() {
  {  // A large current mode is kept; one above the maximum falls back to 1280 x 800.
    DeviceConfig c;
    c.width = 1920;
    c.height = 1200;
    FakeVmwSvgaDevice device(c);
    VmwSvgaRegisterFile registers(Personality::Svga2, device);
    VmwSvgaDeviceInfo info;
    CHECK(identify(registers, nullptr, true, info) == IdentifyStatus::Ok);
    CHECK(info.initial_width == 1920 && info.initial_height == 1200);
    c.max_width = 1600;
    FakeVmwSvgaDevice small(c);
    VmwSvgaRegisterFile small_registers(Personality::Svga2, small);
    CHECK(identify(small_registers, nullptr, true, info) == IdentifyStatus::Ok);
    CHECK(info.initial_width == 1280 && info.initial_height == 800);
  }
  {  // QEMU-like: no pitch lock, no GMRs, no extended FIFO: kept (unlike Linux), legacy display unit, 512 MiB GMR assumption.
    DeviceConfig c;
    c.capabilities = reg::kCapCursor;
    FakeVmwSvgaDevice device(c);
    VmwSvgaRegisterFile registers(Personality::Svga2, device);
    VmwSvgaDeviceInfo info;
    CHECK(identify(registers, &device.fifo(), true, info) == IdentifyStatus::Ok);
    CHECK(!info.pitch_lock);
    CHECK(info.fifo_capabilities_early == 0);
    CHECK(!info.gmrs_usable);
    CHECK(info.gmr_memory_bytes == uint64_t{512} << 20);
    CHECK(info.backend == DisplayBackend::LegacyUnit);
    CHECK(!three_d_available(info, 4096, reg::kHwversionWs8B1));
  }
  {  // Pitch lock only through the FIFO capability.
    DeviceConfig c;
    c.capabilities = reg::kCapExtendedFifo;
    c.fifo_capabilities = reg::kFifoCapPitchlock;
    FakeVmwSvgaDevice device(c);
    VmwSvgaRegisterFile registers(Personality::Svga2, device);
    VmwSvgaDeviceInfo info;
    CHECK(identify(registers, &device.fifo(), true, info) == IdentifyStatus::Ok);
    CHECK(info.pitch_lock);
    CHECK(identify(registers, nullptr, true, info) == IdentifyStatus::Ok);   // without the FIFO mapped it cannot be seen
    CHECK(!info.pitch_lock);
  }
  {  // An SVGA II device that also speaks ID_3 is fine on 0405 (it answers ID_2 to our ID_2).
    DeviceConfig c;
    c.max_id = reg::kId3;
    FakeVmwSvgaDevice device(c);
    VmwSvgaRegisterFile registers(Personality::Svga2, device);
    VmwSvgaDeviceInfo info;
    CHECK(identify(registers, nullptr, true, info) == IdentifyStatus::Ok);
    CHECK(info.id == reg::kId2);
  }
  {  // GMR2 with MEMORY_SIZE below VRAM: no GMR memory instead of a wrap.
    DeviceConfig c;
    c.memory_size = 1u << 20;
    FakeVmwSvgaDevice device(c);
    VmwSvgaRegisterFile registers(Personality::Svga2, device);
    VmwSvgaDeviceInfo info;
    CHECK(identify(registers, nullptr, true, info) == IdentifyStatus::Ok);
    CHECK(info.gmr_memory_bytes == 0);
  }
}

void test_refusals() {
  {  // An old device that only takes ID_0 or ID_1.
    DeviceConfig c;
    c.max_id = reg::kId1;
    FakeVmwSvgaDevice device(c);
    VmwSvgaRegisterFile registers(Personality::Svga2, device);
    VmwSvgaDeviceInfo info;
    CHECK(identify(registers, nullptr, true, info) == IdentifyStatus::Refused);
  }
  {  // 0406 refuses anything but ID_3 (the model keeps ID_0).
    DeviceConfig c = gb_config();
    c.max_id = reg::kId2;
    FakeVmwSvgaDevice device(c);
    VmwSvgaRegisterFile registers(Personality::Svga3, device);
    VmwSvgaDeviceInfo info;
    CHECK(identify(registers, nullptr, true, info) == IdentifyStatus::Refused);
  }
  {  // All-ones: nothing answers. Only the ID write and read happen.
    DeviceConfig c;
    FakeVmwSvgaDevice device(c);
    device.dead = true;
    VmwSvgaRegisterFile registers(Personality::Svga2, device);
    VmwSvgaDeviceInfo info;
    CHECK(identify(registers, &device.fifo(), true, info) == IdentifyStatus::NoDevice);
    CHECK(identify_status_name(IdentifyStatus::NoDevice)[0] != 0);
  }
  {  // A window too small for the registers is refused before any access.
    struct TinySpace final : hardware::driver::IRegisterSpace {
      uint32_t accesses = 0;
      uint64_t read(uint64_t, uint8_t) override { ++accesses; return 0; }
      void write(uint64_t, uint8_t, uint64_t) override { ++accesses; }
      uint64_t length() const override { return 8; }
    } tiny;
    VmwSvgaRegisterFile registers(Personality::Svga2, tiny);
    VmwSvgaDeviceInfo info;
    CHECK(identify(registers, nullptr, true, info) == IdentifyStatus::SpaceTooSmall);
    CHECK(tiny.accesses == 0);
    VmwSvgaRegisterFile mmio(Personality::Svga3, tiny);
    CHECK(identify(mmio, nullptr, true, info) == IdentifyStatus::SpaceTooSmall);
  }
}

void test_svga3_identify() {
  DeviceConfig c = gb_config();
  FakeVmwSvgaDevice device(c);
  VmwSvgaRegisterFile registers(Personality::Svga3, device);
  VmwSvgaDeviceInfo info;
  CHECK(identify(registers, nullptr, true, info) == IdentifyStatus::Ok);
  CHECK(info.id == reg::kId3);
  CHECK(info.capabilities2 == c.capabilities2);
  CHECK(info.fifo_bytes == 0);
  CHECK(info.mob_memory_bytes == uint64_t{c.gb_memory_kib} * 1024);   // GB_MEMSIZE_2: GBOBJECT_MEM_SIZE_KB, 64-bit bytes
  CHECK(info.mob_memory_bytes > 0xFFFFFFFFull);
  CHECK(info.max_primary_bytes == c.max_primary);
  CHECK(info.mob_max_bytes == c.mob_max);
  CHECK(info.screen_target_max_width == 8192);
  CHECK(info.devcaps.count_present() == VmwSvgaDevcaps::kCount);
  CHECK(info.devcaps.value(reg::kDevcapMaxTextureWidth) == 16384);
  CHECK(info.max_texture_width == 16384 && info.max_texture_height == 8192);
  CHECK(info.mobs_usable && info.command_buffers);
  CHECK(info.shader_model == ShaderModel::Sm50);
  CHECK(info.gl43);
  CHECK(info.backend == DisplayBackend::ScreenTargets);
  CHECK(info.has_command_path);
  CHECK(three_d_available(info, 0, 0));
  CHECK(info.fences(0));
  // Every devcap was read with a select write right before (the pair under one lock).
  uint32_t selects = 0;
  for (auto& w : device.register_writes) selects += w.first == reg::kRegDevCap;
  CHECK(selects == VmwSvgaDevcaps::kCount);

  // Without GB_MEMSIZE_2 the suggested size is used.
  DeviceConfig c2 = gb_config();
  c2.capabilities2 = reg::kCap2Dx2;
  FakeVmwSvgaDevice device2(c2);
  VmwSvgaRegisterFile registers2(Personality::Svga3, device2);
  CHECK(identify(registers2, nullptr, true, info) == IdentifyStatus::Ok);
  CHECK(info.mob_memory_bytes == uint64_t{c2.gb_memory_kib / 2} * 1024);
  CHECK(info.shader_model == ShaderModel::Sm41);   // DX3 missing
  CHECK(!info.gl43);

  // No DMA memory: no MOBs, so no shader model and screen objects instead of targets.
  CHECK(identify(registers, nullptr, false, info) == IdentifyStatus::Ok);
  CHECK(!info.mobs_usable);
  CHECK(info.shader_model == ShaderModel::None);
  CHECK(info.backend == DisplayBackend::ScreenObjects);
  CHECK(!three_d_available(info, 0, 0));

  // DX without the DXCONTEXT devcap: no SM4.
  DeviceConfig c3 = gb_config();
  c3.devcaps[reg::kDevcapDxcontext] = 0;
  FakeVmwSvgaDevice device3(c3);
  VmwSvgaRegisterFile registers3(Personality::Svga3, device3);
  CHECK(identify(registers3, nullptr, true, info) == IdentifyStatus::Ok);
  CHECK(info.shader_model == ShaderModel::None);

  // IRQ status at register 82, acknowledged by writing the bits back.
  device.pending_irq = reg::kIrqflagAnyFence | reg::kIrqflagFifoProgress;
  CHECK(registers.irq_status() == (reg::kIrqflagAnyFence | reg::kIrqflagFifoProgress));
  registers.acknowledge_irq(reg::kIrqflagAnyFence);
  CHECK(registers.irq_status() == reg::kIrqflagFifoProgress);
}

void test_legacy_3d() {
  DeviceConfig c;
  FakeVmwSvgaDevice device(c);
  VmwSvgaRegisterFile registers(Personality::Svga2, device);
  VmwSvgaDeviceInfo info;
  CHECK(identify(registers, &device.fifo(), true, info) == IdentifyStatus::Ok);
  CHECK(three_d_available(info, 291 * 4, reg::kHwversionWs8B1));
  CHECK(!three_d_available(info, 291 * 4, reg::kHwversionWs8B1 - 1));
  CHECK(!three_d_available(info, 291 * 4, 0));
  CHECK(!three_d_available(info, 7 * 4, reg::kHwversionWs8B1));   // the 3D_HWVERSION register does not exist
  // SVGA II port IRQ status.
  device.pending_irq = reg::kIrqflagAnyFence;
  CHECK(registers.irq_status() == reg::kIrqflagAnyFence);
  registers.acknowledge_irq(reg::kIrqflagAnyFence);
  CHECK(device.pending_irq == 0);
}

void test_fifo_caps() {
  VmwSvgaDevcaps caps;
  // Record chain: an old record (type 0), the devcaps record (0x100, the highest type below DEVCAP_MAX = 262), a type outside the range, end.
  std::vector<uint32_t> words = {
      4, 0, reg::kDevcap3d, 7,                                                              // type 0: {3D = 7}
      6, reg::kFifoCapsRecordDevcaps, reg::kDevcap3d, 1, reg::kDevcapMaxTextureWidth, 4096,  // type 0x100: {3D = 1, width = 4096}
      4, 300, 1, 2,                                                                         // type 300: outside [0, DEVCAP_MAX)
      0};
  words.resize(256, 0);
  CHECK(parse_fifo_caps(ArrayView<const uint32_t>(words.data(), words.size()), caps) == FifoCapsStatus::Ok);
  CHECK(caps.value(reg::kDevcap3d) == 1);
  CHECK(caps.value(reg::kDevcapMaxTextureWidth) == 4096);
  CHECK(caps.has(reg::kDevcapMaxTextureWidth));
  CHECK(!caps.has(reg::kDevcapMaxTextureHeight));   // absent, not zero
  CHECK(caps.count_present() == 2);

  // An unknown index inside the record is ignored.
  std::vector<uint32_t> unknown = {4, 1, 9999, 5, 0};
  CHECK(parse_fifo_caps(ArrayView<const uint32_t>(unknown.data(), unknown.size()), caps) == FifoCapsStatus::Ok);
  CHECK(caps.count_present() == 0);

  // No record in range.
  std::vector<uint32_t> none = {4, reg::kDevcapMax, 1, 2, 0};
  CHECK(parse_fifo_caps(ArrayView<const uint32_t>(none.data(), none.size()), caps) == FifoCapsStatus::NoRecord);
  std::vector<uint32_t> empty = {0};
  CHECK(parse_fifo_caps(ArrayView<const uint32_t>(empty.data(), empty.size()), caps) == FifoCapsStatus::NoRecord);

  // Malformed: length 1, a record past the end, no terminator.
  std::vector<uint32_t> one = {1, 0, 0};
  CHECK(parse_fifo_caps(ArrayView<const uint32_t>(one.data(), one.size()), caps) == FifoCapsStatus::Malformed);
  std::vector<uint32_t> past = {10, 0, 1, 2};
  CHECK(parse_fifo_caps(ArrayView<const uint32_t>(past.data(), past.size()), caps) == FifoCapsStatus::Malformed);
  CHECK(caps.count_present() == 0);
  std::vector<uint32_t> unterminated = {4, 0, 1, 2};
  CHECK(parse_fifo_caps(ArrayView<const uint32_t>(unterminated.data(), unterminated.size()), caps) == FifoCapsStatus::Malformed);
  CHECK(parse_fifo_caps(ArrayView<const uint32_t>(), caps) == FifoCapsStatus::Malformed);

  // Truncation at every length and every single-bit flip of the good chain: never a crash, never a value outside the words.
  const uint32_t good_len = 15;
  for (uint32_t n = 0; n <= good_len; ++n) {
    const FifoCapsStatus s = parse_fifo_caps(ArrayView<const uint32_t>(words.data(), n), caps);
    CHECK(n == good_len ? s == FifoCapsStatus::Ok : s == FifoCapsStatus::Malformed);
  }
  for (uint32_t w = 0; w < good_len; ++w) {
    for (uint32_t bit = 0; bit < 32; ++bit) {
      std::vector<uint32_t> flipped(words.begin(), words.begin() + good_len);
      flipped[w] ^= 1u << bit;
      const FifoCapsStatus s = parse_fifo_caps(ArrayView<const uint32_t>(flipped.data(), flipped.size()), caps);
      CHECK(s == FifoCapsStatus::Ok || s == FifoCapsStatus::Malformed || s == FifoCapsStatus::NoRecord);
      if (s != FifoCapsStatus::Ok) CHECK(caps.count_present() == 0);
    }
  }
}

void test_threads() {
  // Four threads read different registers through the index/value pair; each must always see its own register's value.
  DeviceConfig c;
  FakeVmwSvgaDevice device(c);
  VmwSvgaRegisterFile registers(Personality::Svga2, device);
  const uint32_t indices[4] = {reg::kRegVramSize, reg::kRegMemSize, reg::kRegMaxWidth, reg::kRegGmrMaxIds};
  const uint32_t expected[4] = {c.vram_bytes, c.fifo_bytes, c.max_width, c.gmr_max_ids};
  int wrong = 0;
  std::vector<std::thread> threads;
  for (int t = 0; t < 4; ++t) {
    threads.emplace_back([&, t] {
      for (int i = 0; i < 2000; ++i) {
        if (registers.read(indices[t]) != expected[t]) __atomic_fetch_add(&wrong, 1, __ATOMIC_RELAXED);
        if ((i & 63) == 0 && registers.read_dev_cap(3) != 0) __atomic_fetch_add(&wrong, 1, __ATOMIC_RELAXED);
      }
    });
  }
  for (auto& thread : threads) thread.join();
  CHECK(wrong == 0);
}

}  // namespace

int main() {
  test_svga2_identify();
  test_svga2_variants();
  test_refusals();
  test_svga3_identify();
  test_legacy_3d();
  test_fifo_caps();
  test_threads();
  if (g_failed) {
    printf("VmwSvgaIdentifyTest: %d FAILED\n", g_failed);
    return 1;
  }
  printf("VmwSvgaIdentifyTest: all passed\n");
  return 0;
}
