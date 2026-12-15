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

// Runs a model file on the development machine: the assistant's engine (src/Ai) on the CPU or, through the host's Vulkan driver, on its GPU. Not a test that
// runs by itself (it needs a model): tests/ai_run.sh builds and starts it.
//   AiRun <model.gguf> [-n tokens] [-c context] [-d device MB] [-r RAM MB] [-b batch] [-t threads] [--cpu] [--raw] [--bench] "prompt"
//   AiRun <model.gguf> --loss N ... "@file"   how well it foretells the last N tokens of a text (the mean of -ln of what it gave each), reading all before them
//   --media <mmproj.gguf> <picture or recording>   which the prompt then is about
//   A prompt "@file" is what is in that file.
//   AiRun --check      compares the GPU with the CPU, operation by operation
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <cmath>
#include <string>
#include <vector>
#include "Ai/CpuTensorDevice.hpp"
#include "Ai/Engine.hpp"
#include "Ai/MediaInput.hpp"
#include "Ai/Sampler.hpp"
#include "AiHostGpu.hpp"

int run_gpu_check(allocators::IAllocator& allocator, ai::WorkerPool& pool, ai::ITensorDevice& gpu);      // AiGpuCheck.cpp

namespace {
class HostAllocator final : public allocators::IAllocator {
 public:
  void* allocate(uint64_t size) override { return allocate_aligned(size, 64); }
  void* allocate_aligned(uint64_t size, uint64_t alignment) override { return aligned_alloc(alignment < 64 ? 64 : alignment, (size + (alignment < 64 ? 63 : alignment - 1)) & ~((alignment < 64 ? 64 : alignment) - 1)); }
  void deallocate(void* p) override { free(p); }
};
class HostFile final : public ai::IModelSource {
 public:
  explicit HostFile(const char* path) : fd_(open(path, O_RDONLY)), size_(fd_ < 0 ? 0 : static_cast<uint64_t>(lseek(fd_, 0, SEEK_END))) {}
  ~HostFile() { close(fd_); }
  uint64_t size() const override { return size_; }
  bool read(uint64_t offset, ByteView out) override {
    while (!out.empty()) {
      const ssize_t n = pread(fd_, out.data(), out.size(), static_cast<off_t>(offset));
      if (n <= 0) return false;
      offset += static_cast<uint64_t>(n), out = out.dropped(static_cast<uint64_t>(n));
    }
    return true;
  }
 private:
  int fd_;
  uint64_t size_;
};
double now() {
  timespec t;
  clock_gettime(CLOCK_MONOTONIC, &t);
  return static_cast<double>(t.tv_sec) + static_cast<double>(t.tv_nsec) * 1e-9;
}
}  // namespace

int main(int argc, char** argv) {
  const char *path = nullptr, *prompt = "The capital of France is";
  unsigned tokens = 48, threads = 8;
  bool cpu = false, check = false, raw = false, bench = false;
  unsigned loss = 0;
  std::string text_of_file;
  const char *encoder_path = nullptr, *media_path = nullptr;
  ai::EngineOptions options;
  options.context = 2048;
  for (int i = 1; i < argc; ++i) {
    const auto number = [&] { return i + 1 < argc ? strtoull(argv[++i], nullptr, 10) : 0; };
    if (!strcmp(argv[i], "-n")) tokens = static_cast<unsigned>(number());
    else if (!strcmp(argv[i], "--media")) encoder_path = i + 1 < argc ? argv[++i] : "", media_path = i + 1 < argc ? argv[++i] : "";
    else if (!strcmp(argv[i], "--loss")) loss = static_cast<unsigned>(number());
    else if (!strcmp(argv[i], "-c")) options.context = static_cast<uint32_t>(number());
    else if (!strcmp(argv[i], "-d")) options.device_memory = number() << 20;
    else if (!strcmp(argv[i], "-r")) options.host_memory = number() << 20;
    else if (!strcmp(argv[i], "-b")) options.batch = static_cast<uint32_t>(number());
    else if (!strcmp(argv[i], "-t")) threads = static_cast<unsigned>(number());
    else if (!strcmp(argv[i], "--cpu")) cpu = true;
    else if (!strcmp(argv[i], "--check")) check = true;
    else if (!strcmp(argv[i], "--raw")) raw = true;
    else if (!strcmp(argv[i], "--bench")) bench = true;
    else if (!path) path = argv[i];
    else prompt = argv[i];
  }
  if (!path && !check) return 2;
  if (prompt[0] == '@') {
    FILE* f = fopen(prompt + 1, "rb");
    char part[4096];
    for (size_t n; f && (n = fread(part, 1, sizeof(part), f)) > 0;) text_of_file.append(part, n);
    if (!f) return printf("cannot open %s\n", prompt + 1), 1;
    fclose(f), prompt = text_of_file.c_str();
  }
  HostAllocator allocator;
  HostFile file(path ? path : "/dev/null");
  ai::WorkerPool pool(allocator, threads, [] { return true; });
  ai::CpuTensorDevice cpu_device(allocator, pool, uint64_t{40} << 30);
  ai::ITensorDevice* device = &cpu_device;
  UniquePointer<HostGpu> gpu;
  if (!cpu) {
    gpu = UniquePointer<HostGpu>::make(allocator, allocator);
    if (!gpu || !gpu->opened()) return printf("no GPU (--cpu: run on the CPU)\n"), 1;
    if (!gpu->tensor_device().self_test()) return printf("the GPU's shaders do not work\n"), 1;
    device = &gpu->tensor_device();
  }
  if (check) return run_gpu_check(allocator, pool, *device);
  String error(allocator);
  double start = now();
  {
    HostFile encoder_file(encoder_path ? encoder_path : "/dev/null");
    ai::MediaEncoder encoder(allocator);
    ai::MediaParts parts(allocator);
    if (encoder_path) {
      HostFile media(media_path);
      std::vector<uint8_t> bytes(media.size());
      if (!media.read(0, ByteView(bytes.data(), bytes.size())) || !encoder.open(encoder_file, &error)) return printf("%s: %s\n", encoder_path, error.c_str()), 1;
      const bool ok = encoder.shape().pictures() ? ai::prepare_picture(ConstByteView(bytes.data(), bytes.size()), encoder.shape(), &parts, &error)
                                                 : ai::prepare_sound(ConstByteView(bytes.data(), bytes.size()), encoder.shape(), &parts, &error);
      if (!ok) return printf("%s: %s\n", media_path, error.c_str()), 1;
      encoder.use(*device, uint64_t{4} << 30);
      printf("[encoder: needs %llu MB; %llu parts of %u]\n", static_cast<unsigned long long>(encoder.memory_needed(*device) >> 20), static_cast<unsigned long long>(parts.count()), parts[0]->tokens);
      options.batch = encoder.shape().kind == ai::MediaShape::Kind::Gemma3 ? encoder.shape().tokens() : options.batch;
      start = now();
    }
    ai::Engine engine(allocator, *device);
    if (!engine.load(file, options, ai::Engine::Loading{}, &error)) return printf("not loaded: %s\n", error.c_str()), 1;
    const ai::WeightStoreStatus s = engine.weights_status();
    printf("[%.*s, loaded in %.2f s; weights %llu MB, on the device %llu MB; layers %u of %u, experts %u of %u]\n", static_cast<int>(device->name().size()), device->name().data(), now() - start,
           static_cast<unsigned long long>(s.model_bytes >> 20), static_cast<unsigned long long>(s.device_bytes >> 20), s.pieces_kept, s.pieces, s.expert_slots, s.experts);
    List<ai::TokenId> input(allocator);
    String text(allocator);
    if (encoder_path) {      // before: the prompt's start; then what there is to see or hear; `prompt` is the rest
      const bool sound = encoder.shape().sounds(), gemma = encoder.shape().kind == ai::MediaShape::Kind::Gemma3;
      const auto words = [&](StringView w) {
        List<ai::TokenId> some(allocator);
        return engine.tokenizer().encode(w, true, &some) && (some.count() == 0 || engine.read(some.view(), nullptr));
      };
      bool ok = words(sound ? "<|begin_of_text|><|start_header_id|>user<|end_header_id|>\n\n" : gemma ? "<bos><start_of_turn>user\n" : "<|im_start|>User:");
      for (const UniquePointer<ai::MediaPart>& part : parts) {
        std::vector<float> values(uint64_t{part->tokens} * encoder.shape().out_width);
        const double before = now();
        ok = ok && (sound ? encoder.encode_sound(part->bands(), part->frames, ArrayView<float>(values.data(), values.size()), nullptr)
                          : encoder.encode_picture(part->pixels(), ArrayView<float>(values.data(), values.size()), nullptr));
        printf("[part: %u, %.2f s; first values %.4f %.4f %.4f]\n", part->tokens, now() - before, values[0], values[1], values[2]);
        ok = ok && words(part->before) && engine.read_values(ArrayView<const float>(values.data(), values.size()), gemma, nullptr) && words(part->after);
      }
      if (!ok) return printf("the picture or recording could not be read\n"), 1;
      text_of_file = std::string(prompt) + (sound ? "<|eot_id|><|start_header_id|>assistant<|end_header_id|>\n\n" : gemma ? "<end_of_turn>\n<start_of_turn>model\n" : "<end_of_utterance>\nAssistant:");
      prompt = text_of_file.c_str(), raw = true;
    }
    const bool chatml = engine.tokenizer().find("<|im_start|>") != ai::kNoToken;
    if (raw || loss) (void)text.assign(prompt);
    else if (chatml) (void)(text.assign("<|im_start|>user\n") && text.append(prompt) && text.append("<|im_end|>\n<|im_start|>assistant\n"));
    else (void)(text.assign("<|start_of_role|>user<|end_of_role|>") && text.append(prompt) && text.append("<|end_of_text|>\n<|start_of_role|>assistant<|end_of_role|>"));
    (void)engine.tokenizer().encode(text, true, &input);
    printf("[%llu tokens:", static_cast<unsigned long long>(input.count()));
    for (uint64_t i = 0; i < input.count() && i < 24; ++i) printf(" %u", input[i]);
    printf("]\n");
    start = now();
    if (loss) {
      double sum = 0;
      const uint64_t first = input.count() > loss ? input.count() - loss : 1;
      if (!engine.read(input.view().first(first), nullptr)) return printf("failed\n"), 1;
      for (uint64_t i = first; i < input.count(); ++i) {
        const ArrayView<const float> l = engine.logits();
        double most = -1e30, all = 0;
        for (const float f : l) most = std::fmax(most, static_cast<double>(f));
        for (const float f : l) all += std::exp(static_cast<double>(f) - most);
        sum += std::log(all) - (static_cast<double>(l[input[i]]) - most);
        if (!engine.read(input.view().subview(i, 1), nullptr)) return printf("failed\n"), 1;
      }
      printf("[loss %.3f over the tokens %llu .. %llu]\n", sum / static_cast<double>(input.count() - first), static_cast<unsigned long long>(first), static_cast<unsigned long long>(input.count()));
      return 0;
    }
    if (!engine.read(input.view(), nullptr)) return printf("failed\n"), 1;
    const double read = now();
    ai::SamplerOptions so;
    so.temperature = 0;
    ai::Sampler sampler(allocator, so, 1);
    unsigned made = 0;
    for (; made < tokens; ++made) {
      const ai::TokenId t = sampler.pick(engine.logits(), ArrayView<const ai::TokenId>());
      if (t == ai::kNoToken) return printf("\nno token\n"), 1;
      if (!bench && engine.tokenizer().ends_answer(t)) break;
      text.clear();
      (void)engine.tokenizer().decode(t, true, &text);
      fputs(text.c_str(), stdout), fflush(stdout);
      if (!engine.read(ArrayView<const ai::TokenId>(&t, 1), nullptr)) return printf("failed\n"), 1;
    }
    const double end = now();
    const ai::WeightStoreStatus e = engine.weights_status();
    printf("\n[prompt %.1f tokens/s, answer %.1f tokens/s; streamed %llu MB, RAM copies %llu MB, experts found %llu, fetched %llu]\n", static_cast<double>(input.count()) / (read - start), made / (end - read),
           static_cast<unsigned long long>(e.bytes_streamed >> 20), static_cast<unsigned long long>(e.host_bytes >> 20), static_cast<unsigned long long>(e.expert_hits), static_cast<unsigned long long>(e.expert_misses));
  }
  return 0;
}
