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

// Host test of the Cloud AI 100 device object and its registration (docs/Hardware/Qualcomm/CloudAi100.md 4.1, 4.2, 7.1-7.10, 14.2, 15.3, 15.5,
// 15.6) against the whole board (tests/FakeQcomAicBoard.hpp): the boot from PBL through the SBL image, Sahara and the EE events to ONLINE, the
// channels each stage starts and resets, the card left in SBL, EDL, a warm start in AMSS, missing firmware, wrong BARs, the control version
// check, boot time-outs, SYS_ERR in AMSS (teardown and re-boot) and in RDDM (nothing done, reset() recovers), a SoC reset requested by a RAS
// uncorrectable error, a dead link, suspend refused and done, resume, the PCI reset paths, MSI with a message address and the polled
// fallback, allocation failure at every index of start(), the unit through the registry and a DriverHost, and its INeuralProcessingUnit
// adapter (the card's NSPs and DDR from STATUS, every operation passed to the fallback, refused without one). Single-threaded
// (tests/KernelStubs.cpp): the device's work routine runs from poll().
#include <stdio.h>
#include <string.h>
#include <algorithm>
#include <memory>
#include <string>
#include <vector>
#include "FakeQcomAicBoard.hpp"
#include "FakeQcomAicNnc.hpp"
#include "Hardware/NeuralProcessingUnit/Qualcomm/CloudAi100/QcomAicDevice.hpp"
#include "Hardware/NeuralProcessingUnit/Qualcomm/CloudAi100/QcomAicNnc.hpp"
#include "Hardware/NeuralProcessingUnit/Qualcomm/CloudAi100/QcomAicNpu.hpp"

namespace hardware::qcom_aic {
void register_qcom_aic(driver::DriverRegistry& registry);
}

using namespace hardware::qcom_aic;
namespace driver = hardware::driver;
using drivertest::QcomAicBoard;
using Bytes = std::vector<uint8_t>;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint32_t kStart = 18, kReset = 16;

struct FixedAddress final : IQcomAicMessageAddress {
  bool give = true;
  uint32_t asked = 0;
  bool message_address(uint32_t, uint64_t* address) override {
    ++asked;
    *address = 0xfee00000ull;
    return give;
  }
};

struct Rig {
  QcomAicBoard board;
  QcomAicDevice::Options options;
  std::unique_ptr<QcomAicDevice> device;

  explicit Rig(uint16_t device_id = 0xa100) : board(device_id) { options.service_thread = false; }
  QcomAicDevice& make() {
    device = std::make_unique<QcomAicDevice>(board.services(), board.pci.info, options);
    return *device;
  }
  bool start() { return make().start(); }
  bool function_off() const { return (board.pci.command() & 6u) == 0 && board.ownership.claims == board.ownership.releases; }
};

std::string text(const char* s) { return s ? std::string(s) : std::string(); }

// A client with an activated DBC (the QSM model assigns the lowest free one).
bool activate(Rig& r, uint32_t* handle, uint32_t* dbc_id) {
  QcomAicManage& manage = *r.device->manage();
  if (manage.open_client(control::kNoPartition, handle) != ManageStatus::Ok) return false;
  const ManageTransaction t = ManageTransaction::activate(16);
  ByteBuffer response(r.board.arena);
  uint32_t count = 0;
  if (manage.manage(*handle, ArrayView<const ManageTransaction>(&t, 1), response, &count) != ManageStatus::Ok) return false;
  for (uint32_t i = 0; i < 16; ++i)
    if (r.device->data_path()->owned_by(i, *handle)) {
      *dbc_id = i;
      return true;
    }
  return false;
}

// Polls until the device is ONLINE again (or `rounds` passes).
bool poll_until_online(QcomAicDevice& device, int rounds = 50) {
  for (int i = 0; i < rounds && !device.online(); ++i) device.poll();
  return device.online();
}

// ------------------------------------------------------------------------------------------------------------------------------------ boot

void test_boot_to_online() {
  Rig r;
  CHECK(r.start());
  QcomAicDevice& d = *r.device;
  CHECK(d.online() && text(d.status()) == "running" && d.phase() == QcomAicDevice::Phase::Online);
  CHECK(d.counters().boots == 1 && d.counters().service_failures == 0 && !d.interrupt_attached());
  // 7.1 step 2: decoding and bus mastering on, the DMA claimed.
  CHECK((r.board.pci.command() & 6u) == 6u && r.board.ownership.claims == 1 && r.board.ownership.releases == 0);
  // 7.4: the SBL image over BHI, as read from the firmware directory.
  CHECK(r.board.mhi.images.size() == 1 && r.board.mhi.images[0] == r.board.sbl);
  // 7.7: every READ_DATA served, both images ended with DONE.
  CHECK(r.board.sahara->idle() && r.board.sahara->answers.size() >= 2 && r.board.sahara->answers.back().cmd == drivertest::FakeQcomAicSahara::Done);
  // 7.6: the SBL channels started then reset at AMSS, the AMSS protocols started, the channels without a protocol never.
  for (uint32_t ch : {2u, 3u, 12u, 13u, 20u, 21u}) CHECK(r.board.commands(kStart, ch) == 1 && r.board.commands(kReset, ch) == 1);
  for (uint32_t ch : {6u, 7u, 10u, 11u, 14u, 15u, 22u, 23u}) CHECK(r.board.commands(kStart, ch) == 1 && r.board.commands(kReset, ch) == 0);
  for (uint32_t ch : {0u, 1u, 4u, 5u, 8u, 9u, 16u, 17u, 18u, 19u, 24u, 25u}) CHECK(r.board.commands(kStart, ch) == 0);
  // 7.8: the bring-up STATUS went first on the control channel; the data path is open.
  CHECK(!r.board.control->requests.empty() && d.control()->state() == DeviceState::Online && d.data_path()->online());
  CHECK(d.serial_number() == r.board.mhi.regs.peek(drivertest::FakeQcomAicMhi::kBhiOff + drivertest::FakeQcomAicMhi::kBhiSerial));   // 7.4 step 1
  CHECK(r.board.clean(__LINE__));
  // A client works through MANAGE: a DBC is activated.
  uint32_t h = 0, dbc_id = 99;
  CHECK(activate(r, &h, &dbc_id) && dbc_id == 0 && d.data_path()->state(0) == DbcState::Assigned);
  // stop(): MHI powered down, everything freed, the function let go.
  d.stop();
  CHECK(d.phase() == QcomAicDevice::Phase::Stopped && d.mhi() == nullptr && r.function_off());
  CHECK(r.board.arena.live_device_allocations() == 0);
  CHECK(r.board.mhi.mhi_resets >= 1);
  r.device.reset();
  CHECK(r.board.arena.live_heap_allocations() == 0);
}

void test_aic200_bhie() {
  Rig r(0xa110);
  r.board.script = {QcomAicBoard::read(5, 0, 70000), QcomAicBoard::end(5, 0)};
  r.board.sahara->images[5] = r.board.fw1;
  r.board.sahara->streaming = true;
  CHECK(r.start());
  CHECK(r.device->online() && r.board.mhi.images.size() == 1 && r.board.mhi.images[0] == r.board.sbl);
  // AIC200 has no boot timesync channel (8.1).
  CHECK(r.board.commands(kStart, 20) == 0 && r.board.commands(kStart, 2) == 1);
  CHECK(r.board.clean(__LINE__));
}

void test_boot_failures() {
  {  // no firmware yet (the x86-64 host offers the function again after the mount): nothing left behind.
    Rig r;
    r.board.give_firmware = false;
    CHECK(!r.start());
    CHECK(text(r.device->status()) == "no firmware: qcom/aic100/sbl.bin" && r.device->phase() == QcomAicDevice::Phase::Failed);
    CHECK(r.function_off() && r.board.ownership.claims == 1 && r.board.arena.live_device_allocations() == 0 && r.device->mhi() == nullptr);
  }
  {  // the firmware directory lacks the image
    Rig r;
    r.board.sbl.clear();   // an empty file: the load refuses it before the card sees anything
    CHECK(!r.start() && text(r.device->status()) == "PBL: the SBL image is empty or too large" && r.function_off() && r.board.mhi.images.empty());
  }
  {  // 4.1: BAR 4 missing: refused before anything is enabled
    Rig r;
    r.board.pci.remove_bar(4);
    CHECK(!r.start() && text(r.device->status()) == "pci: the memory BARs are not the family's (4.1)");
    CHECK(r.board.ownership.claims == 0 && (r.board.pci.command() & 6u) == 0);
  }
  {  // a function that does not answer
    Rig r;
    r.board.pci.present = false;
    CHECK(!r.start() && text(r.device->status()) == "pci: the function does not answer");
  }
  {  // not a device ID of 1.1
    Rig r;
    r.board.pci.info.device_id = 0xa101;
    CHECK(!r.start() && text(r.device->status()) == "not a Cloud AI 100 device ID");
  }
  {  // 7.4 step 2: EDL fails the boot
    Rig r;
    r.board.mhi.set_exec_env(6);
    CHECK(!r.start() && text(r.device->status()) == "card in EDL: no EDL image is configured (7.4, 8.7)" && r.function_off());
    CHECK(r.board.mhi.images.empty());
  }
  {  // 7.3 step 2: an environment that cannot be powered up
    Rig r;
    r.board.mhi.set_exec_env(4);   // WFW
    CHECK(!r.start() && text(r.device->status()) == "card in an execution environment that cannot be powered up (7.3)");
  }
  {  // 7.4 step 3: the card refuses the image
    Rig r;
    r.board.mhi.bhi_result = 3;
    CHECK(!r.start() && text(r.device->status()) == "PBL: the card refused the SBL image" && r.function_off());
    CHECK(r.board.arena.live_device_allocations() == 0);
  }
  {  // 10.2.6: a control protocol of another major version
    Rig r;
    r.board.control->responder = nullptr;   // the control model answers STATUS itself, with its version
    r.board.control->major = 6;
    CHECK(!r.start() && text(r.device->status()) == "control: the card's protocol is not version 5.0 or below (10.2.6)");
    CHECK(r.function_off() && r.board.arena.live_device_allocations() == 0);
  }
  {  // the SBL never gets its images: boot time-out in SBL
    Rig r;
    r.board.arm_sahara = false;
    r.options.boot_timeout_us = 5'000'000;
    CHECK(!r.start() && text(r.device->status()) == "boot timed out in SBL (no AMSS)");
    CHECK(r.board.time.now_us() >= 5'000'000 && r.function_off() && r.board.arena.live_device_allocations() == 0);
  }
  {  // no EE event at all after M0
    Rig r;
    r.board.mhi.ee_after_load = 0;   // still PBL: the model has nothing to report
    r.options.boot_timeout_us = 2'000'000;
    CHECK(!r.start() && text(r.device->status()) == "boot timed out waiting for the execution environment");
  }
  {  // the virtual function found in PBL: only the PF boots the card
    Rig r(0xa111);
    CHECK(!r.start() && text(r.device->status()) == "virtual function in PBL: only the physical function boots the card");
  }
}

void test_card_left_in_sbl() {
  // 7.9: SoC reset, EXECENV every second until PBL, power-up again.
  Rig r;
  r.board.mhi.set_exec_env(1);
  CHECK(r.start());
  CHECK(r.device->online() && r.device->counters().sbl_recoveries == 1 && r.board.mhi.soc_resets == 1);
  CHECK(r.board.time.total_delay_us() >= 1'000'000);
  CHECK(r.board.clean(__LINE__));
}

void test_warm_start_in_amss() {
  // 7.3 step 5: a card already in mission mode goes straight to M0; no image load, no SBL channel.
  Rig r;
  r.board.mhi.set_exec_env(2);
  CHECK(r.start());
  CHECK(r.device->online() && r.board.mhi.images.empty() && r.board.commands(kStart, 2) == 0 && r.board.commands(kStart, 10) == 1);
  CHECK(r.board.clean(__LINE__));
}

// ------------------------------------------------------------------------------------------------------------------------- errors, resets

void test_sys_err_in_amss() {
  Rig r;
  CHECK(r.start());
  QcomAicDevice& d = *r.device;
  uint32_t h = 0, dbc_id = 0;
  CHECK(activate(r, &h, &dbc_id) && d.data_path()->owned_by(dbc_id, h));
  const uint32_t resets = r.board.mhi.mhi_resets;
  // The card reports SYS_ERR (a STATE_CHANGE event and MHISTATUS), staying in AMSS.
  r.board.mhi.set_state(0xff, true, true);
  r.board.mhi.emit_state_change(0xff);
  d.poll();
  // 15.3: every DBC released, MHI reset, the card booted again (warm: AMSS), ONLINE again.
  CHECK(d.online() && d.counters().sys_errors == 1 && d.counters().fatal_errors == 0 && d.counters().boots == 2);
  CHECK(r.board.mhi.mhi_resets > resets && !d.data_path()->owned_by(dbc_id, h) && d.data_path()->state(dbc_id) == DbcState::Idle);
  CHECK(r.board.commands(kStart, 10) == 2 && r.board.commands(kStart, 6) == 2);
  CHECK(text(d.status()) == "running");
  // The client handle still exists and can activate again.
  uint32_t again = 0;
  ByteBuffer response(r.board.arena);
  uint32_t count = 0;
  const ManageTransaction t = ManageTransaction::activate(16);
  CHECK(d.manage()->manage(h, ArrayView<const ManageTransaction>(&t, 1), response, &count) == ManageStatus::Ok);
  (void)again;
  CHECK(r.board.clean(__LINE__));
}

void test_sys_err_in_rddm_and_reset() {
  Rig r;
  CHECK(r.start());
  QcomAicDevice& d = *r.device;
  uint32_t h = 0, dbc_id = 0;
  CHECK(activate(r, &h, &dbc_id));
  const uint32_t resets = r.board.mhi.mhi_resets;
  r.board.mhi.set_exec_env(3);   // RDDM
  r.board.mhi.set_state(0xff, true, true);
  d.poll();
  // 14.2: nothing is done to the card; everything that waits is woken.
  CHECK(d.phase() == QcomAicDevice::Phase::Crashed && r.board.mhi.mhi_resets == resets && r.board.mhi.soc_resets == 0);
  CHECK(!d.data_path()->online() && !d.data_path()->owned_by(dbc_id, h));
  CHECK(text(d.status()) == "crashed: the card is in RDDM (reset it to recover)");
  d.poll();   // stays crashed
  CHECK(d.phase() == QcomAicDevice::Phase::Crashed);
  // reset(): SoC reset, PBL, the whole boot again.
  CHECK(d.reset());
  CHECK(d.online() && r.board.mhi.soc_resets == 1 && r.board.mhi.images.size() == 2 && r.board.sahara_boots == 2);
  CHECK(r.board.clean(__LINE__));
}

void test_rddm_dump() {
  // 8.6 with a receive vector: cleared at mapping, programmed before every power-up, the dump collected in RDDM.
  Rig r;
  r.options.rddm_bytes = 1'300'000;   // three segments of 512 KiB, the last one partial
  r.board.mhi.rddm_image = QcomAicBoard::pattern(1'300'000, 5);
  CHECK(r.start());
  QcomAicDevice& d = *r.device;
  CHECK(r.board.mhi.rx_vectors == 1 && r.board.mhi.regs.peek(drivertest::FakeQcomAicMhi::kBhieOff + drivertest::FakeQcomAicMhi::kBhieRxVecSize) == 3 * 16);
  CHECK(r.board.mhi.regs.peek(drivertest::FakeQcomAicMhi::kBhieOff + drivertest::FakeQcomAicMhi::kBhieRxVecStatus) == 0);   // step 1
  // The card fails by itself into RDDM.
  r.board.mhi.enter_rddm();
  d.poll();
  CHECK(d.phase() == QcomAicDevice::Phase::Crashed && d.counters().rddm_dumps == 1);
  CHECK(text(d.status()) == "crashed: the card is in RDDM, its RAM dump was collected (reset it to recover)");
  ByteBuffer dump(r.board.arena);
  CHECK(d.rddm_dumps()->copy_last(dump) && dump.size() == r.board.mhi.rddm_image.size() &&
        memcmp(dump.view().data(), r.board.mhi.rddm_image.data(), dump.size()) == 0);
  // reset(): the vector is programmed again with a new sequence number.
  CHECK(d.reset() && d.online() && r.board.mhi.rx_vectors == 2);
  // Forced (8.6 step 4): MHISTATE = SYS_ERR, the card goes to RDDM, the dump is collected at once.
  CHECK(d.force_crash_dump() && r.board.mhi.forced_sys_errs == 1 && d.phase() == QcomAicDevice::Phase::Crashed && d.counters().rddm_dumps == 2);
  CHECK(!d.force_crash_dump());   // not ONLINE
  // The device reports an error for the dump.
  CHECK(d.reset() && d.online());
  r.board.mhi.rddm_result = 3;
  CHECK(d.force_crash_dump() && d.counters().rddm_failures == 1);
  CHECK(text(d.status()) == "crashed: the card is in RDDM, its RAM dump failed (reset it to recover)");
  // A card that never reaches RDDM: false after 200 ms, nothing else done.
  CHECK(d.reset() && d.online());
  r.board.mhi.rddm_on_force = false;
  const uint64_t before = r.board.time.now_us();
  CHECK(!d.force_crash_dump() && d.online() && r.board.time.now_us() - before >= 200'000);
  CHECK(r.board.clean(__LINE__));
  d.stop();
  CHECK(r.board.arena.live_device_allocations() == 0);
  {  // without rddm_bytes nothing is programmed and RDDM only crashes the device
    Rig off;
    CHECK(off.start() && off.board.mhi.rx_vectors == 0);
    CHECK(off.device->force_crash_dump() && off.device->counters().rddm_dumps == 0);
    CHECK(text(off.device->status()) == "crashed: the card is in RDDM (reset it to recover)");
  }
  {  // out of memory for the dump buffer: start fails cleanly
    Rig big;
    big.options.rddm_bytes = 1ull << 40;
    CHECK(!big.start() && text(big.device->status()) == "out of memory (RAM dump buffer)" && big.function_off());
    CHECK(big.board.arena.live_device_allocations() == 0);
  }
}

void test_ras_uncorrectable_resets_and_reboots() {
  Rig r;
  CHECK(r.start());
  QcomAicDevice& d = *r.device;
  // 13.2: an uncorrectable error report makes the RAS protocol request a SoC reset; the next service pass sees it and boots the card again.
  Bytes report(kRasMessageBytes, 0);
  auto put16 = [&](size_t at, uint16_t v) { memcpy(report.data() + at, &v, 2); };
  auto put32 = [&](size_t at, uint32_t v) { memcpy(report.data() + at, &v, 4); };
  put16(0, kRasMagic);
  put16(2, 1);              // version
  put32(4, 1);              // sequence
  report[8] = 0;            // push
  report[9] = 0;
  put16(10, kRasPayloadBytes);
  put32(16, 0);             // source: SoC memory
  put32(20, 1);             // error type: uncorrectable
  CHECK(r.board.mhi.send(15, report));
  d.poll();
  CHECK(d.ras() != nullptr);
  CHECK(r.board.mhi.soc_resets == 1);
  CHECK(poll_until_online(d) && d.counters().card_resets == 1 && r.board.sahara_boots == 2 && r.board.mhi.images.size() == 2);
  CHECK(r.board.clean(__LINE__));
}

void test_link_down() {
  Rig r;
  CHECK(r.start());
  QcomAicDevice& d = *r.device;
  r.board.mhi.regs.set_dead(true);
  d.poll();
  // 6.1: an I/O error; the card is waited for in PBL for 25 s and given up.
  CHECK(d.phase() == QcomAicDevice::Phase::Failed && text(d.status()) == "card reset: no PBL within 25 s");
  CHECK(!d.data_path()->online() && d.control()->state() == DeviceState::Offline);
  d.poll();   // nothing more happens
  d.stop();
  CHECK(r.function_off() && r.board.arena.live_device_allocations() == 0);
}

void test_pci_reset_paths() {
  Rig r;
  CHECK(r.start());
  QcomAicDevice& d = *r.device;
  d.before_reset();
  CHECK(d.phase() == QcomAicDevice::Phase::Stopped && !d.data_path()->online());
  CHECK(d.after_reset() && d.online() && d.counters().boots == 2);
  CHECK(r.board.clean(__LINE__));
}

// ----------------------------------------------------------------------------------------------------------------------- suspend, resume

void test_suspend_resume() {
  Rig r;
  r.board.pci.add_capabilities(false, true);
  CHECK(r.start());
  QcomAicDevice& d = *r.device;
  // 15.5: refused while a DBC has a submission in flight.
  uint32_t h = 0, dbc_id = 0;
  CHECK(activate(r, &h, &dbc_id));
  r.board.dbc.auto_run = false;
  QcomAicBufferObject* bo = nullptr;
  CHECK(d.data_path()->create_bo(h, 4096, &bo) == DataStatus::Ok);
  dbc::Slice s;
  s.size = 4096;
  s.dev_addr = 0x1000;
  CHECK(d.data_path()->attach_slices(h, bo, dbc_id, dbc::Direction::ToDevice, ArrayView<const dbc::Slice>(&s, 1)) == DataStatus::Ok);
  const ExecuteEntry e{bo, 0};
  CHECK(d.data_path()->execute(h, dbc_id, ArrayView<const ExecuteEntry>(&e, 1)) == DataStatus::Ok);
  CHECK(!d.suspend() && d.online());
  r.board.dbc.run();
  CHECK(d.data_path()->wait(h, bo, dbc_id, 0) == DataStatus::Ok);
  // Suspend: OFFLINE, MHI down, the function off and in D3hot.
  CHECK(d.suspend());
  CHECK(d.phase() == QcomAicDevice::Phase::Suspended && text(d.status()) == "suspended" && !d.data_path()->online());
  CHECK((r.board.pci.command() & 6u) == 0 && r.board.pci.power_state() == 3);
  CHECK(!d.suspend());   // not ONLINE
  d.poll();              // nothing runs while suspended
  CHECK(d.phase() == QcomAicDevice::Phase::Suspended);
  // Resume: D0, the header back, a boot from scratch (the card kept its environment through the MHI reset: warm).
  CHECK(d.resume());
  CHECK(d.online() && r.board.pci.power_state() == 0 && (r.board.pci.command() & 6u) == 6u && d.counters().boots == 2);
  CHECK(r.board.clean(__LINE__));
  // Suspend refused before start.
  Rig idle;
  CHECK(!idle.make().suspend());
}

// ------------------------------------------------------------------------------------------------------------------------------ interrupts

void test_msi() {
  Rig r;
  r.board.pci.add_capabilities(true, false);
  FixedAddress address;
  r.options.msi = &address;
  CHECK(r.start());
  QcomAicDevice& d = *r.device;
  // 4.2: one vector programmed with the message address and the line's vector, MSI on.
  CHECK(d.interrupt_attached() && r.board.lines.attached(1000));
  CHECK((r.board.pci.msi_control() & 1u) == 1u && ((r.board.pci.msi_control() >> 4) & 7u) == 0 && r.board.pci.msi_address() == 0xfee00000ull &&
        r.board.pci.msi_data() == 0x40);
  // An interrupt runs the thread half from poll(): a DBC completion through the shared vector.
  uint32_t h = 0, dbc_id = 0;
  CHECK(activate(r, &h, &dbc_id));
  QcomAicBufferObject* bo = nullptr;
  CHECK(d.data_path()->create_bo(h, 4096, &bo) == DataStatus::Ok);
  dbc::Slice s;
  s.size = 4096;
  s.dev_addr = 0x2000;
  CHECK(d.data_path()->attach_slices(h, bo, dbc_id, dbc::Direction::ToDevice, ArrayView<const dbc::Slice>(&s, 1)) == DataStatus::Ok);
  const ExecuteEntry e{bo, 0};
  CHECK(d.data_path()->execute(h, dbc_id, ArrayView<const ExecuteEntry>(&e, 1)) == DataStatus::Ok);
  CHECK(r.board.lines.raise(1000));
  d.poll();
  CHECK(d.counters().interrupts == 1 && d.data_path()->in_flight(dbc_id) == 0);
  // Suspend and resume program the message again.
  CHECK(d.suspend() && (r.board.pci.msi_control() & 1u) == 0);
  CHECK(d.resume() && (r.board.pci.msi_control() & 1u) == 1u && d.interrupt_attached());
  d.stop();
  CHECK(!r.board.lines.attached(1000) && (r.board.pci.msi_control() & 1u) == 0 && r.function_off());
  {  // no message address (R2): polled, MSI left off
    Rig p;
    p.board.pci.add_capabilities(true, false);
    CHECK(p.start() && !p.device->interrupt_attached() && (p.board.pci.msi_control() & 1u) == 0);
  }
  {  // the platform refuses the line: MSI switched off again, polled
    Rig p;
    p.board.pci.add_capabilities(true, false);
    p.board.lines.refuse_attach = true;
    FixedAddress a;
    p.options.msi = &a;
    CHECK(p.start() && !p.device->interrupt_attached() && (p.board.pci.msi_control() & 1u) == 0);
  }
  {  // no MSI capability: polled
    Rig p;
    FixedAddress a;
    p.options.msi = &a;
    CHECK(p.start() && !p.device->interrupt_attached());
  }
}

// ----------------------------------------------------------------------------------------------------------------------------- allocation

void test_out_of_memory() {
  // start() with memory running out at every allocation: each failure leaves the function as found and nothing allocated.
  bool succeeded = false;
  for (uint32_t n = 0; n < 2000 && !succeeded; ++n) {
    Rig r;
    r.options.rddm_bytes = 1'300'000;   // the RAM dump buffer too (8.6)
    r.board.arena.fail_after(n);
    const bool ok = r.start();
    if (ok) {
      succeeded = true;
      CHECK(r.device->online());
      r.device->stop();
    } else {
      CHECK(r.device->phase() == QcomAicDevice::Phase::Failed);
    }
    CHECK(r.function_off());
    CHECK(r.board.arena.live_device_allocations() == 0);
    r.device.reset();
    CHECK(r.board.arena.live_heap_allocations() == 0);
    if (g_failed > 20) break;
  }
  CHECK(succeeded);
}

// ---------------------------------------------------------------------------------------------------------------------------- registration

void test_registration() {
  driver::DriverRegistry registry;
  register_qcom_aic(registry);
  CHECK(registry.count() == 1);
  QcomAicBoard board;
  driver::DriverServices services = board.services();
  driver::DriverHost host(registry, services);
  driver::IDriverInstance* instance = host.bind_pci(board.pci.info);
  CHECK(instance != nullptr);
  if (instance) {
    CHECK(text(instance->name()) == "Qualcomm Cloud AI 100" && text(instance->status()) == "running");
    // ONLINE: the adapter is offered. The board's QSM echoes passthroughs, so STATUS gets no answer it can read: 0 NSPs, 0 bytes.
    hardware::INeuralProcessingUnit* npu = instance->neural_processing_unit();
    CHECK(npu != nullptr && npu->compute_units() == 0 && npu->memory_bytes() == 0 && !npu->computes_in_hardware());
  }
  host.stop_all();
  CHECK((board.pci.command() & 6u) == 0 && board.ownership.claims == board.ownership.releases);
  // Not one of the IDs of 1.1: no match.
  hardware::PciDeviceInfo other = board.pci.info;
  other.device_id = 0xa101;
  CHECK(host.bind_pci(other) == nullptr);
  {  // without firmware the start fails cleanly and the host keeps no instance
    QcomAicBoard bare;
    bare.give_firmware = false;
    driver::DriverServices s = bare.services();
    driver::DriverHost h(registry, s);
    CHECK(h.bind_pci(bare.pci.info) == nullptr && h.count() == 0 && (bare.pci.command() & 6u) == 0);
  }
  {  // missing services: no instance
    QcomAicBoard bare;
    driver::DriverServices s = bare.services();
    s.pci = nullptr;
    driver::DriverHost h(registry, s);
    CHECK(h.bind_pci(bare.pci.info) == nullptr);
  }
}

// The INeuralProcessingUnit adapter (I2, G-NPU) through the registration, with the NNC firmware model answering STATUS.
std::string text(StringView s) { return std::string(s.data(), s.size()); }
struct RecordingSink final : hardware::IPropertySink {
  std::vector<std::pair<std::string, std::string>> lines;
  void add(StringView name, StringView value) override { lines.push_back({text(name), text(value)}); }
  std::string get(const std::string& name) const {
    for (const auto& l : lines)
      if (l.first == name) return l.second;
    return "<none>";
  }
};

// A fallback that counts what reaches it and answers each call with a mark.
struct CountingUnit final : hardware::INeuralProcessingUnit {
  uint32_t calls = 0;
  const char* name() const override { return "counting"; }
  bool initialize() override { return true; }
  void shutdown() override {}
  uint32_t compute_units() const override { return 1; }
  uint64_t memory_bytes() const override { return 0; }
  bool matmul_i8(ArrayView<const int8_t>, ArrayView<const int8_t>, ArrayView<int32_t> c, uint32_t, uint32_t, uint32_t) override {
    ++calls;
    c[0] = 42;
    return true;
  }
  bool matmul_f32(ArrayView<const float>, ArrayView<const float>, ArrayView<float>, uint32_t, uint32_t, uint32_t) override { return ++calls != 0; }
  MatrixId keep_matrix(ArrayView<const int8_t>, uint32_t, uint32_t) override { return ++calls, 7; }
  void drop_matrix(MatrixId) override { ++calls; }
  bool multiply_matrix(MatrixId, ArrayView<const int8_t>, uint32_t) override { return ++calls != 0; }
  bool matrix_sums(uint32_t, ArrayView<int32_t>) const override { return true; }
  ConvolutionId keep_convolution(const hardware::NpuConvolution&) override { return ++calls, 9; }
  bool run_convolution(ConvolutionId id, ArrayView<const uint8_t>, ArrayView<uint8_t>) override { return ++calls != 0 && id == 9; }
  void drop_convolution(ConvolutionId) override { ++calls; }
  bool add_quantized(ArrayView<const uint8_t>, hardware::NpuQuantization, ArrayView<const uint8_t>, hardware::NpuQuantization, ArrayView<uint8_t>,
                     hardware::NpuQuantization) override {
    return ++calls != 0;
  }
  bool activate(ArrayView<float>, hardware::NpuActivation) override { return ++calls != 0; }
  bool softmax(ArrayView<float>) override { return ++calls != 0; }
};

Bytes status_info(uint8_t nsps, uint32_t ddr_kib) {
  using namespace hardware::qcom_aic::nnc;
  Bytes info(HostApiInfoDataT::kStructBytes, 0);
  const size_t dev = HostApiInfoDataT::kDevData;
  info[dev + HostApiInfoDevDataT::kFwVersionMajor] = 1;
  info[dev + HostApiInfoDevDataT::kFwVersionMinor] = 12;
  info[dev + HostApiInfoDevDataT::kFwVersionPatch] = 2;
  info[dev + HostApiInfoDevDataT::kFwVersionBuild] = 100;
  memcpy(&info[dev + HostApiInfoDevDataT::kSerial], "AIC0042", 7);
  const size_t res = dev + HostApiInfoDevDataT::kResourceInfo;
  for (int i = 0; i < 4; ++i) {
    info[res + HostApiResourceInfoT::kDramTotal + i] = static_cast<uint8_t>(ddr_kib >> (8 * i));
    info[res + HostApiResourceInfoT::kDramFree + i] = static_cast<uint8_t>((ddr_kib / 2) >> (8 * i));
  }
  info[res + HostApiResourceInfoT::kNspTotal] = nsps;
  info[res + HostApiResourceInfoT::kNspFree] = static_cast<uint8_t>(nsps - 2);
  info[dev + HostApiInfoDevDataT::kNumLoadedNWs] = 3;
  return info;
}

void test_npu() {
  driver::DriverRegistry registry;
  register_qcom_aic(registry);
  QcomAicBoard board;
  drivertest::FakeQcomAicNnc nnc(*board.qsm);
  nnc.status_info = status_info(16, 32u * 1024 * 1024);   // 16 NSPs, 32 GiB
  driver::DriverServices services = board.services();
  driver::DriverHost host(registry, services);
  driver::IDriverInstance* instance = host.bind_pci(board.pci.info);
  CHECK(instance != nullptr);
  if (!instance) return;
  hardware::INeuralProcessingUnit* npu = instance->neural_processing_unit();
  CHECK(npu != nullptr && host.neural_processing_unit() == npu);
  if (!npu) return;
  CHECK(text(npu->name()) == "Qualcomm Cloud AI 100" && npu->compute_units() == 16 && npu->memory_bytes() == 32ull << 30);
  CHECK(!npu->computes_in_hardware() && !npu->quantized_in_hardware() && npu->busy_us() == 0 && npu->initialize());
  CHECK(std::count(nnc.commands.begin(), nnc.commands.end(), 13u) == 1);   // one STATUS
  RecordingSink sink;
  npu->describe(sink);
  CHECK(sink.get("Firmware") == "1.12.2.100" && sink.get("Serial number") == "AIC0042" && sink.get("NSPs") == "16" && sink.get("NSPs free") == "14");
  CHECK(sink.get("Memory") == "32768 MiB" && sink.get("Memory free") == "16384 MiB" && sink.get("Networks loaded") == "3" && sink.get("Computes") != "<none>");
  // Without a fallback every operation is refused, never faked.
  int8_t a[4] = {1, 2, 3, 4}, b[4] = {1, 0, 0, 1};
  int32_t c[4] = {};
  float f[4] = {};
  uint8_t u[4] = {}, o[4] = {};
  hardware::NpuConvolution conv;
  CHECK(!npu->matmul_i8(ArrayView<const int8_t>(a, 4), ArrayView<const int8_t>(b, 4), ArrayView<int32_t>(c, 4), 2, 2, 2));
  CHECK(!npu->matmul_f32(ArrayView<const float>(f, 4), ArrayView<const float>(f, 4), ArrayView<float>(f, 4), 2, 2, 2));
  CHECK(npu->keep_matrix(ArrayView<const int8_t>(a, 4), 2, 2) == 0 && !npu->multiply_matrix(1, ArrayView<const int8_t>(a, 2), 1));
  CHECK(!npu->matrix_sums(0, ArrayView<int32_t>(c, 4)) && npu->keep_convolution(conv) == 0);
  CHECK(!npu->run_convolution(1, ArrayView<const uint8_t>(u, 4), ArrayView<uint8_t>(o, 4)));
  CHECK(!npu->add_quantized(ArrayView<const uint8_t>(u, 4), {}, ArrayView<const uint8_t>(u, 4), {}, ArrayView<uint8_t>(o, 4), {}));
  CHECK(!npu->activate(ArrayView<float>(f, 4), hardware::NpuActivation::Relu) && !npu->softmax(ArrayView<float>(f, 4)));
  npu->drop_matrix(1);
  npu->drop_convolution(1);
  // With one, every operation reaches it unchanged.
  CountingUnit cpu;
  npu->set_fallback(&cpu);
  CHECK(npu->matmul_i8(ArrayView<const int8_t>(a, 4), ArrayView<const int8_t>(b, 4), ArrayView<int32_t>(c, 4), 2, 2, 2) && c[0] == 42);
  CHECK(npu->matmul_f32(ArrayView<const float>(f, 4), ArrayView<const float>(f, 4), ArrayView<float>(f, 4), 2, 2, 2));
  CHECK(npu->keep_matrix(ArrayView<const int8_t>(a, 4), 2, 2) == 7 && npu->multiply_matrix(7, ArrayView<const int8_t>(a, 2), 1));
  CHECK(npu->matrix_sums(0, ArrayView<int32_t>(c, 4)));
  npu->drop_matrix(7);
  CHECK(npu->keep_convolution(conv) == 9 && npu->run_convolution(9, ArrayView<const uint8_t>(u, 4), ArrayView<uint8_t>(o, 4)));
  npu->drop_convolution(9);
  CHECK(npu->add_quantized(ArrayView<const uint8_t>(u, 4), {}, ArrayView<const uint8_t>(u, 4), {}, ArrayView<uint8_t>(o, 4), {}));
  CHECK(npu->activate(ArrayView<float>(f, 4), hardware::NpuActivation::Tanh) && npu->softmax(ArrayView<float>(f, 4)));
  CHECK(cpu.calls == 11 && !npu->computes_in_hardware() && !npu->quantized_in_hardware());
  // Suspended: not offered, nothing known; resumed: a fresh STATUS.
  nnc.status_info = status_info(14, 16u * 1024 * 1024);
  CHECK(instance->suspend());
  CHECK(instance->neural_processing_unit() == nullptr && npu->compute_units() == 0 && npu->memory_bytes() == 0);
  RecordingSink offline;
  npu->describe(offline);
  CHECK(offline.get("Card") == "not online" && offline.get("NSPs") == "<none>");
  CHECK(instance->resume());
  CHECK(instance->neural_processing_unit() == npu && npu->compute_units() == 14 && npu->memory_bytes() == 16ull << 30);
  // A STATUS the firmware refuses: offered, but nothing claimed.
  nnc.status_for[13] = -1;
  CHECK(instance->suspend() && instance->resume());
  CHECK(instance->neural_processing_unit() == npu && npu->compute_units() == 0 && npu->memory_bytes() == 0 && !npu->initialize());
  instance->stop();
  CHECK(npu->compute_units() == 0 && instance->neural_processing_unit() == nullptr);
  host.stop_all();   // (frees the instance and its adapter)
  CHECK((board.pci.command() & 6u) == 0 && board.ownership.claims == board.ownership.releases);
  CHECK(nnc.violations.empty());
}

// The adapter on its own: a device that is not started has no card to ask.
void test_npu_without_card() {
  QcomAicBoard board;
  driver::DriverServices services = board.services();
  QcomAicDevice device(services, board.pci.info, QcomAicDevice::Options{});
  QcomAicNpu npu("aic", device, board.time, board.arena);
  CHECK(npu.refresh() == CommandStatus::NoDevice && npu.compute_units() == 0 && !npu.facts().known && npu.refreshes() == 0);
}

}  // namespace

int main() {
  setvbuf(stdout, nullptr, _IONBF, 0);
  test_boot_to_online();
  test_aic200_bhie();
  test_boot_failures();
  test_card_left_in_sbl();
  test_warm_start_in_amss();
  test_sys_err_in_amss();
  test_sys_err_in_rddm_and_reset();
  test_rddm_dump();
  test_ras_uncorrectable_resets_and_reboots();
  test_link_down();
  test_pci_reset_paths();
  test_suspend_resume();
  test_msi();
  test_out_of_memory();
  test_registration();
  test_npu();
  test_npu_without_card();
  if (g_failed) {
    printf("QcomAicDeviceTest: %d failed\n", g_failed);
    return 1;
  }
  printf("QcomAicDeviceTest: all passed\n");
  return 0;
}
