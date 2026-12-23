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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoScdc.hpp"

namespace hardware::nv_evo {

// ---------------------------------------------------------------------------------------------------------------------------------------
// SCDC registers

NvEvoStatus NvEvoScdc::read(uint8_t offset, ByteView values) {
  if (values.empty()) [[unlikely]] return NvEvoStatus::BadArgument;
  uint8_t address = offset;
  II2cBus::Message messages[2];
  messages[0].address = scdc::kAddress;
  messages[0].data = ByteView(&address, 1);
  messages[1].address = scdc::kAddress;
  messages[1].read = true;
  messages[1].data = values;
  if (!bus_.transfer(ArrayView<II2cBus::Message>(messages, 2))) [[unlikely]] return NvEvoStatus::NoDevice;
  return NvEvoStatus::Ok;
}

NvEvoStatus NvEvoScdc::read(uint8_t offset, uint8_t& value) { return read(offset, ByteView(&value, 1)); }

NvEvoStatus NvEvoScdc::write(uint8_t offset, uint8_t value) {
  uint8_t bytes[2] = {offset, value};
  II2cBus::Message message;
  message.address = scdc::kAddress;
  message.data = ByteView(bytes, 2);
  if (!bus_.transfer(ArrayView<II2cBus::Message>(&message, 1))) [[unlikely]] return NvEvoStatus::NoDevice;
  return NvEvoStatus::Ok;
}

NvEvoStatus NvEvoScdc::set_tmds_config(bool bit_clock_ratio_40, bool scrambling) {
  uint8_t config = 0;
  if (const NvEvoStatus s = read(scdc::kTmdsConfig, config); s != NvEvoStatus::Ok) [[unlikely]] return s;
  constexpr uint8_t kBits = scdc::kBitClockRatio40 | scdc::kScramblingEnable;
  const uint8_t wanted = static_cast<uint8_t>((config & ~kBits) | (bit_clock_ratio_40 ? scdc::kBitClockRatio40 : 0u) |
                                              (scrambling ? scdc::kScramblingEnable : 0u));
  if (wanted == config) return NvEvoStatus::Ok;
  return write(scdc::kTmdsConfig, wanted);
}

NvEvoStatus NvEvoScdc::scrambling_status(bool& scrambled) {
  uint8_t status = 0;
  if (const NvEvoStatus s = read(scdc::kScramblerStatus, status); s != NvEvoStatus::Ok) [[unlikely]] return s;
  scrambled = (status & scdc::kScramblingStatus) != 0;
  return NvEvoStatus::Ok;
}

NvEvoStatus nv_evo_hdmi_scrambling(NvEvoHdmi& hdmi, NvEvoScdc* sink, uint32_t sor, uint32_t pixel_khz, bool low_rate_scrambling) {
  if (const NvEvoStatus s = hdmi.scrambling_check(sor); s != NvEvoStatus::Ok) [[unlikely]] return s;
  constexpr uint32_t kHighSpeedKhz = 340000;
  const bool high_speed = pixel_khz > kHighSpeedKhz;
  if ((high_speed || low_rate_scrambling) && sink == nullptr) [[unlikely]] return NvEvoStatus::BadArgument;
  if (sink != nullptr) {
    if (const NvEvoStatus s = sink->set_tmds_config(high_speed, high_speed || low_rate_scrambling); s != NvEvoStatus::Ok) [[unlikely]] {
      return s;
    }
  }
  return hdmi.scrambling(sor, pixel_khz, low_rate_scrambling);
}

// ---------------------------------------------------------------------------------------------------------------------------------------
// FRL link training (12.18.3)

NvEvoStatus NvEvoFrlTrainer::clear_rate() { return sink_.write(scdc::kConfig1, 0); }

NvEvoStatus NvEvoFrlTrainer::stop() {
  if (const NvEvoStatus s = clear_rate(); s != NvEvoStatus::Ok) [[unlikely]] return s;
  return link_.frl_rate(kNvEvoFrlOff);
}

NvEvoStatus NvEvoFrlTrainer::attempt(uint8_t rate, uint32_t ffe_levels, Outcome& outcome) {
  // 1. Clear a rate left set, read the sink version (0: no FRL), announce source version 1 to a version 1 sink.
  uint8_t config = 0;
  if (const NvEvoStatus s = sink_.read(scdc::kConfig1, config); s != NvEvoStatus::Ok) [[unlikely]] return s;
  if ((config & 0x0fu) != 0) {
    if (const NvEvoStatus s = clear_rate(); s != NvEvoStatus::Ok) [[unlikely]] return s;
  }
  uint8_t version = 0;
  if (const NvEvoStatus s = sink_.read(scdc::kSinkVersion, version); s != NvEvoStatus::Ok) [[unlikely]] return s;
  if (version == 0) [[unlikely]] return NvEvoStatus::Unsupported;
  if (version == 1) {
    if (const NvEvoStatus s = sink_.write(scdc::kSourceVersion, 1); s != NvEvoStatus::Ok) [[unlikely]] return s;
  }

  // 2. FLT_READY.
  const uint64_t ready_start = time_.now_us();
  for (;;) {
    uint8_t flags = 0;
    if (const NvEvoStatus s = sink_.read(scdc::kStatusFlags0, flags); s != NvEvoStatus::Ok) [[unlikely]] return s;
    if (flags & scdc::kFltReady) break;
    if (time_.now_us() - ready_start >= kReadyTimeoutUs) {
      outcome = Outcome::TimedOut;
      return NvEvoStatus::Ok;
    }
    time_.delay_us(kPollUs);
  }

  // 3. The transmitter at the rate with FFE level 0, then the rate and the FFE level count to the sink.
  if (const NvEvoStatus s = link_.frl_rate(rate); s != NvEvoStatus::Ok) [[unlikely]] return s;
  ffe_level_ = 0;
  if (const NvEvoStatus s = link_.frl_ffe(0); s != NvEvoStatus::Ok) [[unlikely]] return s;
  if (const NvEvoStatus s = sink_.write(scdc::kConfig1, static_cast<uint8_t>(rate | ffe_levels << 4)); s != NvEvoStatus::Ok) [[unlikely]] {
    return s;
  }

  // 4. Follow the sink's requests until every lane is done, it asks for a lower rate, or the training timer runs out.
  const uint32_t lanes = nv_evo_frl_lanes(rate);
  INvEvoFrlLink::Patterns patterns;
  const uint64_t training_start = time_.now_us();
  bool trained = false;
  while (!trained) {
    uint8_t update = 0;
    if (const NvEvoStatus s = sink_.read(scdc::kUpdate0, update); s != NvEvoStatus::Ok) [[unlikely]] return s;
    if (update & scdc::kFltUpdate) {
      uint8_t requests[2] = {0, 0};
      if (const NvEvoStatus s = sink_.read(scdc::kLaneRequest01, ByteView(requests, 2)); s != NvEvoStatus::Ok) [[unlikely]] return s;
      if (const NvEvoStatus s = sink_.write(scdc::kUpdate0, scdc::kFltUpdate); s != NvEvoStatus::Ok) [[unlikely]] return s;
      const uint8_t request[4] = {static_cast<uint8_t>(requests[0] & 0x0fu), static_cast<uint8_t>(requests[0] >> 4),
                                  static_cast<uint8_t>(requests[1] & 0x0fu), static_cast<uint8_t>(requests[1] >> 4)};
      bool hold = false, done = true, lower = false, next_ffe = false;
      for (uint32_t l = 0; l < lanes; ++l) {
        hold |= request[l] == scdc::kRequestHold;
        done &= request[l] == scdc::kRequestDone;
        lower |= request[l] == scdc::kRequestLowerRate;
        next_ffe |= request[l] == scdc::kRequestNextFfe;
      }
      if (hold) {
        // A lane asking for 3 keeps the current patterns (12.18.3 step 4).
      } else if (done) {
        trained = true;
        continue;
      } else if (lower) {
        if (const NvEvoStatus s = clear_rate(); s != NvEvoStatus::Ok) [[unlikely]] return s;
        outcome = Outcome::LowerRate;
        return NvEvoStatus::Ok;
      } else if (next_ffe) {
        // The next FFE level, back to 0 past the last one; the patterns stay.
        ffe_level_ = ffe_level_ + 1 > ffe_levels ? 0 : ffe_level_ + 1;
        if (const NvEvoStatus s = link_.frl_ffe(ffe_level_); s != NvEvoStatus::Ok) [[unlikely]] return s;
      } else {
        // LTP1 to LTP8 per lane; a lane asking for a reserved value (9 to 13) keeps its pattern.
        for (uint32_t l = 0; l < lanes; ++l) {
          const uint8_t r = request[l];
          if (uint32_t(r - 1u) < 8u) patterns.lane[l] = r;
        }
        if (const NvEvoStatus s = link_.frl_patterns(patterns); s != NvEvoStatus::Ok) [[unlikely]] return s;
      }
    }
    if (time_.now_us() - training_start >= kTrainingTimeoutUs) {
      // 5. The training timer ran out: FRL_Rate 0, and the caller retries.
      if (const NvEvoStatus s = clear_rate(); s != NvEvoStatus::Ok) [[unlikely]] return s;
      outcome = Outcome::TimedOut;
      return NvEvoStatus::Ok;
    }
    time_.delay_us(kPollUs);
  }

  // 6. The sink sets FRL_START; clear it and start the video.
  const uint64_t start_wait = time_.now_us();
  for (;;) {
    uint8_t update = 0;
    if (const NvEvoStatus s = sink_.read(scdc::kUpdate0, update); s != NvEvoStatus::Ok) [[unlikely]] return s;
    if (update & scdc::kFrlStart) break;
    if (time_.now_us() - start_wait >= kStartTimeoutUs) {
      if (const NvEvoStatus s = clear_rate(); s != NvEvoStatus::Ok) [[unlikely]] return s;
      outcome = Outcome::TimedOut;
      return NvEvoStatus::Ok;
    }
    time_.delay_us(kPollUs);
  }
  if (const NvEvoStatus s = sink_.write(scdc::kUpdate0, scdc::kFrlStart); s != NvEvoStatus::Ok) [[unlikely]] return s;
  if (const NvEvoStatus s = link_.frl_start(); s != NvEvoStatus::Ok) [[unlikely]] return s;
  outcome = Outcome::Trained;
  return NvEvoStatus::Ok;
}

NvEvoStatus NvEvoFrlTrainer::train(uint8_t max_rate, uint32_t ffe_levels, uint8_t& rate) {
  if (max_rate == kNvEvoFrlOff) [[unlikely]] return NvEvoStatus::BadArgument;
  uint8_t r = max_rate < kNvEvoFrlMaxRate ? max_rate : kNvEvoFrlMaxRate;
  const uint32_t ffe = ffe_levels < kMaxFfeLevels ? ffe_levels : kMaxFfeLevels;
  attempts_ = 0;
  for (; r >= 1; --r) {
    uint32_t timeouts = 0;
    for (;;) {
      ++attempts_;
      Outcome outcome = Outcome::TimedOut;
      if (const NvEvoStatus s = attempt(r, ffe, outcome); s != NvEvoStatus::Ok) [[unlikely]] return s;
      if (outcome == Outcome::Trained) {
        rate = r;
        return NvEvoStatus::Ok;
      }
      if (outcome == Outcome::LowerRate) break;
      if (timeouts == kTimeoutRetries) [[unlikely]] {
        if (const NvEvoStatus s = stop(); s != NvEvoStatus::Ok) [[unlikely]] return s;
        return NvEvoStatus::TrainingFailed;
      }
      ++timeouts;
      time_.delay_us(kRetryPauseUs);
    }
  }
  if (const NvEvoStatus s = stop(); s != NvEvoStatus::Ok) [[unlikely]] return s;
  return NvEvoStatus::TrainingFailed;
}

}  // namespace hardware::nv_evo
