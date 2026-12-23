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

#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiBaco.hpp"

namespace hardware::amd_si {

using tables::BacoOp;
using tables::BacoStep;

const char* baco_table_name(BacoTable table) {
  switch (table) {
    case BacoTable::Gpio: return "gpio";
    case BacoTable::FbReqReject: return "enable_fb_req_rej";
    case BacoTable::UseBypassClock: return "use_bclk";
    case BacoTable::TurnOffPlls: return "turn_off_plls";
    case BacoTable::Enter: return "enter_baco";
    case BacoTable::Exit: return "exit_baco";
    case BacoTable::Clean: return "clean_baco";
    case BacoTable::None: return "none";
  }
  return "?";
}

const char* baco_status_name(BacoStatus status) {
  switch (status) {
    case BacoStatus::Done: return "done";
    case BacoStatus::AlreadyInState: return "already in that state";
    case BacoStatus::NotSupported: return "not supported";
    case BacoStatus::PollTimeout: return "poll timed out";
    case BacoStatus::BadTable: return "bad table";
  }
  return "?";
}

bool baco_supported(Chip chip, bool powerplay_baco_capability, uint32_t fusestrap0) {
  return (chip == Chip::Bonaire || chip == Chip::Hawaii) && powerplay_baco_capability && (fusestrap0 & kStrapBifPxCapable) != 0;
}

BacoResult AmdSiBaco::run(BacoTable table, ArrayView<const BacoStep> steps) {
  BacoResult result;
  result.table = table;
  uint32_t number = 0;
  for (const BacoStep& step : steps) {
    ++number;
    result.step = number;
    if (step.op == BacoOp::Wait) {
      access_.time().delay_us(static_cast<uint64_t>(step.value) * 1000);
      continue;
    }
    const uint32_t value = step.value << step.shift;
    if (step.offset == kBacoSmcIndex && step.op == BacoOp::Write) {
      smc_address_ = value;
      smc_selected_ = true;
      continue;
    }
    const bool smc = step.offset == kBacoSmcData;
    if (smc && !smc_selected_) [[unlikely]] {
      result.status = BacoStatus::BadTable;
      return result;
    }
    const auto read = [&]() { return smc ? access_.smc_read(smc_address_) : access_.read(step.offset); };
    const auto write = [&](uint32_t v) {
      if (smc) access_.smc_write(smc_address_, v);
      else access_.write(step.offset, v);
    };
    switch (step.op) {
      case BacoOp::Write: write(value); break;
      case BacoOp::Update: write((read() & ~step.mask) | value); break;
      case BacoOp::Poll: {
        bool seen = false;
        for (uint32_t i = 0; i < kBacoPollReads; ++i) {
          result.last_value = read();
          if ((result.last_value & step.mask) == step.value) {
            seen = true;
            break;
          }
          access_.time().delay_us(kBacoPollIntervalUs);
        }
        if (!seen) [[unlikely]] {
          result.status = BacoStatus::PollTimeout;
          return result;
        }
        break;
      }
      case BacoOp::Wait: break;
    }
  }
  result.status = BacoStatus::Done;
  return result;
}

BacoResult AmdSiBaco::enter() {
  BacoResult result;
  if (chip_ != Chip::Bonaire && chip_ != Chip::Hawaii) [[unlikely]] {
    result.status = BacoStatus::NotSupported;
    return result;
  }
  if (in_baco()) {
    result.status = BacoStatus::AlreadyInState;
    return result;
  }
  smc_selected_ = false;
  struct Part {
    BacoTable table;
    ArrayView<const BacoStep> steps;
  };
  const Part parts[] = {
      {BacoTable::Gpio, ArrayView<const BacoStep>(tables::kBacoGpio)},
      {BacoTable::FbReqReject, ArrayView<const BacoStep>(tables::kBacoEnableFbReqRej)},
      {BacoTable::UseBypassClock, ArrayView<const BacoStep>(tables::kBacoUseBclk)},
      {BacoTable::TurnOffPlls, ArrayView<const BacoStep>(tables::kBacoTurnOffPlls)},
      {BacoTable::Enter, ArrayView<const BacoStep>(tables::kBacoEnterBaco)},
  };
  for (const Part& part : parts) {
    result = run(part.table, part.steps);
    if (result.status != BacoStatus::Done) [[unlikely]] return result;
  }
  // The enter table ends with BACO_MODE seen: the regulator is off from here.
  entered_known_ = true;
  entered_at_us_ = access_.time().now_us();
  return result;
}

BacoResult AmdSiBaco::exit() {
  BacoResult result;
  if (chip_ != Chip::Bonaire && chip_ != Chip::Hawaii) [[unlikely]] {
    result.status = BacoStatus::NotSupported;
    return result;
  }
  if (!in_baco()) {
    result.status = BacoStatus::AlreadyInState;
    return result;
  }
  // At least 20 ms after the regulator was switched off; the full time when this object did not see it happen.
  uint64_t wait = kBacoRegulatorOffUs;
  if (entered_known_) {
    const uint64_t elapsed = access_.time().now_us() - entered_at_us_;
    wait = elapsed >= kBacoRegulatorOffUs ? 0 : kBacoRegulatorOffUs - elapsed;
  }
  if (wait != 0) access_.time().delay_us(wait);
  smc_selected_ = false;
  result = run(BacoTable::Exit, ArrayView<const BacoStep>(tables::kBacoExitBaco));
  if (result.status != BacoStatus::Done) [[unlikely]] return result;
  entered_known_ = false;
  return run(BacoTable::Clean, ArrayView<const BacoStep>(tables::kBacoCleanBaco));
}

BacoResult AmdSiBaco::reset() {
  const BacoResult entered = enter();
  if (entered.status != BacoStatus::Done && entered.status != BacoStatus::AlreadyInState) [[unlikely]] return entered;
  return exit();
}

}  // namespace hardware::amd_si
