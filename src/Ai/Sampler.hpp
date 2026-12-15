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

// Picks the next token from what the model thinks of each.
#pragma once
#include "Ai/Tokenizer.hpp"

namespace ai {

struct SamplerOptions {
  float temperature = 0.7f;      // 0: always the likeliest
  uint32_t top_k = 40;           // only the k likeliest (0: all)
  float top_p = 0.95f;           // only the likeliest that together make up this much
  float min_p = 0.0f;            // only those at least this fraction as likely as the likeliest
  float repeat_penalty = 1.0f;   // tokens among the last ones are made less likely by this factor
  uint32_t repeat_last = 64;
};

class Sampler {
 public:
  Sampler(allocators::IAllocator& allocator, const SamplerOptions& options, uint64_t seed) : options_(options), state_(seed), candidates_(allocator) {}
  // `recent`: the conversation's last tokens (for the penalty). kNoToken if memory ran out or the model's answer is no number.
  TokenId pick(ArrayView<const float> logits, ArrayView<const TokenId> recent);

 private:
  struct Candidate {
    float value;
    TokenId token;
  };
  double random();

  SamplerOptions options_;
  uint64_t state_;
  List<Candidate> candidates_;
};

}  // namespace ai
