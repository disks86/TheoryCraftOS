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

// Host-side tests for the assistant's models (src/Ai/ModelName, ModelStore, ModelDownload, ModelCatalog), on a RAM file system with a pretended server:
// what people type as a model's name; whole downloads from both registries; every way a download can stop, and going on afterwards; importing a file; and
// manifests, descriptions and the store's own files cut short and with flipped bits.
//   AiModelStoreTest             the tests
//   AiModelStoreTest --catalog   the catalog, one "name bytes family" a line (to compare with the registries)
#include <stdio.h>
#include <stdlib.h>
#include <atomic>
#include <functional>
#include <map>
#include <string>
#include <vector>
#include "Ai/ModelCatalog.hpp"
#include "Ai/ModelDownload.hpp"
#include "Ai/ModelName.hpp"
#include "Ai/ModelStore.hpp"
#include "AiTestModel.hpp"
#include "FileSystem/Ram/RamFileSystem.hpp"
#include "FileSystem/SystemLayout.hpp"

using namespace ai;
using filesystem::OpenMode;
using filesystem::RamFileSystem;
using filesystem::Status;

namespace {

struct TestAllocator final : allocators::IAllocator {
  std::atomic<int> live{0};
  void* allocate(uint64_t size) override { ++live; return malloc(size ? size : 1); }
  void* allocate_aligned(uint64_t size, uint64_t) override { return allocate(size); }
  void deallocate(void* p) override { if (p) { --live; free(p); } }
} g_allocator;

int g_failed = 0, g_checks = 0;
#define CHECK(x) do { ++g_checks; if (!(x)) { ++g_failed; printf("FAILED %s:%d: %s\n", __FILE__, __LINE__, #x); } } while (0)
#define CHECK_RESULT(got, wanted) do { ++g_checks; const ModelResult g_ = (got); if (g_ != (wanted)) { ++g_failed; \
  printf("FAILED %s:%d: result %d, not %s\n", __FILE__, __LINE__, int(g_), #wanted); } } while (0)

std::string str(StringView v) { return std::string(v.data() ? v.data() : "", v.size()); }
StringView view(const std::string& s) { return StringView(s.data(), s.size()); }

std::string sha(const std::string& bytes) {
  crypto::Hasher h(crypto::HashKind::Sha256);
  h.update(view(bytes).bytes());
  String text(g_allocator);
  CHECK(digest_text(h, &text) && valid_digest(text));
  return str(text);
}

// ---- the pretended server ---------------------------------------------------------------------------------------------------------------------------

class FakeNetwork final : public IModelNetwork {
 public:
  struct Answer { uint32_t status; std::string body; };
  std::map<std::string, Answer> answers;
  std::vector<std::string> asked;
  std::vector<uint64_t> offsets;                 // of every download() call
  bool ignore_range = false, offline = false;
  uint64_t break_after = ~uint64_t{0};           // bytes one connection brings before it breaks
  int breaks = 1 << 30;                          // how many connections do
  uint64_t start_error = 0;                      // how far behind the wanted place an answer starts
  std::function<void(uint64_t sent)> during;     // called after each piece

  bool fetch(StringView url, StringView, uint64_t max_bytes, String* body, uint32_t* status) override {
    asked.push_back(str(url));
    *status = 0;
    if (offline) return false;
    const auto found = answers.find(str(url));
    *status = found == answers.end() ? 404 : found->second.status;
    const std::string text = found == answers.end() ? "{}" : found->second.body;
    return text.size() <= max_bytes && body->assign(view(text));
  }
  bool post(StringView, StringView, ConstByteView, uint64_t, String*, uint32_t* status) override { return *status = 501; }
  bool download(StringView url, uint64_t offset, uint64_t* start, Sink sink, void* context, const bool* cancel) override {
    asked.push_back(str(url));
    offsets.push_back(offset);
    const auto found = answers.find(str(url));
    if (offline || found == answers.end()) return false;
    const std::string& body = found->second.body;
    uint64_t at = ignore_range ? 0 : offset + start_error, sent = 0;
    *start = at;
    const bool breaking = breaks > 0 && break_after != ~uint64_t{0};
    while (at < body.size()) {
      if (cancel && *cancel) return false;
      uint64_t n = std::min<uint64_t>(body.size() - at, 1000);
      if (breaking) n = std::min(n, break_after - sent);
      if (n == 0) { --breaks; return false; }
      const std::string piece = body.substr(at, n);      // (a copy of its own: the sanitizer sees a read past its end)
      if (!sink(context, view(piece).bytes())) return false;
      at += n;
      sent += n;
      if (during) during(sent);
    }
    return true;
  }
  StringView last_error() const override { return "the pretended cable is out"; }
};

struct TestClock {
  uint64_t ms = 0, slept = 0;
  std::function<void()> sleeping;
  ModelClock clock() {
    ModelClock c;
    c.context = this;
    c.now_ms = [](void* p) { return static_cast<TestClock*>(p)->ms += 7; };
    c.sleep_ms = [](void* p, uint32_t n) {
      TestClock& t = *static_cast<TestClock*>(p);
      t.ms += n;
      t.slept += n;
      if (t.sleeping) t.sleeping();
    };
    return c;
  }
};

std::string model_bytes(uint64_t size, uint32_t seed = 1) {
  std::string s = "GGUF";
  for (uint32_t x = seed; s.size() < size;) s.push_back(static_cast<char>((x = x * 1103515245 + 12345) >> 16));
  return s;
}

constexpr uint64_t kPart = 4096;

struct World {
  RamFileSystem files;
  TestClock time;
  FakeNetwork net;
  ModelStore store;
  ModelProgress progress;
  std::vector<ModelPhase> phases;
  uint64_t told = 0;
  std::string model;

  explicit World(uint64_t limit = 0, uint64_t size = 10000) : files(g_allocator, limit), store(g_allocator, files, kPart, time.clock()), model(model_bytes(size)) {
    CHECK(filesystem::layout::create_folders(files));
    publish("registry.ollama.ai", "library/qwen3", "4b", model);
    progress.context = this;
    progress.changed = [](void* c, const ModelProgress& p) {
      World& w = *static_cast<World*>(c);
      ++w.told;
      if (w.phases.empty() || w.phases.back() != p.current_phase()) w.phases.push_back(p.current_phase());
      CHECK(p.bytes_done() <= p.bytes_total());
    };
  }
  std::string blob(const std::string& host, const std::string& repo, const std::string& bytes) {
    const std::string digest = sha(bytes);
    net.answers["https://" + host + "/v2/" + repo + "/blobs/" + digest] = {200, bytes};
    return "\"digest\":\"" + digest + "\",\"size\":" + std::to_string(bytes.size());
  }
  std::string publish(const std::string& host, const std::string& repo, const std::string& tag, const std::string& bytes, const std::string& family = "qwen3",
                      const std::string& quantization = "Q4_K_M", const std::string& media = "") {
    const std::string type = "application/vnd.ollama.image.";
    const std::string config = blob(host, repo, "{\"model_format\":\"gguf\",\"model_family\":\"" + family + "\",\"model_type\":\"4.0B\",\"file_type\":\"" + quantization + "\"}");
    const std::string manifest = "{\"schemaVersion\":2,\"config\":{" + config + "},\"layers\":[{\"mediaType\":\"" + type + "model\"," + blob(host, repo, bytes) + "},{\"mediaType\":\"" +
                                 type + "template\"," + blob(host, repo, "{{ .Prompt }}") + "},{\"mediaType\":\"" + type + "params\"," +
                                 blob(host, repo, "{\"stop\":[\"<|im_end|>\"],\"temperature\":0.6,\"top_k\":20}") + "},{\"mediaType\":\"" + type + "system\"," +
                                 blob(host, repo, "You are helpful.") + "}" + (media.empty() ? "" : ",{\"mediaType\":\"" + type + "projector\"," + blob(host, repo, media) + "}") + "]}";
    net.answers["https://" + host + "/v2/" + repo + "/manifests/" + tag] = {200, manifest};
    return manifest;
  }
  ModelResult run(StringView name = "qwen3:4b", DownloadOptions options = {}, ModelRecord* record = nullptr) {
    ModelDownload d(store, net, options);
    const ModelResult r = d.run(name, &progress, record);
    if (r != ModelResult::Ok && r != ModelResult::Cancelled && r != ModelResult::NoSuchModel && r != ModelResult::Unsupported && r != ModelResult::OtherVersion &&
        r != ModelResult::NotEnoughSpace && r != ModelResult::SplitModel) CHECK(!d.detail().empty());
    CHECK(!result_text(r).empty());
    return r;
  }
  std::string folder(const std::string& name = "qwen3=4b") { return std::string(filesystem::layout::kAssistantModels) + "/" + name; }
  bool exists(const std::string& path) {
    filesystem::DirectoryEntry e;
    return files.stat(view(path), &e) == Status::Ok;
  }
  std::string read(const std::string& path) {
    UniquePointer<filesystem::IFile> f;
    if (files.open_file(view(path), OpenMode::Read, &f) != Status::Ok) return "";
    std::string s(f->size(), 0);
    uint64_t got = 0;
    CHECK(f->read(0, ByteView(reinterpret_cast<uint8_t*>(s.data()), s.size()), &got) == Status::Ok && got == s.size());
    return s;
  }
  void write(const std::string& path, const std::string& text) {
    UniquePointer<filesystem::IFile> f;
    uint64_t done = 0;
    CHECK(files.open_file(view(path), OpenMode::CreateTruncate, &f) == Status::Ok && f->write(0, view(text).bytes(), &done) == Status::Ok);
  }
  std::string stored(StringView name = "qwen3:4b") {
    ModelRecord r(g_allocator);
    if (!store.find(name, &r)) return "";
    const UniquePointer<SplitFileSource> s = store.open(r);
    if (!s) return "";
    std::string bytes(s->size(), 0);
    CHECK(s->read(0, ByteView(reinterpret_cast<uint8_t*>(bytes.data()), bytes.size())));
    return bytes;
  }
  uint64_t unfinished(uint64_t* done = nullptr, uint64_t* total = nullptr) {
    List<ModelStore::Unfinished> list(g_allocator);
    CHECK(store.list_unfinished(&list));
    if (list.count() && done) *done = list[0].done;
    if (list.count() && total) *total = list[0].total;
    return list.count();
  }
  uint64_t finished() {
    List<ModelRecord> list(g_allocator);
    CHECK(store.list(&list));
    return list.count();
  }
};

// ---- names ------------------------------------------------------------------------------------------------------------------------------------------

void test_names() {
  struct Case { const char *typed, *host, *space, *repository, *tag, *display, *folder; };
  const char *ollama = "registry.ollama.ai", *hf = "huggingface.co";
  const Case good[] = {
      {"qwen3", ollama, "library", "qwen3", "latest", "qwen3", "qwen3=latest"},
      {"  qwen3:4b\n", ollama, "library", "qwen3", "4b", "qwen3:4b", "qwen3=4b"},
      {"Qwen3:latest", ollama, "library", "qwen3", "latest", "qwen3", "qwen3=latest"},
      {"llama3.2:1b-instruct-q4_K_M", ollama, "library", "llama3.2", "1b-instruct-q4_K_M", "llama3.2:1b-instruct-q4_K_M", "llama3.2=1b-instruct-q4_k_m"},
      {"user/model:tag", ollama, "user", "model", "tag", "user/model:tag", "user+model=tag"},
      {"some.user/model", ollama, "some.user", "model", "latest", "some.user/model", "some.user+model=latest"},
      {"registry.ollama.ai/library/qwen3:4b", ollama, "library", "qwen3", "4b", "qwen3:4b", "qwen3=4b"},
      {"ollama.com/library/x", ollama, "library", "x", "latest", "x", "x=latest"},
      {"ollama.com/qwen3", ollama, "library", "qwen3", "latest", "qwen3", "qwen3=latest"},
      {"https://ollama.com/library/qwen3:4b?x=1#top", ollama, "library", "qwen3", "4b", "qwen3:4b", "qwen3=4b"},
      {"ollama run qwen3:4b", ollama, "library", "qwen3", "4b", "qwen3:4b", "qwen3=4b"},
      {"hf.co/Qwen/Qwen3-4B-GGUF", hf, "Qwen", "Qwen3-4B-GGUF", "latest", "hf.co/Qwen/Qwen3-4B-GGUF", "hf.co+qwen+qwen3-4b-gguf=latest"},
      {"ollama pull hf.co/user/repo:Q4_K_M", hf, "user", "repo", "Q4_K_M", "hf.co/user/repo:Q4_K_M", "hf.co+user+repo=q4_k_m"},
      {"https://huggingface.co/user/repo/", hf, "user", "repo", "latest", "hf.co/user/repo", "hf.co+user+repo=latest"},
      {"https://huggingface.co/user/repo/tree/main", hf, "user", "repo", "latest", "hf.co/user/repo", "hf.co+user+repo=latest"},
      {"https://huggingface.co/user/repo/resolve/main/m-Q4_K_M.gguf?download=true", hf, "user", "repo", "m-Q4_K_M.gguf", "hf.co/user/repo:m-Q4_K_M.gguf",
       "hf.co+user+repo=m-q4_k_m.gguf"},
      {"https://huggingface.co/user/repo/blob/v2/sub/m.gguf", hf, "user", "repo", "", "huggingface.co/user/repo/resolve/v2/sub/m.gguf",
       "huggingface.co+user+repo+resolve+v2+sub+m.gguf"},
      {"Models.example.com:5000/space/model:1", "models.example.com:5000", "space", "model", "1", "models.example.com:5000/space/model:1",
       "models.example.com=5000+space+model=1"},
      {"local/My-Model", "", "local", "My-Model", "", "local/My-Model", "local+my-model"},
  };
  for (const Case& c : good) {
    ModelName n(g_allocator), again(g_allocator), back(g_allocator);
    const bool ok = parse_model_name(c.typed, &n);
    const bool right = ok && !(n.host != c.host || n.space != c.space || n.repository != c.repository || n.tag != c.tag || n.display != c.display || n.folder != c.folder);
    if (!right)
      printf("  '%s' -> %d '%s' '%s' '%s' '%s' '%s' '%s'\n", c.typed, ok, n.host.c_str(), n.space.c_str(), n.repository.c_str(), n.tag.c_str(), n.display.c_str(), n.folder.c_str());
    CHECK(right);
    CHECK(parse_model_name(n.display, &again) && again.folder == n.folder && again.display == n.display && again.source == n.source);
    CHECK(model_name_of_folder(n.folder, &back) && back.folder == n.folder);
  }
  const char* bad[] = {"", "  ", "/", "a//", "/a", "a//b", "..", "../x", "a/..", "a..b", "x:", ":x", "x:y:z", "x y", "x\\y", "x:../y", "x:..", ".hidden", "-rf", "x.", "http://ollama.com/library/x",
                       "ftp://a.b/c/d", "https://", "https://ollama.com", "a/b/c", "nohost/space/model", "a.b:0/c/d", "a.b:99999/c/d", "x%2e", "x\xC3\xA9", "x+y", "x=y", "hf.co/user",
                       "hf.co/user/repo/resolve/main", "hf.co/user/repo/resolve/main/readme.md", "hf.co/user/repo/resolve/main/../x.gguf", "hf.co/user/repo/resolve/../x/y.gguf",
                       "hf.co/a/b/c/d/e/f/g/h/i/j/k/l/m.gguf", "local/..", "local/a/b", "registry.ollama.ai/local/x", "a@b.c/d/e", "ollama.com/library/x/y"};
  for (const char* text : bad) {
    ModelName n(g_allocator);
    const bool taken = parse_model_name(text, &n);
    if (taken) printf("  '%s' was taken\n", text);
    CHECK(!taken);
  }
  ModelName n(g_allocator);
  CHECK(!parse_model_name(StringView("a\0b", 3), &n) && !parse_model_name(view(std::string(200, 'a')), &n) && !parse_model_name(view(std::string(5000, 'a')), &n));
  CHECK(local_model_name("/Desktop/Downloads/My Model (1)-Q4_K_M.gguf", &n) && n.display == "local/My-Model-1-Q4_K_M");
  CHECK(local_model_name("/x/...", &n) && n.display == "local/model");
  CHECK(local_model_name("/x/a..b .gguf", &n) && n.source == ModelName::Source::Local);
  CHECK(quantization_in("Qwen3-4B-Q4_K_M.gguf") == "Q4_K_M" && quantization_in("iq3_M") == "iq3_M" && quantization_in("model.BF16.gguf") == "BF16" && quantization_in("latest").empty() &&
        quantization_in("Qwen-4b").empty());
}

// ---- downloads --------------------------------------------------------------------------------------------------------------------------------------

void test_download() {
  World w;
  ModelRecord r(g_allocator);
  CHECK_RESULT(w.run("qwen3:4b", {}, &r), ModelResult::Ok);
  CHECK(w.stored() == w.model && r.bytes == w.model.size() && r.name == "qwen3:4b" && r.family == "qwen3" && r.parameters == "4.0B" && r.quantization == "Q4_K_M");
  CHECK(r.system == "You are helpful." && r.params.get("temperature").as_number() == 0.6 && r.params.get("stop").at(0).as_text() == "<|im_end|>");
  CHECK(view(sha(w.model)) == r.digest);
  CHECK(w.read(w.folder() + "/model.000").size() == kPart && w.read(w.folder() + "/model.001").size() == kPart && w.read(w.folder() + "/model.002").size() == 10000 - 2 * kPart);
  CHECK(!w.exists(w.folder() + "/download.json") && !w.exists(w.folder() + "/model.json.new") && w.unfinished() == 0 && w.finished() == 1);
  CHECK((w.phases == std::vector<ModelPhase>{ModelPhase::Asking, ModelPhase::Downloading}));
  // again: nothing is fetched twice
  CHECK_RESULT(w.run("library/QWEN3:4b"), ModelResult::Ok);
  CHECK(w.net.offsets.size() == 1);
  // the tag means another file now
  w.publish("registry.ollama.ai", "library/qwen3", "4b", model_bytes(9000, 5));
  CHECK_RESULT(w.run(), ModelResult::OtherVersion);
  CHECK(w.stored() == w.model);
  // in use: not deleted, and not damaged
  {
    const UniquePointer<SplitFileSource> open = w.store.open(r);
    CHECK(open && !w.store.remove("qwen3:4b"));
  }
  CHECK(w.stored() == w.model && w.store.remove("qwen3:4b") && !w.exists(w.folder()) && w.finished() == 0);
  CHECK(w.store.remove("qwen3:4b") && !w.store.remove("../x"));
  CHECK_RESULT(w.run(), ModelResult::Ok);
  // a part that went missing: not opened, and fetched again
  CHECK(w.files.remove(view(w.folder() + "/model.001")) == Status::Ok && w.store.find("qwen3:4b", &r) && !w.store.open(r));
  CHECK_RESULT(w.run(), ModelResult::Ok);
  CHECK(w.stored() == model_bytes(9000, 5));
}

void test_part_boundaries() {
  for (uint64_t size : {uint64_t{5}, kPart - 1, kPart, kPart + 1, 3 * kPart}) {
    World w(0, size);
    CHECK_RESULT(w.run(), ModelResult::Ok);
    CHECK(w.stored() == w.model);
    CHECK(w.exists(w.folder() + "/model.00" + std::to_string((size - 1) / kPart)) && !w.exists(w.folder() + "/model.00" + std::to_string((size - 1) / kPart + 1)));
  }
  World big(0, 3 << 20);      // (beyond the write buffer, with a part size that does not divide it)
  ModelStore store(g_allocator, big.files, 700001, big.time.clock());
  CHECK_RESULT(ModelDownload(store, big.net).run("qwen3:4b", &big.progress), ModelResult::Ok);
  CHECK(big.stored() == big.model && big.progress.bytes_done() == big.model.size() && big.progress.speed() > 0 && big.told > 3);
  CHECK(big.told < big.time.ms / 200 + 4);
}

void test_resume() {
  for (uint64_t stop : {uint64_t{1000}, uint64_t{4000}, uint64_t{5000}, uint64_t{9000}}) {
    for (bool ignore_range : {false, true}) {
      World w;
      w.net.during = [&](uint64_t sent) { if (sent >= stop) w.progress.request_cancel(); };
      CHECK_RESULT(w.run(), ModelResult::Cancelled);
      uint64_t done = 0, total = 0;
      CHECK(w.unfinished(&done, &total) == 1 && done == stop && total == w.model.size() && w.finished() == 0 && w.stored().empty());
      w.net.during = nullptr;
      w.progress.cancel = false;
      w.net.ignore_range = ignore_range;
      w.phases.clear();
      CHECK_RESULT(w.run(), ModelResult::Ok);
      CHECK(w.stored() == w.model && w.net.offsets.back() == stop && w.unfinished() == 0);
      CHECK((w.phases == std::vector<ModelPhase>{ModelPhase::Asking, ModelPhase::Checking, ModelPhase::Downloading}));
    }
  }
  World w;
  auto stop_at = [&](uint64_t n) {
    w.progress.cancel = false;
    w.net.during = [&w, n](uint64_t sent) { if (sent >= n) w.progress.request_cancel(); };
    CHECK_RESULT(w.run(), ModelResult::Cancelled);
    w.net.during = nullptr;
    w.progress.cancel = false;
  };
  // the server offers another file now: from the start
  stop_at(6000);
  const std::string other = model_bytes(7000, 9);
  w.publish("registry.ollama.ai", "library/qwen3", "4b", other);
  CHECK_RESULT(w.run(), ModelResult::Ok);
  CHECK(w.stored() == other && w.net.offsets.back() == 0 && w.store.remove("qwen3:4b"));
  // what was here got damaged: found out at the end, and nothing of it stays
  stop_at(5000);
  std::string part = w.read(w.folder() + "/model.000");
  part[100] ^= 1;
  w.write(w.folder() + "/model.000", part);
  CHECK_RESULT(w.run(), ModelResult::Damaged);
  CHECK(!w.exists(w.folder()));
  // everything is here but the record (a power cut at the end): nothing is fetched
  CHECK_RESULT(w.run(), ModelResult::Ok);
  CHECK(w.files.remove(view(w.folder() + "/model.json")) == Status::Ok);
  w.write(w.folder() + "/download.json", "{\"version\":1,\"name\":\"qwen3:4b\",\"digest\":\"" + sha(other) + "\",\"total\":7000}");
  const size_t before = w.net.offsets.size();
  CHECK_RESULT(w.run(), ModelResult::Ok);
  CHECK(w.stored() == other && w.net.offsets.size() == before && w.store.remove("qwen3:4b"));
  // cancelled while checking
  stop_at(6000);
  w.progress.changed = [](void* c, const ModelProgress& p) { if (p.current_phase() == ModelPhase::Checking) static_cast<World*>(c)->progress.request_cancel(); };
  CHECK_RESULT(w.run(), ModelResult::Cancelled);
  CHECK(w.unfinished() == 1);
  // an unreadable state: the folder still has a name, and can be deleted
  w.write(w.folder() + "/download.json", "{");
  List<ModelStore::Unfinished> list(g_allocator);
  CHECK(w.store.list_unfinished(&list) && list.count() == 1 && list[0].name == "qwen3:4b" && !list[0].resumable && list[0].total == 0 && list[0].done == 6000);
  CHECK(w.store.remove("qwen3:4b") && w.unfinished() == 0);
  // cancelled before anything came: nothing stays
  w.progress.changed = nullptr;
  w.progress.request_cancel();
  CHECK_RESULT(w.run(), ModelResult::Cancelled);
  CHECK(!w.exists(w.folder()));
}

void test_broken_connection() {
  World w;
  w.net.break_after = 2500;
  w.net.breaks = 3;
  CHECK_RESULT(w.run(), ModelResult::Ok);
  CHECK(w.stored() == w.model && (w.net.offsets == std::vector<uint64_t>{0, 2500, 5000, 7500}) && w.time.slept == 7000);      // (1 + 2 + 4 seconds)
  World dead;
  dead.net.break_after = 100;
  CHECK_RESULT(dead.run(), ModelResult::NoConnection);
  uint64_t done = 0;
  CHECK(dead.net.offsets.size() == 6 && dead.time.slept == 31000 && dead.unfinished(&done) == 1 && done == 600);
  dead.net.breaks = 0;
  CHECK_RESULT(dead.run(), ModelResult::Ok);
  CHECK(dead.stored() == dead.model);
  World impatient;      // cancelled during a pause
  impatient.net.break_after = 100;
  impatient.time.sleeping = [&] { impatient.progress.request_cancel(); };
  CHECK_RESULT(impatient.run(), ModelResult::Cancelled);
  CHECK(impatient.time.slept == 100);
  World offline;
  offline.net.offline = true;
  CHECK_RESULT(offline.run(), ModelResult::NoConnection);
  CHECK(!offline.exists(offline.folder()));
}

void test_refusals() {
  World w;
  const std::string manifest = "https://registry.ollama.ai/v2/library/qwen3/manifests/4b";
  CHECK_RESULT(w.run("nosuch"), ModelResult::NoSuchModel);
  CHECK_RESULT(w.run("local/x"), ModelResult::NoSuchModel);
  CHECK_RESULT(w.run("../x"), ModelResult::BadName);
  DownloadOptions options;
  std::string asked;
  options.context = &asked;
  options.supported = [](void* c, StringView family) { *static_cast<std::string*>(c) = str(family); return false; };
  CHECK_RESULT(w.run("qwen3:4b", options), ModelResult::Unsupported);
  CHECK(asked == "qwen3" && w.net.offsets.empty() && !w.exists(w.folder()));
  const FakeNetwork::Answer fine = w.net.answers[manifest];
  const struct { uint32_t status; const char* body; ModelResult result; } answers[] = {
      {401, "{\"error\":\"Access to model x is restricted.\"}", ModelResult::NeedsLogin},
      {403, "", ModelResult::NeedsLogin},
      {401, "{\"error\":\"Invalid username or password.\"}", ModelResult::NoSuchModel},
      {400, "{\"error\":\"The specified tag is not a valid quantization scheme.\"}", ModelResult::NoSuchModel},
      {400, "{\"error\":\"Repository is not GGUF or is not compatible with llama.cpp\"}", ModelResult::NotAModel},
      {400, "{\"error\":\"This repository only contains sharded GGUF files.\"}", ModelResult::SplitModel},
      {500, "", ModelResult::ServerError},
      {418, "", ModelResult::ServerError},
      {200, "<html>", ModelResult::ServerError},
      {200, "{\"layers\":[]}", ModelResult::NotAModel},
  };
  for (const auto& a : answers) {
    w.net.answers[manifest] = {a.status, a.body};
    CHECK_RESULT(w.run(), a.result);
  }
  w.net.answers[manifest] = fine;
  // small blobs that are not what the manifest says
  for (const char* what : {"You are helpful.", "{\"stop\":[\"<|im_end|>\"],\"temperature\":0.6,\"top_k\":20}"}) {
    FakeNetwork::Answer& answer = w.net.answers["https://registry.ollama.ai/v2/library/qwen3/blobs/" + sha(what)];
    const std::string good = answer.body;
    answer.body[3] ^= 1;
    CHECK_RESULT(w.run(), ModelResult::ServerError);
    answer.body = good;
  }
  // the model's bytes are wrong, too many, or from the wrong place
  std::string& bytes = w.net.answers["https://registry.ollama.ai/v2/library/qwen3/blobs/" + sha(w.model)].body;
  bytes[9999] ^= 1;
  CHECK_RESULT(w.run(), ModelResult::Damaged);
  CHECK(!w.exists(w.folder()));
  bytes = w.model + "more";      // (what is too much is left out: the checksum decides)
  CHECK_RESULT(w.run(), ModelResult::Ok);
  CHECK(w.stored() == w.model && w.store.remove("qwen3:4b"));
  bytes = w.model;
  w.net.start_error = 1;
  CHECK_RESULT(w.run(), ModelResult::ServerError);
  w.net.start_error = 0;
  CHECK_RESULT(w.run(), ModelResult::Ok);
}

void test_space() {
  World small(9000);
  CHECK_RESULT(small.run(), ModelResult::NotEnoughSpace);
  CHECK(small.net.offsets.empty() && !small.exists(small.folder()));
  // the disk fills up with something else meanwhile; afterwards the download goes on
  World w(40000);
  const std::string other = "/Desktop/other";
  w.net.break_after = 5000;
  w.net.breaks = 1;
  w.time.sleeping = [&] { if (!w.exists(other)) w.write(other, std::string(w.files.info().free_bytes - 1000, 'x')); };
  CHECK_RESULT(w.run(), ModelResult::DiskFull);
  uint64_t done = 0;
  CHECK(w.unfinished(&done) == 1 && done >= 5000 && done < 10000);
  CHECK(w.files.remove(view(other)) == Status::Ok);
  w.time.sleeping = nullptr;
  CHECK_RESULT(w.run(), ModelResult::Ok);
  CHECK(w.stored() == w.model);
}

void test_hugging_face() {
  World w;
  const std::string file = model_bytes(5000, 3);
  w.publish("huggingface.co", "user/Repo-GGUF", "latest", file, "llama", "unknown");
  w.publish("huggingface.co", "user/Repo-GGUF", "Q4_K_M", file, "llama", "unknown");
  w.publish("huggingface.co", "user/Repo-GGUF", "m.IQ3_M.gguf", file, "llama", "unknown");
  ModelRecord r(g_allocator);
  CHECK_RESULT(w.run("hf.co/user/Repo-GGUF", {}, &r), ModelResult::Ok);
  CHECK(r.quantization.empty() && r.family == "llama");
  CHECK_RESULT(w.run("hf.co/user/Repo-GGUF:Q4_K_M", {}, &r), ModelResult::Ok);
  CHECK(r.quantization == "Q4_K_M");
  CHECK_RESULT(w.run("https://huggingface.co/user/Repo-GGUF/blob/main/m.IQ3_M.gguf", {}, &r), ModelResult::Ok);
  CHECK(r.quantization == "IQ3_M" && w.finished() == 3);
  // a file in a folder
  const std::string site = "https://huggingface.co/user/Repo-GGUF", link = "https://huggingface.co/user/Repo-GGUF/resolve/main/big/m-Q8_0.gguf";
  w.net.answers[site + "/raw/main/big/m-Q8_0.gguf"] = {200, "version https://git-lfs.github.com/spec/v1\noid " + sha(file) + "\nsize 5000\n"};
  w.net.answers[link] = {200, file};
  CHECK_RESULT(w.run(view(link), {}, &r), ModelResult::Ok);
  CHECK(r.family.empty() && r.quantization == "Q8_0" && w.stored(view(link)) == file && w.stored(r.name) == file && w.store.remove(r.name));
  w.net.answers["https://huggingface.co/api/models/user/Repo-GGUF?expand%5B%5D=gguf&expand%5B%5D=siblings"] = {200, "{\"gguf\":{\"total\":751632384,\"architecture\":\"qwen3\"}}"};
  CHECK_RESULT(w.run(view(link), {}, &r), ModelResult::Ok);
  CHECK(r.family == "qwen3" && r.parameters == "751M");
  CHECK_RESULT(w.run("hf.co/user/Repo-GGUF/resolve/main/big/m-00001-of-00003.gguf"), ModelResult::SplitModel);
  List<ModelRecord> list(g_allocator);
  CHECK(w.store.list(&list) && list.count() == 4);
  for (uint64_t i = 1; i < list.count(); ++i) CHECK(list[i - 1].name.view() < list[i].name.view());
}

void test_import() {
  World w;
  const std::string path = "/Desktop/Downloads/My model-Q4_K_M.gguf";
  w.write(path, w.model);
  ModelRecord r(g_allocator);
  CHECK(r.family.assign("llama"));
  CHECK_RESULT(w.store.import_file(view(path), &r, &w.progress), ModelResult::Ok);
  CHECK(r.name == "local/My-model-Q4_K_M" && r.digest == view(sha(w.model)) && w.stored("local/my-model-q4_k_m") == w.model && w.exists(path));
  ModelRecord found(g_allocator);
  CHECK(w.store.find(r.name, &found) && found.family == "llama" && found.bytes == w.model.size());
  CHECK_RESULT(w.store.import_file(view(path), &r, nullptr), ModelResult::OtherVersion);
  ModelRecord named(g_allocator);
  CHECK(named.name.assign("local/second"));
  w.progress.request_cancel();
  CHECK_RESULT(w.store.import_file(view(path), &named, &w.progress), ModelResult::Cancelled);
  CHECK(!w.exists(w.folder("local+second")) && w.unfinished() == 0);
  w.write("/Desktop/text.gguf", "hello");
  w.write("/Desktop/empty.gguf", "");
  ModelRecord a(g_allocator), b(g_allocator), c(g_allocator);
  CHECK_RESULT(w.store.import_file("/Desktop/text.gguf", &a, nullptr), ModelResult::NotAModel);
  CHECK_RESULT(w.store.import_file("/Desktop/empty.gguf", &b, nullptr), ModelResult::NotAModel);
  CHECK_RESULT(w.store.import_file("/Desktop/none.gguf", &c, nullptr), ModelResult::FileError);
  World small(15000);
  small.write("/Desktop/m.gguf", small.model);
  CHECK_RESULT(small.store.import_file("/Desktop/m.gguf", &c, nullptr), ModelResult::NotEnoughSpace);
}

// Every text cut short anywhere, and with every bit flipped, in memory of exactly its size. `use` may take it or not, but what it takes must be in order.
void damage(const std::string& text, const std::function<bool(StringView)>& use) {
  CHECK(use(view(text)));
  for (size_t n = 0; n < text.size(); ++n) {
    const std::vector<char> cut(text.begin(), text.begin() + n);
    const bool blank_tail = text.find_first_not_of(" \n}", n) == std::string::npos;
    if (use(StringView(cut.data(), cut.size()))) CHECK(blank_tail);
  }
  for (size_t bit = 0; bit < text.size() * 8; ++bit) {
    std::vector<char> flipped(text.begin(), text.end());
    flipped[bit / 8] ^= static_cast<char>(1 << bit % 8);
    (void)use(StringView(flipped.data(), flipped.size()));
  }
}

// ---- the part that sees or hears ---------------------------------------------------------------------------------------------------------------------

std::string small_model(uint32_t seed = 1) {
  ai_test::RandomShape s;
  s.layers = 1, s.width = 32, s.heads = 2, s.kv_heads = 1, s.feed_forward = 32;
  return ai_test::random_model(s, seed);
}
std::string small_media(const char* kind = "idefics3", uint32_t out = 32) {
  ai_test::EncoderShape s;
  s.kind = kind, s.layers = 1, s.side = 16, s.out = out;
  return ai_test::encoder_model(s);
}

void test_media() {
  const std::string model = small_model(), eyes = small_media(), ears = small_media("ultravox"), strange = small_media("idefics3", 64);
  const char *host = "registry.ollama.ai", *repo = "library/qwen3";
  const auto stored_media = [](World& w, const ModelRecord& r) {
    const UniquePointer<SplitFileSource> s = w.store.open_media(r);
    std::string bytes(s ? s->size() : 0, 0);
    CHECK(!s || s->read(0, ByteView(reinterpret_cast<uint8_t*>(bytes.data()), bytes.size())));
    return bytes;
  };
  for (const std::string& media : {eyes, ears}) {
    World w;
    w.publish(host, repo, "4b", model, "qwen3", "Q4_K_M", media);
    ModelRecord r(g_allocator), found(g_allocator);
    CHECK_RESULT(w.run("qwen3:4b", {}, &r), ModelResult::Ok);
    CHECK(w.store.find("qwen3:4b", &found) && w.stored() == model);
    for (const ModelRecord* x : {&r, &found})
      CHECK(x->media_bytes == media.size() && x->media_digest == view(sha(media)) && x->pictures == (media == eyes) && x->sounds == (media == ears) && x->media_problem.empty() && stored_media(w, *x) == media);
    CHECK(w.progress.bytes_total() == model.size() + media.size() && w.progress.bytes_done() == w.progress.bytes_total() && w.unfinished() == 0);
    CHECK_RESULT(w.run(), ModelResult::Ok);
    CHECK(w.net.offsets.size() == 2);
    // Its file went missing: only it is fetched again.
    CHECK(w.files.remove(view(w.folder() + "/media.000")) == Status::Ok && !w.store.open_media(found));
    CHECK_RESULT(w.run(), ModelResult::Ok);
    CHECK(w.net.offsets.size() == 3 && w.stored() == model && stored_media(w, found) == media);
    CHECK(w.store.remove("qwen3:4b") && !w.exists(w.folder()));
  }
  // Stopped in either file, and gone on with.
  for (const uint64_t stop : {uint64_t{3000}, model.size() + 1000, model.size() + 5000}) {
    World w;
    w.publish(host, repo, "4b", model, "qwen3", "Q4_K_M", eyes);
    uint64_t sent_before = 0;
    w.net.during = [&](uint64_t sent) {
      if ((w.net.offsets.size() == 2 ? model.size() : 0) + sent >= stop) w.progress.request_cancel();
      sent_before = sent;
    };
    CHECK_RESULT(w.run(), ModelResult::Cancelled);
    uint64_t done = 0, total = 0;
    CHECK(w.unfinished(&done, &total) == 1 && total == model.size() + eyes.size() && done >= stop && done < stop + 1000 && w.finished() == 0 && sent_before > 0);
    w.net.during = nullptr;
    w.progress.cancel = false;
    ModelRecord r(g_allocator);
    CHECK_RESULT(w.run("qwen3:4b", {}, &r), ModelResult::Ok);
    CHECK(w.stored() == model && stored_media(w, r) == eyes && w.net.offsets[stop > model.size() ? 2 : 1] == (stop > model.size() ? done - model.size() : done) && w.net.offsets.size() == 3);
  }
  // A model from before its part was known about: only that is fetched.
  {
    World w;
    w.publish(host, repo, "4b", model);
    CHECK_RESULT(w.run(), ModelResult::Ok);
    w.publish(host, repo, "4b", model, "qwen3", "Q4_K_M", eyes);
    ModelRecord r(g_allocator);
    w.net.break_after = 2000, w.net.breaks = 2;
    CHECK_RESULT(w.run("qwen3:4b", {}, &r), ModelResult::Ok);
    CHECK(r.pictures && w.stored() == model && stored_media(w, r) == eyes && w.net.offsets.size() == 4 && w.net.offsets[1] == 0 && w.net.offsets[2] == 2000);
  }
  // One that does not belong to the model, or is of a kind nobody knows: the model works, and it is said why it does not see. It is not fetched again and again.
  for (const std::string& media : {strange, small_media("from-the-future"), model_bytes(9000, 8)}) {
    World w;
    w.publish(host, repo, "4b", model, "qwen3", "Q4_K_M", media);
    ModelRecord r(g_allocator), found(g_allocator);
    CHECK_RESULT(w.run("qwen3:4b", {}, &r), ModelResult::Ok);
    CHECK(!r.pictures && !r.sounds && !r.media_bytes && !r.media_problem.empty() && w.stored() == model && !w.exists(w.folder() + "/media.000"));
    CHECK(w.store.find("qwen3:4b", &found) && found.media_problem == r.media_problem);
    CHECK_RESULT(w.run(), ModelResult::Ok);
    CHECK(w.net.offsets.size() == 2);
  }
  // Other bytes than were promised.
  {
    World w;
    w.publish(host, repo, "4b", model, "qwen3", "Q4_K_M", eyes);
    std::string& body = w.net.answers["https://" + std::string(host) + "/v2/" + repo + "/blobs/" + sha(eyes)].body;
    body[300] ^= 1;
    CHECK_RESULT(w.run(), ModelResult::Damaged);
    CHECK(w.finished() == 0 && w.unfinished() == 0);
  }
  // Too little room for both is known before anything is fetched.
  {
    World w(model.size() + eyes.size() / 2);
    w.publish(host, repo, "4b", model, "qwen3", "Q4_K_M", eyes);
    CHECK_RESULT(w.run(), ModelResult::NotEnoughSpace);
    CHECK(w.net.offsets.empty());
  }
  // A file of a repository, whose part is found in its list of files.
  {
    World w;
    const std::string site = "https://huggingface.co/user/Repo-GGUF", link = site + "/resolve/main/big/m-Q8_0.gguf";
    const auto file = [&](const std::string& name, const std::string& bytes) {
      w.net.answers[site + "/raw/main/" + name] = {200, "version https://git-lfs.github.com/spec/v1\noid " + sha(bytes) + "\nsize " + std::to_string(bytes.size()) + "\n"};
      w.net.answers[site + "/resolve/main/" + name] = {200, bytes};
    };
    file("big/m-Q8_0.gguf", model), file("big/mmproj-m-f16.gguf", eyes);
    const std::string info = "{\"gguf\":{\"total\":7,\"architecture\":\"llama\"},\"siblings\":[{\"rfilename\":\"README.md\"},{\"rfilename\":\"mmproj-other-f16.gguf\"},{\"rfilename\":\"big/mmproj-m-Q8_0.gguf\"},"
                             "{\"rfilename\":\"big/mmproj-m-f16.gguf\"},{\"rfilename\":\"big/mmproj-m-f32.gguf\"},{\"rfilename\":\"big/m-Q8_0.gguf\"},{\"rfilename\":\"big/x/mmproj.gguf\"}]}";
    w.net.answers["https://huggingface.co/api/models/user/Repo-GGUF?expand%5B%5D=gguf&expand%5B%5D=siblings"] = {200, info};
    ModelRecord r(g_allocator);
    CHECK_RESULT(w.run(view(link), {}, &r), ModelResult::Ok);
    CHECK(r.pictures && stored_media(w, r) == eyes);
    damage(info, [](StringView text) {
      const Value v = parse_json(g_allocator, text);
      String out(g_allocator);
      if (!v.is_object()) return false;
      CHECK(choose_media_file(v, "big/m-Q8_0.gguf", &out) && (out.empty() || (out.view().starts_with("big/") && out.view().ends_with(".gguf"))));
      return true;
    });
  }
  // From a folder: the one that fits best lies beside it; alone it is no model.
  {
    World w;
    w.write("/Desktop/Downloads/Small-Q8_0.gguf", model), w.write("/Desktop/Downloads/mmproj-Other.gguf", strange), w.write("/Desktop/Downloads/mmproj-ears.gguf", ears);
    w.write("/Desktop/Downloads/mmproj-Small-f16.gguf", eyes), w.write("/Desktop/Downloads/mmproj-broken-Small.gguf", eyes.substr(0, 500));
    ModelRecord r(g_allocator), alone(g_allocator), plain(g_allocator);
    CHECK_RESULT(w.store.import_file("/Desktop/Downloads/Small-Q8_0.gguf", &r, &w.progress), ModelResult::Ok);
    CHECK(r.pictures && !r.sounds && stored_media(w, r) == eyes && r.media_digest == view(sha(eyes)) && w.stored(r.name) == model && w.exists("/Desktop/Downloads/mmproj-Small-f16.gguf"));
    CHECK_RESULT(w.store.import_file("/Desktop/Downloads/mmproj-Small-f16.gguf", &alone, nullptr), ModelResult::MediaPart);
    w.write("/Desktop/Small-Q8_0.gguf", model);
    CHECK(plain.name.assign("local/plain"));
    CHECK_RESULT(w.store.import_file("/Desktop/Small-Q8_0.gguf", &plain, nullptr), ModelResult::Ok);
    CHECK(!plain.media_bytes && !plain.pictures && plain.media_problem.empty());
  }
}

// ---- damaged texts ----------------------------------------------------------------------------------------------------------------------------------

void test_damaged_texts() {
  World w;
  damage(w.publish("registry.ollama.ai", "library/qwen3", "4b", w.model), [](StringView text) {
    ModelManifest m(g_allocator);
    if (parse_manifest(text, &m) != ModelResult::Ok) return false;
    CHECK(valid_digest(m.model.digest) && valid_digest(m.config.digest) && m.model.bytes && m.model.bytes <= kMaxModelBytes && m.config.bytes <= 65536);
    CHECK(m.params.digest.empty() || (valid_digest(m.params.digest) && m.params.bytes <= 65536));
    return true;
  });
  damage("{\"model_format\":\"gguf\",\"model_family\":\"qwen3\",\"model_type\":\"4.0B\",\"file_type\":\"Q4_K_M\"}", [](StringView text) {
    ModelRecord r(g_allocator);
    return parse_model_config(text, &r);
  });
  damage("version https://git-lfs.github.com/spec/v1\noid " + sha("x") + "\nsize 5\n", [](StringView text) {
    ModelManifest::Blob b(g_allocator);
    if (!parse_lfs_pointer(text, &b)) return false;
    CHECK(valid_digest(b.digest) && b.bytes && b.bytes <= kMaxModelBytes);
    return true;
  });
  CHECK_RESULT(w.run(), ModelResult::Ok);
  damage(w.read(w.folder() + "/model.json"), [](StringView text) {
    ModelRecord r(g_allocator);
    if (!parse_model_record(text, "qwen3=4b", &r)) return false;
    ModelName n(g_allocator);
    CHECK(parse_model_name(r.name, &n) && n.folder == "qwen3=4b" && valid_digest(r.digest) && r.bytes && r.bytes <= kMaxModelBytes && r.params.is_object());
    return true;
  });
  {
    ModelRecord r(g_allocator);
    String text(g_allocator);
    r.bytes = 5, r.media_bytes = 70, r.pictures = true;
    CHECK(r.name.assign("qwen3:4b") && r.digest.assign(view(sha("x"))) && r.media_digest.assign(view(sha("y"))) && r.media_problem.assign("why") && write_model_record(r, &text));
    damage(str(text), [](StringView t) {
      ModelRecord back(g_allocator);
      if (!parse_model_record(t, "qwen3=4b", &back)) return false;
      CHECK(back.media_bytes <= kMaxModelBytes && (back.media_bytes ? valid_digest(back.media_digest) : !back.pictures && !back.sounds));
      return true;
    });
  }
  ModelStore::State state(g_allocator);
  String text(g_allocator);
  state.total = 77, state.media_total = 88;
  CHECK(state.name.assign("qwen3:4b") && state.digest.assign(view(sha("x"))) && state.media_digest.assign(view(sha("y"))) && write_download_state(state, &text));
  damage(str(text), [](StringView t) {
    ModelStore::State s(g_allocator);
    if (!parse_download_state(t, "qwen3=4b", &s)) return false;
    CHECK((s.media_total ? valid_digest(s.media_digest) : s.media_digest.empty()) && s.media_total <= kMaxModelBytes);
    CHECK((s.digest.empty() || valid_digest(s.digest)) && s.total && s.total <= kMaxModelBytes);
    return true;
  });
  // a record of another model is not believed, and the model then counts as unfinished
  ModelRecord r(g_allocator);
  CHECK(!parse_model_record(view(w.read(w.folder() + "/model.json")), "other=4b", &r));
  w.write(w.folder() + "/model.json", "{}");
  CHECK(w.finished() == 0 && w.unfinished() == 1);
  // sizes and digests beyond reason
  const std::string good = w.publish("registry.ollama.ai", "library/qwen3", "4b", w.model), size = "\"size\":10000";
  for (const char* bad : {"\"size\":-1", "\"size\":0", "\"size\":1e30", "\"size\":9223372036854775807", "\"size\":\"10000\"", "\"size\":null"}) {
    std::string m = good;
    m.replace(m.find(size), size.size(), bad);
    ModelManifest out(g_allocator);
    CHECK_RESULT(parse_manifest(view(m), &out), ModelResult::ServerError);
  }
  CHECK(!valid_digest("sha256:") && !valid_digest(view("sha256:" + std::string(64, 'A'))) && !valid_digest(view("sha256:" + std::string(65, 'a'))) && !valid_digest(view("sha512:" + std::string(64, 'a'))));
}

void test_catalog() {
  const StringView families[] = {"llama", "qwen2", "qwen3", "qwen2moe", "qwen3moe", "granite", "granitemoe", "gemma3", "olmoe", "phi3"};
  uint64_t last = 0;
  for (const CatalogModel& m : model_catalog()) {
    ModelName n(g_allocator);
    bool known = false;
    for (StringView f : families) known |= f == m.family;
    CHECK(parse_model_name(m.name, &n) && n.display == m.name && known && m.bytes >= last && m.memory_bytes() > m.bytes && !m.title.empty() && !m.description.empty());
    last = m.bytes;
  }
  CHECK(model_catalog().size() >= 20);
  List<const CatalogModel*> found(g_allocator);
  CHECK(search_models("", &found) && found.count() == model_catalog().size());
  CHECK(search_models("  QWEN3   4b ", &found) && found.count() == 1 && found[0]->name == "qwen3:4b");
  CHECK(search_models("experts ibm", &found) && found.count() == 1 && found[0]->family == "granitemoe");
  CHECK(search_models("pictures", &found) && found.count() >= 2 && search_models("sound", &found) && found.count() >= 1);
  CHECK(search_models("nonsense", &found) && found.count() == 0);
}

}  // namespace

int main(int argc, char** argv) {
  if (argc > 1 && std::string(argv[1]) == "--catalog") {
    for (const CatalogModel& m : model_catalog()) printf("%s %llu %s\n", str(m.name).c_str(), static_cast<unsigned long long>(m.bytes), str(m.family).c_str());
    return 0;
  }
  test_names();
  test_download();
  test_part_boundaries();
  test_resume();
  test_broken_connection();
  test_refusals();
  test_space();
  test_hugging_face();
  test_import();
  test_media();
  test_damaged_texts();
  test_catalog();
  CHECK(g_allocator.live == 0);
  printf("%d checks, %d failed\n", g_checks, g_failed);
  return g_failed != 0;
}
