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

// The weights of a model, brought to the device that computes with them - also when they are more than its memory holds, or more than RAM.
//
// The model is cut into pieces that are needed together: one for each layer (its attention, norms and, without experts, its feed-forward part), one for the
// output, and in a mixture of experts one for each expert of each layer. There are three places for a piece:
//
//   device memory   where it must be to compute. What fits stays there for good.
//   RAM             a copy of what does not fit (only for a device with memory of its own).
//   the file        everything.
//
// Layers are used one after the other, round and round, so a cache that drops the oldest would always have just dropped the one needed next. Instead as many
// as fit are kept for good and the others take turns in two slots: while the device computes with the one, a thread fills the other with the next.
// Experts are used very unevenly: the memory left over is an expert cache that keeps those used most, by a count that ages, and the counts outlive the
// session (usage()), so that the next one starts with the right ones.
#pragma once
#include "Ai/Gguf.hpp"
#include "Ai/ITensorDevice.hpp"
#include "Ai/ModelShape.hpp"
#include "Kernel/Sync.hpp"
#include "ObjectContainer/List.hpp"

namespace ai {

// The tensors of a layer, and of the output (the piece after the last layer).
enum class LayerTensor : uint8_t {
  AttentionNorm, Query, Key, Value, Output, QueryBias, KeyBias, ValueBias, OutputBias, QueryNorm, KeyNorm, PostAttentionNorm,
  FeedForwardNorm, Gate, Up, Down, PostFeedForwardNorm, Router, SharedGate, SharedUp, SharedDown, SharedShare,
  FinalNorm, Head,
  Count
};
enum class ExpertTensor : uint8_t { Gate, Up, Down, Count };

struct WeightStoreStatus {
  uint64_t model_bytes = 0, device_bytes = 0, host_bytes = 0;      // of weights: all, kept on the device (slots included), copied in RAM
  uint32_t pieces = 0, pieces_kept = 0;                            // layers and the output
  uint32_t experts = 0, expert_slots = 0;
  uint64_t expert_hits = 0, expert_misses = 0;
  uint64_t bytes_streamed = 0;                                     // brought to the device after the start
  bool everything_fits() const { return pieces_kept == pieces && expert_slots >= experts; }
};

class WeightStore {
 public:
  WeightStore(allocators::IAllocator& allocator, ITensorDevice& device);
  ~WeightStore();
  WeightStore(const WeightStore&) = delete;
  WeightStore& operator=(const WeightStore&) = delete;

  struct Budget {
    uint64_t device = 0;      // bytes of the device's memory the weights may take
    uint64_t host = 0;        // bytes of RAM for copies (ignored for a device that uses RAM itself)
  };
  // Looks the tensors up, decides what is kept where, and loads what is. `usage`: what usage() gave at the end of an earlier session, or empty. `progress`
  // (0 .. 1000) and `cancel` may be null. False with *error.
  [[nodiscard]] bool open(const GgufFile& file, const ModelShape& shape, const Budget& budget, ArrayView<const uint32_t> usage, void (*progress)(void*, uint32_t), void* context,
                          const bool* cancel, String* error);

  // Makes piece `layer` (shape.layers: the output) ready on the device and starts loading the next one that takes turns. It stays until ready() is called for
  // another; a piece for which streamed() is true must not be in use by unfinished operations then.
  [[nodiscard]] bool ready(uint32_t layer);
  bool streamed(uint32_t layer) const { return !pieces_[layer].kept; }
  // One tensor of a piece that is ready; none if the model has no such tensor.
  Weights tensor(uint32_t layer, LayerTensor which) const;
  Floats floats(uint32_t layer, LayerTensor which) const {
    const Weights w = tensor(layer, which);
    return Floats{w.buffer, w.offset};
  }
  bool has(uint32_t layer, LayerTensor which) const { return tensors_[slot_of(layer, which)].bytes != 0; }

  // How many experts can be on the device at once.
  uint32_t expert_slots() const { return static_cast<uint32_t>(slots_.count()); }
  // Makes these experts of `layer` (at most expert_slots()) ready, each used by uses[i] tokens. No unfinished operation may use any expert.
  [[nodiscard]] bool ready_experts(uint32_t layer, ArrayView<const uint32_t> experts, ArrayView<const uint32_t> uses);
  Weights expert_tensor(uint32_t layer, uint32_t expert, ExpertTensor which) const;

  ArrayView<const uint32_t> usage() const { return uses_.view(); }
  WeightStoreStatus status() const;

 private:
  static constexpr uint32_t kNowhere = ~0u, kTurnSlots = 2;
  // A tensor's place in its piece, and in the file.
  struct Place {
    TensorType type = TensorType::F32;
    uint32_t columns = 0, rows = 0;
    uint64_t in_piece = 0, in_file = 0, bytes = 0;      // (bytes 0: there is none)
    bool shared = false;                                // (it is part of one listed already: not to be loaded again)
  };
  struct Piece {
    uint64_t bytes = 0;
    BufferId buffer = 0;      // kept: its own; else that of the slot it is in, if any
    uint64_t offset = 0;
    bool kept = false;
    ByteView host;            // the copy in RAM
  };
  struct TurnSlot {
    BufferId buffer = 0;
    uint32_t piece = kNowhere;
    bool loading = false, failed = false;
  };
  struct ExpertSlot {
    BufferId buffer = 0;
    uint64_t offset = 0;
    uint32_t expert = kNowhere;      // layer * experts + number
    bool busy = false;
  };

  static uint64_t slot_of(uint32_t layer, LayerTensor which) { return uint64_t{layer} * static_cast<uint32_t>(LayerTensor::Count) + static_cast<uint32_t>(which); }
  bool find_tensors(const GgufFile& file, const ModelShape& shape, String* error);
  bool add_tensor(const GgufFile& file, uint32_t layer, LayerTensor which, StringView name, uint32_t columns, uint32_t rows, bool needed, String* error);
  bool place_pieces(uint64_t budget, String* error);
  bool place_experts(uint64_t budget, String* error);
  bool load_piece(uint32_t piece, BufferId buffer, uint64_t offset);
  bool load_expert(uint32_t expert, ExpertSlot& slot);
  bool copy_from_file(uint64_t in_file, uint64_t bytes, BufferId buffer, uint64_t offset, ByteView host, ByteView staging);
  ByteView host_room(uint64_t bytes);
  void start_next(uint32_t after);
  static void loader_main(void* self) { static_cast<WeightStore*>(self)->load_in_turn(); }
  void load_in_turn();

  allocators::IAllocator& allocator_;
  ITensorDevice& device_;
  IModelSource* source_ = nullptr;
  uint32_t layers_ = 0, experts_ = 0;
  List<Place> tensors_;                    // slot_of()
  List<Place> expert_tensors_;             // layer * 3 + ExpertTensor: expert 0's; the others follow
  List<Piece> pieces_;
  uint64_t expert_bytes_ = 0;              // the biggest expert
  List<ExpertSlot> slots_;
  List<uint32_t> expert_slot_;             // where each expert is, or kNowhere
  List<ByteView> expert_host_;
  List<uint32_t> uses_;
  List<BufferId> slot_buffers_;
  uint64_t uses_since_aging_ = 0;
  uint64_t host_budget_ = 0, host_used_ = 0, device_used_ = 0, model_bytes_ = 0, streamed_ = 0, hits_ = 0, misses_ = 0;
  ByteView staging_, loader_staging_;

  // The loader: it fills turn_[loading_] when asked.
  TurnSlot turn_[kTurnSlots];
  kernel::Thread* loader_ = nullptr;
  kernel::Semaphore asked_;
  kernel::Event loaded_{true};
  uint32_t asked_slot_ = 0;
  bool stopping_ = false, opened_ = false;
};

}  // namespace ai
