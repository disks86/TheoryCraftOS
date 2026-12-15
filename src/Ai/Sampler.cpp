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

#include "Ai/Sampler.hpp"
#include "Math/FloatMath.hpp"
#include "ObjectContainer/Hashing.hpp"

namespace ai {

double Sampler::random() {
  state_ += 0x9E3779B97F4A7C15ull;
  return static_cast<double>(mix_hash(state_) >> 11) * 0x1p-53;
}

TokenId Sampler::pick(ArrayView<const float> logits, ArrayView<const TokenId> recent) {
  if (logits.empty()) return kNoToken;
  recent = recent.dropped(recent.size() > options_.repeat_last ? recent.size() - options_.repeat_last : 0);
  const bool penalize = options_.repeat_penalty != 1.0f && options_.repeat_penalty > 0;
  const auto value_of = [&](TokenId t) {
    float v = logits[t];
    if (penalize)
      for (const TokenId r : recent)
        if (r == t) {
          v = v > 0 ? v / options_.repeat_penalty : v * options_.repeat_penalty;
          break;
        }
    return v;
  };
  // The best `keep` by insertion into a sorted list: few are ever moved, as a candidate must beat the last of them first.
  const bool greedy = !(options_.temperature > 0);
  const uint64_t keep = greedy ? 1 : options_.top_k && options_.top_k < 1000 ? options_.top_k : 1000;
  candidates_.clear();
  if (!candidates_.reserve(keep + 1)) [[unlikely]] return kNoToken;
  for (TokenId t = 0; t < logits.size(); ++t) {
    const uint64_t n = candidates_.count();
    if (!(logits[t] > -3e38f) || (n == keep && logits[t] <= candidates_[n - 1].value && !(penalize && options_.repeat_penalty < 1))) continue;
    const float v = value_of(t);
    if (n == keep && v <= candidates_[n - 1].value) continue;
    uint64_t at = n;
    while (at > 0 && candidates_[at - 1].value < v) --at;
    if (n == keep) candidates_.remove_at(n - 1);
    if (!candidates_.insert(at, Candidate{v, t})) [[unlikely]] return kNoToken;
  }
  if (candidates_.count() == 0) [[unlikely]] return kNoToken;
  if (greedy) return candidates_[0].token;
  const float most = candidates_[0].value;
  double sum = 0;
  for (Candidate& c : candidates_.view()) sum += c.value = static_cast<float>(fmath::exp(static_cast<double>((c.value - most) / options_.temperature)));
  double taken = 0;
  uint64_t count = 0;
  for (const Candidate& c : candidates_.view()) {
    if (count && (taken >= options_.top_p * sum || c.value < options_.min_p)) break;
    taken += c.value;
    ++count;
  }
  double target = random() * taken;
  for (uint64_t i = 0; i + 1 < count; ++i) {
    target -= candidates_[i].value;
    if (target < 0) return candidates_[i].token;
  }
  return candidates_[count - 1].token;
}

}  // namespace ai
