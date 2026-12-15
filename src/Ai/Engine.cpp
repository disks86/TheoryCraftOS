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

#include "Ai/Engine.hpp"
#include "Math/FloatMath.hpp"
#include "Utility/AllocatedView.hpp"

namespace ai {

namespace {
constexpr uint32_t kMaxBatch = 512;

ByteView float_bytes(ArrayView<float> f) { return f.cast<uint8_t>(); }
// The bits of numbers that go to the device among floats.
float as_float_bits(uint32_t n) { return __builtin_bit_cast(float, n); }
}  // namespace

Engine::Engine(allocators::IAllocator& allocator, ITensorDevice& device)
    : allocator_(allocator), device_(device), file_(allocator), tokenizer_(allocator), store_(allocator, device), caches_(allocator), rope_factors_(allocator) {}

Engine::~Engine() {
  for (const BufferId b : scratch_) device_.destroy_buffer(b);
  for (const AttentionLayout& c : caches_.view()) device_.destroy_buffer(c.keys), device_.destroy_buffer(c.values);
  release_view(allocator_, embedding_host_);
  release_view(allocator_, embedding_row_);
  release_view(allocator_, host_);
  release_view(allocator_, logits_);
}

// The cache and the working memory. *left: what remains of the device's memory for the weights.
bool Engine::make_buffers(const EngineOptions& options, uint64_t* left) {
  const ModelShape& s = shape_;
  const uint64_t all = options.device_memory ? options.device_memory : device_.memory_bytes() - device_.memory_bytes() / 8;
  uint64_t used = 0;
  const auto make = [&](uint64_t bytes, bool readable = false) {
    const BufferId b = bytes <= all - used ? device_.create_buffer(bytes, readable) : 0;
    used += b ? bytes : 0;
    return b;
  };
  for (uint32_t l = 0; l < s.layers; ++l) {
    AttentionLayout c;
    c.heads = s.heads, c.kv_heads = s.kv_heads, c.head_width = s.head_width, c.capacity = context_;
    const uint64_t bytes = uint64_t{s.kv_heads} * s.head_width * context_ * 2;
    c.keys = make(bytes), c.values = make(bytes);
    if (!caches_.push_back(c)) [[unlikely]] {
      device_.destroy_buffer(c.keys), device_.destroy_buffer(c.values);
      return false;
    }
    if (!c.keys || !c.values) return false;
  }
  const uint64_t q_width = uint64_t{s.heads} * s.head_width, kv_width = uint64_t{s.kv_heads} * s.head_width;
  uint64_t inner = s.experts ? s.expert_feed_forward : s.feed_forward;
  inner = s.experts && s.shared_feed_forward > inner ? s.shared_feed_forward : inner;
  uint64_t floats[kScratchCount] = {};
  floats[kState] = floats[kNormed] = floats[kResult] = s.width;
  floats[kQueries] = floats[kAttended] = q_width, floats[kKeys] = floats[kValues] = kv_width;
  floats[kGates] = floats[kUps] = inner;
  floats[kTurns] = s.head_width, floats[kWindowTurns] = s.window ? s.head_width : 0;
  if (s.experts) floats[kRouting] = s.experts + 1, floats[kIndex] = floats[kShares] = s.experts_used + 1, floats[kPicked] = s.width;
  uint64_t most = s.vocabulary;
  for (uint32_t i = 0; i < kScratchCount; ++i) {
    if (floats[i] == 0) continue;
    most = floats[i] * batch_ > most ? floats[i] * batch_ : most;
    if (!(scratch_[i] = make(floats[i] * batch_ * 4, i == kRouting))) return false;
  }
  if (!(scratch_[kLogits] = make(uint64_t{s.vocabulary} * 4, true))) return false;
  host_ = allocate_view<float>(allocator_, most, 64);
  logits_ = allocate_view<float>(allocator_, s.vocabulary, 64);
  // (a device keeps the attention's scores too: at least one token's, at most all)
  const uint64_t one = uint64_t{s.heads} * (context_ + 8) * 4, own = device_.working_bytes(one, batch_);
  *left = all - used > own ? all - used - own : 0;
  return !host_.empty() && !logits_.empty();
}

bool Engine::load(IModelSource& source, const EngineOptions& options, const Loading& loading, String* error) {
  error->clear();
  const auto no_memory = [&] {
    if (error->empty()) (void)error->assign("There is not enough memory for this model. Use a smaller one or a shorter context.");
    return false;
  };
  if (loaded_) return no_memory();
  loaded_ = true;
  if (!file_.open(source, error) || !read_model_shape(file_, &shape_, error) || !tokenizer_.load(file_, error)) return no_memory();
  context_ = options.context < shape_.context ? options.context : shape_.context;
  context_ = context_ < 8 ? 8 : context_ & ~3u;      // (devices take the cache's positions four at a time)
  batch_ = options.batch == 0 ? 1 : options.batch < kMaxBatch ? options.batch : kMaxBatch;
  batch_ = batch_ < context_ ? batch_ : context_;
  embedding_ = file_.tensor("token_embd.weight");
  if (!embedding_ || embedding_->bytes == 0 || embedding_->columns() != shape_.width || embedding_->rows() != shape_.vocabulary) {
    (void)error->assign(embedding_ && embedding_->bytes == 0 ? "The model's weights are stored in a way that is not supported." : "The model file lacks its embedding table.");
    return false;
  }
  // Llama 3 slows the turning of its slower pairs, Phi 3 of all: by factors in tensors of their own.
  const bool beyond = shape_.original_context && context_ > shape_.original_context;
  const StringView names[] = {"rope_freqs.weight", beyond ? "rope_factors_long.weight" : "rope_factors_short.weight"};
  for (const StringView name : names) {
    const TensorInfo* t = file_.tensor(name);
    if (!t || t->type != TensorType::F32 || t->columns() != shape_.rope_width / 2 || t->bytes != t->columns() * 4) continue;
    rope_factors_.clear();
    for (uint64_t i = 0; i < t->columns(); ++i) {
      float factor = 1;
      if (!source.read(t->offset + i * 4, bytes_of(factor)) || !(factor > 0) || !rope_factors_.push_back(factor)) [[unlikely]] return no_memory();
    }
  }
  uint64_t left = 0;
  if (!make_buffers(options, &left)) return no_memory();
  // The embedding is only looked up in: a copy in RAM if that is no great part of it, else row by row from the file.
  const uint64_t ram = device_.shares_memory() ? left : options.host_memory;
  uint64_t host = options.host_memory;
  embedding_row_ = allocate_view<uint8_t>(allocator_, tensor_row_bytes(embedding_->type, shape_.width));
  if (embedding_row_.empty()) [[unlikely]] return no_memory();
  if (embedding_->bytes <= ram / 4) {
    embedding_host_ = allocate_view<uint8_t>(allocator_, embedding_->bytes, 64);
    if (!embedding_host_.empty()) {
      if (!source.read(embedding_->offset, embedding_host_)) {
        (void)error->assign("The model could not be loaded: its file could not be read.");
        return false;
      }
      if (device_.shares_memory()) left -= embedding_->bytes;
      else host -= embedding_->bytes;
    }
  }
  return store_.open(file_, shape_, WeightStore::Budget{left, host}, loading.expert_usage, loading.progress, loading.context, loading.cancel, error) || no_memory();
}

bool Engine::embed(ArrayView<const TokenId> tokens) {
  const uint32_t width = shape_.width;
  for (uint64_t i = 0; i < tokens.size(); ++i) {
    if (tokens[i] >= shape_.vocabulary) [[unlikely]] return false;
    const uint64_t at = tokens[i] * embedding_row_.size();
    const ArrayView<float> out = host_.subview(i * width, width);
    ConstByteView row = embedding_row_;
    if (!embedding_host_.empty()) row = embedding_host_.subview(at, embedding_row_.size());
    else if (!file_.source().read(embedding_->offset + at, embedding_row_)) [[unlikely]] return false;
    if (!dequantize_row(embedding_->type, row, out)) [[unlikely]] return false;
    for (float& f : out) f *= shape_.embedding_scale;
  }
  return device_.write(scratch_[kState], 0, float_bytes(host_.first(tokens.size() * width)));
}

// The angles of the positions from position_ on, as cosines and sines. The pairs beyond rope_width do not turn.
bool Engine::set_turns(Scratch to, uint32_t count) {
  const uint32_t width = shape_.head_width, pairs = shape_.rope_width / 2;
  for (uint32_t i = 0; i < width / 2; ++i) {
    const double factor = rope_factors_.count() && i < pairs ? static_cast<double>(rope_factors_[i]) : 1.0;
    const double speed = i >= pairs ? 0 : to == kWindowTurns ? fmath::pow(shape_.window_rope_base, -2.0 * i / shape_.rope_width) : shape_.turn_speed(i) / factor;
    const double magnitude = i < pairs ? shape_.rope_magnitude : 1;
    for (uint32_t t = 0; t < count; ++t) {
      const double angle = speed * (position_ + t);
      host_[uint64_t{t} * width + i * 2] = static_cast<float>(fmath::cos(angle) * magnitude);
      host_[uint64_t{t} * width + i * 2 + 1] = static_cast<float>(fmath::sin(angle) * magnitude);
    }
  }
  return device_.write(scratch_[to], 0, float_bytes(host_.first(uint64_t{count} * width)));
}

// state += result, perhaps normalized first.
void Engine::add_result(LayerTensor post_norm, uint32_t layer, uint32_t count) {
  if (store_.has(layer, post_norm)) device_.normalize(store_.floats(layer, post_norm), scratch(kResult), scratch(kResult), shape_.width, count, shape_.norm_epsilon);
  device_.add(scratch(kState), 1, scratch(kResult), shape_.residual_scale, scratch(kState), shape_.width * count);
}

void Engine::attention(uint32_t l, uint32_t count) {
  const ModelShape& s = shape_;
  const AttentionLayout& cache = caches_[l];
  const uint32_t q_width = s.heads * s.head_width, kv_width = s.kv_heads * s.head_width;
  const Floats q = scratch(kQueries), k = scratch(kKeys), v = scratch(kValues);
  device_.normalize(store_.floats(l, LayerTensor::AttentionNorm), scratch(kState), scratch(kNormed), s.width, count, s.norm_epsilon);
  device_.multiply(store_.tensor(l, LayerTensor::Query), scratch(kNormed), q, count);
  device_.multiply(store_.tensor(l, LayerTensor::Key), scratch(kNormed), k, count);
  device_.multiply(store_.tensor(l, LayerTensor::Value), scratch(kNormed), v, count);
  if (store_.has(l, LayerTensor::QueryBias)) device_.add_to_each(store_.floats(l, LayerTensor::QueryBias), q, q_width, count);
  if (store_.has(l, LayerTensor::KeyBias)) device_.add_to_each(store_.floats(l, LayerTensor::KeyBias), k, kv_width, count);
  if (store_.has(l, LayerTensor::ValueBias)) device_.add_to_each(store_.floats(l, LayerTensor::ValueBias), v, kv_width, count);
  const auto norm = [&](LayerTensor which, Floats x, uint32_t width) {      // (of each head, or of all together: as wide as the tensor is)
    if (!store_.has(l, which)) return;
    const uint32_t part = store_.tensor(l, which).columns;
    device_.normalize(store_.floats(l, which), x, x, part, width / part * count, s.norm_epsilon);
  };
  norm(LayerTensor::QueryNorm, q, q_width);
  norm(LayerTensor::KeyNorm, k, kv_width);
  const bool everything = s.sees_everything(l);
  const Floats turns = scratch(s.window_period && !everything ? kWindowTurns : kTurns);
  device_.rotate(q, turns, s.heads, s.head_width, count, s.rope_neighbours);
  device_.rotate(k, turns, s.kv_heads, s.head_width, count, s.rope_neighbours);
  device_.store_keys(cache, k, v, position_, count);
  device_.attend(cache, q, scratch(kAttended), position_, count, everything ? 0 : s.window, s.attention_scale, together_);
  device_.multiply(store_.tensor(l, LayerTensor::Output), scratch(kAttended), scratch(kResult), count);
  if (store_.has(l, LayerTensor::OutputBias)) device_.add_to_each(store_.floats(l, LayerTensor::OutputBias), scratch(kResult), s.width, count);
  add_result(LayerTensor::PostAttentionNorm, l, count);
  device_.normalize(store_.floats(l, LayerTensor::FeedForwardNorm), scratch(kState), scratch(kNormed), s.width, count, s.norm_epsilon);
}

void Engine::feed_forward(uint32_t l, uint32_t count) {
  device_.multiply(store_.tensor(l, LayerTensor::Gate), scratch(kNormed), scratch(kGates), count);
  device_.multiply(store_.tensor(l, LayerTensor::Up), scratch(kNormed), scratch(kUps), count);
  device_.gate(shape_.activation, scratch(kGates), scratch(kUps), scratch(kGates), shape_.feed_forward * count);
  device_.multiply(store_.tensor(l, LayerTensor::Down), scratch(kGates), scratch(kResult), count);
  add_result(LayerTensor::PostFeedForwardNorm, l, count);
}

// The experts one after the other: each for the tokens that chose it. first[i]: where expert i's tokens start in the index, uses[i]: how many.
bool Engine::run_experts(uint32_t l, uint32_t count, ArrayView<const uint32_t> experts, ArrayView<const uint32_t> first, ArrayView<const uint32_t> uses) {
  if (!store_.ready_experts(l, experts, uses)) [[unlikely]] return false;
  device_.begin();
  for (uint64_t i = 0; i < experts.size(); ++i) {
    const uint32_t n = uses[i];
    const Floats index = scratch(kIndex).at(first[i]), shares = scratch(kShares).at(first[i]);
    Floats in = scratch(kNormed);
    if (n != count) {      // (all of them chose it: they are in order already)
      in = scratch(kPicked);
      device_.gather(scratch(kNormed), index, in, shape_.width, n);
    }
    device_.multiply(store_.expert_tensor(l, experts[i], ExpertTensor::Gate), in, scratch(kGates), n);
    device_.multiply(store_.expert_tensor(l, experts[i], ExpertTensor::Up), in, scratch(kUps), n);
    device_.gate(shape_.activation, scratch(kGates), scratch(kUps), scratch(kGates), shape_.expert_feed_forward * n);
    device_.multiply(store_.expert_tensor(l, experts[i], ExpertTensor::Down), scratch(kGates), scratch(kResult), n);
    device_.scatter_add(scratch(kResult), index, shares, scratch(kState), shape_.width, n);
  }
  return device_.finish();
}

// A mixture of experts: the router says which experts each token wants and in which shares. That is decided here, since it says which weights must be on the device.
bool Engine::mixture(uint32_t l, uint32_t count) {
  const ModelShape& s = shape_;
  const bool shared = store_.has(l, LayerTensor::SharedGate);
  const Floats routing = scratch(kRouting), share = routing.at(uint64_t{s.experts} * count);
  device_.multiply(store_.tensor(l, LayerTensor::Router), scratch(kNormed), routing, count);
  if (shared && store_.has(l, LayerTensor::SharedShare)) device_.multiply(store_.tensor(l, LayerTensor::SharedShare), scratch(kNormed), share, count);
  if (!device_.finish()) [[unlikely]] return false;
  const ArrayView<float> scores = host_.first(uint64_t{s.experts + 1} * count);
  if (!device_.read(scratch_[kRouting], 0, float_bytes(scores))) [[unlikely]] return false;

  // Each token's choice, then the tokens of each expert one after the other.
  List<uint32_t> chosen(allocator_), experts(allocator_), first(allocator_), uses(allocator_);
  List<float> shares(allocator_);
  const uint64_t choices = uint64_t{count} * s.experts_used;
  if (!chosen.reserve(choices) || !shares.reserve(choices) || !uses.reserve(s.experts)) [[unlikely]] return false;
  for (uint32_t e = 0; e < s.experts; ++e)
    if (!uses.push_back(0)) [[unlikely]] return false;
  for (uint32_t t = 0; t < count; ++t) {
    const ArrayView<float> score = scores.subview(uint64_t{t} * s.experts, s.experts);
    float most = score[0];
    for (const float f : score) most = f > most ? f : most;
    double all = 0, taken = 0;
    for (const float f : score) all += fmath::exp(static_cast<double>(f - most));
    for (uint32_t k = 0; k < s.experts_used; ++k) {
      uint32_t best = 0;
      for (uint32_t e = 1; e < s.experts; ++e) best = score[e] > score[best] ? e : best;
      const double p = fmath::exp(static_cast<double>(score[best] - most));
      taken += p;
      score[best] = -__builtin_inff();
      ++uses[best];
      if (!chosen.push_back(best) || !shares.push_back(static_cast<float>(p))) [[unlikely]] return false;
    }
    const float scale = static_cast<float>(1 / (s.experts_normalized ? taken : all)) * s.residual_scale;
    for (uint32_t k = 0; k < s.experts_used; ++k) shares[uint64_t{t} * s.experts_used + k] *= scale;
  }
  uint32_t at = 0;
  const ArrayView<float> index = host_.first(choices + count), factor = host_.subview(choices + count, choices + count);
  List<uint32_t> needed(allocator_);
  for (uint32_t e = 0; e < s.experts; ++e) {
    if (uses[e] == 0) continue;
    if (!experts.push_back(e) || !first.push_back(at) || !needed.push_back(uses[e])) [[unlikely]] return false;
    for (uint64_t i = 0; i < choices; ++i)
      if (chosen[i] == e) index[at] = as_float_bits(static_cast<uint32_t>(i / s.experts_used)), factor[at++] = shares[i];
  }
  // (behind them the shared expert's: every token, in order)
  for (uint32_t t = 0; t < count; ++t) {
    index[at + t] = as_float_bits(t);
    const double x = store_.has(l, LayerTensor::SharedShare) ? static_cast<double>(scores[uint64_t{s.experts} * count + t]) : 0;
    factor[at + t] = s.residual_scale * (store_.has(l, LayerTensor::SharedShare) ? static_cast<float>(1 / (1 + fmath::exp(-x))) : 1.0f);
  }
  if (!device_.write(scratch_[kIndex], 0, float_bytes(index)) || !device_.write(scratch_[kShares], 0, float_bytes(factor))) [[unlikely]] return false;
  if (shared) {
    device_.begin();
    device_.multiply(store_.tensor(l, LayerTensor::SharedGate), scratch(kNormed), scratch(kGates), count);
    device_.multiply(store_.tensor(l, LayerTensor::SharedUp), scratch(kNormed), scratch(kUps), count);
    device_.gate(s.activation, scratch(kGates), scratch(kUps), scratch(kGates), s.shared_feed_forward * count);
    device_.multiply(store_.tensor(l, LayerTensor::SharedDown), scratch(kGates), scratch(kResult), count);
    device_.scatter_add(scratch(kResult), scratch(kIndex).at(at), scratch(kShares).at(at), scratch(kState), s.width, count);
    if (!device_.finish()) [[unlikely]] return false;
  }
  // As many at a time as there are slots for.
  for (uint64_t done = 0; done < experts.count();) {
    const uint64_t n = experts.count() - done < store_.expert_slots() ? experts.count() - done : store_.expert_slots();
    if (!run_experts(l, count, experts.view().subview(done, n), first.view().subview(done, n), needed.view().subview(done, n))) [[unlikely]] return false;
    done += n;
  }
  return true;
}

bool Engine::read_batch(uint32_t count, bool want_logits, const bool* cancel) {
  const ModelShape& s = shape_;
  if (!set_turns(kTurns, count)) [[unlikely]] return false;
  if (s.window_period && s.window && !set_turns(kWindowTurns, count)) [[unlikely]] return false;
  device_.begin();
  const uint32_t pieces = s.layers + want_logits;
  for (uint32_t l = 0; l < pieces; ++l) {
    if (cancel && __atomic_load_n(cancel, __ATOMIC_RELAXED)) {
      (void)device_.finish();
      return false;
    }
    if (!store_.ready(l)) [[unlikely]] return false;
    if (l == s.layers) {
      const Floats last = scratch(kState).at(uint64_t{count - 1} * s.width);
      device_.normalize(store_.floats(l, LayerTensor::FinalNorm), last, scratch(kNormed), s.width, 1, s.norm_epsilon);
      device_.multiply(store_.tensor(l, LayerTensor::Head), scratch(kNormed), scratch(kLogits), 1);
      break;
    }
    attention(l, count);
    if (s.experts) {
      if (!mixture(l, count)) [[unlikely]] return false;
      device_.begin();
      continue;
    }
    feed_forward(l, count);
    if (store_.streamed(l)) {      // (its slot is filled with another layer next)
      if (!device_.finish()) [[unlikely]] return false;
      device_.begin();
    }
  }
  if (!device_.finish()) [[unlikely]] return false;
  if (!want_logits) return true;
  if (!device_.read(scratch_[kLogits], 0, float_bytes(logits_))) [[unlikely]] return false;
  if (s.logit_scale != 1)
    for (float& f : logits_) f *= s.logit_scale;
  return true;
}

bool Engine::read(ArrayView<const TokenId> tokens, const bool* cancel) {
  if (logits_.empty() || tokens.size() > context_ - position_) return false;
  while (!tokens.empty()) {
    const ArrayView<const TokenId> batch = tokens.at_most(batch_);
    tokens = tokens.dropped(batch.size());
    if (!embed(batch) || !read_batch(static_cast<uint32_t>(batch.size()), tokens.empty(), cancel)) return false;
    position_ += static_cast<uint32_t>(batch.size());
  }
  return true;
}

bool Engine::read_values(ArrayView<const float> values, bool together, const bool* cancel) {
  const uint64_t width = shape_.width, count = width ? values.size() / width : 0;
  if (logits_.empty() || values.size() != count * width || count > context_ - position_ || (together && count > batch_)) return false;
  while (!values.empty()) {
    const ArrayView<const float> batch = values.at_most(batch_ * width);
    values = values.dropped(batch.size());
    const uint32_t some = static_cast<uint32_t>(batch.size() / width);
    together_ = together;
    const bool ok = device_.write(scratch_[kState], 0, batch.cast<const uint8_t>()) && read_batch(some, values.empty(), cancel);
    together_ = false;
    if (!ok) return false;
    position_ += some;
  }
  return true;
}

}  // namespace ai
