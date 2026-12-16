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

// Makes small model files for the tests of the assistant, in memory.
//   ModelWriter         writes GGUF: named values and tensors, as the format's description has them (docs/gguf.md of the ggml project)
//   random_model()      a transformer of any of the supported shapes with random weights: for comparing one way to compute with another
//   encoder_model()     the part of a model that sees or hears, with random weights
//   scripted_model()    one whose answers are known beforehand: every token is followed by a fixed next one (the weights are a table), and its chat template
//                       picks the token the answer starts from by what the last message says. So a whole conversation with tools can be tried.
#pragma once
#include <math.h>
#include <stdint.h>
#include <string.h>
#include <map>
#include <random>
#include <string>
#include <utility>
#include <vector>

namespace ai_test {

class ModelWriter {
 public:
  void text(const std::string& key, const std::string& value) { head(key, 8), string(values_, value); }
  void integer(const std::string& key, uint32_t value) { head(key, 4), number(values_, value); }
  void real(const std::string& key, float value) { head(key, 6), number(values_, value); }
  void boolean(const std::string& key, bool value) { head(key, 7), values_.push_back(static_cast<char>(value)); }
  void texts(const std::string& key, const std::vector<std::string>& list) {
    head(key, 9), number(values_, uint32_t{8}), number(values_, uint64_t{list.size()});
    for (const std::string& s : list) string(values_, s);
  }
  template <class T>
  void numbers(const std::string& key, uint32_t type, const std::vector<T>& list) {
    head(key, 9), number(values_, type), number(values_, uint64_t{list.size()});
    for (const T n : list) number(values_, n);
  }
  // `type` as in the file; `data` in that type.
  void tensor(const std::string& name, std::vector<uint64_t> dimensions, uint32_t type, const std::string& data) {
    ++tensors_count_;
    string(tensors_, name), number(tensors_, static_cast<uint32_t>(dimensions.size()));
    for (const uint64_t d : dimensions) number(tensors_, d);
    number(tensors_, type), number(tensors_, uint64_t{data_.size()});
    data_ += data;
    data_.resize((data_.size() + 31) / 32 * 32);
  }
  void tensor(const std::string& name, std::vector<uint64_t> dimensions, const std::vector<float>& data) {
    tensor(name, std::move(dimensions), 0, std::string(reinterpret_cast<const char*>(data.data()), data.size() * 4));
  }
  std::string file() const {
    std::string out = "GGUF";
    number(out, uint32_t{3}), number(out, tensors_count_), number(out, values_count_);
    out += values_ + tensors_;
    out.resize((out.size() + 31) / 32 * 32);
    return out + data_;
  }

 private:
  void head(const std::string& key, uint32_t type) { ++values_count_, string(values_, key), number(values_, type); }
  template <class T>
  static void number(std::string& out, T n) { out.append(reinterpret_cast<const char*>(&n), sizeof(n)); }
  static void string(std::string& out, const std::string& s) { number(out, uint64_t{s.size()}), out += s; }
  uint64_t values_count_ = 0, tensors_count_ = 0;
  std::string values_, tensors_, data_;
};

// The 256 bytes, then `more`: a vocabulary of the sentence kind.
inline void byte_vocabulary(ModelWriter& w, const std::vector<std::pair<std::string, int32_t>>& more, uint32_t* size) {
  std::vector<std::string> tokens;
  std::vector<int32_t> types;
  std::vector<float> scores;
  char name[8];
  for (int b = 0; b < 256; ++b) snprintf(name, sizeof(name), "<0x%02X>", b), tokens.push_back(name), types.push_back(6);
  for (const auto& m : more) tokens.push_back(m.first), types.push_back(m.second);
  while (tokens.size() % 32) tokens.push_back("<unused" + std::to_string(tokens.size()) + ">"), types.push_back(5);
  for (uint64_t i = 0; i < tokens.size(); ++i) scores.push_back(-static_cast<float>(i));
  *size = static_cast<uint32_t>(tokens.size());
  w.text("tokenizer.ggml.model", "llama"), w.texts("tokenizer.ggml.tokens", tokens), w.numbers("tokenizer.ggml.token_type", 5, types), w.numbers("tokenizer.ggml.scores", 6, scores);
  w.boolean("tokenizer.ggml.add_bos_token", false), w.boolean("tokenizer.ggml.add_space_prefix", false);
}

struct RandomShape {
  const char* architecture = "llama";
  uint32_t layers = 3, width = 64, heads = 4, kv_heads = 2, head_width = 16, feed_forward = 128, experts = 0, experts_used = 0;
  bool query_norms = false, biases = false, eight_bits = false;      // eight_bits: matrices as Q8_0, else as F32
  float yarn = 0;      // stretched so many times, from a context of 64
};

inline std::string random_model(const RandomShape& s, uint32_t seed = 1) {
  ModelWriter w;
  std::mt19937 random(seed);
  std::normal_distribution<float> normal(0, 1);
  const std::string a = s.architecture;
  uint32_t vocabulary = 0;
  w.text("general.architecture", a), w.text("general.name", "Random");
  w.integer(a + ".block_count", s.layers), w.integer(a + ".embedding_length", s.width), w.integer(a + ".context_length", 512), w.integer(a + ".attention.head_count", s.heads);
  w.integer(a + ".attention.head_count_kv", s.kv_heads), w.integer(a + ".attention.key_length", s.head_width), w.integer(a + ".feed_forward_length", s.feed_forward);
  w.real(a + ".attention.layer_norm_rms_epsilon", 1e-5f);
  if (s.yarn > 0) w.text(a + ".rope.scaling.type", "yarn"), w.real(a + ".rope.scaling.factor", s.yarn), w.integer(a + ".rope.scaling.original_context_length", 64);
  if (s.experts) w.integer(a + ".expert_count", s.experts), w.integer(a + ".expert_used_count", s.experts_used), w.integer(a + ".expert_feed_forward_length", s.feed_forward);
  byte_vocabulary(w, {{"</s>", 3}}, &vocabulary);
  const auto values = [&](uint64_t n, float scale) {
    std::vector<float> v(n);
    for (float& x : v) x = normal(random) * scale;
    return v;
  };
  const auto matrix = [&](const std::string& name, uint32_t columns, uint32_t rows, uint32_t deep = 0) {
    const std::vector<float> v = values(uint64_t{columns} * rows * (deep ? deep : 1), 1 / sqrtf(static_cast<float>(columns)));
    std::vector<uint64_t> dimensions{columns, rows};
    if (deep) dimensions.push_back(deep);
    if (!s.eight_bits) return w.tensor(name, dimensions, v);
    std::string blocks;      // Q8_0: a half-precision scale and 32 signed bytes
    for (uint64_t i = 0; i < v.size(); i += 32) {
      const _Float16 step = static_cast<_Float16>(1.0 / 64 / sqrtf(static_cast<float>(columns)) * 3);
      blocks.append(reinterpret_cast<const char*>(&step), 2);
      for (uint64_t k = 0; k < 32; ++k) {
        const float q = roundf(v[i + k] / static_cast<float>(step));
        blocks.push_back(static_cast<char>(static_cast<int8_t>(q > 127 ? 127 : q < -127 ? -127 : q)));
      }
    }
    w.tensor(name, dimensions, 8, blocks);
  };
  const auto vector = [&](const std::string& name, uint32_t n, float middle, float spread) {
    std::vector<float> v = values(n, spread);
    for (float& x : v) x += middle;
    w.tensor(name, {n}, v);
  };
  matrix("token_embd.weight", s.width, vocabulary);
  for (uint32_t l = 0; l < s.layers; ++l) {
    const std::string b = "blk." + std::to_string(l) + ".";
    vector(b + "attn_norm.weight", s.width, 1, 0.1f), vector(b + "ffn_norm.weight", s.width, 1, 0.1f);
    matrix(b + "attn_q.weight", s.width, s.heads * s.head_width), matrix(b + "attn_k.weight", s.width, s.kv_heads * s.head_width), matrix(b + "attn_v.weight", s.width, s.kv_heads * s.head_width);
    matrix(b + "attn_output.weight", s.heads * s.head_width, s.width);
    if (s.biases) vector(b + "attn_q.bias", s.heads * s.head_width, 0, 0.1f), vector(b + "attn_k.bias", s.kv_heads * s.head_width, 0, 0.1f), vector(b + "attn_v.bias", s.kv_heads * s.head_width, 0, 0.1f);
    if (s.query_norms) vector(b + "attn_q_norm.weight", s.head_width, 1, 0.1f), vector(b + "attn_k_norm.weight", s.head_width, 1, 0.1f);
    if (s.experts) {
      matrix(b + "ffn_gate_inp.weight", s.width, s.experts);
      matrix(b + "ffn_gate_exps.weight", s.width, s.feed_forward, s.experts), matrix(b + "ffn_up_exps.weight", s.width, s.feed_forward, s.experts), matrix(b + "ffn_down_exps.weight", s.feed_forward, s.width, s.experts);
    } else {
      matrix(b + "ffn_gate.weight", s.width, s.feed_forward), matrix(b + "ffn_up.weight", s.width, s.feed_forward), matrix(b + "ffn_down.weight", s.feed_forward, s.width);
    }
  }
  vector("output_norm.weight", s.width, 1, 0.1f);
  matrix("output.weight", s.width, vocabulary);
  return w.file();
}

struct EncoderShape {
  std::string kind = "idefics3";      // or "gemma3", "ultravox"
  uint32_t layers = 3, width = 32, heads = 2, inner = 64, out = 96;
  uint32_t side = 32, patch = 8, merge = 2;                  // pictures
  uint32_t bands = 8, positions = 20, stack = 3, middle = 48;      // sound
  bool sound() const { return kind == "ultravox"; }
};

// The file; `values` (may be null) gets the tensors' numbers by name.
inline std::string encoder_model(const EncoderShape& s, uint32_t seed = 1, std::map<std::string, std::vector<float>>* values = nullptr) {
  ModelWriter w;
  std::mt19937 random(seed);
  std::normal_distribution<float> normal(0, 1);
  const std::string a = s.sound() ? "clip.audio." : "clip.vision.", t = s.sound() ? "a." : "v.";
  const auto put = [&](const std::string& name, std::vector<uint64_t> dimensions, float middle, float spread) {
    uint64_t n = 1;
    for (const uint64_t d : dimensions) n *= d;
    std::vector<float> v(n);
    for (float& x : v) x = middle + normal(random) * spread;
    w.tensor(name, dimensions, v);
    if (values) (*values)[name] = v;
  };
  const auto matrix = [&](const std::string& name, uint32_t columns, uint32_t rows) { put(name, {columns, rows}, 0, 1 / sqrtf(static_cast<float>(columns))); };
  w.text("general.architecture", "clip"), w.text("clip.projector_type", s.kind);
  w.integer(a + "embedding_length", s.width), w.integer(a + "feed_forward_length", s.inner), w.integer(a + "block_count", s.layers), w.integer(a + "attention.head_count", s.heads);
  w.real(a + "attention.layer_norm_epsilon", 1e-5f);
  if (s.sound()) {
    w.integer(a + "num_mel_bins", s.bands), w.integer(a + "projector.stack_factor", s.stack);
    put("a.conv1d.1.weight", {3, s.bands, s.width}, 0, 0.2f), put("a.conv1d.1.bias", {1, s.width}, 0, 0.1f), put("a.conv1d.2.weight", {3, s.width, s.width}, 0, 0.1f), put("a.conv1d.2.bias", {1, s.width}, 0, 0.1f);
    put("a.position_embd.weight", {s.width, s.positions}, 0, 0.3f);
    put("mm.a.norm_pre.weight", {s.width * s.stack}, 1, 0.1f), put("mm.a.norm_mid.weight", {s.middle / 2}, 1, 0.1f);
    matrix("mm.a.mlp.1.weight", s.width * s.stack, s.middle), matrix("mm.a.mlp.2.weight", s.middle / 2, s.out);
  } else {
    w.integer(a + "image_size", s.side), w.integer(a + "patch_size", s.patch), w.integer(a + "projector.scale_factor", s.merge);
    w.numbers<float>(a + "image_mean", 6, {0.4f, 0.5f, 0.6f}), w.numbers<float>(a + "image_std", 6, {0.5f, 0.25f, 0.3f});
    put("v.patch_embd.weight", {s.patch, s.patch, 3, s.width}, 0, 0.1f), put("v.patch_embd.bias", {s.width}, 0, 0.1f);
    put("v.position_embd.weight", {s.width, (s.side / s.patch) * (s.side / s.patch)}, 0, 0.3f);
    if (s.kind == "gemma3") put("mm.soft_emb_norm.weight", {s.width}, 1, 0.1f), matrix("mm.input_projection.weight", s.out, s.width);
    else matrix("mm.model.fc.weight", s.width * s.merge * s.merge, s.out);
  }
  for (uint32_t l = 0; l < s.layers; ++l) {
    const std::string b = t + "blk." + std::to_string(l) + ".", up = s.sound() ? "ffn_up" : "ffn_down", down = s.sound() ? "ffn_down" : "ffn_up";      // (the names as they are in real files)
    for (const char* norm : {"ln1", "ln2"}) put(b + norm + ".weight", {s.width}, 1, 0.1f), put(b + norm + ".bias", {s.width}, 0, 0.1f);
    for (const char* m : {"attn_q", "attn_k", "attn_v", "attn_out"}) {
      matrix(b + m + ".weight", s.width, s.width);
      if (!s.sound() || std::string(m) != "attn_k") put(b + m + ".bias", {s.width}, 0, 0.1f);
    }
    matrix(b + up + ".weight", s.width, s.inner), put(b + up + ".bias", {s.inner}, 0, 0.1f), matrix(b + down + ".weight", s.inner, s.width), put(b + down + ".bias", {s.width}, 0, 0.1f);
  }
  put(t + "post_ln.weight", {s.width}, 1, 0.1f), put(t + "post_ln.bias", {s.width}, 0, 0.1f);
  return w.file();
}

// What the scripted model does, by a word in the last message:
//   "calc"   calls calculate with 6*7       "write"  calls write_file (/Desktop/Documents/made.txt)      "open"  calls open_application (Calculator)
//   "click"  calls click_control (the 7 of the Calculator) and then write_file
//   "look"   calls list_controls for the Assistant's own window
//   "page"   calls read_web_page            "broken" calls a tool with damaged arguments                 "forever" says "la " until it is stopped
//   "empty"  says nothing
//   "think"  thinks first, then answers     (a tool's answer) "The tool has answered."                  anything else: "Hello there, how are you?"
inline std::string scripted_model() {
  ModelWriter w;
  const std::string call = "<tool_call>", end = "</tool_call>";
  const std::vector<std::pair<std::string, std::vector<std::string>>> scripts = {
      {"<|assistant|>", {"Hello ", "there, ", "how are **you**?"}},
      {"<|after|>", {"The tool ", "has answered."}},
      {"<|calc|>", {"Let me see. ", call + "{\"name\": \"calculate\", \"arguments\": {\"expression\": \"6*7\"}}" + end}},
      {"<|write|>", {call + "{\"name\": \"write_file\", \"arguments\": {\"path\": \"/Desktop/Documents/made.txt\", \"content\": \"made by a model\"}}" + end}},
      {"<|open|>", {call + "{\"name\": \"open_application\", \"arguments\": {\"name\": \"Calculator\"}}" + end}},
      {"<|click|>", {call + "{\"name\": \"click_control\", \"arguments\": {\"window\": \"Calculator\", \"control\": \"7\"}}" + end,
                     call + "{\"name\": \"write_file\", \"arguments\": {\"path\": \"/Desktop/Documents/made.txt\", \"content\": \"made\"}}" + end}},
      {"<|look|>", {call + "{\"name\": \"list_controls\", \"arguments\": {\"window\": \"Assistant\"}}" + end}},
      {"<|page|>", {call + "{\"name\": \"read_web_page\", \"arguments\": {\"url\": \"https://example.com/\"}}" + end}},
      {"<|broken|>", {call + "{\"name\": \"calculate\", \"arguments\": " + end}},
      {"<|think|>", {"<think>", "Hmm, hmm.", "</think>", "I have thought."}},
      {"<|forever|>", {"la "}},
      {"<|empty|>", {}},
  };
  std::vector<std::pair<std::string, int32_t>> more = {{"<|im_end|>", 3}, {"<|user|>", 3}, {"<|system|>", 3}, {"<|tool|>", 3}, {"<|tools|>", 3}};
  std::vector<std::pair<uint32_t, uint32_t>> follows;
  for (const auto& s : scripts) {
    uint32_t last = 256 + static_cast<uint32_t>(more.size());
    more.push_back({s.first, 3});
    for (const std::string& part : s.second) {
      const uint32_t id = 256 + static_cast<uint32_t>(more.size());
      more.push_back({part, 4});
      follows.push_back({last, id});
      last = id;
    }
    follows.push_back({last, s.first == "<|forever|>" ? last : 256});
  }
  uint32_t vocabulary = 0;
  byte_vocabulary(w, more, &vocabulary);
  const uint32_t width = vocabulary;
  w.text("general.architecture", "llama"), w.text("general.name", "Scripted");
  w.integer("llama.block_count", 1), w.integer("llama.embedding_length", width), w.integer("llama.context_length", 4096), w.integer("llama.attention.head_count", 1);
  w.integer("llama.attention.key_length", 8), w.integer("llama.feed_forward_length", 4), w.real("llama.attention.layer_norm_rms_epsilon", 1e-6f);
  w.integer("tokenizer.ggml.eos_token_id", 256);
  std::string pick;
  for (const char* word : {"calc", "write", "open", "click", "look", "page", "broken", "think", "forever", "empty"}) pick += std::string("{%- elif '") + word + "' in last.content %}{{ '<|" + word + "|>' }}";
  w.text("tokenizer.chat_template",
         "{%- if tools %}{{ '<|tools|>' }}{{ tools | length }}{%- endif %}{%- for m in messages %}{{ '<|' + m.role + '|>' }}{{ m.content }}"
         "{%- if m.tool_calls %}{% for c in m.tool_calls %}{{ c.function.name }}{% endfor %}{%- endif %}{{ '<|im_end|>' }}{%- endfor %}"
         "{%- set last = messages[-1] %}{%- if last.role == 'tool' %}{{ '<|after|>' }}" + pick + "{%- else %}{{ '<|assistant|>' }}{%- endif %}");
  std::vector<float> same(uint64_t{width} * width), next(uint64_t{width} * width);
  for (uint32_t i = 0; i < width; ++i) same[uint64_t{i} * width + i] = 1;
  for (const auto& f : follows) next[uint64_t{f.second} * width + f.first] = 2;
  const auto zeros = [&](const char* name, uint32_t columns, uint32_t rows) { w.tensor(name, {columns, rows}, std::vector<float>(uint64_t{columns} * rows)); };
  w.tensor("token_embd.weight", {width, vocabulary}, same);
  w.tensor("blk.0.attn_norm.weight", {width}, std::vector<float>(width, 1)), w.tensor("blk.0.ffn_norm.weight", {width}, std::vector<float>(width, 1));
  zeros("blk.0.attn_q.weight", width, 8), zeros("blk.0.attn_k.weight", width, 8), zeros("blk.0.attn_v.weight", width, 8), zeros("blk.0.attn_output.weight", 8, width);
  zeros("blk.0.ffn_gate.weight", width, 4), zeros("blk.0.ffn_up.weight", width, 4), zeros("blk.0.ffn_down.weight", 4, width);
  w.tensor("output_norm.weight", {width}, std::vector<float>(width, 1)), w.tensor("output.weight", {width, vocabulary}, next);
  return w.file();
}

}  // namespace ai_test
