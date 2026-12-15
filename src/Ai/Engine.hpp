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

// Runs a language model: tokens in, how likely each token of the vocabulary comes next out. The model's file stays where it is and its weights are brought to
// the device as they are needed (WeightStore.hpp), so a model may be larger than the device's memory, and larger than RAM.
//
// One Engine is one conversation: what it has read stays in its cache of keys and values, and only new tokens cost time. Not for use from several threads at
// once, except cancelling.
#pragma once
#include "Ai/Tokenizer.hpp"
#include "Ai/WeightStore.hpp"

namespace ai {

struct EngineOptions {
  uint32_t context = 4096;         // tokens the conversation may have; less if the model was trained with less
  uint64_t device_memory = 0;      // bytes the model, its cache and its working memory may take on the device; 0: what the device says it has, less a reserve
  uint64_t host_memory = 0;        // bytes of RAM for copies of weights that do not fit on the device; 0: none
  uint32_t batch = 64;             // tokens of a prompt read at once
};

class Engine {
 public:
  Engine(allocators::IAllocator& allocator, ITensorDevice& device);
  ~Engine();
  Engine(const Engine&) = delete;
  Engine& operator=(const Engine&) = delete;

  struct Loading {
    ArrayView<const uint32_t> expert_usage;                        // expert_usage() of an earlier session
    void (*progress)(void* context, uint32_t permille) = nullptr;
    void* context = nullptr;
    const bool* cancel = nullptr;
  };
  // `source` must outlive this. Once only. False with *error (plain words).
  [[nodiscard]] bool load(IModelSource& source, const EngineOptions& options, const Loading& loading, String* error);

  // Reads `tokens` behind those read so far. Afterwards logits() says what may come next. False if the context is full (position() + tokens > context()),
  // `cancel` was set, or the device failed: position() then is what has been read for good.
  [[nodiscard]] bool read(ArrayView<const TokenId> tokens, const bool* cancel);
  // The same for what is no word: vectors of shape().width floats each (a MediaEncoder's), in place of tokens. `together`: they see each other, later ones too
  // (Gemma's pictures); they are then read at once, so there may be at most batch() of them.
  [[nodiscard]] bool read_values(ArrayView<const float> values, bool together, const bool* cancel);
  uint32_t batch() const { return batch_; }
  ArrayView<const float> logits() const { return logits_; }
  uint32_t position() const { return position_; }
  uint32_t context() const { return context_; }
  // Forgets everything from `position` on.
  void rewind(uint32_t position) { position_ = position < position_ ? position : position_; }

  const GgufFile& file() const { return file_; }
  const Tokenizer& tokenizer() const { return tokenizer_; }
  const ModelShape& shape() const { return shape_; }
  ITensorDevice& device() const { return device_; }
  WeightStoreStatus weights_status() const { return store_.status(); }
  ArrayView<const uint32_t> expert_usage() const { return store_.usage(); }

 private:
  // The working memory on the device, each for `batch_` tokens.
  enum Scratch : uint32_t { kState, kNormed, kQueries, kKeys, kValues, kAttended, kGates, kUps, kResult, kTurns, kWindowTurns, kLogits, kRouting, kIndex, kShares, kPicked, kScratchCount };

  bool make_buffers(const EngineOptions& options, uint64_t* left);
  bool read_batch(uint32_t count, bool want_logits, const bool* cancel);      // kState holds their vectors
  bool embed(ArrayView<const TokenId> tokens);
  bool set_turns(Scratch to, uint32_t count);
  void attention(uint32_t layer, uint32_t count);      // (of kState, at the positions from position_ on)
  void feed_forward(uint32_t layer, uint32_t count);
  bool mixture(uint32_t layer, uint32_t count);
  bool run_experts(uint32_t layer, uint32_t count, ArrayView<const uint32_t> experts, ArrayView<const uint32_t> first, ArrayView<const uint32_t> uses);
  void add_result(LayerTensor post_norm, uint32_t layer, uint32_t count);
  Floats scratch(Scratch which) const { return Floats{scratch_[which], 0}; }

  allocators::IAllocator& allocator_;
  ITensorDevice& device_;
  GgufFile file_;
  Tokenizer tokenizer_;
  ModelShape shape_;
  WeightStore store_;
  const TensorInfo* embedding_ = nullptr;
  ByteView embedding_host_;            // the embedding in RAM, if there was room
  ByteView embedding_row_;
  BufferId scratch_[kScratchCount] = {};
  List<AttentionLayout> caches_;
  List<float> rope_factors_;           // what each pair's angle is divided by; empty: nothing
  ArrayView<float> host_;              // values on their way to or from the device
  ArrayView<float> logits_;
  uint32_t position_ = 0, context_ = 0, batch_ = 0;
  bool loaded_ = false, together_ = false;
};

}  // namespace ai
