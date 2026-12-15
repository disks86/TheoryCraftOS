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

// Works out the tables of the IQ1, IQ2 and IQ3 weight types (src/Ai/IqTables.inc) by measurement. Not a test that runs by itself: tests/ai_run.sh --measure-iq.
//
// The types store 8 (IQ3: 4) weights as a number that points into a table of patterns (IqBlocks.hpp). The tables are in no description of the format, and they are
// not copied from another program: they are measured here. Given one model twice, nearly exact (Q8_0) and in an IQ type, the weights that share a number are,
// divided by their scale and with their signs taken off, scattered around the pattern the number stands for. Their mean over many thousand blocks, rounded to the
// few steps a pattern can have, is the pattern. For every table it is said how often each number was seen, and how clear the rounding was (the margin: 0.5, the mean
// is a step; 0, it lies in the middle between two).
//
// For patterns at the rim of a table the mean leans outwards: all that lies beyond them is theirs too. So there is a second pass over every pattern, with a sharper
// question, for the patterns that had a value with a margin below 0.1: the program that made the file took, for every few weights, the pattern nearest to them. Of a pattern and those a step or two from it, the right one is that with
// which the fewest of its choices look wrong. (In the end the numbers of every table come out in rising order, which nothing here asks for: wrong ones would break it.)
//   AiMeasureIq <model.Q8_0.gguf> <the same model in an IQ type.gguf> ... > src/Ai/IqTables.inc
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <algorithm>
#include <map>
#include <set>
#include <string>
#include <vector>
#include "Ai/Gguf.hpp"
#include "Ai/IqBlocks.hpp"

namespace {
class HostAllocator final : public allocators::IAllocator {
 public:
  void* allocate(uint64_t size) override { return allocate_aligned(size, 64); }
  void* allocate_aligned(uint64_t size, uint64_t alignment) override {
    const uint64_t a = alignment < 64 ? 64 : alignment;
    return aligned_alloc(a, (size + a - 1) & ~(a - 1));
  }
  void deallocate(void* p) override { free(p); }
} g_pool;
class HostFile final : public ai::IModelSource {
 public:
  explicit HostFile(const char* path) : f_(fopen(path, "rb")) {
    if (!f_) printf("cannot open %s\n", path), exit(1);
    fseeko(f_, 0, SEEK_END), size_ = static_cast<uint64_t>(ftello(f_));
  }
  ~HostFile() { fclose(f_); }
  uint64_t size() const override { return size_; }
  bool read(uint64_t offset, ByteView out) override { return fseeko(f_, static_cast<off_t>(offset), SEEK_SET) == 0 && fread(out.data(), 1, out.size(), f_) == out.size(); }

 private:
  FILE* f_;
  uint64_t size_ = 0;
};
struct Table {
  std::vector<double> sum, weight;
  std::vector<uint64_t> seen;
  std::vector<uint8_t> step;
  std::vector<std::vector<float>> samples;      // for each entry some of the weights it stands for, in steps, without their signs
};
Table tables[ai::kIqTables];

constexpr uint32_t kSamples = 600, kNeighbours = 32;

// The second pass. Returns how many patterns it changed.
uint32_t refine(const ai::IqTableInfo& info, Table& t, const std::set<uint32_t>& unclear) {
  const uint32_t w = info.width, steps = info.step_bits == 3 ? 8 : 3;
  const auto value = [&](uint32_t e, uint32_t k) { return static_cast<float>(info.steps[t.step[e * w + k]]); };
  const auto distance = [&](const float* x, const float* y) {
    float d = 0;
    for (uint32_t k = 0; k < w; ++k) d += (x[k] - y[k]) * (x[k] - y[k]);
    return d;
  };
  std::vector<float> all(t.step.size());
  for (uint32_t e = 0; e < info.entries; ++e)
    for (uint32_t k = 0; k < w; ++k) all[e * w + k] = value(e, k);
  uint32_t changed = 0;
  for (const uint32_t e : unclear) {
    std::vector<std::pair<float, uint32_t>> near;
    for (uint32_t o = 0; o < info.entries; ++o)
      if (o != e) near.push_back({distance(&all[e * w], &all[o * w]), o});
    std::partial_sort(near.begin(), near.begin() + kNeighbours, near.end());
    // How near the best of the others is to each sample of this one; and for the neighbours' samples, how near their own is.
    std::vector<std::pair<const float*, float>> mine, theirs;
    for (uint64_t i = 0; i + w <= t.samples[e].size(); i += w) {
      float best = 1e30f;
      for (uint32_t o = 0; o < info.entries; ++o) best = o == e ? best : std::min(best, distance(&t.samples[e][i], &all[o * w]));
      mine.push_back({&t.samples[e][i], best});
    }
    for (uint32_t n = 0; n < kNeighbours; ++n)
      for (uint32_t o = near[n].second, i = 0; i + w <= t.samples[o].size(); i += w) theirs.push_back({&t.samples[o][i], distance(&t.samples[o][i], &all[o * w])});
    const std::vector<uint8_t> old(t.step.begin() + e * w, t.step.begin() + (e + 1) * w);
    std::vector<uint8_t> best_step = old;
    uint64_t best_wrong = ~uint64_t{0};
    const auto attempt = [&](const std::vector<uint8_t>& c) {
      float y[8];
      for (uint32_t k = 0; k < w; ++k) y[k] = info.steps[c[k]];
      uint64_t wrong = 0;
      for (const auto& m : mine) wrong += distance(m.first, y) > m.second;
      for (const auto& m : theirs) wrong += distance(m.first, y) < m.second;
      if (wrong < best_wrong) best_wrong = wrong, best_step = c;
    };
    attempt(old);
    for (uint32_t a = 0; a < w; ++a)
      for (int da = -1; da <= 1; da += 2) {
        std::vector<uint8_t> c = old;
        if (old[a] + da < 0 || old[a] + da >= static_cast<int>(steps)) continue;
        c[a] = static_cast<uint8_t>(old[a] + da);
        attempt(c);
        for (uint32_t b = a + 1; b < w; ++b)
          for (int db = -1; db <= 1; db += 2) {
            if (old[b] + db < 0 || old[b] + db >= static_cast<int>(steps)) continue;
            c[b] = static_cast<uint8_t>(old[b] + db);
            attempt(c);
            c[b] = old[b];
          }
      }
    if (best_step == old) continue;
    ++changed;
    fprintf(stderr, "        %s %u:", info.name, e);
    for (uint32_t k = 0; k < w; ++k) {
      fprintf(stderr, best_step[k] == old[k] ? " %d" : " %d (was %d)", info.steps[best_step[k]], info.steps[old[k]]);
      t.step[e * w + k] = best_step[k], all[e * w + k] = info.steps[best_step[k]];
    }
    fprintf(stderr, "\n");
  }
  return changed;
}

// Gives `use` each IQ block of `coarse` with the 256 weights of `good`.
template <class F>
void each_block(const ai::GgufFile& good, const ai::GgufFile& coarse, F&& use) {
  for (const ai::TensorInfo& t : coarse.tensors()) {
    const ai::TensorInfo* exact = good.tensor(t.name);
    if (!ai::is_iq_type(t.type) || !exact || exact->type != ai::TensorType::Q8_0 || exact->columns() != t.columns() || exact->rows() != t.rows()) continue;
    std::vector<uint8_t> a(t.bytes), b(exact->bytes);
    if (!coarse.source().read(t.offset, ByteView(a.data(), a.size())) || !good.source().read(exact->offset, ByteView(b.data(), b.size()))) printf("cannot read\n"), exit(1);
    const uint64_t size = ai::tensor_type_info(t.type).block_bytes, blocks = a.size() / size;
    for (uint64_t i = 0; i < blocks; ++i) {
      ai::IqBlock block;
      float weights[256];
      ai::take_iq_block(t.type, ConstByteView(a.data() + i * size, size), &block);
      if (!ai::dequantize_row(ai::TensorType::Q8_0, ConstByteView(b.data() + i * 8 * 34, 8 * 34), ArrayView<float>(weights, 256))) exit(1);
      use(t.type, block, weights);
    }
  }
}
}  // namespace

int main(int argc, char** argv) {
  if (argc < 3) return printf("AiMeasureIq <model.Q8_0.gguf> <the same model in an IQ type.gguf> ...\n"), 1;
  HostFile good_source(argv[1]);
  ai::GgufFile good(g_pool);
  String error(g_pool);
  if (!good.open(good_source, &error)) return printf("%s\n", error.c_str()), 1;
  for (uint32_t t = 0; t < ai::kIqTables; ++t) {
    const ai::IqTableInfo& info = ai::kIqTableInfo[t];
    tables[t].sum.resize(info.entries * info.width), tables[t].weight = tables[t].sum, tables[t].seen.resize(info.entries), tables[t].step.resize(info.entries * info.width), tables[t].samples.resize(info.entries);
  }
  const auto files = [&](auto&& use) {
    for (int i = 2; i < argc; ++i) {
      HostFile source(argv[i]);
      ai::GgufFile coarse(g_pool);
      if (!coarse.open(source, &error)) printf("%s\n", error.c_str()), exit(1);
      use(argv[i], coarse);
    }
  };
  files([&](const char*, const ai::GgufFile& coarse) {
    each_block(good, coarse, [&](ai::TensorType, const ai::IqBlock& b, const float* weights) {
      Table& t = tables[static_cast<uint32_t>(b.table)];
      const uint32_t width = ai::kIqTableInfo[static_cast<uint32_t>(b.table)].width;
      for (uint32_t i = 0; i < 256; i += width) {      // (a few of each entry, from all over the files)
        std::vector<float>& some = t.samples[b.pattern[i / width]];
        const uint64_t seen = t.seen[b.pattern[i / width]];
        if (some.size() >= kSamples * width || seen % 37 || !(fabsf(b.scale[i / 16]) > 1e-12f)) continue;
        for (uint32_t k = 0; k < width; ++k) some.push_back((weights[i + k] / b.scale[i / 16] - b.shift[i / width]) * (b.minus[i / width] >> k & 1 ? -1.0f : 1.0f));
      }
      for (uint32_t i = 0; i < 256; ++i) {
        const uint32_t p = i / width, k = i % width;
        const float scale = b.scale[i / 16];
        if (k == 0) ++t.seen[b.pattern[p]];
        if (!(fabsf(scale) > 1e-12f)) continue;
        const double x = static_cast<double>(weights[i]) / static_cast<double>(scale) - b.shift[p];
        t.sum[b.pattern[p] * width + k] += b.minus[p] >> k & 1 ? -x : x, t.weight[b.pattern[p] * width + k] += 1;
      }
    });
  });
  for (uint32_t n = 0; n < ai::kIqTables; ++n) {
    const ai::IqTableInfo& info = ai::kIqTableInfo[n];
    Table& t = tables[n];
    const uint32_t steps = info.step_bits == 3 ? 8 : 3;
    double least = 1;
    std::set<uint32_t> open;
    uint64_t unclear = 0, never = 0, fewest = ~uint64_t{0}, most = 0;
    std::vector<double> low(steps, 1e9), high(steps, -1e9);
    for (const uint64_t s : t.seen) never += s == 0, fewest = std::min(fewest, s), most = std::max(most, s);
    for (uint64_t i = 0; i < t.sum.size(); ++i) {
      const double mean = t.sum[i] / std::max(t.weight[i], 1.0);
      uint32_t best = 0;
      for (uint32_t s = 1; s < steps; ++s) best = fabs(mean - info.steps[s]) < fabs(mean - info.steps[best]) ? s : best;
      t.step[i] = static_cast<uint8_t>(best);
      double margin = 0.5;      // (beyond the first and the last step there is nothing to mistake it for)
      for (uint32_t s = 0; s < steps; ++s)
        if (s != best) {
          const double gap = abs(info.steps[s] - info.steps[best]);
          margin = std::min(margin, (fabs(mean - info.steps[s]) - fabs(mean - info.steps[best])) / (2 * gap));
        }
      least = std::min(least, margin), unclear += margin < 0.1;
      if (margin < 0.1) open.insert(static_cast<uint32_t>(i / info.width));
      if (margin < 0.1) fprintf(stderr, "        %s %llu, weight %llu: mean %.3f, margin %.3f, seen %llu\n", info.name, static_cast<unsigned long long>(i / info.width), static_cast<unsigned long long>(i % info.width), mean, margin,
                                static_cast<unsigned long long>(t.seen[i / info.width]));
      low[best] = std::min(low[best], mean), high[best] = std::max(high[best], mean);
    }
    for (uint32_t pass = 0; pass < 8 && refine(info, t, open); ++pass) {}
    uint32_t falls = 0, before = 0;
    for (uint32_t e = 0; e < info.entries; ++e) {
      uint32_t packed = 0;
      for (uint32_t k = 0; k < info.width; ++k) packed |= uint32_t{t.step[e * info.width + k]} << (k * info.step_bits);
      falls += e && packed <= before, before = packed;
    }
    std::set<std::string> different;
    for (uint32_t e = 0; e < info.entries; ++e) different.insert(std::string(t.step.begin() + e * info.width, t.step.begin() + (e + 1) * info.width));
    fprintf(stderr, "%-7s each number seen %llu .. %llu times, never: %llu; margin at least %.3f, below 0.1: %llu of %zu; different patterns: %zu of %u, not in rising order: %u\n", info.name, static_cast<unsigned long long>(fewest),
            static_cast<unsigned long long>(most), static_cast<unsigned long long>(never), least, static_cast<unsigned long long>(unclear), t.sum.size(), different.size(), info.entries, falls);
    for (uint32_t s = 0; s < steps; ++s) fprintf(stderr, "        step %3d: means %7.2f .. %7.2f\n", info.steps[s], low[s], high[s]);
  }
  files([&](const char* path, const ai::GgufFile& coarse) {      // how well the model comes out with them
    struct Fit {
      double off = 0, power = 0, pattern_own = 0, pattern_both = 0, shift_own = 0, shift_both = 0;
    };
    std::map<ai::TensorType, Fit> errors;
    each_block(good, coarse, [&](ai::TensorType type, const ai::IqBlock& b, const float* weights) {
      const Table& t = tables[static_cast<uint32_t>(b.table)];
      const ai::IqTableInfo& info = ai::kIqTableInfo[static_cast<uint32_t>(b.table)];
      Fit& e = errors[type];
      for (uint32_t i = 0; i < 256; ++i) {
        const uint32_t p = i / info.width, k = i % info.width;
        const double scale = static_cast<double>(b.scale[i / 16]), w = static_cast<double>(weights[i]);
        const double pattern = info.steps[t.step[b.pattern[p] * info.width + k]] * (b.minus[p] >> k & 1 ? -1 : 1) * scale, shift = b.shift[p] * scale;
        e.off += (pattern + shift - w) * (pattern + shift - w), e.power += w * w;
        e.pattern_own += pattern * pattern, e.pattern_both += pattern * (w - shift), e.shift_own += shift * shift, e.shift_both += shift * (w - pattern);
      }
    });
    for (const auto& e : errors) 
      // (the scales were chosen to fit: the best factor for them is 1, if they were understood rightly)
      fprintf(stderr, "%s: %s is off by %.1f%%; best factor of the patterns %.3f, of the shifts %.3f\n", path, ai::tensor_type_info(e.first).name, 100 * sqrt(e.second.off / e.second.power),
              e.second.pattern_both / e.second.pattern_own, e.second.shift_own > 0 ? e.second.shift_both / e.second.shift_own : 1);
  });
  printf("// The patterns of the IQ1, IQ2 and IQ3 weight types, as tests/AiMeasureIq.cpp measured them (which says how); made by that program, not to be edited. An entry holds\n"
         "// the numbers of its weights' steps (kIqTableInfo), the first weight's in the lowest bits.\n");
  for (uint32_t n = 0; n < ai::kIqTables; ++n) {
    const ai::IqTableInfo& info = ai::kIqTableInfo[n];
    printf("constexpr uint16_t k%sPatterns[%u] = {", info.name, info.entries);
    for (uint32_t e = 0; e < info.entries; ++e) {
      uint32_t packed = 0;
      for (uint32_t k = 0; k < info.width; ++k) packed |= uint32_t{tables[n].step[e * info.width + k]} << (k * info.step_bits);
      printf("%s%u,", e % 24 ? " " : "\n    ", packed);
    }
    printf("\n};\n");
  }
  return 0;
}
