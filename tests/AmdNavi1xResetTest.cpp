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

// Host test of the firmware-unit device and the whole-chip reset of Navi1x.md 15.1, against the unit's register model and the PSP/SMU model
// of tests/FakeAmdNavi1xSmu.hpp. Covered: the IAmdFwDevice of the unit (segment bases of every block through the layout, SMN through the
// PCIE pair, the VRAM size, buffers with and without a memory layer), the SMU setup per chip (mailbox offsets, back ends, THM layout), the
// reset detection on every chip, the platform BACO rule and the method choice, BACO with and without RAS (THM_BACO_CNTL, the doorbell
// interrupt around the reset, BIOS scratch, exact messages), a failing EnterBaco, mode 1 through the PSP (bus mastering, save, MODE1_RST,
// restore, the RCC_CONFIG_MEMSIZE poll, the 100 ms time-out, an sOS that is not ready, a configuration that cannot be saved or restored), the
// PCI reset and its failures, and every method without what it needs.
#include <stdio.h>
#include <map>
#include <memory>
#include <string>
#include <vector>
#include "DmaArena.hpp"
#include "FakeAmdNavi1xDevice.hpp"
#include "FakeAmdNavi1xSmu.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xReset.hpp"

using namespace hardware::amd_navi1x;
namespace fw = hardware::amd_fw;
using navi1xtest::FakeAmdNavi1xDevice;
using navi1xtest::FakeAmdNavi1xFirmware;
using navi1xtest::FakeAmdNavi1xPci;
using Log = std::vector<std::string>;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint32_t kVramMib = 8192;
constexpr uint32_t kScratch0 = 0x5C9;
constexpr uint32_t kThmBaco = reg::thm::kThmBacoCntl;

class FakeMemory final : public IAmdNavi1xGpuMemory {
 public:
  bool allocate(uint64_t bytes, uint64_t alignment, fw::Placement, fw::GpuBuffer* out) override {
    if (fail) return false;
    auto block = std::make_unique<std::vector<uint8_t>>(bytes + alignment, 0);
    uint8_t* start = block->data();
    start += (alignment - (reinterpret_cast<uintptr_t>(start) % alignment)) % alignment;
    out->cpu = ByteView(start, bytes);
    out->gpu_address = 0x8000'0000ull + 0x10'0000ull * next_;
    out->cookie = ++next_;
    blocks[out->cookie] = std::move(block);
    return true;
  }
  void release(fw::GpuBuffer& buffer) override { blocks.erase(buffer.cookie); }
  std::map<uint64_t, std::unique_ptr<std::vector<uint8_t>>> blocks;
  bool fail = false;
  uint64_t next_ = 0;
};

// One Navi 1x chip with its layout, firmware device, SMU and PSP.
struct Bench {
  FakeAmdNavi1xDevice dev;
  AmdNavi1xGmc gmc{dev.gc};
  FakeAmdNavi1xFirmware firmware{dev, kVramMib};
  FakeAmdNavi1xPci pci{firmware.log};
  FakeMemory memory;
  IpLayout layout;
  std::unique_ptr<AmdNavi1xFwDevice> device;
  SmuSetup setup;
  std::unique_ptr<AmdNavi1xSmu> smu;
  drivertest::DmaArena arena{1ull << 20};
  UniquePointer<AmdNavi1xPsp> psp;
  bool ok = false;

  explicit Bench(Chip chip = Chip::kNavi10, uint16_t pci_device = 0x731F) {
    fixed_layout(chip_info(chip), &layout);
    device = std::make_unique<AmdNavi1xFwDevice>(dev.gc, gmc, layout, &memory);
    ok = smu_setup(*device, chip_info(chip), pci_device, layout, &setup);
    if (!ok) return;
    smu = std::make_unique<AmdNavi1xSmu>(*device, dev.time, setup, kScratch0);
    PspResult result = PspResult::kFailed;
    psp = AmdNavi1xPsp::create(arena, *device, dev.time, fw_version(layout[Block::kMp0].version), false, &result);
    ok = psp && result == PspResult::kOk;
  }
};

uint32_t msg(fw::swsmu::Message m) {
  return fw::swsmu::kBackends[static_cast<uint32_t>(fw::swsmu::Backend::Navi10)].messages[static_cast<uint32_t>(m)].number;
}

void test_fw_device() {
  Bench b;
  CHECK(b.ok);
  uint32_t base = 0;
  CHECK(b.device->segment_base(fw::Ip::Mp0, 0, 0, &base) && base == 0x16000);
  CHECK(b.device->segment_base(fw::Ip::Mp1, 0, 0, &base) && base == 0x16000);
  CHECK(b.device->segment_base(fw::Ip::Thm, 0, 0, &base) && base == 0x16600);
  CHECK(b.device->segment_base(fw::Ip::Smuio, 0, 1, &base) && base == 0x16A00);
  CHECK(b.device->segment_base(fw::Ip::Gc, 0, 1, &base) && base == 0xA000);
  CHECK(b.device->segment_base(fw::Ip::Nbio, 0, 2, &base) && base == 0xD20);
  CHECK(!b.device->segment_base(fw::Ip::Pwr, 0, 0, &base));
  CHECK(!b.device->segment_base(fw::Ip::Mp1, 1, 0, &base));
  CHECK(!b.device->segment_base(fw::Ip::Mp1, 0, 1, &base));
  CHECK(!b.device->segment_base(fw::Ip::Count, 0, 0, &base));
  // VRAM size from RCC_CONFIG_MEMSIZE; 0 while the chip is in reset.
  CHECK(b.device->vram_bytes() == uint64_t{kVramMib} << 20);
  b.dev.bar.poke(reg::nbio::kRccDev0Epf0RccConfigMemsize, 0xFFFFFFFFu);
  CHECK(b.device->vram_bytes() == 0);
  // SMN through the PCIE pair.
  b.dev.enable_smn();
  b.device->smn_write32(0x11180044, 0x1234);
  CHECK(b.dev.smn[0x11180044] == 0x1234 && b.device->smn_read32(0x11180044) == 0x1234);
  // Buffers: through the memory layer, refused without one (the output cleared).
  fw::GpuBuffer buffer;
  CHECK(b.device->allocate(0x1000, 0x1000, fw::Placement::Gtt, &buffer) && buffer.valid() && buffer.cpu.size() == 0x1000);
  const size_t live = b.memory.blocks.size();
  b.device->release(buffer);
  CHECK(!buffer.valid() && b.memory.blocks.size() == live - 1);
  b.device->release(buffer);   // an invalid buffer is ignored
  b.device->set_memory(nullptr);
  buffer.gpu_address = 7;
  CHECK(!b.device->allocate(0x1000, 0x1000, fw::Placement::Vram, &buffer) && !buffer.valid() && buffer.gpu_address == 0);
  // The PSP cannot start without buffers either.
  b.memory.fail = true;
  b.device->set_memory(&b.memory);
  PspResult result = PspResult::kOk;
  CHECK(!AmdNavi1xPsp::create(b.arena, *b.device, b.dev.time, fw::ip(11, 0, 0), false, &result) && result == PspResult::kNoMemory);
  CHECK(b.memory.blocks.size() == live - 1);   // what the PSP got before the refusal was given back
  b.memory.fail = false;
  // The allocator itself running out: no PSP, nothing left behind.
  const uint64_t heap = b.arena.live_heap_allocations();
  for (uint32_t n = 0; n < 2; ++n) {
    b.arena.fail_after(n);
    CHECK(!AmdNavi1xPsp::create(b.arena, *b.device, b.dev.time, fw::ip(11, 0, 0), false, &result) && result == PspResult::kNoMemory);
  }
  b.arena.clear_failures();
  CHECK(b.memory.blocks.size() == live - 1 && b.arena.live_heap_allocations() == heap);
  // An MP0 version the firmware unit does not know.
  CHECK(!AmdNavi1xPsp::create(b.arena, *b.device, b.dev.time, fw::ip(1, 0, 0), false, &result) && result == PspResult::kNotSupported);
  CHECK(psp_result_name(PspResult::kNoRing) != nullptr);
  CHECK(b.psp->sos_alive() == false);
  // HDP flush through the remapped hole of 9.4.
  b.device->hdp_flush();
  CHECK(!b.dev.bar.writes_to(0x7F000).empty());
}

void test_smu_setup() {
  struct Case {
    Chip chip;
    uint16_t device;
    fw::swsmu::Backend backend;
    bool thm;
  } cases[] = {{Chip::kNavi10, 0x731F, fw::swsmu::Backend::Navi10, true},
               {Chip::kNavi14, 0x7340, fw::swsmu::Backend::Navi10, true},
               {Chip::kNavi12, 0x7360, fw::swsmu::Backend::Navi10, true},
               {Chip::kCyanSkillfish, 0x13DB, fw::swsmu::Backend::CyanSkillfish, false}};
  for (const Case& c : cases) {
    FakeAmdNavi1xDevice dev;
    AmdNavi1xGmc gmc(dev.gc);
    IpLayout layout;
    fixed_layout(chip_info(c.chip), &layout);
    AmdNavi1xFwDevice device(dev.gc, gmc, layout);
    SmuSetup setup;
    CHECK(smu_setup(device, chip_info(c.chip), c.device, layout, &setup));
    CHECK(setup.traits.backend == c.backend && (setup.thm != nullptr) == c.thm);
    CHECK(setup.mailbox.message == FakeAmdNavi1xFirmware::kMessage && setup.mailbox.response == FakeAmdNavi1xFirmware::kResponse &&
          setup.mailbox.arguments[0] == FakeAmdNavi1xFirmware::kArgument);
    // Without MP1 in the layout there is no SMU.
    layout[Block::kMp1].present = false;
    CHECK(!smu_setup(device, chip_info(c.chip), c.device, layout, &setup) && setup.mailbox.message == 0);
  }
  CHECK(navi1x_thm_layout()->thm_baco_cntl == 0x81);
}

void test_detection_and_choice() {
  for (Chip chip : {Chip::kNavi10, Chip::kNavi14, Chip::kNavi12}) {
    FakeAmdNavi1xDevice dev;
    CHECK(!reset_needed(dev.gc, chip_info(chip)));
    dev.bar.poke(reg::mp::kMp0SmnC2pmsg81, 0x1);
    CHECK(reset_needed(dev.gc, chip_info(chip)));
  }
  FakeAmdNavi1xDevice apu;
  apu.bar.poke(reg::mp::kMp0SmnC2pmsg81, 0xFFFF);
  CHECK(!reset_needed(apu.gc, chip_info(Chip::kCyanSkillfish)));

  CHECK(platform_baco(kPlatformCapBaco, kStrapPxCapable) && platform_baco(kPlatformCapMaco, kStrapPxCapable | 1));
  CHECK(!platform_baco(kPlatformCapBaco, 0) && !platform_baco(0x4, kStrapPxCapable) && !platform_baco(0, 0));
  CHECK(kRccBifStrap0 == 0x3480);

  const ChipInfo& navi10 = chip_info(Chip::kNavi10);
  ResetInputs in;
  CHECK(choose_reset_method(navi10, in) == ResetMethod::kNone);
  in.pci = true;
  CHECK(choose_reset_method(navi10, in) == ResetMethod::kPci);
  in.smu = true;
  CHECK(choose_reset_method(navi10, in) == ResetMethod::kMode1);
  in.platform_baco = true;
  CHECK(choose_reset_method(navi10, in) == ResetMethod::kBaco);   // no BACO feature in the back end: the platform decides
  in.baco_feature_exists = true;
  CHECK(choose_reset_method(navi10, in) == ResetMethod::kMode1);  // the feature exists but is off
  in.baco_feature_enabled = true;
  CHECK(choose_reset_method(navi10, in) == ResetMethod::kBaco);
  CHECK(choose_reset_method(chip_info(Chip::kCyanSkillfish), in) == ResetMethod::kPci);
  in.pci = false;
  CHECK(choose_reset_method(chip_info(Chip::kCyanSkillfish), in) == ResetMethod::kNone);
  CHECK(reset_status_name(ResetStatus::kTimeout) != nullptr);
}

void test_baco() {
  using M = fw::swsmu::Message;
  {
    Bench b;
    CHECK(b.ok);
    b.dev.bar.poke(kThmBaco, 0x5);
    b.dev.bar.poke((kScratch0 + 6) * 4, 0x1234);
    b.dev.bar.poke((kScratch0 + 7) * 4, 0x5678);
    AmdNavi1xReset reset(b.dev.gc, &b.pci, b.smu.get(), b.psp.get());
    const ResetReport r = reset.reset(ResetMethod::kBaco, false);
    CHECK(r.status == ResetStatus::kOk && r.method == ResetMethod::kBaco && r.smu == fw::SmuStatus::Ok);
    CHECK(msg(M::EnterBaco) == 0x18 && msg(M::ExitBaco) == 0x19);
    CHECK((b.firmware.sent == std::vector<FakeAmdNavi1xFirmware::Sent>{{0x18, 0}, {0x19, 0}}));
    CHECK(b.dev.bar.peek(kThmBaco) == 0x80000005u);   // bit 31 before entry, without RAS
    CHECK(b.dev.bar.peek((kScratch0 + 6) * 4) == 0 && b.dev.bar.peek((kScratch0 + 7) * 4) == 0);
    CHECK(b.dev.bar.writes_to(reg::nbio::kBifDoorbellIntCntl).empty());
    CHECK(b.dev.time.total_delay_us() >= fw::kBacoEnterDelayUs);
    CHECK(b.pci.bus_master && b.firmware.mode1_resets == 0);
  }
  {
    // RAS active: the doorbell interrupt is disabled around the reset, EnterBaco 1, no THM bit.
    Bench b;
    b.dev.bar.poke(reg::nbio::kBifDoorbellIntCntl, 0x3);
    AmdNavi1xReset reset(b.dev.gc, &b.pci, b.smu.get(), b.psp.get());
    CHECK(reset.reset(ResetMethod::kBaco, true).status == ResetStatus::kOk);
    CHECK(b.firmware.logged_in_order({"doorbell_int 0x1000003", "smu 0x18 0x1", "smu 0x19 0x0", "doorbell_int 0x3"}));
    CHECK(b.dev.bar.peek(kThmBaco) == 0 && b.dev.bar.peek(reg::nbio::kBifDoorbellIntCntl) == 0x3);
  }
  {
    // A failing EnterBaco: reported, nothing left disabled, no exit sent.
    Bench b;
    b.firmware.responses[0x18] = 0xFF;
    AmdNavi1xReset reset(b.dev.gc, &b.pci, b.smu.get(), b.psp.get());
    const ResetReport r = reset.reset(ResetMethod::kBaco, true);
    CHECK(r.status == ResetStatus::kSmuFailed && r.smu == fw::SmuStatus::Failed);
    CHECK((b.firmware.sent == std::vector<FakeAmdNavi1xFirmware::Sent>{{0x18, 1}}));
    CHECK(b.dev.bar.peek(reg::nbio::kBifDoorbellIntCntl) == 0);
  }
  {
    Bench b;
    AmdNavi1xReset reset(b.dev.gc, &b.pci, nullptr, b.psp.get());
    CHECK(reset.reset(ResetMethod::kBaco, false).status == ResetStatus::kNoMethod && b.dev.bar.writes().empty());
  }
}

void test_mode1() {
  {
    Bench b;
    CHECK(b.ok && !b.smu->has(fw::swsmu::Message::Mode1Reset));   // Navi1x.Smu.md lists no Mode1Reset: mode 1 is the PSP's
    AmdNavi1xReset reset(b.dev.gc, &b.pci, b.smu.get(), b.psp.get());
    const uint64_t start = b.dev.time.now_us();
    const ResetReport r = reset.reset(ResetMethod::kMode1, false);
    CHECK(r.status == ResetStatus::kOk && r.through_psp && r.psp == PspResult::kOk && b.firmware.mode1_resets == 1);
    CHECK(b.firmware.logged_in_order({"bus_master 0", "save", "psp 0x70000", "restore"}));
    CHECK(b.firmware.sent.empty());
    // 500 ms in the PSP, then the MEMSIZE poll until the chip is back 20 ms later.
    const uint64_t took = b.dev.time.now_us() - start;
    CHECK(took >= 520'000 && took < 530'000);
    CHECK(b.dev.bar.peek(reg::nbio::kRccDev0Epf0RccConfigMemsize) == kVramMib && !b.pci.bus_master);
  }
  {
    // The chip never comes back: 100 ms of polling after the PSP's wait.
    Bench b;
    b.firmware.stays_in_reset = true;
    AmdNavi1xReset reset(b.dev.gc, &b.pci, b.smu.get(), b.psp.get());
    const uint64_t start = b.dev.time.now_us();
    CHECK(reset.reset(ResetMethod::kMode1, false).status == ResetStatus::kTimeout);
    CHECK(b.dev.time.now_us() - start >= 500'000 + kMemsizeTimeoutUs);
    CHECK(!reset.wait_out_of_reset());
  }
  {
    // An sOS that is not ready: no MODE1_RST, the configuration restored.
    Bench b;
    b.firmware.psp_ready = false;
    AmdNavi1xReset reset(b.dev.gc, &b.pci, b.smu.get(), b.psp.get());
    const ResetReport r = reset.reset(ResetMethod::kMode1, false);
    CHECK(r.status == ResetStatus::kPspFailed && r.psp == PspResult::kTimeout && b.firmware.mode1_resets == 0);
    CHECK(b.firmware.logged_in_order({"bus_master 0", "save", "restore"}));
  }
  {
    // The configuration cannot be saved: bus mastering back on, nothing sent.
    Bench b;
    b.pci.save_ok = false;
    AmdNavi1xReset reset(b.dev.gc, &b.pci, b.smu.get(), b.psp.get());
    CHECK(reset.reset(ResetMethod::kMode1, false).status == ResetStatus::kConfigFailed);
    CHECK(b.pci.bus_master && b.firmware.mode1_resets == 0);
    CHECK((b.firmware.log == Log{"bus_master 0", "save", "bus_master 1"}));
  }
  {
    // ... or not restored after the reset.
    Bench b;
    b.pci.restore_ok = false;
    AmdNavi1xReset reset(b.dev.gc, &b.pci, b.smu.get(), b.psp.get());
    CHECK(reset.reset(ResetMethod::kMode1, false).status == ResetStatus::kConfigFailed && b.firmware.mode1_resets == 1);
  }
  {
    // Without a PCI function, or without the PSP (the SMU back end has no Mode1Reset).
    Bench b;
    AmdNavi1xReset no_pci(b.dev.gc, nullptr, b.smu.get(), b.psp.get());
    CHECK(no_pci.reset(ResetMethod::kMode1, false).status == ResetStatus::kNoMethod);
    AmdNavi1xReset no_psp(b.dev.gc, &b.pci, b.smu.get(), nullptr);
    CHECK(no_psp.reset(ResetMethod::kMode1, false).status == ResetStatus::kNoMethod);
    CHECK(b.firmware.log.empty() && b.firmware.mode1_resets == 0);
    // A PSP that refuses for another reason: reported as it is.
    struct Refusing final : IAmdNavi1xPspReset {
      PspResult mode1_reset() override { return PspResult::kNotSupported; }
    } refusing;
    AmdNavi1xReset with_refusing(b.dev.gc, &b.pci, b.smu.get(), &refusing);
    const ResetReport r = with_refusing.reset(ResetMethod::kMode1, false);
    CHECK(r.status == ResetStatus::kPspFailed && r.psp == PspResult::kNotSupported && b.firmware.mode1_resets == 0);
  }
}

void test_pci_reset() {
  {
    Bench b;
    b.pci.on_reset = [&b] {
      b.dev.bar.poke(reg::nbio::kRccDev0Epf0RccConfigMemsize, 0xFFFFFFFFu);
      b.dev.time.at(30, [&b] { b.dev.bar.poke(reg::nbio::kRccDev0Epf0RccConfigMemsize, kVramMib); });
    };
    AmdNavi1xReset reset(b.dev.gc, &b.pci, nullptr, nullptr);
    const ResetReport r = reset.reset(ResetMethod::kPci, false);
    CHECK(r.status == ResetStatus::kOk && r.method == ResetMethod::kPci);
    CHECK((b.firmware.log == Log{"bus_master 0", "save", "flr", "restore"}));
    CHECK(b.dev.time.total_delay_us() >= 30 && b.dev.time.total_delay_us() < 100);
  }
  {
    Bench b;
    b.pci.reset_ok = false;
    AmdNavi1xReset reset(b.dev.gc, &b.pci, nullptr, nullptr);
    CHECK(reset.reset(ResetMethod::kPci, false).status == ResetStatus::kPciResetFailed);
    CHECK((b.firmware.log == Log{"bus_master 0", "save", "flr", "restore"}));
  }
  {
    Bench b;
    b.pci.restore_ok = false;
    AmdNavi1xReset reset(b.dev.gc, &b.pci, nullptr, nullptr);
    CHECK(reset.reset(ResetMethod::kPci, false).status == ResetStatus::kConfigFailed);
    b.pci.restore_ok = true;
    b.pci.save_ok = false;
    CHECK(reset.reset(ResetMethod::kPci, false).status == ResetStatus::kConfigFailed && b.pci.bus_master);
    b.pci.save_ok = true;
    b.pci.on_reset = [&b] { b.dev.bar.poke(reg::nbio::kRccDev0Epf0RccConfigMemsize, 0xFFFFFFFFu); };
    CHECK(reset.reset(ResetMethod::kPci, false).status == ResetStatus::kTimeout);
  }
  {
    Bench b;
    AmdNavi1xReset reset(b.dev.gc, nullptr, nullptr, nullptr);
    CHECK(reset.reset(ResetMethod::kPci, false).status == ResetStatus::kNoMethod);
    CHECK(reset.reset(ResetMethod::kNone, false).status == ResetStatus::kNoMethod);
  }
}

}  // namespace

int main() {
  test_fw_device();
  test_smu_setup();
  test_detection_and_choice();
  test_baco();
  test_mode1();
  test_pci_reset();
  if (g_failed != 0) {
    printf("AmdNavi1xResetTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdNavi1xResetTest: all passed\n");
  return 0;
}
