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

// The PMU of GT215 .. GM107 (and GM20x without secure boot) running nouveau's fuc firmware: docs/Hardware/Nvidia/Falcon.md 7.7 (bring-up and
// stop), 8.9 (the FIFO protocol with the DMEM mutex, the process messages, the fault and MMIO-trap interrupts) and 8.10 (memx scripts for
// memory reclocking, and the GT215 training result).
//
// The firmware itself is not part of this unit: nouveau assembles it from pmu/fuc/*.fuc into the driver. The owner passes the code and data
// images in (built from the same sources, or any firmware that speaks this protocol).
//
// Not synchronized: the owner serializes the calls (one PMU, one thread at a time), as for NvFalcon. While an NvFalconMemx script is being
// built it holds the PMU's DMEM mutex: sending through the same PMU then times out, so finish or abort the script first.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Falcon/NvFalcon.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::nv_falcon {

// Process IDs (four characters, little-endian).
inline constexpr uint32_t kPmuProcessKern = 0x52544e49;
inline constexpr uint32_t kPmuProcessIdle = 0x454c4449;
inline constexpr uint32_t kPmuProcessHost = 0x54534f48;
inline constexpr uint32_t kPmuProcessMemx = 0x584d454d;
inline constexpr uint32_t kPmuProcessPerf = 0x46524550;
inline constexpr uint32_t kPmuProcessI2c = 0x5f433249;
inline constexpr uint32_t kPmuProcessTest = 0x54534554;

inline constexpr uint32_t kPmuMemxInfo = 0, kPmuMemxExec = 1;
inline constexpr uint32_t kPmuMemxInfoData = 0, kPmuMemxInfoTrain = 1;
inline constexpr uint32_t kPmuI2cRd08 = 0, kPmuI2cWr08 = 1;

inline constexpr uint32_t kPmuQueueSlots = 8, kPmuQueueSlotBytes = 16;
inline constexpr uint32_t kPmuMutexSend = 1, kPmuMutexReceive = 2, kPmuMutexMemx = 3;
inline constexpr uint32_t kPmuStopTimeoutUs = 2'000'000;       // 7.7 step 1 and 2
inline constexpr uint32_t kPmuQueueTimeoutUs = 2'000'000;      // 8.9 send step 1; also the unit's wait for the queue registers and replies
inline constexpr uint32_t kPmuInterruptsHost = 0xe0;           // 7.7 step 7: bits 5 (UAS fault), 6 (message), 7 (MMIO trap)
inline constexpr uint32_t kPmuInterruptsStop = 0x60;           // 7.7 step 8

struct NvFalconPmuMessage {
  uint32_t process = 0, message = 0, data0 = 0, data1 = 0;
};

// What service_interrupts() found. The routines run in the caller's thread.
class INvFalconPmuListener {
 public:
  virtual void on_message(const NvFalconPmuMessage& message) = 0;            // a message no call() was waiting for
  virtual void on_uas_fault(uint32_t status, uint32_t address) = 0;          // bit 5: 0x10a16c (bit 31 set) and 0x10a168
  virtual void on_mmio_trap(uint32_t address, uint32_t data) = 0;            // bit 7: 0x10a7a0 / 0x10a7a4
  virtual void on_other(uint32_t bits) = 0;                                  // anything else (acknowledged)

 protected:
  INvFalconPmuListener() = default;
  ~INvFalconPmuListener() = default;
};

class NvFalconLegacyPmu {
 public:
  NvFalconLegacyPmu(NvFalcon& falcon, const NvFalconChip& chip) : falcon_(falcon), chip_(chip) {}
  NvFalconLegacyPmu(const NvFalconLegacyPmu&) = delete;
  NvFalconLegacyPmu& operator=(const NvFalconLegacyPmu&) = delete;

  // 7.7 steps 1 to 7: stop a running PMU, reset it, upload data then code, start it, read both queue registers (2 s each), enable the three
  // host interrupts. Unsupported on a chip whose PMU does not run nouveau's fuc (no PMU, or secure boot owns it). On failure the PMU is
  // left stopped (interrupts masked).
  [[nodiscard]] NvFalconStatus start(ConstByteView code, ConstByteView data);
  // 7.7 step 8: IRQMCLR = 0x60.
  void stop();
  bool started() const { return started_; }
  uint32_t send_base() const { return send_base_; }
  uint32_t send_size() const { return send_size_; }
  uint32_t receive_base() const { return receive_base_; }
  uint32_t receive_size() const { return receive_size_; }

  // The DMEM mutex (0x10a580): write the owner until it reads back.
  [[nodiscard]] NvFalconStatus acquire_mutex(uint32_t owner, uint64_t timeout_us = kPmuQueueTimeoutUs);
  void release_mutex();

  // 8.9 send: one message into the host-to-PMU FIFO. QueueFull if it stays full for 2 s.
  [[nodiscard]] NvFalconStatus send(const NvFalconPmuMessage& message);
  // 8.9 receive: one message from the PMU-to-host FIFO; `got` is false when it is empty.
  [[nodiscard]] NvFalconStatus receive(NvFalconPmuMessage* out, bool* got);
  // send, then wait for the reply of the same process (messages of other processes go to the listener, if one is set). Timeout after
  // `timeout_us` without it.
  [[nodiscard]] NvFalconStatus call(const NvFalconPmuMessage& message, NvFalconPmuMessage* reply, uint64_t timeout_us = kPmuQueueTimeoutUs);
  void set_listener(INvFalconPmuListener* listener) { listener_ = listener; }

  // The PMU interrupt (IRQSTAT & IRQMASK): bit 6 drains the FIFO into the listener and is acknowledged with 0x10a004 = 0x40; bit 5 with
  // 0x10a16c bit 31 reports the fault and clears 0x10a16c; bit 7 reports the trapped access; the rest is reported and acknowledged.
  // Returns the bits that were pending.
  uint32_t service_interrupts(INvFalconPmuListener& listener);

  // --- Process messages (8.9 table).
  [[nodiscard]] NvFalconStatus memx_info(uint32_t which, uint32_t* base, uint32_t* size);
  [[nodiscard]] NvFalconStatus memx_exec(uint32_t start, uint32_t end, uint32_t* elapsed_ns, uint32_t* input);
  [[nodiscard]] NvFalconStatus i2c_read8(uint8_t port, uint16_t address, uint8_t reg, uint8_t* value);
  // `sync`: wait for the reply (the firmware replies only then).
  [[nodiscard]] NvFalconStatus i2c_write8(uint8_t port, uint16_t address, uint8_t reg, uint8_t value, bool sync);
  // 8.10 TRAIN result (GT215 firmware): INFO(TRAIN), then size / 4 words from that buffer. `words` gets the count read (at most out.size()).
  [[nodiscard]] NvFalconStatus read_train_result(ArrayView<uint32_t> out, uint32_t* words);

  NvFalcon& falcon() { return falcon_; }
  const NvFalconChip& chip() const { return chip_; }
  uint32_t dropped_messages() const { return dropped_; }

 private:
  [[nodiscard]] NvFalconStatus wait_nonzero(uint32_t offset, uint32_t* value);
  [[nodiscard]] static NvFalconStatus i2c_word(uint8_t port, uint16_t address, uint8_t reg, uint32_t* word);

  NvFalcon& falcon_;
  NvFalconChip chip_;
  INvFalconPmuListener* listener_ = nullptr;
  bool started_ = false;
  uint32_t send_base_ = 0, send_size_ = 0, receive_base_ = 0, receive_size_ = 0;
  uint32_t dropped_ = 0;
};

// A memx script (8.10): built straight into the PMU's script buffer under the DMEM mutex (owner 3), then run with MEMX EXEC.
struct NvFalconMemxResult {
  uint32_t start = 0, end = 0;          // DMEM range of the script
  uint32_t elapsed_ns = 0;              // time between ENTER and LEAVE (the EXEC reply)
  uint32_t input = 0;                   // PPWR_INPUT at the end
};

class NvFalconMemx {
 public:
  static constexpr uint32_t kEnter = 1, kLeave = 2, kWr32 = 3, kWait = 4, kDelay = 5, kVblank = 6, kTrain = 7;
  static constexpr uint32_t kMaxPendingWords = 64;

  explicit NvFalconMemx(NvFalconLegacyPmu& pmu) : pmu_(pmu) {}
  ~NvFalconMemx() { abort(); }
  NvFalconMemx(const NvFalconMemx&) = delete;
  NvFalconMemx& operator=(const NvFalconMemx&) = delete;

  // MEMX INFO (DATA), take the mutex, DMEMC = auto-increment write | base.
  [[nodiscard]] NvFalconStatus begin();
  // The operations. A failure (script buffer full, no begin()) is kept and returned by finish().
  void enter() { command(kEnter, nullptr, 0); }
  void leave() { command(kLeave, nullptr, 0); }
  void wr32(uint32_t address, uint32_t data);
  void wait(uint32_t address, uint32_t mask, uint32_t data, uint32_t timeout_ns);
  void delay(uint32_t ns);
  // Waits for the vblank of the active head with the largest resolution (chipset < 0xd0; nothing on GF119+ or with no active head).
  void vblank();
  // GT215 firmware only: Unsupported is kept on other chips.
  void train();
  // Flushes, reads the end offset from DMEMC, releases the mutex and runs the script (MEMX EXEC). The builder is then idle again.
  [[nodiscard]] NvFalconStatus finish(NvFalconMemxResult* result);
  // Drops the script and releases the mutex (also done by the destructor).
  void abort();
  NvFalconStatus status() const { return status_; }

 private:
  void command(uint32_t opcode, const uint32_t* args, uint32_t count);
  void flush();

  NvFalconLegacyPmu& pmu_;
  bool active_ = false;
  NvFalconStatus status_ = NvFalconStatus::Ok;
  uint32_t base_ = 0, size_ = 0, written_words_ = 0;
  uint32_t opcode_ = 0, pending_count_ = 0;
  uint32_t pending_[kMaxPendingWords] = {};
};

}  // namespace hardware::nv_falcon
