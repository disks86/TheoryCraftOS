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

// NvVbiosVga and NvVbiosBoot: VGA port mapping, owner and lock (NV11 rules included), the engine-disable fuses of every generation, the
// posted test of every generation, the pre-init sequence, the resume rule, the GPU firmware wait, the NV17 HWSQ block and the NV04 /
// NV05 / NV10 / NV20 memory sizing against a framebuffer model (docs/Hardware/Nvidia/VideoBios.md sections 5, 6, 7, 13 and 15).
#include <stdio.h>
#include <functional>
#include <map>
#include <tuple>
#include <vector>
#include "FakeDriverTime.hpp"
#include "FakeNvVbiosBar0.hpp"
#include "FakeNvVbiosImage.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosBoot.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosRom.hpp"

using namespace hardware::nv_vbios;
using drivertest::FakeDriverTime;
using nvvbiostest::FakeBar0;
using nvvbiostest::VbiosBuilder;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

void test_vga() {
  FakeBar0 bar0;
  NvVbiosVga nv11(bar0, 0x11), nv35(bar0, 0x35), nv43(bar0, 0x43), g94(bar0, 0x94);
  uint32_t a = 0;
  CHECK(nv11.port_address(0x3d4, 1, &a) && a == 0x6033d4);
  CHECK(nv11.port_address(0x3d4, -1, &a) && a == 0x6013d4);   // head-less: head 0
  CHECK(nv35.port_address(0x3c4, 1, &a) && a == 0x0c03c4);    // PVIO before NV40: head 0
  CHECK(nv43.port_address(0x3c4, 1, &a) && a == 0x0c23c4);
  CHECK(nv43.port_address(0x3da, 1, &a) && a == 0x6033da);
  CHECK(nv43.port_address(0x3cc, 0, &a) && a == 0x0c03cc);
  CHECK(!nv43.port_address(0x3c8, 0, &a));                      // DAC ports are not mapped by the document
  CHECK(!nv43.port_address(0x2f8, 0, &a));
  CHECK(g94.port_address(0x3c4, 1, &a) && a == 0x6013c4);     // NV50+: 0x601000 + port
  uint8_t v = 0;
  CHECK(!nv43.read_port(0x3c8, 0, &v) && !nv43.write_port(0x3c8, 0, 1));

  nv11.set_crtc(0x30, 0x5a, 1);
  CHECK(bar0.crtc(0x30, 1) == 0x5a && nv11.crtc(0x30, 1) == 0x5a && bar0.crtc(0x30, 0) == 0);
  nv43.set_sequencer(0x01, 0x21, 1);
  CHECK(bar0.reg(0x0c23c4, 0x01) == 0x21);

  // Mono remap: misc bit 0 clear moves 0x3d4 to 0x3b4.
  bar0.misc = 0x00;
  CHECK(nv43.remap_mono(0x3d4, 0) == 0x3b4 && nv43.remap_mono(0x3da, 0) == 0x3ba && nv43.remap_mono(0x3c4, 0) == 0x3c4);
  bar0.misc = 0x01;
  CHECK(nv43.remap_mono(0x3d4, 0) == 0x3d4);

  bar0.set_crtc(0x57, 0);
  bar0.set_crtc(0x58, 0x3c);
  CHECK(nv43.crtc_scratch(0x0f) == 0x3c && bar0.crtc(0x57) == 0x0f);
}

void test_owner_and_lock() {
  {
    FakeBar0 bar0;
    NvVbiosVga vga(bar0, 0x43);
    bar0.set_crtc(0x44, 3);
    CHECK(vga.owner() == 3);
    vga.set_extended_lock(false);
    vga.set_extended_lock(true);
    const auto w = bar0.writes_to_block(0x6013d4);
    CHECK(w.size() == 2 && w[0].first == 0x1f && w[0].second == 0x57 && w[1].second == 0x99);
    CHECK(bar0.writes_to_block(0x6033d4).empty());
  }
  {
    FakeBar0 bar0;
    NvVbiosVga vga(bar0, 0x50);
    vga.set_extended_lock(false);
    const auto w = bar0.writes_to_block(0x6013d4);
    CHECK(w.size() == 1 && w[0].first == 0x3f && w[0].second == 0x57);
  }
  {
    // NV11: both heads unlocked unless tied; owner from CR28/CR33 of both heads.
    FakeBar0 bar0;
    NvVbiosVga vga(bar0, 0x11);
    vga.set_extended_lock(false);
    CHECK(bar0.writes_to_block(0x6033d4).size() == 1);
    bar0.poke(0x001084, 1u << 28);
    CHECK(vga.owner() == kVgaOwnerTied);
    vga.set_extended_lock(true);
    CHECK(bar0.writes_to_block(0x6033d4).size() == 1);   // tied: head 1 not written
    bar0.poke(0x001084, 0);
    CHECK(vga.owner() == kVgaOwnerHeadA);                 // neither head has sl
    bar0.set_crtc(0x28, 0x80, 1);
    CHECK(vga.owner() == kVgaOwnerHeadB);                 // B has sl and not tv
    bar0.set_crtc(0x28, 0x80, 0);
    CHECK(vga.owner() == kVgaOwnerHeadA);                 // A has sl and not tv
    bar0.set_crtc(0x33, 0x01, 0);
    CHECK(vga.owner() == kVgaOwnerHeadB);                 // A has tv: B
    bar0.set_crtc(0x33, 0x01, 1);
    CHECK(vga.owner() == kVgaOwnerHeadA);                 // both tv: A (has sl)
    bar0.set_crtc(0x28, 0x00, 0);
    CHECK(vga.owner() == kVgaOwnerHeadB);                 // only B has sl
    bar0.vga_writes.clear();
    vga.set_owner(3);
    const auto w = bar0.writes_to_block(0x6013d4);
    CHECK(w.size() == 3 && w[0].first == 0x44 && w[0].second == 3 && w[1].first == 0x2e && w[2].first == 0x2e && w[2].second == 3);
    // CR1F of both heads read first, then CR44 written on head 0.
    bar0.vga_log.clear();
    vga.set_owner(0);
    const auto& log = bar0.vga_log;
    CHECK(log.size() == 5 && !log[0].write && log[0].index == 0x1f && log[0].block == 0x6013d4 && !log[1].write &&
          log[1].index == 0x1f && log[1].block == 0x6033d4 && log[2].write && log[2].index == 0x44);
  }
}

void test_fuses() {
  FakeBar0 bar0;
  CHECK(read_engine_fuses(bar0, 0x43).described == 0);
  CHECK(display_present(bar0, 0x43) && display_present(bar0, 0x50));
  bar0.poke(0x001540, 0);
  NvVbiosEngineFuses f = read_engine_fuses(bar0, 0x50);
  CHECK(f.described == kEngineMpeg && f.absent == kEngineMpeg);
  bar0.poke(0x001540, 1u << 30);
  CHECK(read_engine_fuses(bar0, 0x50).absent == 0);

  bar0.poke(0x001540, 0);
  bar0.poke(0x00154c, 0x4 | 0x20);   // display, BSP present; cipher absent
  f = read_engine_fuses(bar0, 0x86);
  CHECK(f.present(kEngineDisplay) && !f.present(kEngineMpeg) && !f.present(kEngineVp) && !f.present(kEngineBsp) &&
        !f.present(kEngineCipher));
  bar0.poke(0x001540, 1u << 30);
  f = read_engine_fuses(bar0, 0xa0);
  CHECK(f.present(kEngineMpeg) && f.present(kEngineBsp) && !f.present(kEngineCipher));

  bar0.poke(0x00154c, 0x4 | 0x40);   // G98: MSVLD absent (bit 5 clear), SEC present
  f = read_engine_fuses(bar0, 0x98);
  CHECK(f.described == (kEngineDisplay | kEngineMspdec | kEngineMsvld | kEngineMsppp | kEngineSec));
  CHECK(!f.present(kEngineMsvld) && f.present(kEngineSec) && f.present(kEngineMspdec));
  CHECK(read_engine_fuses(bar0, 0xaa).described == f.described);

  bar0.poke(0x001540, 0);
  bar0.poke(0x00154c, 0x200);        // GT215: display absent, copy engine present
  f = read_engine_fuses(bar0, 0xa3);
  CHECK(!f.present(kEngineDisplay) && !f.present(kEngineMspdec) && !f.present(kEngineMsppp) && f.present(kEngineCopy0) &&
        !f.present(kEngineMsvld) && (f.described & kEngineVic) == 0);
  CHECK(!display_present(bar0, 0xa3));
  f = read_engine_fuses(bar0, 0xaf);
  CHECK((f.described & kEngineVic) != 0 && !f.present(kEngineVic));

  bar0.poke(0x022500, 0x1 | 0x4 | 0x200);
  f = read_engine_fuses(bar0, 0xe4);
  CHECK(!f.present(kEngineDisplay) && f.present(kEngineMspdec) && !f.present(kEngineMsvld) && f.present(kEngineMsenc) &&
        f.present(kEngineCopy0) && !f.present(kEngineCopy1));
  f = read_engine_fuses(bar0, 0xe4, true);
  CHECK(f.described == kEngineDisplay && f.absent == kEngineDisplay);

  bar0.poke(0x021c00, 0x4);
  bar0.poke(0x021c04, 0x0);
  f = read_engine_fuses(bar0, 0x124);
  CHECK(f.present(kEngineDisplay) && f.present(kEngineCopy0) && !f.present(kEngineCopy2));
  bar0.poke(0x820c04, 0x1);
  CHECK(!display_present(bar0, 0x192));
}

void test_posted() {
  FakeDriverTime time;
  {
    FakeBar0 bar0;
    NvVbiosVga vga(bar0, 0x30);
    CHECK(posted_state(bar0, vga, 0x30) == NvVbiosPostState::NeedsPost);
    bar0.set_crtc(0x41, 0x01);   // horizontal total bit 11
    CHECK(posted_state(bar0, vga, 0x30) == NvVbiosPostState::Posted);
    bar0.set_crtc(0x41, 0x00);
    bar0.set_crtc(0x07, 0x20);   // bit 9
    CHECK(posted_state(bar0, vga, 0x30) == NvVbiosPostState::Posted);
    bar0.set_crtc(0x07, 0x02);   // not a total bit
    CHECK(posted_state(bar0, vga, 0x30) == NvVbiosPostState::NeedsPost);
  }
  {
    FakeBar0 bar0;
    NvVbiosVga vga(bar0, 0x50);
    CHECK(posted_state(bar0, vga, 0x50) == NvVbiosPostState::NeedsPost);
    bar0.set_crtc(0x1a, 0x10);
    CHECK(posted_state(bar0, vga, 0x50) == NvVbiosPostState::Posted);
    NvVbiosVga g86(bar0, 0x86);
    CHECK(posted_state(bar0, g86, 0x86) == NvVbiosPostState::NeedsPost);   // display absent: a secondary GPU
    bar0.poke(0x00154c, 0x4);
    CHECK(posted_state(bar0, g86, 0x86) == NvVbiosPostState::Posted);
  }
  {
    FakeBar0 bar0;
    NvVbiosVga vga(bar0, 0xe4);
    CHECK(posted_state(bar0, vga, 0xe4) == NvVbiosPostState::NeedsPost);
    bar0.poke(0x02240c, 0x2);
    CHECK(posted_state(bar0, vga, 0xe4) == NvVbiosPostState::Posted);
    bar0.poke(0x02240c, 0x0);
    bar0.set_crtc(0x00, 0x5f);   // the bit was forgotten, but the x86 ROM set a mode
    CHECK(posted_state(bar0, vga, 0xe4) == NvVbiosPostState::Posted);
    bar0.poke(0x022500, 0x1);    // no display: the CR test does not apply
    CHECK(posted_state(bar0, vga, 0xe4) == NvVbiosPostState::NeedsPost);
    CHECK(posted_state(bar0, vga, 0x140) == NvVbiosPostState::Posted);   // GV100 (fuse 0x021c04 clear)
    CHECK(posted_state(bar0, vga, 0x162) == NvVbiosPostState::FirmwareBoots);
  }
  (void)time;
}

void test_preinit() {
  {
    FakeBar0 bar0;
    NvVbiosVga vga(bar0, 0x30);
    bar0.set_crtc(0x44, 3);
    bar0.set_crtc(0x06, 0x50);
    NvVbiosPreInit pre(bar0, vga);
    CHECK(pre.begin(false) == NvVbiosPostState::Posted);
    CHECK((bar0.peek(0x000200) & 1) == 1 && pre.owner_saved() && pre.saved_owner() == 3 && bar0.crtc(0x44) == 0);
    CHECK(bar0.crtc(0x1f) == 0x57);
    pre.end();
    CHECK(bar0.crtc(0x44) == 3 && bar0.crtc(0x1f) == 0x99 && !pre.owner_saved());
    NvVbiosPreInit forced(bar0, vga);
    CHECK(forced.begin(true) == NvVbiosPostState::NeedsPost);
  }
  {
    FakeBar0 bar0;
    NvVbiosVga vga(bar0, 0xe4);
    NvVbiosPreInit pre(bar0, vga);
    CHECK(pre.begin(false) == NvVbiosPostState::NeedsPost);
    CHECK(!pre.owner_saved() && bar0.peek(0x000200) == 0 && bar0.crtc(0x3f) == 0x57);
    pre.end();
    CHECK(bar0.crtc(0x3f) == 0x99);
  }
  {
    FakeBar0 bar0;
    NvVbiosVga vga(bar0, 0x166);
    NvVbiosPreInit pre(bar0, vga);
    CHECK(pre.begin(true) == NvVbiosPostState::FirmwareBoots);
    pre.end();
    CHECK(bar0.vga_writes.empty());
  }
}

void test_resume() {
  CHECK(resume_action(0x30, NvVbiosSleep::Suspend) == NvVbiosResumeAction::Post);
  CHECK(resume_action(0x140, NvVbiosSleep::Suspend) == NvVbiosResumeAction::Post);
  CHECK(resume_action(0x140, NvVbiosSleep::PowerOff) == NvVbiosResumeAction::CheckPosted);
  CHECK(resume_action(0x162, NvVbiosSleep::Suspend) == NvVbiosResumeAction::WaitGpuFirmware);
  CHECK(resume_action(0x194, NvVbiosSleep::PowerOff) == NvVbiosResumeAction::WaitGpuFirmware);
  CHECK(resume_action(0x180, NvVbiosSleep::Suspend) == NvVbiosResumeAction::None);
  CHECK(resume_action(0x1b2, NvVbiosSleep::Suspend) == NvVbiosResumeAction::None);
}

void test_gfw_wait() {
  {
    FakeBar0 bar0;
    FakeDriverTime time;
    bar0.poke(0x1183a4, 8192);
    bar0.poke(0x118234, 0x12);
    time.at(3000, [&] { bar0.poke(0x118128, 1); });
    time.at(5000, [&] { bar0.poke(0x118234, 0xff); });
    const NvVbiosGfwResult r = wait_gpu_firmware(bar0, time, 0x172);
    CHECK(r.status == NvVbiosWaitStatus::Done && r.framebuffer_mib == 8192 && (r.last_progress & 0xff) == 0xff);
    // 0x118234 was never read while 0x118128 bit 0 was clear (3 ms at 1 ms intervals: about 3 reads of 0x118128 first).
    CHECK(bar0.read_count(0x118234) <= 3 && bar0.read_count(0x118128) >= 4);
  }
  {
    FakeBar0 bar0;
    FakeDriverTime time;
    bar0.poke(0x118128, 1);
    const NvVbiosGfwResult r = wait_gpu_firmware(bar0, time, 0x164, 10000, 1000);
    CHECK(r.status == NvVbiosWaitStatus::Timeout && time.total_delay_us() >= 10000);
  }
  {
    FakeBar0 bar0;
    FakeDriverTime time;
    CHECK(wait_gpu_firmware(bar0, time, 0x180).status == NvVbiosWaitStatus::NotNeeded);
    CHECK(wait_gpu_firmware(bar0, time, 0x140).status == NvVbiosWaitStatus::Unsupported);
    CHECK(bar0.accesses().empty());
  }
}

VbiosBuilder bmp_image(uint8_t major, uint8_t minor) {
  VbiosBuilder b(0x1000);
  b.image(0, 8, kImageTypePcAt, true);
  b.bmp(0x100, major, minor);
  return b;
}

void test_hwsq() {
  auto with_block = [](uint8_t count, uint8_t size) {
    VbiosBuilder b = bmp_image(4, 1);
    b.text(0x600, "HWSQ");
    b.u8(0x604, count);
    b.u8(0x605, size);
    for (uint32_t i = 0; i < 9; ++i) b.u32(0x606 + 4 * i, 0x11111111u * (i + 1));
    return b;
  };
  {
    VbiosBuilder b = with_block(2, 36);
    NvVbiosRom rom;
    NvVbiosBmp bmp;
    CHECK(rom.open(b.view()) == NvVbiosRomStatus::Ok && bmp.open(rom) == NvVbiosBmpStatus::Ok);
    FakeBar0 bar0;
    bar0.poke(0x001098, 0x1);
    CHECK(load_hwsq(rom, &bmp, bar0) == NvVbiosHwsqStatus::Loaded);
    CHECK(bar0.peek(0x001304) == 0x11111111 && bar0.peek(0x001400) == 0x22222222 && bar0.peek(0x00141c) == 0x99999999);
    CHECK(bar0.peek(0x001098) == 0x19);
    CHECK(load_hwsq(rom, nullptr, bar0) == NvVbiosHwsqStatus::NotApplicable);
  }
  for (const auto& [count, size, want] : {std::tuple<int, int, NvVbiosHwsqStatus>{0, 36, NvVbiosHwsqStatus::Invalid},
                                          {1, 32, NvVbiosHwsqStatus::Invalid}}) {
    VbiosBuilder b = with_block(static_cast<uint8_t>(count), static_cast<uint8_t>(size));
    NvVbiosRom rom;
    NvVbiosBmp bmp;
    CHECK(rom.open(b.view()) == NvVbiosRomStatus::Ok && bmp.open(rom) == NvVbiosBmpStatus::Ok);
    FakeBar0 bar0;
    CHECK(load_hwsq(rom, &bmp, bar0) == want && bar0.writes().empty());
  }
  {
    VbiosBuilder b = with_block(1, 36);
    std::vector<uint8_t> cut(b.rom.begin(), b.rom.begin() + 0x620);
    NvVbiosRom rom;
    NvVbiosBmp bmp;
    CHECK(rom.open(ConstByteView(cut.data(), cut.size())) == NvVbiosRomStatus::Ok && bmp.open(rom) == NvVbiosBmpStatus::Ok);
    FakeBar0 bar0;
    CHECK(load_hwsq(rom, &bmp, bar0) == NvVbiosHwsqStatus::Truncated && bar0.writes().empty());
  }
  {
    VbiosBuilder b = bmp_image(4, 1);
    NvVbiosRom rom;
    NvVbiosBmp bmp;
    CHECK(rom.open(b.view()) == NvVbiosRomStatus::Ok && bmp.open(rom) == NvVbiosBmpStatus::Ok);
    FakeBar0 bar0;
    CHECK(load_hwsq(rom, &bmp, bar0) == NvVbiosHwsqStatus::Absent);
    VbiosBuilder five = bmp_image(5, 0x10);
    five.text(0x600, "HWSQ");
    NvVbiosRom rom5;
    NvVbiosBmp bmp5;
    CHECK(rom5.open(five.view()) == NvVbiosRomStatus::Ok && bmp5.open(rom5) == NvVbiosBmpStatus::Ok);
    CHECK(load_hwsq(rom5, &bmp5, bar0) == NvVbiosHwsqStatus::NotApplicable);
  }
}

// A framebuffer of `size` bytes: accesses past it wrap (`wrap`) or are lost (reads 0). `read_hook` may change what a read returns.
class FakeFramebuffer final : public INvVbiosFramebuffer {
 public:
  FakeFramebuffer(uint32_t size, bool wrap) : size_(size), wrap_(wrap) {}
  std::function<uint32_t(uint32_t, uint32_t)> read_hook;
  uint32_t read32(uint32_t offset) override {
    uint32_t value = 0;
    if (offset < size_ || wrap_) {
      const auto it = words_.find(offset % size_);
      value = it == words_.end() ? 0 : it->second;
    }
    return read_hook ? read_hook(offset, value) : value;
  }
  void write32(uint32_t offset, uint32_t value) override {
    ++writes;
    if (offset < size_ || wrap_) words_[offset % size_] = value;
  }
  uint32_t writes = 0;

 private:
  uint32_t size_;
  bool wrap_;
  std::map<uint32_t, uint32_t> words_;
};

constexpr uint32_t kMib = 0x100000;
constexpr uint32_t kP = 0xdeadbeef;

void test_memory_nv04() {
  CHECK(memory_sequence(0x04) == NvVbiosMemorySequence::Nv04 && memory_sequence(0x05) == NvVbiosMemorySequence::Nv05);
  CHECK(memory_sequence(0x34) == NvVbiosMemorySequence::Nv10 && memory_sequence(0x2a) == NvVbiosMemorySequence::Nv20);
  CHECK(memory_sequence(0x1f) == NvVbiosMemorySequence::None && memory_sequence(0x4e) == NvVbiosMemorySequence::None);
  CHECK(memory_sequence(0x16) == NvVbiosMemorySequence::Unknown && memory_sequence(0x50) == NvVbiosMemorySequence::Unknown);
  {
    // 4 MiB that wraps: the 0x400000 write lands on 0: 16 Mbit SDRAM (type written under the 0x28 mask).
    FakeBar0 bar0;
    NvVbiosVga vga(bar0, 0x04);
    FakeFramebuffer fb(4 * kMib, true);
    bar0.reg(0x0c03c4, 0x01) = 0x01;
    CHECK(size_memory(bar0, vga, fb, 0x04, nullptr, nullptr) == NvVbiosMemoryStatus::Done);
    CHECK(bar0.peek(0x100000) == ((0x0bu & ~0x28u) | (0x18u & 0x28u)));
    CHECK((bar0.peek(0x100080) & 0x10) == 0);
    const auto sr = bar0.writes_to_block(0x0c03c4);
    CHECK(sr.size() == 2 && sr[0].second == 0x21 && sr[1].second == 0x01);
  }
  {
    // 4 MiB that wraps and a 64-bit bus (the low half of the 0xc word is lost): 8 MiB, 64-bit.
    FakeBar0 bar0;
    NvVbiosVga vga(bar0, 0x04);
    FakeFramebuffer fb(4 * kMib, true);
    fb.read_hook = [](uint32_t offset, uint32_t value) { return offset == 0xc ? value & 0xffff0000u : value; };
    CHECK(size_memory(bar0, vga, fb, 0x04, nullptr, nullptr) == NvVbiosMemoryStatus::Done);
    CHECK((bar0.peek(0x100000) & 0x7) == kBoot0Amount8M);
  }
  {
    // High half of 0xc wrong: 4 MiB, 64-bit.
    FakeBar0 bar0;
    NvVbiosVga vga(bar0, 0x04);
    FakeFramebuffer fb(32 * kMib, false);
    fb.read_hook = [](uint32_t offset, uint32_t value) { return offset == 0xc ? value & 0x0000ffffu : value; };
    CHECK(size_memory(bar0, vga, fb, 0x04, nullptr, nullptr) == NvVbiosMemoryStatus::Done);
    CHECK((bar0.peek(0x100000) & 0x7) == kBoot0Amount4M);
  }
  {
    // Offset 0 wrong, 0x800000 answers: 8 MiB of 8 Mbit SGRAM.
    FakeBar0 bar0;
    NvVbiosVga vga(bar0, 0x04);
    FakeFramebuffer fb(32 * kMib, false);
    fb.read_hook = [](uint32_t offset, uint32_t value) { return offset == 0 ? 0u : value; };
    CHECK(size_memory(bar0, vga, fb, 0x04, nullptr, nullptr) == NvVbiosMemoryStatus::Done);
    CHECK((bar0.peek(0x100000) & 0x3) == kBoot0Amount8M && (bar0.peek(0x100000) & 0x28) == 0);
  }
  {
    // 8 MiB without wrap: 0x800000 lost -> 8 MiB; 16 MiB: nothing changes.
    FakeBar0 bar0;
    NvVbiosVga vga(bar0, 0x04);
    FakeFramebuffer fb(8 * kMib, false);
    CHECK(size_memory(bar0, vga, fb, 0x04, nullptr, nullptr) == NvVbiosMemoryStatus::Done);
    CHECK((bar0.peek(0x100000) & 0x3) == kBoot0Amount8M);
    FakeBar0 bar1;
    NvVbiosVga vga1(bar1, 0x04);
    FakeFramebuffer fb16(16 * kMib, false);
    CHECK(size_memory(bar1, vga1, fb16, 0x04, nullptr, nullptr) == NvVbiosMemoryStatus::Done);
    CHECK(bar1.peek(0x100000) == 0x0b);
  }
}

void test_memory_nv05() {
  {
    // Built-in table, strap 2: cfg0 0x24, cfg1 1. 32 MiB claimed, 16 MiB fitted.
    FakeBar0 bar0;
    NvVbiosVga vga(bar0, 0x05);
    FakeFramebuffer fb(16 * kMib, false);
    bar0.poke(0x101000, 2u << 2);
    bar0.poke(0x100204, 0x700001);
    CHECK(size_memory(bar0, vga, fb, 0x05, nullptr, nullptr) == NvVbiosMemoryStatus::Done);
    CHECK((bar0.peek(0x100000) & 0x3c) == (0x24u & 0x3c));
    CHECK((bar0.peek(0x100000) & 0x3) == kBoot0Amount16M);
    CHECK(bar0.peek(0x100204) == ((1u << 20) | 1u));
    CHECK((bar0.peek(0x100200) & (1u << 29)) == 0);
    CHECK((bar0.peek(0x100080) & 0x10) == 0);
  }
  {
    // The BMP memory init table: cfg bytes by strap and the eight scrambler words.
    VbiosBuilder b(0x1000);
    b.image(0, 8, kImageTypePcAt, true);
    b.bmp(0x100, 4, 1);
    b.u16(0x100 + 24, 0x400);
    b.u8(0x400 + 2 * 5, 0x23);       // 16 MiB, bits 5:2 = 8
    b.u8(0x400 + 2 * 5 + 1, 0x80);   // CFG0 bit 29
    for (uint32_t i = 0; i < 8; ++i) b.u32(0x410 + 4 * i, 0xa0a0a000u + i);
    NvVbiosRom rom;
    NvVbiosBmp bmp;
    CHECK(rom.open(b.view()) == NvVbiosRomStatus::Ok && bmp.open(rom) == NvVbiosBmpStatus::Ok);
    FakeBar0 bar0;
    NvVbiosVga vga(bar0, 0x05);
    FakeFramebuffer fb(8 * kMib, false);
    bar0.poke(0x101000, 5u << 2);
    CHECK(size_memory(bar0, vga, fb, 0x05, &rom, &bmp) == NvVbiosMemoryStatus::Done);
    CHECK(bar0.peek(0x100400) == 0xa0a0a000u && bar0.peek(0x10041c) == 0xa0a0a007u);
    CHECK((bar0.peek(0x100200) & (1u << 29)) != 0);
    CHECK((bar0.peek(0x100000) & 0x3) == kBoot0Amount8M);   // 16 MiB claimed, 0x800000 lost
    // UMA: only the screen goes off and on.
    FakeBar0 uma;
    NvVbiosVga uma_vga(uma, 0x05);
    uma.poke(0x100000, kBoot0Uma);
    FakeFramebuffer fb2(8 * kMib, false);
    CHECK(size_memory(uma, uma_vga, fb2, 0x05, &rom, &bmp) == NvVbiosMemoryStatus::Done);
    CHECK(fb2.writes == 0 && uma.peek(0x100000) == kBoot0Uma);
    // A table that runs past the image.
    std::vector<uint8_t> cut(b.rom.begin(), b.rom.begin() + 0x418);
    NvVbiosRom short_rom;
    CHECK(short_rom.open(ConstByteView(cut.data(), cut.size())) == NvVbiosRomStatus::Ok);
    NvVbiosBmp short_bmp;
    CHECK(short_bmp.open(short_rom) == NvVbiosBmpStatus::Ok);
    FakeBar0 bar1;
    NvVbiosVga vga1(bar1, 0x05);
    CHECK(size_memory(bar1, vga1, fb, 0x05, &short_rom, &short_bmp) == NvVbiosMemoryStatus::Truncated && bar1.writes().empty());
  }
  {
    FakeBar0 bar0;
    NvVbiosVga vga(bar0, 0x05);
    FakeFramebuffer fb(8 * kMib, false);
    bar0.poke(0x101000, 9u << 2);
    CHECK(size_memory(bar0, vga, fb, 0x05, nullptr, nullptr) == NvVbiosMemoryStatus::Invalid);
  }
}

void test_memory_nv10_nv20() {
  {
    // The pattern at 0x1c only survives with CFG0 bits 5:4 = 0 (the second width); 8 MiB all present.
    FakeBar0 bar0;
    NvVbiosVga vga(bar0, 0x11);
    FakeFramebuffer fb(8 * kMib, false);
    fb.read_hook = [&](uint32_t offset, uint32_t value) { return offset == 0x1c && (bar0.peek(0x100200) & 0x30) != 0 ? 0u : value; };
    bar0.poke(0x100200, 0x1000);
    bar0.poke(0x10020c, 8 * kMib);
    CHECK(size_memory(bar0, vga, fb, 0x11, nullptr, nullptr) == NvVbiosMemoryStatus::Done);
    CHECK(bar0.peek(0x100210) == 0x80000000u && (bar0.peek(0x100200) & 0x30) == 0 && (bar0.peek(0x100200) & 0x1000) != 0);
    const std::vector<uint64_t> widths = bar0.writes_to(0x100200);
    CHECK(widths.size() == 2);
  }
  {
    // NV17: a third width (0x20); the upper half missing clears CFG0 bit 12.
    FakeBar0 bar0;
    NvVbiosVga vga(bar0, 0x17);
    FakeFramebuffer fb(4 * kMib, false);
    fb.read_hook = [&](uint32_t offset, uint32_t value) {
      return offset == 0x1c && (bar0.peek(0x100200) & 0x30) != 0x20 ? 0u : value;
    };
    bar0.poke(0x100200, 0x1000);
    bar0.poke(0x10020c, 8 * kMib);
    CHECK(size_memory(bar0, vga, fb, 0x17, nullptr, nullptr) == NvVbiosMemoryStatus::Done);
    CHECK((bar0.peek(0x100200) & 0x30) == 0x20 && (bar0.peek(0x100200) & 0x1000) == 0);
    // NV11 never tries 0x20: the last width (0x00) stays.
    FakeBar0 bar1;
    NvVbiosVga vga1(bar1, 0x11);
    bar1.poke(0x10020c, 8 * kMib);
    fb.read_hook = [&](uint32_t offset, uint32_t value) { return offset == 0x1c ? 0u : value; };
    CHECK(size_memory(bar1, vga1, fb, 0x11, nullptr, nullptr) == NvVbiosMemoryStatus::Done);
    CHECK((bar1.peek(0x100200) & 0x30) == 0x00);
    FakeBar0 bad;
    NvVbiosVga bad_vga(bad, 0x11);
    bad.poke(0x10020c, 0x1000);
    CHECK(size_memory(bad, bad_vga, fb, 0x11, nullptr, nullptr) == NvVbiosMemoryStatus::Invalid);
  }
  {
    FakeBar0 bar0;
    NvVbiosVga vga(bar0, 0x20);
    FakeFramebuffer fb(128 * kMib, false);
    bar0.poke(0x10020c, 128 * kMib);
    CHECK(size_memory(bar0, vga, fb, 0x20, nullptr, nullptr) == NvVbiosMemoryStatus::Done);
    CHECK((bar0.peek(0x100200) & 0x900) == 0x900 && fb.read32(128 * kMib - 4) == 128 * kMib && fb.read32(64 * kMib - 4) == 64 * kMib);
    CHECK(fb.writes == 3);   // 128, 96 and 64 MiB
    FakeBar0 half;
    NvVbiosVga half_vga(half, 0x25);
    FakeFramebuffer fb64(64 * kMib, false);
    half.poke(0x10020c, 128 * kMib);
    CHECK(size_memory(half, half_vga, fb64, 0x25, nullptr, nullptr) == NvVbiosMemoryStatus::Done);
    CHECK((half.peek(0x100200) & 0x300) == 0 && half.writes_to(0x100200).size() == 2);
  }
  {
    FakeBar0 bar0;
    NvVbiosVga vga(bar0, 0x40);
    FakeFramebuffer fb(kMib, false);
    CHECK(size_memory(bar0, vga, fb, 0x40, nullptr, nullptr) == NvVbiosMemoryStatus::NothingToDo);
    CHECK(size_memory(bar0, vga, fb, 0x16, nullptr, nullptr) == NvVbiosMemoryStatus::Unsupported);
    CHECK(bar0.writes().empty() && fb.writes == 0);
  }
}

}  // namespace

int main() {
  test_vga();
  test_owner_and_lock();
  test_fuses();
  test_posted();
  test_preinit();
  test_resume();
  test_gfw_wait();
  test_hwsq();
  test_memory_nv04();
  test_memory_nv05();
  test_memory_nv10_nv20();
  if (g_failed != 0) {
    printf("NvVbiosBootTest: %d check(s) FAILED\n", g_failed);
    return 1;
  }
  printf("NvVbiosBootTest: all passed\n");
  return 0;
}
