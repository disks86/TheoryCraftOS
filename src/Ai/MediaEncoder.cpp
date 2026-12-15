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

#include "Ai/MediaEncoder.hpp"
#include "Math/FloatMath.hpp"
#include "Utility/AllocatedView.hpp"
#include <initializer_list>

namespace ai {

namespace {

constexpr uint32_t kMlpAtOnce = 256;      // parts that go through the feed-forward network together: it is four times as wide as the rest
constexpr uint64_t kPiece = 1 << 20, kAlign = 64;

// An array that goes away by itself.
template <class T>
class Room {
 public:
  Room(allocators::IAllocator& allocator, uint64_t count) : allocator_(allocator), view_(allocate_view<T>(allocator, count, 64)) {}
  ~Room() { release_view(allocator_, view_); }
  Room(const Room&) = delete;
  Room& operator=(const Room&) = delete;
  explicit operator bool() const { return !view_.empty(); }
  ArrayView<T> view() const { return view_; }

 private:
  allocators::IAllocator& allocator_;
  ArrayView<T> view_;
};

template <class T>
ByteView raw(ArrayView<T> v) { return v.template cast<uint8_t>(); }

uint64_t aligned(uint64_t n) { return (n + kAlign - 1) & ~(kAlign - 1); }
bool is_set(const bool* cancel) { return cancel && __atomic_load_n(cancel, __ATOMIC_RELAXED); }

}  // namespace

uint32_t MediaShape::tokens(uint32_t frames) const {
  if (sounds()) {
    const uint32_t parts = (frames + 1) / 2;
    return (parts + stack - 1) / stack;
  }
  const uint32_t across = patch && merge ? side / patch / merge : 0;
  return across * across;
}

bool read_media_shape(const GgufFile& file, MediaShape* shape, String* error) {
  const StringView projector = file.text("clip.projector_type");
  MediaShape s;
  if (file.text("general.architecture") != "clip") {
    (void)error->assign("This file is not the part of a model that sees or hears.");
    return false;
  }
  s.kind = projector == "idefics3" ? MediaShape::Kind::Idefics3 : projector == "gemma3" ? MediaShape::Kind::Gemma3 : projector == "ultravox" ? MediaShape::Kind::Ultravox : MediaShape::Kind::None;
  if (s.kind == MediaShape::Kind::None) {
    (void)(error->assign("The model's part for pictures or sound is of a kind that is not supported (") && error->append(projector.empty() ? StringView("unnamed") : projector) && error->append(")."));
    return false;
  }
  String key(error->allocator());
  bool keys_ok = true;
  const StringView prefix = s.sounds() ? "clip.audio." : "clip.vision.";
  const auto named = [&](StringView what) {
    keys_ok = keys_ok && key.assign(prefix) && key.append(what);
    return key.view();
  };
  const auto integer = [&](StringView what, uint32_t fallback) {
    const uint64_t n = file.integer(named(what), fallback);
    return n > 0xFFFFFFFFu ? 0u : static_cast<uint32_t>(n);
  };
  s.width = integer("embedding_length", 0), s.inner = integer("feed_forward_length", 0), s.layers = integer("block_count", 0), s.heads = integer("attention.head_count", 0);
  s.epsilon = static_cast<float>(file.number(named("attention.layer_norm_epsilon"), 1e-6));
  if (s.pictures()) {
    s.side = integer("image_size", 0), s.patch = integer("patch_size", 0);
    s.merge = integer("projector.scale_factor", s.kind == MediaShape::Kind::Gemma3 ? 4 : 2);
    for (const bool spread : {false, true}) {
      GgufArray values = file.array(named(spread ? "image_std" : "image_mean"));
      double v;
      for (uint32_t i = 0; i < 3 && values.next_number(&v); ++i) (spread ? s.deviation : s.mean)[i] = static_cast<float>(v);
    }
  } else {
    s.bands = integer("num_mel_bins", 0), s.stack = integer("projector.stack_factor", 8);
  }
  if (!keys_ok) [[unlikely]] {
    (void)error->assign("There is not enough memory to read the model.");
    return false;
  }
  bool ok = s.width - 1 < 16384 && s.width % 8 == 0 && s.inner - 1 < 65536 && s.inner % 8 == 0 && s.layers - 1 < 256 && s.heads - 1 < 256 && s.width % (s.heads ? s.heads : 1) == 0 &&
            (s.width / (s.heads ? s.heads : 1)) % 8 == 0 && s.epsilon >= 0 && s.epsilon < 1;
  if (s.pictures()) {
    ok = ok && s.side - 1 < 4096 && s.patch - 1 < 256 && s.patch % 2 == 0 && s.side % s.patch == 0 && s.merge - 1 < 64 && (s.side / s.patch) % s.merge == 0;
    for (uint32_t i = 0; i < 3; ++i) ok = ok && s.deviation[i] > 1e-3f && s.deviation[i] < 1e3f && s.mean[i] > -1e3f && s.mean[i] < 1e3f;
    s.positions = ok ? (s.side / s.patch) * (s.side / s.patch) : 0;
    ok = ok && s.positions <= 16384;
  } else {
    ok = ok && s.bands - 1 < 512 && s.bands % 4 == 0 && s.stack - 1 < 64;
  }
  if (!ok) [[unlikely]] {
    (void)error->assign("The model's part for pictures or sound is damaged: its sizes make no sense.");
    return false;
  }
  *shape = s;
  return true;
}

MediaEncoder::MediaEncoder(allocators::IAllocator& allocator) : allocator_(allocator), file_(allocator), layers_(allocator) {}

MediaEncoder::~MediaEncoder() { release(); }

void MediaEncoder::release() {
  if (!device_) return;
  free_work();
  for (BufferId& b : fixed_) device_->destroy_buffer(b), b = 0;
  for (Layer& l : layers_.view()) device_->destroy_buffer(l.buffer), l.buffer = 0;
  device_->destroy_buffer(slot_);
  slot_ = 0, in_slot_ = ~0u;
}

void MediaEncoder::use(ITensorDevice& device, uint64_t memory) {
  if (device_ != &device) release();
  device_ = &device, memory_ = memory;
}

bool MediaEncoder::open(IModelSource& source, String* error) {
  error->clear();
  if (!file_.open(source, error) || !read_media_shape(file_, &shape_, error) || !name_tensors(error)) {
    if (error->empty()) (void)error->assign("There is not enough memory to read the model.");
    return false;
  }
  return true;
}

// Finds every tensor and checks that it has the size it must have.
bool MediaEncoder::name_tensors(String* error) {
  MediaShape& s = shape_;
  bool ok = true;
  const auto is = [&](const TensorInfo* t, uint64_t columns, uint64_t rows, uint64_t deep = 1, uint64_t last = 1) {
    return t && t->bytes && t->dimensions[0] == columns && t->dimensions[1] == rows && t->dimensions[2] == deep && t->dimensions[3] == last;
  };
  const auto vector = [&](StringView name, uint64_t n, bool needed = true) {
    const TensorInfo* t = file_.tensor(name);
    ok = ok && (t ? t->bytes && t->dimensions[0] * t->dimensions[1] == n && t->dimensions[2] == 1 && t->dimensions[3] == 1 && is_float_type(t->type) : !needed);
    return ok ? t : nullptr;
  };
  // (the weights are used as they are: rows of whole eights)
  const auto matrix = [&](StringView name, uint64_t columns, uint64_t rows) {
    const TensorInfo* t = file_.tensor(name);
    ok = ok && is(t, columns, rows) && columns % 8 == 0;
    return ok ? t : nullptr;
  };
  const char side = s.sounds() ? 'a' : 'v';
  String name(allocator_);
  for (uint32_t l = 0; ok && l < s.layers; ++l) {
    Layer layer;
    const auto named = [&](StringView what) {
      name.clear();
      ok = ok && name.push_back(side) && name.append(".blk.") && name.append_uint(l) && name.push_back('.') && name.append(what);
      return name.view();
    };
    struct Vector {
      Part part;
      const char* name;
      bool needed;
    };
    for (const Vector v : {Vector{kNorm1, "ln1.weight", true}, Vector{kNorm1Bias, "ln1.bias", false}, Vector{kNorm2, "ln2.weight", true}, Vector{kNorm2Bias, "ln2.bias", false}, Vector{kQueryBias, "attn_q.bias", false},
                           Vector{kKeyBias, "attn_k.bias", false}, Vector{kValueBias, "attn_v.bias", false}, Vector{kOutputBias, "attn_out.bias", false}})
      layer.tensors[v.part] = vector(named(v.name), s.width, v.needed);
    layer.tensors[kQuery] = matrix(named("attn_q.weight"), s.width, s.width), layer.tensors[kKey] = matrix(named("attn_k.weight"), s.width, s.width);
    layer.tensors[kValue] = matrix(named("attn_v.weight"), s.width, s.width), layer.tensors[kOutput] = matrix(named("attn_out.weight"), s.width, s.width);
    // (files for pictures often have the names of the feed-forward network's two matrices the wrong way round: their sizes tell them apart)
    const TensorInfo* up = file_.tensor(named("ffn_up.weight"));
    const bool swapped = up && up->dimensions[0] != s.width;
    layer.tensors[kUp] = matrix(named(swapped ? "ffn_down.weight" : "ffn_up.weight"), s.width, s.inner), layer.tensors[kDown] = matrix(named(swapped ? "ffn_up.weight" : "ffn_down.weight"), s.inner, s.width);
    layer.tensors[kUpBias] = vector(named(swapped ? "ffn_down.bias" : "ffn_up.bias"), s.inner, false), layer.tensors[kDownBias] = vector(named(swapped ? "ffn_up.bias" : "ffn_down.bias"), s.width, false);
    for (uint32_t p = 0; ok && p < kParts; ++p) {
      if (!layer.tensors[p]) continue;
      layer.offsets[p] = layer.bytes;
      layer.bytes += aligned(p < kVectors ? layer.tensors[p]->dimensions[0] * layer.tensors[p]->dimensions[1] * 4 : layer.tensors[p]->bytes);
    }
    largest_layer_ = layer.bytes > largest_layer_ ? layer.bytes : largest_layer_;
    if (ok && !layers_.push_back(layer)) [[unlikely]] return false;
  }
  const TensorInfo** f = fixed_tensors_;
  if (s.pictures()) {
    f[kPatch] = file_.tensor("v.patch_embd.weight");
    ok = ok && is(f[kPatch], s.patch, s.patch, 3, s.width) && is_float_type(f[kPatch]->type);
    f[kPatchBias] = vector("v.patch_embd.bias", s.width, false);
    f[kPositions] = file_.tensor("v.position_embd.weight");
    ok = ok && is(f[kPositions], s.width, s.positions);
    f[kLastNorm] = vector("v.post_ln.weight", s.width), f[kLastNormBias] = vector("v.post_ln.bias", s.width, false);
  } else {
    f[kConv1] = file_.tensor("a.conv1d.1.weight"), f[kConv2] = file_.tensor("a.conv1d.2.weight");
    ok = ok && is(f[kConv1], 3, s.bands, s.width) && is(f[kConv2], 3, s.width, s.width) && is_float_type(f[kConv1]->type) && is_float_type(f[kConv2]->type);
    f[kConv1Bias] = vector("a.conv1d.1.bias", s.width, false), f[kConv2Bias] = vector("a.conv1d.2.bias", s.width, false);
    f[kPositions] = file_.tensor("a.position_embd.weight");
    s.positions = f[kPositions] && f[kPositions]->rows() <= 16384 ? static_cast<uint32_t>(f[kPositions]->rows()) : 0;
    ok = ok && s.positions > 0 && is(f[kPositions], s.width, s.positions);
    f[kLastNorm] = vector("a.post_ln.weight", s.width), f[kLastNormBias] = vector("a.post_ln.bias", s.width, false);
  }
  const auto out_width = [&](const TensorInfo* t, uint32_t dimension) {
    const uint64_t n = t ? t->dimensions[dimension] : 0;
    ok = ok && n > 0 && n <= 65536 && n % 4 == 0;
    return ok ? static_cast<uint32_t>(n) : 0u;
  };
  switch (s.kind) {
    case MediaShape::Kind::Idefics3:
      f[kProject] = file_.tensor("mm.model.fc.weight");
      s.out_width = out_width(f[kProject], 1);
      ok = ok && is(f[kProject], uint64_t{s.width} * s.merge * s.merge, s.out_width);
      break;
    case MediaShape::Kind::Gemma3:      // (its matrix is stored lying on its side)
      f[kProject] = file_.tensor("mm.input_projection.weight");
      s.out_width = out_width(f[kProject], 0);
      ok = ok && is(f[kProject], s.out_width, s.width) && is_float_type(f[kProject]->type);
      f[kPreNorm] = vector("mm.soft_emb_norm.weight", s.width);
      break;
    default: {
      const uint64_t stacked = uint64_t{s.width} * s.stack;
      f[kProject] = file_.tensor("mm.a.mlp.1.weight"), f[kProject2] = file_.tensor("mm.a.mlp.2.weight");
      const uint64_t middle = f[kProject] ? f[kProject]->dimensions[1] : 0;
      s.out_width = out_width(f[kProject2], 1);
      ok = ok && middle > 0 && middle <= 65536 && middle % 16 == 0 && is(f[kProject], stacked, middle) && is(f[kProject2], middle / 2, s.out_width);
      f[kPreNorm] = vector("mm.a.norm_pre.weight", stacked), f[kMidNorm] = vector("mm.a.norm_mid.weight", middle / 2);
      break;
    }
  }
  activation_ = s.sounds() ? Activation::ExactGelu : Activation::Gelu;
  if (!ok && error->empty()) (void)error->assign("The model's part for pictures or sound is damaged or of a variant that is not supported: a tensor is missing or has another size.");
  return ok;
}

// --- Memory -----------------------------------------------------------------

// The working memory for `count` parts.
uint64_t MediaEncoder::work_bytes(Work which, uint32_t count) const {
  const MediaShape& s = shape_;
  const uint64_t n = count, width = s.width, mlp = n < kMlpAtOnce ? n : kMlpAtOnce, capacity = (n + 3) & ~uint64_t{3};
  const bool sound = s.sounds();
  const uint64_t tokens = sound ? (n + s.stack - 1) / s.stack : s.tokens(), middle = sound ? fixed_tensors_[kProject]->dimensions[1] : 0;
  uint64_t floats = 0;
  switch (which) {
    case kInput: floats = sound ? 2 * n * 3 * s.bands : n * 3 * s.patch * s.patch; break;
    case kFrames: floats = sound ? (2 * n + 1) * width : 0; break;
    case kPicked: floats = sound ? (3 * n > tokens * s.stack ? 3 * n : tokens * s.stack) * width : n * width; break;
    case kIndex: floats = 3 * n + s.stack + 2 * tokens; break;
    case kState: floats = (n + 1) * width; break;      // (and a row of zeros)
    case kNormed:
    case kQueries:
    case kKeys:
    case kValues:
    case kAttended: floats = n * width; break;
    case kGates:
    case kOnes: {
      const uint64_t conv = sound ? 2 * n * width : 0, row = mlp * s.inner, swish = tokens * middle / 2;
      floats = which == kGates ? row : conv > row ? (conv > swish ? conv : swish) : (row > swish ? row : swish);
      break;
    }
    case kMade: floats = tokens * (s.out_width > middle ? s.out_width : middle); break;
    case kMade2: floats = tokens * middle; break;
    case kCachedKeys:
    case kCachedValues: return capacity * width * 2;
    default: break;
  }
  return floats * 4;
}

uint64_t MediaEncoder::memory_needed(const ITensorDevice& device) const {
  uint64_t bytes = largest_layer_;
  for (uint32_t w = 0; w < kWork; ++w) bytes += work_bytes(static_cast<Work>(w), shape_.positions);
  for (const TensorInfo* t : fixed_tensors_)
    if (t) bytes += t->dimensions[0] * t->dimensions[1] * t->dimensions[2] * t->dimensions[3] * 4;
  return bytes + device.working_bytes(uint64_t{shape_.heads} * (shape_.positions + 8) * 4, shape_.positions) + (uint64_t{1} << 20);
}

bool MediaEncoder::make_work(uint32_t count) {
  for (uint32_t w = 0; w < kWork; ++w) {
    const uint64_t bytes = work_bytes(static_cast<Work>(w), count);
    if (bytes && !(work_[w] = device_->create_buffer(bytes, w == kMade))) [[unlikely]] return false;
  }
  const uint64_t ones = work_bytes(kOnes, count) / 4;
  Room<float> one(allocator_, ones);
  if (!one) [[unlikely]] return false;
  one.view().fill(1.0f);
  if (!device_->write(work_[kOnes], 0, raw(one.view()))) [[unlikely]] return false;
  const ArrayView<float> zeros = one.view().at_most(shape_.width);
  zeros.fill(0);
  if (zeros.size() != shape_.width || !device_->write(work_[kState], uint64_t{count} * shape_.width * 4, raw(zeros))) [[unlikely]] return false;
  return !work_[kFrames] || device_->write(work_[kFrames], uint64_t{count} * 2 * shape_.width * 4, raw(zeros));
}

void MediaEncoder::free_work() {
  for (BufferId& b : work_) device_->destroy_buffer(b), b = 0;
}

// A buffer with one tensor. Floats: as 32-bit floats. Turned: a matrix with its rows and columns exchanged. Windows: the weights of a convolution over three
// steps, made the rows of a matrix that takes the three steps' vectors one after the other.
BufferId MediaEncoder::put(const TensorInfo& t, Form form) {
  IModelSource& source = file_.source();
  if (form == Form::AsItIs) {
    const BufferId b = device_->create_buffer(t.bytes);
    Room<uint8_t> piece(allocator_, kPiece);
    bool ok = b && piece;
    for (uint64_t at = 0; ok && at < t.bytes; at += kPiece) {
      const ByteView part = piece.view().at_most(t.bytes - at);
      ok = source.read(t.offset + at, part) && device_->write(b, at, part);
    }
    if (ok) return b;
    device_->destroy_buffer(b);
    return 0;
  }
  const uint64_t columns = t.dimensions[0], rows = t.dimensions[1], all = columns * rows * t.dimensions[2] * t.dimensions[3];
  Room<uint8_t> bytes(allocator_, t.bytes);
  Room<float> values(allocator_, all), changed(allocator_, form == Form::Floats ? 1 : all);
  if (!bytes || !values || !changed || !source.read(t.offset, bytes.view()) || !dequantize_row(t.type, bytes.view(), values.view())) [[unlikely]] return 0;
  ArrayView<float> from = values.view(), to = form == Form::Floats ? from : changed.view();
  if (form == Form::Turned)
    for (uint64_t r = 0; r < rows; ++r)
      for (uint64_t c = 0; c < columns; ++c) to[c * rows + r] = from[r * columns + c];
  if (form == Form::Windows)      // (dimensions: step, vector, result)
    for (uint64_t o = 0; o < t.dimensions[2]; ++o)
      for (uint64_t i = 0; i < rows; ++i)
        for (uint64_t k = 0; k < columns; ++k) to[(o * columns + k) * rows + i] = from[(o * rows + i) * columns + k];
  const BufferId b = device_->create_buffer(all * 4);
  if (b && device_->write(b, 0, raw(to))) return b;
  device_->destroy_buffer(b);
  return 0;
}

bool MediaEncoder::put_fixed() {
  for (uint32_t i = 0; i < kFixed; ++i) {
    if (!fixed_tensors_[i] || fixed_[i]) continue;
    const bool as_it_is = i == kProject2 || (i == kProject && shape_.kind != MediaShape::Kind::Gemma3);
    const Form form = as_it_is ? Form::AsItIs : i == kProject ? Form::Turned : i == kConv1 || i == kConv2 ? Form::Windows : Form::Floats;
    if (!(fixed_[i] = put(*fixed_tensors_[i], form))) [[unlikely]] return false;
  }
  return true;
}

bool MediaEncoder::put_layer(Layer& layer, BufferId to) {
  Room<uint8_t> piece(allocator_, kPiece);
  Room<float> values(allocator_, shape_.inner > shape_.width ? shape_.inner : shape_.width);
  if (!piece || !values) [[unlikely]] return false;
  for (uint32_t p = 0; p < kParts; ++p) {
    const TensorInfo* t = layer.tensors[p];
    if (!t) continue;
    if (p < kVectors) {
      const ArrayView<float> v = values.view().first(t->dimensions[0] * t->dimensions[1]);
      const ByteView bytes = piece.view().first(t->bytes);      // (at most 65536 floats)
      if (!file_.source().read(t->offset, bytes) || !dequantize_row(t->type, bytes, v) || !device_->write(to, layer.offsets[p], raw(v))) [[unlikely]] return false;
      continue;
    }
    for (uint64_t at = 0; at < t->bytes; at += kPiece) {
      const ByteView part = piece.view().at_most(t->bytes - at);
      if (!file_.source().read(t->offset + at, part) || !device_->write(to, layer.offsets[p] + at, part)) [[unlikely]] return false;
    }
  }
  return true;
}

bool MediaEncoder::write_index(ArrayView<const uint32_t> index) { return device_->write(work_[kIndex], 0, index.cast<const uint8_t>()); }

// --- Computing --------------------------------------------------------------

// kState through all layers and the last norm. Between begin() and finish() at its end.
bool MediaEncoder::run_layers(uint32_t count, const bool* cancel) {
  const MediaShape& s = shape_;
  ITensorDevice& d = *device_;
  const uint32_t n = s.width * count;
  AttentionLayout cache;
  cache.heads = cache.kv_heads = s.heads, cache.head_width = s.width / s.heads, cache.capacity = (count + 3) & ~3u, cache.keys = work_[kCachedKeys], cache.values = work_[kCachedValues];
  const auto norm = [&](Floats weight, Floats bias, Floats x, Floats y) {
    d.center(x, y, s.width, count);
    d.normalize(weight, y, y, s.width, count, s.epsilon);
    if (bias.buffer) d.add_to_each(bias, y, s.width, count);
  };
  for (uint32_t l = 0; l < s.layers; ++l) {
    if (!d.finish() || is_set(cancel)) return false;
    Layer& layer = layers_[l];
    if (!layer.buffer && in_slot_ != l) {
      // It gets a place of its own if one for those still to come remains.
      const uint64_t used = d.used_bytes(), spare = slot_ || l + 1 == s.layers ? 0 : largest_layer_;
      layer.buffer = used <= memory_ && memory_ - used >= layer.bytes + spare ? d.create_buffer(layer.bytes) : 0;
      if (!layer.buffer && !slot_ && !(slot_ = d.create_buffer(largest_layer_))) [[unlikely]] return false;
      if (!layer.buffer) in_slot_ = ~0u;
      if (!put_layer(layer, layer.buffer ? layer.buffer : slot_)) [[unlikely]] {
        d.destroy_buffer(layer.buffer);
        layer.buffer = 0;
        return false;
      }
      if (!layer.buffer) in_slot_ = l;
    }
    const BufferId weights = layer.buffer ? layer.buffer : slot_;
    const auto floats = [&](Part p) { return layer.tensors[p] ? Floats{weights, layer.offsets[p]} : Floats{}; };
    const auto multiply = [&](Part p, Part bias, Floats x, Floats y, uint32_t vectors) {
      const TensorInfo& t = *layer.tensors[p];
      d.multiply(Weights{t.type, static_cast<uint32_t>(t.columns()), static_cast<uint32_t>(t.rows()), weights, layer.offsets[p]}, x, y, vectors);
      if (layer.tensors[bias]) d.add_to_each(floats(bias), y, static_cast<uint32_t>(t.rows()), vectors);
    };
    d.begin();
    norm(floats(kNorm1), floats(kNorm1Bias), work(kState), work(kNormed));
    multiply(kQuery, kQueryBias, work(kNormed), work(kQueries), count);
    multiply(kKey, kKeyBias, work(kNormed), work(kKeys), count);
    multiply(kValue, kValueBias, work(kNormed), work(kValues), count);
    d.store_keys(cache, work(kKeys), work(kValues), 0, count);
    d.attend(cache, work(kQueries), work(kAttended), 0, count, 0, static_cast<float>(1 / fmath::sqrt(cache.head_width)), true);
    multiply(kOutput, kOutputBias, work(kAttended), work(kNormed), count);
    d.add(work(kState), 1, work(kNormed), 1, work(kState), n);
    norm(floats(kNorm2), floats(kNorm2Bias), work(kState), work(kNormed));
    for (uint32_t at = 0; at < count; at += kMlpAtOnce) {
      const uint32_t some = count - at < kMlpAtOnce ? count - at : kMlpAtOnce;
      multiply(kUp, kUpBias, work(kNormed).at(uint64_t{at} * s.width), work(kGates), some);
      d.gate(activation_, work(kGates), work(kOnes), work(kGates), s.inner * some);
      multiply(kDown, kDownBias, work(kGates), work(kAttended).at(uint64_t{at} * s.width), some);
    }
    d.add(work(kState), 1, work(kAttended), 1, work(kState), n);
  }
  norm(fixed(kLastNorm), fixed(kLastNormBias), work(kState), work(kNormed));
  d.add(work(kNormed), 1, Floats{}, 0, work(kState), n);
  return true;
}

// kState made into the language model's vectors. Ends what run_layers() left open.
bool MediaEncoder::project(uint32_t count, ArrayView<float> out) {
  const MediaShape& s = shape_;
  ITensorDevice& d = *device_;
  if (!d.finish()) [[unlikely]] return false;
  const uint32_t tokens = static_cast<uint32_t>(out.size() / s.out_width);
  const auto weights = [&](Fixed which, uint32_t columns, uint32_t rows) {
    const bool changed = which == kProject && s.kind == MediaShape::Kind::Gemma3;
    return Weights{changed ? TensorType::F32 : fixed_tensors_[which]->type, columns, rows, fixed_[which], 0};
  };
  if (s.pictures()) {
    const uint32_t across = s.side / s.patch, squares = s.merge * s.merge;
    const bool gemma = s.kind == MediaShape::Kind::Gemma3;
    Room<uint32_t> index(allocator_, count);
    if (!index) [[unlikely]] return false;
    // The patches of each square together, or (Gemma) the first of every square together, then the second, ...: it takes their mean.
    for (uint32_t t = 0; t < tokens; ++t)
      for (uint32_t i = 0; i < squares; ++i) {
        const uint32_t y = t / (across / s.merge) * s.merge + i / s.merge, x = t % (across / s.merge) * s.merge + i % s.merge;
        index.view()[gemma ? i * tokens + t : t * squares + i] = y * across + x;
      }
    if (!write_index(index.view())) [[unlikely]] return false;
    d.begin();
    d.gather(work(kState), work(kIndex), work(kPicked), s.width, count);
    if (gemma) {
      const uint64_t part = uint64_t{tokens} * s.width;
      for (uint32_t i = 1; i < squares; ++i) d.add(work(kPicked), 1, work(kPicked).at(part * i), 1, work(kPicked), static_cast<uint32_t>(part));
      d.add(work(kPicked), 1 / static_cast<float>(squares), Floats{}, 0, work(kPicked), static_cast<uint32_t>(part));
      d.normalize(fixed(kPreNorm), work(kPicked), work(kPicked), s.width, tokens, s.epsilon);
      d.multiply(weights(kProject, s.width, s.out_width), work(kPicked), work(kMade), tokens);
    } else {
      d.multiply(weights(kProject, s.width * squares, s.out_width), work(kPicked), work(kMade), tokens);
    }
  } else {
    const uint32_t stacked = s.width * s.stack, middle = static_cast<uint32_t>(fixed_tensors_[kProject]->rows()), half = middle / 2, rows = tokens * s.stack;
    // First `stack` parts side by side, with zeros behind the last; then the numbers and their gates, which come in one vector.
    Room<uint32_t> index(allocator_, rows + 2 * tokens);
    if (!index) [[unlikely]] return false;
    for (uint32_t i = 0; i < rows; ++i) index.view()[i] = i < count ? i : count;
    for (uint32_t t = 0; t < tokens; ++t) index.view()[rows + t] = t * 2, index.view()[rows + tokens + t] = t * 2 + 1;
    if (!write_index(index.view())) [[unlikely]] return false;
    d.begin();
    d.gather(work(kState), work(kIndex), work(kPicked), s.width, rows);
    d.normalize(fixed(kPreNorm), work(kPicked), work(kPicked), stacked, tokens, 1e-6f);
    d.multiply(weights(kProject, stacked, middle), work(kPicked), work(kMade), tokens);
    d.gather(work(kMade), work(kIndex).at(rows), work(kMade2), half, 2 * tokens);
    d.gate(Activation::Silu, work(kMade2).at(uint64_t{tokens} * half), work(kMade2), work(kMade2), half * tokens);
    d.normalize(fixed(kMidNorm), work(kMade2), work(kMade2), half, tokens, 1e-6f);
    d.multiply(weights(kProject2, half, s.out_width), work(kMade2), work(kMade), tokens);
  }
  return d.finish() && d.read(work_[kMade], 0, raw(out));
}

bool MediaEncoder::encode_picture(ArrayView<const uint32_t> pixels, ArrayView<float> out, const bool* cancel) {
  const MediaShape& s = shape_;
  if (!device_ || !s.pictures() || pixels.size() != uint64_t{s.side} * s.side || out.size() != uint64_t{s.tokens()} * s.out_width) [[unlikely]] return false;
  const uint32_t across = s.side / s.patch, count = s.positions, plane = s.patch * s.patch;
  Room<float> patches(allocator_, uint64_t{count} * plane * 3);
  bool ok = patches && put_fixed() && make_work(count);
  if (ok) {
    for (uint32_t y = 0; y < s.side; ++y)
      for (uint32_t x = 0; x < s.side; ++x) {
        const uint32_t p = pixels[uint64_t{y} * s.side + x];
        const uint64_t at = (uint64_t{y / s.patch} * across + x / s.patch) * plane * 3 + y % s.patch * s.patch + x % s.patch;
        for (uint32_t c = 0; c < 3; ++c) patches.view()[at + c * plane] = (static_cast<float>(p >> (16 - 8 * c) & 255) / 255.0f - s.mean[c]) / s.deviation[c];
      }
    ok = device_->write(work_[kInput], 0, raw(patches.view()));
  }
  if (ok) {
    device_->begin();
    device_->multiply(Weights{TensorType::F32, plane * 3, s.width, fixed_[kPatch], 0}, work(kInput), work(kState), count);
    if (fixed_[kPatchBias]) device_->add_to_each(fixed(kPatchBias), work(kState), s.width, count);
    device_->add(work(kState), 1, fixed(kPositions), 1, work(kState), s.width * count);
    ok = run_layers(count, cancel) && project(count, out);
  }
  (void)device_->finish();
  free_work();
  return ok;
}

bool MediaEncoder::encode_sound(ArrayView<const float> bands, uint32_t frames, ArrayView<float> out, const bool* cancel) {
  const MediaShape& s = shape_;
  if (!device_ || !s.sounds() || frames == 0 || frames > s.most_frames() || bands.size() != uint64_t{frames} * s.bands || out.size() != uint64_t{s.tokens(frames)} * s.out_width) [[unlikely]] return false;
  const uint32_t count = (frames + 1) / 2;
  Room<float> windows(allocator_, uint64_t{frames} * 3 * s.bands);
  Room<uint32_t> index(allocator_, uint64_t{count} * 3);
  bool ok = windows && index && put_fixed() && make_work(count);
  if (ok) {
    // Two convolutions, over three steps each (with silence around the ends), the second with every other step as its middle.
    windows.view().fill(0);
    for (uint32_t t = 0; t < frames; ++t)
      for (uint32_t k = 0; k < 3; ++k)
        if (t + k >= 1 && t + k - 1 < frames) (void)windows.view().subview((uint64_t{t} * 3 + k) * s.bands, s.bands).copy_from(bands.subview(uint64_t{t + k - 1} * s.bands, s.bands));
    for (uint32_t t = 0; t < count; ++t)
      for (uint32_t k = 0; k < 3; ++k) index.view()[uint64_t{t} * 3 + k] = 2 * t + k >= 1 && 2 * t + k - 1 < frames ? 2 * t + k - 1 : 2 * count;
    ok = device_->write(work_[kInput], 0, raw(windows.view())) && write_index(index.view());
  }
  if (ok) {
    device_->begin();
    device_->multiply(Weights{TensorType::F32, 3 * s.bands, s.width, fixed_[kConv1], 0}, work(kInput), work(kFrames), frames);
    if (fixed_[kConv1Bias]) device_->add_to_each(fixed(kConv1Bias), work(kFrames), s.width, frames);
    device_->gate(activation_, work(kFrames), work(kOnes), work(kFrames), s.width * frames);
    device_->gather(work(kFrames), work(kIndex), work(kPicked), s.width, count * 3);
    device_->multiply(Weights{TensorType::F32, 3 * s.width, s.width, fixed_[kConv2], 0}, work(kPicked), work(kState), count);
    if (fixed_[kConv2Bias]) device_->add_to_each(fixed(kConv2Bias), work(kState), s.width, count);
    device_->gate(activation_, work(kState), work(kOnes), work(kState), s.width * count);
    device_->add(work(kState), 1, fixed(kPositions), 1, work(kState), s.width * count);
    ok = run_layers(count, cancel) && project(count, out);
  }
  (void)device_->finish();
  free_work();
  return ok;
}

}  // namespace ai
