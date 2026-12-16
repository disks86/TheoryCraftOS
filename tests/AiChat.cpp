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

// Talks to a model file on the development machine through the whole assistant (src/Ai/Assistant.hpp): chat template, tools, saved conversations. Needs a model;
// tests/ai_run.sh --chat builds and starts it. Each argument that is no option is one message; questions are answered with yes (--no: with no).
//   AiChat <model.gguf> [--cpu] [--no] [--web] [--nothink] [--notools] [-c context] [-d device MB] [--media <mmproj.gguf>] "message" [--file <picture or recording>] "message about it" ...
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>
#include "Ai/Assistant.hpp"
#include "AiHostGpu.hpp"
#include "FileSystem/Ram/RamFileSystem.hpp"
#include "FileSystem/SystemLayout.hpp"

namespace {
class HostAllocator final : public allocators::IAllocator {
 public:
  void* allocate(uint64_t size) override { return allocate_aligned(size, 64); }
  void* allocate_aligned(uint64_t size, uint64_t alignment) override {
    const uint64_t a = alignment < 64 ? 64 : alignment;
    return aligned_alloc(a, (size + a - 1) & ~(a - 1));
  }
  void deallocate(void* p) override { free(p); }
};
struct Host {
  UniquePointer<HostGpu> gpu;
};
int print(StringView s) { return static_cast<int>(fwrite(s.data(), 1, s.size(), stdout)); }
}  // namespace

int main(int argc, char** argv) {
  HostAllocator allocator;
  Host machine;
  filesystem::RamFileSystem files(allocator);
  const char* path = nullptr;
  const char *messages[64], *attached[64] = {}, *media = nullptr;      // attached: to the message of the same number
  int count = 0;
  bool cpu = false, yes = true;
  ai::AssistantSettings wanted(allocator);
  for (int i = 1; i < argc; ++i) {
    if (!strcmp(argv[i], "--cpu")) cpu = true;
    else if (!strcmp(argv[i], "--no")) yes = false;
    else if (!strcmp(argv[i], "--web")) wanted.tools.web = true;
    else if (!strcmp(argv[i], "--nothink")) wanted.think = false;
    else if (!strcmp(argv[i], "--notools")) wanted.tools = ai::ToolChoice{false, false, false};
    else if (!strcmp(argv[i], "-c") && i + 1 < argc) wanted.context = static_cast<uint32_t>(atoi(argv[++i]));
    else if (!strcmp(argv[i], "-d") && i + 1 < argc) wanted.device_memory = strtoull(argv[++i], nullptr, 10) << 20;
    else if (!strcmp(argv[i], "--media") && i + 1 < argc) media = argv[++i];
    else if (!strcmp(argv[i], "--file") && i + 1 < argc && count < 64) attached[count] = argv[++i];
    else if (!path) path = argv[i];
    else if (count < 64) messages[count++] = argv[i];
  }
  if (!path) return 2;
  for (const char* f : {"/Desktop", "/Desktop/Documents", "/AppStore"}) (void)files.create_directory(f);
  const auto put = [&](const char* name, const void* data, uint64_t size) {
    UniquePointer<filesystem::IFile> f;
    uint64_t done = 0;
    return files.open_file(name, filesystem::OpenMode::CreateTruncate, &f) == filesystem::Status::Ok && f->write(0, ConstByteView(static_cast<const uint8_t*>(data), size), &done) == filesystem::Status::Ok && done == size;
  };
  const char notes[] = "Shopping: 3 apples, 12 eggs, 1 bread.\nDentist on Friday at 14:30.\n";
  if (!put("/Desktop/Documents/notes.txt", notes, sizeof(notes) - 1)) return 1;
  const auto bring = [&](const char* from, const char* to) {
    const int fd = open(from, O_RDONLY);
    const uint64_t size = fd < 0 ? 0 : static_cast<uint64_t>(lseek(fd, 0, SEEK_END));
    void* data = size ? mmap(nullptr, size, PROT_READ, MAP_PRIVATE, fd, 0) : MAP_FAILED;
    if (data == MAP_FAILED || !put(to, data, size)) return printf("cannot read %s\n", from), false;
    munmap(data, size);
    close(fd);
    return true;
  };
  if (!bring(path, "/Desktop/model.gguf") || (media && !bring(media, "/Desktop/mmproj-model.gguf"))) return 1;

  if (!cpu) {
    machine.gpu = UniquePointer<HostGpu>::make(allocator, allocator);
    if (!machine.gpu || !machine.gpu->opened()) return printf("no GPU (--cpu: run on the CPU)\n"), 1;
  }
  ai::AssistantHost host;
  host.files = &files;
  host.context = host.tools.context = &machine;
  host.tools.files = &files;
  host.tools.now = [](void*, ai::TemplateClock* out) {
    const time_t t = time(nullptr);
    tm now;
    localtime_r(&t, &now);
    *out = ai::TemplateClock{now.tm_year + 1900, now.tm_mon + 1, now.tm_mday, now.tm_wday, now.tm_hour, now.tm_min, now.tm_sec};
    return true;
  };
  // A desktop with a calculator, whose buttons do nothing.
  // A calculator that does one sum at a time, to see whether a model finds its way with the tools.
  static constexpr const char* kKeys = "0123456789+-*/=C";
  struct Applications final : ai::IApplications {
    int64_t shown = 0, first = 0;
    char sign = 0;
    bool fresh = true, is_open = false;
    bool press(char c) {
      if (c >= '0' && c <= '9') shown = (fresh ? 0 : shown) * 10 + (c - '0'), fresh = false;
      else if (c == 'C') shown = first = 0, sign = 0, fresh = true;
      else if (c == '=') {
        if (sign) shown = sign == '+' ? first + shown : sign == '-' ? first - shown : sign == '*' ? first * shown : shown ? first / shown : 0;
        sign = 0, fresh = true;
      } else if (c && strchr(kKeys, c)) first = shown, sign = c, fresh = true;
      else return false;
      return true;
    }
    bool list_available(String* out) override { return out->append("File Explorer\nText Editor\nCalculator\nCalendar\n"); }
    bool list_open(String* out) override { return out->append(is_open ? "[12] Calculator (in front)\n" : "No application is open."); }
    bool open(StringView name, String* out) override {
      if (!name.equals_ignore_case("Calculator")) return (void)out->append("There is no application of that name. There are:\nFile Explorer\nText Editor\nCalculator\nCalendar\n"), false;
      is_open = true;
      return out->append("In front now: [12] Calculator. list_controls tells what is in it.");
    }
    Consent check(const ai::ApplicationAction&, ArrayView<const uint32_t>, String*, uint32_t*) override { return Consent::NotNeeded; }
    bool run(const ai::ApplicationAction& a, uint64_t, const bool*, String* out) override {
      using Kind = ai::ApplicationAction::Kind;
      if (!is_open || !(a.window.contains("12") || a.window.equals_ignore_case("Calculator"))) return (void)out->append("There is no open window of that name. list_open_applications tells which there are."), false;
      if (a.kind == Kind::Close) return is_open = false, out->append("Closed.");
      if (a.kind == Kind::Click) {
        const StringView wanted = a.item.empty() ? a.control : a.item;
        uint64_t number = 0;
        const char key = wanted.size() == 1 ? wanted[0] : wanted.parse_uint(&number) && number >= 14 && number < 30 ? kKeys[number - 14] : '\0';
        if (!press(key)) return (void)out->append("There is no such control in this window now. list_controls tells which there are."), false;
        return out->append("Clicked. The display shows now: \"") && out->append_int(shown) && out->append("\"");
      }
      if (a.kind == Kind::Type || a.kind == Kind::Press) {
        for (const char c : a.text)
          if (c != ' ') (void)press(c == '\n' ? '=' : c);
        return out->append("Typed. The display shows now: \"") && out->append_int(shown) && out->append("\"");
      }
      if (!out->append("[12] Calculator:\n[13] display, value \"") || !out->append_int(shown) || !out->append("\"")) return false;
      for (uint32_t i = 0; i < 16; ++i)
        if (!out->append("\n[") || !out->append_uint(14 + i) || !out->append("] button \"") || !out->push_back(kKeys[i]) || !out->append("\"")) return false;
      return true;
    }
  };
  static Applications applications;
  host.tools.applications = &applications;
  host.hardware = [](void* self, ai::ComputeHardware* out) {
    Host& h = *static_cast<Host*>(self);
    if (h.gpu) out->tensor_unit = &h.gpu->tensor_device();
    out->processors = 9, out->free_memory = uint64_t{16} << 30;
    out->enable_wide = [] { return true; };
    return true;
  };
  host.clock.now_ms = [](void*) {
    timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return static_cast<uint64_t>(t.tv_sec) * 1000 + static_cast<uint64_t>(t.tv_nsec) / 1000000;
  };
  ai::Assistant assistant(allocator, host);
  ai::AssistantStatus s(allocator);
  assistant.start();
  if (!assistant.change_settings(wanted) || !assistant.import_file("/Desktop/model.gguf")) return 1;
  do usleep(20000);
  while (assistant.status(&s) && s.model.empty() && s.error.empty() && !s.download_failed);
  while (assistant.status(&s) && s.busy) usleep(20000);
  (void)files.remove("/Desktop/model.gguf"), (void)files.remove("/Desktop/mmproj-model.gguf");
  printf("[%s %s; %s on %s; tools %d, thinking %d, pictures %d, sounds %d, context %u]\n", s.download_result.c_str(), s.error.c_str(), s.model.c_str(), s.device.c_str(), s.model_has_tools, s.model_can_think,
         s.model_takes_pictures, s.model_takes_sounds, s.context);
  uint64_t shown = 0;
  for (int i = 0; i < count; ++i) {
    List<String> with(allocator);
    if (attached[i]) {
      const char* slash = strrchr(attached[i], '/');
      String to(allocator);
      if (!to.assign("/Desktop/") || !to.append(slash ? slash + 1 : attached[i]) || !bring(attached[i], to.c_str()) || !with.push_back(util::move(to))) return 1;
    }
    if (!assistant.send(messages[i], with.view())) return printf("refused\n"), 1;
    while (assistant.status(&s) && s.busy) {
      if (s.activity == ai::Activity::Asking) {
        printf("  ? %s -> %s\n", s.question.c_str(), yes ? "yes" : "no");
        assistant.answer_question(yes);
      }
      usleep(5000);
    }
    assistant.with_messages([&](ai::ConversationView all) {
      for (; shown < all.size(); ++shown) {
        const ai::ChatMessage& m = *all[shown];
        constexpr const char* kRoles[] = {"USER", "ASSISTANT", "TOOL"};
        printf("%s%s: ", kRoles[static_cast<int>(m.role)], m.failed ? " (failed)" : "");
        if (!m.thinking.empty()) printf("<thought %llu bytes> ", static_cast<unsigned long long>(m.thinking.size()));
        for (const ai::Attachment& f : m.attachments.view()) printf("<%s> ", f.name.c_str());
        print(m.text), printf("\n");
        for (const ai::ToolCall& c : m.calls.view()) {
          String a(allocator);
          (void)ai::write_json(c.arguments, ai::JsonStyle{}, &a);
          printf("  -> %s %s\n", c.name.c_str(), a.c_str());
        }
      }
    });
    printf("[%.1f tokens/s, %u of %u tokens, %u forgotten%s%s]\n", s.tokens_per_second, s.used, s.context, s.forgotten, s.error.empty() ? "" : "; ", s.error.c_str());
  }
  String saved(allocator);
  assistant.with_chats([&](const List<ai::ChatSummary>& chats) {
    for (const ai::ChatSummary& c : chats.view()) printf("[saved as %llu: %s]\n", static_cast<unsigned long long>(c.number), c.title.c_str());
  });
  return 0;
}
