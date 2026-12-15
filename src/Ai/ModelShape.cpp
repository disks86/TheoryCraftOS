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

#include "Ai/ModelShape.hpp"
#include "Math/FloatMath.hpp"

namespace ai {

namespace {

struct Architecture {
  const char* name;
  bool neighbours;       // how rotary positions pair numbers
  bool normalized;       // mixture of experts: the chosen shares are made to add up to 1
};
constexpr Architecture kArchitectures[] = {
    {"llama", true, true},     {"qwen2", false, true},  {"qwen3", false, true},      {"qwen2moe", false, false}, {"qwen3moe", false, true},
    {"granite", true, true},   {"granitemoe", true, true}, {"olmoe", false, false}, {"gemma3", false, true},    {"phi3", false, true},
};

const Architecture* find_architecture(StringView name) {
  for (const Architecture& a : kArchitectures)
    if (name == a.name) return &a;
  return nullptr;
}

}  // namespace

bool architecture_supported(StringView architecture) { return find_architecture(architecture) != nullptr; }

bool read_model_shape(const GgufFile& file, ModelShape* shape, String* error) {
  const StringView name = file.text("general.architecture");
  const Architecture* architecture = find_architecture(name);
  if (!architecture) {
    (void)(error->assign("Models of the kind \"") && error->append(name) && error->append("\" are not supported."));
    return false;
  }
  String key(error->allocator());
  bool keys_ok = true;
  const auto named = [&](StringView what) {
    keys_ok = keys_ok && key.assign(name) && key.append(".") && key.append(what);
    return key.view();
  };
  const auto integer = [&](StringView what, uint32_t fallback) {
    const uint64_t n = file.integer(named(what), fallback);
    return n > 0xFFFFFFFFu ? 0u : static_cast<uint32_t>(n);
  };
  const auto number = [&](StringView what, double fallback) { return file.number(named(what), fallback); };
  ModelShape s;
  s.layers = integer("block_count", 0);
  s.width = integer("embedding_length", 0);
  s.context = integer("context_length", 0);
  s.heads = integer("attention.head_count", 0);
  s.kv_heads = integer("attention.head_count_kv", s.heads);
  s.head_width = integer("attention.key_length", s.heads ? s.width / s.heads : 0);
  s.feed_forward = integer("feed_forward_length", 0);
  s.vocabulary = static_cast<uint32_t>(file.array("tokenizer.ggml.tokens").count());
  s.experts = integer("expert_count", 0);
  s.experts_used = integer("expert_used_count", 0);
  s.expert_feed_forward = integer("expert_feed_forward_length", s.feed_forward);
  s.shared_feed_forward = integer("expert_shared_feed_forward_length", s.feed_forward);
  s.experts_normalized = architecture->normalized;
  s.norm_epsilon = static_cast<float>(number("attention.layer_norm_rms_epsilon", 1e-5));
  s.rope_neighbours = architecture->neighbours;
  s.rope_width = integer("rope.dimension_count", s.head_width);
  s.rope_base = number("rope.freq_base", 10000);
  const StringView scaling = file.text(named("rope.scaling.type"));
  if (scaling == "linear" || (scaling.empty() && file.has(named("rope.scale_linear")))) s.rope_scale = 1 / number("rope.scaling.factor", number("rope.scale_linear", 1));
  s.original_context = integer("rope.scaling.original_context_length", 0);
  // (YaRN stretches a model beyond the context it was trained with: not done here, so the model keeps to that)
  if (scaling == "yarn" && s.original_context && s.original_context < s.context) s.context = s.original_context;
  s.attention_scale = static_cast<float>(1 / fmath::sqrt(s.head_width));
  if (name == "granite" || name == "granitemoe") {
    s.embedding_scale = static_cast<float>(number("embedding_scale", 1));
    s.residual_scale = static_cast<float>(number("residual_scale", 1));
    s.logit_scale = static_cast<float>(1 / number("logit_scale", 1));
    s.attention_scale = static_cast<float>(number("attention.scale", s.attention_scale));
  } else if (name == "gemma3") {
    s.embedding_scale = static_cast<float>(fmath::sqrt(s.width));
    s.activation = Activation::Gelu;
    s.window = integer("attention.sliding_window", 0);
    s.window_period = 6;
    // (the 27B model, the one with 62 layers, scales by the width per head instead of the head's own width)
    if (s.layers == 62 && s.heads) s.attention_scale = static_cast<float>(1 / fmath::sqrt(static_cast<double>(s.width) / s.heads));
  } else if (name == "phi3") {
    s.rope_magnitude = number("rope.scaling.attn_factor", 1);
    s.window = integer("attention.sliding_window", 0);
    if (s.window >= s.context) s.window = 0;
  }
  if (!keys_ok) [[unlikely]] {
    (void)error->assign("There is not enough memory to read the model.");
    return false;
  }
  const bool numbers_ok = s.layers - 1 < 1024 && s.width - 1 < 65536 && s.heads - 1 < 1024 && s.kv_heads - 1 < s.heads && s.heads % (s.kv_heads ? s.kv_heads : 1) == 0 &&
                          s.head_width - 1 < 4096 && s.head_width % 2 == 0 && s.rope_width <= s.head_width && s.rope_width % 2 == 0 && s.rope_width > 0 &&
                          s.vocabulary - 1 < (1u << 24) && s.context > 0 && s.experts <= 1024 && s.experts_used <= s.experts && (s.experts == 0 || s.experts_used > 0) &&
                          (s.feed_forward - 1 < (1u << 20) || s.experts) && s.rope_base > 1 && s.rope_scale > 0 && s.norm_epsilon >= 0;
  if (!numbers_ok) [[unlikely]] {
    (void)error->assign("The model file is damaged: its sizes make no sense.");
    return false;
  }
  *shape = s;
  return true;
}

}  // namespace ai
