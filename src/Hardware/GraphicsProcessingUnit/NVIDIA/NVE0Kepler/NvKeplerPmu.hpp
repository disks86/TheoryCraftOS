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

// The Kepler PMU (docs/Hardware/Nvidia/NVE0Kepler.md 8.3, 5.6, 14.5): the falcon at 0x10a000 booted with a program the owner supplies,
// the two message queues of 8.3, the PMU interrupt (PMC bit 24) and the MEMX transport used by the memory reclock of 15.3.
//
// The falcon work goes through the Falcon unit (NvFalcon, NvFalconLegacyPmu, NvFalconMemx): its bring-up of the GF100-GM107 PMU is 8.3's
// boot steps 1-8 (mask 0x10a014 = 0xffff and the 0x10a04c idle wait, the PMC_ENABLE bit 13 reset, the 0x10a10c & 0x6 scrub wait, DMEM then
// IMEM with a tag every 64 words, DMACTL / ENTRY / CPUCTL, both queue registers, 0x10a010 = 0xe0), its queues are 8.3's (8 slots of 16
// bytes, full when tail == head ^ 8, the DMEM mutex with owners 1, 2 and 3) and its MEMX builder writes 8.3's script format. This class
// adds what is Kepler's: the chip check, the interrupt of 8.3 "Receiving" computed from the routing word (0x10a008 & 0x10a01c &
// ~(0x10a01c >> 16), where the Falcon unit's own PMU service uses the interrupt mask), the debug-print records, the training-result
// read of MEMX INFO(TRAIN) (the Falcon unit offers it for the GT215 firmware only) and the shutdown mask.
//
// No PMU program exists for Kepler that this system may load (status file F1: NVIDIA's interface is undocumented and nouveau's firmware is
// its own design), so nothing calls start() today unless the owner of the device supplies an image speaking 8.3's protocol.
//
// Not synchronized: the device's owner serializes every call (start, stop, the interrupt service and the MEMX scripts).
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Falcon/NvFalcon.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Falcon/NvFalconLegacyPmu.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerChip.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerStatus.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/Optional.hpp"

namespace hardware::nv_kepler {

inline constexpr uint32_t kNvKeplerPmuBase = 0x10a000;
inline constexpr uint32_t kNvKeplerPmuIntrStatus = 0x10a008;
inline constexpr uint32_t kNvKeplerPmuIntrAck = 0x10a004;
inline constexpr uint32_t kNvKeplerPmuIntrRoute = 0x10a01c;
inline constexpr uint32_t kNvKeplerPmuUasStatus = 0x10a16c;
inline constexpr uint32_t kNvKeplerPmuUasAddress = 0x10a168;
inline constexpr uint32_t kNvKeplerPmuDebugAddress = 0x10a7a0;
inline constexpr uint32_t kNvKeplerPmuDebugValue = 0x10a7a4;
inline constexpr uint32_t kNvKeplerPmuIntrUas = 0x20, kNvKeplerPmuIntrMessage = 0x40, kNvKeplerPmuIntrDebug = 0x80;
inline constexpr uint32_t kNvKeplerPmuShutdownMask = 0x60;   // 8.3 "Shutting down"
inline constexpr uint32_t kNvKeplerMemxProcess = 0x584d454d; // "MEMX"

// One MEMX command (8.3 table). TRAIN is not offered: the gk104 reclock script of 15.3 does not use it and the Falcon unit's builder
// keeps it for the GT215 firmware; the training result itself is read with memx_train_result().
enum class NvKeplerMemxOpcode : uint8_t { Enter = 1, Leave = 2, Wr32 = 3, Wait = 4, Delay = 5, Vblank = 6 };
struct NvKeplerMemxOp {
  NvKeplerMemxOpcode opcode = NvKeplerMemxOpcode::Enter;
  uint32_t address = 0;      // WR32, WAIT
  uint32_t value = 0;        // WR32 data, WAIT value, DELAY nanoseconds
  uint32_t mask = 0;         // WAIT
  uint32_t timeout_ns = 0;   // WAIT
};

// Receives the messages the PMU posts that no call() was waiting for. Runs in the caller of service() or call().
class INvKeplerPmuSink {
 public:
  virtual void pmu_message(const nv_falcon::NvFalconPmuMessage& message) = 0;

 protected:
  INvKeplerPmuSink() = default;
  ~INvKeplerPmuSink() = default;
};

// What service() saw, summed since start().
struct NvKeplerPmuEvents {
  uint32_t interrupts = 0;           // service() calls that found a routed bit pending
  uint32_t messages = 0;             // messages taken from the PMU-to-host queue by service()
  uint32_t unclaimed = 0;            // of those, messages with no sink set (dropped)
  uint32_t uas_faults = 0;           // bit 5 with 0x10a16c bit 31
  uint32_t debug_prints = 0;         // bit 7
  uint32_t other = 0;                // service() calls that acknowledged bits 8.3 does not name
  uint32_t last_uas_status = 0, last_uas_address = 0;     // 0x10a16c (bits 23:0 the location), 0x10a168
  uint32_t last_debug_address = 0, last_debug_value = 0;  // 0x10a7a0, 0x10a7a4
  uint32_t last_other = 0;
};

class NvKeplerPmuEngine final : private nv_falcon::INvFalconPmuListener {
 public:
  NvKeplerPmuEngine(driver::IRegisterSpace& bar0, driver::ITimeSource& time, const NvKeplerChip& chip) : bar0_(bar0), time_(time), chip_(chip) {}
  ~NvKeplerPmuEngine() { stop(); }
  NvKeplerPmuEngine(const NvKeplerPmuEngine&) = delete;
  NvKeplerPmuEngine& operator=(const NvKeplerPmuEngine&) = delete;

  // 8.3 boot steps 1-8 with `code` (IMEM image) and `data` (DMEM image), both whole words. BadArgument for an empty or ragged image;
  // UnknownChip for a chip outside table 1.1; Unsupported when the Falcon unit has no PMU for the chip; BadFirmware when the image does
  // not fit the falcon (HWCFG) or publishes queues outside DMEM; Timeout when the idle wait, the scrubbing or a queue register ran out;
  // DeviceLost for an all-ones answer. On failure the PMU is left stopped (0x10a014 = 0x60).
  [[nodiscard]] NvKeplerStatus start(ConstByteView code, ConstByteView data);
  // 8.3 "Shutting down": 0x10a014 = 0x60. Nothing when not started.
  void stop();
  bool started() const { return pmu_.has_value() && pmu_->started(); }

  // 8.3 "Sending" (Timeout when the queue stays full for 2 s) and "Sending" with a reply: the next message of the same process, other
  // messages going to the sink. BadState unless started.
  [[nodiscard]] NvKeplerStatus send(const nv_falcon::NvFalconPmuMessage& message);
  [[nodiscard]] NvKeplerStatus call(const nv_falcon::NvFalconPmuMessage& message, nv_falcon::NvFalconPmuMessage* reply);
  void set_sink(INvKeplerPmuSink* sink) { sink_ = sink; }

  // The PMU interrupt of 8.3 "Receiving", steps 1-5; `pending` gets the routed bits found (0: not the PMU's). Messages are drained into
  // the sink (at most 16 per call: the queue holds 8). DeviceLost for an all-ones status; BadState unless started.
  [[nodiscard]] NvKeplerStatus service(uint32_t* pending = nullptr);
  const NvKeplerPmuEvents& events() const { return events_; }

  // MEMX (8.3 steps 1-5): INFO(DATA), the script written under the DMEM mutex (owner 3) with same-opcode commands merged, EXEC and its
  // reply. BadArgument for an empty script or an opcode outside the table; BadFirmware when the buffer is too small or the reply is
  // malformed; Timeout without a reply. The mutex is released on every path.
  [[nodiscard]] NvKeplerStatus memx_run(ArrayView<const NvKeplerMemxOp> script, nv_falcon::NvFalconMemxResult* result);
  // MEMX step 6: INFO(TRAIN), then the result buffer read through 0x10a1c0 = 0x02000000 | address under the mutex. `words` gets the
  // count read (at most out.size()).
  [[nodiscard]] NvKeplerStatus memx_train_result(ArrayView<uint32_t> out, uint32_t* words);

  // The queue layout the firmware published (0 before start()).
  uint32_t send_base() const { return started() ? pmu_->send_base() : 0; }
  uint32_t receive_base() const { return started() ? pmu_->receive_base() : 0; }

 private:
  // INvFalconPmuListener: what call() takes out of the queue while it waits.
  void on_message(const nv_falcon::NvFalconPmuMessage& message) override;
  void on_uas_fault(uint32_t, uint32_t) override {}
  void on_mmio_trap(uint32_t, uint32_t) override {}
  void on_other(uint32_t) override {}
  void deliver(const nv_falcon::NvFalconPmuMessage& message);

  driver::IRegisterSpace& bar0_;
  driver::ITimeSource& time_;
  NvKeplerChip chip_;
  nv_falcon::NvFalconChip falcon_chip_;
  Optional<nv_falcon::NvFalcon> falcon_;
  Optional<nv_falcon::NvFalconLegacyPmu> pmu_;
  INvKeplerPmuSink* sink_ = nullptr;
  NvKeplerPmuEvents events_;
};

// The Falcon unit's statuses as the PMU's: a queue that stays full is a Timeout (8.3 send step 1).
NvKeplerStatus nvk_pmu_status(nv_falcon::NvFalconStatus status);

}  // namespace hardware::nv_kepler
