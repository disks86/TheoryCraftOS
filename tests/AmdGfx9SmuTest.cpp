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

// Host test of the APU SMU messages (AmdGfx9ApuSmu, docs/Hardware/AMD/Vega.md 7.2 step 5.3, 13.1.2, 15.5): FirmwarePspSmu's chip
// names, the mailbox of each family (the Raven powerplay mailbox with the rv_ppsmc numbers, the Renoir swsmu mailbox with the renoir
// map) at the MP1 segment of 4.2, the MMHUB power-gating request (Raven and Raven2 only), the SDMA power requests, a refusing and a
// silent SMU, and the GFXOFF control: the count that starts at one, nesting, the exit poll of PWR_MISC_CNTL_STATUS /
// SMUIO_GFX_MISC_CNTL, GetSmuVersion on both families (the answer read back from the argument register), a board of the 15.5 quirk table, the RLC rule, an unbalanced allow, a GFXOFF that is not left, and four threads
// pairing disallow / allow while the SMU sees strictly alternating messages.
//
// The SMU model answers on the mailbox's message register: it records the message with its argument, sets the response register (1,
// or the failure code the test chose, or nothing for a silent SMU) and moves the GFXOFF status register (0 after "enable GFXOFF", 2
// after "disable GFXOFF" unless the test keeps the graphics core in GFXOFF).
#include <stdio.h>
#include <mutex>
#include <thread>
#include <vector>
#include "FakeAmdGfx9Gpu.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Vega/AmdGfx9FwDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Vega/AmdGfx9Smu.hpp"

using namespace hardware;
using namespace hardware::amd_gfx9;
using amdgfx9test::FakeAmdGfx9Gpu;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

constexpr uint32_t kMp1 = 0x16000;      // 4.2: MP1 segment 0 on every GFX9 chip
constexpr uint32_t kMessage = 0x282;    // MP1 C2PMSG_66
constexpr uint32_t kResponse = 0x29A;   // C2PMSG_90
constexpr uint32_t kArgument = 0x292;   // C2PMSG_82
constexpr uint64_t kRavenPwrStatus = 4 * (0x16A00 + 0x183);    // PWR_MISC_CNTL_STATUS (Raven PWR segment 0)
constexpr uint64_t kRenoirSmuioStatus = 4 * (0x16800 + 0xC8);  // SMUIO_GFX_MISC_CNTL (Renoir SMUIO segment 0)

struct Sent {
  uint32_t message;
  uint32_t argument;
};

class SmuModel {
 public:
  SmuModel(drivertest::RegisterModel& bar, uint64_t status_register, bool swsmu)
      : bar_(bar), status_(status_register), swsmu_(swsmu) {
    bar_.define(byte(kResponse)).reset_value(1);   // idle: the last message was answered
    bar_.define(status_).reset_value(2u << 1);     // graphics on
    bar_.define(byte(kMessage)).on_write([this](uint64_t v) {
      uint32_t answer, version;
      bool silent, stay_off;
      {
        std::lock_guard<std::mutex> guard(mutex_);
        sent_.push_back({static_cast<uint32_t>(v), static_cast<uint32_t>(bar_.peek(byte(kArgument)))});
        answer = answer_;
        silent = silent_;
        stay_off = stay_in_gfxoff_;
        version = version_;
      }
      if (silent) return;
      if (answer == 1 && v == kRvMsgGetSmuVersion) bar_.poke(byte(kArgument), version);   // 0x02 in both maps
      bar_.poke(byte(kResponse), answer);
      if (answer != 1) return;
      if (v == kRvMsgEnableGfxOff) bar_.poke(status_, 0);
      if (v == kRvMsgDisableGfxOff && !stay_off) bar_.poke(status_, 2u << 1);
    });
  }
  static constexpr uint64_t byte(uint32_t offset) { return 4 * uint64_t{kMp1 + offset}; }

  std::vector<Sent> sent() {
    std::lock_guard<std::mutex> guard(mutex_);
    return sent_;
  }
  void clear() {
    std::lock_guard<std::mutex> guard(mutex_);
    sent_.clear();
  }
  void answer(uint32_t a) {
    std::lock_guard<std::mutex> guard(mutex_);
    answer_ = a;
  }
  void silent(bool s) {
    std::lock_guard<std::mutex> guard(mutex_);
    silent_ = s;
  }
  void version(uint32_t v) {
    std::lock_guard<std::mutex> guard(mutex_);
    version_ = v;
  }
  void stay_in_gfxoff(bool s) {
    std::lock_guard<std::mutex> guard(mutex_);
    stay_in_gfxoff_ = s;
  }

 private:
  drivertest::RegisterModel& bar_;
  uint64_t status_;
  bool swsmu_;
  std::mutex mutex_;
  std::vector<Sent> sent_;
  uint32_t answer_ = 1;
  bool silent_ = false;
  bool stay_in_gfxoff_ = false;
  uint32_t version_ = 0;
};

Identity identity_of(Chip chip, uint16_t device = 0x15DD, uint16_t sub_vendor = 0x1002, uint16_t sub_device = 0x1234,
                     uint8_t revision = 0xC4) {
  Identity id;
  id.chip = chip;
  id.device = device;
  id.subsystem_vendor = sub_vendor;
  id.subsystem_device = sub_device;
  id.pci_revision = revision;
  return id;
}

bool renoir_family(Chip chip) { return chip == Chip::kRenoir || chip == Chip::kGreenSardine; }

struct Rig {
  explicit Rig(const Identity& id)
      : mmio(gpu.bar, time),
        gc(mmio, id.chip, bases(id.chip)),
        fw(mmio, id.chip, bases(id.chip), 0),
        model(gpu.bar, renoir_family(id.chip) ? kRenoirSmuioStatus : kRavenPwrStatus, renoir_family(id.chip)),
        smu(fw, time, gc, id, 100) {}
  explicit Rig(Chip chip) : Rig(identity_of(chip)) {}
  FakeAmdGfx9Gpu gpu;
  drivertest::FakeDriverTime time;
  amd_core::AmdCoreMmio mmio;
  AmdGfx9Gc gc;
  AmdGfx9FwDevice fw;
  SmuModel model;
  AmdGfx9ApuSmu smu;
};

void test_names() {
  CHECK(fw_chip(Chip::kVega10) == amd_fw::Chip::Vega10);
  CHECK(fw_chip(Chip::kVega12) == amd_fw::Chip::Vega12);
  CHECK(fw_chip(Chip::kVega20) == amd_fw::Chip::Vega20);
  CHECK(fw_chip(Chip::kRaven) == amd_fw::Chip::Raven);
  CHECK(fw_chip(Chip::kPicasso) == amd_fw::Chip::Picasso);
  CHECK(fw_chip(Chip::kRaven2) == amd_fw::Chip::Raven2);
  CHECK(fw_chip(Chip::kRenoir) == amd_fw::Chip::Renoir);
  CHECK(fw_chip(Chip::kGreenSardine) == amd_fw::Chip::GreenSardine);
  CHECK(fw_chip(Chip::kArcturus) == amd_fw::Chip::Arcturus);
  CHECK(fw_chip(Chip::kAldebaran) == amd_fw::Chip::Other);
  for (uint32_t c = 0; c < kChipCount; ++c) {
    const Chip chip = static_cast<Chip>(c);
    const bool apu = chip == Chip::kRaven || chip == Chip::kPicasso || chip == Chip::kRaven2 || renoir_family(chip);
    CHECK(AmdGfx9ApuSmu::supported(chip) == apu);
    CHECK(chip_info(chip).apu == apu);
  }
  for (uint32_t s = 0; s <= static_cast<uint32_t>(ApuSmuStatus::kUnbalanced); ++s) {
    CHECK(apu_smu_status_name(static_cast<ApuSmuStatus>(s))[0] != 'u');   // every status named
  }
}

void test_discrete() {
  Rig rig(Chip::kVega10);
  CHECK(rig.smu.init() == ApuSmuStatus::kNotApu);
  CHECK(!rig.smu.ready());
  CHECK(rig.smu.power_gate_mmhub() == ApuSmuStatus::kNotApu);
  CHECK(rig.smu.sdma_power(true) == ApuSmuStatus::kNotApu);
  CHECK(!rig.smu.power_up_sdma());
  CHECK(!rig.smu.gfxoff_permitted());
  CHECK(rig.model.sent().empty());
  CHECK_EQ(rig.gpu.bar.write_count(), 0);
}

void test_raven_messages() {
  Rig rig(Chip::kRaven);
  CHECK(rig.smu.power_gate_mmhub() == ApuSmuStatus::kNoMailbox);   // before init
  CHECK(rig.smu.init() == ApuSmuStatus::kOk);
  CHECK(rig.smu.ready());
  CHECK(rig.smu.init() == ApuSmuStatus::kOk);   // again: harmless
  CHECK(rig.model.sent().empty());               // init sends nothing
  rig.smu.set_gfxoff_permitted(true);
  CHECK(rig.smu.last_error() == ApuSmuStatus::kNoMailbox);   // the call before init was recorded
  CHECK(rig.smu.power_gate_mmhub() == ApuSmuStatus::kOk);
  CHECK(rig.smu.power_up_sdma());
  rig.smu.power_down_sdma();
  const std::vector<Sent> sent = rig.model.sent();
  CHECK(sent.size() == 3);
  CHECK_EQ(sent[0].message, 0x35);   // PowerGateMmHub
  CHECK_EQ(sent[0].argument, 0);
  CHECK_EQ(sent[1].message, 0x0E);   // PowerUpSdma
  CHECK_EQ(sent[2].message, 0x0D);   // PowerDownSdma
  CHECK_EQ(rig.gpu.bar.peek(SmuModel::byte(kResponse)), 1);
  CHECK(rig.smu.smu_status() == amd_fw::SmuStatus::Ok);
  CHECK_EQ(rig.smu.failures(), 1);
  // A refusing SMU: the powerplay mailbox fails on any answer but 1.
  rig.model.answer(0xFF);
  CHECK(!rig.smu.power_up_sdma());
  CHECK(rig.smu.last_error() == ApuSmuStatus::kSmuFailed);
  CHECK(rig.smu.smu_status() != amd_fw::SmuStatus::Ok);
  CHECK_EQ(rig.smu.failures(), 2);
  // A silent SMU: the mailbox times out (the response stays as the driver cleared it).
  rig.model.answer(1);
  rig.gpu.bar.poke(SmuModel::byte(kResponse), 1);
  rig.model.silent(true);
  CHECK(rig.smu.power_gate_mmhub() == ApuSmuStatus::kSmuFailed);
  CHECK(rig.smu.smu_status() == amd_fw::SmuStatus::Timeout);
  CHECK_EQ(rig.gpu.bar.peek(SmuModel::byte(kResponse)), 0);
}

// FirmwarePspSmu.md 6.7 / 7.6 step 4: GetSmuVersion (0x02) on the Raven powerplay and the Renoir swsmu mailbox.
void test_smu_version() {
  for (Chip chip : {Chip::kRaven, Chip::kPicasso, Chip::kRaven2, Chip::kRenoir, Chip::kGreenSardine}) {
    Rig rig(chip);
    uint32_t raw = 0x12345678;
    CHECK(rig.smu.read_smu_version(&raw) == ApuSmuStatus::kNoMailbox);   // before init: nothing sent, nothing written
    CHECK_EQ(raw, 0x12345678);
    CHECK(rig.smu.init() == ApuSmuStatus::kOk);
    rig.model.version(0x041E2B00);
    CHECK(rig.smu.read_smu_version(&raw) == ApuSmuStatus::kOk);
    CHECK_EQ(raw, 0x041E2B00);
    std::vector<Sent> sent = rig.model.sent();
    CHECK(sent.size() == 1 && sent[0].message == 0x02 && sent[0].argument == 0);
    // Refused: kSmuFailed, the value untouched.
    rig.model.answer(0xFF);
    raw = 7;
    CHECK(rig.smu.read_smu_version(&raw) == ApuSmuStatus::kSmuFailed);
    CHECK_EQ(raw, 7);
    CHECK(rig.smu.last_error() == ApuSmuStatus::kSmuFailed);
    // Silent: the mailbox gives up; still nothing written.
    rig.model.answer(1);
    rig.model.silent(true);
    CHECK(rig.smu.read_smu_version(&raw) == ApuSmuStatus::kSmuFailed);
    CHECK_EQ(raw, 7);
  }
  Rig rig(Chip::kVega10);
  uint32_t raw = 3;
  CHECK(rig.smu.read_smu_version(&raw) == ApuSmuStatus::kNotApu);
  CHECK_EQ(raw, 3);
  CHECK(rig.model.sent().empty());
}

void test_raven2_picasso() {
  Rig raven2(Chip::kRaven2);
  CHECK(raven2.smu.init() == ApuSmuStatus::kOk);
  CHECK(raven2.smu.power_gate_mmhub() == ApuSmuStatus::kOk);
  CHECK(raven2.model.sent().size() == 1 && raven2.model.sent()[0].message == 0x35);
  // 7.2 step 5.3: MMHUB power gating is disabled on Picasso; nothing is sent.
  Rig picasso(identity_of(Chip::kPicasso, 0x15D8));
  CHECK(picasso.smu.init() == ApuSmuStatus::kOk);
  CHECK(picasso.smu.power_gate_mmhub() == ApuSmuStatus::kNotSupported);
  CHECK(picasso.model.sent().empty());
  CHECK(picasso.smu.power_up_sdma());
  CHECK(picasso.model.sent().size() == 1 && picasso.model.sent()[0].message == 0x0E);
}

void test_renoir_messages() {
  for (Chip chip : {Chip::kRenoir, Chip::kGreenSardine}) {
    Rig rig(identity_of(chip, chip == Chip::kRenoir ? 0x1636 : 0x1638));
    CHECK(rig.smu.init() == ApuSmuStatus::kOk);
    CHECK(rig.smu.power_gate_mmhub() == ApuSmuStatus::kNotSupported);
    CHECK(rig.model.sent().empty());
    CHECK(rig.smu.power_up_sdma());
    rig.smu.power_down_sdma();
    std::vector<Sent> sent = rig.model.sent();
    CHECK(sent.size() == 2);
    CHECK_EQ(sent[0].message, 0x0E);   // renoir_ppt: PowerUpSdma
    CHECK_EQ(sent[1].message, 0x0D);   // PowerDownSdma
    // GFXOFF through the swsmu numbers (AllowGfxOff = EnableGfxOff 0x7, DisallowGfxOff = DisableGfxOff 0x8).
    rig.model.clear();
    rig.smu.allow_gfxoff();
    CHECK(rig.smu.gfxoff_allowed());
    rig.smu.disallow_gfxoff();
    CHECK(!rig.smu.gfxoff_allowed());
    sent = rig.model.sent();
    CHECK(sent.size() == 2 && sent[0].message == 0x7 && sent[1].message == 0x8);
    CHECK(rig.smu.last_error() == ApuSmuStatus::kNotSupported);   // the MMHUB request above; nothing failed since
    CHECK_EQ(rig.smu.failures(), 1);
    // The swsmu "not supported" answer (0xFE).
    rig.model.answer(0xFE);
    CHECK(!rig.smu.power_up_sdma());
    CHECK(rig.smu.smu_status() == amd_fw::SmuStatus::NotSupported);
    // A GFXOFF that is not left within 500 ms.
    rig.model.answer(1);
    rig.smu.allow_gfxoff();
    rig.model.stay_in_gfxoff(true);
    const uint64_t before = rig.time.now_us();
    rig.smu.disallow_gfxoff();
    CHECK(rig.smu.last_error() == ApuSmuStatus::kGfxoffNotLeft);
    CHECK(rig.time.now_us() - before >= 500'000);
    CHECK(!rig.smu.gfxoff_allowed());
  }
}

// 13.2 / VideoCodecs.md 4.4: the video blocks' SMU power (argument 0). Raven family: rv_ppsmc PowerUpVcn 0x0C / PowerDownVcn 0x0B, and
// no JPEG message (JPEG 1.0 is powered with VCN 1.0); Renoir family: the renoir_ppt map, PowerUpVcn 0xC, PowerDownVcn 0xB,
// PowerUpJpeg 0x3C, PowerDownJpeg 0x3B.
void test_video_power() {
  for (Chip chip : {Chip::kRaven, Chip::kPicasso, Chip::kRaven2}) {
    Rig rig(chip);
    CHECK(rig.smu.vcn_power(true) == ApuSmuStatus::kNoMailbox);   // before init: nothing sent
    CHECK(rig.model.sent().empty());
    CHECK(rig.smu.init() == ApuSmuStatus::kOk);
    rig.gpu.bar.poke(SmuModel::byte(kArgument), 0x55);           // a stale argument is overwritten with 0
    CHECK(rig.smu.vcn_power(true) == ApuSmuStatus::kOk);
    CHECK(rig.smu.vcn_power(false) == ApuSmuStatus::kOk);
    std::vector<Sent> sent = rig.model.sent();
    CHECK(sent.size() == 2);
    CHECK(sent.size() == 2 && sent[0].message == 0x0C && sent[0].argument == 0);
    CHECK(sent.size() == 2 && sent[1].message == 0x0B && sent[1].argument == 0);
    CHECK(rig.smu.jpeg_power(true) == ApuSmuStatus::kNotSupported);
    CHECK(rig.model.sent().size() == 2);
    rig.model.answer(0xFF);
    CHECK(rig.smu.vcn_power(true) == ApuSmuStatus::kSmuFailed);
    CHECK(rig.smu.last_error() == ApuSmuStatus::kSmuFailed);
  }
  for (Chip chip : {Chip::kRenoir, Chip::kGreenSardine}) {
    Rig rig(identity_of(chip, chip == Chip::kRenoir ? 0x1636 : 0x1638));
    CHECK(rig.smu.init() == ApuSmuStatus::kOk);
    CHECK(rig.smu.vcn_power(true) == ApuSmuStatus::kOk);
    CHECK(rig.smu.jpeg_power(true) == ApuSmuStatus::kOk);
    CHECK(rig.smu.jpeg_power(false) == ApuSmuStatus::kOk);
    CHECK(rig.smu.vcn_power(false) == ApuSmuStatus::kOk);
    const std::vector<Sent> sent = rig.model.sent();
    CHECK(sent.size() == 4);
    if (sent.size() == 4) {
      CHECK_EQ(sent[0].message, 0xC);
      CHECK_EQ(sent[1].message, 0x3C);
      CHECK_EQ(sent[2].message, 0x3B);
      CHECK_EQ(sent[3].message, 0xB);
      for (const Sent& s : sent) CHECK_EQ(s.argument, 0);
    }
  }
  Rig vega(Chip::kVega10);
  CHECK(vega.smu.vcn_power(true) == ApuSmuStatus::kNotApu);
  CHECK(vega.model.sent().empty());
}

void test_gfxoff_raven() {
  Rig rig(Chip::kRaven);
  CHECK(rig.smu.init() == ApuSmuStatus::kOk);
  CHECK(rig.smu.gfxoff_permitted());
  CHECK_EQ(rig.smu.gfxoff_disallow_count(), 1);   // as after power-on: not allowed
  CHECK(!rig.smu.gfxoff_allowed());
  // A disallow while GFXOFF was never allowed sends nothing.
  rig.smu.disallow_gfxoff();
  CHECK_EQ(rig.smu.gfxoff_disallow_count(), 2);
  CHECK(rig.model.sent().empty());
  rig.smu.allow_gfxoff();
  CHECK(rig.model.sent().empty());   // still disallowed once
  rig.smu.allow_gfxoff();            // the count reaches 0: enable
  CHECK(rig.smu.gfxoff_allowed());
  CHECK_EQ(rig.gpu.bar.peek(kRavenPwrStatus), 0);   // the model went into GFXOFF
  std::vector<Sent> sent = rig.model.sent();
  CHECK(sent.size() == 1 && sent[0].message == 0x7);
  // Nested disallows: one message, and the first returns with the graphics core on.
  rig.smu.disallow_gfxoff();
  CHECK_EQ(rig.gpu.bar.peek(kRavenPwrStatus) >> 1 & 3, 2);
  rig.smu.disallow_gfxoff();
  rig.smu.allow_gfxoff();
  sent = rig.model.sent();
  CHECK(sent.size() == 2 && sent[1].message == 0x8);
  rig.smu.allow_gfxoff();
  sent = rig.model.sent();
  CHECK(sent.size() == 3 && sent[2].message == 0x7);
  CHECK(rig.smu.last_error() == ApuSmuStatus::kOk);
  // An allow without a disallow is refused and counted; nothing is sent and the count does not wrap.
  rig.smu.allow_gfxoff();
  CHECK(rig.smu.last_error() == ApuSmuStatus::kUnbalanced);
  CHECK_EQ(rig.smu.gfxoff_disallow_count(), 0);
  CHECK(rig.model.sent().size() == 3);
  // The SMU refuses "disable GFXOFF": GFXOFF may still be on, so it stays marked allowed; the count still pairs.
  rig.model.answer(0xFF);
  rig.smu.disallow_gfxoff();
  CHECK(rig.smu.last_error() == ApuSmuStatus::kSmuFailed);
  CHECK(rig.smu.gfxoff_allowed());
  CHECK_EQ(rig.smu.gfxoff_disallow_count(), 1);
  rig.model.answer(1);
  rig.smu.allow_gfxoff();   // count 0 again; already allowed: nothing sent
  CHECK(rig.model.sent().size() == 4);
  // Raven's poll stops after the 1 s limit of decision D5.
  rig.model.stay_in_gfxoff(true);
  const uint64_t before = rig.time.now_us();
  rig.smu.disallow_gfxoff();
  CHECK(rig.smu.last_error() == ApuSmuStatus::kGfxoffNotLeft);
  CHECK(rig.time.now_us() - before >= 1'000'000);
  CHECK(!rig.smu.gfxoff_allowed());
  // The RLC rule of 8.3 lowers the permission: the next allow sends nothing.
  rig.model.stay_in_gfxoff(false);
  rig.smu.set_gfxoff_permitted(false);
  rig.model.clear();
  rig.smu.allow_gfxoff();
  CHECK(rig.model.sent().empty());
  CHECK(!rig.smu.gfxoff_allowed());
}

void test_gfxoff_quirk_board() {
  // 15.5: 1002:15D8 17AA:318F (any revision) always has GFXOFF off.
  Rig rig(identity_of(Chip::kPicasso, 0x15D8, 0x17AA, 0x318F, 0xC1));
  CHECK(rig.smu.init() == ApuSmuStatus::kOk);
  CHECK(!rig.smu.gfxoff_permitted());
  rig.smu.set_gfxoff_permitted(true);   // the RLC cannot raise what the board forbids
  CHECK(!rig.smu.gfxoff_permitted());
  rig.smu.allow_gfxoff();
  rig.smu.disallow_gfxoff();
  rig.smu.allow_gfxoff();
  CHECK(rig.model.sent().empty());
  CHECK(!rig.smu.gfxoff_allowed());
}

void test_gfxoff_threads() {
  Rig rig(Chip::kRaven);
  CHECK(rig.smu.init() == ApuSmuStatus::kOk);
  rig.smu.allow_gfxoff();   // count 0, GFXOFF allowed
  std::mutex seen_mutex;
  uint32_t on_while_held = 0, off_while_held = 0;
  std::vector<std::thread> threads;
  for (int t = 0; t < 4; ++t) {
    threads.emplace_back([&] {
      for (int i = 0; i < 200; ++i) {
        rig.smu.disallow_gfxoff();
        // Every disallow returns with the graphics core out of GFXOFF.
        const bool on = (rig.gpu.bar.peek(kRavenPwrStatus) >> 1 & 3) == 2;
        {
          std::lock_guard<std::mutex> guard(seen_mutex);
          on ? ++on_while_held : ++off_while_held;
        }
        rig.smu.allow_gfxoff();
      }
    });
  }
  for (std::thread& t : threads) t.join();
  CHECK_EQ(off_while_held, 0);
  CHECK_EQ(on_while_held, 800);
  CHECK_EQ(rig.smu.gfxoff_disallow_count(), 0);
  CHECK(rig.smu.gfxoff_allowed());
  CHECK(rig.smu.last_error() == ApuSmuStatus::kOk);
  // The SMU saw enable / disable strictly alternating, starting and ending with an enable.
  const std::vector<Sent> sent = rig.model.sent();
  CHECK(!sent.empty() && sent.size() % 2 == 1);
  for (size_t i = 0; i < sent.size(); ++i) CHECK_EQ(sent[i].message, i % 2 == 0 ? 0x7u : 0x8u);
}

}  // namespace

// 15.6 / FirmwarePspSmu.md 15.9: mode 2 is DeviceDriverReset (rv_ppsmc 0x1E) on the Raven family and GfxDeviceDriverReset (renoir map
// 0x1E) on the Renoir family, both with argument 2; refused and silent SMUs; nothing on a discrete chip.
void test_mode2() {
  for (Chip chip : {Chip::kRaven, Chip::kPicasso, Chip::kRaven2, Chip::kRenoir, Chip::kGreenSardine}) {
    Rig rig(chip);
    CHECK(rig.smu.mode2_reset() == ApuSmuStatus::kNoMailbox);
    CHECK(rig.model.sent().empty());
    CHECK(rig.smu.init() == ApuSmuStatus::kOk);
    CHECK(rig.smu.mode2_reset() == ApuSmuStatus::kOk);
    std::vector<Sent> sent = rig.model.sent();
    CHECK(sent.size() == 1 && sent[0].message == 0x1E && sent[0].argument == 2);
    rig.model.answer(0xFF);
    CHECK(rig.smu.mode2_reset() == ApuSmuStatus::kSmuFailed);
    rig.model.answer(1);
    rig.gpu.bar.poke(SmuModel::byte(kResponse), 1);
    rig.model.silent(true);
    CHECK(rig.smu.mode2_reset() == ApuSmuStatus::kSmuFailed);
    CHECK(rig.smu.smu_status() == amd_fw::SmuStatus::Timeout);
    // The GFXOFF state is not changed by the message.
    CHECK(!rig.smu.gfxoff_allowed());
  }
  Rig discrete(Chip::kArcturus);
  CHECK(discrete.smu.init() == ApuSmuStatus::kNotApu);
  CHECK(discrete.smu.mode2_reset() == ApuSmuStatus::kNotApu);
  CHECK(discrete.model.sent().empty());
}

// FirmwarePspSmu.md 7.2 step 10: PrepareMp1ForUnload to the running PMFW of the discrete RAS chips: Vega 20 on the powerplay mailbox
// (vega20_ppsmc 0x40), Arcturus on the swsmu mailbox (arcturus map 0x2C), both without an argument; refused, silent, and the chips
// without the message.
void test_prepare_mp1_for_unload() {
  struct Case {
    Chip chip;
    uint32_t message;
  };
  for (const Case c : {Case{Chip::kVega20, 0x40}, Case{Chip::kArcturus, 0x2C}}) {
    Rig rig(c.chip);
    AmdGfx9DgpuSmu dgpu(rig.fw, rig.time, c.chip, 100);
    CHECK(AmdGfx9DgpuSmu::supported(c.chip));
    CHECK(dgpu.prepare_mp1_for_unload() == ApuSmuStatus::kNoMailbox);   // before init
    CHECK(dgpu.init() == ApuSmuStatus::kOk);
    CHECK(dgpu.ready());
    CHECK(rig.model.sent().empty());   // init sends nothing
    rig.gpu.bar.poke(SmuModel::byte(kArgument), 0x5A5A5A5Au);
    CHECK(dgpu.prepare_mp1_for_unload() == ApuSmuStatus::kOk);
    std::vector<Sent> sent = rig.model.sent();
    CHECK(sent.size() == 1 && sent[0].message == c.message && sent[0].argument == 0);
    CHECK(dgpu.smu_status() == amd_fw::SmuStatus::Ok);
    rig.model.answer(0xFF);   // refused
    CHECK(dgpu.prepare_mp1_for_unload() == ApuSmuStatus::kSmuFailed);
    CHECK(dgpu.smu_status() != amd_fw::SmuStatus::Ok);
    rig.model.answer(1);
    rig.gpu.bar.poke(SmuModel::byte(kResponse), 1);
    rig.model.silent(true);
    CHECK(dgpu.prepare_mp1_for_unload() == ApuSmuStatus::kSmuFailed);
    CHECK(dgpu.smu_status() == amd_fw::SmuStatus::Timeout);
  }
  for (Chip chip : {Chip::kVega10, Chip::kVega12, Chip::kRaven, Chip::kRenoir, Chip::kAldebaran}) {
    Rig rig(chip);
    AmdGfx9DgpuSmu dgpu(rig.fw, rig.time, chip, 100);
    CHECK(!AmdGfx9DgpuSmu::supported(chip));
    CHECK(dgpu.init() == ApuSmuStatus::kNotSupported);
    CHECK(dgpu.prepare_mp1_for_unload() == ApuSmuStatus::kNotSupported);
    CHECK(rig.model.sent().empty());
  }
}

int main() {
  setvbuf(stdout, nullptr, _IONBF, 0);
  test_prepare_mp1_for_unload();
  test_mode2();
  test_names();
  test_discrete();
  test_raven_messages();
  test_raven2_picasso();
  test_smu_version();
  test_renoir_messages();
  test_video_power();
  test_gfxoff_raven();
  test_gfxoff_quirk_board();
  test_gfxoff_threads();
  if (g_failed) {
    printf("AmdGfx9SmuTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdGfx9SmuTest: all passed\n");
  return 0;
}
