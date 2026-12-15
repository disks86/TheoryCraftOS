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

// What lets the assistant see and hear (src/Ai/MediaEncoder, MediaInput): the encoders against the same calculation written down plainly here, with the weights
// on the device and taking turns; pictures and recordings made ready; damaged files; and vectors read by the engine in place of words.
//   tests/run_host_tests.sh AiMediaTest
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <functional>
#include "Ai/CpuTensorDevice.hpp"
#include "Ai/Engine.hpp"
#include "Ai/MediaInput.hpp"
#include "AiTestModel.hpp"
#include "Media/ImageCodecs.hpp"

using namespace ai;
using ai_test::EncoderShape;

static int g_failed = 0, g_checks = 0;
#define CHECK(...) do { ++g_checks; if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

struct TestAllocator final : allocators::IAllocator {
  int64_t live = 0, left = -1;      // left: allocations until they fail (-1: never)
  void* allocate(uint64_t size) override { return allocate_aligned(size, 64); }
  void* allocate_aligned(uint64_t size, uint64_t alignment) override {
    if (left == 0) return nullptr;
    if (left > 0) --left;
    const uint64_t a = alignment < 64 ? 64 : alignment;
    if (size > (uint64_t{1} << 30)) return nullptr;
    void* p = aligned_alloc(a, (size + a - 1) & ~(a - 1));
    if (p) ++live, memset(p, 0xCD, size);      // (what is read before it is written shows)
    return p;
  }
  void deallocate(void* p) override {
    if (p) --live;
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

// --- The calculation, written down plainly ----------------------------------

using Row = std::vector<double>;
using Rows = std::vector<Row>;
using Values = std::map<std::string, std::vector<float>>;

static Row times(const std::vector<float>& m, const Row& x) {      // rows of x.size()
  Row y(m.size() / x.size());
  for (size_t r = 0; r < y.size(); ++r)
    for (size_t c = 0; c < x.size(); ++c) y[r] += m[r * x.size() + c] * x[c];
  return y;
}
static void plus(Row& y, const std::vector<float>& b) {
  for (size_t i = 0; i < y.size(); ++i) y[i] += b[i];
}
static Row normed(const Row& x, const std::vector<float>& weight, const std::vector<float>* bias, double epsilon) {      // with a bias: LayerNorm, else by the root of the mean square
  double mean = 0, square = 0;
  if (bias) for (const double v : x) mean += v / static_cast<double>(x.size());
  for (const double v : x) square += (v - mean) * (v - mean) / static_cast<double>(x.size());
  Row y = x;
  for (size_t i = 0; i < x.size(); ++i) y[i] = (x[i] - mean) / sqrt(square + epsilon) * weight[i] + (bias ? (*bias)[i] : 0);
  return y;
}

static Rows reference(const EncoderShape& s, Values& v, const std::vector<uint32_t>& pixels, const std::vector<float>& bands) {
  const std::string t = s.sound() ? "a." : "v.";
  const auto gelu = [&](double x) { return s.sound() ? x * (0.5 + 0.5 * erf(x / sqrt(2.0))) : 0.5 * x * (1 + tanh(sqrt(2 / M_PI) * (x + 0.044715 * x * x * x))); };
  Rows state;
  if (s.sound()) {
    const auto convolve = [&](const Rows& in, const std::string& name, uint32_t step) {
      Rows out;
      const size_t wide = in[0].size();
      for (size_t at = 0; at < in.size(); at += step) {
        Row y(s.width);
        for (uint32_t o = 0; o < s.width; ++o) {
          for (int k = -1; k <= 1; ++k)
            if (static_cast<int>(at) + k >= 0 && at + k < in.size())
              for (size_t i = 0; i < wide; ++i) y[o] += v[name + ".weight"][(o * wide + i) * 3 + static_cast<size_t>(k + 1)] * in[at + k][i];
          y[o] = gelu(y[o] + v[name + ".bias"][o]);
        }
        out.push_back(y);
      }
      return out;
    };
    Rows in;
    for (size_t f = 0; f < bands.size(); f += s.bands) in.emplace_back(bands.begin() + static_cast<long>(f), bands.begin() + static_cast<long>(f + s.bands));
    state = convolve(convolve(in, "a.conv1d.1", 1), "a.conv1d.2", 2);
  } else {
    const double mean[] = {0.4f, 0.5f, 0.6f}, spread[] = {0.5f, 0.25f, 0.3f};
    for (uint32_t y = 0; y < s.side; y += s.patch)
      for (uint32_t x = 0; x < s.side; x += s.patch) {
        Row patch;
        for (int c = 0; c < 3; ++c)
          for (uint32_t i = 0; i < s.patch; ++i)
            for (uint32_t j = 0; j < s.patch; ++j) patch.push_back(((pixels[(y + i) * s.side + x + j] >> (16 - 8 * c) & 255) / 255.0 - mean[c]) / spread[c]);
        Row e = times(v["v.patch_embd.weight"], patch);
        plus(e, v["v.patch_embd.bias"]);
        state.push_back(e);
      }
  }
  for (size_t i = 0; i < state.size(); ++i)
    for (uint32_t k = 0; k < s.width; ++k) state[i][k] += v[t + "position_embd.weight"][i * s.width + k];
  for (uint32_t l = 0; l < s.layers; ++l) {
    const std::string b = t + "blk." + std::to_string(l) + ".", up = b + (s.sound() ? "ffn_up" : "ffn_down"), down = b + (s.sound() ? "ffn_down" : "ffn_up");
    Rows q, k, o;
    Rows w;
    for (const Row& x : state) {
      const Row n = normed(x, v[b + "ln1.weight"], &v[b + "ln1.bias"], 1e-5);
      q.push_back(times(v[b + "attn_q.weight"], n)), plus(q.back(), v[b + "attn_q.bias"]);
      k.push_back(times(v[b + "attn_k.weight"], n));
      if (!s.sound()) plus(k.back(), v[b + "attn_k.bias"]);
      w.push_back(times(v[b + "attn_v.weight"], n)), plus(w.back(), v[b + "attn_v.bias"]);
    }
    const uint32_t one = s.width / s.heads;
    for (size_t i = 0; i < state.size(); ++i) {
      Row seen(s.width);
      for (uint32_t h = 0; h < s.heads; ++h) {
        Row share;
        double sum = 0;
        for (size_t j = 0; j < state.size(); ++j) {
          double score = 0;
          for (uint32_t c = h * one; c < (h + 1) * one; ++c) score += q[i][c] * k[j][c];
          share.push_back(exp(score / sqrt(static_cast<double>(one)))), sum += share.back();
        }
        for (size_t j = 0; j < state.size(); ++j)
          for (uint32_t c = h * one; c < (h + 1) * one; ++c) seen[c] += share[j] / sum * w[j][c];
      }
      Row y = times(v[b + "attn_out.weight"], seen);
      plus(y, v[b + "attn_out.bias"]);
      o.push_back(y);
    }
    for (size_t i = 0; i < state.size(); ++i) {
      for (uint32_t c = 0; c < s.width; ++c) state[i][c] += o[i][c];
      Row m = times(v[up + ".weight"], normed(state[i], v[b + "ln2.weight"], &v[b + "ln2.bias"], 1e-5));
      plus(m, v[up + ".bias"]);
      for (double& x : m) x = gelu(x);
      Row y = times(v[down + ".weight"], m);
      plus(y, v[down + ".bias"]);
      for (uint32_t c = 0; c < s.width; ++c) state[i][c] += y[c];
    }
  }
  for (Row& x : state) x = normed(x, v[t + "post_ln.weight"], &v[t + "post_ln.bias"], 1e-5);
  Rows out;
  if (s.sound()) {
    for (size_t at = 0; at < state.size(); at += s.stack) {
      Row all;
      for (size_t i = at; i < at + s.stack; ++i)
        for (uint32_t c = 0; c < s.width; ++c) all.push_back(i < state.size() ? state[i][c] : 0);
      const Row m = times(v["mm.a.mlp.1.weight"], normed(all, v["mm.a.norm_pre.weight"], nullptr, 1e-6));
      Row half(s.middle / 2);
      for (size_t i = 0; i < half.size(); ++i) half[i] = m[i] * m[i + half.size()] / (1 + exp(-m[i + half.size()]));
      out.push_back(times(v["mm.a.mlp.2.weight"], normed(half, v["mm.a.norm_mid.weight"], nullptr, 1e-6)));
    }
    return out;
  }
  const uint32_t across = s.side / s.patch;
  for (uint32_t y = 0; y < across; y += s.merge)
    for (uint32_t x = 0; x < across; x += s.merge) {
      Row side_by_side, mean(s.width);
      for (uint32_t i = 0; i < s.merge; ++i)
        for (uint32_t j = 0; j < s.merge; ++j)
          for (uint32_t c = 0; c < s.width; ++c) {
            const double value = state[(y + i) * across + x + j][c];
            side_by_side.push_back(value), mean[c] += value / (s.merge * s.merge);
          }
      if (s.kind != "gemma3") {
        out.push_back(times(v["mm.model.fc.weight"], side_by_side));
        continue;
      }
      const Row n = normed(mean, v["mm.soft_emb_norm.weight"], nullptr, 1e-5);
      Row o(s.out);
      for (uint32_t c = 0; c < s.width; ++c)
        for (uint32_t i = 0; i < s.out; ++i) o[i] += v["mm.input_projection.weight"][c * s.out + i] * n[c];
      out.push_back(o);
    }
  return out;
}

static void test_encoders() {
  constexpr double kClose = 1.5e-3;      // (keys and values are kept in half precision, which rounds them by up to 5e-4)
  WorkerPool pool(g_pool, 3, nullptr);
  for (const char* kind : {"idefics3", "gemma3", "ultravox"})
    for (const uint32_t frames : {40u, 33u, 1u}) {
      EncoderShape s;
      s.kind = kind;
      if (!s.sound() && frames != 40) continue;
      Values values;
      const std::string file = ai_test::encoder_model(s, 7, &values);
      std::mt19937 random(frames);
      std::vector<uint32_t> pixels(s.side * s.side);
      std::vector<float> bands(uint64_t{frames} * s.bands);
      for (uint32_t& p : pixels) p = static_cast<uint32_t>(random()) | 0xFF000000u;
      for (float& f : bands) f = static_cast<float>(random() % 1000) / 500 - 1;
      const Rows right = reference(s, values, pixels, bands);
      for (const uint64_t memory : {uint64_t{0}, uint64_t{1} << 30}) {      // (the layers take turns; they all stay)
        CpuTensorDevice device(g_pool, pool, uint64_t{1} << 30);
        MemorySource source(file);
        String error(g_pool);
        MediaEncoder encoder(g_pool);
        CHECK(encoder.open(source, &error));
        encoder.use(device, memory);
        const uint32_t tokens = encoder.shape().tokens(frames);
        CHECK(tokens == right.size() && encoder.shape().out_width == s.out && encoder.shape().pictures() != s.sound() && encoder.shape().sounds() == s.sound());
        std::vector<float> out(uint64_t{tokens} * s.out);
        const ArrayView<float> to(out.data(), out.size());
        for (int again = 0; again < 2; ++again) {
          std::fill(out.begin(), out.end(), -9.0f);
          CHECK(s.sound() ? encoder.encode_sound(ArrayView<const float>(bands.data(), bands.size()), frames, to, nullptr) : encoder.encode_picture(ArrayView<const uint32_t>(pixels.data(), pixels.size()), to, nullptr));
          double worst = 0, most = 0;
          for (size_t i = 0; i < out.size(); ++i) worst = fmax(worst, fabs(out[i] - right[i / s.out][i % s.out])), most = fmax(most, fabs(right[i / s.out][i % s.out]));
          if (!(worst < kClose * most)) printf("  %s, %u frames: largest %g, worst error %g\n", kind, frames, most, worst);
          CHECK(worst < kClose * most && most > 0.1);
        }
        CHECK(memory || device.used_bytes() < encoder.memory_needed(device));
        // Not what it takes: refused. And a request to stop is heard.
        const bool stop = true;
        CHECK(!encoder.encode_picture(ArrayView<const uint32_t>(pixels.data(), pixels.size() - 1), to, nullptr) && !encoder.encode_sound(ArrayView<const float>(bands.data(), bands.size()), frames + 1, to, nullptr));
        CHECK(!(s.sound() ? encoder.encode_sound(ArrayView<const float>(bands.data(), bands.size()), frames, to, &stop) : encoder.encode_picture(ArrayView<const uint32_t>(pixels.data(), pixels.size()), to, &stop)));
      }
      {      // too little memory on the device: no, but nothing worse, and nothing is left there
        CpuTensorDevice device(g_pool, pool, 40000);
        MemorySource source(file);
        String error(g_pool);
        MediaEncoder encoder(g_pool);
        std::vector<float> out(right.size() * s.out);
        CHECK(encoder.open(source, &error));
        encoder.use(device, 40000);
        const ArrayView<float> to(out.data(), out.size());
        CHECK(!(s.sound() ? encoder.encode_sound(ArrayView<const float>(bands.data(), bands.size()), frames, to, nullptr) : encoder.encode_picture(ArrayView<const uint32_t>(pixels.data(), pixels.size()), to, nullptr)) || frames == 1);
      }
    }
}

static void test_damaged() {
  WorkerPool pool(g_pool, 1, nullptr);
  CpuTensorDevice device(g_pool, pool, uint64_t{1} << 26);
  std::mt19937 random(5);
  for (const char* kind : {"idefics3", "gemma3", "ultravox"}) {
    EncoderShape s;
    s.kind = kind, s.layers = 1, s.side = 16;
    const std::string good = ai_test::encoder_model(s);
    const uint64_t head = good.find("post_ln.bias") + 60;
    uint32_t opened = 0, refused = 0;
    const auto attempt = [&](const std::string& bytes) {
      MemorySource source(bytes);
      String error(g_pool);
      MediaEncoder encoder(g_pool);
      if (!encoder.open(source, &error)) {
        CHECK(!error.empty());
        ++refused;
        return;
      }
      ++opened;
      encoder.use(device, 1 << 20);
      const MediaShape& m = encoder.shape();
      const uint32_t frames = m.most_frames() < 8 ? m.most_frames() : 8;
      if (m.side > 256 || m.out_width > 4096) return;
      std::vector<float> out(uint64_t{m.tokens(frames)} * m.out_width), bands(uint64_t{frames} * m.bands);
      const std::vector<uint32_t> pixels(uint64_t{m.side} * m.side, 0xFF808080);
      (void)(m.sounds() ? encoder.encode_sound(ArrayView<const float>(bands.data(), bands.size()), frames, ArrayView<float>(out.data(), out.size()), nullptr)
                        : encoder.encode_picture(ArrayView<const uint32_t>(pixels.data(), pixels.size()), ArrayView<float>(out.data(), out.size()), nullptr));
    };
    for (uint64_t n = 0; n < head; n += n < 100 ? 1 : 61) attempt(good.substr(0, n));
    attempt(good.substr(0, good.size() - 64));
    CHECK(opened == 0);
    for (int i = 0; i < 1200; ++i) {
      std::string bytes = good;
      for (uint32_t flips = 1 + random() % 4; flips > 0; --flips) bytes[random() % head] ^= static_cast<char>(1u << (random() % 8));
      attempt(bytes);
    }
    attempt(good);
    CHECK(opened > 0 && refused > 0);
  }
  // Memory that runs out at any point.
  for (int64_t n = 0; n < 400; n += 3) {
    MemorySource source(ai_test::encoder_model(EncoderShape{}));
    String error(g_pool);
    g_pool.left = n;
    {
      MediaEncoder encoder(g_pool);
      std::vector<float> out(4 * 96);
      const std::vector<uint32_t> pixels(32 * 32, 0xFF808080);
      if (encoder.open(source, &error)) {
        encoder.use(device, 1 << 26);
        (void)encoder.encode_picture(ArrayView<const uint32_t>(pixels.data(), pixels.size()), ArrayView<float>(out.data(), out.size()), nullptr);
      }
    }
    g_pool.left = -1;
  }
  CHECK(device.used_bytes() == 0);
  // Other files, and kinds nobody has heard of.
  String error(g_pool);
  for (const std::string& bytes : {ai_test::scripted_model(), [] { EncoderShape s; s.kind = "unheard-of"; return ai_test::encoder_model(s); }()}) {
    MemorySource source(bytes);
    MediaEncoder encoder(g_pool);
    CHECK(!encoder.open(source, &error) && !error.empty());
  }
  CHECK(error.view().contains("unheard-of"));
}

// --- Making ready -------------------------------------------------------------

static void test_pictures() {
  std::vector<uint32_t> from(60 * 40), to(31 * 77);
  const ArrayView<const uint32_t> in(from.data(), from.size());
  for (const bool sharp : {false, true}) {      // one colour stays it, whatever the sizes
    std::fill(from.begin(), from.end(), 0xFF3070C1);
    CHECK(scale_picture(in, 60, 40, ArrayView<uint32_t>(to.data(), to.size()), 31, 77, sharp, g_pool));
    for (const uint32_t p : to) if (p != 0xFF3070C1) { CHECK(p == 0xFF3070C1); break; }
    // A slope stays one, with its middle in the middle.
    for (uint32_t i = 0; i < from.size(); ++i) from[i] = 0xFF000000u | (i % 60 * 4) << 8;
    CHECK(scale_picture(in, 60, 40, ArrayView<uint32_t>(to.data(), to.size()), 31, 77, sharp, g_pool));
    for (uint32_t x = 4; x < 27; ++x) CHECK(abs(static_cast<int>(to[31 * 30 + x] >> 8 & 255) - static_cast<int>(((x + 0.5) * 60 / 31 - 0.5) * 4 + 0.5)) <= 1);
  }
  CHECK(!scale_picture(in, 60, 41, ArrayView<uint32_t>(to.data(), to.size()), 31, 77, true, g_pool) && !scale_picture(in, 60, 40, ArrayView<uint32_t>(to.data(), 0), 0, 77, true, g_pool));

  MediaShape s;
  s.kind = MediaShape::Kind::Idefics3, s.side = 64, s.patch = 8, s.merge = 4, s.positions = 64;
  const auto parts_of = [&](uint32_t width, uint32_t height, MediaParts* parts) {
    media::Image picture(g_pool);
    ByteBuffer file(g_pool);
    String error(g_pool);
    CHECK(picture.create(width, height));
    picture.set_has_alpha(true);
    for (uint32_t y = 0; y < height; ++y)
      for (uint32_t x = 0; x < width; ++x) picture.frame(0)[uint64_t{y} * width + x] = x < width / 2 ? 0xFFFF0000 : 0x00000000;      // red; and nothing, which is white
    CHECK(media::encode_png(picture, 1, &file) && prepare_picture(file.view(), s, parts, &error));
  };
  MediaParts parts(g_pool);
  parts_of(40, 30, &parts);
  CHECK(parts.count() == 1 && parts[0]->tokens == 4 && parts[0]->before == "<fake_token_around_image><global-img>" && parts[0]->after == "<fake_token_around_image>" && parts[0]->pixels().size() == 64 * 64);
  CHECK(parts[0]->pixels()[64 * 10 + 3] == 0xFFFF0000 && parts[0]->pixels()[64 * 10 + 60] == 0xFFFFFFFF);
  parts_of(128, 60, &parts);      // two squares in one row, and the whole
  CHECK(parts.count() == 3 && parts[0]->before == "<fake_token_around_image><row_1_col_1>" && parts[0]->after.empty() && parts[1]->before == "<fake_token_around_image><row_1_col_2>" && parts[1]->after == "\n" &&
        parts[2]->before == "\n<fake_token_around_image><global-img>");
  CHECK(parts[0]->pixels()[64 * 10 + 30] == 0xFFFF0000 && parts[1]->pixels()[64 * 10 + 30] == 0xFFFFFFFF);
  parts_of(1000, 3, &parts);      // (no more than four across)
  CHECK(parts.count() == 5);
  parts_of(1000, 1000, &parts);
  CHECK(parts.count() == 17);
  s.kind = MediaShape::Kind::Gemma3;
  parts_of(1000, 3, &parts);
  CHECK(parts.count() == 1 && parts[0]->before == "\n\n<start_of_image>" && parts[0]->after == "<end_of_image>\n\n");
  String error(g_pool);
  CHECK(!prepare_picture(StringView("not a picture").bytes(), s, &parts, &error) && !error.empty() && parts.count() == 0);
  s.kind = MediaShape::Kind::Ultravox, s.bands = 8, s.positions = 50;
  CHECK(!prepare_sound(StringView("RIFF but no sound").bytes(), s, &parts, &error) && !error.empty());
}

static std::string wave(uint32_t rate, uint32_t channels, double seconds, const std::function<double(double)>& sound) {
  std::string data, out;
  const auto number = [](std::string& to, uint32_t n, int bytes) {
    for (int i = 0; i < bytes; ++i) to.push_back(static_cast<char>(n >> 8 * i));
  };
  for (uint32_t i = 0; i < rate * seconds; ++i)
    for (uint32_t c = 0; c < channels; ++c) number(data, static_cast<uint32_t>(static_cast<int>(lrint(sound(static_cast<double>(i) / rate) * 32767 * (channels == 2 ? (c ? 1.5 : 0.5) : 1)))), 2);
  out = "RIFF", number(out, static_cast<uint32_t>(data.size()) + 36, 4), out += "WAVEfmt ", number(out, 16, 4), number(out, 1, 2), number(out, channels, 2), number(out, rate, 4), number(out, rate * channels * 2, 4);
  number(out, channels * 2, 2), number(out, 16, 2), out += "data", number(out, static_cast<uint32_t>(data.size()), 4);
  return out + data;
}

static void test_sound() {
  // Against the definition, with a Fourier transform as it is written in books.
  constexpr uint32_t kBands = 80;
  std::mt19937 random(2);
  std::vector<float> samples(16000 / 4 + 100);
  for (size_t i = 0; i < samples.size(); ++i) samples[i] = static_cast<float>(0.4 * sin(i * 0.3) + 0.1 * sin(i * 1.7) + (random() % 1000) * 1e-5);
  const size_t frames = samples.size() / 160;
  std::vector<float> out(frames * kBands);
  CHECK(sound_bands(ArrayView<const float>(samples.data(), samples.size()), kBands, ArrayView<float>(out.data(), out.size()), g_pool));
  const auto mel = [](double f) { return f < 1000 ? f / (200.0 / 3) : 15 + log(f / 1000) / (log(6.4) / 27); };
  const auto hertz = [](double m) { return m < 15 ? m * 200 / 3 : 1000 * exp(log(6.4) / 27 * (m - 15)); };
  std::vector<double> levels;
  double most = -1e9;
  for (size_t f = 0; f < frames; ++f) {
    std::vector<double> power(201);
    for (int t = 0; t <= 200; ++t) {
      double re = 0, im = 0;
      for (int i = 0; i < 400; ++i) {
        long at = static_cast<long>(f * 160) + i - 200;
        if (at < 0) at = -at;
        if (at >= static_cast<long>(samples.size())) at = 2 * static_cast<long>(samples.size()) - 2 - at;
        const double x = samples[static_cast<size_t>(at)] * (0.5 - 0.5 * cos(2 * M_PI * i / 400));
        re += x * cos(2 * M_PI * i * t / 400), im -= x * sin(2 * M_PI * i * t / 400);
      }
      power[static_cast<size_t>(t)] = re * re + im * im;
    }
    for (uint32_t b = 0; b < kBands; ++b) {
      const double low = hertz(mel(8000) * b / (kBands + 1)), middle = hertz(mel(8000) * (b + 1) / (kBands + 1)), high = hertz(mel(8000) * (b + 2) / (kBands + 1));
      double sum = 0;
      for (int t = 0; t <= 200; ++t) sum += fmax(0, fmin((t * 40.0 - low) / (middle - low), (high - t * 40.0) / (high - middle))) * 2 / (high - low) * power[static_cast<size_t>(t)];
      levels.push_back(log10(fmax(sum, 1e-10))), most = fmax(most, levels.back());
    }
  }
  double worst = 0;
  for (size_t i = 0; i < levels.size(); ++i) worst = fmax(worst, fabs((fmax(levels[i], most - 8) + 4) / 4 - out[i]));
  printf("loudness of the bands: worst difference %g\n", worst);
  CHECK(worst < 2e-3);

  // The same tone, recorded in other ways: nearly the same. One too high for 16000 samples a second must not come back as another.
  MediaShape s;
  s.kind = MediaShape::Kind::Ultravox, s.bands = kBands, s.stack = 8, s.positions = 1500;
  const auto parts_of = [&](const std::string& file, MediaParts* parts) {
    String error(g_pool);
    CHECK(prepare_sound(StringView(file.data(), file.size()).bytes(), s, parts, &error));
    return parts->count() ? std::vector<float>((*parts)[0]->bands().begin(), (*parts)[0]->bands().end()) : std::vector<float>();
  };
  MediaParts parts(g_pool);
  const auto tone = [](double t) { return 0.3 * sin(2 * M_PI * 440 * t) + 0.2 * sin(2 * M_PI * 2500 * t); };
  const std::vector<float> plain = parts_of(wave(16000, 1, 1, tone), &parts);
  CHECK(parts.count() == 1 && parts[0]->frames == 100 && parts[0]->tokens == 7 && plain.size() == 100 * kBands);
  for (const uint32_t rate : {8000u, 22050u, 44100u, 48000u})
    for (const uint32_t channels : {1u, 2u}) {
      const std::vector<float> other = parts_of(wave(rate, channels, 1, tone), &parts);
      CHECK(other.size() == plain.size());
      double far = 0;
      for (size_t i = 10 * kBands; i < 90 * kBands && i < other.size(); ++i)
        if (plain[i] > 0.6f) far = fmax(far, fabs(plain[i] - other[i]));      // (where the tones are, not the noise far below)
      if (far > 0.05) printf("  %u a second, %u channels: %g\n", rate, channels, far);
      CHECK(far <= 0.05);
    }
  const std::vector<float> high = parts_of(wave(48000, 1, 1, [](double t) { return 0.01 * sin(2 * M_PI * 500 * t) + 0.5 * sin(2 * M_PI * 12000 * t); }), &parts);
  uint32_t loudest = 0;
  for (uint32_t b = 1; b < kBands; ++b) loudest = high[50 * kBands + b] > high[50 * kBands + loudest] ? b : loudest;
  CHECK(fabs(mel(8000) * (loudest + 1) / (kBands + 1) - mel(500)) < 1);
  // Half a minute and more comes in pieces; a blink is filled up.
  (void)parts_of(wave(8000, 1, 65, tone), &parts);
  CHECK(parts.count() == 3 && parts[0]->frames == 3000 && parts[0]->tokens == 188 && parts[2]->frames == 500);
  (void)parts_of(wave(16000, 1, 0.01, tone), &parts);
  CHECK(parts.count() == 1 && parts[0]->frames == 20);
}

// --- The engine ---------------------------------------------------------------

static void test_vectors() {
  ai_test::RandomShape shape;
  const std::string file = ai_test::random_model(shape);
  WorkerPool pool(g_pool, 2, nullptr);
  CpuTensorDevice device(g_pool, pool, uint64_t{1} << 28);
  MemorySource source(file);
  String error(g_pool);
  GgufFile head(g_pool);
  CHECK(head.open(source, &error));
  const TensorInfo* table = head.tensor("token_embd.weight");
  std::vector<TokenId> tokens;
  for (uint32_t i = 0; i < 50; ++i) tokens.push_back((i * 37 + 11) % 256);
  std::vector<float> values(tokens.size() * shape.width);
  for (size_t i = 0; i < tokens.size(); ++i) CHECK(source.read(table->offset + uint64_t{tokens[i]} * shape.width * 4, ByteView(reinterpret_cast<uint8_t*>(values.data() + i * shape.width), shape.width * 4)));
  Engine engine(g_pool, device);
  EngineOptions options;
  options.context = 128, options.batch = 24;
  CHECK(engine.load(source, options, {}, &error));
  const auto view = [&](size_t from, size_t count) { return ArrayView<const float>(values.data() + from * shape.width, count * shape.width); };
  const ArrayView<const TokenId> words(tokens.data(), tokens.size());
  CHECK(engine.read(words, nullptr));
  const std::vector<float> right(engine.logits().begin(), engine.logits().end());
  const auto off = [&] {
    float worst = 0;
    for (size_t i = 0; i < right.size(); ++i) worst = fmaxf(worst, fabsf(engine.logits()[i] - right[i]));
    return worst;
  };
  // The vectors of words are as good as the words, also in the midst of them.
  engine.rewind(0);
  CHECK(engine.read_values(view(0, 50), false, nullptr) && engine.position() == 50 && off() < 1e-3f);
  engine.rewind(0);
  CHECK(engine.read(words.first(10), nullptr) && engine.read_values(view(10, 30), false, nullptr) && engine.read(words.dropped(40), nullptr) && off() < 1e-3f);
  // Seeing each other they mean something else; and what is read after them does not see ahead.
  engine.rewind(0);
  CHECK(engine.read(words.first(10), nullptr) && engine.read_values(view(10, 20), true, nullptr) && engine.read(words.dropped(30), nullptr) && off() > 1e-3f);
  CHECK(!engine.read_values(view(0, 25), true, nullptr) && !engine.read_values(view(0, 2).first(shape.width + 1), false, nullptr));      // (more than are read at once; a piece of a vector)
  engine.rewind(100);
  CHECK(engine.position() == 50);
  engine.rewind(0);
  CHECK(engine.read_values(view(0, 50), false, nullptr) && engine.read_values(view(0, 50), false, nullptr) && !engine.read_values(view(0, 50), false, nullptr) && engine.position() == 100);
}

int main() {
  test_encoders();
  test_damaged();
  test_pictures();
  test_sound();
  test_vectors();
  CHECK(g_pool.live == 0);
  if (g_failed) return printf("AiMediaTest: %d of %d checks FAILED\n", g_failed, g_checks), 1;
  printf("AiMediaTest: all %d checks passed\n", g_checks);
}
