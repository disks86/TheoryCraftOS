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

#include "Ai/WeightStore.hpp"
#include "Utility/AllocatedView.hpp"

namespace ai {

namespace {

constexpr uint64_t kAlignment = 256;                  // of a tensor in its piece
constexpr uint64_t kStagingBytes = 8u << 20;          // read from the file at once
constexpr uint64_t kExpertBufferBytes = 256u << 20;   // expert slots share buffers of about this size
constexpr uint64_t kAgingPeriod = 1u << 16;           // the expert counts are halved after this many uses
constexpr uint64_t kMaxPiece = 0x7FFFFF00u;           // (what graphics devices allow a buffer)

constexpr uint64_t aligned(uint64_t n) { return (n + kAlignment - 1) & ~(kAlignment - 1); }

bool tensor_name(String* out, uint32_t layer, StringView name) {
  return out->assign("blk.") && out->append_uint(layer) && out->append(".") && out->append(name) && out->append(".weight");
}

bool is_bias(LayerTensor t) { return t >= LayerTensor::QueryBias && t <= LayerTensor::OutputBias; }
// The tensors that are vectors, which the devices take as plain floats.
bool is_vector(LayerTensor t) {
  switch (t) {
    case LayerTensor::AttentionNorm: case LayerTensor::QueryNorm: case LayerTensor::KeyNorm: case LayerTensor::PostAttentionNorm: case LayerTensor::FeedForwardNorm:
    case LayerTensor::PostFeedForwardNorm: case LayerTensor::FinalNorm: return true;
    default: return is_bias(t);
  }
}

}  // namespace

WeightStore::WeightStore(allocators::IAllocator& allocator, ITensorDevice& device)
    : allocator_(allocator), device_(device), tensors_(allocator), expert_tensors_(allocator), pieces_(allocator), slots_(allocator), expert_slot_(allocator), expert_host_(allocator),
      uses_(allocator), slot_buffers_(allocator) {}

WeightStore::~WeightStore() {
  if (loader_) {
    __atomic_store_n(&stopping_, true, __ATOMIC_RELEASE);
    asked_.release();
    kernel::join(loader_);
  }
  for (Piece& p : pieces_.view()) {
    if (p.kept) device_.destroy_buffer(p.buffer);
    release_view(allocator_, p.host);
  }
  for (TurnSlot& t : turn_) device_.destroy_buffer(t.buffer);
  for (const BufferId b : slot_buffers_.view()) device_.destroy_buffer(b);
  for (ByteView& h : expert_host_.view()) release_view(allocator_, h);
  release_view(allocator_, staging_);
  release_view(allocator_, loader_staging_);
}

// Enters the tensor `name` as `which` of piece `layer`, which must be `columns` by `rows` (0: any).
bool WeightStore::add_tensor(const GgufFile& file, uint32_t layer, LayerTensor which, StringView name, uint32_t columns, uint32_t rows, bool needed, String* error) {
  const TensorInfo* t = file.tensor(name);
  if (!t && !needed) return true;
  const bool fits = t && (columns == 0 || t->columns() == columns) && t->rows() == rows && t->dimensions[2] == 1 && t->dimensions[3] == 1;
  if (!fits || t->bytes == 0 || (is_vector(which) && t->type != TensorType::F32)) {
    const char* what = !t ? "The model file lacks the tensor " : fits && t->bytes == 0 ? "The model's weights are stored in a way that is not supported: " : "The model file has an unexpected shape for ";
    (void)(error->assign(what) && error->append(name) && error->append("."));
    return false;
  }
  Place& p = tensors_[slot_of(layer, which)];
  p.type = t->type, p.columns = static_cast<uint32_t>(t->columns()), p.rows = rows;
  p.in_file = t->offset, p.bytes = t->bytes, p.in_piece = pieces_[layer].bytes;
  pieces_[layer].bytes += aligned(t->bytes);
  return true;
}

bool WeightStore::find_tensors(const GgufFile& file, const ModelShape& s, String* error) {
  String name(allocator_);
  const uint32_t q_width = s.heads * s.head_width, kv_width = s.kv_heads * s.head_width;
  const auto part = [&](uint32_t layer, LayerTensor which, const Place& whole, uint32_t first, uint32_t count) {      // rows of a tensor that holds several
    Place& p = tensors_[slot_of(layer, which)];
    const uint64_t row = tensor_row_bytes(whole.type, whole.columns);
    p = whole;
    p.rows = count, p.bytes = row * count, p.in_piece += row * first, p.in_file += row * first;
    p.shared = true;
  };
  for (uint32_t l = 0; l < s.layers; ++l) {
    const auto add = [&](LayerTensor which, StringView base, uint32_t columns, uint32_t rows, bool needed) {
      return tensor_name(&name, l, base) && add_tensor(file, l, which, name, columns, rows, needed, error);
    };
    const auto add_bias = [&](LayerTensor which, StringView base, uint32_t n) {
      if (!tensor_name(&name, l, base)) return false;
      name.truncate(name.size() - 6);      // ".bias" instead of "weight"
      return name.append("bias") && add_tensor(file, l, which, name, n, 1, false, error);
    };
    const auto norm_width = [&](StringView base, uint32_t whole) {      // (a norm of each head, or of all heads together)
      const TensorInfo* t = tensor_name(&name, l, base) ? file.tensor(name) : nullptr;
      return t && t->columns() == whole ? whole : s.head_width;
    };
    if (!add(LayerTensor::AttentionNorm, "attn_norm", s.width, 1, true)) return false;
    if (tensor_name(&name, l, "attn_qkv") && file.tensor(name)) {      // (Phi 3: the three in one, and the gate in front of `up`)
      if (!add(LayerTensor::Query, "attn_qkv", s.width, q_width + 2 * kv_width, true)) return false;
      const Place whole = tensors_[slot_of(l, LayerTensor::Query)];
      part(l, LayerTensor::Key, whole, q_width, kv_width);
      part(l, LayerTensor::Value, whole, q_width + kv_width, kv_width);
      tensors_[slot_of(l, LayerTensor::Query)].rows = q_width;
    } else if (!add(LayerTensor::Query, "attn_q", s.width, q_width, true) || !add(LayerTensor::Key, "attn_k", s.width, kv_width, true) ||
               !add(LayerTensor::Value, "attn_v", s.width, kv_width, true)) {
      return false;
    }
    if (!add(LayerTensor::Output, "attn_output", q_width, s.width, true) || !add_bias(LayerTensor::QueryBias, "attn_q", q_width) ||
        !add_bias(LayerTensor::KeyBias, "attn_k", kv_width) || !add_bias(LayerTensor::ValueBias, "attn_v", kv_width) || !add_bias(LayerTensor::OutputBias, "attn_output", s.width) ||
        !add(LayerTensor::QueryNorm, "attn_q_norm", norm_width("attn_q_norm", q_width), 1, false) || !add(LayerTensor::KeyNorm, "attn_k_norm", norm_width("attn_k_norm", kv_width), 1, false) ||
        !add(LayerTensor::PostAttentionNorm, "post_attention_norm", s.width, 1, false) || !add(LayerTensor::FeedForwardNorm, "ffn_norm", s.width, 1, true) ||
        !add(LayerTensor::PostFeedForwardNorm, "post_ffw_norm", s.width, 1, false))
      return false;
    if (s.experts) {
      if (!add(LayerTensor::Router, "ffn_gate_inp", s.width, s.experts, true)) return false;
      if (!add(LayerTensor::SharedGate, "ffn_gate_shexp", s.width, s.shared_feed_forward, false) || !add(LayerTensor::SharedUp, "ffn_up_shexp", s.width, s.shared_feed_forward, false) ||
          !add(LayerTensor::SharedDown, "ffn_down_shexp", s.shared_feed_forward, s.width, false) || !add(LayerTensor::SharedShare, "ffn_gate_inp_shexp", s.width, 1, false))
        return false;
      constexpr const char* kNames[] = {"ffn_gate_exps", "ffn_up_exps", "ffn_down_exps"};
      uint64_t bytes = 0;
      for (uint32_t k = 0; k < 3; ++k) {
        const uint32_t columns = k == 2 ? s.expert_feed_forward : s.width, rows = k == 2 ? s.width : s.expert_feed_forward;
        const TensorInfo* t = tensor_name(&name, l, kNames[k]) ? file.tensor(name) : nullptr;
        if (!t || t->columns() != columns || t->rows() != rows || t->dimensions[2] != s.experts || t->dimensions[3] != 1 || t->bytes == 0) {
          (void)(error->assign(t && t->bytes == 0 ? "The model's weights are stored in a way that is not supported: " : "The model file lacks or has an unexpected shape for ") &&
                 error->append(name) && error->append("."));
          return false;
        }
        Place p;
        p.type = t->type, p.columns = columns, p.rows = rows, p.in_file = t->offset, p.bytes = t->bytes / s.experts, p.in_piece = bytes;
        bytes += aligned(p.bytes);
        if (!expert_tensors_.push_back(p)) [[unlikely]] return false;
      }
      expert_bytes_ = bytes > expert_bytes_ ? bytes : expert_bytes_;
      continue;
    }
    if (tensor_name(&name, l, "ffn_gate") && !file.tensor(name)) {
      if (!add(LayerTensor::Gate, "ffn_up", s.width, 2 * s.feed_forward, true)) return false;
      part(l, LayerTensor::Up, tensors_[slot_of(l, LayerTensor::Gate)], s.feed_forward, s.feed_forward);
      tensors_[slot_of(l, LayerTensor::Gate)].rows = s.feed_forward;
    } else if (!add(LayerTensor::Gate, "ffn_gate", s.width, s.feed_forward, true) || !add(LayerTensor::Up, "ffn_up", s.width, s.feed_forward, true)) {
      return false;
    }
    if (!add(LayerTensor::Down, "ffn_down", s.feed_forward, s.width, true)) return false;
  }
  // (a model without a head of its own uses the embedding the other way round)
  const StringView head = file.tensor("output.weight") ? "output.weight" : "token_embd.weight";
  return add_tensor(file, s.layers, LayerTensor::FinalNorm, "output_norm.weight", s.width, 1, true, error) && add_tensor(file, s.layers, LayerTensor::Head, head, s.width, s.vocabulary, true, error);
}

bool WeightStore::open(const GgufFile& file, const ModelShape& shape, const Budget& budget, ArrayView<const uint32_t> usage, void (*progress)(void*, uint32_t), void* context, const bool* cancel,
                       String* error) {
  const auto no_memory = [&] {
    if (error->empty()) (void)error->assign("There is not enough memory for this model.");
    return false;
  };
  if (opened_) return no_memory();
  opened_ = true;
  source_ = &file.source();
  layers_ = shape.layers, experts_ = shape.experts;
  host_budget_ = device_.shares_memory() ? 0 : budget.host;
  error->clear();
  for (uint32_t i = 0; i < (layers_ + 1) * static_cast<uint32_t>(LayerTensor::Count); ++i)
    if (!tensors_.push_back(Place())) [[unlikely]] return no_memory();
  for (uint32_t i = 0; i <= layers_; ++i)
    if (!pieces_.push_back(Piece())) [[unlikely]] return no_memory();
  staging_ = allocate_view<uint8_t>(allocator_, kStagingBytes, 4096);
  if (staging_.empty() || !find_tensors(file, shape, error)) return no_memory();
  const uint32_t expert_count = layers_ * experts_;
  for (uint32_t i = 0; i < expert_count; ++i)
    if (!expert_slot_.push_back(kNowhere) || !expert_host_.push_back(ByteView()) || !uses_.push_back(usage.size() == expert_count ? usage[i] : 0)) [[unlikely]] return no_memory();
  for (const Piece& p : pieces_.view()) {
    model_bytes_ += p.bytes;
    if (p.bytes > kMaxPiece) return no_memory();
  }
  model_bytes_ += expert_bytes_ * expert_count;
  if (!place_pieces(budget.device, error) || (experts_ && !place_experts(budget.device, error))) return no_memory();

  // Loading what is kept, and filling the expert slots with those used most (of equals: some of each layer).
  uint64_t total = 0, done = 0;
  for (const Piece& p : pieces_.view()) total += p.kept ? p.bytes : 0;
  total += slots_.count() * expert_bytes_;
  const auto report = [&](uint64_t bytes) {
    done += bytes;
    if (progress && total) progress(context, static_cast<uint32_t>(done * 1000 / total));
    return !cancel || !__atomic_load_n(cancel, __ATOMIC_RELAXED);
  };
  const auto unreadable = [&](bool cancelled) {
    (void)error->assign(cancelled ? "Loading the model was cancelled." : "The model could not be loaded: its file could not be read.");
    return false;
  };
  for (uint32_t i = 0; i <= layers_; ++i) {
    if (!pieces_[i].kept) continue;
    if (!load_piece(i, pieces_[i].buffer, 0)) return unreadable(false);
    if (!report(pieces_[i].bytes)) return unreadable(true);
  }
  if (slots_.count()) {
    List<uint32_t> order(allocator_);
    for (uint32_t e = 0; e < experts_; ++e)
      for (uint32_t l = 0; l < layers_; ++l)
        if (!order.push_back(l * experts_ + e)) [[unlikely]] return no_memory();
    for (uint32_t i = 0; i < slots_.count(); ++i) {      // (selection: the slots are few, or the whole list is taken)
      uint32_t best = i;
      if (slots_.count() < order.count())
        for (uint32_t k = i + 1; k < order.count(); ++k) best = uses_[order[k]] > uses_[order[best]] ? k : best;
      const uint32_t expert = order[best];
      order[best] = order[i], order[i] = expert;
      if (!load_expert(expert, slots_[i])) return unreadable(false);
      if (!report(expert_bytes_)) return unreadable(true);
    }
  }
  streamed_ = 0;
  if (turn_[0].buffer && kernel::running()) {
    loader_staging_ = allocate_view<uint8_t>(allocator_, kStagingBytes, 4096);
    if (loader_staging_.empty()) return no_memory();
    loader_ = kernel::spawn(&WeightStore::loader_main, this, "ai-loader", -1, -1, 256 * 1024);
  }
  return true;
}

// Decides which layers stay on the device: all, or as many as leave room for the two slots the others take turns in (and, with experts, for a few of these).
bool WeightStore::place_pieces(uint64_t budget, String* error) {
  uint64_t all = 0, biggest = 0;
  for (const Piece& p : pieces_.view()) all += p.bytes, biggest = p.bytes > biggest ? p.bytes : biggest;
  const uint32_t least_experts = experts_ ? (experts_ < 8 ? experts_ : 8) : 0;
  const uint64_t for_experts = least_experts * expert_bytes_;
  const bool all_fit = all <= budget && for_experts <= budget - all;
  const uint64_t slots = all_fit ? 0 : kTurnSlots * biggest;
  if (!all_fit && slots + for_experts > budget) {
    (void)(error->assign("This model needs at least ") && error->append_uint(((slots + for_experts) >> 20) + 1) && error->append(" MB of memory for its weights, and there are ") &&
           error->append_uint(budget >> 20) && error->append(" MB. Use a smaller model or a shorter context."));
    return false;
  }
  uint64_t room = budget - slots - for_experts;
  bool turns = !all_fit;
  const auto make_turns = [&] {
    for (TurnSlot& t : turn_) {
      if (!t.buffer) t.buffer = device_.create_buffer(biggest);
      if (!t.buffer) return false;
    }
    return true;
  };
  if (turns) {
    if (!make_turns()) return false;
    device_used_ += slots;
  }
  for (Piece& p : pieces_.view()) {
    if (p.bytes > room) continue;
    p.buffer = device_.create_buffer(p.bytes);
    if (!p.buffer) {      // (less memory than was said: what is left over takes turns)
      if (turns) break;
      // Give back kept layers until the slots fit.
      for (uint64_t i = pieces_.count(); i-- > 0 && !make_turns();)
        if (pieces_[i].kept) device_.destroy_buffer(pieces_[i].buffer), device_used_ -= pieces_[i].bytes, pieces_[i].kept = false, pieces_[i].buffer = 0;
      if (!make_turns()) return false;
      device_used_ += kTurnSlots * biggest;
      turns = true;
      break;
    }
    p.kept = true;
    room -= p.bytes;
    device_used_ += p.bytes;
  }
  return true;
}

bool WeightStore::place_experts(uint64_t budget, String*) {
  const uint64_t room = budget > device_used_ ? budget - device_used_ : 0, total = uint64_t{layers_} * experts_;
  uint64_t wanted = room / expert_bytes_;
  wanted = wanted < total ? wanted : total;
  const uint64_t per_buffer = kExpertBufferBytes > expert_bytes_ ? kExpertBufferBytes / expert_bytes_ : 1;
  while (slots_.count() < wanted) {
    const uint64_t n = wanted - slots_.count() < per_buffer ? wanted - slots_.count() : per_buffer;
    const BufferId buffer = device_.create_buffer(n * expert_bytes_);
    if (!buffer) break;
    if (!slot_buffers_.push_back(buffer)) [[unlikely]] {
      device_.destroy_buffer(buffer);
      return false;
    }
    device_used_ += n * expert_bytes_;
    for (uint64_t i = 0; i < n; ++i) {
      ExpertSlot slot;
      slot.buffer = buffer, slot.offset = i * expert_bytes_;
      if (!slots_.push_back(slot)) [[unlikely]] return false;
    }
  }
  return slots_.count() != 0;
}

// RAM for a copy of `bytes`, or an empty view when the budget is used up.
ByteView WeightStore::host_room(uint64_t bytes) {
  if (bytes > host_budget_ || __atomic_load_n(&host_used_, __ATOMIC_RELAXED) > host_budget_ - bytes) return ByteView();
  const ByteView room = allocate_view<uint8_t>(allocator_, bytes, 64);
  if (!room.empty()) __atomic_add_fetch(&host_used_, bytes, __ATOMIC_RELAXED);
  return room;
}

// Brings bytes of the file to the device; also into `host` if that is given.
bool WeightStore::copy_from_file(uint64_t in_file, uint64_t bytes, BufferId buffer, uint64_t offset, ByteView host, ByteView staging) {
  for (uint64_t at = 0; at < bytes;) {
    const uint64_t n = bytes - at < staging.size() ? bytes - at : staging.size();
    const ByteView to = host.empty() ? staging.first(n) : host.subview(at, n);
    if (!source_->read(in_file + at, to) || !device_.write(buffer, offset + at, to)) [[unlikely]] return false;
    at += n;
  }
  return true;
}

bool WeightStore::load_piece(uint32_t index, BufferId buffer, uint64_t offset) {
  Piece& piece = pieces_[index];
  __atomic_add_fetch(&streamed_, piece.bytes, __ATOMIC_RELAXED);
  if (!piece.host.empty()) return device_.write(buffer, offset, piece.host);
  // (a piece that is kept on the device needs no copy)
  ByteView host = piece.kept ? ByteView() : host_room(piece.bytes);
  const bool in_loader = loader_ && kernel::current_thread() == loader_;
  for (uint32_t t = 0; t < static_cast<uint32_t>(LayerTensor::Count); ++t) {
    const Place& p = tensors_[slot_of(index, static_cast<LayerTensor>(t))];
    if (p.bytes == 0 || p.shared) continue;
    const ByteView to = host.empty() ? ByteView() : host.subview(p.in_piece, p.bytes);
    if (!copy_from_file(p.in_file, p.bytes, buffer, offset + p.in_piece, to, in_loader ? loader_staging_ : staging_)) [[unlikely]] {
      __atomic_sub_fetch(&host_used_, host.size(), __ATOMIC_RELAXED);
      release_view(allocator_, host);
      return false;
    }
  }
  piece.host = host;
  return true;
}

// The first layer after `after` (round and round) that takes turns is loaded into a free slot, in the loader's thread.
void WeightStore::start_next(uint32_t after) {
  if (!loader_) return;
  uint32_t next = after;
  do next = next == layers_ ? 0 : next + 1;
  while (next != after && pieces_[next].kept);
  if (next == after) return;
  uint32_t free = kTurnSlots;
  for (uint32_t i = 0; i < kTurnSlots; ++i) {
    if (__atomic_load_n(&turn_[i].loading, __ATOMIC_ACQUIRE) || turn_[i].piece == next) return;
    if (turn_[i].piece != after) free = i;
  }
  if (free == kTurnSlots) return;
  TurnSlot& slot = turn_[free];
  if (slot.piece != kNowhere) pieces_[slot.piece].buffer = 0;
  slot.piece = next;
  slot.failed = false;
  __atomic_store_n(&slot.loading, true, __ATOMIC_RELEASE);
  asked_slot_ = free;
  asked_.release();
}

void WeightStore::load_in_turn() {
  for (;;) {
    asked_.acquire();
    if (__atomic_load_n(&stopping_, __ATOMIC_ACQUIRE)) return;
    TurnSlot& slot = turn_[asked_slot_];
    slot.failed = !load_piece(slot.piece, slot.buffer, 0);
    __atomic_store_n(&slot.loading, false, __ATOMIC_RELEASE);
    loaded_.set();
  }
}

bool WeightStore::ready(uint32_t layer) {
  if (pieces_[layer].kept) {
    if (turn_[0].buffer) start_next(layer);
    return true;
  }
  uint32_t found = kTurnSlots;
  for (uint32_t i = 0; i < kTurnSlots; ++i) {
    while (__atomic_load_n(&turn_[i].loading, __ATOMIC_ACQUIRE)) loaded_.wait(10000);
    if (turn_[i].piece == layer && !turn_[i].failed) found = i;
  }
  if (found == kTurnSlots) {      // (the start, after a jump, or without a loader)
    found = 0;
    TurnSlot& slot = turn_[found];
    if (slot.piece != kNowhere) pieces_[slot.piece].buffer = 0;
    slot.piece = layer;
    slot.failed = !load_piece(layer, slot.buffer, 0);
    if (slot.failed) [[unlikely]] return false;
  }
  pieces_[layer].buffer = turn_[found].buffer;
  start_next(layer);
  return true;
}

Weights WeightStore::tensor(uint32_t layer, LayerTensor which) const {
  const Place& p = tensors_[slot_of(layer, which)];
  Weights w;
  if (p.bytes == 0) return w;
  w.type = p.type, w.columns = p.columns, w.rows = p.rows;
  w.buffer = pieces_[layer].buffer, w.offset = pieces_[layer].offset + p.in_piece;
  return w;
}

bool WeightStore::load_expert(uint32_t expert, ExpertSlot& slot) {
  if (slot.expert != kNowhere) expert_slot_[slot.expert] = kNowhere;
  slot.expert = kNowhere;
  const uint32_t layer = expert / experts_, number = expert % experts_;
  ByteView& host = expert_host_[expert];
  const bool all_fit = slots_.count() == expert_slot_.count();      // (then nothing is ever loaded again)
  __atomic_add_fetch(&streamed_, expert_bytes_, __ATOMIC_RELAXED);
  if (!host.empty()) {
    if (!device_.write(slot.buffer, slot.offset, host)) [[unlikely]] return false;
  } else {
    ByteView room = all_fit ? ByteView() : host_room(expert_bytes_);
    if (room.empty() && !all_fit && host_budget_) {      // full: in place of the copy used least, if this one is used more
      uint32_t least = kNowhere;
      for (uint32_t i = 0; i < expert_host_.count(); ++i)
        if (!expert_host_[i].empty() && (least == kNowhere || uses_[i] < uses_[least])) least = i;
      if (least != kNowhere && uses_[least] < uses_[expert]) room = expert_host_[least], expert_host_[least] = ByteView();
    }
    for (uint32_t k = 0; k < 3; ++k) {
      const Place& p = expert_tensors_[layer * 3 + k];
      const ByteView to = room.empty() ? ByteView() : room.subview(p.in_piece, p.bytes);
      if (!copy_from_file(p.in_file + p.bytes * number, p.bytes, slot.buffer, slot.offset + p.in_piece, to, staging_)) [[unlikely]] {
        __atomic_sub_fetch(&host_used_, room.size(), __ATOMIC_RELAXED);
        release_view(allocator_, room);
        return false;
      }
    }
    host = room;
  }
  slot.expert = expert;
  expert_slot_[expert] = static_cast<uint32_t>(&slot - &slots_[0]);
  return true;
}

bool WeightStore::ready_experts(uint32_t layer, ArrayView<const uint32_t> experts, ArrayView<const uint32_t> uses) {
  if (experts.size() > slots_.count() || uses.size() != experts.size()) [[unlikely]] return false;
  for (uint64_t i = 0; i < experts.size(); ++i) {
    const uint32_t expert = layer * experts_ + experts[i], at = expert_slot_[expert];
    uses_[expert] += uses[i];
    uses_since_aging_ += uses[i];
    if (at != kNowhere) slots_[at].busy = true;
  }
  bool ok = true;
  for (uint64_t i = 0; i < experts.size() && ok; ++i) {
    const uint32_t expert = layer * experts_ + experts[i];
    if (expert_slot_[expert] != kNowhere) {
      ++hits_;
      continue;
    }
    ++misses_;
    ExpertSlot* victim = nullptr;
    for (ExpertSlot& slot : slots_.view()) {
      if (slot.busy) continue;
      if (slot.expert == kNowhere) {
        victim = &slot;
        break;
      }
      if (!victim || uses_[slot.expert] < uses_[victim->expert]) victim = &slot;
    }
    ok = victim && load_expert(expert, *victim);
    if (ok) victim->busy = true;
  }
  for (const uint32_t e : experts) {
    const uint32_t at = expert_slot_[layer * experts_ + e];
    if (at != kNowhere) slots_[at].busy = false;
  }
  if (uses_since_aging_ >= kAgingPeriod) {
    uses_since_aging_ = 0;
    for (uint32_t& u : uses_.view()) u /= 2;
  }
  return ok;
}

Weights WeightStore::expert_tensor(uint32_t layer, uint32_t expert, ExpertTensor which) const {
  const Place& p = expert_tensors_[layer * 3 + static_cast<uint32_t>(which)];
  const ExpertSlot& slot = slots_[expert_slot_[layer * experts_ + expert]];
  Weights w;
  w.type = p.type, w.columns = p.columns, w.rows = p.rows, w.buffer = slot.buffer, w.offset = slot.offset + p.in_piece;
  return w;
}

WeightStoreStatus WeightStore::status() const {
  WeightStoreStatus s;
  s.model_bytes = model_bytes_, s.device_bytes = device_used_, s.host_bytes = __atomic_load_n(&host_used_, __ATOMIC_RELAXED);
  s.pieces = layers_ + 1;
  for (const Piece& p : pieces_.view()) s.pieces_kept += p.kept;
  s.experts = layers_ * experts_, s.expert_slots = static_cast<uint32_t>(slots_.count());
  s.expert_hits = hits_, s.expert_misses = misses_, s.bytes_streamed = __atomic_load_n(&streamed_, __ATOMIC_RELAXED);
  return s;
}

}  // namespace ai
