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

#include "Hardware/GraphicsProcessingUnit/Arm/MaliBifrost/MaliBifrostJobSlots.hpp"

namespace hardware::mali_bifrost {

namespace {
// Rounds of RAWSTAT re-reads in one service() call: the hardware cannot raise more than two completions per slot between reads, so this only bounds a
// GPU that keeps the bits set for ever (the line stays masked; the job timeout then resets it).
constexpr uint32_t kMaxServiceRounds = 16;
}  // namespace

const char* chain_end_name(ChainEnd end) {
  static constexpr const char* kNames[] = {"done", "failed", "stopped", "terminated", "abandoned"};
  const uint32_t index = static_cast<uint32_t>(end);
  return index < sizeof(kNames) / sizeof(kNames[0]) ? kNames[index] : "unknown";
}

void MaliBifrostJobSlots::configure(uint32_t slots, bool disambiguation, bool flush_reduction, uint64_t affinity, bool tmix_8438) {
  slot_count_ = slots > kMaxSlots ? kMaxSlots : slots;
  disambiguation_ = disambiguation;
  flush_reduction_ = flush_reduction;
  affinity_ = affinity;
  tmix_8438_ = tmix_8438;
  forget();
}

void MaliBifrostJobSlots::enable_interrupts() {
  registers_.write32(reg::kJobIntClear, kJobIrqAll);
  registers_.write32(reg::kJobIntMask, kJobIrqAll);
}

const Chain* MaliBifrostJobSlots::oldest(uint32_t slot) const {
  if (slot >= kMaxSlots || state_[slot].count == 0) return nullptr;
  return &state_[slot].chains[0];
}

Chain* MaliBifrostJobSlots::chain(uint32_t slot, uint32_t nth) {
  if (slot >= kMaxSlots || nth >= state_[slot].count) return nullptr;
  return &state_[slot].chains[nth];
}

bool MaliBifrostJobSlots::has_room(uint32_t slot) {
  if (slot >= slot_count_ || state_[slot].count >= depth()) return false;
  return registers_.read32(reg::js(slot, reg::kJsCommandNext)) == reg::kJsCommandNop;
}

uint32_t MaliBifrostJobSlots::config_value(uint32_t as, bool chain_flag) const {
  uint32_t value = reg::kJsConfigAddressSpace.place(as) | kThreadPriority << reg::kJsConfigThreadPriShift | reg::kJsConfigStartFlushCleanInvalidate.place(3) |
                   reg::kJsConfigEndFlushCleanInvalidate.place(3);
  if (flush_reduction_) value |= reg::kJsConfigEnableFlushReduction;
  if (disambiguation_ && chain_flag) value |= reg::kJsConfigJobChainFlag;
  return value;
}

bool MaliBifrostJobSlots::start(uint32_t slot, const Chain& chain) {
  if (!has_room(slot)) [[unlikely]] return false;
  SlotState& state = state_[slot];
  Chain& entry = state.chains[state.count];
  entry = chain;
  entry.chain_flag = disambiguation_ && (state.sequence & 1) != 0;
  entry.soft_stopped = entry.hard_stopped = false;
  ++state.sequence;
  ++state.count;
  registers_.write64_split(reg::js(slot, reg::kJsHeadNextLo), entry.head);
  registers_.write64_split(reg::js(slot, reg::kJsAffinityNextLo), affinity_);
  registers_.write32(reg::js(slot, reg::kJsConfigNext), config_value(entry.as, entry.chain_flag));
  if (flush_reduction_) registers_.write32(reg::js(slot, reg::kJsFlushIdNext), entry.flush_id);
  registers_.write32(reg::js(slot, reg::kJsCommandNext), reg::kJsCommandStart);
  return true;
}

bool MaliBifrostJobSlots::handle_interrupt() {
  if (__atomic_load_n(&quiet_, __ATOMIC_ACQUIRE)) return false;
  const uint32_t status = registers_.read32(reg::kJobIntStat);
  if (status == 0 || status == 0xFFFFFFFFu) return false;
  registers_.write32(reg::kJobIntMask, 0);
  return true;
}

void MaliBifrostJobSlots::retire(uint32_t slot, IChainSink& sink, const ChainResult& result) {
  SlotState& state = state_[slot];
  if (state.count == 0) [[unlikely]] return;   // (a done bit with nothing recorded: a stale bit after a reset)
  const Chain finished = state.chains[0];
  for (uint32_t i = 1; i < state.count; ++i) state.chains[i - 1] = state.chains[i];
  --state.count;
  state.chains[state.count] = Chain();
  sink.chain_ended(slot, finished, result);
}

ChainResult MaliBifrostJobSlots::classify(uint32_t slot) {
  ChainResult result;
  result.status = registers_.read32(reg::js(slot, reg::kJsStatus));
  result.head = registers_.read64_split(reg::js(slot, reg::kJsHeadLo));
  result.tail = registers_.read64_split(reg::js(slot, reg::kJsTailLo));
  const uint32_t code = result.status & 0xFF;
  const Chain* chain = oldest(slot);
  const bool hard_stopped = chain && chain->hard_stopped;
  if (code == reg::exception::kOk) {
    result.end = ChainEnd::Terminated;   // NOT_STARTED with the error bit (kbase)
  } else if (code == reg::exception::kStopped) {
    result.end = hard_stopped && tmix_8438_ ? ChainEnd::Terminated : ChainEnd::Stopped;
  } else if (code == reg::exception::kTerminated) {
    result.end = ChainEnd::Terminated;
  } else {
    result.end = ChainEnd::Failed;
  }
  return result;
}

void MaliBifrostJobSlots::service(IChainSink& sink, bool reset_pending) {
  ++services_;
  uint32_t events = 0, failures = 0, js_state = 0;
  uint32_t status = registers_.read32(reg::kJobIntRawstat);
  for (uint32_t round = 0; status != 0 && status != 0xFFFFFFFFu && round < kMaxServiceRounds; ++round) {
    for (uint32_t slot = 0; slot < kMaxSlots; ++slot) {
      if (status & (1u << slot)) {
        ChainResult done;
        done.status = reg::exception::kDone;
        retire(slot, sink, done);
      }
    }
    for (uint32_t slot = 0; slot < kMaxSlots; ++slot) {
      if (status & (1u << (slot + 16))) {
        registers_.write32(reg::js(slot, reg::kJsCommandNext), reg::kJsCommandNop);   // cancel the queued chain
        const ChainResult failed = classify(slot);
        retire(slot, sink, failed);
        failures |= 1u << slot;
      }
    }
    registers_.write32(reg::kJobIntClear, status);
    // (writing CLEAR samples JS_STATE for those slots)
    const uint32_t sampled = registers_.read32(reg::kJobIntJsState);
    for (uint32_t slot = 0; slot < kMaxSlots; ++slot) {
      const uint32_t bits = 0x10001u << slot;
      if (status & bits) js_state = (js_state & ~bits) | (sampled & bits);
    }
    events |= status;
    status = registers_.read32(reg::kJobIntRawstat);
  }
  for (uint32_t slot = 0; slot < kMaxSlots; ++slot) {
    const uint32_t bits = 0x10001u << slot;
    if ((events & bits) == 0) continue;
    SlotState& state = state_[slot];
    if ((failures & (1u << slot)) == 0) {
      // Chains finished without an interrupt of their own: what JS_STATE still shows (bit slot running, bit slot + 16 queued) is all that remains.
      const uint32_t remaining = ((js_state >> slot) & 1) + ((js_state >> (slot + 16)) & 1);
      while (state.count > remaining) {
        ChainResult done;
        done.status = reg::exception::kDone;
        retire(slot, sink, done);
      }
    } else if (state.count != 0 && !reset_pending && ((js_state >> slot) & 1) == 0) {
      // The chain queued behind the failed one was cancelled; it has not run: start it again from the _NEXT registers, which still hold it.
      registers_.write32(reg::js(slot, reg::kJsCommandNext), reg::kJsCommandStart);
    }
  }
}

void MaliBifrostJobSlots::soft_stop(uint32_t slot) {
  if (slot >= kMaxSlots) [[unlikely]] return;
  for (uint32_t i = 0; i < state_[slot].count; ++i) state_[slot].chains[i].soft_stopped = true;
  registers_.write32(reg::js(slot, reg::kJsCommand), reg::kJsCommandSoftStop);
}

void MaliBifrostJobSlots::hard_stop(uint32_t slot) {
  if (slot >= kMaxSlots) [[unlikely]] return;
  for (uint32_t i = 0; i < state_[slot].count; ++i) state_[slot].chains[i].hard_stopped = true;
  registers_.write32(reg::js(slot, reg::kJsCommand), reg::kJsCommandHardStop);
}

void MaliBifrostJobSlots::hard_stop_chain(uint32_t slot, uint32_t nth, IChainSink& sink) {
  if (slot >= kMaxSlots || nth >= state_[slot].count) [[unlikely]] return;
  SlotState& state = state_[slot];
  if (nth == 1) {
    // Still in _NEXT (JS_STATE bit slot + 16): take it out and report it at once. If the hardware has just started it, the NOP does nothing and the
    // conditional hard stop below catches it.
    const uint32_t js_state = registers_.read32(reg::kJobIntJsState);
    if (js_state & (1u << (slot + 16))) {
      registers_.write32(reg::js(slot, reg::kJsCommandNext), reg::kJsCommandNop);
      const Chain taken = state.chains[1];
      state.chains[1] = Chain();
      state.count = 1;
      ChainResult result;
      result.end = ChainEnd::Terminated;
      result.status = reg::exception::kTerminated;
      sink.chain_ended(slot, taken, result);
      return;
    }
  }
  Chain& target = state.chains[nth];
  target.hard_stopped = true;
  if (disambiguation_) {
    registers_.write32(reg::js(slot, reg::kJsCommand), target.chain_flag ? reg::kJsCommandHardStop1 : reg::kJsCommandHardStop0);
  } else if (nth == 0) {
    registers_.write32(reg::js(slot, reg::kJsCommand), reg::kJsCommandHardStop);
  }
}

bool MaliBifrostJobSlots::quiesce(IChainSink& sink) {
  mask_interrupts();
  for (uint32_t slot = 0; slot < slot_count_; ++slot) {
    registers_.write32(reg::js(slot, reg::kJsCommandNext), reg::kJsCommandNop);
    if (state_[slot].count != 0) soft_stop(slot);
  }
  const bool idle = driver::IRegisterSpace::poll(time_, job_timing::kStopTimeoutUs, job_timing::kStopIntervalUs, [&] {
    const uint32_t raw = registers_.read32(reg::kJobIntRawstat);
    const uint32_t state = registers_.read32(reg::kJobIntJsState);
    uint32_t busy = 0;
    for (uint32_t slot = 0; slot < slot_count_; ++slot) {
      const bool pending = (raw & ((1u << slot) | (1u << (slot + 16)))) != 0;
      busy |= pending ? 0 : (state & (0x10001u << slot));
    }
    return busy == 0;
  });
  service(sink, true);
  for (uint32_t slot = 0; slot < kMaxSlots; ++slot) {
    while (state_[slot].count != 0) {
      ChainResult abandoned;
      abandoned.end = ChainEnd::Abandoned;
      retire(slot, sink, abandoned);
    }
  }
  return idle;
}

void MaliBifrostJobSlots::forget() {
  for (SlotState& state : state_) {
    for (Chain& c : state.chains) c = Chain();
    state.count = 0;
  }
}

}  // namespace hardware::mali_bifrost
