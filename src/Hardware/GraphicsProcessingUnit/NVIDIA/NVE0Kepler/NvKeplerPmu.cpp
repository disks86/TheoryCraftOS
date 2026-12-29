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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerPmu.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Falcon/NvFalconChip.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerGrEngine.hpp"

namespace hardware::nv_kepler {

namespace fal = nv_falcon;
using S = NvKeplerStatus;

namespace {

constexpr uint32_t kUasFaultValid = 1u << 31;
constexpr uint32_t kMaxDrain = 16;              // the queue holds 8; a bound so a misbehaving PMU cannot hold the caller
constexpr uint32_t kMemxMutexOwner = 3;
constexpr uint32_t kTrainWords = 64;            // words read per DMEM pass of the training result

}  // namespace

NvKeplerStatus nvk_pmu_status(fal::NvFalconStatus status) {
  if (status == fal::NvFalconStatus::QueueFull) [[unlikely]] return S::Timeout;
  return nvk_status_from_falcon(status);
}

NvKeplerStatus NvKeplerPmuEngine::start(ConstByteView code, ConstByteView data) {
  stop();
  if (code.empty() || (code.size() & 3) != 0 || (data.size() & 3) != 0) [[unlikely]] return S::BadArgument;
  if (chip_.chipset == 0) [[unlikely]] return S::UnknownChip;
  if (!fal::nv_falcon_chip(chip_.chipset, &falcon_chip_)) [[unlikely]] return S::UnknownChip;
  fal::NvFalconConfig config;
  const fal::NvFalconStatus configured = fal::nv_falcon_config(falcon_chip_, fal::NvFalconEngine::Pmu, fal::NvFalconEngineSpec{}, &config);
  if (configured != fal::NvFalconStatus::Ok) [[unlikely]] return nvk_pmu_status(configured);
  pmu_.reset();
  falcon_.emplace(bar0_, time_, config);
  pmu_.emplace(falcon_.value(), falcon_chip_);
  pmu_->set_listener(this);
  events_ = NvKeplerPmuEvents{};
  // Steps 1-8.
  const fal::NvFalconStatus status = pmu_->start(code, data);
  if (status != fal::NvFalconStatus::Ok) [[unlikely]] {
    // The Falcon unit leaves its interrupts masked on a queue failure; a reset or upload failure must not leave the host bits on either.
    falcon_->disable_interrupts(kNvKeplerPmuShutdownMask);
    pmu_.reset();
    falcon_.reset();
    return nvk_pmu_status(status);
  }
  return S::Ok;
}

void NvKeplerPmuEngine::stop() {
  if (!pmu_.has_value()) return;
  if (pmu_->started()) pmu_->stop();   // 0x10a014 = 0x60
  pmu_.reset();
  falcon_.reset();
}

NvKeplerStatus NvKeplerPmuEngine::send(const fal::NvFalconPmuMessage& message) {
  if (!started()) [[unlikely]] return S::BadState;
  return nvk_pmu_status(pmu_->send(message));
}

NvKeplerStatus NvKeplerPmuEngine::call(const fal::NvFalconPmuMessage& message, fal::NvFalconPmuMessage* reply) {
  if (!reply) [[unlikely]] return S::BadArgument;
  if (!started()) [[unlikely]] return S::BadState;
  return nvk_pmu_status(pmu_->call(message, reply));
}

void NvKeplerPmuEngine::deliver(const fal::NvFalconPmuMessage& message) {
  if (sink_) {
    sink_->pmu_message(message);
  } else {
    ++events_.unclaimed;
  }
}

void NvKeplerPmuEngine::on_message(const fal::NvFalconPmuMessage& message) { deliver(message); }

NvKeplerStatus NvKeplerPmuEngine::service(uint32_t* pending_out) {
  if (pending_out) *pending_out = 0;
  if (!started()) [[unlikely]] return S::BadState;
  // Step 1: what is routed to the host.
  const uint32_t stat = bar0_.read32(kNvKeplerPmuIntrStatus);
  const uint32_t route = bar0_.read32(kNvKeplerPmuIntrRoute);
  if (stat == 0xffffffffu || route == 0xffffffffu) [[unlikely]] return S::DeviceLost;
  const uint32_t pending = stat & route & ~(route >> 16);
  if (pending_out) *pending_out = pending;
  if (pending == 0) return S::Ok;
  ++events_.interrupts;
  uint32_t rest = pending;
  S result = S::Ok;
  // Step 2: a memory fault; writing 0x10a16c = 0 also clears the interrupt. Without the valid bit step 5 acknowledges it.
  if ((rest & kNvKeplerPmuIntrUas) != 0) {
    const uint32_t fault = bar0_.read32(kNvKeplerPmuUasStatus);
    if (fault != 0xffffffffu && (fault & kUasFaultValid) != 0) {
      ++events_.uas_faults;
      events_.last_uas_status = fault;
      events_.last_uas_address = bar0_.read32(kNvKeplerPmuUasAddress);
      bar0_.write32(kNvKeplerPmuUasStatus, 0);
      rest &= ~kNvKeplerPmuIntrUas;
    }
  }
  // Step 3: drain the PMU-to-host queue (mutex owner 2, the read through the auto-increment port, tail advanced), then acknowledge.
  if ((rest & kNvKeplerPmuIntrMessage) != 0) {
    for (uint32_t i = 0; i < kMaxDrain; ++i) {
      fal::NvFalconPmuMessage message;
      bool got = false;
      const fal::NvFalconStatus status = pmu_->receive(&message, &got);
      if (status != fal::NvFalconStatus::Ok) [[unlikely]] {
        result = nvk_pmu_status(status);
        break;
      }
      if (!got) break;
      ++events_.messages;
      deliver(message);
    }
    bar0_.write32(kNvKeplerPmuIntrAck, kNvKeplerPmuIntrMessage);
    rest &= ~kNvKeplerPmuIntrMessage;
  }
  // Step 4: the firmware's debug print request.
  if ((rest & kNvKeplerPmuIntrDebug) != 0) {
    ++events_.debug_prints;
    events_.last_debug_address = bar0_.read32(kNvKeplerPmuDebugAddress);
    events_.last_debug_value = bar0_.read32(kNvKeplerPmuDebugValue);
    bar0_.write32(kNvKeplerPmuIntrAck, kNvKeplerPmuIntrDebug);
    rest &= ~kNvKeplerPmuIntrDebug;
  }
  // Step 5: everything else.
  if (rest != 0) {
    ++events_.other;
    events_.last_other = rest;
    bar0_.write32(kNvKeplerPmuIntrAck, rest);
  }
  return result;
}

NvKeplerStatus NvKeplerPmuEngine::memx_run(ArrayView<const NvKeplerMemxOp> script, fal::NvFalconMemxResult* result) {
  if (!result || script.empty()) [[unlikely]] return S::BadArgument;
  *result = fal::NvFalconMemxResult{};
  if (!started()) [[unlikely]] return S::BadState;
  for (const NvKeplerMemxOp& op : script) {
    const uint32_t opcode = static_cast<uint32_t>(op.opcode);
    if (opcode < 1 || opcode > 6) [[unlikely]] return S::BadArgument;
  }
  fal::NvFalconMemx memx(*pmu_);
  // Steps 1-2: INFO(DATA) gives the buffer; the mutex (owner 3) is held from here to finish() or abort().
  fal::NvFalconStatus status = memx.begin();
  if (status != fal::NvFalconStatus::Ok) [[unlikely]] return nvk_pmu_status(status);
  // Step 3: the commands (the builder merges runs of one opcode and writes WAIT, DELAY and VBLANK out on their own).
  for (const NvKeplerMemxOp& op : script) {
    switch (op.opcode) {
      case NvKeplerMemxOpcode::Enter: memx.enter(); break;
      case NvKeplerMemxOpcode::Leave: memx.leave(); break;
      case NvKeplerMemxOpcode::Wr32: memx.wr32(op.address, op.value); break;
      case NvKeplerMemxOpcode::Wait: memx.wait(op.address, op.mask, op.value, op.timeout_ns); break;
      case NvKeplerMemxOpcode::Delay: memx.delay(op.value); break;
      // 8.3: on Kepler no VBLANK is ever emitted (the head choice exists only below chipset 0xd0); the builder writes nothing.
      case NvKeplerMemxOpcode::Vblank: memx.vblank(); break;
    }
  }
  // Steps 4-5: the end address from 0x10a1c0, the mutex released, EXEC and its reply.
  status = memx.finish(result);
  return nvk_pmu_status(status);
}

NvKeplerStatus NvKeplerPmuEngine::memx_train_result(ArrayView<uint32_t> out, uint32_t* words) {
  if (!words) [[unlikely]] return S::BadArgument;
  *words = 0;
  if (!started()) [[unlikely]] return S::BadState;
  uint32_t base = 0, size = 0;
  fal::NvFalconStatus status = pmu_->memx_info(fal::kPmuMemxInfoTrain, &base, &size);   // (the Falcon unit checks it lies inside DMEM)
  if (status != fal::NvFalconStatus::Ok) [[unlikely]] return nvk_pmu_status(status);
  const uint64_t available = size / 4;
  const uint64_t count = available < out.size() ? available : out.size();
  status = pmu_->acquire_mutex(kMemxMutexOwner);
  if (status != fal::NvFalconStatus::Ok) [[unlikely]] return nvk_pmu_status(status);
  // In passes of 64 words, each through a fresh read-port set-up (0x10a1c0 = 0x02000000 | address).
  uint8_t bytes[kTrainWords * 4];
  uint64_t done = 0;
  while (done < count) {
    const uint64_t chunk = count - done < kTrainWords ? count - done : kTrainWords;
    status = falcon_->dmem_read(base + static_cast<uint32_t>(done * 4), ByteView(bytes, chunk * 4));
    if (status != fal::NvFalconStatus::Ok) [[unlikely]] break;
    for (uint64_t i = 0; i < chunk; ++i) {
      const uint8_t* b = bytes + i * 4;
      out[done + i] = uint32_t{b[0]} | (uint32_t{b[1]} << 8) | (uint32_t{b[2]} << 16) | (uint32_t{b[3]} << 24);
    }
    done += chunk;
  }
  pmu_->release_mutex();
  if (status != fal::NvFalconStatus::Ok) [[unlikely]] return nvk_pmu_status(status);
  *words = static_cast<uint32_t>(done);
  return S::Ok;
}

}  // namespace hardware::nv_kepler
