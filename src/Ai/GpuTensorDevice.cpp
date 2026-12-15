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

#include "Ai/GpuTensorDevice.hpp"
#include "Ai/IqBlocks.hpp"
#include "Math/FloatMath.hpp"

namespace ai {

namespace {
constexpr uint32_t kMostGroups = 65535;
constexpr uint64_t kMostBufferBytes = 0x7FFFFF00, kSlack = 64;      // (the shaders read whole words and fours: a few bytes beyond the last block)
// A submit ends when it has this much to do, so that no one of them keeps the GPU from drawing for long.
constexpr uint32_t kMostRecorded = 256;
constexpr uint64_t kMostWork = uint64_t{4} << 30;
constexpr uint64_t kScoresBytes = uint64_t{64} << 20;

constexpr uint32_t groups(uint64_t threads, uint32_t group) { return static_cast<uint32_t>((threads + group - 1) / group); }
uint32_t bits(float f) { return __builtin_bit_cast(uint32_t, f); }
uint32_t u32(uint64_t n) { return static_cast<uint32_t>(n); }      // (for offsets in buffers, which are below kMostBufferBytes)
}  // namespace

GpuTensorDevice::GpuTensorDevice(allocators::IAllocator& allocator, graphics::IGraphicsDevice& device, uint64_t memory)
    : allocator_(allocator), device_(device), commands_(device.create_command_buffer()), buffers_(allocator), memory_(memory) {}

GpuTensorDevice::~GpuTensorDevice() {
  if (open_) (void)finish();
  for (const Pipeline& p : pipelines_) {
    if (p.pipeline) device_.destroy_pipeline(p.pipeline);
    if (p.module) device_.destroy_shader_module(p.module);
  }
  for (const Buffer& b : buffers_.view())
    if (b.buffer) device_.destroy_buffer(b.buffer);
  if (commands_) device_.destroy_command_buffer(commands_);
}

bool GpuTensorDevice::usable(const graphics::IGraphicsDevice& device) {
  const graphics::DeviceInfo info = device.info();
  return info.accelerated && (info.features & graphics::kFeatureCompute) != 0;
}

uint64_t GpuTensorDevice::working_bytes(uint64_t scores_of_one, uint32_t batch) const {
  const uint64_t all = scores_of_one * batch, least = scores_of_one > kScoresBytes ? scores_of_one : kScoresBytes;
  return all < least ? all : least;
}

BufferId GpuTensorDevice::create_buffer(uint64_t bytes, bool readable) {
  kernel::ScopedMutex guard(lock_);
  if (bytes == 0 || bytes > kMostBufferBytes || used_ > memory_ || bytes > memory_ - used_) return 0;
  uint32_t slot = 0;
  while (slot < buffers_.count() && buffers_[slot].buffer) ++slot;
  if (slot == buffers_.count() && !buffers_.push_back(Buffer{})) [[unlikely]] return 0;
  graphics::IBuffer* buffer = device_.create_buffer(bytes + kSlack, graphics::kBufferStorage | (readable ? 0u : graphics::kBufferGpuOnly));
  if (!buffer) return 0;
  buffers_[slot] = Buffer{buffer, bytes, readable};
  used_ += bytes;
  return slot + 1;
}

uint64_t GpuTensorDevice::used_bytes() const {
  kernel::ScopedMutex guard(lock_);
  return used_;
}

void GpuTensorDevice::destroy_buffer(BufferId buffer) {
  kernel::ScopedMutex guard(lock_);
  if (buffer == 0 || buffer > buffers_.count() || !buffers_[buffer - 1].buffer) return;
  device_.destroy_buffer(buffers_[buffer - 1].buffer);
  used_ -= buffers_[buffer - 1].bytes;
  buffers_[buffer - 1] = Buffer{};
}

GpuTensorDevice::Buffer GpuTensorDevice::held(BufferId buffer) {
  kernel::ScopedMutex guard(lock_);
  return buffer && buffer <= buffers_.count() ? buffers_[buffer - 1] : Buffer{};
}

bool GpuTensorDevice::write(BufferId buffer, uint64_t offset, ConstByteView bytes) {
  const Buffer b = held(buffer);
  if (!b.buffer || offset > b.bytes || bytes.size() > b.bytes - offset) [[unlikely]] return false;
  return bytes.empty() || b.buffer->write(offset, bytes, false);
}

bool GpuTensorDevice::read(BufferId buffer, uint64_t offset, ByteView bytes) {
  const Buffer b = held(buffer);
  if (!b.buffer || !b.readable || !b.buffer->read_back()) [[unlikely]] return false;
  const ByteView all = b.buffer->map();
  ByteView part;
  const bool ok = all.try_subview(offset, bytes.size(), &part) && bytes.copy_from(part);
  return ok;
}

void GpuTensorDevice::begin() {
  if (open_) return;
  failed_ = !commands_;
  recorded_ = 0, work_ = 0;
  open_ = true;
  if (commands_) commands_->begin();
}

bool GpuTensorDevice::flush() {
  if (!commands_ || recorded_ == 0) return !failed_;
  const bool ok = commands_->end() && device_.submit(commands_);
  failed_ |= !ok;
  recorded_ = 0, work_ = 0;
  commands_->begin();
  return !failed_;
}

bool GpuTensorDevice::finish() {
  if (!open_) return true;
  open_ = false;
  if (!commands_) [[unlikely]] return false;
  const bool ok = commands_->end() && (recorded_ == 0 || device_.submit(commands_));
  return ok && !failed_;
}

bool GpuTensorDevice::has(Floats f, uint64_t count) {
  const Buffer b = held(f.buffer);
  const bool ok = b.buffer && f.offset % 4 == 0 && f.offset <= b.bytes && count <= (b.bytes - f.offset) / 4;
  failed_ |= !ok;
  return ok;
}

GpuTensorDevice::Pipeline* GpuTensorDevice::pipeline(GpuShader shader, TensorType type, uint32_t tokens) {
  const uint32_t wide = tokens == kTokensTogether;
  Pipeline& p = pipelines_[shader == GpuShader::Multiply ? static_cast<uint32_t>(type) * 2 + wide : kWeightTypes * 2 + static_cast<uint32_t>(shader)];
  if (p.tried) return p.pipeline ? &p : nullptr;
  p.tried = true;
  String text(allocator_);
  GpuShaderInfo info;
  if (!write_gpu_shader(shader, type, tokens, &text, &info)) [[unlikely]] return nullptr;
  graphics::ShaderModuleDesc desc;
  desc.stage = graphics::ShaderStage::Compute;
  desc.thread_group[0] = p.group = info.group;
  desc.shared_memory_bytes = info.shared_bytes;
  desc.tgsi = text.c_str();
  desc.tgsi_bindings.storage_count = info.buffers;
  for (uint32_t i = 0; i < info.buffers; ++i) desc.tgsi_bindings.storage[i] = static_cast<uint16_t>(i);
  p.module = device_.create_shader_module(desc);
  p.pipeline = p.module ? device_.create_compute_pipeline(p.module) : nullptr;
  return p.pipeline ? &p : nullptr;
}

void GpuTensorDevice::run(Pipeline* p, std::initializer_list<BufferId> buffers, std::initializer_list<uint32_t> constants, uint32_t x, uint32_t y) {
  if (!p || !open_ || failed_ || x > kMostGroups || y > kMostGroups) [[unlikely]] return fail();
  if (x == 0 || y == 0) return;
  commands_->bind_compute_pipeline(p->pipeline);
  uint32_t slot = 0;
  for (const BufferId id : buffers) {
    const Buffer b = held(id);
    if (!b.buffer) [[unlikely]] return fail();
    commands_->bind_storage_buffer(slot++, b.buffer, 0, b.buffer->size());
  }
  commands_->push_constants(constants.begin(), u32(constants.size() * 4));
  commands_->dispatch(x, y, 1);
  if (++recorded_ >= kMostRecorded || work_ >= kMostWork) (void)flush();
}

void GpuTensorDevice::multiply(const Weights& w, Floats x, Floats y, uint32_t count) {
  const Buffer weights = held(w.buffer);
  const uint64_t row_bytes = tensor_row_bytes(w.type, w.columns);
  const uint32_t alignment = row_bytes && tensor_type_info(w.type).block_bytes % 4 == 0 ? 4 : is_float_type(w.type) ? 4 : 2, least = w.type == TensorType::F32 ? 4 : 8;
  if (!weights.buffer || row_bytes == 0 || w.columns % least || w.offset % alignment || w.offset > weights.bytes || w.rows > (weights.bytes - w.offset) / row_bytes ||
      !has(x, uint64_t{w.columns} * count) || !has(y, uint64_t{w.rows} * count)) [[unlikely]]
    return fail();
  const bool iq = is_iq_type(w.type);
  if (iq && !iq_steps_) {
    iq_steps_ = create_buffer(kIqStepBytes, false);
    if (!iq_steps_ || !write(iq_steps_, 0, iq_steps())) [[unlikely]] {
      destroy_buffer(iq_steps_);
      iq_steps_ = 0;
      return fail();
    }
  }
  uint32_t done = 0;
  for (const uint32_t tokens : {kTokensTogether, 1u}) {
    const uint32_t n = (count - done) / tokens;
    if (n == 0) continue;
    Pipeline* p = pipeline(GpuShader::Multiply, w.type, tokens);
    work_ += row_bytes * w.rows * n;
    const std::initializer_list<uint32_t> places = {u32(w.offset), u32(row_bytes), u32(x.offset), u32(y.offset), w.columns, w.rows, done, 0};
    if (iq) run(p, {w.buffer, x.buffer, y.buffer, iq_steps_}, places, groups(w.rows, 64), n);
    else run(p, {w.buffer, x.buffer, y.buffer}, places, groups(w.rows, 64), n);
    done += n * tokens;
  }
}

void GpuTensorDevice::normalize(Floats weight, Floats x, Floats y, uint32_t width, uint32_t count, float epsilon) {
  const uint64_t n = uint64_t{width} * count;
  if (width % 4 || !has(x, n) || !has(y, n) || (weight.buffer && !has(weight, width))) [[unlikely]] return fail();
  Pipeline* p = pipeline(weight.buffer ? GpuShader::Normalize : GpuShader::NormalizePlain);
  run(p, {weight.buffer ? weight.buffer : x.buffer, x.buffer, y.buffer}, {u32(weight.offset), u32(x.offset), u32(y.offset), 0, width, count, bits(epsilon), 0}, count);
}

void GpuTensorDevice::center(Floats x, Floats y, uint32_t width, uint32_t count) {
  const uint64_t n = uint64_t{width} * count;
  if (width % 4 || !has(x, n) || !has(y, n)) [[unlikely]] return fail();
  run(pipeline(GpuShader::Center), {x.buffer, y.buffer}, {u32(x.offset), u32(y.offset), width, 0}, count);
}

void GpuTensorDevice::add(Floats a, float a_scale, Floats b, float b_scale, Floats y, uint32_t n) {
  if (n % 4 || !has(a, n) || (b.buffer && !has(b, n)) || !has(y, n)) [[unlikely]] return fail();
  const Floats second = b.buffer ? b : a;
  run(pipeline(GpuShader::Add), {a.buffer, second.buffer, y.buffer}, {u32(a.offset), u32(second.offset), u32(y.offset), n / 4, bits(a_scale), bits(b.buffer ? b_scale : 0), 0, 0}, groups(n / 4, 64));
}

void GpuTensorDevice::add_to_each(Floats bias, Floats x, uint32_t width, uint32_t count) {
  if (width % 4 || !has(bias, width) || !has(x, uint64_t{width} * count)) [[unlikely]] return fail();
  const uint32_t n = width / 4 * count;
  run(pipeline(GpuShader::AddToEach), {bias.buffer, x.buffer}, {u32(bias.offset), u32(x.offset), width / 4, n}, groups(n, 64));
}

void GpuTensorDevice::gate(Activation activation, Floats gate, Floats up, Floats y, uint32_t n) {
  if (n % 4 || !has(gate, n) || !has(up, n) || !has(y, n)) [[unlikely]] return fail();
  Pipeline* p = pipeline(activation == Activation::Gelu ? GpuShader::GateGelu : activation == Activation::ExactGelu ? GpuShader::GateExactGelu : GpuShader::GateSilu);
  run(p, {gate.buffer, up.buffer, y.buffer}, {u32(gate.offset), u32(up.offset), u32(y.offset), n / 4}, groups(n / 4, 64));
}

void GpuTensorDevice::rotate(Floats x, Floats turns, uint32_t heads, uint32_t width, uint32_t count, bool neighbours) {
  if (heads == 0 || width % 8 || !has(x, uint64_t{heads} * width * count) || !has(turns, uint64_t{width} * count)) [[unlikely]] return fail();
  const uint32_t n = heads * count * (width / 8);
  run(pipeline(neighbours ? GpuShader::RotateNeighbours : GpuShader::Rotate), {x.buffer, turns.buffer}, {u32(x.offset), u32(turns.offset), heads, width, n, 0, 0, 0}, groups(n, 64));
}

void GpuTensorDevice::store_keys(const AttentionLayout& a, Floats keys, Floats values, uint32_t past, uint32_t count) {
  const uint64_t n = uint64_t{a.kv_heads} * a.head_width * count, all = uint64_t{a.kv_heads} * a.head_width * a.capacity / 2;
  if (n == 0 || a.head_width % 8 || past > a.capacity || count > a.capacity - past || !has(keys, n) || !has(values, n) || !has(Floats{a.keys, 0}, all) || !has(Floats{a.values, 0}, all)) [[unlikely]]
    return fail();
  Pipeline* p = pipeline(GpuShader::StoreKeys);
  run(p, {keys.buffer, a.keys}, {u32(keys.offset), a.kv_heads, a.head_width, u32(n / 8), a.capacity, past, 0, 0}, groups(n / 8, 64));
  run(p, {values.buffer, a.values}, {u32(values.offset), a.kv_heads, a.head_width, u32(n / 8), a.capacity, past, 0, 0}, groups(n / 8, 64));
}

// The room for scores, made anew when it is too small: what is recorded and uses the old one is run first.
bool GpuTensorDevice::ensure_scores(uint64_t bytes) {
  if (scores_bytes_ >= bytes) return true;
  if (!flush()) [[unlikely]] return false;
  destroy_buffer(scores_);
  scores_bytes_ = 0;
  scores_ = create_buffer(bytes, false);
  scores_bytes_ = scores_ ? bytes : 0;
  return scores_ != 0;
}

void GpuTensorDevice::attend(const AttentionLayout& a, Floats queries, Floats y, uint32_t past, uint32_t count, uint32_t window, float scale, bool together) {
  const uint64_t width = uint64_t{a.heads} * a.head_width, all = uint64_t{a.kv_heads} * a.head_width * a.capacity / 2;
  if (width == 0 || a.kv_heads == 0 || a.heads % a.kv_heads || a.head_width % 8 || a.capacity % 4 || count == 0 || past > a.capacity || count > a.capacity - past || !has(queries, width * count) ||
      !has(y, width * count) || !has(Floats{a.keys, 0}, all) || !has(Floats{a.values, 0}, all)) [[unlikely]]
    return fail();
  // Every query's scores are a row: one for each position there is, and one number more.
  const uint32_t positions = (past + count + 3) & ~3u, row = positions + 4, share = a.heads / a.kv_heads;
  const uint64_t one = uint64_t{a.heads} * row * 4, room = working_bytes(one, count);
  if (!ensure_scores(room < working_bytes(uint64_t{a.heads} * (a.capacity + 4) * 4, count) ? working_bytes(uint64_t{a.heads} * (a.capacity + 4) * 4, count) : room)) [[unlikely]] return fail();
  const uint32_t at_once = u32(scores_bytes_ / one);
  for (uint32_t done = 0; done < count;) {
    const uint32_t n = count - done < at_once ? count - done : at_once, rows = n * a.heads;
    const Floats q = queries.at(width * done), out = y.at(width * done);
    run(pipeline(GpuShader::Scores), {q.buffer, a.keys, scores_},
        {u32(q.offset), a.heads, a.head_width, a.capacity, share, past + done, bits(scale), positions, window ? window : 0x40000000u, row, together ? past + count : 0, 0}, groups(positions, 64), rows);
    run(pipeline(GpuShader::Softmax), {scores_}, {positions, row, 0, 0}, rows);
    run(pipeline(GpuShader::Collect), {scores_, a.values, out.buffer}, {u32(out.offset), a.heads, a.head_width, a.capacity, share, positions, row, 0}, a.head_width / 4, rows);
    done += n;
  }
}

void GpuTensorDevice::gather(Floats x, Floats index, Floats y, uint32_t width, uint32_t count) {
  const uint32_t n = width / 4 * count;
  if (width % 4 || !has(x, width) || !has(index, count) || !has(y, uint64_t{width} * count)) [[unlikely]] return fail();
  run(pipeline(GpuShader::Gather), {x.buffer, index.buffer, y.buffer}, {u32(x.offset), u32(index.offset), u32(y.offset), width / 4, n, 0, 0, 0}, groups(n, 64));
}

void GpuTensorDevice::scatter_add(Floats x, Floats index, Floats scale, Floats y, uint32_t width, uint32_t count) {
  const uint32_t n = width / 4 * count;
  if (width % 4 || !has(x, uint64_t{width} * count) || !has(index, count) || !has(scale, count) || !has(y, width)) [[unlikely]] return fail();
  run(pipeline(GpuShader::ScatterAdd), {x.buffer, index.buffer, scale.buffer, y.buffer}, {u32(x.offset), u32(index.offset), u32(scale.offset), u32(y.offset), width / 4, n, 0, 0}, groups(n, 64));
}

// Two rows of weights times a vector, and the result normalized: the GPU's numbers must be those worked out by hand.
bool GpuTensorDevice::self_test() {
  const float values[24] = {1, 2, 3, 4, 5, 6, 7, 8, -1, 0, 1, 0, -1, 0, 1, 0, 1, 1, 1, 1, 2, 2, 2, 2};
  const BufferId in = create_buffer(sizeof(values), false), out = create_buffer(16, true);
  bool ok = in && out && write(in, 0, bytes_of(values));
  float result[2] = {};
  if (ok) {
    Weights w;
    w.columns = 8, w.rows = 2, w.buffer = in;
    begin();
    multiply(w, Floats{in, 64}, Floats{out, 0}, 1);
    ok = finish() && read(out, 0, bytes_of(result)) && result[0] == 62 && result[1] == 0;
  }
  destroy_buffer(in);
  destroy_buffer(out);
  return ok;
}

}  // namespace ai
