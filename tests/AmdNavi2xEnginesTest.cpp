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

// Host test of the Navi2x start path (Navi2x.md 4, 7.1, 15.1; AtomBios.md 7.6; PCI 3.0 6.2.5.1): the BAR sizing probe (64-bit and
// 32-bit memory BARs, the command register and BAR values put back, decoding off while the all-ones pattern is in, unassigned, I/O and
// bad indices, a device that is gone) and the Resizable BAR size taking its place; then AmdNavi2xDevice::start() through the windows
// (BAR 0 mapped up to the VRAM size, BAR 2 for the doorbells) into the engines, one step at a time: no MP0 in the discovery table, no
// video BIOS anywhere, ASIC_Init run on a chip that is not posted (after the PSP bootloader is ready) and refused when it never is, the
// SMU firmware missing (named in status()), and the power-play table and the bring-up reached. Every refusal leaves the PCI command
// register as the firmware left it and keeps nothing mapped.
#include <stdio.h>
#include <string.h>
#include <map>
#include <string>
#include <vector>
#include "FakeAmdAtomImage.hpp"
#include "FakeAmdCorePci.hpp"
#include "FakeAmdNavi2xGpu.hpp"
#include "DmaArena.hpp"
#include "FakeDriverTime.hpp"
#include "RegisterModel.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomConstants.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomMasterTables.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xPowerPlay.hpp"

using namespace hardware;
using namespace hardware::amd_navi2x;
using namespace navi2xtest;
namespace atom = hardware::amd_atom;
namespace core = hardware::amd_core;
namespace fw = hardware::amd_fw;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)
#define CHECK_STR(a, b) do { const char* sa = (a); if (strcmp(sa, (b)) != 0) { printf("FAILED line %d: %s = \"%s\", expected \"%s\"\n", __LINE__, #a, sa, (b)); ++g_failed; } } while (0)

namespace navi2xengines {
void navi21_firmware(std::map<std::string, std::vector<uint8_t>>& out);   // tests/AmdNavi2xEnginesFiles.cpp
std::vector<uint8_t> psp_only_dmcub();   // a DMCUB file the PSP takes and DisplayCore's parser refuses
}

namespace {

using Bytes = std::vector<uint8_t>;
using amdatomtest::put16;
using amdatomtest::put32;

constexpr PciAddress kAddress{3, 0, 0};
constexpr uint64_t kFbBase = 0x8000000000ull, kFbBytes = 256ull << 20;
constexpr uint64_t kDoorbellBase = 0x8010000000ull, kDoorbellBytes = 2ull << 20;
constexpr uint32_t kVramMib = 64;
constexpr uint32_t kScratch = 0x5C9;   // firmware_info's scratch base (the one the ASIC_Init code below writes)
constexpr uint32_t kMp0Seg0 = 0x16000;
constexpr uint32_t kCommandInitial = 0x0002;   // memory decoding on, bus mastering off: what the firmware left

// The Navi 21 table of FakeAmdNavi2xGpu.hpp plus what the start path needs: MP0, THM and the GC info table.
Bytes full_discovery(bool mp0 = true) {
  using namespace hardware::amd_core;
  amdcoretest::DiscoveryBuilder b;
  b.ip_header_version = 3;
  amdcoretest::DiscoveryBuilder::Die die;
  auto ip = [&](uint16_t hw, uint8_t instance, uint8_t major, uint8_t minor, uint8_t revision, std::vector<uint64_t> bases) {
    die.ips.push_back({hw, instance, major, minor, revision, 0, bases});
  };
  ip(hwid::kGc, 0, 10, 3, 0, {0x1260, 0xA000, 0x1C000});
  ip(hwid::kHdp, 0, 5, 2, 0, {0x0F20});
  ip(hwid::kMmhub, 0, 2, 1, 0, {0x1A000});
  ip(hwid::kNbif, 0, 3, 3, 0, {0x0000, 0x0014, 0x0D20, 0x10400});
  ip(hwid::kOsssys, 0, 5, 2, 0, {0x10A0});
  ip(hwid::kSmuio, 0, 11, 0, 0, {0x16800, 0x16A00});
  if (mp0) ip(hwid::kMp0, 0, 11, 0, 7, {kMp0Seg0, 0x243FC00, 0xDC0000, 0xE00000, 0xE40000});
  ip(hwid::kMp1, 0, 11, 0, 7, {0x16000, 0x900000});
  ip(hwid::kThm, 0, 11, 0, 5, {0x16600});
  ip(hwid::kSdma0, 0, 5, 2, 0, {0x1260});
  ip(hwid::kSdma1, 0, 5, 2, 0, {0x1260});
  ip(hwid::kSdma2, 0, 5, 2, 0, {0x1C000});
  ip(hwid::kSdma3, 0, 5, 2, 0, {0x1C000});
  ip(hwid::kUvd, 0, 3, 0, 0, {0x7800});
  ip(hwid::kUvd, 1, 3, 0, 0, {0x7E00});
  ip(hwid::kDmu, 0, 3, 0, 0, {0x12, 0xC0, 0x34C0, 0x9000});
  b.dies.push_back(die);
  b.gc = amdcoretest::DiscoveryBuilder::gc_table(1, 1, 100, {{0x0C, 4}, {0x10, 5}, {0x14, 0}, {0x18, 4}, {0x1C, 16}, {0x20, 1024},
                                                            {0x38, 32}, {0x3C, 16}, {0x40, 32}, {0x44, 64}, {0x48, 1}, {0x4C, 2}});
  return b.build();
}

// ASIC_Init (AtomBios.md 7.6 v2.1): REG[0x100] <- PS0, REG[0x101] <- PS1, REG[scratch 7] |= ATOM_S7_ASIC_INIT_COMPLETE.
Bytes asic_init_code() {
  using namespace amdatomtest;
  return {kMove + kDReg, attr(kSPs), 0x00, 0x01, 0, kMove + kDReg, attr(kSPs), 0x01, 0x01, 1,
          kOr + kDReg, attr(kSImm, 1, 0), static_cast<uint8_t>((kScratch + 7) & 0xFF), static_cast<uint8_t>((kScratch + 7) >> 8), 0x00, 0x02, kEot};
}

// A Sienna Cichlid smu_11_0_7_powerplay_table without its 4 header bytes (the image builder writes them), and smc_dpm_info 4.9.
Bytes powerplay_body() {
  const pplayout::PpTableLayout& layout = pplayout::kSiennaCichlid;
  constexpr uint32_t kTableAt = 0x40;
  Bytes b(kTableAt + layout.bytes, 0);
  put16(b, 0, static_cast<uint32_t>(b.size()));
  b[2] = ppcontainer::kFormatRevision;
  b[4] = 1;
  put16(b, ppcontainer::kTableSizeOffset, kTableAt);
  put32(b, ppcontainer::kPlatformCapsOffset, ppcontainer::kCapHardwareDc | ppcontainer::kCapBaco);
  b[ppcontainer::kThermalControllerOffset] = 0x1C;
  put16(b, ppcontainer::kShutdownTempOffset, 118);
  for (uint32_t i = 0; i < layout.temperature_count; ++i) put16(b, kTableAt + layout.temperature_limit + 2 * i, 90 + i);
  return Bytes(b.begin() + 4, b.end());
}

// The video BIOS: firmware_info 3.4 (clocks, scratch base, pptable ID 0: the VBIOS's own table), ASIC_Init 2.1, the power-play table.
Bytes vbios(bool with_powerplay, bool with_display = true) {
  amdatomtest::ImageBuilder b;
  Bytes info(0x80 - 4, 0);
  put32(info, 0x08 - 4, 0x00012345);   // boot sclk
  put32(info, 0x0C - 4, 0x00067890);   // boot mclk
  put32(info, 0x18 - 4, kScratch);
  put32(info, 0x3C - 4, 0);
  b.data(atom::data::kfirmwareinfo, info, 3, 4);
  b.command(atom::command::kASIC_Init, asic_init_code(), 0, 72, 2, 1);
  // The display's VBIOS tables (Navi2x.md 12, AtomBios.md 12.16 and 12.5): dce_info 4.4 (crystal 27 MHz, DENTIST VCO 3.6 GHz) and
  // displayobjectinfo 1.4 with one DisplayPort path on UNIPHY A and no HPD record.
  if (with_display) {
    Bytes dce(212 - 4, 0);
    put16(dce, 0x0C - 4, 2700);
    put16(dce, 0x24 - 4, 27000);
    put32(dce, 0x30 - 4, 360000);
    b.data(atom::data::kdce_info, dce, 4, 4);
    Bytes objects(0x20 - 4, 0);
    put16(objects, 0x04 - 4, 0x0001);   // supported devices
    objects[0x06 - 4] = 1;              // one path
    put16(objects, 0x08 - 4, 0x3113);   // DisplayPort connector
    put16(objects, 0x0C - 4, 0x211E);   // UNIPHY, link A
    put16(objects, 0x14 - 4, 0x0001);   // device tag
    b.data(atom::data::kdisplayobjectinfo, objects, 1, 4);
  }
  if (with_powerplay) {
    Bytes dpm(pplayout::kSmcDpmInfoV49Bytes - 4, 0);
    b.data(atom::data::ksmc_dpm_info, dpm, 4, 9);
    b.data(atom::data::kpowerplayinfo, powerplay_body(), ppcontainer::kFormatRevision, 0);
  }
  b.raw(Bytes(0x200, 0xAA));
  return b.build();
}

// BAR 0 as the CPU sees it: host memory standing in for the visible VRAM.
class Mapper final : public IRegisterMapper {
 public:
  bool map_registers(uint64_t physical, uint64_t length, MmioRegion* region) override {
    ++maps;
    if (physical != kFbBase || length > memory.size()) return false;
    *region = MmioRegion(reinterpret_cast<uintptr_t>(memory.data()), length);
    return true;
  }
  std::vector<uint8_t> memory = std::vector<uint8_t>(size_t{kVramMib} << 20, 0);
  int maps = 0;
};

class Spaces final : public driver::IRegisterSpaceSource {
 public:
  Spaces(driver::IRegisterSpace* bar, driver::IRegisterSpace* doorbells) : bar_(bar), doorbells_(doorbells) {}
  driver::IRegisterSpace* open(uint64_t physical, uint64_t bytes) override {
    if (physical == kBarBase && bytes <= kBarWords * 4) return bar_;
    if (physical == kDoorbellBase && bytes <= kDoorbellBytes) return doorbells_;
    return nullptr;
  }

 private:
  driver::IRegisterSpace* bar_;
  driver::IRegisterSpace* doorbells_;
};

class Files final : public driver::IFirmwareSource {
 public:
  bool read(StringView name, ByteBuffer& out) override {
    const std::string key(name.data(), name.size());
    asked.push_back(key);
    const auto it = files.find(key);
    out.clear();
    return it != files.end() && !it->second.empty() && out.append(ConstByteView(it->second.data(), it->second.size()));
  }
  bool was_asked(const char* name) const {
    for (const std::string& s : asked) if (s == name) return true;
    return false;
  }
  std::map<std::string, Bytes> files;
  std::vector<std::string> asked;
};

// The memory hubs' invalidation engines (9.5): every request acknowledged at once, the MMHUB 2.1 semaphore of engine 17 always free.
constexpr uint64_t kGfxEng0Req = 0x0A1FC, kGfxEng0Ack = 0x0A244, kMm21Eng0Req = 0x69B8C, kMm21Eng0Ack = 0x69BD4, kMm21Eng0Sem = 0x69B44;
constexpr uint64_t kGcmcVmAgpTop = 0x0A578, kGcmcVmAgpBot = 0x0A57C, kGcmcVmAgpBase = 0x0A580;
constexpr uint64_t kMmmcVmAgpTop = 0x6A1B8;

struct Board {
  explicit Board(bool mp0 = true, bool dma_arena = false)
      : gpu(Kind::kNavi21, kVramMib), doorbells("doorbells", kDoorbellBytes), spaces(&gpu.dev.bar, &doorbells) {
    gpu.dev.put_vram((uint64_t{kVramMib} << 20) - core::kDiscoveryTailBytes, full_discovery(mp0));
    // GCMC_VM_FB_LOCATION_BASE/TOP and FB_OFFSET as the firmware leaves them (9.1): 64 MiB at 0x80_0000_0000 in the MC space.
    gpu.dev.bar.poke(0x0A570, 0x8000);
    gpu.dev.bar.poke(0x0A574, 0x8000 + (kVramMib >> 4) - 1);
    gpu.dev.bar.poke(0x0A51C, 0);
    auto& f = pci.add(kAddress.bus, kAddress.device, kAddress.function, 0x1002, 0x73BF, 0);
    f.space[1] = kCommandInitial;
    f.space[2] |= 0xC3;
    pci.bar(f, 0, kFbBase, kFbBytes, true, true);
    pci.bar(f, 2, kDoorbellBase, kDoorbellBytes, true, false);
    pci.bar(f, 5, kBarBase, kBarWords * 4, false, false);
    function = &f;
    // DMA memory below 4 GiB (identity-mapped RAM of the real machine): the VCN rings must lie inside the bus window below VRAM.
    context.services.allocator = dma_arena ? static_cast<allocators::IAllocator*>(&arena) : &allocator;
    context.services.time = &time;
    context.services.pci = &pci;
    context.services.register_spaces = &spaces;
    context.services.registers = &mapper;
    context.services.firmware = &files;
    pci.pci_device(0, &context.pci_device);
  }
  void posted() { gpu.dev.bar.poke((kScratch + 7) * 4, atom::legacy::ATOM_S7_ASIC_INIT_COMPLETE_MASK); }
  void put_vbios(bool with_powerplay = true, bool with_display = true) { gpu.dev.put_vram(0, vbios(with_powerplay, with_display)); }
  void bootloader_ready() {
    fw::PspRegisterMap map;
    if (!fw::psp_registers(fw::ip(11, 0, 7), false, &map)) return;
    const fw::RegisterName name = map.name(fw::PspReg::C2p35);
    // C2PMSG_35: the dword offset is the MP0 segment base (the table's segment 0 here) plus the register's own offset.
    if (name.segment == 0) gpu.dev.bar.poke((kMp0Seg0 + name.offset) * 4, 0x80000000u);
  }
  uint32_t command() const { return pci.peek(*function, 0x04) & 0xFFFF; }
  void hubs_acknowledge() {
    drivertest::RegisterModel& bar = gpu.dev.bar;
    for (uint32_t e = 0; e < 18; ++e) {
      const uint64_t gfx_ack = kGfxEng0Ack + 4 * e, mm_ack = kMm21Eng0Ack + 4 * e;
      bar.define(kGfxEng0Req + 4 * e).on_write([&bar, gfx_ack](uint64_t v) { bar.poke(gfx_ack, v & 0xFFFF); });
      bar.define(kMm21Eng0Req + 4 * e).on_write([&bar, mm_ack](uint64_t v) { bar.poke(mm_ack, v & 0xFFFF); });
    }
    bar.define(kMm21Eng0Sem + 17 * 4).on_read([](uint64_t) -> uint64_t { return 1; });
  }
  void navi21_firmware() { navi2xengines::navi21_firmware(files.files); }

  FakeNavi2xGpu gpu;
  drivertest::RegisterModel doorbells;
  amdcoretest::FakeAmdCorePci pci;
  amdcoretest::FakeAmdCorePci::Function* function = nullptr;
  drivertest::FakeDriverTime time;
  CountingAllocator allocator;
  drivertest::DmaArena arena{128ull << 20};
  Spaces spaces;
  Mapper mapper;
  Files files;
  driver::DriverBindContext context;
};

void test_bar_probe() {
  Board board;
  const IPciBus& bus = board.pci;
  auto& f = *board.function;
  PciBar bar;
  CHECK(probe_memory_bar(bus, kAddress, 0, &bar) == BarStatus::kOk);
  CHECK_EQ(bar.base, kFbBase);
  CHECK_EQ(bar.bytes, kFbBytes);
  CHECK(bar.wide && bar.prefetchable);
  CHECK(probe_memory_bar(bus, kAddress, 2, &bar) == BarStatus::kOk);
  CHECK_EQ(bar.base, kDoorbellBase);
  CHECK_EQ(bar.bytes, kDoorbellBytes);
  CHECK(bar.wide && !bar.prefetchable);
  CHECK(probe_memory_bar(bus, kAddress, 5, &bar) == BarStatus::kOk);
  CHECK_EQ(bar.base, kBarBase);
  CHECK_EQ(bar.bytes, kBarWords * 4);
  CHECK(!bar.wide);
  // The BARs and the command register as they were; decoding was off while each BAR held all ones.
  CHECK_EQ(board.pci.peek(f, 0x10), uint32_t(kFbBase) | 0xC);
  CHECK_EQ(board.pci.peek(f, 0x14), uint32_t(kFbBase >> 32));
  CHECK_EQ(board.pci.peek(f, 0x24), uint32_t(kBarBase));
  CHECK_EQ(board.command(), kCommandInitial);
  bool decode_off_during_probe = false, decode_on_during_probe = false;
  uint32_t command = kCommandInitial;
  for (const auto& w : board.pci.writes) {
    if (w.offset == 0x04) command = w.value;
    if (w.offset >= 0x10 && w.offset <= 0x24 && w.value == 0xFFFFFFFFu) {
      decode_off_during_probe |= (command & 2) == 0;
      decode_on_during_probe |= (command & 2) != 0;
    }
  }
  CHECK(decode_off_during_probe && !decode_on_during_probe);
  // Refusals.
  CHECK(probe_memory_bar(bus, kAddress, 4, &bar) == BarStatus::kNotAssigned);
  CHECK(probe_memory_bar(bus, kAddress, 6, &bar) == BarStatus::kBadIndex);
  f.space[8] = 0xE001;   // BAR 4 as an I/O BAR
  CHECK(probe_memory_bar(bus, kAddress, 4, &bar) == BarStatus::kNotMemory);
  f.space[9] = 0x4;      // BAR 5 claiming to be 64-bit: there is no BAR 6 for its upper half
  CHECK(probe_memory_bar(bus, kAddress, 5, &bar) == BarStatus::kBadIndex);
  f.dead = true;
  CHECK(probe_memory_bar(bus, kAddress, 0, &bar) == BarStatus::kGone);
  CHECK(bar.bytes == 0);
  CHECK(strcmp(bar_status_name(BarStatus::kGone), "device gone") == 0);
}

void test_rebar_size() {
  Board board;
  auto& f = *board.function;
  f.space[1] |= 1u << 20;
  board.pci.rebar(f, 0x100, 0x3FF0, 8);   // 16 MiB .. 8 GiB offered, 256 MiB current
  core::AmdCorePciFunction function(board.pci, kAddress);
  PciBar bar;
  CHECK(frame_buffer_bar(board.pci, function, &bar) == BarStatus::kOk);
  CHECK_EQ(bar.bytes, kFbBytes);
  CHECK_EQ(bar.base, kFbBase);
  // The size comes from the capability: no BAR was given the all-ones sizing pattern.
  bool sized = false;
  for (const auto& w : board.pci.writes) sized |= w.offset >= 0x10 && w.offset <= 0x24 && w.value == 0xFFFFFFFFu;
  CHECK(!sized);
}

void test_no_mp0() {
  Board board(false);   // a table without the MP0 record
  AmdNavi2xDevice device(board.context);
  CHECK(!device.start());
  CHECK_STR(device.status(), "no MP0/MP1 in the discovery table");
  CHECK(device.probe() == nullptr && device.mmio() == nullptr && device.engines() == nullptr && device.vram_cpu().empty());
  CHECK_EQ(board.command(), kCommandInitial);   // bus mastering, turned on for the engines, is off again
  CHECK_EQ(board.mapper.maps, 1);               // BAR 0, mapped before the engines started
}

void test_no_vbios() {
  Board board;
  board.posted();
  AmdNavi2xDevice device(board.context);
  CHECK(!device.start());
  CHECK_STR(device.status(), "no video BIOS");
  CHECK_EQ(board.command(), kCommandInitial);
}

void test_post() {
  // Not posted, bootloader ready: ASIC_Init runs with the boot clocks and marks the post done; the start then stops at the SMU file.
  {
    Board board;
    board.put_vbios();
    board.bootloader_ready();
    AmdNavi2xDevice device(board.context);
    CHECK(!device.start());
    CHECK_STR(device.status(), "no firmware: amdgpu/sienna_cichlid_smc.bin");
    CHECK(board.files.was_asked("amdgpu/sienna_cichlid_smc.bin"));
    CHECK_EQ(board.gpu.dev.bar.peek(0x100 * 4), 0x00012345u | (uint32_t{atom::fw::b3NORMAL_ENGINE_INIT} << 24));
    CHECK_EQ(board.gpu.dev.bar.peek(0x101 * 4), 0x00067890u);              // memflag 0
    CHECK((board.gpu.dev.bar.peek((kScratch + 7) * 4) & 0x200) != 0);
    CHECK_EQ(board.command(), kCommandInitial);
    // Started again with the post done: ASIC_Init does not run again.
    board.gpu.dev.bar.poke(0x100 * 4, 0);
    CHECK(!device.start());
    CHECK_EQ(board.gpu.dev.bar.peek(0x100 * 4), 0);
  }
  // The bootloader never comes up: no ASIC_Init.
  {
    Board board;
    board.put_vbios();
    AmdNavi2xDevice device(board.context);
    CHECK(!device.start());
    CHECK_STR(device.status(), "ASIC_Init failed");
    CHECK_EQ(board.gpu.dev.bar.peek(0x100 * 4), 0);
    CHECK_EQ(board.command(), kCommandInitial);
  }
}

void test_power_play_and_bring_up() {
  // Posted, the SMU file there, the VBIOS table: the power-play step passes and the bring-up runs. The board models no hub (the
  // invalidation acknowledgements of AmdNavi2xBringUpTest), so the bring-up stops at the MMHUB enable and the engines name its error.
  Board board;
  board.posted();
  board.put_vbios();
  board.files.files["amdgpu/sienna_cichlid_smc.bin"] = Bytes(0x400, 0x5A);
  AmdNavi2xDevice device(board.context);
  CHECK(!device.start());
  CHECK_STR(device.status(), "bring-up failed: memory hub enable failed");
  CHECK_EQ(board.command(), kCommandInitial);
  CHECK(device.probe() == nullptr && device.engines() == nullptr);
  // A VBIOS without a power-play table is refused at that step.
  Board b2;
  b2.posted();
  b2.put_vbios(false);
  b2.files.files["amdgpu/sienna_cichlid_smc.bin"] = Bytes(0x400, 0x5A);
  AmdNavi2xDevice d2(b2.context);
  CHECK(!d2.start());
  CHECK_STR(d2.status(), "bad power-play table");
}

void test_video_block() {
  // The hubs acknowledge and every firmware file of the chip row is there: the bring-up runs every software init, the VCN / JPEG
  // block's included (13, 18 item 10: built because the table lists two VCN instances), with the bus window of the GMC's software init,
  // and stops at the firmware step: the board has no PSP that answers (FirmwarePspSmu's PSP model serves AmdNavi2xBringUpTest).
  Board board(true, true);
  board.posted();
  board.put_vbios();
  board.navi21_firmware();
  board.hubs_acknowledge();
  {
    AmdNavi2xDevice device(board.context);
    CHECK(!device.start());
    CHECK_STR(device.status(), "bring-up failed: PSP firmware load failed");
    CHECK_EQ(board.command(), kCommandInitial);
    CHECK(device.probe() == nullptr && device.engines() == nullptr);
  }
  drivertest::RegisterModel& bar = board.gpu.dev.bar;
  // place_bus_window: the identity AGP aperture from 0 to just below VRAM (0x80'0000'0000), on both hubs.
  CHECK(!bar.writes_to(kGcmcVmAgpTop).empty() && bar.writes_to(kGcmcVmAgpTop).at(0) == 0x7FFF);
  CHECK(!bar.writes_to(kGcmcVmAgpBot).empty() && bar.writes_to(kGcmcVmAgpBot).at(0) == 0);
  CHECK(!bar.writes_to(kGcmcVmAgpBase).empty() && bar.writes_to(kGcmcVmAgpBase).at(0) == 0);
  CHECK(!bar.writes_to(kMmmcVmAgpTop).empty() && bar.writes_to(kMmmcVmAgpTop).at(0) == 0x7FFF);
  // Everything given back.
  CHECK_EQ(board.arena.live_device_allocations(), 0);
  // The same board with DMA memory from the host heap, far above VRAM's MC address: the VCN block's software init refuses its first ring
  // (kBusWindow), which shows the block is in the list and runs after the PSP, SMU, GC and SDMA software inits.
  Board heap(true, false);
  heap.posted();
  heap.put_vbios();
  heap.navi21_firmware();
  heap.hubs_acknowledge();
  AmdNavi2xDevice device(heap.context);
  CHECK(!device.start());
  CHECK_STR(device.status(), "bring-up failed: VCN bring-up failed: ring outside the bus window");
  CHECK_EQ(heap.command(), kCommandInitial);
  CHECK(device.probe() == nullptr && device.engines() == nullptr);
}

void test_display_block() {
  // 12, 7.1 step 4: Navi 21 (DCN 3.0.0) builds the display block from the VBIOS's dce_info and display paths; the block takes the PSP's
  // DMCUB file in its software init, after the PSP's and the SMU's. A DMCUB file DisplayCore's parser refuses stops the start there, the
  // block named in the status, everything given back.
  Board board(true, true);
  board.posted();
  board.put_vbios();
  board.navi21_firmware();
  board.files.files["amdgpu/sienna_cichlid_dmcub.bin"] = navi2xengines::psp_only_dmcub();
  board.hubs_acknowledge();
  {
    AmdNavi2xDevice device(board.context);
    CHECK(!device.start());
    CHECK_STR(device.status(), "bring-up failed: display bring-up failed: DMCUB file refused");
    CHECK_EQ(board.command(), kCommandInitial);
    CHECK(device.probe() == nullptr && device.engines() == nullptr);
  }
  CHECK_EQ(board.arena.live_device_allocations(), 0);
  // A VBIOS without the display tables (dce_info, displayobjectinfo) is refused before the bring-up starts.
  Board b2(true, true);
  b2.posted();
  b2.put_vbios(true, false);
  b2.navi21_firmware();
  b2.hubs_acknowledge();
  AmdNavi2xDevice d2(b2.context);
  CHECK(!d2.start());
  CHECK_STR(d2.status(), "display tables refused");
  CHECK_EQ(b2.command(), kCommandInitial);
  CHECK_EQ(b2.arena.live_device_allocations(), 0);
}

void test_allocation_failures() {
  // Every allocation of a start that reaches the bring-up failing in turn: a clean refusal each time.
  for (int64_t n = 0; n < 40; ++n) {
    Board board;
    board.posted();
    board.put_vbios();
    board.files.files["amdgpu/sienna_cichlid_smc.bin"] = Bytes(0x400, 0x5A);
    board.allocator.fail_at = n;
    AmdNavi2xDevice device(board.context);
    CHECK(!device.start());
    CHECK(device.probe() == nullptr && device.engines() == nullptr);
    CHECK_EQ(board.command(), kCommandInitial);
  }
}

}  // namespace

int main() {
  test_bar_probe();
  test_rebar_size();
  test_no_mp0();
  test_no_vbios();
  test_post();
  test_power_play_and_bring_up();
  test_video_block();
  test_display_block();
  test_allocation_failures();
  if (g_failed) {
    printf("AmdNavi2xEnginesTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdNavi2xEnginesTest: all passed\n");
  return 0;
}
