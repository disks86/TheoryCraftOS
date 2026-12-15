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

// The part of a model that sees or hears: it makes out of a picture or a piece of sound a row of vectors like those the language model has for words, which
// are put between the words (Engine::read_values()). It comes as a GGUF file of its own beside the model's ("mmproj").
//
// Encoders are transformers too, but read all of their input at once: every part of a picture looks at every other. Those that are known here:
//   idefics3   SmolVLM, SmolVLM2, Idefics 3        pictures: squares of 512 pixels or so, each 64 words or more
//   gemma3     Gemma 3 from 4B on                  pictures: one square, 256 words
//   ultravox   Ultravox (a Whisper encoder)        sound: pieces of up to 30 seconds, about six words for each second
//
// The weights are read when something is encoded. As many layers as there is room for stay on the device; the others take turns in one place.
#pragma once
#include "Ai/Gguf.hpp"
#include "Ai/ITensorDevice.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/String.hpp"

namespace ai {

struct MediaShape {
  enum class Kind : uint8_t { None, Idefics3, Gemma3, Ultravox };
  Kind kind = Kind::None;
  uint32_t width = 0, inner = 0, layers = 0, heads = 0;
  uint32_t out_width = 0;                        // of the vectors it makes: the language model's
  float epsilon = 1e-6f;
  uint32_t positions = 0;                        // most parts it can look at
  // Pictures: squares of side * side pixels, in patches of patch * patch; merge * merge patches become one vector.
  uint32_t side = 0, patch = 0, merge = 1;
  float mean[3] = {0.5f, 0.5f, 0.5f}, deviation[3] = {0.5f, 0.5f, 0.5f};
  // Sound: `bands` numbers for each hundredth of a second; `stack` pairs of them become one vector.
  uint32_t bands = 0, stack = 1;

  bool pictures() const { return kind == Kind::Idefics3 || kind == Kind::Gemma3; }
  bool sounds() const { return kind == Kind::Ultravox; }
  // The vectors a square makes, or `frames` hundredths of a second of sound.
  uint32_t tokens(uint32_t frames = 0) const;
  uint32_t most_frames() const { return positions * 2; }
};

// What an encoder's file can do, from its head alone. False with *error (plain words) if it is none or of a kind that is not known.
[[nodiscard]] bool read_media_shape(const GgufFile& file, MediaShape* shape, String* error);

class MediaEncoder {
 public:
  explicit MediaEncoder(allocators::IAllocator& allocator);
  ~MediaEncoder();
  MediaEncoder(const MediaEncoder&) = delete;
  MediaEncoder& operator=(const MediaEncoder&) = delete;

  // `source` must outlive this. Reads only the head.
  [[nodiscard]] bool open(IModelSource& source, String* error);
  const MediaShape& shape() const { return shape_; }

  // The device memory it cannot do without on `device` while it works.
  uint64_t memory_needed(const ITensorDevice& device) const;
  // What it computes on, which must outlive this, and how many bytes of its memory it may take.
  void use(ITensorDevice& device, uint64_t memory);

  // side * side pixels, 0xFFRRGGBB, row by row. *out: tokens() vectors of out_width floats.
  [[nodiscard]] bool encode_picture(ArrayView<const uint32_t> pixels, ArrayView<float> out, const bool* cancel);
  // frames * bands numbers, a frame's together (MediaInput.hpp); at most most_frames().
  [[nodiscard]] bool encode_sound(ArrayView<const float> bands, uint32_t frames, ArrayView<float> out, const bool* cancel);

 private:
  enum Part : uint32_t { kNorm1, kNorm1Bias, kNorm2, kNorm2Bias, kQueryBias, kKeyBias, kValueBias, kOutputBias, kUpBias, kDownBias, kVectors, kQuery = kVectors, kKey, kValue, kOutput, kUp, kDown, kParts };
  enum Fixed : uint32_t { kPatch, kPatchBias, kConv1, kConv1Bias, kConv2, kConv2Bias, kPositions, kLastNorm, kLastNormBias, kPreNorm, kMidNorm, kProject, kProject2, kFixed };
  enum Work : uint32_t { kInput, kFrames, kPicked, kIndex, kState, kNormed, kQueries, kKeys, kValues, kAttended, kGates, kOnes, kMade, kMade2, kCachedKeys, kCachedValues, kWork };
  struct Layer {
    const TensorInfo* tensors[kParts] = {};
    uint64_t offsets[kParts] = {};
    uint64_t bytes = 0;
    BufferId buffer = 0;      // 0: not there; it takes its turn in slot_
  };
  // How a tensor is changed on its way to the device.
  enum class Form : uint8_t { AsItIs, Floats, Turned, Windows };

  bool name_tensors(String* error);
  uint64_t work_bytes(Work which, uint32_t count) const;
  bool make_work(uint32_t count);
  void free_work();
  void release();
  BufferId put(const TensorInfo& t, Form form);
  bool put_fixed();
  bool put_layer(Layer& layer, BufferId to);
  bool run_layers(uint32_t count, const bool* cancel);
  bool project(uint32_t count, ArrayView<float> out);
  bool write_index(ArrayView<const uint32_t> index);
  Floats work(Work which) const { return Floats{work_[which], 0}; }
  Floats fixed(Fixed which) const { return Floats{fixed_[which], 0}; }

  allocators::IAllocator& allocator_;
  ITensorDevice* device_ = nullptr;
  GgufFile file_;
  MediaShape shape_;
  Activation activation_ = Activation::Gelu;
  List<Layer> layers_;
  const TensorInfo* fixed_tensors_[kFixed] = {};
  BufferId fixed_[kFixed] = {}, work_[kWork] = {};
  BufferId slot_ = 0;
  uint32_t in_slot_ = ~0u;      // the layer whose weights are in it
  uint64_t memory_ = 0, largest_layer_ = 0;
};

}  // namespace ai
