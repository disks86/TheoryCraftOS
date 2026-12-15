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

// Host-side tests for the assistant's engine (src/Ai): model files, tokenizer, quantized arithmetic, and whole models on the CPU and on a neural unit, kept in
// memory as a whole or streamed. The models are made here, with random weights (tests/AiTestModel.hpp); what is checked is that every way to compute the same
// model gives the same result, and that the arithmetic agrees with plain loops written here. Damaged files are tried at the end. With real threads
// (tests/HostThreads.cpp), so also under ThreadSanitizer.
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <map>
#include <vector>
#include "Ai/Compute.hpp"
#include "Ai/Engine.hpp"
#include "Ai/Sampler.hpp"
#include "AiTestModel.hpp"
#include "FileSystem/Ram/RamFileSystem.hpp"
#include "Hardware/NeuralProcessingUnit/INeuralProcessingUnit.hpp"

using namespace ai;
using ai_test::RandomShape;

static int g_failed = 0, g_checks = 0;
#define CHECK(...) do { ++g_checks; if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

struct TestAllocator final : allocators::IAllocator {
  int64_t live = 0;
  void* allocate(uint64_t size) override { return allocate_aligned(size, 64); }
  void* allocate_aligned(uint64_t size, uint64_t alignment) override {
    const uint64_t a = alignment < 64 ? 64 : alignment;
    if (size > (uint64_t{1} << 32)) return nullptr;
    void* p = aligned_alloc(a, (size + a - 1) & ~(a - 1));
    if (p) __atomic_fetch_add(&live, 1, __ATOMIC_RELAXED);
    return p;
  }
  void deallocate(void* p) override {
    if (p) __atomic_fetch_sub(&live, 1, __ATOMIC_RELAXED);
    free(p);
  }
};
static TestAllocator g_pool;

struct MemorySource final : IModelSource {
  explicit MemorySource(const std::string& b) : bytes(b) {}
  std::string bytes;
  uint64_t size() const override { return bytes.size(); }
  bool read(uint64_t offset, ByteView out) override {
    if (offset > bytes.size() || out.size() > bytes.size() - offset) return false;
    memcpy(out.data(), bytes.data() + offset, out.size());
    return true;
  }
};

// A neural unit that multiplies as the interface says and does nothing else.
struct TestNpu final : hardware::INeuralProcessingUnit {
  uint32_t calls = 0;
  bool works = true;
  const char* name() const override { return "test NPU"; }
  bool initialize() override { return true; }
  void shutdown() override {}
  uint32_t compute_units() const override { return 1; }
  uint64_t memory_bytes() const override { return 0; }
  bool computes_in_hardware() const override { return true; }
  bool matmul_i8(ArrayView<const int8_t>, ArrayView<const int8_t>, ArrayView<int32_t>, uint32_t, uint32_t, uint32_t) override { return false; }
  struct Matrix {
    std::vector<int8_t> a;
    uint32_t rows, columns;
  };
  std::map<MatrixId, Matrix> matrices;
  MatrixId next = 1;
  std::vector<int32_t> sums;   // [row][strip][vector]
  size_t row_sums = 0;
  MatrixId keep_matrix(ArrayView<const int8_t> a, uint32_t rows, uint32_t columns) override {
    if (a.size() < uint64_t{rows} * columns) return 0;
    matrices[next] = {std::vector<int8_t>(a.data(), a.data() + uint64_t{rows} * columns), rows, columns};
    return next++;
  }
  void drop_matrix(MatrixId id) override { CHECK(matrices.erase(id) == 1); }
  bool multiply_matrix(MatrixId id, ArrayView<const int8_t> v, uint32_t count) override {
    const auto found = matrices.find(id);
    if (!works || found == matrices.end() || count > kMostVectors || v.size() < uint64_t{count} * found->second.columns) return false;
    ++calls;
    const Matrix& m = found->second;
    row_sums = size_t{(m.columns + kStripColumns - 1) / kStripColumns} * count;
    sums.assign(m.rows * row_sums, 0);
    for (uint32_t r = 0; r < m.rows; ++r)
      for (uint32_t t = 0; t < count; ++t)
        for (uint32_t k = 0; k < m.columns; ++k) sums[r * row_sums + k / kStripColumns * count + t] += m.a[uint64_t{r} * m.columns + k] * v[uint64_t{t} * m.columns + k];
    return true;
  }
  bool matrix_sums(uint32_t row, ArrayView<int32_t> out) const override {
    if ((row + 1) * row_sums > sums.size() || out.size() < row_sums) return false;
    for (size_t i = 0; i < row_sums; ++i) out[i] = sums[row * row_sums + i];
    return true;
  }
  bool matmul_f32(ArrayView<const float>, ArrayView<const float>, ArrayView<float>, uint32_t, uint32_t, uint32_t) override { return false; }
  bool activate(ArrayView<float>, hardware::NpuActivation) override { return false; }
  bool softmax(ArrayView<float>) override { return false; }
};

struct Run {
  bool ok = false;
  std::string error;
  std::vector<float> logits;      // after the whole prompt
  WeightStoreStatus weights;
};

static constexpr uint32_t kPrompt = 90;

// Reads a prompt of kPrompt tokens in pieces of `step`.
static Run run(const std::string& model, ITensorDevice& device, uint64_t device_memory, uint64_t host_memory = 0, uint32_t batch = 32, uint32_t step = 40) {
  Run r;
  MemorySource source(model);
  String error(g_pool);
  Engine engine(g_pool, device);
  EngineOptions options;
  options.context = 128, options.device_memory = device_memory, options.host_memory = host_memory, options.batch = batch;
  if (!engine.load(source, options, {}, &error)) return r.error = std::string(error.c_str()), r;
  std::vector<TokenId> tokens;
  for (uint32_t i = 0; i < kPrompt; ++i) tokens.push_back((i * 37 + 11) % 256);
  for (uint32_t at = 0; at < kPrompt; at += step) {
    const uint32_t n = kPrompt - at < step ? kPrompt - at : step;
    if (!engine.read(ArrayView<const TokenId>(tokens.data() + at, n), nullptr)) return r.error = "read", r;
  }
  for (const float f : engine.logits()) r.logits.push_back(f);
  r.weights = engine.weights_status();
  CHECK(engine.position() == kPrompt && engine.context() == 128);
  // Going back and reading the end again is the same as never having gone on.
  engine.rewind(60);
  CHECK(engine.position() == 60 && engine.read(ArrayView<const TokenId>(tokens.data() + 60, kPrompt - 60), nullptr));
  float worst = 0;
  for (uint64_t i = 0; i < r.logits.size(); ++i) worst = fmaxf(worst, fabsf(engine.logits()[i] - r.logits[i]));
  CHECK(worst < 2e-3f);
  // No more than fits.
  CHECK(!engine.read(ArrayView<const TokenId>(tokens.data(), 39), nullptr) && engine.position() == kPrompt);
  const bool cancel = true;
  CHECK(!engine.read(ArrayView<const TokenId>(tokens.data(), 4), &cancel));
  r.ok = true;
  return r;
}

static float difference(const Run& a, const Run& b) {
  if (!a.ok || !b.ok || a.logits.size() != b.logits.size() || a.logits.empty()) return INFINITY;
  float worst = 0, size = 0;
  for (uint64_t i = 0; i < a.logits.size(); ++i) worst = fmaxf(worst, fabsf(a.logits[i] - b.logits[i])), size = fmaxf(size, fabsf(a.logits[i]));
  return worst / size;
}

static void test_arithmetic() {
  // Half precision against the compiler's own.
  uint32_t wrong = 0;
  for (uint32_t h = 0; h < 65536; ++h) {
    const uint16_t bits = static_cast<uint16_t>(h);
    _Float16 f;
    memcpy(&f, &bits, 2);
    const float mine = half_to_float(bits), theirs = static_cast<float>(f);
    if (isnan(theirs)) wrong += !isnan(mine);
    else wrong += mine != theirs || float_to_half(theirs) != bits;
  }
  CHECK(wrong == 0);
  std::mt19937 random(5);
  std::normal_distribution<float> normal(0, 1);
  for (uint32_t i = 0; i < 100000; ++i) {
    const float x = normal(random) * powf(2, static_cast<float>(static_cast<int>(random() % 40) - 24));
    const _Float16 theirs = static_cast<_Float16>(x);
    uint16_t bits;
    memcpy(&bits, &theirs, 2);
    wrong += float_to_half(x) != bits;
  }
  CHECK(wrong == 0);
  // Rows of every quantized type, with arbitrary bytes: taking them apart (what products use) and expanding them (what the embedding uses) agree, and the fast
  // product agrees with the plain one.
  const VectorMath* maths[] = {&portable_math(), &vector_math(true)};
  for (const uint32_t t : {2u, 3u, 6u, 7u, 8u, 10u, 11u, 12u, 13u, 14u, 16u, 17u, 18u, 19u, 20u, 21u, 22u, 23u, 29u}) {
    const TensorType type = static_cast<TensorType>(t);
    const uint64_t bytes = tensor_row_bytes(type, 256);
    CHECK(bytes > 0 && tensor_row_bytes(type, 255) == 0);
    std::vector<uint8_t> row(bytes);
    for (int round = 0; round < 50; ++round) {
      for (uint8_t& b : row) b = static_cast<uint8_t>(random());
      const uint32_t block = tensor_type_info(type).block_bytes;
      if (block != 0)      // (the scales are half precision numbers: no infinities, please. They are at either end of a block)
        for (uint64_t at = 0; at < bytes; at += block)
          for (uint64_t k = 0; k < 2; ++k) {
            for (uint64_t where : {at + k * 2, at + block - 4 + k * 2})
              if (where + 1 < bytes) row[where + 1] = static_cast<uint8_t>((row[where + 1] & 0x83) | 0x2C);
          }
      std::vector<float> expanded(256);
      CHECK(dequantize_row(type, ConstByteView(row.data(), bytes), ArrayView<float>(expanded.data(), 256)));
      std::vector<float> x(256);
      for (float& f : x) f = normal(random);
      for (const VectorMath* math : maths) {
        static UnpackedWeights w;
        uint32_t done = 0;
        double wanted = 0, got = 0, size = 0;
        while (done < 256) {
          const uint32_t n = math->unpack(type, ConstByteView(row.data(), bytes).dropped(done * bytes / 256), &w);
          if (n == 0 || n % 32) { CHECK(false); break; }
          float off = 0;
          for (uint32_t i = 0; i < n; ++i) {
            const uint32_t g = i / 16;
            off = fmaxf(off, fabsf(w.scale[g] * static_cast<float>(w.q[i]) + w.offset[g] - expanded[done + i]) / (1e-6f + fabsf(w.scale[g]) * 128 + fabsf(w.offset[g])));
          }
          CHECK(off < 1e-5f);
          int8_t q[256];
          float scales[8], sums[16];
          for (uint32_t i = 0; i < n; i += 32) scales[i / 32] = math->quantize_32(x.data() + done + i, q + i, sums + i / 16);
          got += math->dot_unpacked(w, q, scales, sums, n);
          for (uint32_t i = 0; i < n; ++i) wanted += double{expanded[done + i]} * x[done + i], size += fabs(double{expanded[done + i]} * x[done + i]);
          done += n;
        }
        CHECK(fabs(got - wanted) < 0.01 * size + 1e-6);
      }
    }
  }
  CHECK(!tensor_type_info(4u) && !tensor_type_info(24u) && !tensor_type_info(0xFFFFFFFFu));
}

static void test_models() {
  WorkerPool pool(g_pool, 3, [] { return true; });
  CHECK(pool.threads() == 3);
  const RandomShape shapes[] = {
      {},
      {"qwen3", 4, 64, 4, 2, 16, 128, 0, 0, true, false, true},
      {"qwen2", 3, 64, 4, 1, 16, 96, 0, 0, false, true, true},
      {"qwen3moe", 4, 64, 4, 2, 16, 64, 8, 2, true, false, true},
      {"granitemoe", 3, 64, 4, 4, 16, 64, 6, 3, false, false, false},
      {"qwen3", 3, 64, 4, 2, 16, 96, 0, 0, true, false, true, 4},
  };
  for (const RandomShape& s : shapes) {
    const std::string model = ai_test::random_model(s);
    CpuTensorDevice cpu(g_pool, pool, uint64_t{1} << 30);
    const Run whole = run(model, cpu, uint64_t{1} << 28);
    CHECK(whole.ok && whole.weights.everything_fits() && whole.weights.bytes_streamed == 0);
    if (!whole.ok) printf("  %s: %s\n", s.architecture, whole.error.c_str());
    // One token at a time: the cache has the same in it.
    CHECK(difference(whole, run(model, cpu, uint64_t{1} << 28, 0, 32, 1)) < 2e-3f);
    // With less and less memory until the engine says it is too little: the result stays the same, and it says what it did.
    bool streamed = false, refused = false;
    for (uint64_t memory = whole.weights.model_bytes + (256 << 10); memory > 1024 && !refused; memory = memory * 7 / 8) {
      const Run r = run(model, cpu, memory);
      if (!r.ok) {
        CHECK(r.error != "read" && !r.error.empty());
        refused = true;
        continue;
      }
      CHECK(difference(whole, r) < 1e-4f && r.weights.device_bytes <= memory);
      if (!r.weights.everything_fits()) {
        CHECK(r.weights.bytes_streamed > 0);
        streamed = true;
      }
    }
    CHECK(streamed && refused);
    // Another seed is another model (or the comparison above would say nothing).
    CHECK(difference(whole, run(ai_test::random_model(s, 2), cpu, uint64_t{1} << 28)) > 0.1f);
    // A neural unit: 8 bits for every number, so only nearly the same.
    TestNpu npu;
    {
      NpuTensorDevice device(g_pool, pool, uint64_t{1} << 30, npu, "test");
      const Run r = run(model, device, uint64_t{1} << 28), less = run(model, device, whole.weights.model_bytes / 2 + (200 << 10));
      CHECK(r.ok && npu.calls > 0 && difference(whole, r) < 0.12f);
      if (less.ok) CHECK(difference(r, less) < 0.05f);      // (a buffer written anew is prepared anew)
      npu.works = false;
      const Run broken = run(model, device, uint64_t{1} << 28);      // (the CPU steps in)
      CHECK(broken.ok && difference(whole, broken) < 1e-4f);
    }
  }
}

static void test_compute_order() {
  TestNpu npu;
  ComputeHardware h;
  h.processors = 4, h.free_memory = uint64_t{1} << 30;
  ComputeDevice d(g_pool);
  CHECK(d.open(h, DeviceKind::TensorUnit) && d.device()->kind() == DeviceKind::Processor);
  h.neural_unit = &npu;
  CHECK(d.open(h, DeviceKind::TensorUnit) && d.device()->kind() == DeviceKind::NeuralUnit);
  CHECK(d.open(h, DeviceKind::Processor) && d.device()->kind() == DeviceKind::Processor);
  WorkerPool pool(g_pool, 1, nullptr);
  CpuTensorDevice tensor_unit(g_pool, pool, 1 << 20);      // (any device will do for "a driver brought one")
  h.tensor_unit = &tensor_unit;
  CHECK(d.open(h, DeviceKind::TensorUnit) && d.device() == &tensor_unit);
  CHECK(d.open(h, DeviceKind::NeuralUnit) && d.device()->kind() == DeviceKind::NeuralUnit);
  d.close();
  CHECK(d.device() == nullptr);
}

static void test_tokenizer() {
  ai_test::ModelWriter w;
  uint32_t size = 0;
  ai_test::byte_vocabulary(w, {{"<|end|>", 3}, {"\xE2\x96\x81", 1}, {"\xE2\x96\x81the", 1}, {"th", 1}, {"he", 1}, {"the", 1}, {"<think>", 4}}, &size);
  MemorySource source(w.file());
  GgufFile file(g_pool);
  String error(g_pool), back(g_pool);
  CHECK(file.open(source, &error));
  Tokenizer t(g_pool);
  CHECK(t.load(file, &error) && t.size() == size);
  List<TokenId> tokens(g_pool);
  const StringView text = "the h\xC3\xA9 <|end|> <think>";
  CHECK(t.encode(text, true, &tokens));
  bool end = false;
  for (const TokenId id : tokens.view()) {
    CHECK(t.decode(id, true, &back));
    end |= id == 256;
  }
  CHECK(end && back == text);
  // What a user says cannot be a control token; it is the same text all the same.
  tokens.clear(), back.clear(), end = false;
  CHECK(t.encode(text, false, &tokens));
  for (const TokenId id : tokens.view()) {
    CHECK(t.decode(id, false, &back));
    end |= id == 256;
  }
  CHECK(!end && back == text);
  CHECK(t.special_length("<|end|>x") == 7 && t.special_length("<|en") == 0 && t.ends_answer(256) && !t.ends_answer(65));
  // Byte-level vocabularies: merges in their order, blanks with the word behind them.
  ai_test::ModelWriter g;
  std::vector<std::string> names;
  for (int c = 33; c < 127; ++c) names.push_back(std::string(1, static_cast<char>(c)));
  names.insert(names.end(), {"\xC4\xA0", "lo", "low", "\xC4\xA0low", "er", "<|im_end|>"});
  std::vector<int32_t> types(names.size(), 1);
  types.back() = 3;
  g.text("tokenizer.ggml.model", "gpt2"), g.text("tokenizer.ggml.pre", "qwen2"), g.texts("tokenizer.ggml.tokens", names), g.numbers("tokenizer.ggml.token_type", 5, types);
  g.texts("tokenizer.ggml.merges", {"l o", "lo w", "\xC4\xA0 low", "e r"});
  MemorySource bytes(g.file());
  GgufFile other(g_pool);
  Tokenizer b(g_pool);
  CHECK(other.open(bytes, &error) && b.load(other, &error));
  tokens.clear(), back.clear();
  CHECK(b.encode("low lower<|im_end|>", true, &tokens));
  for (const TokenId id : tokens.view()) CHECK(b.decode(id, true, &back));
  CHECK(back == "low lower<|im_end|>" && tokens.count() == 4 && b.bytes(tokens[0]) == "low" && b.bytes(tokens[1]) == " low" && b.bytes(tokens[2]) == "er" && b.is_control(tokens[3]));
}

static void test_sampler() {
  const float logits[] = {0, 3, 1, 2.9f, -5, NAN};
  SamplerOptions o;
  o.temperature = 0;
  Sampler likeliest(g_pool, o, 1);
  CHECK(likeliest.pick(ArrayView<const float>(logits, 5), {}) == 1);
  const TokenId recent[] = {1, 1};
  o.repeat_penalty = 1.5f;
  Sampler penal(g_pool, o, 1);
  CHECK(penal.pick(ArrayView<const float>(logits, 5), ArrayView<const TokenId>(recent, 2)) == 3);
  o = SamplerOptions();
  o.temperature = 1, o.top_k = 2, o.top_p = 1;
  Sampler two(g_pool, o, 7);
  uint32_t counts[6] = {};
  for (int i = 0; i < 4000; ++i) ++counts[two.pick(ArrayView<const float>(logits, 5), {}) % 6];
  CHECK(counts[1] + counts[3] == 4000 && counts[1] > 1900 && counts[1] < 2300);      // (e^0.1 to 1: 52.5%)
  const float nothing[] = {NAN, NAN};
  CHECK(two.pick(ArrayView<const float>(nothing, 2), {}) == kNoToken && two.pick({}, {}) == kNoToken);
}

// Files that are cut short or have bits flipped: refused or read, never a crash (the sanitizers watch), and never loaded with sizes that make no sense.
// The speeds of a stretched model's pairs against the YaRN paper's formulas (arXiv 2309.00071, section 3.4), worked out with the C library.
static void test_yarn() {
  struct Case {
    uint32_t width, context;
    double base, factor;
  };
  for (const Case& c : {Case{128, 32768, 1e6, 4}, Case{128, 4096, 1e4, 16}, Case{64, 8192, 5e5, 8}, Case{16, 64, 1e4, 4}, Case{16, 64, 1e4, 1}}) {
    ai_test::ModelWriter w;
    uint32_t vocabulary = 0;
    w.text("general.architecture", "qwen3");
    w.integer("qwen3.block_count", 1), w.integer("qwen3.embedding_length", c.width), w.integer("qwen3.context_length", c.context), w.integer("qwen3.attention.head_count", 1), w.integer("qwen3.feed_forward_length", 8);
    w.real("qwen3.rope.freq_base", static_cast<float>(c.base)), w.text("qwen3.rope.scaling.type", "yarn"), w.real("qwen3.rope.scaling.factor", static_cast<float>(c.factor));
    w.integer("qwen3.rope.scaling.original_context_length", c.context);
    ai_test::byte_vocabulary(w, {}, &vocabulary);
    const std::string bytes = w.file();
    MemorySource source(bytes);
    GgufFile file(g_pool);
    String error(g_pool);
    ModelShape s;
    CHECK(file.open(source, &error) && read_model_shape(file, &s, &error));
    const auto pair_of = [&](double turns) { return c.width * log(c.context / (turns * 2 * M_PI)) / (2 * log(c.base)); };
    const double low = fmax(floor(pair_of(32)), 0), high = fmin(ceil(pair_of(1)), c.width - 1);
    bool kept = false, stretched = false;
    for (uint32_t i = 0; i < c.width / 2; ++i) {
      const double plain = 1 / pow(c.base, 2.0 * i / c.width), ramp = fmin(fmax((i - low) / (high - low), 0), 1), wanted = plain / c.factor * ramp + plain * (1 - ramp);
      CHECK(fabs(s.turn_speed(i) - wanted) < 1e-9 * wanted);
      kept |= s.turn_speed(i) == plain || fabs(s.turn_speed(i) / plain - 1) < 1e-12, stretched |= fabs(s.turn_speed(i) * c.factor / plain - 1) < 1e-9;
    }
    CHECK(kept && (stretched || c.context == 64) && s.turn_speed(c.width / 2) == 0);
    CHECK(fabs(s.rope_magnitude - (0.1 * log(c.factor) + 1)) < 1e-9 && s.context == c.context * static_cast<uint32_t>(c.factor));
  }
}

static void test_damaged() {
  WorkerPool pool(g_pool, 2, nullptr);
  CpuTensorDevice cpu(g_pool, pool, uint64_t{1} << 28);
  RandomShape small;
  small.yarn = 2;
  small.layers = 1, small.width = 32, small.heads = 2, small.kv_heads = 1, small.feed_forward = 32;
  const std::string good = ai_test::random_model(small);
  const uint64_t head = good.find("blk.0.ffn_down.weight") + 100;
  uint32_t loaded = 0, refused = 0;
  const auto attempt = [&](const std::string& bytes) {
    MemorySource source(bytes);
    String error(g_pool);
    Engine engine(g_pool, cpu);
    EngineOptions options;
    options.context = 64, options.device_memory = uint64_t{1} << 24;
    if (!engine.load(source, options, {}, &error)) {
      CHECK(!error.empty());
      ++refused;
      return;
    }
    ++loaded;
    const TokenId tokens[] = {1, 2, 3};
    if (engine.read(ArrayView<const TokenId>(tokens, 3), nullptr)) CHECK(engine.logits().size() > 0);
  };
  for (uint64_t n = 0; n < head; n += n < 200 ? 1 : 97) attempt(good.substr(0, n));
  CHECK(loaded == 0);
  attempt(good.substr(0, good.size() - 64));
  CHECK(loaded == 0);
  std::mt19937 random(9);
  for (int i = 0; i < 1500; ++i) {
    std::string bytes = good;
    for (uint32_t flips = 1 + random() % 4; flips > 0; --flips) bytes[random() % head] ^= static_cast<char>(1u << (random() % 8));
    attempt(bytes);
  }
  attempt(good);
  CHECK(loaded > 0 && refused > 0);
  printf("damaged files: %u loaded, %u refused\n", loaded, refused);
}

int main() {
  test_arithmetic();
  test_tokenizer();
  test_sampler();
  test_compute_order();
  test_yarn();
  test_models();
  test_damaged();
  CHECK(g_pool.live == 0);
  if (g_failed) return printf("AiEngineTest: %d of %d checks FAILED\n", g_failed, g_checks), 1;
  printf("AiEngineTest: all %d checks passed\n", g_checks);
}
