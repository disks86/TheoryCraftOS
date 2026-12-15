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

// What kind of transformer a model file holds, and how big its parts are.
#pragma once
#include "Ai/Gguf.hpp"
#include "Ai/ITensorDevice.hpp"

namespace ai {

struct ModelShape {
  uint32_t layers = 0, width = 0, vocabulary = 0, context = 0;      // context: how many tokens the model was trained to look back
  uint32_t heads = 0, kv_heads = 0, head_width = 0;
  uint32_t feed_forward = 0;
  uint32_t experts = 0, experts_used = 0, expert_feed_forward = 0, shared_feed_forward = 0;      // mixture of experts; 0: none
  bool experts_normalized = true;      // the chosen experts' shares add up to 1
  float norm_epsilon = 1e-5f;
  float embedding_scale = 1, residual_scale = 1, logit_scale = 1;
  float attention_scale = 0;           // of a query's product with a key
  Activation activation = Activation::Silu;
  // Positions: pairs of a head's numbers turn by position * base^(-2i / rope_width) * rope_scale.
  uint32_t rope_width = 0;
  bool rope_neighbours = false;
  double rope_base = 10000, rope_scale = 1, rope_magnitude = 1;
  uint32_t original_context = 0;       // (Phi 3: beyond this context its long factors are used)
  // YaRN: a model read on beyond the context it was trained with. Pairs that turn often within it keep their speed (their near neighbours tell enough), the
  // slow ones turn stretch times slower, and those between, from yarn_first to yarn_last, are blended.
  double yarn_stretch = 0;             // 0: not used
  double yarn_first = 0, yarn_last = 0;
  // Gemma 3: most layers see only the last `window` tokens and turn by another base; each window_period-th sees everything.
  uint32_t window = 0, window_period = 0;
  double window_rope_base = 10000;

  // How far pair i of a head turns from one position to the next, in radians (without the factors some models keep in a tensor).
  double turn_speed(uint32_t pair) const;
  bool sees_everything(uint32_t layer) const { return window == 0 || (window_period && (layer + 1) % window_period == 0); }
};

// Whether the engine can run models of this architecture (general.architecture, also the family model registries give).
bool architecture_supported(StringView architecture);
// False with *error (plain words) if the model is of a kind that cannot be run or its numbers make no sense.
[[nodiscard]] bool read_model_shape(const GgufFile& file, ModelShape* shape, String* error);

}  // namespace ai
