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

// Host-side tests for the page: the DOM as scripts see it (the tree, attributes, styles, class lists, markup, selectors, events with their phases, timers,
// location and storage, matchMedia, getComputedStyle), pages that change after they are drawn, and clicks, resizes and timers delivered to a loaded page.
#include <unistd.h>
#include <malloc.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <execinfo.h>
#include <dlfcn.h>
#include <signal.h>
#include <sys/time.h>
#include <map>
#include <memory>
#include <algorithm>
#include <time.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <functional>
#include <map>
#include <algorithm>
#include <string>
#include <vector>
#include "Allocators/Allocator.hpp"
#include "Gui/Controls/PageText.hpp"
#include "Browser/Page.hpp"
#include "Browser/Svg.hpp"
#include "Dom/LegacyEncodings.hpp"
#include "Browser/CacheStore.hpp"
#include "Browser/ServiceWorker.hpp"
#include "Browser/WebPush.hpp"
#include "FakeRtcNetwork.hpp"
#include "Rtc/RtcService.hpp"
#include "Crypto/Ecc.hpp"
#include "Browser/SessionHistory.hpp"
#include "Dom/Form.hpp"
#include "Browser/PageLayout.hpp"
#include "Graphics/Graphics2D/Software/SoftwareRenderer2D.hpp"
#include "Media/ImageCodecs.hpp"
#include "Paint/DisplayPainter.hpp"

using namespace browser;

#ifdef PROBE_REAL_MEDIA
// (the probe's own build only: tests/run_host_tests.sh does not link the players) Videos of a probed page are decoded for real by the kernel's video::VideoPlayer
// and its software codecs, on a clock that is the page's clock, so a page's player sees time pass as in the browser and the decoders' cost shows in a profile.
#include "Hardware/VideoCodec/SystemVideoCodecs.hpp"
#include "Hardware/Bus/Pci/IPciBus.hpp"
#include "Media/ByteSource.hpp"
#include "Video/VideoPlayer.hpp"
namespace probe_media {
uint64_t* page_clock_ms = nullptr;   // (FakeEnvironment::clock)
uint64_t decoded_frames = 0, decode_us = 0, copies = 0, copy_failures = 0;
struct PageClock final : hardware::IClock {
  const char* name() const override { return "page clock"; }
  bool initialize() override { return true; }
  void shutdown() override {}
  uint64_t now_us() const override { return page_clock_ms ? *page_clock_ms * 1000 : 0; }
};
struct NoPci final : hardware::IPciBus {
  const char* name() const override { return "no pci"; }
  bool initialize() override { return true; }
  void shutdown() override {}
  uint32_t device_count() const override { return 0; }
  bool pci_device(uint32_t, hardware::PciDeviceInfo*) const override { return false; }
  uint32_t read32(hardware::PciAddress, uint16_t) const override { return 0; }
  void write32(hardware::PciAddress, uint16_t, uint32_t) const override {}
  uint64_t memory_bar(hardware::PciAddress, uint8_t) const override { return 0; }
  uint16_t find_capability(hardware::PciAddress, uint8_t) const override { return 0; }
};
PageClock clock;
NoPci pci;
hardware::SystemVideoCodecs* codecs = nullptr;
class Clip final : public IVideoClip {
 public:
  Clip(allocators::IAllocator& a, UniquePointer<ByteBuffer> data) : data_(static_cast<UniquePointer<ByteBuffer>&&>(data)), source_(data_->view()), player_(clock, *codecs, a) {}
  bool open() { return player_.open_media(source_) == video::OpenResult::Ok; }
  bool play() override { return player_.play(); }
  void pause() override { player_.pause(); }
  void seek(int64_t us) override { player_.seek(us); }
  void set_looping(bool l) override { player_.set_looping(l); }
  void set_volume(double, bool) override {}
  bool playing() override { return player_.playing(); }
  int64_t position_us() override { return player_.position_us(); }
  int64_t duration_us() override { return player_.duration_us(); }
  uint32_t width() override { return player_.frame_width(); }
  uint32_t height() override { return player_.frame_height(); }
  void update() override {
    struct timespec t0, t1;
    clock_gettime(CLOCK_MONOTONIC, &t0);
    const uint32_t before = player_.picture_serial();
    player_.update();
    clock_gettime(CLOCK_MONOTONIC, &t1);
    decode_us += static_cast<uint64_t>((t1.tv_sec - t0.tv_sec) * 1000000 + (t1.tv_nsec - t0.tv_nsec) / 1000);
    if (player_.picture_serial() != before) ++decoded_frames;
  }
  bool copy_picture(ArrayView<uint32_t> dest, uint32_t pitch, uint32_t* serial) override {
    if (pitch < player_.frame_width() || dest.size() < uint64_t{pitch} * player_.frame_height()) { ++copy_failures; return false; }
    const bool ok = player_.copy_picture(dest, pitch, serial);
    ++(ok ? copies : copy_failures);
    return ok;
  }
  bool frame_counts(uint64_t* presented, uint64_t* dropped) override {
    *presented = player_.frames_presented();
    *dropped = player_.frames_skipped();
    return true;
  }
 private:
  UniquePointer<ByteBuffer> data_;
  media::MemoryByteSource source_;
  video::VideoPlayer player_;
};
// A sound: not played (no mixer), its position follows the page clock while it plays.
class Sound final : public IVideoClip {
 public:
  bool play() override { if (!playing_) { playing_ = true; started_ = now(); } return true; }
  void pause() override { if (playing_) { base_ = position_us(); playing_ = false; } }
  void seek(int64_t us) override { base_ = us; started_ = now(); }
  void set_looping(bool) override {}
  void set_volume(double, bool) override {}
  bool playing() override { return playing_; }
  int64_t position_us() override { return playing_ ? base_ + (now() - started_) : base_; }
  int64_t duration_us() override { return -1; }
  uint32_t width() override { return 0; }
  uint32_t height() override { return 0; }
  void update() override {}
  bool copy_picture(ArrayView<uint32_t>, uint32_t, uint32_t*) override { return false; }
 private:
  static int64_t now() { return static_cast<int64_t>(clock.now_us()); }
  bool playing_ = false;
  int64_t base_ = 0, started_ = 0;
};
}  // namespace probe_media
#endif

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

// PROBE_KALLOC=1 runs the page on the kernel's own Allocator (lock-free size classes over LLFree page frames) over a 6 GiB mapping, to see what the kernel pays for the same workload.
struct KernelHeap {
  struct Ram final : hardware::IRandomAccessMemory {
    void* region = nullptr;
    uint64_t bytes = 0;
    const char* name() const override { return "probe ram"; }
    bool initialize() override { return true; }
    void shutdown() override {}
    uint64_t total_bytes() const override { return bytes; }
    uint64_t usable_bytes() const override { return bytes; }
    void* base() const override { return region; }
  };
  Ram ram;
  allocators::Allocator allocator{ram};
  bool ready = false;
  static KernelHeap* get() {
    static KernelHeap heap;
    if (!heap.ready) {
      heap.ready = true;
      if (!getenv("PROBE_KALLOC")) return nullptr;
      heap.ram.bytes = 6ull << 30;
      heap.ram.region = mmap(reinterpret_cast<void*>(0x300000000ull), heap.ram.bytes, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE | MAP_FIXED_NOREPLACE, -1, 0);
      if (heap.ram.region == MAP_FAILED || !heap.allocator.initialize()) { printf("PROBE_KALLOC: no heap\n"); exit(1); }
    }
    return heap.ram.region ? &heap : nullptr;
  }
};

struct TestAllocator final : allocators::IAllocator {
  int live = 0;
  uint64_t bytes = 0, peak = 0;   // (what is held now and the most it was: the PROBE_HTML runs print them)
  KernelHeap* kernel = KernelHeap::get();
  void* allocate(uint64_t size) override {
    ++live;
    void* p = kernel ? kernel->allocator.allocate(size) : malloc(size);
    bytes += kernel ? size : malloc_usable_size(p);
    if (bytes > peak) peak = bytes;
    return p;
  }
  void* allocate_aligned(uint64_t size, uint64_t) override { return allocate(size); }
  void deallocate(void* p) override { if (p) { --live; if (kernel) kernel->allocator.deallocate(p); else { bytes -= malloc_usable_size(p); free(p); } } }
};

// A video for the tests: 64 x 48, two seconds, a picture that changes with the position.
struct FakeClip final : IVideoClip {
  bool is_playing = false, looping = false;
  int64_t position = 0, duration = 2000000;
  double volume = 1, rate = 1;
  bool muted = false, native_rate = false;   // (native_rate: this clip plays at other speeds itself)
  uint32_t serial = 1;
  int updates = 0;
  bool counts_frames = false;   // reports frames_presented (the test moves it): the page is drawn again only for a new frame
  uint64_t frames_presented = 0;
  bool frame_counts(uint64_t* presented, uint64_t* dropped) override {
    if (!counts_frames) return false;
    *presented = frames_presented;
    *dropped = 0;
    return true;
  }
  bool play() override { is_playing = true; return true; }
  void pause() override { is_playing = false; }
  void seek(int64_t us) override { position = us < 0 ? 0 : us > duration ? duration : us; ++serial; }
  void set_looping(bool l) override { looping = l; }
  void set_volume(double v, bool m) override { volume = v; muted = m; }
  bool set_rate(double r) override {
    if (!native_rate) return r == 1;
    rate = r;
    return true;
  }
  bool playing() override { return is_playing; }
  int64_t position_us() override { return position; }
  int64_t duration_us() override { return duration; }
  bool sound_only = false;   // an <audio>: no picture
  uint32_t width() override { return sound_only ? 0 : 64; }
  uint32_t height() override { return sound_only ? 0 : 48; }
  void update() override {
    ++updates;
    if (!is_playing) return;
    position += static_cast<int64_t>(500000 * (native_rate ? rate : 1));
    ++serial;
    if (position >= duration) {
      if (looping) position = 0;
      else {
        position = duration;
        is_playing = false;
      }
    }
  }
  bool copy_picture(ArrayView<uint32_t> dest, uint32_t pitch, uint32_t* s) override {
    if (sound_only) return false;
    const uint32_t shade = static_cast<uint32_t>(position / 10000) & 0xFF;
    for (uint32_t y = 0; y < 48; ++y)
      for (uint32_t x = 0; x < 64; ++x) dest[y * pitch + x] = 0xFF000000u | (shade << 8) | 0x80;
    *s = serial;
    return true;
  }
};

// The results of a real web-platform-tests file (testharness.js) as lines of the log: "WPT <status> <name> :: <message>" per test, "WPTDONE <status> <message>" at the end.
static const char kWptReporter[] = R"JS(
(function () {
  var names = ['PASS', 'FAIL', 'TIMEOUT', 'NOTRUN', 'PRECONDITION_FAILED'];
  var clean = function (s) { return String(s).replace(/[\r\n]+/g, ' ').slice(0, 300); };
  add_result_callback(function (t) { console.log('WPT ' + names[t.status] + ' ' + clean(t.name) + ' :: ' + clean(t.message || '')); });
  add_completion_callback(function (tests, status) { console.log('WPTDONE ' + status.status + ' ' + clean(status.message || '')); });
}());
)JS";

static std::string probe_read_all(const std::string& path) {
  std::string s;
  if (FILE* f = fopen(path.c_str(), "rb")) {
    char chunk[65536];
    for (size_t n; (n = fread(chunk, 1, sizeof chunk, f)) > 0;) s.append(chunk, n);
    fclose(f);
  }
  return s;
}

// PROBE_LIVE=host: a file the probe's directory lacks is fetched once from https://<host>/ with curl and kept there (a big site loads its chunks on demand).
static void probe_mirror(const std::string& rel, const std::string& path) {
  const char* host = getenv("PROBE_LIVE");
  if (!host || rel.empty() || access(path.c_str(), F_OK) == 0) return;
  for (char c : rel)
    if (!isalnum(static_cast<unsigned char>(c)) && !strchr("/._=,~+%-", c)) return;   // (the name goes to a shell: only plain characters)
  const size_t slash = path.rfind('/');
  if (system(("mkdir -p '" + path.substr(0, slash) + "'").c_str()) != 0) return;
  if (system(("curl -sf -m 60 -A 'Mozilla/5.0 (compatible; TheoryCraftOS-Browser/1.0)' -o '" + path + "' 'https://" + host + "/" + rel + "' || rm -f '" + path + "'").c_str()) != 0) return;
}

// PROBE: the bytes of a picture or other binary file. app.example is the probe directory (mirrored from PROBE_LIVE); a file of another host is kept under
// _ext/<host>/ and fetched from that host the first time when PROBE_LIVE is set (YouTube's icons come from fonts.gstatic.com).
static bool probe_file(const std::string& address, std::string* body) {
  const char* root = getenv("PROBE_ROOT");
  if (!root || address.compare(0, 8, "https://") != 0) return false;
  std::string rest = address.substr(8), query;
  const size_t hash_at = rest.find('#');
  if (hash_at != std::string::npos) rest.resize(hash_at);
  const size_t cut = rest.find('?');
  if (cut != std::string::npos) {   // (a query is part of what is fetched - YouTube's thumbnails need theirs - and the file is named after it)
    query = rest.substr(cut);
    rest.resize(cut);
  }
  const size_t slash = rest.find('/');
  if (slash == std::string::npos) return false;
  const std::string host = rest.substr(0, slash), rel = rest.substr(slash + 1);
  for (char c : rest + query)
    if (!isalnum(static_cast<unsigned char>(c)) && !strchr("/._=,~+%-?&", c)) return false;   // (the name goes to a shell, in single quotes: only plain characters)
  std::string path;
  if (host == "app.example") {
    path = std::string(root) + "/" + rel;
    probe_mirror(rel, path);
  } else {
    path = std::string(root) + "/_ext/" + rest;
    if (!query.empty()) {
      uint32_t h = 2166136261u;
      for (char c : query) h = (h ^ static_cast<uint8_t>(c)) * 16777619u;
      char tag[16];
      snprintf(tag, sizeof tag, "_q%08x", h);
      path += tag;
    }
    if (getenv("PROBE_LIVE") && access(path.c_str(), F_OK) != 0 && system(("mkdir -p '" + path.substr(0, path.rfind('/')) + "'").c_str()) == 0 &&
        system(("curl -sf -m 60 -o '" + path + "' 'https://" + rest + query + "' || rm -f '" + path + "'").c_str()) != 0)
      return false;
  }
  FILE* f = fopen(path.c_str(), "rb");
  if (!f) return false;
  int c;
  while ((c = fgetc(f)) != EOF) body->push_back(static_cast<char>(c));
  fclose(f);
  return true;
}

// PROBE_PROFILE=1: a sampling profiler for the probe (perf and ptrace are not always allowed): every millisecond of CPU the stack is recorded; at the end the
// functions that were running most (self) and the ones most often on the stack (total) are printed.
namespace probe_profile {
constexpr int kDepth = 48, kMax = 400000;
void* g_frames[kMax][kDepth];
int g_depths[kMax];
volatile int g_count = 0;
volatile bool g_on = true;   // (PROBE_PROFILE_FROM / PROBE_PROFILE_TO: seconds of page time in the PROBE_BROWSER loop that are sampled)
void on_tick(int) {
  const int at = g_count;
  if (at >= kMax || !g_on) return;
  g_depths[at] = backtrace(g_frames[at], kDepth);
  g_count = at + 1;
}
void start() {
  void* warm[4];
  backtrace(warm, 4);   // (loads the unwinder before the first signal)
  signal(SIGPROF, on_tick);
  itimerval t{{0, 1000}, {0, 1000}};
  setitimer(ITIMER_PROF, &t, nullptr);
}
void report() {
  itimerval off{};
  setitimer(ITIMER_PROF, &off, nullptr);
  if (const char* dump = getenv("PROBE_PROFILE_DUMP")) {   // (every sample's frames as offsets in the probe binary, one sample a line, innermost first: for addr2line)
    if (FILE* f = fopen(dump, "w")) {
      Dl_info self_info;
      dladdr(reinterpret_cast<void*>(&report), &self_info);
      for (int i = 0; i < g_count; ++i) {
        for (int k = 2; k < g_depths[i]; ++k) {
          Dl_info info;
          if (dladdr(g_frames[i][k], &info) && info.dli_fbase == self_info.dli_fbase) fprintf(f, "%lx ", static_cast<unsigned long>(static_cast<char*>(g_frames[i][k]) - static_cast<char*>(info.dli_fbase) - 1));
          else fprintf(f, "x ");
        }
        fprintf(f, "\n");
      }
      fclose(f);
    }
  }
  std::map<void*, std::string> names;
  auto name_of = [&](void* a) -> const std::string& {
    auto it = names.find(a);
    if (it != names.end()) return it->second;
    char** sym = backtrace_symbols(&a, 1);
    std::string n = sym ? sym[0] : "?";
    free(sym);
    const size_t open = n.find('('), plus = n.find('+', open == std::string::npos ? 0 : open);
    if (open != std::string::npos && plus != std::string::npos && plus > open + 1) n = n.substr(open + 1, plus - open - 1);
    return names[a] = n;
  };
  std::map<std::string, int> self, total;
  for (int i = 0; i < g_count; ++i) {
    std::map<std::string, bool> seen;
    for (int k = 2; k < g_depths[i]; ++k) {   // (0 and 1 are the signal handler and the signal frame)
      const std::string& n = name_of(g_frames[i][k]);
      if (k == 2) ++self[n];
      if (!seen[n]) { seen[n] = true; ++total[n]; }
    }
  }
  auto top = [&](std::map<std::string, int>& m, const char* what) {
    std::vector<std::pair<int, std::string>> v;
    for (auto& e : m) v.push_back({e.second, e.first});
    std::sort(v.rbegin(), v.rend());
    printf("profile %s (%d samples of 1 ms):\n", what, g_count);
    for (size_t i = 0; i < v.size() && i < 45; ++i) printf("  %6d %5.1f%%  %s\n", v[i].first, 100.0 * v[i].first / (g_count ? g_count : 1), v[i].second.c_str());
  };
  top(self, "self");
  top(total, "total");
  if (const char* within = getenv("PROBE_WITHIN")) {   // (where the time under a function goes: the self time of the samples that have it on the stack)
    std::map<std::string, int> inside;
    int under = 0;
    for (int i = 0; i < g_count; ++i) {
      bool found = false;
      for (int k = 2; k < g_depths[i] && !found; ++k) found = name_of(g_frames[i][k]).find(within) != std::string::npos;
      if (!found || g_depths[i] <= 2) continue;
      ++under;
      ++inside[name_of(g_frames[i][2])];
    }
    printf("within %s: %d samples\n", within, under);
    top(inside, "self within");
  }
  if (const char* want = getenv("PROBE_CALLERS")) {   // (who calls a function: the frames above it in the samples where it is running, at most 4 up)
    for (int up = 1; up <= 4; ++up) {
      std::map<std::string, int> callers;
      for (int i = 0; i < g_count; ++i)
        for (int k = 2; k + up < g_depths[i]; ++k)
          if (name_of(g_frames[i][k]).find(want) != std::string::npos) {
            const void* a = g_frames[i][k + up];
            char text[32];
            snprintf(text, sizeof text, " [%p]", a);
            ++callers[name_of(g_frames[i][k + up]) + text];
            break;
          }
      char what[64];
      snprintf(what, sizeof what, "callers +%d", up);
      top(callers, what);
    }
  }
}
}  // namespace probe_profile

// PROBE: the Content-Type header of a file of the probe directory, from its name.
static std::string probe_content_type(const std::string& path) {
  auto ends = [&](const char* suffix) { const size_t n = strlen(suffix); return path.size() >= n && path.compare(path.size() - n, n, suffix) == 0; };
  return ends(".js") || ends(".mjs") || path.find("/_/js/") != std::string::npos ? "Content-Type: application/javascript\r\n" : ends(".json") ? "Content-Type: application/json\r\n" : ends(".svg") ? "Content-Type: image/svg+xml\r\n"
         : ends(".xml") ? "Content-Type: application/xml\r\n" : ends(".css") || path.find("/_/ss/") != std::string::npos ? "Content-Type: text/css\r\n" : ends(".txt") ? "Content-Type: text/plain\r\n" : ends(".xhtml") ? "Content-Type: application/xhtml+xml\r\n" : "Content-Type: text/html\r\n";
}

// A network that hands out canned answers keyed by "METHOD url" (404 for anything else) and remembers what was sent.
struct FakeNet final : IPageLoader {
  struct Answer {
    uint32_t status = 200;
    std::string headers, body;
  };
  std::map<std::string, Answer> answers;
  std::vector<std::string> sent;   // "METHOD url\nheaders\nbody"
  bool fetch(StringView, PageResult*) override { return false; }
  bool exchange(const NetRequest& request, NetResponse* response) override {
    const std::string key = std::string(request.method.data(), request.method.size()) + " " + std::string(request.url.data(), request.url.size());
    sent.push_back(key + "\n" + std::string(request.headers.data(), request.headers.size()) + "\n" + std::string(reinterpret_cast<const char*>(request.body.data()), request.body.size()));
    auto it = answers.find(key);
    if (it == answers.end() && key.find("http://down.example/") != std::string::npos) {
      response->error.assign("connection failed");
      return false;
    }
    Answer a;
    if (it != answers.end()) a = it->second;
    else a.status = 404;
    // (PROBE_SITE=http://localhost:8765/: the directory is also served at that address, for a page that is compared with the same page in another browser)
    const std::string own_site = std::string("GET ") + (getenv("PROBE_SITE") && key.find(std::string("GET ") + getenv("PROBE_SITE")) == 0 ? getenv("PROBE_SITE") : "https://app.example/");
    if (it == answers.end() && getenv("PROBE_ROOT") && key.find(own_site) == 0) {   // (PROBE: files of a directory are the site)
      std::string rel = key.substr(own_site.size());
      const size_t cut = rel.find_first_of("?#");
      if (cut != std::string::npos) rel.resize(cut);
      const std::string path = std::string(getenv("PROBE_ROOT")) + "/" + rel;
      probe_mirror(rel, path);
      if (getenv("WPT_REAL_FILE") && rel == "resources/testharnessreport.js") {   // (the real WPT runs: the results of the harness go to the log)
        a.status = 200;
        a.headers = "Content-Type: application/javascript\r\n";
        a.body = kWptReporter;
      } else if (FILE* f = fopen(path.c_str(), "rb")) {
        a.status = 200;
        a.body.clear();
        int c;
        while ((c = fgetc(f)) != EOF) a.body.push_back(static_cast<char>(c));
        fclose(f);
        a.headers = probe_content_type(path);
      }
    } else if (it == answers.end() && getenv("PROBE_HTML") && key.compare(0, 12, "GET https://") == 0) {   // (PROBE: another host's file, as its server sends it to the page)
      std::string body;
      if (probe_file(key.substr(4), &body)) {
        a.status = 200;
        a.body = body;
        std::string path = key;
        const size_t cut = path.find_first_of("?#");
        if (cut != std::string::npos) path.resize(cut);
        a.headers = probe_content_type(path) + "Access-Control-Allow-Origin: *\r\n";   // (gstatic's icons are fetched by script: the real servers allow it)
      }
    }
    // (PROBE: the page is at https://app.example/, or - with PROBE_URL - at the live host itself, for scripts that look at the address they run at)
    const std::string live_site = std::string("POST https://") + (getenv("PROBE_LIVE") ? getenv("PROBE_LIVE") : "app.example") + "/";
    const std::string site = key.find(live_site) == 0 ? live_site : std::string("POST https://app.example/");
    if (it == answers.end() && getenv("PROBE_LIVE") && getenv("PROBE_ROOT") && (key.find(site + "youtubei/") == 0 || key.find(site + "api/jnn/") == 0) && key.find("/log_event") == std::string::npos) {
      // (PROBE: YouTube's API calls - the guide, the browse continuations, the attestation service - go to the live site, as the browser would send them)
      const std::string rest = key.substr(site.size());
      bool plain = true;
      for (char ch : rest) plain &= isalnum(static_cast<unsigned char>(ch)) || strchr("/._=?&-", ch);
      const std::string dir = getenv("PROBE_ROOT"), body_file = dir + "/_post_body", out_file = dir + "/_post_answer";
      if (plain) {
        if (FILE* f = fopen(body_file.c_str(), "wb")) { fwrite(request.body.data(), 1, request.body.size(), f); fclose(f); }
        remove(out_file.c_str());
        std::string headers;   // (the page's own headers: the body is often gzip, with Content-Encoding saying so)
        const std::string block(request.headers.data(), request.headers.size());
        for (size_t at = 0; at < block.size();) {
          size_t end = block.find('\n', at);
          if (end == std::string::npos) end = block.size();
          std::string line = block.substr(at, end - at);
          at = end + 1;
          if (!line.empty() && line.back() == '\r') line.pop_back();
          if (line.empty() || line.find('\'') != std::string::npos || strncasecmp(line.c_str(), "host:", 5) == 0 || strncasecmp(line.c_str(), "content-length:", 15) == 0) continue;
          for (size_t p = line.find("app.example"); p != std::string::npos; p = line.find("app.example")) line.replace(p, 11, getenv("PROBE_LIVE"));   // (Origin, Referer)
          headers += " -H '" + line + "'";
        }
        if (headers.find("ontent-Type") == std::string::npos && headers.find("ontent-type") == std::string::npos) headers += " -H 'Content-Type: application/json'";
        const std::string cmd = "curl -sf -m 60 -A 'Mozilla/5.0 (compatible; TheoryCraftOS-Browser/1.0)'" + headers + " --data-binary @'" + body_file + "' -o '" + out_file + "' 'https://" + getenv("PROBE_LIVE") + "/" + rest + "'";
        const int status = system(cmd.c_str());
        printf("probe live POST %s: %s\n", rest.c_str(), status == 0 ? "answered" : "failed");
        if (status == 0)
          if (FILE* f = fopen(out_file.c_str(), "rb")) {
            a.status = 200;
            a.headers = "Content-Type: application/json\r\n";
            a.body.clear();
            int c;
            while ((c = fgetc(f)) != EOF) a.body.push_back(static_cast<char>(c));
            fclose(f);
          }
      }
    }
    if (it == answers.end() && getenv("PROBE_LIVE") && getenv("PROBE_ROOT") && key.find("POST https://") == 0 && key.find(".googlevideo.com/") != std::string::npos) {
      // (PROBE: the video player's streaming requests (SABR: a protobuf body, a UMP answer) go to the live server; the address is bound to this machine's IP)
      const std::string address = key.substr(5);
      if (address.find('\'') == std::string::npos) {
        const std::string dir = getenv("PROBE_ROOT"), body_file = dir + "/_gv_body", out_file = dir + "/_gv_answer", head_file = dir + "/_gv_head";
        if (FILE* f = fopen(body_file.c_str(), "wb")) { fwrite(request.body.data(), 1, request.body.size(), f); fclose(f); }
        remove(out_file.c_str());
        const std::string cmd = "curl -s -m 60 -A 'Mozilla/5.0 (compatible; TheoryCraftOS-Browser/1.0)' -H 'Origin: https://www.youtube.com' -H 'Referer: https://www.youtube.com/' -H 'Content-Type: application/x-protobuf' --data-binary @'" + body_file + "' -D '" + head_file + "' -o '" + out_file + "' '" + address + "'";
        const int status = system(cmd.c_str());
        std::string head = probe_read_all(head_file), body = probe_read_all(out_file);
        uint32_t code = 0;
        if (head.compare(0, 5, "HTTP/") == 0) code = static_cast<uint32_t>(atoi(head.c_str() + head.find(' ') + 1));
        printf("probe live POST googlevideo: curl %d, status %u, %zu bytes in, %zu bytes out\n", status, code, request.body.size(), body.size());
        if (status == 0 && code) {
          a.status = code;
          a.headers.clear();
          for (size_t at = head.find('\n') + 1; at < head.size();) {   // (the server's headers, minus the framing ones curl undid)
            size_t end = head.find('\n', at);
            if (end == std::string::npos) end = head.size();
            const std::string line = head.substr(at, end - at);
            at = end + 1;
            if (line.size() <= 1 || strncasecmp(line.c_str(), "transfer-encoding:", 18) == 0 || strncasecmp(line.c_str(), "content-length:", 15) == 0 || strncasecmp(line.c_str(), "content-encoding:", 17) == 0 || strncasecmp(line.c_str(), "access-control-", 15) == 0) continue;
            a.headers += line + "\n";
          }
          a.headers += "Access-Control-Allow-Origin: https://app.example\r\nAccess-Control-Allow-Credentials: true\r\n";
          a.body = body;
        }
      }
    }
    if (request.headers.contains("If-None-Match")) {   // a revalidation: the answer "<key>#304" if the test has one
      auto not_modified = answers.find(key + "#304");
      if (not_modified != answers.end()) a = not_modified->second;
    }
    response->status = a.status;
    response->reason.assign(a.status == 200 ? "OK" : a.status == 404 ? "Not Found" : "Status");
    response->headers.assign(StringView(a.headers.data(), a.headers.size()));
    response->body.clear();
    response->body.append(ConstByteView(reinterpret_cast<const uint8_t*>(a.body.data()), a.body.size()));
    return true;
  }
};

// A WebSocket that echoes: it needs two polls to open, answers every message with "echo:" in front, and closes with the code it was given.
struct FakeSocket final : IWebSocket {
  explicit FakeSocket(allocators::IAllocator& a) : inbox(a), proto(a), reason(a) {}
  int polls = 0;
  bool closing = false, done = false, fail_to_open = false;
  uint16_t code = 1006;
  std::vector<std::pair<bool, std::string>> queue;
  ByteBuffer inbox;
  String proto, reason;
  void poll() override { ++polls; }
  State state() const override { return done ? State::Closed : closing ? State::Closing : (polls < 2 ? State::Connecting : (fail_to_open ? State::Closed : State::Open)); }
  bool send(bool text, ConstByteView data) override {
    if (state() != State::Open) return false;
    std::string body(reinterpret_cast<const char*>(data.data()), data.size());
    queue.push_back({text, text ? "echo:" + body : body});
    return true;
  }
  void close(uint16_t c, StringView r) override {
    code = c;
    reason.assign(r);
    done = true;
  }
  bool receive(bool* text, ByteBuffer* data) override {
    if (queue.empty() || state() != State::Open) return false;
    *text = queue.front().first;
    data->clear();
    data->append(ConstByteView(reinterpret_cast<const uint8_t*>(queue.front().second.data()), queue.front().second.size()));
    queue.erase(queue.begin());
    return true;
  }
  StringView protocol() const override { return proto.view(); }
  uint16_t close_code() const override { return code; }
  StringView close_reason() const override { return reason.view(); }
  bool opened() const override { return !fail_to_open; }
};

struct FakeEnvironment : IPageEnvironment {
  explicit FakeEnvironment(TestAllocator& a) : local_hub(a), session_hub(a), hub(a), jar(a), caches(a), workers(a) {
    allocator_for_clips = &a;
    workers.set_host(this);
  }
  ~FakeEnvironment() { workers.stop_all(); }
  CacheStore caches;
  ServiceWorkerHub workers;
  CacheStore* cache_store() override { return &caches; }
  ServiceWorkerHub* service_workers() override { return &workers; }
  // WebRTC over an in-memory network shared with another environment (enable_rtc)
  struct LcgRandom final : crypto::IRandom {
    uint32_t n = 12345;
    bool fill(ByteView out) override {
      for (uint64_t i = 0; i < out.size(); ++i) { n = n * 1664525u + 1013904223u; out[i] = static_cast<uint8_t>(n >> 24); }
      return true;
    }
  };
  LcgRandom rtc_random;
  UniquePointer<FakeNode> rtc_node;
  UniquePointer<::rtc::RtcService> rtc_engine;
  UniquePointer<TestDevices> rtc_devices;
  void enable_rtc(FakeWire& wire, TestAllocator& a, Ipv4Address address, uint8_t seed) {
    rtc_random.n = seed * 7919u;
    rtc_node = UniquePointer<FakeNode>::make(a, wire, a, address, seed);
    rtc_engine = UniquePointer<::rtc::RtcService>::make(a, a, *rtc_node, rtc_random);
    rtc_devices = UniquePointer<TestDevices>::make(a, wire, a);
    rtc_devices->tone = seed * 440.0;
    rtc_engine->set_devices(rtc_devices.get());
  }
  IRtcService* rtc_service() override { return rtc_engine.get(); }
  // notifications: the answer to the permission question (-1: the user has not answered), and what was shown
  int prompt_answer = 0, prompts = 0;
  struct Shown {
    uint32_t number;
    std::string origin, title, body;
    bool sticky;
    std::string actions;
  };
  std::vector<Shown> shown;
  std::vector<uint32_t> closed_numbers;
  int notification_prompt(StringView) override { ++prompts; return prompt_answer; }
  uint32_t notification_show(StringView origin, StringView title, StringView body, bool sticky, StringView actions) override {
    const uint32_t number = static_cast<uint32_t>(shown.size() + 100);
    shown.push_back({number, std::string(origin.data(), origin.size()), std::string(title.data(), title.size()), std::string(body.data(), body.size()), sticky, std::string(actions.data(), actions.size())});
    return number;
  }
  void notification_close(uint32_t number) override { closed_numbers.push_back(number); }
  std::map<std::string, std::string> blobs;   // binary files (pictures, videos)
  FakeClip* last_clip = nullptr;
  bool can_play_video = true, clips_play_at_any_rate = false;
  bool fetch_bytes(StringView address, uint64_t, ByteBuffer* out) override {
    fetched.push_back(std::string(address.data(), address.size()));
    auto it = blobs.find(fetched.back());
    if (it == blobs.end()) {
      std::string body;
      return getenv("PROBE_HTML") && probe_file(fetched.back(), &body) && out->append(ConstByteView(reinterpret_cast<const uint8_t*>(body.data()), body.size()));
    }
    return out->append(ConstByteView(reinterpret_cast<const uint8_t*>(it->second.data()), it->second.size()));
  }
  // An element's resource. An address `net` has an answer for is served by that fake server, through the request layer (its headers, redirects and CORS
  // answers count); the canned files (`blobs`, and `files` for scripts and style sheets) come from a server that sends no CORS headers and never redirects:
  // CORS-same-origin when they are of the page's origin, and refused to a CORS request from another origin.
  bool fetch_element(const ElementFetch& request, ByteBuffer* out, bool* cors_same_origin) override {
    const std::string address(request.address.data(), request.address.size());
    *cors_same_origin = false;
    if (net.answers.count("GET " + address)) {   // (no-cors: the browser's own load, measured against the page's origin; or a CORS request of the page)
      element_requests.push_back(address);
      String origin(*allocator_for_clips);
      page_origin_of(*allocator_for_clips, request.page_address, &origin);
      FetchOptions options;
      element_fetch_options(request, origin.view(), &options);
      options.now_ms = clock;
      NetResponse response(*allocator_for_clips);
      if (!fetch_resource(*allocator_for_clips, net, jar, options, &response) || response.status >= 400 || response.body.size() > request.limit) return false;
      *cors_same_origin = element_answer_clean(response);
      return out->append(response.body.view());
    }
    const bool same = same_origin_address(*allocator_for_clips, request.page_address, request.address);
    if (request.cors != CorsSetting::None && !same) {
      fetched.push_back(address);
      return false;
    }
    if (request.destination.equals("script") || request.destination.equals("style")) {
      String text(*allocator_for_clips);
      if (!fetch_text(request.address, request.limit, &text) || !out->append(text.view().bytes())) return false;
    } else if (!fetch_bytes(request.address, request.limit, out)) {
      return false;
    }
    *cors_same_origin = same;
    return true;
  }
  // A classic script without crossorigin: from `net` as an element's no-cors load (its redirects count), else as fetch_text() and by its address.
  bool fetch_script(const ElementFetch& request, String* text, bool* cors_same_origin) override {
    if (!net.answers.count("GET " + std::string(request.address.data(), request.address.size()))) return IPageEnvironment::fetch_script(request, text, cors_same_origin);
    ByteBuffer body(*allocator_for_clips);
    return fetch_element(request, &body, cors_same_origin) && text->assign(StringView(body.view()));
  }
  std::vector<std::string> element_requests;   // (what went to `net` for elements)
  int opened_video = 0, opened_audio = 0;
  std::string last_video_data, last_audio_data;   // what the last clip was opened on
  UniquePointer<IVideoClip> open_video(UniquePointer<ByteBuffer> data) override {
    ++opened_video;
#ifdef PROBE_REAL_MEDIA
    if (getenv("PROBE_HTML") && data) {
      if (getenv("PROBE_SAVE_SNAPSHOTS")) {   // (each file the page's MSE data became: PROBE_ROOT/_snapshot<n>)
        char name[64];
        snprintf(name, sizeof name, "/_snapshot%d", opened_video);
        if (FILE* f = fopen((std::string(getenv("PROBE_ROOT")) + name).c_str(), "wb")) { fwrite(data->view().data(), 1, data->size(), f); fclose(f); }
      }
      probe_media::page_clock_ms = &clock;
      if (!probe_media::codecs) {
        static hardware::SystemVideoCodecs codecs(probe_media::pci, *allocator_for_clips);
        codecs.initialize();
        probe_media::codecs = &codecs;
      }
      auto clip = UniquePointer<probe_media::Clip>::make(*allocator_for_clips, *allocator_for_clips, static_cast<UniquePointer<ByteBuffer>&&>(data));
      const bool ok = clip && clip->open();
      printf("probe: video clip opened %d (%u x %u, %lld us)\n", ok ? 1 : 0, ok ? clip->width() : 0, ok ? clip->height() : 0, ok ? static_cast<long long>(clip->duration_us()) : 0LL);
      if (!ok) return UniquePointer<IVideoClip>();
      return UniquePointer<IVideoClip>(static_cast<UniquePointer<probe_media::Clip>&&>(clip));
    }
#endif
    if (data) last_video_data.assign(reinterpret_cast<const char*>(data->view().data()), data->size());
    if (!can_play_video) return UniquePointer<IVideoClip>();
    auto clip = UniquePointer<FakeClip>::make(*allocator_for_clips);
    clip->native_rate = clips_play_at_any_rate;
    last_clip = clip.get();
    return clip;
  }
  UniquePointer<IVideoClip> open_audio(UniquePointer<ByteBuffer> data) override {
    ++opened_audio;
#ifdef PROBE_REAL_MEDIA
    if (getenv("PROBE_HTML")) {
      probe_media::page_clock_ms = &clock;
      return UniquePointer<IVideoClip>(UniquePointer<probe_media::Sound>::make(*allocator_for_clips));
    }
#endif
    if (data) last_audio_data.assign(reinterpret_cast<const char*>(data->view().data()), data->size());
    if (!can_play_video) return UniquePointer<IVideoClip>();
    auto clip = UniquePointer<FakeClip>::make(*allocator_for_clips);
    clip->sound_only = true;
    last_clip = clip.get();
    return clip;
  }
  allocators::IAllocator* allocator_for_clips = nullptr;
  std::vector<std::string> socket_urls;
  UniquePointer<IWebSocket> open_websocket(StringView url, StringView protocols, StringView origin, String* error) override {
    socket_urls.push_back(std::string(url.data(), url.size()) + " [" + std::string(protocols.data(), protocols.size()) + "] " + std::string(origin.data(), origin.size()));
    if (url.contains("refused")) {
      error->assign("connection refused");
      return UniquePointer<IWebSocket>();
    }
    auto socket = UniquePointer<FakeSocket>::make(*allocator_for_clips, *allocator_for_clips);
    if (url.contains("fails")) socket->fail_to_open = true;
    if (!protocols.empty()) socket->proto.assign(protocols.first(protocols.find(',') == StringView::npos ? protocols.size() : protocols.find(',')));
    return UniquePointer<IWebSocket>(static_cast<UniquePointer<FakeSocket>&&>(socket));
  }
  std::map<std::string, std::string> files;
  std::vector<std::string> fetched, navigations, alerts, console_lines, hashes, states;
  std::vector<int> scrolls, scrolls_x;
  int reloads = 0, history_moves = 0;
  bool confirm_answer = false;
  uint64_t clock = 1700000000000ull;
  StorageHub local_hub, session_hub;
  PageHub hub;
  CookieJar jar;
  std::string state_text;
  bool has_state = false;
  uint64_t tab = 1;
  bool fetch_text(StringView address, uint64_t, String* text) override {
    fetched.push_back(std::string(address.data(), address.size()));
    auto it = files.find(fetched.back());
    const std::string own = getenv("PROBE_SITE") && fetched.back().find(getenv("PROBE_SITE")) == 0 ? getenv("PROBE_SITE") : "https://app.example/";   // (PROBE_SITE: see exchange())
    if (it == files.end() && (getenv("WPT_REAL_FILE") || getenv("PROBE_HTML")) && fetched.back().compare(0, own.size(), own) == 0) {   // (a real web-platform-tests run: the checkout is the site)
      std::string rel = fetched.back().substr(own.size());
      const size_t cut = rel.find_first_of("?#");
      if (cut != std::string::npos) rel.resize(cut);
      if (rel == "resources/testharnessreport.js") {
        text->assign(StringView(kWptReporter, strlen(kWptReporter)));
        return true;
      }
      probe_mirror(rel, std::string(getenv("PROBE_ROOT")) + "/" + rel);
      if (FILE* f = fopen((std::string(getenv("PROBE_ROOT")) + "/" + rel).c_str(), "rb")) {
        std::string body;
        int c;
        while ((c = fgetc(f)) != EOF) body.push_back(static_cast<char>(c));
        fclose(f);
        text->assign(StringView(body.data(), body.size()));
        return true;
      }
    }
    if (it == files.end()) return false;
    text->assign(StringView(it->second.data(), it->second.size()));
    return true;
  }
  std::vector<std::string> posts;
  std::string clip;
  std::vector<uint32_t> picks;
  bool clipboard_get(String* text) override { text->assign(StringView(clip.data(), clip.size())); return !clip.empty(); }
  void clipboard_set(StringView text) override { clip.assign(text.data(), text.size()); clip_html.clear(); clip_png.clear(); }
  std::string clip_html, clip_png;   // the other formats on the clipboard
  void clipboard_formats(String* csv) override {
    std::string f;
    if (!clip.empty()) f = "text/plain";
    if (!clip_html.empty()) f += ",text/html";
    if (!clip_png.empty()) f += (f.empty() ? "" : ",") + std::string("image/png");
    csv->assign(StringView(f.data(), f.size()));
  }
  bool clipboard_read_format(StringView format, String* out) override {
    const std::string* from = format.equals("text/plain") ? &clip : format.equals("text/html") ? &clip_html : format.equals("image/png") ? &clip_png : nullptr;
    if (!from || from->empty()) return false;
    out->assign(StringView(from->data(), from->size()));
    return true;
  }
  bool clipboard_write_items(const ClipboardData& d) override {
    if (d.has_image && d.image_png.size() < 4) return false;   // (not a picture)
    clip.assign(d.has_text ? std::string(d.text.data(), d.text.size()) : std::string());
    clip_html.assign(d.has_html ? std::string(d.html.data(), d.html.size()) : std::string());
    clip_png.assign(d.has_image ? std::string(d.image_png.data(), d.image_png.size()) : std::string());
    return true;
  }
  void pick_file(uint32_t node, bool) override { picks.push_back(node); }
  void navigate_post(StringView a, StringView type, StringView body) override {
    posts.push_back(std::string(a.data(), a.size()) + " [" + std::string(type.data(), type.size()) + "] " + std::string(body.data(), body.size()));
  }
  void navigate(StringView a, bool replace) override { navigations.push_back(std::string(a.data(), a.size()) + (replace ? " (replace)" : "")); }
  void set_hash(StringView h) override {
    hashes.push_back(std::string(h.data(), h.size()));
    if (sim && sim->current()) {
      std::string base = sim->current()->address.c_str();
      if (base.find('#') != std::string::npos) base.resize(base.find('#'));
      if (h.size() > 1) base += std::string(h.data(), h.size());
      if (base != sim->current()->address.c_str()) sim->push_fragment(StringView(base.data(), base.size()));
    }
  }
  void reload() override { ++reloads; }
  // A session history standing in for the browser's (set `sim` to use it): entries, the Navigation API's state, and the moves the page asked for.
  SessionHistory* sim = nullptr;
  int pending_delta = 0;
  std::vector<std::string> opens;
  int closes = 0;
  bool allow_open = true;
  bool open_window(StringView a, StringView target, bool noopener) override {
    opens.push_back(std::string(a.data(), a.size()) + " [" + std::string(target.data(), target.size()) + "]" + (noopener ? " noopener" : ""));
    return allow_open;
  }
  bool open_window_post(StringView a, StringView target, StringView type, StringView body, bool noopener) override {
    opens.push_back(std::string(a.data(), a.size()) + " [" + std::string(target.data(), target.size()) + "] POST " + std::string(type.data(), type.size()) + " " + std::string(body.data(), body.size()) + (noopener ? " noopener" : ""));
    return allow_open;
  }
  void close_window() override { ++closes; }
  bool history_entries(String* json, int64_t* index) override {
    if (!sim || sim->empty()) return false;
    auto quote = [](const std::string& t) {
      std::string o = "\"";
      for (char c : t) {
        if (c == '"' || c == '\\') o += '\\';
        o += c;
      }
      return o + "\"";
    };
    std::string text = "[";
    for (uint32_t i = 0; i < sim->count(); ++i) {
      const SessionHistory::Entry& e = sim->at(i);
      if (i) text += ",";
      text += "{\"key\":" + std::to_string(e.key) + ",\"id\":" + std::to_string(e.id) + ",\"doc\":" + std::to_string(e.document) + ",\"url\":" + quote(e.address.c_str()) + ",\"nav\":" + (e.has_nav_state ? quote(e.nav_state.c_str()) : std::string("null")) + "}";
    }
    text += "]";
    json->assign(StringView(text.data(), text.size()));
    *index = sim->index();
    return true;
  }
  void set_navigation_state(StringView json, bool has) override {
    if (!sim || !sim->current()) return;
    sim->current()->nav_state.assign(json);
    sim->current()->has_nav_state = has;
  }
  void history_go_to_key(uint64_t key) override {
    if (!sim) return;
    const int64_t at = sim->find_key(key);
    if (at >= 0) pending_delta += static_cast<int>(at - sim->index());
  }
  void history_go(int32_t d) override { history_moves += d; pending_delta += d; }
  uint32_t history_length() override { return sim ? sim->count() : 3; }
  void push_state(StringView a, StringView state, bool has, bool replace) override {
    if (sim) sim->push_state(a, state, has, replace);
    states.push_back(std::string(replace ? "replace " : "push ") + std::string(a.data(), a.size()) + (has ? " " + std::string(state.data(), state.size()) : ""));
    state_text.assign(state.data(), state.size());
    has_state = has;
  }
  bool history_state(String* json) override {
    if (!has_state) return false;
    json->assign(StringView(state_text.data(), state_text.size()));
    return true;
  }
  void alert(StringView t) override { alerts.push_back(std::string(t.data(), t.size())); }
  bool confirm(StringView) override { return confirm_answer; }
  void scroll_to(int32_t x, int32_t y) override { scrolls.push_back(y), scrolls_x.push_back(x); }
  bool can_pip = true;
  int pip_opened = 0, pip_closed = 0;
  uint32_t pip_w = 0, pip_h = 0, pip_video = 0;
  bool pip_supported() override { return can_pip; }
  bool open_pip(uint32_t video, uint32_t w, uint32_t h, PageObjects&) override { ++pip_opened; pip_video = video; pip_w = w; pip_h = h; return can_pip; }
  void close_pip() override { ++pip_closed; }
  bool can_fullscreen = true, is_fullscreen = false;
  int fullscreen_entered = 0, fullscreen_left = 0;
  bool fullscreen_supported() override { return can_fullscreen; }
  bool set_fullscreen(bool on) override {
    if (on && !can_fullscreen) return false;
    is_fullscreen = on;
    (on ? fullscreen_entered : fullscreen_left)++;
    return true;
  }
  // (PROBE_WALLCLOCK: the clock also moves while a script runs, as a real one does - by the time that has passed since `clock` last changed.
  // A script that times its own work, or checks that the clock runs at all, sees a frozen clock otherwise.)
  uint64_t now_ms() override {
    if (!running_clock) return clock;
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    const uint64_t mono = static_cast<uint64_t>(ts.tv_sec) * 1000u + static_cast<uint64_t>(ts.tv_nsec) / 1000000u;
    if (clock != stamped_clock) {
      stamped_clock = clock;
      stamp_ms = mono;
    }
    return clock + (mono - stamp_ms);
  }
  bool running_clock = getenv("PROBE_WALLCLOCK") != nullptr;
  uint64_t stamped_clock = 0, stamp_ms = 0;
  uint64_t monotonic_step = 0, monotonic_now = 1000000;   // (a test that sets the step gets a clock that moves that much per reading)
  uint64_t monotonic_us() override {
    if (monotonic_step) return monotonic_now += monotonic_step;
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return static_cast<uint64_t>(ts.tv_sec) * 1000000u + static_cast<uint64_t>(ts.tv_nsec) / 1000u;
  }
  void console(int, StringView t) override { console_lines.push_back(std::string(t.data(), t.size())); }
  StorageHub* shared_local = nullptr;   // (another window's: windows share localStorage and tell each other about changes)
  PageHub* shared_hub = nullptr;
  StorageHub& local_storage_hub() override { return shared_local ? *shared_local : local_hub; }
  StorageHub& session_storage_hub() override { return session_hub; }
  PageHub& page_hub() override { return shared_hub ? *shared_hub : hub; }
  uint64_t tab_id() override { return tab; }
  CookieJar& cookies() override { return jar; }
  FakeNet net;
  bool http_request(const FetchOptions& options, NetResponse* response) override { return fetch_resource(*allocator_for_clips, net, jar, options, response); }
};

// Loads a page and returns what its scripts logged, one line per console call; "ERR: ..." for an error.
// The row the page asked to be scrolled to, or -1.
static int asked_row(Page& page) {
  paint::ScrollOffset to;
  return page.take_scroll_request(&to) ? to.y : -1;
}

static std::string run_page(const char* html, const char* address = "http://example.com/dir/page.html", int width = 640, int height = 480, bool dark = false) {
  TestAllocator a;
  std::string out;
  {
    FakeEnvironment env(a);
    MediaEnvironment media;
    media.width = width;
    media.height = height;
    media.dark = dark;
    Page page(a, env, address, media, true);
    page.load(html);
    out = std::string(page.log().data(), page.log().size());
    if (!out.empty() && out.back() == '\n') out.pop_back();
    for (size_t p = 0; (p = out.find("\n", p)) != std::string::npos; ) { out.replace(p, 1, " | "); p += 3; }
  }
  if (a.live != 0) {
    printf("   leak (%d) in: %s\n", a.live, html);
    ++g_failed;
  }
  return out;
}

static bool is(const char* html, const char* expected) {
  const std::string got = run_page(html);
  if (got != expected) {
    printf("   %s\n   logs     %s\n   expects  %s\n", html, got.c_str(), expected);
    return false;
  }
  return true;
}

// A page with some markup and a script after it.
static bool js(const char* body, const char* script, const char* expected) {
  std::string html = std::string("<html><head><title>T</title></head><body>") + body + "<script>" + script + "</script></body></html>";
  return is(html.c_str(), expected);
}

static void test_tree() {
  CHECK(js("<div id=a><p id=b>x</p><p id=c>y</p></div>", "var a = document.getElementById('a'); console.log(a.tagName, a.children.length, a.firstChild.id, a.lastElementChild.id, a.childNodes.length)", "DIV 2 b c 2"));
  CHECK(js("<div id=a><p id=b>x</p><p id=c>y</p></div>", "var b = document.getElementById('b'); console.log(b.nextElementSibling.id, b.previousSibling, b.parentNode.id, b.parentElement.tagName, b.nodeType, b.nodeName, b.textContent)", "c null a DIV 1 P x"));
  CHECK(js("<ul id=u></ul>", "var u = document.getElementById('u'); for (var i = 0; i < 3; i++) { var li = document.createElement('li'); li.textContent = 'n' + i; u.appendChild(li); } console.log(u.innerHTML, u.children.length)", "<li>n0</li><li>n1</li><li>n2</li> 3"));
  CHECK(js("<div id=d><b>a</b><i>b</i></div>", "var d = document.getElementById('d'); d.insertBefore(document.createTextNode('-'), d.lastChild); console.log(d.innerHTML); d.removeChild(d.firstChild); console.log(d.innerHTML); d.replaceChild(document.createElement('u'), d.firstChild); console.log(d.innerHTML)", "<b>a</b>-<i>b</i> | -<i>b</i> | <u></u><i>b</i>"));
  CHECK(js("<div id=d><p>one</p></div>", "var d = document.getElementById('d'); var c = d.cloneNode(true); c.id = 'copy'; c.firstChild.textContent = 'two'; console.log(d.innerHTML, c.outerHTML, d.contains(c), c.parentNode)", "<p>one</p> <div id=\"copy\"><p>two</p></div> false null"));
  CHECK(js("<div id=d></div>", "var d = document.getElementById('d'); d.innerHTML = '<p class=x>a<p>b'; console.log(d.children.length, d.firstElementChild.className, d.outerHTML)", "2 x <div id=\"d\"><p class=\"x\">a</p><p>b</p></div>"));
  CHECK(js("<p id=p>old</p>", "var p = document.getElementById('p'); p.outerHTML = '<h1>new</h1><h2>more</h2>'; console.log(document.body.innerHTML.slice(0, 33))", "<h1>new</h1><h2>more</h2><script>"));
  CHECK(js("<div id=d>a</div>", "var d = document.getElementById('d'); d.insertAdjacentHTML('beforebegin', '<i>1</i>'); d.insertAdjacentHTML('afterbegin', '<i>2</i>'); d.insertAdjacentHTML('beforeend', '<i>3</i>'); d.insertAdjacentHTML('afterend', '<i>4</i>'); console.log(d.parentNode.innerHTML.slice(0, d.parentNode.innerHTML.indexOf('<script')))", "<i>1</i><div id=\"d\"><i>2</i>a<i>3</i></div><i>4</i>"));
  CHECK(js("<div id=d><p>x</p></div>", "var d = document.getElementById('d'); d.append('t', document.createElement('b')); d.prepend('p'); var p = d.querySelector('p'); p.before('B'); p.after(document.createElement('hr')); console.log(d.innerHTML)", "pB<p>x</p><hr>t<b></b>"));
  CHECK(js("<div id=d><p>x</p><p>y</p></div>", "var d = document.getElementById('d'); d.children[0].remove(); d.children[0].replaceWith('z'); console.log(d.innerHTML, d.childElementCount); d.replaceChildren('a', document.createElement('i')); console.log(d.innerHTML)", "z 0 | a<i></i>"));
  CHECK(js("", "var f = document.createDocumentFragment(); f.appendChild(document.createElement('a')); f.appendChild(document.createElement('b')); document.body.appendChild(f); console.log(f.childNodes.length, document.body.children.length, document.body.children[0].tagName)", "0 3 SCRIPT"));
  CHECK(js("<p>a</p>", "var t = document.body.firstChild; var s = t.firstChild; var rest = s.splitText(0); console.log(typeof rest, t.childNodes.length)", "object 2"));
  CHECK(js("<div id=d>x</div>", "var d = document.getElementById('d'); try { d.appendChild(d); } catch (e) { console.log(e.name, e instanceof DOMException, e.code) } try { d.removeChild(document.body); } catch (e) { console.log(e.name) } try { d.appendChild(5); } catch (e) { console.log(e.name) }", "HierarchyRequestError true 3 | NotFoundError | TypeError"));
  CHECK(js("<div id=a><div id=b><span id=c></span></div></div>", "var c = document.getElementById('c'); var a = document.getElementById('a'); console.log(a.contains(c), c.contains(a), c.isConnected, a.compareDocumentPosition(c), c.compareDocumentPosition(a), document.contains(c), c.getRootNode() === document, document.createElement('p').isConnected)", "true false true 20 10 true true false"));
  CHECK(js("<div id=d>a<b>b</b>c</div>", "var d = document.getElementById('d'); console.log(d.textContent, d.innerText, d.firstChild.nodeValue, d.firstChild.data, d.firstChild.length, d.firstChild.nodeType); d.firstChild.nodeValue = 'A'; d.lastChild.data = 'C'; console.log(d.innerHTML)", "abc abc a a 1 3 | A<b>b</b>C"));
  CHECK(js("<div id=d><!--note--><p></p></div>", "var d = document.getElementById('d'); console.log(d.firstChild.nodeType, d.firstChild.nodeName, d.firstChild.nodeValue, d.children.length, d.childNodes.length, d.innerHTML)", "8 #comment note 1 2 <!--note--><p></p>"));
  CHECK(js("", "console.log(document.nodeType, document.nodeName, document.documentElement.tagName, document.head.tagName, document.body.tagName, document.title, document.ownerDocument, document.body.ownerDocument === document, typeof document.createElement('a').ownerDocument)", "9 #document HTML HEAD BODY T null true object"));
  CHECK(js("<p id=p>x</p>", "var p = document.getElementById('p'); console.log(p === document.getElementById('p'), p === document.querySelector('#p'), p.parentNode.firstChild === p, document.body.children[0] === p, p != document.body)", "true true true true true"));
  CHECK(js("<p id=p>x</p>", "var p = document.getElementById('p'); p.expando = 5; p.parentNode.removeChild(p); document.body.appendChild(p); console.log(p.expando, document.getElementById('p').expando)", "5 5"));
  CHECK(js("<i id=i></i>", "console.log(Node.ELEMENT_NODE, Node.TEXT_NODE, Node.DOCUMENT_NODE, document.getElementById('i') instanceof HTMLElement, document.getElementById('i') instanceof Element, document.getElementById('i') instanceof Node, document.createTextNode('x') instanceof Text, document instanceof Document, document.body instanceof Text)", "1 3 9 true true true true true false"));
}

static void test_attributes() {
  // by name, as old versions of jQuery read them; the names of the list itself stay what they are
  CHECK(js("<a id=a href=x length=9 item=8>l</a>", "var t = document.getElementById('a').attributes; console.log(t.href.value, t['id'].name, t.length, typeof t.item, t.none, Object.keys(t).join())", "x id 4 function undefined 0,1,2,3"));
  CHECK(js("<a id=a href='/x?y=1' class='c1 c2' data-foo-bar=7 title=T>l</a>", "var a = document.getElementById('a'); console.log(a.getAttribute('href'), a.href, a.className, a.title, a.hasAttribute('data-foo-bar'), a.getAttribute('nope'), a.attributes.length, a.attributes[0].name, a.attributes[0].value)", "/x?y=1 http://example.com/x?y=1 c1 c2 T true null 5 id a"));
  CHECK(js("<div id=d></div>", "var d = document.getElementById('d'); d.setAttribute('Data-X', '1'); d.setAttribute('title', 5); d.id = 'e'; d.className = 'k'; d.hidden = true; console.log(d.outerHTML, d.getAttributeNames().join()); d.removeAttribute('title'); d.hidden = false; d.toggleAttribute('open'); console.log(d.outerHTML)", "<div id=\"e\" data-x=\"1\" title=\"5\" class=\"k\" hidden=\"\"></div> id,data-x,title,class,hidden | <div id=\"e\" data-x=\"1\" class=\"k\" open=\"\"></div>"));
  CHECK(js("<input id=i type=checkbox checked value=v>", "var i = document.getElementById('i'); console.log(i.type, i.checked, i.value, i.disabled); i.checked = false; i.disabled = true; i.value = 'w'; console.log(i.outerHTML)", "checkbox true v false | <input id=\"i\" type=\"checkbox\" checked=\"\" value=\"w\" disabled=\"\">"));
  CHECK(js("<input id=i><button id=b></button><textarea id=t>x<y</textarea>", "var t = document.getElementById('t'); console.log(document.getElementById('i').type, document.getElementById('b').type, t.value); t.value = 'new'; console.log(t.textContent)", "text submit x<y | x<y"));
  CHECK(js("<img id=i width=20 height=5 src=a.png alt=A>", "var i = document.getElementById('i'); console.log(i.width, i.height, i.src, i.alt, i.tabIndex); i.width = 30; console.log(i.getAttribute('width'))", "20 5 http://example.com/dir/a.png A -1 | 30"));
  CHECK(js("<div id=d data-a-b=1 data-c=2></div>", "var d = document.getElementById('d'); console.log(d.dataset.aB, d.dataset.c, d.dataset.nothing, Object.keys(d.dataset).join()); d.dataset.newOne = 'x'; delete d.dataset.c; console.log(d.outerHTML)", "1 2 undefined aB,c | <div id=\"d\" data-a-b=\"1\" data-new-one=\"x\"></div>"));
  CHECK(js("<p id=p class='a  b'>x</p>", "var p = document.getElementById('p'); var l = p.classList; console.log(l.length, l.contains('a'), l[1], l.value, l.item(5)); l.add('c', 'a'); l.remove('b'); console.log(p.className, l.toggle('d'), l.toggle('d'), l.toggle('e', true), l.toggle('e', true), p.className); l.replace('a', 'z'); console.log(p.className, String(l)); try { l.add('x y') } catch (e) { console.log(e.name) } try { l.add('') } catch (e) { console.log(e.name) }", "2 true b a  b null | a c true false true true a c e | z c e z c e | InvalidCharacterError | SyntaxError"));
  CHECK(js("<p id=p>x</p>", "var p = document.getElementById('p'); console.log(p.id === p.getAttribute('id'), p.classList.length, p.className === ''); p.classList.add('x'); console.log(p.outerHTML); p.classList.remove('x'); console.log(p.outerHTML)", "true 0 true | <p id=\"p\" class=\"x\">x</p> | <p id=\"p\" class=\"\">x</p>"));
  CHECK(js("<div id=d></div>", "var d = document.getElementById('d'); try { d.setAttribute('a b', 1) } catch (e) { console.log(e.name) } try { document.createElement('1a') } catch (e) { console.log(e.name, e.message) }", "InvalidCharacterError | InvalidCharacterError The tag name provided is not a valid name."));
  CHECK(js("<table id=t><tr id=r><td>1</td><td>2</td></tr></table><select id=s><option>a</option><option selected>b</option></select><form id=f><input id=i><button></button></form>",
           "var r = document.getElementById('r'); console.log(r.cells.length, document.getElementById('t').rows.length, document.getElementById('s').options.length, document.getElementById('s').selectedIndex, document.getElementById('i').form.id, document.getElementById('f').elements.length)", "2 1 2 1 f 2"));
  CHECK(js("<a id=a href=x>l</a><a id=b name=n>m</a><img><form></form><script></script>", "console.log(document.links.length, document.anchors.length, document.images.length, document.forms.length, document.scripts.length)", "1 1 1 1 2"));
}

static void test_style() {
  CHECK(js("<p id=p style='color: red; margin: 1em'>x</p>", "var p = document.getElementById('p'); console.log(p.style.color, p.style.margin, p.style.length, p.style[0], p.style.cssText, p.style.getPropertyValue('color'), p.style.fontSize === '')", "red 1em 2 color color: red; margin: 1em red true"));
  CHECK(js("<p id=p>x</p>", "var p = document.getElementById('p'); p.style.backgroundColor = 'blue'; p.style.fontWeight = 'bold'; p.style.cssFloat = 'left'; console.log(p.getAttribute('style')); p.style.color = ''; p.style.removeProperty('font-weight'); console.log(p.getAttribute('style')); p.style.setProperty('text-align', 'center', 'important'); console.log(p.style.getPropertyPriority('text-align'), p.getAttribute('style')); p.style.cssText = 'display: none'; console.log(p.style.display, p.style.length); p.style = 'color: green'; console.log(p.getAttribute('style'))",
           "background-color: blue; font-weight: bold; float: left; | background-color: blue; float: left; | important background-color: blue; float: left; text-align: center !important; | none 1 | color: green"));
  CHECK(js("<style>p { color: red; margin-top: 32px } .b { font-weight: bold; display: none }</style><p id=p class=b>x</p><i id=i style='color:blue'>y</i>",
           "var c = getComputedStyle(document.getElementById('p')); console.log(c.color, c.display, c.fontWeight, c.marginTop, c.getPropertyValue('font-weight'), getComputedStyle(document.getElementById('i')).color, getComputedStyle(document.getElementById('i')).display, getComputedStyle(document.body).display)",
           "rgb(255, 0, 0) none 700 32px 700 rgb(0, 0, 255) inline block"));
  CHECK(js("<style>#b{display:flex;flex-direction:column;justify-content:center;gap:16px;width:200px;border:2px solid red;padding:8px;position:relative;float:left}</style><div id=b>x</div>",
           "var c = getComputedStyle(document.getElementById('b')); console.log(c.display, c.flexDirection, c.justifyContent, c.columnGap, c.width, c.borderTopWidth, c.borderTopStyle, c.paddingLeft, c.position, c.cssFloat, c.getPropertyValue('flex-direction'), c.getPropertyValue('border-top-color'))",
           "flex column center 16px 200px 2px solid 8px relative left column rgb(255, 0, 0)"));
  // interfaces: instanceof by kind of element, TreeWalker, NodeIterator, Range, Selection, attribute nodes, CharacterData
  CHECK(js("<input id=i><div id=d></div><a id=a href=x>l</a><h2 id=h></h2>", "var i = document.getElementById('i'), d = document.getElementById('d'); console.log(i instanceof HTMLInputElement, i instanceof HTMLElement, i instanceof Element, i instanceof Node, i instanceof HTMLDivElement, d instanceof HTMLDivElement, document.getElementById('a') instanceof HTMLAnchorElement, document.getElementById('h') instanceof HTMLHeadingElement)",
           "true true true true false true true true"));
  CHECK(js("<ul id=u><li>a<li>b<li><b>c</b></ul>", "var w = document.createTreeWalker(document.getElementById('u'), NodeFilter.SHOW_ELEMENT); var tags = []; var n; while ((n = w.nextNode())) tags.push(n.tagName); console.log(tags.join(), w.currentNode.tagName, w.previousNode().tagName, w.parentNode().tagName)", "LI,LI,LI,B B LI UL"));
  CHECK(js("<div id=r><p>one</p><p>two</p></div>", "var it = document.createNodeIterator(document.getElementById('r'), NodeFilter.SHOW_TEXT); var t = [], n; while ((n = it.nextNode())) t.push(n.data); console.log(t.join('+'), it.previousNode().data)", "one+two two"));
  CHECK(js("<div id=r><p>one</p><p>two</p></div>", "var w = document.createTreeWalker(document.getElementById('r'), NodeFilter.SHOW_ALL, { acceptNode: function (n) { return n.nodeName === 'P' ? NodeFilter.FILTER_REJECT : NodeFilter.FILTER_ACCEPT; } }); var c = 0; while (w.nextNode()) c++; console.log(c)", "0"));
  CHECK(js("<p id=p>Hello <b>big</b> world</p>", "var p = document.getElementById('p'); var r = document.createRange(); r.setStart(p.firstChild, 2); r.setEnd(p.lastChild, 3); console.log(r.toString(), r.collapsed, r.commonAncestorContainer === p, r.startOffset, r.endOffset)", "llo big wo false true 2 3"));
  CHECK(js("<p id=p>Hello <b>big</b> world</p>", "var p = document.getElementById('p'); var r = document.createRange(); r.selectNodeContents(p); var f = r.cloneContents(); console.log(f.childNodes.length, p.childNodes.length, r.toString())", "3 3 Hello big world"));
  CHECK(js("<p id=p>Hello <b>big</b> world</p>", "var p = document.getElementById('p'); var r = document.createRange(); r.setStart(p.firstChild, 3); r.setEnd(p.lastChild, 3); var f = r.extractContents(); console.log(p.innerHTML, '|', f.childNodes.length, r.collapsed)", "Helrld | 3 true"));
  CHECK(js("<p id=p>abcdef</p>", "var p = document.getElementById('p'); var r = document.createRange(); r.setStart(p.firstChild, 2); r.setEnd(p.firstChild, 4); r.deleteContents(); console.log(p.textContent); var s = document.createElement('i'); s.textContent = 'X'; r.insertNode(s); console.log(p.innerHTML)", "abef | ab<i>X</i>ef"));
  CHECK(js("<p id=p>abcdef</p>", "var p = document.getElementById('p'); var s = getSelection(); var r = document.createRange(); r.selectNodeContents(p); s.addRange(r); console.log(s.rangeCount, s.toString(), s.type, s.anchorNode === p); s.removeAllRanges(); console.log(s.rangeCount, s.type)", "1 abcdef Range true | 0 None"));
  CHECK(js("<p id=p a=1>x</p>", "var p = document.getElementById('p'); var a = p.getAttributeNode('a'); console.log(a.name, a.value, a.ownerElement === p, a instanceof Attr, p.getAttributeNode('zz'), p.getAttributeNS(null, 'a'), p.isEqualNode(p.cloneNode(true)), p.isEqualNode(document.body))", "a 1 true true null 1 true false"));
  CHECK(js("<p id=p>abcdef</p>", "var t = document.getElementById('p').firstChild; t.appendData('!'); t.insertData(0, '>'); t.deleteData(1, 2); t.replaceData(0, 1, '<'); console.log(t.data, t.substringData(1, 2))", "<cdef! cd"));
  CHECK(js("<select id=s></select>", "var o = new Option('Label', 'v1', false, true); document.getElementById('s').appendChild(o); console.log(o.textContent, o.value, o instanceof HTMLOptionElement, o.selected, document.getElementById('s').value)", "Label v1 true true v1"));
  CHECK(js("<div id=d>x</div>", "var d = document.getElementById('d'); console.log(d.onclick, window.onerror, typeof new XMLSerializer().serializeToString(d), new XMLSerializer().serializeToString(d), document.implementation.createHTMLDocument('t').title, history instanceof History, new Map([[1, 2]]).get(1))", "null null string <div xmlns=\"http://www.w3.org/1999/xhtml\" id=\"d\">x</div> t true 2"));
  CHECK(js("<p id=p>x</p>", "var p = document.getElementById('p'); console.log(getComputedStyle(p).color, getComputedStyle(p).display, getComputedStyle(p).marginTop, getComputedStyle(p).textAlign)", "rgb(0, 0, 0) block 16px start"));
  // the transition and animation properties (read without a snapshot), as properties, through getPropertyValue, defaults, after a class change
  CHECK(js("<style>.t{transition:opacity 2s ease-in 1s;animation-name:spin} .u{transition-duration:3s}</style><p id=p class=t>x</p><p id=q>y</p>",
           "var p = document.getElementById('p'), q = document.getElementById('q'), c = getComputedStyle(p), d = getComputedStyle(q);"
           "console.log(c.transitionProperty, c.transitionDuration, c.transitionTimingFunction, c.transitionDelay, c.animationName, c.getPropertyValue('transition-delay'));"
           "console.log(d.transitionProperty, d.transitionDuration, d.animationName, d.animationIterationCount, d.getPropertyValue('animation-play-state'));"
           "q.className = 'u'; console.log(d.transitionDuration, d.getPropertyValue('transition-property'))",
           "opacity 2s ease-in 1s spin 1s | all 0s none 1 running | 3s all"));
  // the computed styles kept between reads follow every kind of change: an ancestor's class and style attribute, a sibling's class (+ and ~), a child added
  // (:empty, :first-child, :has()), text, an element taken out of the page and put back elsewhere, a <style> that changes
  CHECK(js("<style>.red p{color:red} .a + p{font-weight:700} .a ~ span{font-style:italic} p:first-child{margin-top:5px} div:empty{display:none} section:has(.m) b{color:blue} #o b{color:green}</style>"
           "<div id=d><p id=p>x</p><p id=q>y</p><span id=i>z</span></div><div id=e></div><section id=s><b id=b>b</b></section><div id=o></div>",
           "var $ = function (id) { return document.getElementById(id) }, c = function (id, prop) { return getComputedStyle($(id))[prop] };"
           "var r = [c('p', 'color'), c('q', 'fontWeight'), c('i', 'fontStyle'), c('q', 'marginTop'), c('e', 'display'), c('b', 'color')];"
           "$('d').className = 'red'; r.push(c('p', 'color'), c('q', 'color'));"
           "$('d').style.color = 'rgb(1, 2, 3)'; r.push(c('i', 'color'));"
           "$('p').className = 'a'; r.push(c('q', 'fontWeight'), c('i', 'fontStyle'));"
           "$('d').insertBefore(document.createElement('p'), $('p')); r.push(c('p', 'marginTop'));"
           "$('e').textContent = 't'; r.push(c('e', 'display'));"
           "var m = document.createElement('u'); m.className = 'm'; $('s').appendChild(m); r.push(c('b', 'color'));"
           "var B = $('b'); $('o').appendChild(B); r.push(c('b', 'color'));"
           "B.remove(); r.push(getComputedStyle(B).color !== 'rgb(0, 128, 0)');"
           "document.querySelector('style').textContent += ' span{color:rgb(9, 9, 9)}'; $('d').style.color = ''; r.push(c('i', 'color'));"
           "console.log(r.join(' '))",
           "rgb(0, 0, 0) 400 normal 16px none rgb(0, 0, 0) rgb(255, 0, 0) rgb(255, 0, 0) rgb(1, 2, 3) 700 italic 16px block rgb(0, 0, 255) rgb(0, 128, 0) true rgb(9, 9, 9)"));
  // the root element's client size is the viewport's (YouTube sizes its player by document.documentElement.clientHeight), however short the page is
  // (in quirks mode, a page without a doctype, the body's is)
  CHECK(is("<!doctype html><html><body><p>short</p><script>var d = document.documentElement; console.log(d.clientWidth, d.clientHeight, d.scrollHeight >= innerHeight, document.body.clientHeight < innerHeight)</script></body></html>",
           "640 480 true true"));
  CHECK(js("<p>short</p>", "console.log(document.body.clientWidth, document.body.clientHeight, document.documentElement.clientHeight < innerHeight)", "640 480 true"));
  // long strings built a piece at a time share a buffer: the branches of one prefix and the old values stay as they were, and the hash of an appended string is the one
  // of the same text made another way (a property key)
  CHECK(js("<p>x</p>",
           "var base = 'x'.repeat(300), a = base + 'A', b = base + 'B', a2 = a + 'C', a3 = a + 'D', o = {};"
           "o[a2] = 1; o[a3] = 2;"
           "var s = ''; for (var i = 0; i < 3000; i++) s += String.fromCharCode(97 + i % 26);"
           "var snap = s; s += 'Z'; var key = {}; key[s] = 7; var again = s.slice(0, 3000) + 'Z';"
           "console.log(a.length, b.length, a2.length, a.slice(-2), b.slice(-2), a2.slice(-3), a3.slice(-3), a2 === a + 'C', a3 === a + 'D', o[base + 'AC'], o[base + 'AD'], a2 in o,"
           "snap.length, s.length, s.charAt(2999), s.charAt(3000), key[again], s.indexOf('xyz'), snap === s.slice(0, 3000), JSON.stringify(a2).length)",
           "301 301 302 xA xB xAC xAD true true 1 2 true 3000 3001 j Z 7 23 true 304"));
  // the rules are read again when a <style> element changes or comes, and not when the page changes some other way
  CHECK(js("<style id=st>p { color: red }</style><p id=p>x</p>",
           "var p = document.getElementById('p'), st = document.getElementById('st'), r = [];"
           "r.push(getComputedStyle(p).color); document.body.appendChild(document.createElement('div')); p.className = 'k'; r.push(getComputedStyle(p).color);"
           "st.textContent = 'p { color: blue }'; r.push(getComputedStyle(p).color);"
           "var n = document.createElement('style'); n.textContent = 'p.k { color: green }'; document.head.appendChild(n); r.push(getComputedStyle(p).color);"
           "n.remove(); r.push(getComputedStyle(p).color); console.log(r.join(' | '))",
           "rgb(255, 0, 0) | rgb(255, 0, 0) | rgb(0, 0, 255) | rgb(0, 128, 0) | rgb(0, 0, 255)"));
  // the computed styles are kept while the page is as it was, and not longer: one object read twice around a change, and an ancestor's change seen from its child
  CHECK(js("<style>.red { color: rgb(255, 0, 0) } .box { display: none }</style><div id=d class=box><p id=p>x</p></div>",
           "var d = document.getElementById('d'), p = document.getElementById('p'), c = getComputedStyle(p), cd = getComputedStyle(d);"
           "var a = c.color + ',' + c.display + ',' + c.color + ',' + cd.display;"
           "d.className = 'red'; p.style.fontWeight = 'bold';"
           "console.log(a, c.color, c.fontWeight, cd.display, cd.color, getComputedStyle(p).color)",
           "rgb(0, 0, 0),block,rgb(0, 0, 0),none rgb(255, 0, 0) 700 block rgb(255, 0, 0) rgb(255, 0, 0)"));
  CHECK(is("<html><body><p id=p>x</p><script>console.log(getComputedStyle(document.getElementById('p')).color)</script></body></html>", "rgb(0, 0, 0)"));
  CHECK(js("<p>x</p>", "console.log(CSS.escape('a.b#c'), CSS.escape('1a'), typeof CSS.supports)", "a\\.b\\#c \\31 a function"));
}

static void test_selectors_js() {
  const char* page = "<div id=d class=box><p id=p1 class='a b'>1</p><p id=p2 class=a>2</p><span id=s>3</span></div><ul id=u><li>1</li><li class=x>2</li><li>3</li></ul>";
  CHECK(js(page, "console.log(document.querySelector('p').id, document.querySelectorAll('p').length, document.querySelector('.nope'), document.querySelectorAll('li').item(1).className, document.querySelectorAll('li')[2].textContent, document.querySelector('#d > .a.b').id)", "p1 2 null x 3 p1"));
  CHECK(js(page, "var d = document.getElementById('d'); console.log(d.querySelectorAll('p').length, d.querySelector('li'), d.querySelector(':scope > span').id, d.querySelectorAll('span, p').length, document.querySelectorAll('li:nth-child(odd)').length)", "2 null s 3 2"));
  CHECK(js(page, "var p = document.getElementById('p1'); console.log(p.matches('p.a'), p.matches('.b'), p.matches('span'), p.closest('div').id, p.closest('.box > p').id, p.closest('ul'), p.closest('p') === p)", "true true false d p1 null true"));
  CHECK(js(page, "console.log(document.getElementsByTagName('p').length, document.getElementsByTagName('*').length > 8, document.getElementsByClassName('a').length, document.getElementsByClassName('a b').length, document.body.getElementsByTagName('li').length)", "2 true 2 1 3"));
  CHECK(js(page, "try { document.querySelector('p >') } catch (e) { console.log(e.name, e.message) } try { document.querySelectorAll('') } catch (e) { console.log(e.name) } console.log(document.querySelectorAll('p:hover').length)", "SyntaxError 'p >' is not a valid selector. | SyntaxError | 0"));
  CHECK(js(page, "var l = document.querySelectorAll('li'); var s = ''; l.forEach(function(e, i) { s += i + e.textContent }); console.log(s, l.length, Array.isArray(l), Array.prototype.slice.call(l).length); for (var i = 0; i < l.length; i++) s += l[i].tagName; console.log(s)", "011223 3 true 3 | 011223LILILI"));
}

static void test_events() {
  // the interfaces the web components polyfill reads, and what `window` is
  CHECK(js("", "var t = document.createTextNode('x'), c = document.createComment('y'); console.log(t instanceof CharacterData, c instanceof CharacterData, t instanceof Text, CharacterData.prototype === Object.getPrototypeOf(Text.prototype), typeof CDATASection, typeof ProcessingInstruction, typeof SVGElement, typeof HTMLUnknownElement)", "true true true true function function function function"));
  CHECK(js("", "console.log(typeof Window, window instanceof Window, Object.getPrototypeOf(window) === Window.prototype, window instanceof EventTarget, typeof Window.prototype.addEventListener, Object.prototype.hasOwnProperty.call(window, 'addEventListener'))", "function true true true function false"));
  CHECK(js("", "var hit = 0; window.addEventListener('ping', function () { hit++; }); window.dispatchEvent(new Event('ping')); addEventListener('ping', function () { hit++; }); dispatchEvent(new Event('ping')); console.log(hit)", "3"));
  CHECK(js("", "console.log(typeof performance.timing.navigationStart, typeof performance.timing.responseStart, typeof performance.navigation.type, performance.getEntriesByType('navigation').length)", "number number number 1"));
  // a native called from a mutation callback's epilogue does not lose the result of the native that is running (the VM kept it in one shared slot)
  CHECK(js("<div id=d></div>", "var s = document.createTextNode(''); new MutationObserver(function () {}).observe(s, {characterData: true}); s.textContent = 'a'; document.getElementById('d').appendChild(document.createElement('b')); var r2 = new MutationObserver(function () {}).takeRecords(); console.log(typeof r2, Array.isArray(r2))", "object true"));
  CHECK(js("<div id=a><p id=b><i id=c>x</i></p></div>",
           "var log = []; function h(n) { return function(e) { log.push(n + ':' + e.currentTarget.id + ':' + e.eventPhase + (e.target.id ? ':' + e.target.id : '')) } }\n"
           "var a = document.getElementById('a'), b = document.getElementById('b'), c = document.getElementById('c');\n"
           "a.addEventListener('click', h('A-cap'), true); b.addEventListener('click', h('B')); c.addEventListener('click', h('C')); c.addEventListener('click', h('C-cap'), true); a.addEventListener('click', h('A'));\n"
           "c.click(); console.log(log.join(' '))", "A-cap:a:1:c C-cap:c:2:c C:c:2:c B:b:3:c A:a:3:c"));
  CHECK(js("<div id=a><p id=b>x</p></div>",
           "var n = 0; var b = document.getElementById('b'); b.addEventListener('x', function(e) { n++; e.stopPropagation(); }); b.addEventListener('x', function() { n += 10 }); document.getElementById('a').addEventListener('x', function() { n += 100 });\n"
           "b.dispatchEvent(new Event('x', { bubbles: true })); console.log(n); n = 0; var e2 = new Event('x', { bubbles: true }); b.addEventListener('x', function(e) { e.stopImmediatePropagation() }, true); b.dispatchEvent(e2); console.log(n)", "11 | 0"));
  CHECK(js("<p id=p>x</p>", "var p = document.getElementById('p'); var e = new Event('go', { cancelable: true }); p.addEventListener('go', function(ev) { ev.preventDefault() }); console.log(p.dispatchEvent(e), e.defaultPrevented, e.bubbles, e.cancelable, e.type, e.target === p, e.isTrusted); var e2 = new Event('go'); console.log(p.dispatchEvent(e2), e2.defaultPrevented)", "false true false true go true false | true false"));
  CHECK(js("<p id=p>x</p>", "var p = document.getElementById('p'); var n = 0; function f() { n++ } p.addEventListener('t', f); p.addEventListener('t', f); p.addEventListener('t', f, true); p.dispatchEvent(new Event('t')); console.log(n); p.removeEventListener('t', f); p.dispatchEvent(new Event('t')); console.log(n); p.addEventListener('o', function() { n += 100 }, { once: true }); p.dispatchEvent(new Event('o')); p.dispatchEvent(new Event('o')); console.log(n)", "2 | 3 | 103"));
  CHECK(js("<p id=p onclick=\"window.hit = (window.hit || 0) + 1; this.className = 'clicked'\">x</p>", "var p = document.getElementById('p'); p.click(); p.click(); console.log(window.hit, p.className, typeof p.onclick, p.onclick.name, p.onclick === p.onclick); p.onclick.call(p); console.log(window.hit)", "2 clicked function onclick true | 3"));
  CHECK(js("<p id=p>x</p>", "var p = document.getElementById('p'); var s = ''; p.onclick = function(e) { s += 'prop ' }; p.addEventListener('click', function() { s += 'listener ' }); p.click(); console.log(s); p.onclick = null; p.click(); console.log(s)", "prop listener  | prop listener listener "));
  CHECK(js("<p id=p>x</p>", "var p = document.getElementById('p'); p.addEventListener('my', function(e) { console.log(e.detail.a, e instanceof CustomEvent, e instanceof Event, e.constructor === CustomEvent) }); p.dispatchEvent(new CustomEvent('my', { detail: { a: 5 } })); var m = new MouseEvent('click', { clientX: 3, bubbles: true }); console.log(m.clientX, m.bubbles, m.button, new KeyboardEvent('keydown', { key: 'a' }).key)", "5 true true true | 3 true 0 a"));
  CHECK(js("<p id=p>x</p>", "var p = document.getElementById('p'); var obj = { handleEvent: function(e) { console.log('he', this === obj, e.type) } }; p.addEventListener('q', obj); p.dispatchEvent(new Event('q')); p.addEventListener('q', function() { throw new Error('boom') }); p.addEventListener('q', function() { console.log('after') }); p.dispatchEvent(new Event('q')); console.log('ok')", "he true q | he true q | error: Uncaught Error: boom (in q) | after | ok | script error: Error: boom"));
  CHECK(js("<div id=a><p id=b>x</p></div>", "var d = ''; document.addEventListener('ev', function(e) { d += 'doc ' }); window.addEventListener('ev', function(e) { d += 'win ' }); document.getElementById('b').dispatchEvent(new Event('ev', { bubbles: true })); console.log(d); var path = []; document.getElementById('a').addEventListener('ev', function(e) { path = e.composedPath().map(function(n) { return n === window ? 'window' : n.nodeName }) }); document.getElementById('b').dispatchEvent(new Event('ev', { bubbles: true })); console.log(path.join())", "doc win  | P,DIV,BODY,HTML,#document,window"));
  CHECK(js("", "var s = ''; document.addEventListener('DOMContentLoaded', function() { s += 'dcl ' + document.readyState + ' ' }); window.addEventListener('load', function(e) { s += 'load ' + document.readyState; console.log(s, e.type, e.target === undefined) }); document.addEventListener('readystatechange', function() { s += 'rsc ' }); console.log(document.readyState)", "loading | rsc dcl interactive rsc load complete load false"));
  CHECK(is("<html><body onload=\"console.log('body onload', document.readyState)\"><script>console.log(typeof window.onload, window.onload === document.body.onload); window.onload = function() { console.log('window.onload') }; console.log(document.body.onload === window.onload, document.body.getAttribute('onload') !== null)</script></body></html>", "function true | true true | window.onload"));
  CHECK(is("<html><body onload=\"console.log('body onload', document.readyState)\"></body></html>", "body onload complete"));
  CHECK(js("", "var e = document.createEvent('Event'); e.initEvent('foo', true, true); document.addEventListener('foo', function(ev) { console.log('got', ev.type, ev.bubbles) }); document.dispatchEvent(e)", "got foo true"));
}

// The on<type> properties and attributes (HTML "event handlers"): one handler for each, which a property or the attribute replaces, in its place among the listeners.
static void test_event_handler_properties() {
  // the property is the attribute's function until a script sets it; setting the attribute again makes it the attribute's; removing it leaves null
  CHECK(js("<p id=p onclick=\"log.push('attr')\">x</p>", "var log = []; var p = document.getElementById('p'); var first = p.onclick; p.onclick = function () { log.push('prop') }; p.click(); console.log(log.join(), p.getAttribute('onclick'));"
           "log = []; p.setAttribute('onclick', \"log.push('attr2')\"); p.click(); console.log(log.join(), p.onclick !== first, typeof p.onclick); p.removeAttribute('onclick'); log = []; p.click(); console.log(log.length, p.onclick)",
           "prop log.push('attr') | attr2 true function | 0 null"));
  // the same text set again is still a new handler (the attribute's), and a property set to null with the attribute there silences it
  CHECK(js("<p id=p onclick=\"log.push('attr')\">x</p>", "var log = []; var p = document.getElementById('p'); p.onclick = null; p.click(); console.log(log.length, p.onclick, p.hasAttribute('onclick')); p.setAttribute('onclick', p.getAttribute('onclick')); p.click(); console.log(log.join())",
           "0 null true | attr"));
  // [LegacyTreatNonObjectAsNull]: a string or a number is null; an object that is not a function is kept (and calling it is reported)
  CHECK(js("<p id=p>x</p>", "var p = document.getElementById('p'); p.onclick = 'alert(1)'; console.log(p.onclick); p.onclick = 5; console.log(p.onclick); var o = {}; p.onclick = o; console.log(p.onclick === o); p.onclick = undefined; console.log(p.onclick)",
           "null | null | true | null"));
  // where the handler runs among the listeners: where it was first set; null takes it out, and setting it again puts it at the end
  CHECK(js("<p id=p>x</p>", "var p = document.getElementById('p'), log = []; p.addEventListener('click', function () { log.push('a') }); p.onclick = function () { log.push('h1') }; p.addEventListener('click', function () { log.push('b') });"
           "p.click(); p.onclick = function () { log.push('h2') }; p.click(); p.onclick = null; p.onclick = function () { log.push('h3') }; p.click(); console.log(log.join())",
           "a,h1,b,a,h2,b,a,b,h3"));
  // an attribute from the markup runs before the listeners; one a script set later runs where it was set
  CHECK(js("<p id=p onclick=\"log.push('markup')\">x</p>", "var p = document.getElementById('p'), log = []; p.addEventListener('click', function () { log.push('a') }); p.click(); var q = document.createElement('q'); document.body.appendChild(q); q.addEventListener('click', function () { log.push('b') }); q.setAttribute('onclick', \"log.push('set')\"); q.click(); console.log(log.join())",
           "markup,a,b,set"));
  // the handler's scope: the element, its form, the document, then the window; its parameter is `event` (`evt` in a drawing), `this` is the element
  CHECK(js("<form id=f><input id=i name=n value=v onclick=\"console.log(value, form.id, elements.length, action === form.action, typeof getElementById, this.id, event.type, typeof evt)\"></form>", "document.getElementById('i').click()",
           "v f 1 true function i click undefined"));
  CHECK(js("<svg><rect id=r onclick=\"console.log(evt.type, typeof event, this.id)\"/></svg>", "document.getElementById('r').dispatchEvent(new MouseEvent('click'))", "click object r"));
  // returning false cancels; true does not
  CHECK(js("<a id=a href=#x onclick=\"return false\">x</a><a id=b href=#y onclick=\"return true\">y</a>", "var e = new MouseEvent('click', { cancelable: true }); document.getElementById('a').dispatchEvent(e); var e2 = new MouseEvent('click', { cancelable: true }); document.getElementById('b').dispatchEvent(e2); console.log(e.defaultPrevented, e2.defaultPrevented)",
           "true false"));
  // code that does not compile: null, said once
  CHECK(js("<p id=p onclick=\"(\">x</p>", "var p = document.getElementById('p'); console.log(p.onclick, p.onclick); p.click(); console.log('ok')", "error: SyntaxError: Unexpected token (line 3) | script error: SyntaxError: Unexpected token (line 3) | null null | ok"));
  // the attributes of a document that is not shown are only text
  CHECK(js("", "var d = new DOMParser().parseFromString('<p onclick=\"x()\">a</p>', 'text/html'); console.log(d.body.firstChild.onclick, d.body.firstChild.getAttribute('onclick'))", "null x()"));
  // the window's onerror: (message, source, lineno, colno, error), and true says the error was dealt with; the body's onerror attribute is the same handler
  CHECK(js("", "window.onerror = function (m, s, l, c, e) { console.log('onerror', m, s, l, c, e && e.message, this === window); return true }; var ev = new ErrorEvent('error', { message: 'm', filename: 'f', lineno: 3, colno: 4, error: new Error('x'), cancelable: true });"
           "console.log(window.dispatchEvent(ev), ev.defaultPrevented); window.onerror = function (e) { return true }; var plain = new Event('error', { cancelable: true }); window.dispatchEvent(plain); console.log(plain.defaultPrevented)",
           "onerror m f 3 4 x true | false true | false"));
  CHECK(is("<html><body><script>window.onerror = function (m, s, l, c, e) { console.log('onerror', typeof m, typeof s, typeof l, e instanceof Error, e.message) }</script><script>throw new Error('late')</script></body></html>",
           "onerror string string number true late | script error: Error: late"));
  // returning true handles it: the error is not reported in the console (a script's, a listener's, a timer's), nor one that a listener of `error` cancelled
  CHECK(is("<html><body><script>window.onerror = function (m) { console.log('handled', m); return true }</script><script>throw new Error('late')</script>"
           "<script>document.body.addEventListener('x', function () { throw new TypeError('in listener') }); document.body.dispatchEvent(new Event('x')); console.log('after')</script></body></html>",
           "handled Error: late | handled TypeError: in listener | after"));
  CHECK(is("<html><body><script>addEventListener('error', function (e) { e.preventDefault() })</script><script>null.x</script><script>console.log('on')</script></body></html>", "on"));
  CHECK(is("<html><body><script>window.onerror = function () { return false }</script><script>throw new Error('told')</script></body></html>", "script error: Error: told"));
  // a handler from markup was set before any listener: replaced by a script or by its attribute, it keeps that first place; taken away and set again, it is last
  CHECK(is("<html><body><button id=b onclick=\"log2.push('attribute')\"></button><script>var log2 = []; b.addEventListener('click', () => log2.push('listener')); b.click();"
           "b.onclick = function () { log2.push('replaced') }; b.click(); b.setAttribute('onclick', \"log2.push('again')\"); b.click();"
           "b.onclick = null; b.setAttribute('onclick', \"log2.push('last')\"); b.click(); console.log(log2.join())</script></body></html>",
           "attribute,listener,replaced,listener,again,listener,listener,last"));
  CHECK(js("", "document.body.onerror = function () { }; console.log(window.onerror === document.body.onerror, document.body.onclick === window.onclick); document.body.onclick = function () { }; console.log(window.onclick === null)", "true true | true"));
  // the document's handlers
  CHECK(js("<p id=p>x</p>", "var log = []; document.onclick = function (e) { log.push('doc ' + (this === document)) }; document.getElementById('p').click(); document.onclick = 7; console.log(log.join(), document.onclick)", "doc true null"));
}

static void test_timers_and_window() {
  TestAllocator a;
  {
    FakeEnvironment env(a);
    MediaEnvironment media;
    Page page(a, env, "http://example.com/", media, true);
    page.load("<html><body><div id=d></div><script>var n = 0, order = []; var id = setInterval(function() { n++; order.push('i' + n); if (n == 3) clearInterval(id); }, 100);\n"
              "setTimeout(function(x, y) { order.push('t' + x + y) }, 250, 'a', 'b'); var raf = requestAnimationFrame(function(ts) { order.push('raf' + (typeof ts)) }); var cancelled = setTimeout(function() { order.push('NO') }, 10); clearTimeout(cancelled);\n"
              "window.order = order; console.log(typeof id, typeof raf)</script></body></html>");
    CHECK(std::string(page.log().data(), page.log().size()) == "number number\n");
    double due;
    CHECK(page.next_timer(&due) && due == env.clock + 16);
    CHECK(!page.run_due_timers(env.clock + 10));
    CHECK(page.run_due_timers(env.clock + 20));          // the animation frame
    CHECK(page.next_timer(&due) && due == env.clock + 100);
    env.clock += 100;
    CHECK(page.run_due_timers(env.clock));               // i1
    env.clock += 150;
    CHECK(page.run_due_timers(env.clock));               // i2 (due 200), t (250)
    CHECK(page.next_timer(&due));
    env.clock += 100;
    page.run_due_timers(env.clock);
    CHECK(!page.next_timer(&due) || due > env.clock);
    page.load("");   // (a second load only to read the order back)
  }
  CHECK(a.live == 0);
  CHECK(js("", "console.log(innerWidth, innerHeight, window.innerWidth === window.outerWidth, devicePixelRatio, screen.width, typeof window.scrollY, window === window.self, window.top === window, this === window)", "640 480 true 1 640 number true true true"));
  CHECK(is("<html><body><script>console.log(innerWidth, innerHeight, matchMedia('(min-width: 700px)').matches, matchMedia('(max-width: 700px)').matches)</script></body></html>", "640 480 false true"));
  // a declarative shadow root in the page's own markup: the parser attaches it, the template is not in the tree, its styles apply inside
  CHECK(is("<!doctype html><html><body><my-el id=m><template shadowrootmode=\"open\"><style>b { color: rgb(1, 2, 3) }</style><b id=inner>shadow</b><slot></slot></template>light</my-el>"
           "<script>var m = document.getElementById('m'); console.log(!!m.shadowRoot, m.shadowRoot.getElementById('inner').textContent, document.querySelector('template') === null,"
           " getComputedStyle(m.shadowRoot.getElementById('inner')).color, m.textContent)</script></body></html>",
           "true shadow true rgb(1, 2, 3) light"));
  // named access on the window, and what a click does to a checkbox before its listeners run
  CHECK(is("<html><body><div id=box1></div><input type=checkbox id=cb><script>var seen = []; cb.addEventListener('click', function (e) { seen.push(cb.checked, e instanceof MouseEvent); });"
           "cb.click(); console.log(box1 === document.getElementById('box1'), seen.join(','), typeof nothing_named_this)</script></body></html>",
           "true true,true undefined"));
  CHECK(run_page("<html><body><script>console.log(innerWidth, matchMedia('(orientation: portrait)').matches, matchMedia('(prefers-color-scheme: dark)').matches)</script></body></html>", "http://x/", 300, 500, true) == "300 true true");
  CHECK(js("", "var q = matchMedia('(min-width: 400px) and (max-width: 800px)'); console.log(q.matches, q.media, matchMedia('garbage ((').media, matchMedia('(width >= 600px)').matches, matchMedia('print').matches)", "true (min-width: 400px) and (max-width: 800px) not all true false"));
  CHECK(js("<p id=p>x</p>", "document.title = 'New'; console.log(document.title, document.querySelector('title').textContent, document.head.children.length); document.title = ' a  b '; console.log(document.title)", "New New 1 | a b"));
  CHECK(js("", "console.log(btoa('hello world'), atob('aGVsbG8gd29ybGQ='), btoa(''), encodeURIComponent('a b&c/d?é'), decodeURIComponent('a%20b%26'), encodeURI('http://x/a b?q=1&r=é#h'), decodeURI('%41%2F'))", "aGVsbG8gd29ybGQ= hello world  a%20b%26c%2Fd%3F%C3%A9 a b& http://x/a%20b?q=1&r=%C3%A9#h A%2F"));
  CHECK(js("", "try { atob('***') } catch (e) { console.log(e.name) } try { decodeURIComponent('%') } catch (e) { console.log(e.message) }", "InvalidCharacterError | URI malformed"));
  CHECK(js("", "localStorage.setItem('a', 1); localStorage.b = 'two'; console.log(localStorage.getItem('a'), localStorage.a, localStorage.length, localStorage.key(1), localStorage.nothing, Object.keys(localStorage).join()); delete localStorage.a; localStorage.removeItem('zz'); console.log(localStorage.length); sessionStorage.setItem('s', 'x'); console.log(sessionStorage.getItem('s'), localStorage.getItem('s')); localStorage.clear(); console.log(localStorage.length)", "1 1 2 b undefined a,b | 1 | x null | 0"));
  CHECK(js("", "document.cookie = 'a=1; path=/'; document.cookie = 'b=2; path=/'; document.cookie = 'a=3; path=/'; console.log(document.cookie); document.cookie = 'b=; max-age=0; path=/'; console.log(document.cookie)", "a=3; b=2 | a=3"));
  CHECK(js("", "console.log(location.href, location.protocol, location.host, location.hostname, location.port, location.pathname, location.search, location.hash, location.origin, String(location), document.URL, document.domain)", "http://example.com/dir/page.html http: example.com example.com  /dir/page.html   http://example.com http://example.com/dir/page.html http://example.com/dir/page.html example.com"));
  CHECK(run_page("<html><body><script>console.log(location.port, location.search, location.hash, location.pathname, location.host)</script></body></html>", "https://h.org:8443/a/b?x=1&y=2#frag") == "8443 ?x=1&y=2 #frag /a/b h.org:8443");
  CHECK(run_page("<html><body><script>console.log(location.protocol, location.pathname, location.origin)</script></body></html>", "/docs/index.html") == "file: /docs/index.html null");
  CHECK(js("", "console.log(history.length, typeof history.pushState, history.state); history.pushState({ a: 1 }, '', '/new?x=1'); console.log(history.state.a, location.href); history.back(); history.go(-2); history.forward(); console.log('moved')", "3 function null | 1 http://example.com/new?x=1 | moved"));
  CHECK(js("", "console.log(navigator.userAgent.indexOf('TheoryCraftOS') > 0, navigator.language, navigator.languages[0], typeof performance.now(), performance.now() >= 0, typeof Date.now())", "true en-US en-US number true number"));
  CHECK(js("", "var d = (new DOMParser()).parseFromString('<div id=x><b>hi</b></div>', 'text/html'); console.log(d.nodeType, d.getElementById('x').firstChild.tagName, d.body.innerHTML, d.querySelector('b').textContent, d.body.ownerDocument === d, d === document)", "9 B <div id=\"x\"><b>hi</b></div> hi true false"));
  CHECK(js("", "var i = new Image(); i.src = 'a.png'; i.width = 5; console.log(i.outerHTML, i instanceof HTMLElement); var o = new MutationObserver(function() {}); o.observe(document.body, { childList: true }); console.log(typeof o.disconnect, o.takeRecords().length)", "<img src=\"a.png\" width=\"5\"> true | function 0"));
  CHECK(js("", "console.assert(1 == 2, 'math'); console.assert(true); console.time('x'); console.count(); console.count(); console.dir({ a: 1 })", "error: Assertion failed: math | default: 1 | default: 2 | {a: 1}"));
  CHECK(js("", "var s = structuredClone({ a: [1, { b: 2 }] }); console.log(JSON.stringify(s)); queueMicrotask(function() {}); console.log(typeof requestAnimationFrame, typeof cancelAnimationFrame)", "{\"a\":[1,{\"b\":2}]} | function function"));
}

static void test_scripts_during_load() {
  CHECK(is("<html><body><p id=a>A</p><script>console.log(document.getElementById('a').textContent, document.getElementById('b'))</script><p id=b>B</p><script>console.log(document.getElementById('b').textContent, document.currentScript.tagName, document.readyState)</script></body></html>", "A null | B SCRIPT loading"));
  CHECK(is("<html><body>one<script>document.write('<b id=w>two</b>'); console.log(document.getElementById('w'))</script>three</body></html>", "null"));
  CHECK(is("<html><body><script>document.write('<i id=w>w</i>');</script><script>console.log(document.getElementById('w').textContent, document.body.innerHTML.indexOf('<i id=\"w\">w</i>') > 0)</script></body></html>", "w true"));
  CHECK(is("<html><body><div id=d></div><script>window.addEventListener('load', function() { document.write('<p id=late>late</p>'); console.log(document.getElementById('late').textContent) })</script></body></html>", "late"));
  CHECK(is("<html><head><script>var inHead = typeof document.body; console.log(inHead, document.head.children.length)</script></head><body></body></html>", "object 1"));
  CHECK(is("<script>console.log(document.body ? document.body.tagName : 'nobody', document.documentElement.tagName)</script><p>x", "nobody HTML"));   // (the script runs in the head: there is no body yet)
  CHECK(is("<html><body><script>var x = 1; throw new Error('first')</script><script>console.log('still runs', x)</script></body></html>", "script error: Error: first | still runs 1"));
  CHECK(is("<html><body><script>document.getElementById('nothing').innerHTML = 'x'</script><p>after</p></body></html>", "script error: TypeError: Cannot set properties of null (setting 'innerHTML')"));
}

// --- Rendering what scripts built ---------------------------------------------------------------------------------------------

static std::string page_text(Page& page, uint32_t columns = 40) {
  HtmlDocument doc(page.document().allocator());
  page.render(&doc);
  PageLayout layout(page.document().allocator());
  layout.build(doc, columns);
  std::string out;
  for (uint32_t line = 0; line < layout.line_count(); ++line) {
    if (line) out += "\n";
    uint32_t at = 0;
    for (uint32_t p = layout.first_piece(line); p < layout.end_piece(line); ++p) {
      const Piece& piece = layout.piece(p);
      while (at < piece.column) { out += ' '; ++at; }
      if (doc.run(piece.run).flags & kRunRule) { out += "---"; at += 3; continue; }
      if (doc.run(piece.run).object) { out += '#'; at += piece.length; continue; }   // (a picture, video or canvas: one mark per row)
      const StringView t = doc.run_text(piece.run).substr(piece.from, piece.length);
      out += std::string(t.data(), t.size());
      at += piece.length;
    }
  }
  return out;
}

static std::string loaded_page(const char* html, FakeEnvironment* env_out, Page** page_out, TestAllocator& a, int width = 640) {
  (void)env_out; (void)page_out; (void)a; (void)width; (void)html;
  return "";
}

static void test_page_rendering() {
  TestAllocator a;
  {
    FakeEnvironment env(a);
    MediaEnvironment media;
    Page page(a, env, "http://example.com/", media, true);
    page.load("<html><head><title>Hi</title></head><body><h1>Title</h1><ul id=u></ul><script>var u = document.getElementById('u'); ['a', 'b'].forEach(function(t) { var li = document.createElement('li'); li.textContent = t; u.appendChild(li) })</script></body></html>");
    CHECK(page_text(page) == "Title\n\n* a\n* b");
    CHECK(!page.changed());
    // A script run later changes the page; the page says so.
    page.load("");
    CHECK(page.page_title() == "Hi");
  }
  CHECK(a.live == 0);
  {
    FakeEnvironment env(a);
    MediaEnvironment media;
    Page page(a, env, "http://example.com/", media, true);
    page.load("<html><body><p id=p style='color:red' hidden>gone</p><div id=d class=b>x</div><style>.b{font-weight:bold} .c{display:none} .e{text-transform:uppercase}</style>"
              "<script>document.getElementById('p').hidden = false; document.getElementById('d').className = 'e'; document.body.appendChild(document.createElement('hr')); var s = document.createElement('style'); s.textContent = 'p { margin: 0 }'; document.head.appendChild(s)</script></body></html>");
    CHECK(page_text(page) == "gone\nX\n\n---");
  }
  {
    FakeEnvironment env(a);
    MediaEnvironment media;
    Page page(a, env, "http://example.com/", media, true);
    page.load("<html><head><style>p { color: red } @media (max-width: 500px) { p { display: none } } @media (min-width: 500px) { .wide { color: blue } }</style></head><body><p>visible</p><span class=wide>w</span></body></html>");
    HtmlDocument doc(a);
    page.render(&doc);
    CHECK(doc.run_count() == 2 && doc.run(0).color == 0xFFFF0000 && doc.run(1).color == 0xFF0000FF);
    CHECK(!page.changed());
    MediaEnvironment narrow = media;
    narrow.width = 400;
    page.set_media(narrow);
    CHECK(page.changed());
    page.render(&doc);
    CHECK(doc.run_count() == 1 && doc.run(0).color == 0 && !page.changed());
    page.set_media(media);
    page.render(&doc);
    CHECK(doc.run_count() == 2);
    MediaEnvironment dark = media;
    dark.dark = true;
    page.set_media(dark);
    CHECK(page.changed());
  }
  {   // :hover and :active follow the pointer
    FakeEnvironment env(a);
    MediaEnvironment media;
    Page page(a, env, "http://example.com/", media, true);
    page.load("<html><head><style>.b { color: red } .b:hover { color: blue } .b:active { color: lime }</style></head><body><div><span class=b>x</span></div><p>other</p></body></html>");
    HtmlDocument doc(a);
    page.render(&doc);
    CHECK(doc.run(0).color == 0xFFFF0000 && !page.changed());
    const uint32_t over = doc.run(0).node;
    page.set_pointer(over, false);
    CHECK(page.changed());
    page.render(&doc);
    CHECK(doc.run(0).color == 0xFF0000FF);
    page.set_pointer(over, true);
    page.render(&doc);
    CHECK(doc.run(0).color == 0xFF00FF00);
    page.set_pointer(0, false);
    page.render(&doc);
    CHECK(doc.run(0).color == 0xFFFF0000);
  }
  {   // linked style sheets are fetched, and ones scripts add too
    FakeEnvironment env(a);
    env.files["http://example.com/dir/s.css"] = "p { color: lime } @media (max-width: 300px) { p { color: red } }";
    env.files["http://example.com/dir/late.css"] = "span { font-weight: bold }";
    MediaEnvironment media;
    Page page(a, env, "http://example.com/dir/index.html", media, true);
    page.load("<html><head><link rel=stylesheet href=s.css><link rel=stylesheet href=missing.css><link rel=stylesheet href=s.css media=print></head><body><p>x</p><span>y</span>"
              "<script>var l = document.createElement('link'); l.rel = 'stylesheet'; l.href = 'late.css'; document.head.appendChild(l)</script></body></html>");
    HtmlDocument doc(a);
    page.render(&doc);
    CHECK(doc.run(0).color == 0xFF00FF00 && (doc.run(1).flags & kRunBold));
    CHECK(env.fetched.size() == 4 && env.fetched[0] == "http://example.com/dir/s.css");
    page.render(&doc);
    CHECK(env.fetched.size() == 4);   // (nothing is fetched twice)
  }
  {   // a script that asks for a style while the page loads gets the one with the linked sheets, and they are still there when the page is drawn
    FakeEnvironment env(a);
    env.files["http://example.com/s.css"] = "p { color: lime }";
    MediaEnvironment media;
    Page page(a, env, "http://example.com/", media, true);
    page.load("<html><head><link rel=stylesheet href=s.css></head><body><p>x</p><script>console.log(getComputedStyle(document.querySelector('p')).color)</script></body></html>");
    CHECK(std::string(page.log().data(), page.log().size()).find("rgb(0, 255, 0)") != std::string::npos);
    HtmlDocument doc(a);
    page.render(&doc);
    CHECK(doc.run(0).color == 0xFF00FF00);
  }
  CHECK(a.live == 0);
}

// What the mouse does, told to scripts: the order of the events, over and out, capture, what preventDefault() of a press means, and the numbers of an event.
static void test_pointer_events() {
  TestAllocator a;
  {
    FakeEnvironment env(a);
    MediaEnvironment media;
    Page page(a, env, "http://example.com/", media, true);
    page.load("<html><body><div id=o><b id=a>a</b><b id=b>b</b></div><input id=i><p id=n>n</p><u id=cmd></u><script>var got = []; addEventListener('resize', function () { console.log((0, eval)(cmd.getAttribute('data-run'))) });"
              "function watch(id, types) { types.split(' ').forEach(function (t) { document.getElementById(id).addEventListener(t, function (e) {"
              " got.push(id + ':' + t + (e.relatedTarget ? '<' + e.relatedTarget.id : '')); }); }); }"
              "watch('o', 'pointerenter pointerleave mouseenter mouseleave'); watch('a', 'pointerover pointerout mouseover mouseout pointerdown mousedown pointerup mouseup click dblclick gotpointercapture lostpointercapture pointermove');"
              "watch('b', 'pointerover pointerenter pointermove mousemove pointerup');"
              "function take() { var s = got.join(' '); got = []; return s; }</script></body></html>");
    HtmlDocument doc(a);
    page.render(&doc);
    const auto serial = [&](const char* id) { return page.document().element_by_id(id)->serial; };
    // Runs a script in the page (its resize listener evaluates what stands in an attribute) and gives what it answers.
    const auto run = [&](const char* script) {
      const uint64_t before = page.log().size();
      CHECK(dom::set_attribute(page.document().element_by_id("cmd"), "data-run", script) == dom::DomError::None);
      media.width = media.width == 600 ? 500 : 600;
      page.set_media(media);
      std::string said(page.log().data() + before, page.log().size() - before);
      while (!said.empty() && said.back() == '\n') said.pop_back();
      return said;
    };
    using Kind = Page::PointerInput::Kind;
    const auto mouse = [&](Kind kind, const char* id, int32_t x, int32_t y, uint8_t buttons, uint8_t clicks = 1) {
      Page::PointerInput p;
      p.kind = kind;
      p.node = id ? serial(id) : 0;
      p.x = x;
      p.y = y;
      p.buttons = buttons;
      p.clicks = clicks;
      return page.pointer(p);
    };
    CHECK(mouse(Kind::Move, "a", 1, 2, 0));
    CHECK(run("take()") == "a:pointerover o:pointerenter a:mouseover o:mouseenter a:pointermove");
    CHECK(mouse(Kind::Move, "b", 4, 2, 0));      // (within o: it is not left)
    CHECK(run("take()") == "a:pointerout<b b:pointerover<a b:pointerenter<a a:mouseout<b b:pointermove b:mousemove");
    CHECK(mouse(Kind::Move, "a", 1, 2, 0) && run("take()") != "");
    CHECK(mouse(Kind::Down, "a", 1, 2, 1) && mouse(Kind::Up, "a", 1, 2, 0));
    page.click(serial("a"), 1, 2);
    CHECK(run("take()") == "a:pointerdown a:mousedown a:pointerup a:mouseup a:click");
    CHECK(mouse(Kind::Down, "a", 1, 2, 1, 2) && mouse(Kind::Up, "a", 1, 2, 0, 2));
    page.click(serial("a"), 1, 2);
    CHECK(run("take()") == "a:pointerdown a:mousedown a:pointerup a:mouseup a:click a:dblclick");
    // A captured pointer stays with its element while the button is held.
    CHECK(run("a.setPointerCapture(1); a.hasPointerCapture(1)") == "false");
    CHECK(run("a.addEventListener('pointerdown', function (e) { a.setPointerCapture(e.pointerId); got.push(a.hasPointerCapture(1)); }, {once: true}); 1") == "1");
    CHECK(mouse(Kind::Down, "a", 1, 2, 1) && mouse(Kind::Move, "b", 40, 50, 1));
    CHECK(run("take()") == "a:pointerdown true a:mousedown a:gotpointercapture a:pointermove");
    CHECK(mouse(Kind::Up, "b", 40, 50, 0));
    CHECK(run("take()") == "a:pointerup a:mouseup a:lostpointercapture");
    CHECK(mouse(Kind::Move, "b", 40, 50, 0) && run("take()") == "a:pointerout<b b:pointerover<a b:pointerenter<a a:mouseout<b b:pointermove b:mousemove");
    CHECK(run("var r; try { a.setPointerCapture(7) } catch (e) { r = e.name } r") == "NotFoundError");
    CHECK(run("var r; try { document.createElement('b').setPointerCapture(1) } catch (e) { r = e.name } r") == "InvalidStateError");
    // The numbers.
    CHECK(run("b.addEventListener('mousemove', function (e) { got = [[e.clientX, e.clientY, e.pageY, e.movementX, e.movementY, e.buttons, e.button, e instanceof MouseEvent].join()]; }); take(); 1") == "1");
    CHECK(mouse(Kind::Move, "b", 43, 49, 0) && run("take()") == "43,49,49,3,-1,0,0,true");
    // A prevented press leaves the focus where it is; a prevented pointerdown also stops the mouse events until the release.
    page.click(serial("i"), 0, 0);
    CHECK(run("document.activeElement.id") == "i");
    CHECK(run("n.addEventListener('mousedown', function (e) { e.preventDefault() }); watch('n', 'mousedown mouseup pointerup click'); 1") == "1");
    CHECK(!mouse(Kind::Down, "n", 1, 90, 1) && mouse(Kind::Up, "n", 1, 90, 0));
    page.click(serial("n"), 1, 90);
    CHECK(run("take()").find("n:mousedown n:pointerup n:mouseup n:click") != std::string::npos && run("document.activeElement.id") == "i");
    CHECK(run("n.addEventListener('pointerdown', function (e) { e.preventDefault() }); take(); 1") == "1");
    CHECK(mouse(Kind::Down, "n", 1, 90, 1) && mouse(Kind::Up, "n", 1, 90, 0) && run("take()") == "n:pointerup");
    // Off the page; and an element that goes away in its own listener.
    CHECK(mouse(Kind::Move, "a", 1, 2, 0) && run("take(); 1") == "1");
    CHECK(mouse(Kind::Leave, nullptr, 0, 0, 0) && run("take()") == "a:pointerout o:pointerleave a:mouseout o:mouseleave");
    CHECK(run("b.addEventListener('pointerover', function () { b.remove() }); 1") == "1");
    CHECK(mouse(Kind::Move, "b", 3, 3, 0) && mouse(Kind::Move, "a", 3, 3, 0) && page.errors() == 0);
  }
  CHECK(a.live == 0);
}

static void test_clicks_and_resize() {
  TestAllocator a;
  {
    FakeEnvironment env(a);
    MediaEnvironment media;
    Page page(a, env, "http://example.com/dir/index.html", media, true);
    page.load("<html><body><p id=p>click <a id=l href='/go?x=1'>me</a> <a id=b href='#top'>hash</a> <a id=j href=\"javascript:window.js = 1\">js</a> <b id=t>toggle</b></p>"
              "<script>var seen = []; document.getElementById('t').addEventListener('click', function(e) { seen.push('t'); e.target.textContent = 'toggled'; });"
              "document.getElementById('p').addEventListener('click', function(e) { seen.push('p:' + e.target.id + ':' + e.clientX + ',' + e.clientY) });\n"
              "document.getElementById('l').addEventListener('click', function(e) { if (window.block) e.preventDefault() });\n"
              "window.addEventListener('resize', function(e) { console.log('resize', innerWidth) }); matchMedia('(max-width: 500px)').addListener(function(m) { console.log('mq', m.matches, m.media) });</script></body></html>");
    HtmlDocument doc(a);
    page.render(&doc);
    uint32_t link_node = 0, toggle_node = 0;
    for (uint64_t i = 0; i < doc.run_count(); ++i) {
      if (doc.run_text(i) == StringView("me")) link_node = doc.run(i).node;
      if (doc.run_text(i) == StringView("toggle")) toggle_node = doc.run(i).node;
    }
    CHECK(link_node != 0 && toggle_node != 0 && doc.run(0).node != 0);
    page.click(link_node, 5, 6);
    CHECK(env.navigations.size() == 1 && env.navigations[0] == "http://example.com/go?x=1");
    page.click(toggle_node, 1, 2);
    CHECK(page.changed());
    page.render(&doc);
    CHECK(page_text(page).find("toggled") != std::string::npos);
    CHECK(env.navigations.size() == 1);
    // preventDefault stops the link
    page.document();
    // resize: the window's listener, matchMedia's listener, the page asks to be drawn again
    MediaEnvironment narrow = media;
    narrow.width = 400;
    page.set_media(narrow);
    const std::string log(page.log().data(), page.log().size());
    CHECK(log.find("resize 400\n") != std::string::npos && log.find("mq true (max-width: 500px)\n") != std::string::npos);
    page.set_media(media);
    CHECK(std::string(page.log().data(), page.log().size()).find("mq false") != std::string::npos);
  }
  CHECK(a.live == 0);
  {   // scripts off: a click still follows the link
    FakeEnvironment env(a);
    MediaEnvironment media;
    Page page(a, env, "http://example.com/dir/index.html", media, false);
    page.load("<html><body><a href='x.html'>l</a><a href='#h'>h</a><script>console.log('no')</script></body></html>");
    HtmlDocument doc(a);
    page.render(&doc);
    page.click(doc.run(0).node, 0, 0);
    CHECK(env.navigations.size() == 1 && env.navigations[0] == "http://example.com/dir/x.html" && page.log().empty() && !page.scripting());
    page.click(doc.run(1).node, 0, 0);
    CHECK(env.hashes.size() == 1 && env.hashes[0] == "#h");
  }
  {   // preventDefault stops a link; checkboxes toggle
    FakeEnvironment env(a);
    MediaEnvironment media;
    Page page(a, env, "http://example.com/", media, true);
    page.load("<html><body><a id=l href=/x>l</a><input type=checkbox id=c><script>document.getElementById('l').addEventListener('click', function(e) { e.preventDefault(); console.log('stopped') });"
              "document.getElementById('c').addEventListener('change', function() { console.log('changed ' + this.checked) })</script></body></html>");
    page.click(page.document().element_by_id("l")->serial, 0, 0);
    CHECK(env.navigations.empty());
    page.click(page.document().element_by_id("c")->serial, 0, 0);
    page.click(page.document().element_by_id("c")->serial, 0, 0);
    CHECK(std::string(page.log().data(), page.log().size()) == "stopped\nchanged true\nchanged false\n");
    page.click(9999, 0, 0);
  }
  CHECK(a.live == 0);
}

// A page in another encoding: document.characterSet, and the query of a URL it writes is made in that encoding.
static void test_document_encoding() {
  TestAllocator a;
  auto run = [&](dom::Encoding e, const char* script) {
    std::string out;
    {
      FakeEnvironment env(a);
      MediaEnvironment media;
      Page page(a, env, "https://example.com/dir/page.html", media, true);
      page.set_character_set(e);
      page.load((std::string("<html><body><script>") + script + "</script></body></html>").c_str());
      out = std::string(page.log().data(), page.log().size());
      if (!out.empty() && out.back() == '\n') out.pop_back();
    }
    return out;
  };
  const char* probe = "var a = document.createElement('a'); a.href = '/x?q=\u3000\u2603&r=ab#\u3000'; console.log(document.characterSet, document.inputEncoding, a.search, a.hash, a.pathname)";
  CHECK(run(dom::Encoding::Big5, probe) == "Big5 Big5 ?q=%A1@%26%239731%3B&r=ab #%E3%80%80 /x");
  CHECK(run(dom::Encoding::Utf8, probe) == "UTF-8 UTF-8 ?q=%E3%80%80%E2%98%83&r=ab #%E3%80%80 /x");
  CHECK(run(dom::Encoding::Utf16Le, probe).find("?q=%E3%80%80") != std::string::npos);   // (a page in UTF-16 makes URLs in UTF-8)
  CHECK(run(dom::Encoding::ShiftJis, "var l = document.createElement('a'); l.href = '?\u3053'; console.log(l.search, new URL('http://x/?\u3053').search)") == "?%82%B1 ?%E3%81%93");   // (the URL API always uses UTF-8)
  CHECK(a.live == 0);
}

static void test_external_and_errors() {
  {   // as many scripts as a real page has (a Next.js home page loads about 40), and the handler properties scripts wrap are accessors of their interface
    TestAllocator a;
    {
      FakeEnvironment env(a);
      std::string head;
      for (int i = 0; i < 40; ++i) {
        const std::string name = "s" + std::to_string(i) + ".js";
        env.files["http://example.com/" + name] = "window.count = (window.count || 0) + 1;";
        head += "<script async src=" + name + "></script>";
      }
      MediaEnvironment media;
      Page page(a, env, "http://example.com/", media, true);
      page.load((std::string("<html><head>") + head + "</head><body><script>console.log(window.count)</script></body></html>").c_str());
      CHECK(env.fetched.size() == 40);
    }
    {
      FakeEnvironment env(a);
      MediaEnvironment media;
      Page page(a, env, "http://example.com/", media, true);
      page.load("<html><body><script>var d = Object.getOwnPropertyDescriptor(HTMLElement.prototype, 'onerror'); var x = Object.getOwnPropertyDescriptor(XMLHttpRequestEventTarget.prototype, 'onload');"
                "var s = document.createElement('script'); var f = function () {}; d.set.call(s, f);"
                "console.log(typeof d.get, typeof d.set, typeof x.set, typeof Object.getOwnPropertyDescriptor(XMLHttpRequest.prototype, 'onreadystatechange').set, s.onerror === f, document.createElement('p').onclick);</script></body></html>");
      CHECK(std::string(page.log().data(), page.log().size()) == "function function function function true null\n");
    }
  }
  TestAllocator a;
  {
    FakeEnvironment env(a);
    env.files["http://example.com/dir/a.js"] = "console.log('a.js'); document.write('<b id=fromjs>x</b>'); var shared = 5;";
    env.files["http://example.com/b.js"] = "console.log('b.js', shared)";
    MediaEnvironment media;
    Page page(a, env, "http://example.com/dir/page.html", media, true);
    page.load("<html><head><script src=a.js></script></head><body><script src='/b.js'></script><script src=missing.js></script><script>console.log(document.getElementById('fromjs').textContent)</script></body></html>");
    CHECK(std::string(page.log().data(), page.log().size()) == "a.js\nb.js 5\nx\n");
    CHECK(env.fetched.size() == 3 && page.errors() == 0);
  }
  {   // defer: after the whole page is read, in the order of the page, before DOMContentLoaded; async and inline scripts do not wait for it
    FakeEnvironment env(a);
    env.files["http://example.com/one.js"] = "console.log('one', typeof later, document.readyState, document.currentScript.id, !!document.getElementById('end')); document.write('<b id=no>x</b>');";
    env.files["http://example.com/two.js"] = "console.log('two', typeof later, document.getElementById('no'));";
    env.files["http://example.com/now.js"] = "console.log('now');";
    MediaEnvironment media;
    Page page(a, env, "http://example.com/", media, true);
    page.load("<html><head><script id=s1 src=one.js defer></script><script src=two.js defer></script><script src=now.js async defer></script><script defer>console.log('inline'); var later = 1; document.addEventListener('DOMContentLoaded', function () { console.log('ready'); });</script></head>"
              "<body><p id=end>x</p></body></html>");
    CHECK(std::string(page.log().data(), page.log().size()) == "now\ninline\none number interactive s1 true\ntwo number null\nready\n" && page.errors() == 0);
    FakeEnvironment only(a);      // (nothing else starts the script engine here)
    only.files["http://example.com/only.js"] = "console.log('only');";
    Page alone(a, only, "http://example.com/", media, true);
    alone.load("<html><head><script src=only.js defer></script></head><body></body></html>");
    CHECK(std::string(alone.log().data(), alone.log().size()) == "only\n");
  }
  {   // a script that fails to compile, one that loops forever, and an on* attribute that throws
    FakeEnvironment env(a);
    MediaEnvironment media;
    Page page(a, env, "http://example.com/", media, true);
    page.load("<html><body><script>var = ;</script><script>while (true) {}</script><script>console.log('alive')</script><p id=p onclick=\"nothing.here()\">x</p></body></html>");
    page.click(page.document().element_by_id("p")->serial, 0, 0);
    const std::string log(page.log().data(), page.log().size());
    CHECK(page.errors() >= 3 && log.find("alive\n") != std::string::npos && log.find("SyntaxError") != std::string::npos && log.find("ran too long") != std::string::npos && log.find("nothing is not defined") != std::string::npos);
  }
  CHECK(a.live == 0);
}


// ES modules in a page: <script type=module> (inline and src) run after parsing and before DOMContentLoaded, in order; imports are fetched relative to the
// importing module, import maps apply, a module is evaluated once, dynamic import() works, nomodule scripts are skipped.
static void test_modules() {
  TestAllocator a;
  {
    FakeEnvironment env(a);
    env.net.answers["GET https://app.example/dir/lib.js"] = {200, "Content-Type: text/javascript\r\n", "import { twice } from './util.js'; export const lib = twice(21); console.log('lib.js');"};
    env.net.answers["GET https://app.example/dir/util.js"] = {200, "Content-Type: text/javascript\r\n", "export function twice(n) { return n * 2; } console.log('util.js');"};
    env.net.answers["GET https://app.example/dir/mapped.js"] = {200, "Content-Type: text/javascript\r\n", "export default 'mapped'; console.log('mapped.js', import.meta.url);"};
    MediaEnvironment media;
    Page page(a, env, "https://app.example/dir/page.html", media, true);
    page.load("<html><head><script type=importmap>{\"imports\": {\"m\": \"./mapped.js\"}}</script></head><body>"
              "<script>console.log('classic 1'); document.addEventListener('DOMContentLoaded', function () { console.log('DOMContentLoaded'); });</script>"
              "<script type=module>import { lib } from './lib.js'; import m from 'm'; console.log('inline module', lib, m);</script>"
              "<script type=module src=lib.js></script>"
              "<script nomodule>console.log('nomodule must not run')</script>"
              "<script>console.log('classic 2')</script>"
              "<script type=module>const ns = await import('./util.js'); console.log('dynamic', ns.twice(4), typeof import.meta.url);</script>"
              "</body></html>");
    page.run_due_timers(1e12);
    const std::string log(page.log().data(), page.log().size());
    if (log != "classic 1\nclassic 2\nutil.js\nlib.js\nmapped.js https://app.example/dir/mapped.js\ninline module 42 mapped\ndynamic 8 string\nDOMContentLoaded\n") printf("   modules logged: %s\n", log.c_str());
    CHECK(log == "classic 1\nclassic 2\nutil.js\nlib.js\nmapped.js https://app.example/dir/mapped.js\ninline module 42 mapped\ndynamic 8 string\nDOMContentLoaded\n");
    CHECK(page.errors() == 0);
  }
  CHECK(a.live == 0);
}

// A classic <script src> that script puts into the document is fetched like the parser's: in no-cors mode, so another site's script that sends no
// Access-Control-Allow-Origin still runs (YouTube loads Google's BotGuard interpreter from www.google.com that way, and waits for it before it opens a
// video). With a crossorigin attribute the CORS rules apply; a script that cannot be fetched fires error.
static void test_inserted_classic_scripts() {
  TestAllocator a;
  {
    FakeEnvironment env(a);
    const char* bg = "window.bg = 'ran'; console.log('bg.js');";
    for (const char* address : {"https://cdn.other/bg.js", "https://cdn.other/bg.js?cors"}) {
      env.files[address] = bg;   // (what the parser's way of fetching gets)
      env.net.answers[std::string("GET ") + address] = {200, "Content-Type: text/javascript\r\n", bg};   // (and fetch/XMLHttpRequest: no Access-Control-Allow-Origin)
    }
    env.files["https://app.example/dir/same.js"] = "console.log('same.js');";
    env.net.answers["GET https://app.example/dir/same.js"] = {200, "Content-Type: text/javascript\r\n", "console.log('same.js');"};
    MediaEnvironment media;
    Page page(a, env, "https://app.example/dir/page.html", media, true);
    page.load("<html><head></head><body><script>"
              "function add(src, cors, name) { var s = document.createElement('script'); s.src = src; if (cors) s.setAttribute('crossorigin', 'anonymous');"
              "  s.onload = function () { console.log(name, 'load', window.bg); }; s.onerror = function () { console.log(name, 'error'); }; document.head.appendChild(s); }"
              "add('https://cdn.other/bg.js', false, 'cross');"
              "add('https://cdn.other/bg.js?cors', true, 'cors');"
              "add('same.js', false, 'same');"
              "add('https://cdn.other/missing.js', false, 'missing');"
              "</script></body></html>");
    for (int round = 0; round < 8; ++round) page.run_due_timers(1e18);   // (an inserted script is fetched and run from a timer)
    const std::string log(page.log().data(), page.log().size());
    const char* expected = "bg.js\ncross load ran\ncors error\nsame.js\nsame load ran\nmissing error\n";
    if (log != expected) printf("   inserted scripts logged: %s\n", log.c_str());
    CHECK(log == expected);
  }
  CHECK(a.live == 0);
}

// --- Pictures, videos and canvases --------------------------------------------------------------------------------------------------

static std::string make_picture(TestAllocator& a, uint32_t w, uint32_t h, uint32_t color, media::ImageFormat format = media::ImageFormat::Png) {
  media::Image image(a);
  image.create(w, h);
  for (uint32_t i = 0; i < w * h; ++i) image.frame(0)[i] = color;
  ByteBuffer bytes(a);
  media::encode_image(image, format, 90, &bytes);
  return std::string(reinterpret_cast<const char*>(bytes.view().data()), bytes.size());
}

struct Surface32 {
  Surface32(TestAllocator& a, uint32_t w, uint32_t h, uint32_t fill = 0xFFFFFFFFu) : alloc(a), width(w), height(h) {
    pixels = allocate_view<uint32_t>(a, uint64_t{w} * h);
    pixels.fill(fill);
    surface.pixels = pixels;
    surface.width = w;
    surface.height = h;
    surface.pitch = w;
  }
  ~Surface32() { release_view(alloc, pixels); }
  uint32_t at(int x, int y) const { return pixels[static_cast<uint64_t>(y) * width + static_cast<uint64_t>(x)]; }
  TestAllocator& alloc;
  uint32_t width, height;
  ArrayView<uint32_t> pixels;
  graphics::Surface surface;
};

static const Run* find_object(const HtmlDocument& doc, ObjectKind kind, uint32_t which = 0) {
  for (uint64_t i = 0; i < doc.run_count(); ++i)
    if (doc.run(i).object == static_cast<uint8_t>(kind) && which-- == 0) return &doc.run(i);
  return nullptr;
}

static void test_images() {
  TestAllocator a;
  {
    FakeEnvironment env(a);
    env.blobs["http://example.com/red.png"] = make_picture(a, 40, 20, 0xFFFF0000u);
    env.blobs["http://example.com/big.png"] = make_picture(a, 800, 400, 0xFF00FF00u);
    env.blobs["http://example.com/small.png"] = make_picture(a, 10, 10, 0xFF0000FFu);
    env.blobs["http://example.com/2x.png"] = make_picture(a, 20, 20, 0xFFFFFF00u);
    env.blobs["http://example.com/photo.jpg"] = make_picture(a, 32, 32, 0xFF808080u, media::ImageFormat::Jpeg);
    MediaEnvironment media;
    media.width = 640;
    Page page(a, env, "http://example.com/", media, true);
    page.load("<html><body><p>before</p><img id=r src=red.png alt='Red'><p>after <img id=s src=small.png> inline</p>"
              "<img id=m src=missing.png alt='No picture'><img id=b src=big.png><img id=j src=photo.jpg width=16 height=16>"
              "<img id=w src=red.png width=80><img id=h src=red.png height=10><img id=sx src=red.png style='width:30px;height:60px'>"
              "<script>['r', 'm', 's'].forEach(function(id) { var i = document.getElementById(id); i.addEventListener('load', function() { console.log(id + ' load ' + this.naturalWidth + 'x' + this.naturalHeight) }); i.addEventListener('error', function() { console.log(id + ' error') }); });"
              "console.log(document.getElementById('r').complete, document.getElementById('r').naturalWidth)</script></body></html>");
    HtmlDocument doc(a);
    page.render(&doc);
    std::string log(page.log().data(), page.log().size());
    CHECK(log.find("false 0") != std::string::npos || log.find("true 0") != std::string::npos);   // (not fetched yet when the script ran)
    CHECK(env.fetched.size() >= 5);
    const Run* red = find_object(doc, ObjectKind::Image, 0);
    CHECK(red && red->object_w == 40 && red->object_h == 20);
    // a picture that is missing shows its alternative text
    bool alt = false;
    for (uint64_t i = 0; i < doc.run_count(); ++i) alt = alt || doc.run_text(i) == StringView("[No picture]");
    CHECK(alt);
    // sizes: attributes, style, one given, none
    const Run* small = find_object(doc, ObjectKind::Image, 1);
    CHECK(small && small->object_w == 10 && small->object_h == 10);
    const Run* big = find_object(doc, ObjectKind::Image, 2);
    CHECK(big && big->object_w == 800 && big->object_h == 400);
    const Run* jpg = find_object(doc, ObjectKind::Image, 3);
    CHECK(jpg && jpg->object_w == 16 && jpg->object_h == 16);
    const Run* wide = find_object(doc, ObjectKind::Image, 4);
    CHECK(wide && wide->object_w == 80 && wide->object_h == 40);
    const Run* high = find_object(doc, ObjectKind::Image, 5);
    CHECK(high && high->object_w == 20 && high->object_h == 10);
    const Run* styled = find_object(doc, ObjectKind::Image, 6);
    CHECK(styled && styled->object_w == 30 && styled->object_h == 60);
    // the layout: a tall picture takes lines of its own, shrunk to the line; a small one stands in the text
    PageLayout layout(a);
    layout.build(doc, 40);   // 320 pixels wide
    uint32_t rows_of_big = 0, big_w = 0, big_h = 0;
    for (uint32_t line = 0; line < layout.line_count(); ++line)
      for (uint32_t p = layout.first_piece(line); p < layout.end_piece(line); ++p) {
        const Piece& piece = layout.piece(p);
        if (&doc.run(piece.run) == big) {
          ++rows_of_big;
          big_w = piece.px_w;
          big_h = piece.px_h;
          CHECK(piece.from == rows_of_big - 1 && piece.column == 0);
        }
      }
    CHECK(big_w == 320 && big_h == 160 && rows_of_big == 10);
    bool inline_with_text = false;
    for (uint32_t line = 0; line < layout.line_count(); ++line) {
      bool has_object = false, has_text = false;
      for (uint32_t p = layout.first_piece(line); p < layout.end_piece(line); ++p) {
        if (doc.run(layout.piece(p).run).object) has_object = true;
        else if (doc.run_text(layout.piece(p).run).size() > 0) has_text = true;
      }
      inline_with_text = inline_with_text || (has_object && has_text);
    }
    CHECK(inline_with_text);   // (the 10x10 picture is one line high)
    // drawn: the pictures show where they are put, scaled to fit
    Surface32 target(a, 400, 300);
    graphics::SoftwareRenderer2D renderer(target.surface);
    page.objects().paint_object(renderer, red->node, ObjectKind::Image, 20, 30, 40, 20, Rect2D{0, 0, 400, 300});
    CHECK(target.at(20, 30) == 0xFFFF0000u && target.at(59, 49) == 0xFFFF0000u && target.at(60, 30) == 0xFFFFFFFFu && target.at(19, 30) == 0xFFFFFFFFu);
    page.objects().paint_object(renderer, big->node, ObjectKind::Image, 100, 100, 160, 80, Rect2D{0, 0, 400, 300});
    CHECK(target.at(100, 100) == 0xFF00FF00u && target.at(259, 179) == 0xFF00FF00u && target.at(260, 100) == 0xFFFFFFFFu);
    page.objects().paint_object(renderer, big->node, ObjectKind::Image, 300, 200, 160, 80, Rect2D{0, 0, 400, 300});   // (clipped by the target)
    CHECK(target.at(399, 279) == 0xFF00FF00u && target.at(399, 280) == 0xFFFFFFFFu);
    // events: the pictures that came fire load, the one that did not fires error
    log.assign(page.log().data(), page.log().size());
    CHECK(log.find("r load 40x20") != std::string::npos && log.find("s load 10x10") != std::string::npos && log.find("m error") != std::string::npos);
    // nothing is fetched twice
    const size_t fetched = env.fetched.size();
    page.render(&doc);
    CHECK(env.fetched.size() == fetched);
  }
  CHECK(a.live == 0);
  {   // srcset, <picture>, data: addresses, and pictures made by scripts
    FakeEnvironment env(a);
    env.blobs["http://example.com/1x.png"] = make_picture(a, 10, 10, 0xFF111111u);
    env.blobs["http://example.com/2x.png"] = make_picture(a, 20, 20, 0xFF222222u);
    env.blobs["http://example.com/s.png"] = make_picture(a, 30, 30, 0xFF333333u);
    env.blobs["http://example.com/l.png"] = make_picture(a, 60, 60, 0xFF444444u);
    env.blobs["http://example.com/wide.png"] = make_picture(a, 7, 7, 0xFF555555u);
    env.blobs["http://example.com/dyn.png"] = make_picture(a, 12, 6, 0xFF666666u);
    MediaEnvironment media;
    media.width = 500;
    Page page(a, env, "http://example.com/", media, true);
    const std::string png_1x1 = "iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAYAAAAfFcSJAAAADUlEQVR42mP8z8BQDwAEhQGAhKmMIQAAAABJRU5ErkJggg==";
    std::string html = "<html><body><img src=1x.png srcset='1x.png 1x, 2x.png 2x'><img srcset='s.png 300w, l.png 800w' sizes=100vw>"
                       "<picture><source media='(min-width: 900px)' srcset=wide.png><source type='image/avif' srcset=x.avif><img src=1x.png></picture>"
                       "<img src='data:image/png;base64," + png_1x1 + "'>"
                       "<script>var im = new Image(); im.onload = function() { console.log('dyn', im.width, im.height, im.complete); document.body.appendChild(im) }; im.src = 'dyn.png'; console.log(im.complete, im.currentSrc);</script></body></html>";
    page.load(html.c_str());
    HtmlDocument doc(a);
    page.render(&doc);
    const Run* r0 = find_object(doc, ObjectKind::Image, 0);
    CHECK(r0 && r0->object_w == 10);                    // the display is 1x
    const Run* r1 = find_object(doc, ObjectKind::Image, 1);
    CHECK(r1 && r1->object_w == 60);                    // 800w is the first one wider than 500
    const Run* r2 = find_object(doc, ObjectKind::Image, 2);
    CHECK(r2 && r2->object_w == 10);                    // the wide source does not apply, avif is not a type
    const Run* r3 = find_object(doc, ObjectKind::Image, 3);
    CHECK(r3 && r3->object_w == 1 && r3->object_h == 1);
    std::string log(page.log().data(), page.log().size());
    CHECK(log.find("false \n") != std::string::npos || log.find("false http") != std::string::npos || log.find("false") == 0);
    CHECK(log.find("dyn 12 6 true") != std::string::npos);
    page.render(&doc);   // (the script put it in the page)
    CHECK(find_object(doc, ObjectKind::Image, 4) != nullptr);
  }
  CHECK(a.live == 0);
  {   // an animated picture shows its frames in turn
    FakeEnvironment env(a);
    media::Image anim(a);
    anim.create(8, 8, 2);
    for (uint32_t i = 0; i < 64; ++i) {
      anim.frame(0)[i] = 0xFFFF0000u;
      anim.frame(1)[i] = 0xFF0000FFu;
    }
    anim.set_delay_ms(0, 100);
    anim.set_delay_ms(1, 100);
    ByteBuffer bytes(a);
    CHECK(media::encode_gif(anim, &bytes));
    env.blobs["http://example.com/a.gif"] = std::string(reinterpret_cast<const char*>(bytes.view().data()), bytes.size());
    MediaEnvironment media;
    Page page(a, env, "http://example.com/", media, true);
    page.load("<html><body><img src=a.gif></body></html>");
    HtmlDocument doc(a);
    page.render(&doc);
    const Run* run = find_object(doc, ObjectKind::Image);
    CHECK(run && page.objects().animating());
    Surface32 target(a, 20, 20);
    graphics::SoftwareRenderer2D renderer(target.surface);
    page.step_objects(static_cast<double>(env.clock));
    page.objects().paint_object(renderer, run->node, ObjectKind::Image, 0, 0, 8, 8, Rect2D{0, 0, 20, 20});
    const uint32_t first = target.at(2, 2);
    uint32_t nodes[4];
    page.take_visual_changes(ArrayView<uint32_t>(nodes, 4));   // (what loading changed)
    page.step_objects(static_cast<double>(env.clock + 150));
    CHECK(page.take_visual_changes(ArrayView<uint32_t>(nodes, 4)) == 1 && nodes[0] == run->node);   // its next frame: the picture alone changed
    page.objects().paint_object(renderer, run->node, ObjectKind::Image, 0, 0, 8, 8, Rect2D{0, 0, 20, 20});
    CHECK(first != target.at(2, 2) && (first == 0xFFFF0000u || first == 0xFF0000FFu));
    double due;
    CHECK(page.next_timer(&due));   // it asks to be looked at again
  }
  CHECK(a.live == 0);
}

static std::string page_log(Page& page) {
  std::string out(page.log().data(), page.log().size());
  if (!out.empty() && out.back() == '\n') out.pop_back();
  for (size_t p = 0; (p = out.find("\n", p)) != std::string::npos;) {
    out.replace(p, 1, " | ");
    p += 3;
  }
  return out;
}

// Runs a script in a page that has a 100 x 60 canvas called c, and returns what it logged.
static std::string canvas_script(const char* script, uint32_t* canvas_node = nullptr, std::string* data_out = nullptr) {
  TestAllocator a;
  std::string out;
  {
    FakeEnvironment env(a);
    env.blobs["http://example.com/p.png"] = make_picture(a, 4, 4, 0xFF00FF00u);
    MediaEnvironment media;
    Page page(a, env, "http://example.com/", media, true);
    std::string html = std::string("<html><body><canvas id=c width=100 height=60></canvas><img id=pic src=p.png><script>var c = document.getElementById('c'); var ctx = c.getContext('2d'); ") + script +
                       "</script></body></html>";
    page.load(html.c_str());
    HtmlDocument doc(a);
    page.render(&doc);
    out = page_log(page);
    const Run* run = find_object(doc, ObjectKind::Canvas);
    if (run && canvas_node) *canvas_node = run->node;
    if (run && data_out) {
      Surface32 target(a, 100, 60, 0xFFFFFFFFu);
      graphics::SoftwareRenderer2D renderer(target.surface);
      page.objects().paint_object(renderer, run->node, ObjectKind::Canvas, 0, 0, 100, 60, Rect2D{0, 0, 100, 60});
      data_out->assign(reinterpret_cast<const char*>(target.pixels.data()), 100 * 60 * 4);
    }
  }
  CHECK(a.live == 0);
  if (getenv("SHOWLOG")) printf("SCRIPT %s\n  => %s\n", script, out.c_str());
  return out;
}

static uint32_t shown_pixel(const std::string& data, int x, int y) {
  uint32_t v;
  memcpy(&v, data.data() + (static_cast<size_t>(y) * 100 + static_cast<size_t>(x)) * 4, 4);
  return v;
}

// Runs a script in a page with a 64 x 64 canvas called c (no 2D context made), and returns what it logged. Promise callbacks run before the page is looked at.
static std::string gl_script(const char* script) {
  TestAllocator a;
  std::string out;
  {
    FakeEnvironment env(a);
    MediaEnvironment media;
    Page page(a, env, "http://example.com/", media, true);
    std::string html = std::string("<html><body><canvas id=c width=64 height=64></canvas><script>var c = document.getElementById('c'); ") + script + "</script></body></html>";
    page.load(html.c_str());
    HtmlDocument doc(a);
    page.render(&doc);
    page.run_due_timers(env.clock + 10);
    out = page_log(page);
  }
  CHECK(a.live == 0);
  if (getenv("SHOWLOG")) printf("SCRIPT %s\n  => %s\n", script, out.c_str());
  return out;
}

static const char* kGlHeader =
    "var gl = c.getContext('webgl'); function sh(t, s) { var o = gl.createShader(t); gl.shaderSource(o, s); gl.compileShader(o); if (!gl.getShaderParameter(o, gl.COMPILE_STATUS)) console.log('shader: ' + gl.getShaderInfoLog(o)); return o; } "
    "function prog(vs, fs) { var p = gl.createProgram(); gl.attachShader(p, sh(gl.VERTEX_SHADER, vs)); gl.attachShader(p, sh(gl.FRAGMENT_SHADER, fs)); gl.linkProgram(p); if (!gl.getProgramParameter(p, gl.LINK_STATUS)) console.log('link: ' + gl.getProgramInfoLog(p)); return p; } "
    "function pix(x, y) { var px = new Uint8Array(4); gl.readPixels(x, y, 1, 1, gl.RGBA, gl.UNSIGNED_BYTE, px); return px[0] + ',' + px[1] + ',' + px[2] + ',' + px[3]; } "
    "function tri(p, name) { var b = gl.createBuffer(); gl.bindBuffer(gl.ARRAY_BUFFER, b); gl.bufferData(gl.ARRAY_BUFFER, new Float32Array([-1,-1, 1,-1, -1,1]), gl.STATIC_DRAW); var l = gl.getAttribLocation(p, name); gl.enableVertexAttribArray(l); gl.vertexAttribPointer(l, 2, gl.FLOAT, false, 0, 0); } ";

static void test_webgl() {
  const std::string head = kGlHeader;
  // the context, its identity and the parameters
  CHECK(gl_script("var gl = c.getContext('webgl'); console.log(typeof gl, gl === c.getContext('webgl'), c.getContext('2d'), c.getContext('webgl2'), gl.canvas === c, gl.drawingBufferWidth, gl.drawingBufferHeight, gl.getError(), gl instanceof WebGLRenderingContext, gl.getParameter(gl.MAX_TEXTURE_SIZE) > 1024, gl.getParameter(gl.VERSION).indexOf('WebGL 1.0'), gl.TRIANGLES, WebGLRenderingContext.FLOAT, gl.getContextAttributes().alpha)") ==
        "object true null null true 64 64 0 true true 0 4 5126 true");
  CHECK(gl_script("var g2 = c.getContext('webgl2'); console.log(g2 instanceof WebGL2RenderingContext, g2 instanceof WebGLRenderingContext, g2.TEXTURE_3D, g2.getParameter(g2.VERSION).indexOf('WebGL 2.0'), c.getContext('webgl'))") == "true true 32879 0 null");
  // draw a triangle, read it back, see it through the canvas
  CHECK(gl_script((head + "var p = prog('attribute vec2 pos; void main() { gl_Position = vec4(pos, 0.0, 1.0); }', 'precision mediump float; uniform vec4 col; void main() { gl_FragColor = col; }'); gl.useProgram(p); tri(p, 'pos'); "
                  "gl.uniform4f(gl.getUniformLocation(p, 'col'), 0, 1, 0, 1); gl.clearColor(0, 0, 0.5, 1); gl.clear(gl.COLOR_BUFFER_BIT); gl.drawArrays(gl.TRIANGLES, 0, 3); console.log(pix(5, 5), pix(60, 60), gl.getError(), gl.getProgramParameter(p, gl.ACTIVE_UNIFORMS), gl.getActiveUniform(p, 0).name, gl.getActiveUniform(p, 0).type === gl.FLOAT_VEC4); "
                  "Promise.resolve().then(function () { var d = document.createElement('canvas'); d.width = 64; d.height = 64; var x = d.getContext('2d'); x.drawImage(c, 0, 0); var a = x.getImageData(5, 58, 1, 1).data; var b = x.getImageData(60, 5, 1, 1).data; console.log(a[0], a[1], a[2], b[0], b[1], b[2], c.toDataURL().slice(0, 15)); });").c_str()) ==
        "0,255,0,255 0,0,128,255 0 1 col true | 0 255 0 0 0 128 data:image/png;");
  // errors: a bad enum, an operation in the wrong state
  CHECK(gl_script((head + "gl.bindBuffer(12345, null); console.log(gl.getError(), gl.getError()); gl.useProgram(null); gl.drawArrays(gl.TRIANGLES, 0, 3); console.log(gl.getError()); gl.enable(0); console.log(gl.getError(), gl.getShaderPrecisionFormat(gl.FRAGMENT_SHADER, gl.HIGH_FLOAT).precision);").c_str()) ==
        "1280 0 | 1282 | 1280 23");
  // a shader that does not compile, and one that does not link
  CHECK(gl_script((head + "var s = gl.createShader(gl.VERTEX_SHADER); gl.shaderSource(s, 'void main() { gl_Position = vec4(undefinedName); }'); gl.compileShader(s); console.log(gl.getShaderParameter(s, gl.COMPILE_STATUS), gl.getShaderInfoLog(s).indexOf('undeclared') >= 0);").c_str()).find("false true") != std::string::npos);
  // textures: upload, sample with nearest filtering, mipmaps, a canvas as the source
  CHECK(gl_script((head + "var p = prog('attribute vec2 pos; varying vec2 uv; void main() { uv = pos * 0.5 + 0.5; gl_Position = vec4(pos, 0.0, 1.0); }', 'precision mediump float; uniform sampler2D tex; varying vec2 uv; void main() { gl_FragColor = texture2D(tex, uv); }'); gl.useProgram(p); "
                  "var b = gl.createBuffer(); gl.bindBuffer(gl.ARRAY_BUFFER, b); gl.bufferData(gl.ARRAY_BUFFER, new Float32Array([-1,-1, 1,-1, 1,1, -1,-1, 1,1, -1,1]), gl.STATIC_DRAW); var l = gl.getAttribLocation(p, 'pos'); gl.enableVertexAttribArray(l); gl.vertexAttribPointer(l, 2, gl.FLOAT, false, 0, 0); "
                  "var t = gl.createTexture(); gl.bindTexture(gl.TEXTURE_2D, t); gl.texImage2D(gl.TEXTURE_2D, 0, gl.RGBA, 2, 2, 0, gl.RGBA, gl.UNSIGNED_BYTE, new Uint8Array([255,0,0,255, 0,255,0,255, 0,0,255,255, 255,255,255,255])); "
                  "gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_MIN_FILTER, gl.NEAREST); gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_MAG_FILTER, gl.NEAREST); gl.uniform1i(gl.getUniformLocation(p, 'tex'), 0); gl.drawArrays(gl.TRIANGLES, 0, 6); "
                  "console.log(pix(10, 10), pix(50, 10), pix(10, 50), pix(50, 50), gl.getError()); "
                  "var src = document.createElement('canvas'); src.width = 2; src.height = 2; var sx = src.getContext('2d'); sx.fillStyle = '#ff00ff'; sx.fillRect(0, 0, 2, 2); gl.texImage2D(gl.TEXTURE_2D, 0, gl.RGBA, gl.RGBA, gl.UNSIGNED_BYTE, src); gl.drawArrays(gl.TRIANGLES, 0, 6); console.log(pix(32, 32), gl.getError());").c_str()) ==
        "255,0,0,255 0,255,0,255 0,0,255,255 255,255,255,255 0 | 255,0,255,255 0");
  // framebuffer objects and render-to-texture, depth testing, blending
  CHECK(gl_script((head + "var tex = gl.createTexture(); gl.bindTexture(gl.TEXTURE_2D, tex); gl.texImage2D(gl.TEXTURE_2D, 0, gl.RGBA, 16, 16, 0, gl.RGBA, gl.UNSIGNED_BYTE, null); var fb = gl.createFramebuffer(); gl.bindFramebuffer(gl.FRAMEBUFFER, fb); "
                  "gl.framebufferTexture2D(gl.FRAMEBUFFER, gl.COLOR_ATTACHMENT0, gl.TEXTURE_2D, tex, 0); console.log(gl.checkFramebufferStatus(gl.FRAMEBUFFER) === gl.FRAMEBUFFER_COMPLETE); gl.clearColor(1, 0, 0, 1); gl.clear(gl.COLOR_BUFFER_BIT); console.log(pix(3, 3)); "
                  "gl.bindFramebuffer(gl.FRAMEBUFFER, null); gl.clearColor(0, 0, 0, 1); gl.clear(gl.COLOR_BUFFER_BIT); console.log(pix(3, 3), gl.getParameter(gl.FRAMEBUFFER_BINDING)); "
                  "gl.enable(gl.BLEND); gl.blendFunc(gl.SRC_ALPHA, gl.ONE_MINUS_SRC_ALPHA); var p = prog('attribute vec2 pos; void main() { gl_Position = vec4(pos, 0.0, 1.0); }', 'void main() { gl_FragColor = vec4(1.0, 1.0, 1.0, 0.5); }'); gl.useProgram(p); tri(p, 'pos'); gl.drawArrays(gl.TRIANGLES, 0, 3); console.log(pix(5, 5));").c_str()) ==
        "true | 255,0,0,255 | 0,0,0,255 null | 128,128,128,191");
  // WebGL 2: instancing with a flat integer varying, a uniform block, texture arrays
  CHECK(gl_script("var gl = c.getContext('webgl2'); function sh(t, s) { var o = gl.createShader(t); gl.shaderSource(o, s); gl.compileShader(o); if (!gl.getShaderParameter(o, gl.COMPILE_STATUS)) console.log('shader: ' + gl.getShaderInfoLog(o)); return o; } "
                  "var p = gl.createProgram(); gl.attachShader(p, sh(gl.VERTEX_SHADER, '#version 300 es\\nlayout(location=0) in vec2 pos; uniform Block { vec4 tint; float scale; }; flat out int id; out vec4 tc; void main() { id = gl_InstanceID; tc = tint; gl_Position = vec4(pos * scale + vec2(float(gl_InstanceID) - 0.5, 0.0), 0.0, 1.0); }')); "
                  "gl.attachShader(p, sh(gl.FRAGMENT_SHADER, '#version 300 es\\nprecision highp float; flat in int id; in vec4 tc; out vec4 o; void main() { o = tc * float(id + 1); }')); gl.linkProgram(p); console.log(gl.getProgramParameter(p, gl.LINK_STATUS), gl.getProgramInfoLog(p)); gl.useProgram(p); "
                  "var vao = gl.createVertexArray(); gl.bindVertexArray(vao); var b = gl.createBuffer(); gl.bindBuffer(gl.ARRAY_BUFFER, b); gl.bufferData(gl.ARRAY_BUFFER, new Float32Array([-1,-1, 1,-1, 0,1]), gl.STATIC_DRAW); gl.enableVertexAttribArray(0); gl.vertexAttribPointer(0, 2, gl.FLOAT, false, 0, 0); "
                  "var ub = gl.createBuffer(); gl.bindBuffer(gl.UNIFORM_BUFFER, ub); gl.bufferData(gl.UNIFORM_BUFFER, new Float32Array([0.25, 0.5, 0.125, 1, 0.4, 0, 0, 0]), gl.STATIC_DRAW); var bi = gl.getUniformBlockIndex(p, 'Block'); gl.uniformBlockBinding(p, bi, 2); gl.bindBufferBase(gl.UNIFORM_BUFFER, 2, ub); "
                  "gl.drawArraysInstanced(gl.TRIANGLES, 0, 3, 2); var px = new Uint8Array(4); gl.readPixels(16, 32, 1, 1, gl.RGBA, gl.UNSIGNED_BYTE, px); var qx = new Uint8Array(4); gl.readPixels(48, 32, 1, 1, gl.RGBA, gl.UNSIGNED_BYTE, qx); console.log(bi, px.join(','), qx.join(','), gl.getError());") ==
        "true  | 0 64,128,32,255 128,255,64,255 0");
  // WebGL 2 transform feedback: a varying's info, an object bound with its buffer, pause/resume (the paused point is not captured)
  CHECK(gl_script("var gl = c.getContext('webgl2'); function sh(t, s) { var o = gl.createShader(t); gl.shaderSource(o, s); gl.compileShader(o); return o; } "
                  "var p = gl.createProgram(); gl.attachShader(p, sh(gl.VERTEX_SHADER, '#version 300 es\\nlayout(location=0) in float x; out vec2 v; void main() { v = vec2(x, x * 10.0); gl_Position = vec4(0.0); }')); "
                  "gl.attachShader(p, sh(gl.FRAGMENT_SHADER, '#version 300 es\\nprecision highp float; out vec4 o; void main() { o = vec4(1.0); }')); gl.transformFeedbackVaryings(p, ['v'], gl.INTERLEAVED_ATTRIBS); gl.linkProgram(p); "
                  "var info = gl.getTransformFeedbackVarying(p, 0); gl.useProgram(p); var b = gl.createBuffer(); gl.bindBuffer(gl.ARRAY_BUFFER, b); gl.bufferData(gl.ARRAY_BUFFER, new Float32Array([1, 2, 3]), gl.STATIC_DRAW); "
                  "gl.enableVertexAttribArray(0); gl.vertexAttribPointer(0, 1, gl.FLOAT, false, 0, 0); var tf = gl.createTransformFeedback(); gl.bindTransformFeedback(gl.TRANSFORM_FEEDBACK, tf); "
                  "var out = gl.createBuffer(); gl.bindBuffer(gl.TRANSFORM_FEEDBACK_BUFFER, out); gl.bufferData(gl.TRANSFORM_FEEDBACK_BUFFER, 32, gl.DYNAMIC_COPY); gl.bindBufferBase(gl.TRANSFORM_FEEDBACK_BUFFER, 0, out); "
                  "gl.enable(gl.RASTERIZER_DISCARD); gl.beginTransformFeedback(gl.POINTS); gl.drawArrays(gl.POINTS, 0, 1); gl.pauseTransformFeedback(); gl.drawArrays(gl.POINTS, 1, 1); gl.resumeTransformFeedback(); gl.drawArrays(gl.POINTS, 2, 1); gl.endTransformFeedback(); "
                  "gl.bindTransformFeedback(gl.TRANSFORM_FEEDBACK, null); var r = new Float32Array(6); gl.getBufferSubData(gl.TRANSFORM_FEEDBACK_BUFFER, 0, r); "
                  "console.log(info.name, info.size, info.type === gl.FLOAT_VEC2, Array.prototype.join.call(r, ','), gl.getError());") ==
        "v 1 true 1,10,3,30,0,0 0");
  // lost contexts
  CHECK(gl_script((head + "var e = gl.getExtension('WEBGL_lose_context'); var lostEvents = 0; c.addEventListener('webglcontextlost', function (ev) { lostEvents++; ev.preventDefault(); }); e.loseContext(); console.log(gl.isContextLost(), gl.getError(), gl.createBuffer(), lostEvents, gl.getExtension('OES_vertex_array_object') === null);").c_str()) ==
        "true 0 null 1 true");
}

static void test_webgpu() {
  // the entry points and constants
  CHECK(gl_script("console.log(typeof navigator.gpu, navigator.gpu instanceof GPU, GPUBufferUsage.UNIFORM, GPUTextureUsage.RENDER_ATTACHMENT, GPUShaderStage.COMPUTE, GPUColorWrite.ALL, navigator.gpu.getPreferredCanvasFormat(), c.getContext('webgpu') instanceof GPUCanvasContext, c.getContext('webgl'), c.getContext('webgpu') === c.getContext('webgpu'))") ==
        "object true 64 16 4 15 bgra8unorm true null true");
  // a render pipeline drawing to a canvas, read back by a buffer copy and seen through the canvas; a compute pipeline with a storage buffer; error scopes
  CHECK(gl_script(
            "navigator.gpu.requestAdapter().then(function (a) { return a.requestDevice(); }).then(function (device) {"
            " var ctx = c.getContext('webgpu'); ctx.configure({ device: device, format: 'bgra8unorm', alphaMode: 'opaque' });"
            " var m = device.createShaderModule({ code: 'struct V { @builtin(position) pos: vec4<f32>, @location(0) col: vec3<f32> };\\n@vertex fn vs(@builtin(vertex_index) i: u32) -> V { var p = array<vec2<f32>, 3>(vec2(-1.0,-1.0), vec2(3.0,-1.0), vec2(-1.0,3.0)); var o: V; o.pos = vec4(p[i], 0.0, 1.0); o.col = vec3(1.0, 0.5, 0.0); return o; }\\n@fragment fn fs(v: V) -> @location(0) vec4<f32> { return vec4(v.col, 1.0); }' });"
            " var pl = device.createRenderPipeline({ layout: 'auto', vertex: { module: m, entryPoint: 'vs' }, fragment: { module: m, entryPoint: 'fs', targets: [{ format: 'bgra8unorm' }] } });"
            " var enc = device.createCommandEncoder(); var pass = enc.beginRenderPass({ colorAttachments: [{ view: ctx.getCurrentTexture().createView(), loadOp: 'clear', storeOp: 'store', clearValue: [0, 0, 1, 1] }] }); pass.setPipeline(pl); pass.draw(3); pass.end(); device.queue.submit([enc.finish()]);"
            " var buf = device.createBuffer({ size: 32 * 32 * 4, usage: GPUBufferUsage.COPY_DST | GPUBufferUsage.MAP_READ }); var e2 = device.createCommandEncoder(); e2.copyTextureToBuffer({ texture: ctx.getCurrentTexture() }, { buffer: buf, bytesPerRow: 128 }, [32, 32]); device.queue.submit([e2.finish()]);"
            " return buf.mapAsync(GPUMapMode.READ).then(function () { var px = new Uint8Array(buf.getMappedRange()); console.log(px[0], px[1], px[2], px[3], buf.mapState); buf.unmap(); console.log(buf.mapState);"
            "  var cm = device.createShaderModule({ code: '@group(0) @binding(0) var<storage, read_write> d: array<f32>; @compute @workgroup_size(4) fn main(@builtin(global_invocation_id) g: vec3<u32>) { d[g.x] = f32(g.x) * 2.0; }' });"
            "  var cp = device.createComputePipeline({ layout: 'auto', compute: { module: cm, entryPoint: 'main' } }); var sb = device.createBuffer({ size: 32, usage: GPUBufferUsage.STORAGE | GPUBufferUsage.COPY_SRC }); var rb = device.createBuffer({ size: 32, usage: GPUBufferUsage.COPY_DST | GPUBufferUsage.MAP_READ });"
            "  var bg = device.createBindGroup({ layout: cp.getBindGroupLayout(0), entries: [{ binding: 0, resource: { buffer: sb } }] }); var e3 = device.createCommandEncoder(); var cpass = e3.beginComputePass(); cpass.setPipeline(cp); cpass.setBindGroup(0, bg); cpass.dispatchWorkgroups(2); cpass.end(); e3.copyBufferToBuffer(sb, 0, rb, 0, 32); device.queue.submit([e3.finish()]);"
            "  return rb.mapAsync(GPUMapMode.READ).then(function () { var f = new Float32Array(rb.getMappedRange()); console.log(f[0], f[3], f[7]);"
            "   device.pushErrorScope('validation'); device.createShaderModule({ code: 'fn broken( {' }); return device.popErrorScope().then(function (e) { console.log(e instanceof GPUValidationError, e && e.message.length > 0); }); }); }); })"
            ".then(function () { var d = document.createElement('canvas'); d.width = 32; d.height = 32; var x = d.getContext('2d'); x.drawImage(c, 0, 0); var p = x.getImageData(16, 16, 1, 1).data; console.log('canvas', p[0], p[1], p[2], p[3]); }).catch(function (e) { console.log('ERR', e && e.message); });") ==
        "0 128 255 255 mapped | unmapped | 0 6 14 | true true | canvas 255 128 0 255");
}

static void test_webgpu_compressed() {
  CHECK(gl_script(
            "navigator.gpu.requestAdapter().then(function (a) {"
            " console.log(a.features.has('texture-compression-bc'), a.features.has('texture-compression-astc'));"
            " return a.requestDevice({ requiredFeatures: ['no-such-feature'] }).catch(function (e) { console.log(e.name); return a.requestDevice({ requiredFeatures: ['texture-compression-bc', 'texture-compression-astc'] }); }); }).then(function (d) {"
            " var t = d.createTexture({ size: [8, 8], format: 'bc1-rgba-unorm', usage: GPUTextureUsage.TEXTURE_BINDING | GPUTextureUsage.COPY_DST | GPUTextureUsage.COPY_SRC });"
            " var blk = new Uint8Array([0x00, 0xF8, 0x1F, 0x00, 0xE4, 0, 0, 0]);"
            " var data = new Uint8Array(40); data.set(blk, 0); data.set(blk, 24);"
            " d.queue.writeTexture({ texture: t, origin: [0, 0] }, data, { bytesPerRow: 24, rowsPerImage: 2 }, [8, 8]);"
            " var cs = d.createShaderModule({ code: '@group(0) @binding(0) var t: texture_2d<f32>; @group(0) @binding(1) var<storage, read_write> o: array<f32>; @compute @workgroup_size(1) fn main() { let c = textureLoad(t, vec2<i32>(1, 0), 0); o[0] = c.r; o[1] = c.b; let e = textureLoad(t, vec2<i32>(7, 7), 0); o[2] = e.b; }' });"
            " var p = d.createComputePipeline({ layout: 'auto', compute: { module: cs, entryPoint: 'main' } });"
            " var sb = d.createBuffer({ size: 16, usage: GPUBufferUsage.STORAGE | GPUBufferUsage.COPY_SRC });"
            " var bg = d.createBindGroup({ layout: p.getBindGroupLayout(0), entries: [{ binding: 0, resource: t.createView() }, { binding: 1, resource: { buffer: sb } }] });"
            " var rb = d.createBuffer({ size: 16, usage: GPUBufferUsage.COPY_DST | GPUBufferUsage.MAP_READ });"
            " var raw = d.createBuffer({ size: 32, usage: GPUBufferUsage.COPY_DST | GPUBufferUsage.MAP_READ });"
            " var e = d.createCommandEncoder(); var cp = e.beginComputePass(); cp.setPipeline(p); cp.setBindGroup(0, bg); cp.dispatchWorkgroups(1); cp.end();"
            " e.copyBufferToBuffer(sb, 0, rb, 0, 16); e.copyTextureToBuffer({ texture: t }, { buffer: raw, bytesPerRow: 16 }, [8, 8]); d.queue.submit([e.finish()]);"
            " return rb.mapAsync(GPUMapMode.READ).then(function () { var f = new Float32Array(rb.getMappedRange()); console.log(f[0], f[1], f[2]); return raw.mapAsync(GPUMapMode.READ); }).then(function () {"
            "  var r = new Uint8Array(raw.getMappedRange()); console.log(r[0], r[2], r[17], r[24]);"
            "  d.pushErrorScope('validation'); d.createTexture({ size: [8, 8], format: 'bc1-rgba-unorm', usage: GPUTextureUsage.RENDER_ATTACHMENT }); d.createTexture({ size: [6, 8], format: 'astc-4x4-unorm', usage: GPUTextureUsage.TEXTURE_BINDING });"
            "  return d.popErrorScope(); }).then(function (er) { console.log(er ? 'error' : 'none');"
            "  return navigator.gpu.requestAdapter().then(function (a) { return a.requestDevice(); }).then(function (plain) { plain.pushErrorScope('validation'); plain.createTexture({ size: [8, 8], format: 'bc7-rgba-unorm', usage: GPUTextureUsage.TEXTURE_BINDING }); return plain.popErrorScope(); }).then(function (er2) { console.log(er2 ? 'needs feature' : 'no check'); }); });"
            "}).catch(function (e) { console.log('ERR', e && e.message); });") ==
        "true true | TypeError | 0 1 0 | 0 31 248 0 | error | needs feature");
}

static void test_webgpu_rg11b10() {
  CHECK(gl_script(
            "navigator.gpu.requestAdapter().then(function (a) { return a.requestDevice({ requiredFeatures: ['rg11b10ufloat-renderable'] }).then(function (d) {"
            " var t = d.createTexture({ size: [2, 2], format: 'rg11b10ufloat', usage: GPUTextureUsage.RENDER_ATTACHMENT | GPUTextureUsage.COPY_SRC | GPUTextureUsage.COPY_DST });"
            " var e = d.createCommandEncoder(); var p = e.beginRenderPass({ colorAttachments: [{ view: t.createView(), loadOp: 'clear', storeOp: 'store', clearValue: [1, 0.5, 2, 1] }] }); p.end();"
            " var out = d.createBuffer({ size: 256 * 2, usage: GPUBufferUsage.COPY_DST | GPUBufferUsage.MAP_READ });"
            " e.copyTextureToBuffer({ texture: t }, { buffer: out, bytesPerRow: 256 }, [2, 2]); d.queue.submit([e.finish()]);"
            " return out.mapAsync(GPUMapMode.READ).then(function () { var w = new Uint32Array(out.getMappedRange()); var v = w[0];"
            "  console.log(v & 2047, (v >> 11) & 2047, v >>> 22, w[64] === v);"
            "  d.queue.writeTexture({ texture: t }, new Uint32Array([1983 | (1983 << 11) | (991 << 22), 0]), { bytesPerRow: 8 }, [2, 1]);"
            "  var plain = a.requestDevice().then(function (d2) { d2.pushErrorScope('validation'); d2.createTexture({ size: [2, 2], format: 'rg11b10ufloat', usage: GPUTextureUsage.TEXTURE_BINDING });"
            "   return d2.popErrorScope().then(function (e1) { d2.pushErrorScope('validation'); d2.createTexture({ size: [2, 2], format: 'rg11b10ufloat', usage: GPUTextureUsage.RENDER_ATTACHMENT }); return d2.popErrorScope().then(function (e2) { console.log(e1 ? 'bad' : 'sampled ok', e2 ? 'needs feature' : 'bad'); }); }); });"
            "  return plain; }); }); }).catch(function (e) { console.log('ERR', e && e.message); });") ==
        "960 896 512 true | sampled ok needs feature");
}

static void test_etc2_eac() {
  CHECK(gl_script(
            "var gl = c.getContext('webgl2'); var t = gl.createTexture(); gl.bindTexture(gl.TEXTURE_2D, t);"
            " var etc = gl.getExtension('WEBGL_compressed_texture_etc'); console.log(etc.COMPRESSED_RGB8_ETC2, etc.COMPRESSED_SIGNED_RG11_EAC, gl.getParameter(gl.COMPRESSED_TEXTURE_FORMATS).length);"
            " gl.compressedTexImage2D(gl.TEXTURE_2D, 0, etc.COMPRESSED_RGB8_ETC2, 4, 4, 0, new Uint8Array([0xFF, 0, 0, 0, 0, 0, 0, 0])); console.log(gl.getError());"
            " var fb = gl.createFramebuffer(); gl.bindFramebuffer(gl.FRAMEBUFFER, fb); gl.framebufferTexture2D(gl.FRAMEBUFFER, gl.COLOR_ATTACHMENT0, gl.TEXTURE_2D, t, 0);"
            " var px = new Uint8Array(4); gl.readPixels(1, 1, 1, 1, gl.RGBA, gl.UNSIGNED_BYTE, px); console.log(px.join(','));"
            " gl.compressedTexImage2D(gl.TEXTURE_2D, 0, etc.COMPRESSED_RGBA8_ETC2_EAC, 4, 4, 0, new Uint8Array(8)); console.log(gl.getError());"
            " navigator.gpu.requestAdapter().then(function (a) { return a.requestDevice({ requiredFeatures: ['texture-compression-etc2'] }); }).then(function (d) {"
            "  var tx = d.createTexture({ size: [4, 4], format: 'etc2-rgb8unorm', usage: GPUTextureUsage.TEXTURE_BINDING | GPUTextureUsage.COPY_DST | GPUTextureUsage.COPY_SRC });"
            "  d.queue.writeTexture({ texture: tx }, new Uint8Array([0xFF, 0, 0, 0, 1, 2, 3, 4]), { bytesPerRow: 8 }, [4, 4]);"
            "  var out = d.createBuffer({ size: 8, usage: GPUBufferUsage.COPY_DST | GPUBufferUsage.MAP_READ });"
            "  var e = d.createCommandEncoder(); e.copyTextureToBuffer({ texture: tx }, { buffer: out, bytesPerRow: 8 }, [4, 4]); d.queue.submit([e.finish()]);"
            "  return out.mapAsync(GPUMapMode.READ).then(function () { var u = new Uint8Array(out.getMappedRange()); console.log(u[0], u[1], u[4], u[7]);"
            "   d.pushErrorScope('validation'); d.createTexture({ size: [4, 4], format: 'eac-r11snorm', usage: GPUTextureUsage.RENDER_ATTACHMENT }); return d.popErrorScope(); }).then(function (er) { console.log(er ? 'not renderable' : 'bad'); });"
            " }).catch(function (e) { console.log('ERR', e && e.message); });") ==
        "37492 37491 10 | 0 | 255,2,2,255 | 1281 | 255 0 1 4 | not renderable");
}

static void test_webgpu_sliced_3d() {
  CHECK(gl_script(
            "navigator.gpu.requestAdapter().then(function (a) { return a.requestDevice({ requiredFeatures: ['texture-compression-bc', 'texture-compression-bc-sliced-3d'] }).then(function (d) {"
            " var t = d.createTexture({ size: [4, 4, 2], dimension: '3d', format: 'bc1-rgba-unorm', usage: GPUTextureUsage.TEXTURE_BINDING | GPUTextureUsage.COPY_DST | GPUTextureUsage.COPY_SRC });"
            " var data = new Uint8Array([0x00, 0xF8, 0x1F, 0, 0, 0, 0, 0, 0x1F, 0, 0x00, 0xF8, 0, 0, 0, 0]);"
            " d.queue.writeTexture({ texture: t }, data, { bytesPerRow: 8, rowsPerImage: 1 }, [4, 4, 2]);"
            " var out = d.createBuffer({ size: 512, usage: GPUBufferUsage.COPY_DST | GPUBufferUsage.MAP_READ });"
            " var e = d.createCommandEncoder(); e.copyTextureToBuffer({ texture: t }, { buffer: out, bytesPerRow: 256, rowsPerImage: 1 }, [4, 4, 2]); d.queue.submit([e.finish()]);"
            " return out.mapAsync(GPUMapMode.READ).then(function () { var u = new Uint8Array(out.getMappedRange()); console.log(u[0], u[1], u[2], u[3], u[256], u[257]);"
            "  return a.requestDevice({ requiredFeatures: ['texture-compression-bc'] }); }).then(function (d2) {"
            "   d2.pushErrorScope('validation'); d2.createTexture({ size: [4, 4, 2], dimension: '3d', format: 'bc1-rgba-unorm', usage: GPUTextureUsage.TEXTURE_BINDING }); return d2.popErrorScope(); }).then(function (er) { console.log(er ? 'needs sliced' : 'bad'); });"
            " }); }).catch(function (e) { console.log('ERR', e && e.message); });") ==
        "0 248 31 0 31 0 | needs sliced");
}

static void test_webgpu_mapping() {
  CHECK(gl_script(
            "navigator.gpu.requestAdapter().then(function (a) { return a.requestDevice(); }).then(function (d) {"
            " var b = d.createBuffer({ size: 32, usage: GPUBufferUsage.MAP_READ | GPUBufferUsage.COPY_DST, mappedAtCreation: true });"
            " console.log(b.mapState);"
            " var r = b.getMappedRange(8, 8); new Uint8Array(r).fill(7);"
            " function err(f) { try { f(); return 'no'; } catch (e) { return e.name; } }"
            " console.log(err(function () { b.getMappedRange(12, 4); }), err(function () { b.getMappedRange(0, 12); }), err(function () { b.getMappedRange(0, 4); }), err(function () { b.getMappedRange(40, 4); }));"
            " b.unmap(); console.log(b.mapState, r.byteLength, err(function () { b.getMappedRange(); }));"
            " return b.mapAsync(GPUMapMode.WRITE).catch(function (e) { console.log('wrong usage', e.name);"
            "  return b.mapAsync(GPUMapMode.READ, 3); }).catch(function (e) { console.log('misaligned', e.name);"
            "  return b.mapAsync(GPUMapMode.READ, 8, 16); }).then(function () { var v = new Uint8Array(b.getMappedRange(8, 16)); console.log(b.mapState, v[0], v[7], v[8]); b.unmap();"
            "  var p = b.mapAsync(GPUMapMode.READ); var again = b.mapAsync(GPUMapMode.READ); b.unmap();"
            "  return Promise.all([p.then(function () { return 'ok'; }, function (e) { return e.name; }), again.then(function () { return 'ok'; }, function (e) { return e.name; })]); })"
            "  .then(function (r) { console.log(r.join(',')); }); }).catch(function (e) { console.log('ERR', e && e.message); });") ==
        "mapped | OperationError OperationError no OperationError | unmapped 0 OperationError | wrong usage OperationError | misaligned OperationError | mapped 7 7 0 | AbortError,OperationError");
}

static void test_webgl_compressed() {
  CHECK(gl_script(
            "var gl = c.getContext('webgl'); var t = gl.createTexture(); gl.bindTexture(gl.TEXTURE_2D, t);"
            " var block = new Uint8Array([0x00, 0xF8, 0x1F, 0x00, 0xE4, 0, 0, 0]);"
            " gl.compressedTexImage2D(gl.TEXTURE_2D, 0, 0x83F0, 4, 4, 0, block); console.log(gl.getError(), gl.getParameter(gl.COMPRESSED_TEXTURE_FORMATS).length);"
            " var ext = gl.getExtension('WEBGL_compressed_texture_s3tc'); console.log(ext.COMPRESSED_RGBA_S3TC_DXT5_EXT, gl.getParameter(gl.COMPRESSED_TEXTURE_FORMATS).length);"
            " gl.compressedTexImage2D(gl.TEXTURE_2D, 0, ext.COMPRESSED_RGB_S3TC_DXT1_EXT, 4, 4, 0, block); console.log(gl.getError());"
            " var fb = gl.createFramebuffer(); gl.bindFramebuffer(gl.FRAMEBUFFER, fb); gl.framebufferTexture2D(gl.FRAMEBUFFER, gl.COLOR_ATTACHMENT0, gl.TEXTURE_2D, t, 0);"
            " var px = new Uint8Array(4); gl.readPixels(1, 0, 1, 1, gl.RGBA, gl.UNSIGNED_BYTE, px); console.log(px[0], px[1], px[2], px[3]);"
            " gl.compressedTexImage2D(gl.TEXTURE_2D, 0, ext.COMPRESSED_RGB_S3TC_DXT1_EXT, 4, 4, 0, block.subarray(0, 4)); console.log(gl.getError());") ==
        "1280 0 | 33779 4 | 0 | 0 0 255 255 | 1281");
}

static void test_webgl_bptc_astc() {
  CHECK(gl_script(
            "var gl = c.getContext('webgl2'); var t = gl.createTexture(); gl.bindTexture(gl.TEXTURE_2D, t);"
            " var astc = gl.getExtension('WEBGL_compressed_texture_astc'); var bptc = gl.getExtension('EXT_texture_compression_bptc');"
            " console.log(astc.COMPRESSED_RGBA_ASTC_6x6_KHR, astc.COMPRESSED_SRGB8_ALPHA8_ASTC_12x12_KHR, bptc.COMPRESSED_RGBA_BPTC_UNORM_EXT, astc.getSupportedProfiles().join(), gl.getParameter(gl.COMPRESSED_TEXTURE_FORMATS).length);"
            // an ASTC void-extent block: the colour is the four 16-bit values at bytes 8..15
            " var blk = new Uint8Array([0xfc, 0xfd, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0, 0, 0, 0, 0, 0, 0, 0]); blk.set([0xff, 0xff, 0x80, 0x80, 0x00, 0x00, 0xff, 0xff], 8);"
            " gl.compressedTexImage2D(gl.TEXTURE_2D, 0, astc.COMPRESSED_RGBA_ASTC_6x6_KHR, 6, 6, 0, blk); console.log(gl.getError());"
            " var fb = gl.createFramebuffer(); gl.bindFramebuffer(gl.FRAMEBUFFER, fb); gl.framebufferTexture2D(gl.FRAMEBUFFER, gl.COLOR_ATTACHMENT0, gl.TEXTURE_2D, t, 0);"
            " var px = new Uint8Array(4); gl.readPixels(5, 5, 1, 1, gl.RGBA, gl.UNSIGNED_BYTE, px); console.log(px.join(','));"
            " gl.compressedTexImage2D(gl.TEXTURE_2D, 0, bptc.COMPRESSED_RGBA_BPTC_UNORM_EXT, 4, 4, 0, new Uint8Array(16)); console.log(gl.getError());"
            // an HDR void-extent block: 1, 2, 4 and 0.5 as half floats
            " var hdr = new Uint8Array([0xfc, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0x00, 0x3c, 0x00, 0x40, 0x00, 0x44, 0x00, 0x38]);"
            " var t2 = gl.createTexture(); gl.bindTexture(gl.TEXTURE_2D, t2); gl.compressedTexImage2D(gl.TEXTURE_2D, 0, astc.COMPRESSED_RGBA_ASTC_4x4_KHR, 4, 4, 0, hdr);"
            " gl.framebufferTexture2D(gl.FRAMEBUFFER, gl.COLOR_ATTACHMENT0, gl.TEXTURE_2D, t2, 0); var fl = new Float32Array(4); gl.readPixels(1, 1, 1, 1, gl.RGBA, gl.FLOAT, fl); console.log(gl.getError(), fl.join(','));") ==
        "37812 37853 36492 ldr,hdr 32 | 0 | 255,128,0,255 | 0 | 0 1,2,4,0.5");
}

static void test_webgl_pbo() {
  CHECK(gl_script(
            "var gl = c.getContext('webgl2');"
            " var pbo = gl.createBuffer(); gl.bindBuffer(gl.PIXEL_UNPACK_BUFFER, pbo);"
            " gl.bufferData(gl.PIXEL_UNPACK_BUFFER, new Uint8Array([9,9,9,9, 10,20,30,255, 40,50,60,255, 70,80,90,255, 100,110,120,255]), gl.STREAM_DRAW);"
            " var t = gl.createTexture(); gl.bindTexture(gl.TEXTURE_2D, t); gl.texImage2D(gl.TEXTURE_2D, 0, gl.RGBA, 2, 2, 0, gl.RGBA, gl.UNSIGNED_BYTE, 4);"
            " console.log(gl.getError());"
            " var fb = gl.createFramebuffer(); gl.bindFramebuffer(gl.FRAMEBUFFER, fb); gl.framebufferTexture2D(gl.FRAMEBUFFER, gl.COLOR_ATTACHMENT0, gl.TEXTURE_2D, t, 0);"
            " gl.bindBuffer(gl.PIXEL_UNPACK_BUFFER, null);"
            " var px = new Uint8Array(16); gl.readPixels(0, 0, 2, 2, gl.RGBA, gl.UNSIGNED_BYTE, px); console.log(px.join(','));"
            " var out = gl.createBuffer(); gl.bindBuffer(gl.PIXEL_PACK_BUFFER, out); gl.bufferData(gl.PIXEL_PACK_BUFFER, 32, gl.STREAM_READ);"
            " gl.readPixels(0, 0, 2, 2, gl.RGBA, gl.UNSIGNED_BYTE, 8); console.log(gl.getError());"
            " var back = new Uint8Array(32); gl.getBufferSubData(gl.PIXEL_PACK_BUFFER, 0, back); console.log(back.join(','));"
            " gl.readPixels(0, 0, 2, 2, gl.RGBA, gl.UNSIGNED_BYTE, px); console.log(gl.getError());"
            " gl.bindBuffer(gl.PIXEL_PACK_BUFFER, null); gl.bindBuffer(gl.PIXEL_UNPACK_BUFFER, pbo); gl.texSubImage2D(gl.TEXTURE_2D, 0, 0, 0, 1, 1, gl.RGBA, gl.UNSIGNED_BYTE, new Uint8Array(4)); console.log(gl.getError());") ==
        "0 | 10,20,30,255,40,50,60,255,70,80,90,255,100,110,120,255 | 0 | 0,0,0,0,0,0,0,0,10,20,30,255,40,50,60,255,70,80,90,255,100,110,120,255,0,0,0,0,0,0,0,0 | 1282 | 1282");
}

static void test_canvas_scripts() {
  std::string shown;
  // the element, the context and the state
  CHECK(canvas_script("console.log(c.width, c.height, typeof ctx, ctx.canvas === c, c.getContext('2d') === ctx, c.getContext('webgl'), ctx.fillStyle, ctx.lineWidth, ctx.globalAlpha, ctx.font, ctx.textAlign, ctx.globalCompositeOperation)") ==
        "100 60 object true true null #000000 1 1 10px sans-serif start source-over");
  CHECK(canvas_script("ctx.fillStyle = 'red'; console.log(ctx.fillStyle); ctx.fillStyle = '#0f08'; console.log(ctx.fillStyle); ctx.fillStyle = 'not a color'; console.log(ctx.fillStyle); ctx.strokeStyle = 'rgb(1, 2, 3)'; console.log(ctx.strokeStyle); ctx.shadowColor = 'blue'; console.log(ctx.shadowColor)") ==
        "#ff0000 | rgba(0, 255, 0, 0.533) | rgba(0, 255, 0, 0.533) | #010203 | #0000ff");
  CHECK(canvas_script("ctx.lineWidth = 5; ctx.lineWidth = -3; ctx.lineWidth = NaN; ctx.lineCap = 'round'; ctx.lineCap = 'bogus'; ctx.globalAlpha = 2; ctx.globalAlpha = 0.25; ctx.font = 'bold 20px Arial'; ctx.textAlign = 'center'; ctx.globalCompositeOperation = 'lighter'; console.log(ctx.lineWidth, ctx.lineCap, ctx.globalAlpha, ctx.font, ctx.textAlign, ctx.globalCompositeOperation)") ==
        "5 round 0.25 bold 20px Arial center lighter");
  CHECK(canvas_script("ctx.fillStyle = 'red'; ctx.save(); ctx.fillStyle = 'blue'; ctx.lineWidth = 9; ctx.restore(); console.log(ctx.fillStyle, ctx.lineWidth); ctx.save(); ctx.save(); ctx.restore(); ctx.restore(); ctx.restore()") == "#ff0000 1");
  // drawing, then looking at the pixels
  CHECK(canvas_script("ctx.fillStyle = '#ff0000'; ctx.fillRect(10, 10, 20, 20); ctx.fillStyle = 'rgba(0, 0, 255, 0.5)'; ctx.fillRect(20, 20, 20, 20); var d = ctx.getImageData(15, 15, 1, 1).data; var e = ctx.getImageData(25, 25, 1, 1).data; var f = ctx.getImageData(50, 50, 1, 1).data; console.log(d[0], d[1], d[2], d[3], e[3] > 120 && e[3] < 136 || e[3] == 255, f[3], d.length)", nullptr, &shown) == "255 0 0 255 true 0 4");
  CHECK(shown_pixel(shown, 15, 15) == 0xFFFF0000u && shown_pixel(shown, 5, 5) == 0xFFFFFFFFu && shown_pixel(shown, 35, 35) != 0xFFFFFFFFu);
  // drawn without reading: the display plays the record
  CHECK(canvas_script("ctx.fillStyle = '#00ff00'; ctx.fillRect(0, 0, 100, 60); ctx.clearRect(0, 0, 100, 60); ctx.fillStyle = '#123456'; ctx.fillRect(30, 30, 10, 10)", nullptr, &shown) == "");
  CHECK(shown_pixel(shown, 5, 5) == 0xFFFFFFFFu && shown_pixel(shown, 35, 35) == 0xFF123456u);
  // paths
  CHECK(canvas_script("ctx.fillStyle = 'purple'; ctx.beginPath(); ctx.arc(50, 30, 20, 0, Math.PI * 2); ctx.fill(); console.log(ctx.isPointInPath(50, 30), ctx.isPointInPath(5, 5), ctx.isPointInPath(50, 30, 'evenodd'))", nullptr, &shown) == "true false true");
  CHECK(shown_pixel(shown, 50, 30) == 0xFF800080u && shown_pixel(shown, 50, 5) == 0xFFFFFFFFu);
  CHECK(canvas_script("ctx.strokeStyle = 'black'; ctx.lineWidth = 4; ctx.beginPath(); ctx.moveTo(10, 30); ctx.lineTo(90, 30); ctx.stroke(); console.log(ctx.isPointInStroke(50, 31), ctx.isPointInStroke(50, 40))", nullptr, &shown) == "true false");
  CHECK(shown_pixel(shown, 50, 30) == 0xFF000000u && shown_pixel(shown, 50, 40) == 0xFFFFFFFFu);
  CHECK(canvas_script("ctx.beginPath(); ctx.rect(0, 0, 10, 10); ctx.rect(2, 2, 6, 6); ctx.fillStyle = 'red'; ctx.fill('evenodd'); ctx.fillStyle = 'blue'; ctx.beginPath(); ctx.moveTo(20, 0); ctx.quadraticCurveTo(30, 20, 40, 0); ctx.bezierCurveTo(40, 10, 20, 10, 20, 0); ctx.closePath(); ctx.fill(); ctx.beginPath(); ctx.moveTo(60, 5); ctx.arcTo(90, 5, 90, 30, 10); ctx.lineTo(90, 30); ctx.stroke(); ctx.ellipse(50, 45, 20, 8, 0, 0, 6.2831853, false); ctx.fill(); ctx.roundRect(0, 40, 30, 20, 8); ctx.fill()", nullptr, &shown) == "");
  CHECK(shown_pixel(shown, 1, 1) == 0xFFFF0000u && shown_pixel(shown, 5, 5) == 0xFFFFFFFFu && shown_pixel(shown, 30, 8) == 0xFF0000FFu);
  CHECK(canvas_script("try { ctx.arc(0, 0, -5, 0, 1) } catch (e) { console.log(e.name) } try { ctx.addColorStop } catch (e) {} var g = ctx.createLinearGradient(0, 0, 10, 0); try { g.addColorStop(2, 'red') } catch (e) { console.log(e.name) } try { g.addColorStop(0.5, 'nonsense') } catch (e) { console.log(e.name) } try { ctx.fillRect(1) } catch (e) { console.log(e.name) } try { ctx.drawImage({}, 0, 0) } catch (e) { console.log(e.name) }") ==
        "IndexSizeError | IndexSizeError | SyntaxError | TypeError | TypeError");
  // gradients, patterns
  CHECK(canvas_script("var g = ctx.createLinearGradient(0, 0, 100, 0); g.addColorStop(0, 'black'); g.addColorStop(1, 'white'); ctx.fillStyle = g; ctx.fillRect(0, 0, 100, 60); var l = ctx.getImageData(2, 5, 1, 1).data[0], r = ctx.getImageData(97, 5, 1, 1).data[0], m = ctx.getImageData(50, 5, 1, 1).data[0]; console.log(l < 15, r > 240, m > 115 && m < 140, ctx.fillStyle === g)") == "true true true true");
  CHECK(canvas_script("var g = ctx.createRadialGradient(50, 30, 0, 50, 30, 30); g.addColorStop(0, 'white'); g.addColorStop(1, 'black'); ctx.fillStyle = g; ctx.fillRect(0, 0, 100, 60); console.log(ctx.getImageData(50, 30, 1, 1).data[0] > 240, ctx.getImageData(80, 30, 1, 1).data[0] < 20); var k = ctx.createConicGradient(0, 50, 30); k.addColorStop(0, 'red'); k.addColorStop(1, 'blue'); ctx.fillStyle = k; ctx.fillRect(0, 0, 100, 60); console.log(typeof k.addColorStop)") == "true true | function");
  CHECK(canvas_script("var p = document.createElement('canvas'); p.width = 2; p.height = 2; var pc = p.getContext('2d'); pc.fillStyle = 'red'; pc.fillRect(0, 0, 1, 1); pc.fillStyle = 'blue'; pc.fillRect(1, 1, 1, 1); var pat = ctx.createPattern(p, 'repeat'); ctx.fillStyle = pat; ctx.fillRect(0, 0, 10, 10); var d = ctx.getImageData(0, 0, 4, 4).data; console.log(d[0], d[2], d[4 * 2], d[(4 * 3 + 3) * 1 - 3 + 0]); try { ctx.createPattern(p, 'sideways') } catch (e) { console.log(e.name) }") ==
        "255 0 255 0 | SyntaxError");   // (red at 0,0 and again at 2,0; 3,0 is the pattern's empty 1,0)
  // transforms
  CHECK(canvas_script("ctx.fillStyle = 'red'; ctx.translate(10, 20); ctx.scale(2, 2); ctx.fillRect(0, 0, 5, 5); var m = ctx.getTransform(); console.log(m.a, m.d, m.e, m.f); ctx.setTransform(1, 0, 0, 1, 0, 0); ctx.rotate(Math.PI / 2); ctx.transform(1, 0, 0, 1, 0, 0); ctx.resetTransform(); console.log(ctx.getTransform().isIdentity)", nullptr, &shown) == "2 2 10 20 | true");
  CHECK(shown_pixel(shown, 12, 22) == 0xFFFF0000u && shown_pixel(shown, 19, 29) == 0xFFFF0000u && shown_pixel(shown, 21, 31) == 0xFFFFFFFFu);
  // clipping and compositing and shadows
  CHECK(canvas_script("ctx.beginPath(); ctx.arc(50, 30, 10, 0, Math.PI * 2); ctx.clip(); ctx.fillStyle = 'red'; ctx.fillRect(0, 0, 100, 60)", nullptr, &shown) == "");
  CHECK(shown_pixel(shown, 50, 30) == 0xFFFF0000u && shown_pixel(shown, 5, 5) == 0xFFFFFFFFu);
  CHECK(canvas_script("ctx.fillStyle = 'red'; ctx.fillRect(0, 0, 100, 60); ctx.globalCompositeOperation = 'destination-out'; ctx.fillRect(10, 10, 20, 20)", nullptr, &shown) == "");
  CHECK(shown_pixel(shown, 20, 20) == 0xFFFFFFFFu && shown_pixel(shown, 50, 50) == 0xFFFF0000u);
  CHECK(canvas_script("ctx.shadowColor = 'black'; ctx.shadowOffsetX = 10; ctx.shadowOffsetY = 10; ctx.fillStyle = 'red'; ctx.fillRect(10, 10, 20, 20); console.log(ctx.shadowOffsetX, ctx.shadowBlur)", nullptr, &shown) == "10 0");
  CHECK(shown_pixel(shown, 15, 15) == 0xFFFF0000u && shown_pixel(shown, 35, 35) == 0xFF000000u);
  // dashes, text
  CHECK(canvas_script("ctx.setLineDash([5, 5, 5]); console.log(ctx.getLineDash().join()); ctx.setLineDash([-1]); console.log(ctx.getLineDash().length); ctx.setLineDash([]); console.log(ctx.getLineDash().length)") == "5,5,5,5,5,5 | 6 | 0");
  CHECK(canvas_script("ctx.font = '16px sans-serif'; var m = ctx.measureText('Hello'); console.log(m.width, typeof m.actualBoundingBoxAscent); ctx.fillStyle = 'black'; ctx.fillText('Hi', 10, 30); ctx.strokeText('Yo', 40, 30); ctx.textAlign = 'right'; ctx.fillText('R', 100, 50, 5)", nullptr, &shown) == "40 number");
  {
    bool any = false;
    for (int y = 14; y < 34 && !any; ++y)
      for (int x = 10; x < 26; ++x) any = any || shown_pixel(shown, x, y) == 0xFF000000u;
    CHECK(any);
  }
  // pictures in, pictures out
  // a picture that has not come yet draws nothing (the script runs before it is loaded); once it is there, it draws
  CHECK(canvas_script("var pic = document.getElementById('pic'); ctx.drawImage(pic, 10, 10); console.log(pic.complete, pic.naturalWidth); pic.onload = function () { ctx.drawImage(pic, 10, 10); "
                      "ctx.drawImage(pic, 30, 10, 8, 8); ctx.drawImage(pic, 0, 0, 2, 2, 50, 10, 4, 4); console.log(pic.complete, pic.naturalWidth) }", nullptr, &shown) == "false 0 | true 4");
  CHECK(shown_pixel(shown, 11, 11) == 0xFF00FF00u && shown_pixel(shown, 37, 17) == 0xFF00FF00u && shown_pixel(shown, 53, 13) == 0xFF00FF00u && shown_pixel(shown, 15, 15) == 0xFFFFFFFFu);
  CHECK(canvas_script("var src = document.createElement('canvas'); src.width = 10; src.height = 10; var sc = src.getContext('2d'); sc.fillStyle = 'blue'; sc.fillRect(0, 0, 10, 10); ctx.drawImage(src, 20, 20); ctx.drawImage(src, 0, 0, 10, 10, 40, 40, 20, 5)", nullptr, &shown) == "");
  CHECK(shown_pixel(shown, 25, 25) == 0xFF0000FFu && shown_pixel(shown, 59, 44) == 0xFF0000FFu && shown_pixel(shown, 59, 46) == 0xFFFFFFFFu && shown_pixel(shown, 15, 15) == 0xFFFFFFFFu);
  CHECK(canvas_script("var id = ctx.createImageData(2, 2); console.log(id.width, id.height, id.data.length, id.data[0]); id.data[0] = 255; id.data[3] = 255; id.data[4] = 300; id.data[7] = 255; id.data[5] = -5; ctx.putImageData(id, 10, 10); var d = ctx.getImageData(10, 10, 2, 1).data; console.log(d[0], d[3], d[4], d[5], d[7]); var j = new ImageData(3, 1); console.log(j.data.length, new ImageData(new Uint8ClampedArray(8), 2).height)") == "2 2 16 0 | 255 255 255 0 255 | 12 1");
  CHECK(canvas_script("ctx.fillStyle = 'red'; ctx.fillRect(0, 0, 100, 60); var u = c.toDataURL(); console.log(u.slice(0, 22), u.length > 100); var j = c.toDataURL('image/jpeg', 0.8); console.log(j.slice(0, 23)); console.log(c.toDataURL('image/bmp').slice(0, 22))") ==
        "data:image/png;base64, true | data:image/jpeg;base64, | data:image/bmp;base64,");
  // resizing makes a new, blank canvas; an offscreen canvas is a canvas
  CHECK(canvas_script("ctx.fillStyle = 'red'; ctx.fillRect(0, 0, 100, 60); c.width = 50; console.log(c.width, c.height, ctx.getImageData(10, 10, 1, 1).data[3], ctx.fillStyle); var o = new OffscreenCanvas(5, 6); console.log(o.width, o.height, o.getContext('2d') !== null)") == "50 60 0 #000000 | 5 6 true");
  // Path2D
  CHECK(canvas_script("var p = new Path2D(); p.rect(10, 10, 30, 30); p.moveTo(60, 10); p.lineTo(90, 10); p.lineTo(90, 40); p.closePath(); ctx.fillStyle = 'green'; ctx.fill(p); console.log(ctx.isPointInPath(p, 20, 20), ctx.isPointInPath(p, 50, 50)); var q = new Path2D(p); q.arc(50, 50, 5, 0, 6.3); ctx.stroke(q); var s = new Path2D('M 10 50 L 30 50 L 30 58 Z'); ctx.fill(s)", nullptr, &shown) == "true false");
  CHECK(shown_pixel(shown, 20, 20) == 0xFF008000u && shown_pixel(shown, 85, 15) == 0xFF008000u && shown_pixel(shown, 28, 55) == 0xFF008000u && shown_pixel(shown, 50, 50) == 0xFFFFFFFFu);
  CHECK(canvas_script("ctx.reset(); ctx.fillStyle = 'red'; ctx.fillRect(0, 0, 5, 5); ctx.reset(); console.log(ctx.fillStyle, ctx.getImageData(1, 1, 1, 1).data[3], ctx.isContextLost())") == "#000000 0 false");
  // typed arrays on their own
  CHECK(canvas_script("var u = new Uint8ClampedArray([1, 2, 300, -4, 5.5]); var v = new Uint8Array(3); v[0] = 257; v[1] = -1; console.log(u.join(), v.join(), u.length, u.slice(1, 3).join(), u.indexOf(255)); u.fill(9, 1, 3); u.set([7, 8], 3); console.log(u.join()); var n = 0; u.forEach(function(x) { n += x }); console.log(n)") == "1,2,255,0,6 1,255,0 5 2,255 2 | 1,9,9,7,8 | 34");
}

// A video that is read while it plays: nothing is fetched whole, also in a frame.
static void test_page_text();
static void test_streamed_video() {
  TestAllocator a;
  {
    struct Environment final : FakeEnvironment {
      using FakeEnvironment::FakeEnvironment;
      int sources = 0, videos = 0, sounds = 0;
      UniquePointer<media::IByteSource> open_source(StringView address) override {
        if (!address.contains("/big.")) return {};
        ++sources;
        return UniquePointer<media::MemoryByteSource>::make(*allocator_for_clips);
      }
      UniquePointer<IVideoClip> open_video_source(UniquePointer<media::IByteSource> source) override { return videos += static_cast<bool>(source), open_video({}); }
      UniquePointer<IVideoClip> open_audio_source(UniquePointer<media::IByteSource> source) override { return sounds += static_cast<bool>(source), open_audio({}); }
    } env(a);
    env.blobs["http://example.com/small.mp4"] = "movie";
    MediaEnvironment media;
    Page page(a, env, "http://example.com/", media, true);
    page.load("<html><body><video id=v src=big.mp4 width=80 height=60 autoplay></video><audio src=big.ogg controls></audio><video src=small.mp4></video></body></html>");
    HtmlDocument doc(a);
    page.render(&doc);
    CHECK(env.sources == 2 && env.videos == 1 && env.sounds == 1 && env.opened_video == 2 && env.opened_audio == 1);
    bool fetched_big = false, fetched_small = false;
    for (const std::string& f : env.fetched) fetched_big = fetched_big || f.find("big") != std::string::npos, fetched_small = fetched_small || f.find("small") != std::string::npos;
    CHECK(!fetched_big && fetched_small);
  }
  CHECK(a.live == 0);
}

// Text from right to left in a drawn page: it is kept in reading order, and places in it agree with where the letters are drawn.
static void test_page_text_right_to_left() {
  TestAllocator a;
  {
    FakeEnvironment env(a);
    MediaEnvironment media;
    media.width = 400, media.height = 300;
    font::FontSet fonts(a);
    fonts.add_bundled_fonts();
    Page page(a, env, "http://example.com/", media, true);
    const std::string salam = "\xD8\xB3\xD9\x84\xD8\xA7\xD9\x85", bayt = "\xD8\xA8\xD9\x8E\xD9\x8A\xD8\xAA", shalom = "\xD7\xA9\xD7\x9C\xD7\x95\xD7\x9D";   // (bayt has a fatha)
    page.load(("<body dir=rtl style='margin:0;font:20px sans-serif'><p>" + salam + " <b>" + bayt + "</b> 123 abc " + shalom + "</p><table><tr><td>A1</td><td>B1</td></tr></table></body>").c_str());
    PagePicture picture(a);
    CHECK(page.render_picture(&picture, fonts));
    gui::PageText text(a);
    CHECK(text.build(picture.list));
    const std::string line = salam + " " + bayt + " 123 abc " + shalom;
    CHECK(text.text() == StringView((line + "\nA1\tB1").c_str()));   // (the cells, too: the first one is the rightmost)
    const auto area = [&](size_t from, size_t to) {
      paint::IRect r;
      CHECK(text.area_of(picture.list, fonts, {static_cast<uint32_t>(from), static_cast<uint32_t>(to)}, &r));
      return r;
    };
    // the first letter is at the right edge, each further one to its left; inside the number and the Latin word it is the other way
    CHECK(area(0, 2).right() >= 399 && area(0, 2).x < 400 && area(2, 4).right() <= area(0, 2).x + 1 && area(4, 6).right() <= area(2, 4).x + 1);
    const size_t digits = line.find("123"), latin = line.find("abc"), last = line.find(shalom);
    CHECK(area(digits, digits + 1).right() <= area(digits + 1, digits + 2).x + 1 && area(latin, latin + 1).x < area(latin + 2, latin + 3).x);
    CHECK(area(digits, digits + 3).right() < area(0, 2).x && area(latin, latin + 3).right() <= area(digits, digits + 1).x && area(last, last + 2).right() <= area(latin, latin + 1).x);
    CHECK(area(0, salam.size()).width > area(0, 2).width && area(0, salam.size()).right() == area(0, 2).right());   // a selection grows to the left
    // from a place to the page and back (a letter with its mark is one place; the two letters of a lam-alef are two)
    for (size_t at = 0; at < line.size();) {
      size_t next = text.step(static_cast<uint32_t>(at), true, false);
      if (line.compare(at, 4, bayt.substr(0, 4)) == 0) next += 2;
      if (line[at] != ' ') {
        const paint::IRect r = area(at, next);
        const bool rtl = static_cast<uint8_t>(line[at]) >= 0x80;
        uint32_t back = 0;
        CHECK(r.width > 1 && text.position_at(picture.list, fonts, rtl ? r.right() - 1 : r.x + 1, r.y + r.height / 2, &back) && back == at);
        CHECK(text.runs_left(picture.list, static_cast<uint32_t>(at)) == rtl);
      }
      at = next;
    }
    uint32_t place = 0;
    CHECK(text.position_at(picture.list, fonts, 1000, 5, &place) && place == 0);
    List<gui::TextRange> found(a);
    CHECK(text.find(StringView("\xD8\xA8\xD9\x8A\xD8\xAA"), &found) && found.count() == 1 && found[0].from == salam.size() + 1);   // (found without its mark)
  }
  CHECK(a.live == 0);
}

// The text of a drawn page (PageText): how its runs are put together, finding in it, its places, and the same page drawn larger (DisplayList::zoom).
static void test_page_text() {
  TestAllocator a;
  {
    FakeEnvironment env(a);
    MediaEnvironment media;
    media.width = 400, media.height = 300;
    font::FontSet fonts(a);
    fonts.add_bundled_fonts();
    Page page(a, env, "http://example.com/", media, true);
    page.load("<body style='margin:0;font:16px sans-serif'><p>One <b>two</b> <i>three</i><br>four</p><ul><li>Item</li></ul><table><tr><td>A1</td><td>B1</td></tr><tr><td>A2</td><td>B2</td></tr></table>"
              "<pre>x\n y</pre><p style='width:60px'>wrap these words over lines</p><p style='width:40px;overflow-wrap:break-word'>incomprehensibilities</p><p>Cr\xC3\xA8me <b>Br</b>\xC3\xBBl\xC3\xA9" "e</p>"
              "<div style='width:50px;height:20px;overflow:hidden'><div style='margin-top:60px'>hidden</div></div><p style='text-shadow:1px 1px red'>Shade</p>"
              "<div style='transform:translateX(50px);width:100px'>moved</div><p>one TWO</p></body>");
    PagePicture picture(a), large(a);
    CHECK(page.render_picture(&picture, fonts) && page.render_picture(&large, fonts));
    large.set_zoom(200);
    gui::PageText text(a), twice(a);
    CHECK(text.build(picture.list) && twice.build(large.list));
    const StringView wanted = "One two three\nfour\nItem\nA1\tB1\nA2\tB2\nx\n y\nwrap these words over lines\nincomprehensibilities\nCr\xC3\xA8me Br\xC3\xBBl\xC3\xA9" "e\nShade\none TWO\nmoved";      // (what is transformed is painted last)
    if (text.text() != wanted) printf("%.*s\n", static_cast<int>(text.text().size()), text.text().data());
    CHECK(text.text() == wanted && twice.text() == wanted);
    CHECK(large.width() == picture.width() * 2 && large.height() == picture.height() * 2 && large.zoom == 200);

    List<gui::TextRange> found(a);
    const auto word = [&](uint64_t i) { return i < found.count() ? text.text().substr(found[i].from, found[i].to - found[i].from) : StringView(); };
    CHECK(text.find("TWO", &found) && found.count() == 2 && word(0) == "two" && word(1) == "TWO");
    CHECK(text.find("creme  BRULEE", &found) && found.count() == 1 && word(0) == "Cr\xC3\xA8me Br\xC3\xBBl\xC3\xA9" "e");
    CHECK(text.find("words over", &found) && found.count() == 1 && text.find("a1 b1", &found) && found.count() == 1 && text.find("incomprehensibilities", &found) && found.count() == 1);
    CHECK(text.find("hidden", &found) && found.empty() && text.find("", &found) && found.empty() && text.find("\xFF\xC3", &found) && text.find(" ", &found) && found.empty());

    // Every character: from its place to the page and back, also in the large one, where everything is twice as far.
    uint32_t checked = 0;
    for (uint32_t at = 0; at < text.size();) {
      const uint32_t next = text.step(at, true, false);
      paint::IRect area, area2;
      if (text.area_of(picture.list, fonts, {at, next}, &area) && text.text()[at] != ' ') {
        uint32_t back = 0;
        CHECK(text.position_at(picture.list, fonts, area.x + 1, area.y + area.height / 2, &back) && back == at);
        CHECK(twice.area_of(large.list, fonts, {at, next}, &area2) && area2.x - 2 * area.x <= 3 && 2 * area.x - area2.x <= 3 && area2.width - 2 * area.width <= 3 && 2 * area.width - area2.width <= 3 && area2.y == 2 * area.y);
        CHECK(twice.position_at(large.list, fonts, 2 * area.x + 3, 2 * area.y + area.height, &back) && back == at);
        ++checked;
      }
      CHECK(next > at && text.step(next, false, false) == at);
      at = next;
    }
    CHECK(checked > 80);
    // The letters are as wide as the place that was made for them.
    for (uint64_t i = 0; i < large.list.count(); ++i) {
      const paint::Op& op = large.list.op(i);
      if (op.kind != paint::OpKind::Text || op.node == 0) continue;
      const paint::FontSpec& spec = large.list.font_spec(op.font);
      font::FontQuery q;
      q.families = spec.families.view(), q.weight = spec.weight, q.style = spec.style, q.stretch = spec.stretch, q.size = spec.size, q.default_generic = spec.default_generic;
      const int32_t width = fonts.measure(fonts.match(q), large.list.text(op)) / 64;
      CHECK(width - op.rect.width <= 3 && op.rect.width - width <= 3);
    }
    const gui::TextRange two = text.word_at(5);
    CHECK(text.text().substr(two.from, two.to - two.from) == "two " && text.word_at(text.size()).to == text.size());
    CHECK(text.step(0, true, true) == 4 && text.step(4, false, true) == 0 && text.step(0, false, true) == 0 && text.step(text.size(), true, true) == text.size());
    uint32_t place = 0;
    CHECK(text.position_at(picture.list, fonts, -1000, -1000, &place) && place == 0 && text.position_at(picture.list, fonts, 100000, 100000, &place) && text.text().substr(place - 3, 3) == "TWO");

    // Nothing but pictures, and memory that runs out.
    PagePicture blank(a);
    gui::PageText none(a);
    CHECK(none.build(blank.list) && none.text().empty() && !none.position_at(blank.list, fonts, 0, 0, &place) && none.word_at(3).empty() && none.find("x", &found) && found.empty());
  }
  CHECK(a.live == 0);
}

static void test_video() {
  TestAllocator a;
  {
    FakeEnvironment env(a);
    env.blobs["http://example.com/m.mp4"] = "not really a movie";
    MediaEnvironment media;
    Page page(a, env, "http://example.com/", media, true);
    page.load("<html><body><video id=v src=m.mp4 width=80 height=60 controls autoplay>fallback text</video><p>after</p>"
              "<script>var v = document.getElementById('v'); ['loadstart', 'loadedmetadata', 'canplay', 'play', 'pause', 'ended', 'volumechange', 'seeked'].forEach(function(t) { v.addEventListener(t, function() { console.log(t) }) });"
              "console.log(v.paused, v.readyState, isNaN(v.duration))</script></body></html>");
    HtmlDocument doc(a);
    page.render(&doc);
    CHECK(env.last_clip != nullptr && env.last_clip->is_playing);
    const Run* run = find_object(doc, ObjectKind::Video);
    CHECK(run && run->object_w == 80 && run->object_h == 60);
    bool fallback_shown = false;
    for (uint64_t i = 0; i < doc.run_count(); ++i) fallback_shown = fallback_shown || doc.run_text(i).contains("fallback");
    CHECK(!fallback_shown);
    std::string log = page_log(page);
    CHECK(log.find("true 0 true") == 0 || log.find("false 0 true") == 0);
    CHECK(log.find("loadedmetadata") != std::string::npos && log.find("canplay") != std::string::npos && log.find("| play") != std::string::npos);
    // time passes
    page.step_objects(static_cast<double>(env.clock));
    page.step_objects(static_cast<double>(env.clock + 300));
    CHECK(env.last_clip->updates >= 2);
    double due;
    CHECK(page.next_timer(&due));   // (a playing video wants the next frame soon)
    // what changed on screen while it plays: the video alone (where it is drawn again, not the page), and only when it showed a new frame
    {
      uint32_t nodes[16];
      const ArrayView<uint32_t> into(nodes, 16);
      page.take_visual_changes(into);   // (what loading changed)
      env.last_clip->duration = 100000000;
      env.last_clip->counts_frames = true;
      env.last_clip->frames_presented = 5;
      page.step_objects(static_cast<double>(env.clock + 600));
      CHECK(page.take_visual_changes(into) == 1 && nodes[0] == run->node);
      page.step_objects(static_cast<double>(env.clock + 700));   // (no new frame)
      CHECK(page.take_visual_changes(into) == 0);
      env.last_clip->frames_presented = 6;
      CHECK(page.step_objects(static_cast<double>(env.clock + 800)));   // (step_objects says so, and leaves it to be taken)
      CHECK(page.take_visual_changes(ArrayView<uint32_t>()) == PageObjects::kChangedEverything);   // (no room for the list: everything)
    }
    // script control
    page.load("");
    (void)0;
  }
  CHECK(a.live == 0);
  {
    FakeEnvironment env(a);
    env.blobs["http://example.com/m.mp4"] = "movie";
    MediaEnvironment media;
    Page page(a, env, "http://example.com/", media, true);
    page.load("<html><body><video id=v src=m.mp4 width=80 height=60 controls loop></video>"
              "<script>var v = document.getElementById('v'); window.names = ['pause', 'play', 'ended', 'volumechange', 'seeked', 'timeupdate']; names.forEach(function(t) { v.addEventListener(t, function() { console.log(t) }) });"
              "window.go = function(code) { try { return String(eval(code)) } catch (e) { return e.name } }</script></body></html>");
    HtmlDocument doc(a);
    page.render(&doc);
    CHECK(env.last_clip && !env.last_clip->is_playing && env.last_clip->looping);
    const Run* run = find_object(doc, ObjectKind::Video);
    CHECK(run);
    auto script = [&](const char* code) {
      page.load("");
      return 0;
    };
    (void)script;
    // drive it through click handlers: the control bar
    Surface32 target(a, 120, 100);
    graphics::SoftwareRenderer2D renderer(target.surface);
    page.objects().paint_object(renderer, run->node, ObjectKind::Video, 10, 10, 80, 60, Rect2D{0, 0, 120, 100});
    CHECK(target.at(50, 30) == 0xFF008000u || target.at(50, 30) != 0xFFFFFFFFu);        // the picture (a stand-in colour)
    CHECK(target.at(12, 10 + 60 - 20) != 0xFFFFFFFFu && target.at(11, 10 + 60 - 20) != target.at(50, 30));   // the control bar over its bottom
    CHECK(target.at(5, 5) == 0xFFFFFFFFu);
    // the play button
    page.click(run->node, 0, 0, static_cast<uint8_t>(ObjectKind::Video), 12, 60 - 12, 80, 60);
    CHECK(env.last_clip->is_playing);
    page.click(run->node, 0, 0, static_cast<uint8_t>(ObjectKind::Video), 12, 60 - 12, 80, 60);
    CHECK(!env.last_clip->is_playing);
    // the picture toggles too
    page.click(run->node, 0, 0, static_cast<uint8_t>(ObjectKind::Video), 40, 10, 80, 60);
    CHECK(env.last_clip->is_playing);
    page.click(run->node, 0, 0, static_cast<uint8_t>(ObjectKind::Video), 40, 10, 80, 60);
    CHECK(!env.last_clip->is_playing);
    // the seek bar
    page.click(run->node, 0, 0, static_cast<uint8_t>(ObjectKind::Video), 32 + 10, 60 - 12, 80, 60);
    CHECK(env.last_clip->position > 0 && env.last_clip->position < env.last_clip->duration);
    page.step_objects(static_cast<double>(env.clock));   // (seeked follows the seek by one step)
    const std::string log = page_log(page);
    CHECK(log.find("play") != std::string::npos && log.find("pause") != std::string::npos && log.find("seeked") != std::string::npos);
  }
  CHECK(a.live == 0);
  {   // the script side
    FakeEnvironment env(a);
    env.blobs["http://example.com/m.mp4"] = "movie";
    MediaEnvironment media;
    Page page(a, env, "http://example.com/", media, true);
    page.load("<html><body><video id=v src=m.mp4 width=80 height=60></video></body></html>");
    HtmlDocument doc(a);
    page.render(&doc);
    CHECK(env.last_clip != nullptr);
    // (the page's scripts ran at load; more are run through a second page below)
  }
  CHECK(a.live == 0);
  {
    FakeEnvironment env(a);
    env.blobs["http://example.com/m.mp4"] = "movie";
    MediaEnvironment media;
    Page page(a, env, "http://example.com/", media, true);
    page.load("<html><body><video id=v src=m.mp4 width=80 height=60></video><button id=b></button>"
              "<script>var v = document.getElementById('v');"
              "document.getElementById('b').onclick = function() {"
              "  var r = []; var p = v.play(); r.push(typeof p.then, typeof p.catch); p.then(function() { console.log('then') }); r.push(v.paused);"
              "  v.currentTime = 1.5; r.push(v.currentTime); v.pause(); r.push(v.paused); v.volume = 0.25; r.push(v.volume);"
              "  try { v.volume = 3 } catch (e) { r.push(e.name) } v.muted = true; r.push(v.muted); r.push(v.duration, v.videoWidth, v.videoHeight, v.readyState, v.ended, v.loop);"
              "  v.loop = true; r.push(v.loop, v.hasAttribute('loop')); r.push(v.canPlayType('video/mp4') !== '', v.canPlayType('video/ogg') === '');"
              "  r.push(v.canPlayType('video/webm; codecs=\"vp8, vorbis\"'), v.canPlayType('video/webm; codecs=\"vp9\"'), v.canPlayType('video/webm; codecs=\"theora\"') === '', v.canPlayType('video/webm'));"
              "  r.push(v.buffered.length, v.buffered.end(0), v.seekable.length); console.log(r.join(' '));"
              "}</script></body></html>");
    HtmlDocument doc(a);
    page.render(&doc);
    page.click(page.document().element_by_id("b")->serial, 0, 0);
    CHECK(page_log(page) == "function function false 1.5 true 0.25 IndexSizeError true 2 64 48 4 false false true true true true probably probably true maybe 1 2 1 | then");
    CHECK(env.last_clip->volume == 0.25 && env.last_clip->muted && !env.last_clip->is_playing);
  }
  CHECK(a.live == 0);
  {   // it ends by itself
    FakeEnvironment env(a);
    env.blobs["http://example.com/m.mp4"] = "movie";
    MediaEnvironment media;
    Page page(a, env, "http://example.com/", media, true);
    page.load("<html><body><video id=v src=m.mp4 autoplay></video><script>var v = document.getElementById('v'); v.addEventListener('ended', function() { console.log('ended', v.ended, v.paused, v.currentTime) })</script></body></html>");
    HtmlDocument doc(a);
    page.render(&doc);
    for (int i = 0; i < 6; ++i) page.step_objects(static_cast<double>(env.clock + 40 * i));
    CHECK(page_log(page) == "ended true true 2");
    double due;
    CHECK(!page.next_timer(&due));
  }
  CHECK(a.live == 0);
  {   // a video that cannot be played, and a poster
    FakeEnvironment env(a);
    env.can_play_video = false;
    env.blobs["http://example.com/m.mp4"] = "movie";
    env.blobs["http://example.com/poster.png"] = make_picture(a, 8, 6, 0xFFAA0000u);
    MediaEnvironment media;
    Page page(a, env, "http://example.com/", media, true);
    page.load("<html><body><video id=v src=m.mp4 poster=poster.png width=80 height=60></video><video src=none.webm width=40 height=30></video>"
              "<script>document.getElementById('v').addEventListener('error', function() { console.log('error') })</script></body></html>");
    HtmlDocument doc(a);
    page.render(&doc);
    CHECK(page_log(page) == "error");
    const Run* run = find_object(doc, ObjectKind::Video);
    CHECK(run);
    Surface32 target(a, 100, 80);
    graphics::SoftwareRenderer2D renderer(target.surface);
    page.objects().paint_object(renderer, run->node, ObjectKind::Video, 0, 0, 80, 60, Rect2D{0, 0, 100, 80});
    CHECK(target.at(40, 30) == 0xFFAA0000u && target.at(90, 70) == 0xFFFFFFFFu);
    const Run* second = find_object(doc, ObjectKind::Video, 1);
    CHECK(second && second->object_w == 40);
  }
  CHECK(a.live == 0);
}

static void test_audio() {
  TestAllocator a;
  {   // with controls: a bar on the page; without: nothing; the fallback text is never shown
    FakeEnvironment env(a);
    env.blobs["http://example.com/s.mp3"] = "not really a song";
    MediaEnvironment media;
    Page page(a, env, "http://example.com/", media, true);
    page.load("<html><body><audio id=a src=s.mp3 controls autoplay>fallback text</audio><audio>hidden fallback</audio><p>after</p>"
              "<script>var a = document.getElementById('a'); ['loadedmetadata', 'canplay', 'play', 'pause', 'ended'].forEach(function(t) { a.addEventListener(t, function() { console.log(t) }) });"
              "console.log(a.paused, a.readyState, isNaN(a.duration))</script></body></html>");
    HtmlDocument doc(a);
    page.render(&doc);
    CHECK(env.last_clip != nullptr && env.last_clip->is_playing);
    const Run* bar = find_object(doc, ObjectKind::Audio);
    CHECK(bar && bar->object_w == 300 && bar->object_h == 32);
    CHECK(find_object(doc, ObjectKind::Audio, 1) == nullptr);
    bool fallback_shown = false;
    for (uint64_t i = 0; i < doc.run_count(); ++i) fallback_shown = fallback_shown || doc.run_text(i).contains("fallback");
    CHECK(!fallback_shown);
    const std::string log = page_log(page);
    CHECK(log.find("loadedmetadata") != std::string::npos && log.find("canplay") != std::string::npos && log.find("| play") != std::string::npos);
    page.step_objects(static_cast<double>(env.clock));
    CHECK(env.last_clip->updates >= 1);
    // a click on the bar pauses
    page.click(bar->node, 0, 0, static_cast<uint8_t>(ObjectKind::Audio), 10, 16, 300, 32);
    CHECK(!env.last_clip->is_playing);
  }
  CHECK(a.live == 0);
  {   // script: new Audio(), play(), properties, canPlayType
    FakeEnvironment env(a);
    env.blobs["http://example.com/s.ogg"] = "song";
    MediaEnvironment media;
    Page page(a, env, "http://example.com/", media, true);
    page.load("<html><body><audio id=a src=s.ogg></audio><button id=b></button>"
              "<script>document.getElementById('b').addEventListener('click', function() {"
              "  var a = document.getElementById('a'), r = []; a.volume = 0.5; a.loop = true; a.currentTime = 1;"
              "  r.push(a.volume, a.loop, a.currentTime, a.duration, a.readyState, a instanceof HTMLElement);"
              "  r.push(a.canPlayType('audio/mpeg') !== '', a.canPlayType('video/mp4') === '');"
              "  var n = new Audio('t.mp3'); r.push(n.tagName, n.getAttribute('src'), typeof n.play);"
              "  console.log(r.join(' ')) })</script></body></html>");
    HtmlDocument doc(a);
    page.render(&doc);
    CHECK(env.last_clip && !env.last_clip->is_playing);
    CHECK(find_object(doc, ObjectKind::Audio) == nullptr);
    CHECK(find_object(doc, ObjectKind::Video) == nullptr);
    page.click(page.document().element_by_id("b")->serial, 0, 0);
    CHECK(page_log(page) == "0.5 true 1 2 4 true true true AUDIO t.mp3 function");
  }
  CHECK(a.live == 0);
  {   // a sound that cannot be played
    FakeEnvironment env(a);
    env.can_play_video = false;
    env.blobs["http://example.com/s.mp3"] = "song";
    MediaEnvironment media;
    Page page(a, env, "http://example.com/", media, true);
    page.load("<html><body><audio id=a src=s.mp3 controls></audio><script>document.getElementById('a').addEventListener('error', function() { console.log('error') })</script></body></html>");
    HtmlDocument doc(a);
    page.render(&doc);
    CHECK(page_log(page) == "error");
  }
  CHECK(a.live == 0);
}


// The media element API: events, ready and network state, seeking, volume, mute, rate, ranges, errors. (Events reach the element after the script that
// caused them has returned, so the scripts here read them from a later click.)
static void test_media_api() {
  TestAllocator a;
  const char* kLog = "var ev = []; ['loadstart','durationchange','loadedmetadata','loadeddata','progress','canplay','canplaythrough','suspend','play','playing','pause','seeking','seeked',"
                     "'timeupdate','ended','volumechange','ratechange','waiting','emptied','error'].forEach(function(t) { v.addEventListener(t, function() { ev.push(t) }) });"
                     "document.getElementById('e').onclick = function() { console.log(ev.join()); ev.length = 0 };";
  {   // the state of a video that is there, the constants, the events of opening it
    FakeEnvironment env(a);
    env.blobs["http://example.com/m.mp4"] = "movie";
    MediaEnvironment media;
    Page page(a, env, "http://example.com/", media, true);
    std::string html = "<html><body><video id=v src=m.mp4 width=80 height=60></video><button id=b></button><button id=e></button><script>var v = document.getElementById('v');";
    html += kLog;
    html += "document.getElementById('b').onclick = function() {"
            "  var r = [v.readyState, v.networkState, v.error, v.seeking, v.playbackRate, v.defaultPlaybackRate, v.preload, v.srcObject, v.paused, v.ended];"
            "  r.push(HTMLMediaElement.HAVE_ENOUGH_DATA, v.HAVE_METADATA, HTMLMediaElement.NETWORK_NO_SOURCE, MediaError.MEDIA_ERR_SRC_NOT_SUPPORTED);"
            "  r.push(v instanceof HTMLMediaElement, v instanceof HTMLVideoElement);"
            "  v.currentTime = 1; r.push(v.seeking, v.currentTime); v.fastSeek(0.5); r.push(v.currentTime);"
            "  try { v.currentTime = Infinity } catch (e) { r.push(e.name) } try { v.currentTime = NaN } catch (e) { r.push(e.name) }"
            "  v.currentTime = 99; r.push(v.currentTime); v.currentTime = -4; r.push(v.currentTime);"
            "  v.volume = 0.5; v.volume = 0.5; v.muted = true; v.muted = true; v.muted = false;"
            "  try { v.buffered.end(1) } catch (e) { r.push(e.name) } try { v.buffered.start(-1) } catch (e) { r.push(e.name) }"
            "  r.push(v.buffered.start(0), v.buffered.end(0), v.played.length, v.seekable.end(0));"
            "  v.preload = 'none'; r.push(v.preload, v.getAttribute('preload'));"
            "  console.log(r.join(' ')) };</script></body></html>";
    page.load(StringView(html.data(), html.size()));
    HtmlDocument doc(a);
    page.render(&doc);
    page.click(page.document().element_by_id("e")->serial, 0, 0);   // (the events of opening it, in the order the standard has them)
    CHECK(page_log(page) == "loadstart,durationchange,loadedmetadata,loadeddata,progress,canplay,canplaythrough,suspend");
    page.click(page.document().element_by_id("b")->serial, 0, 0);
    CHECK(page_log(page).substr(page_log(page).find(" | ") + 3) ==
          "4 1  false 1 1 metadata  true false 4 1 3 4 true true true 1 0.5 TypeError TypeError 2 0 IndexSizeError IndexSizeError 0 2 0 2 none none");
    page.step_objects(static_cast<double>(env.clock));
    page.click(page.document().element_by_id("e")->serial, 0, 0);
    CHECK(page_log(page).find(" | seeking,seeking,seeking,seeking,volumechange,volumechange,volumechange,seeked,timeupdate") != std::string::npos);
  }
  CHECK(a.live == 0);
  {   // opening, playing, the end
    FakeEnvironment env(a);
    env.blobs["http://example.com/m.mp4"] = "movie";
    MediaEnvironment media;
    Page page(a, env, "http://example.com/", media, true);
    std::string html = "<html><body><video id=v src=m.mp4 autoplay></video><button id=e></button><script>var v = document.getElementById('v');";
    html += kLog;
    html += "v.addEventListener('ended', function() { console.log(ev.join()) });</script></body></html>";
    page.load(StringView(html.data(), html.size()));
    HtmlDocument doc(a);
    page.render(&doc);
    for (int i = 0; i < 6; ++i) page.step_objects(static_cast<double>(env.clock + 300 * i));
    CHECK(page_log(page).rfind("loadstart,durationchange,loadedmetadata,loadeddata,progress,canplay,canplaythrough,suspend,play,playing,timeupdate", 0) == 0);
    CHECK(page_log(page).find(",pause,ended") != std::string::npos);
  }
  CHECK(a.live == 0);
  {   // seeked follows the seek by a step; pause fires
    FakeEnvironment env(a);
    env.blobs["http://example.com/m.mp4"] = "movie";
    MediaEnvironment media;
    Page page(a, env, "http://example.com/", media, true);
    std::string html = "<html><body><video id=v src=m.mp4></video><button id=b></button><button id=e></button><script>var v = document.getElementById('v');";
    html += kLog;
    html += "document.getElementById('b').onclick = function() { ev.length = 0; v.play(); v.currentTime = 1; console.log(v.seeking); v.pause() };</script></body></html>";
    page.load(StringView(html.data(), html.size()));
    HtmlDocument doc(a);
    page.render(&doc);
    page.click(page.document().element_by_id("b")->serial, 0, 0);
    CHECK(page_log(page) == "true");
    page.step_objects(static_cast<double>(env.clock));
    CHECK(env.last_clip->position == 1000000);
    page.click(page.document().element_by_id("e")->serial, 0, 0);
    CHECK(page_log(page) == "true | play,playing,seeking,timeupdate,pause,seeked,timeupdate");
  }
  CHECK(a.live == 0);
  {   // a file that cannot be played: error, networkState, play() rejects
    FakeEnvironment env(a);
    env.can_play_video = false;
    env.blobs["http://example.com/m.mp4"] = "movie";
    MediaEnvironment media;
    Page page(a, env, "http://example.com/", media, true);
    page.load("<html><body><video id=v src=m.mp4></video><video id=w></video><button id=b></button><script>var v = document.getElementById('v'), w = document.getElementById('w');"
              "document.getElementById('b').onclick = function() {"
              "  console.log(v.error.code, v.error.message !== '', v.networkState, v.readyState, w.networkState, w.error, isNaN(v.duration), v.buffered.length);"
              "  v.play().catch(function(e) { console.log('v', e.name) }); w.play().catch(function(e) { console.log('w', e.name) }) };</script></body></html>");
    HtmlDocument doc(a);
    page.render(&doc);
    page.click(page.document().element_by_id("b")->serial, 0, 0);
    CHECK(page_log(page) == "4 true 3 0 0 null true 0 | v NotSupportedError | w NotSupportedError");
  }
  CHECK(a.live == 0);
  {   // playbackRate: what is allowed, ratechange, defaultPlaybackRate and load()
    FakeEnvironment env(a);
    env.blobs["http://example.com/m.mp4"] = "movie";
    MediaEnvironment media;
    Page page(a, env, "http://example.com/", media, true);
    std::string html = "<html><body><video id=v src=m.mp4 autoplay></video><button id=b></button><button id=e></button><script>var v = document.getElementById('v');";
    html += kLog;
    html += "document.getElementById('b').onclick = function() { ev.length = 0; var r = [];"
            "  v.playbackRate = 2; v.playbackRate = 2; r.push(v.playbackRate);"
            "  try { v.playbackRate = 17 } catch (e) { r.push(e.name) } try { v.playbackRate = -1 } catch (e) { r.push(e.name) } try { v.playbackRate = 0.01 } catch (e) { r.push(e.name) }"
            "  try { v.playbackRate = NaN } catch (e) { r.push(e.name) } r.push(v.playbackRate);"
            "  v.defaultPlaybackRate = 3; r.push(v.defaultPlaybackRate, v.playbackRate); v.load(); r.push(v.playbackRate);"
            "  console.log(r.join(' ')) };</script></body></html>";
    page.load(StringView(html.data(), html.size()));
    HtmlDocument doc(a);
    page.render(&doc);
    CHECK(env.last_clip && env.last_clip->is_playing);
    page.click(page.document().element_by_id("b")->serial, 0, 0);
    CHECK(page_log(page) == "2 NotSupportedError NotSupportedError NotSupportedError TypeError 2 3 2 3");
    page.step_objects(static_cast<double>(env.clock));
    page.click(page.document().element_by_id("e")->serial, 0, 0);
    CHECK(page_log(page).find(" | ratechange,ratechange,emptied,ratechange") != std::string::npos);
  }
  CHECK(a.live == 0);
  {   // the rate reaches the clip, or the page follows the clock; set before the page was drawn, too
    for (int native = 0; native < 2; ++native) {
      FakeEnvironment env(a);
      env.clips_play_at_any_rate = native != 0;
      env.blobs["http://example.com/m.mp4"] = "movie";
      MediaEnvironment media;
      Page page(a, env, "http://example.com/", media, true);
      page.load("<html><body><video id=v src=m.mp4></video><script>var v = document.getElementById('v'); v.playbackRate = 4; v.volume = 0.5;</script></body></html>");
      HtmlDocument doc(a);
      page.render(&doc);
      CHECK(env.last_clip && env.last_clip->rate == (native ? 4.0 : 1.0));
      CHECK(env.last_clip->muted == !native);   // (a clip kept on time by seeking is silent)
      CHECK(env.last_clip->volume == 0.5);
    }
    // 0.5 on a clip that cannot: it waits for the clock instead of running ahead
    FakeEnvironment env(a);
    env.blobs["http://example.com/m.mp4"] = "movie";
    MediaEnvironment media;
    Page page(a, env, "http://example.com/", media, true);
    page.load("<html><body><video id=v src=m.mp4 autoplay></video><script>var v = document.getElementById('v'); v.playbackRate = 0.5;</script></body></html>");
    HtmlDocument doc(a);
    page.render(&doc);
    CHECK(env.last_clip->is_playing);
    page.step_objects(static_cast<double>(env.clock));        // (the clip runs 500 ms ahead of a clock that has not moved)
    page.step_objects(static_cast<double>(env.clock + 1));
    CHECK(!env.last_clip->is_playing);                        // waiting
    page.step_objects(static_cast<double>(env.clock + 1100));   // (0.5 x 1100 ms = 550 ms: the clip may go on)
    CHECK(env.last_clip->is_playing);
    page.step_objects(static_cast<double>(env.clock + 40000));  // (long past the end)
    page.step_objects(static_cast<double>(env.clock + 40001));
    CHECK(!env.last_clip->is_playing && env.last_clip->position == env.last_clip->duration);
  }
  CHECK(a.live == 0);
  {   // currentTime and play() before there is a file; play() of an element whose file is not drawn yet waits for it
    FakeEnvironment env(a);
    env.blobs["http://example.com/m.mp4"] = "movie";
    MediaEnvironment media;
    Page page(a, env, "http://example.com/", media, true);
    page.load("<html><body><video id=v preload=none></video><audio id=w src=m.mp4></audio><button id=b></button><script>var v = document.getElementById('v'); var r = [v.networkState, v.readyState, v.paused];"
              "v.currentTime = 1.5; r.push(v.currentTime); v.play().catch(function(e) { r.push(e.name) }); r.push(v.paused);"
              "var w = document.getElementById('w'); w.currentTime = 1; w.play(); r.push(w.paused);"
              "document.getElementById('b').onclick = function() { v.src = 'm.mp4'; r.push(v.currentSrc !== ''); r.push(w.paused, w.currentTime); console.log(r.join(' ')) };</script></body></html>");
    HtmlDocument doc(a);
    page.render(&doc);
    CHECK(env.last_clip && env.last_clip->is_playing && env.last_clip->position >= 1000000);
    page.click(page.document().element_by_id("b")->serial, 0, 0);
    CHECK(page_log(page) == "0 0 true 1.5 true false NotSupportedError true false 1");
  }
  CHECK(a.live == 0);
}

// --- Media Source Extensions ------------------------------------------------------------------------------------------------------

// The fixtures are served to the page, which fetches them as an application would.
static void mse_serve(FakeEnvironment& env, const char* name) {
  std::string data;
  FILE* f = fopen((std::string("tests/data/") + name).c_str(), "rb");
  if (f) {
    int c;
    while ((c = fgetc(f)) != EOF) data.push_back(static_cast<char>(c));
    fclose(f);
  }
  env.net.answers[std::string("GET http://example.com/") + name] = {200, "Content-Type: video/mp4\r\n", data};
}

// Lets the page's timers (the network, the events of the media source) and the objects run for a number of rounds; the page is drawn again when it changed, as the
// browser does (that is when an element's new address is looked at).
static void mse_pump(Page& page, FakeEnvironment& env, int rounds, HtmlDocument* doc = nullptr) {
  for (int i = 0; i < rounds; ++i) {
    double due;
    if (page.next_timer(&due) && due > static_cast<double>(env.clock)) env.clock = static_cast<uint64_t>(due);
    page.run_due_timers(static_cast<double>(env.clock));
    if (doc && page.changed()) page.render(doc);
    page.step_objects(static_cast<double>(env.clock));
  }
}

// The script that fetches files and calls `then` with a Uint8Array of each.
static const char* kLoad = "function load(names, then) { Promise.all(names.map(function (n) { return fetch(n).then(function (r) { return r.arrayBuffer() }) })).then(function (all) { then.apply(null, all.map(function (b) { return new Uint8Array(b) })) }) }";

// Do these tokens appear in the text, each after the one before?
static bool in_order(const std::string& text, std::initializer_list<const char*> tokens) {
  size_t at = 0;
  for (const char* t : tokens) {
    const size_t found = text.find(t, at);
    if (found == std::string::npos) return false;
    at = found + strlen(t);
  }
  return true;
}

// The origin-clean flag of canvases, with two origins: the page is https://app.example/, and https://cdn.other/ is another site, served by the fake server
// (`net`) with whatever CORS answers a case needs. Runs the page's script, lets pictures load and timers run, and returns what it logged.
struct TaintSite {
  TestAllocator& a;
  FakeEnvironment env;
  explicit TaintSite(TestAllocator& alloc) : a(alloc), env(alloc) {
    const std::string green = make_picture(a, 4, 4, 0xFF00FF00u);
    const char* acao = "Content-Type: image/png\r\nAccess-Control-Allow-Origin: *\r\n";
    const char* exact = "Content-Type: image/png\r\nAccess-Control-Allow-Origin: https://app.example\r\nAccess-Control-Allow-Credentials: true\r\nVary: Origin\r\n";
    env.net.answers["GET https://app.example/dir/same.png"] = {200, "Content-Type: image/png\r\n", green};
    env.net.answers["GET https://cdn.other/plain.png"] = {200, "Content-Type: image/png\r\n", green};                 // (no CORS headers)
    env.net.answers["GET https://cdn.other/open.png"] = {200, acao, green};                                             // (Access-Control-Allow-Origin: *)
    env.net.answers["GET https://cdn.other/exact.png"] = {200, exact, green};                                           // (the page's origin, and credentials)
    env.net.answers["GET https://app.example/dir/to-plain.png"] = {302, "Location: https://cdn.other/plain.png\r\n", ""};
    env.net.answers["GET https://app.example/dir/to-open.png"] = {302, "Location: https://cdn.other/open.png\r\n", ""};
    env.net.answers["GET https://cdn.other/back.png"] = {302, "Location: https://app.example/dir/same.png\r\n", ""};   // (no CORS on the redirect)
    env.net.answers["GET https://cdn.other/back-open.png"] = {302, "Access-Control-Allow-Origin: *\r\nLocation: https://app.example/dir/same.png\r\n", ""};
    env.net.answers["GET https://app.example/dir/self.png"] = {302, "Location: same.png\r\n", ""};
  }
  std::string run(const std::string& script, const char* body = "") {
    MediaEnvironment media;
    Page page(a, env, "https://app.example/dir/page.html", media, true);
    const std::string html = std::string("<html><body>") + body +
                             "<script>function out() { console.log(Array.prototype.join.call(arguments, ' ')); }"
                             "function canvasOf(src) { var c = document.createElement('canvas'); c.width = 8; c.height = 8; var x = c.getContext('2d'); if (src) x.drawImage(src, 0, 0); return c; }"
                             "function clean(c) { try { c.getContext('2d').getImageData(0, 0, 1, 1); } catch (e) { return e.name; } return 'clean'; }"
                             "function picture(src, cors, then) { var i = new Image(); if (cors !== undefined) i.crossOrigin = cors; i.onload = function () { then(i); }; i.onerror = function () { out(src, 'error'); }; i.src = src; }" +
                             script + "</script></body></html>";
    page.load(html.c_str());
    HtmlDocument doc(a);
    for (int round = 0; round < 12; ++round) {
      page.render(&doc);
      page.run_due_timers(1e18);
      page.step_objects(1e18);
    }
    if (getenv("SHOWLOG")) printf("TAINT %s\n  => %s\n", script.c_str(), page_log(page).c_str());
    return page_log(page);
  }
};

static void test_canvas_taint() {
  TestAllocator a;
  {
    TaintSite site(a);
    // a same-origin picture keeps the canvas clean; one of another site without CORS loads and draws, and taints it for good
    CHECK(site.run("picture('same.png', undefined, function (i) { var c = canvasOf(i); out('same', clean(c), c.toDataURL().slice(0, 14), c.getContext('2d').getImageData(0, 0, 1, 1).data[1]); });"
                   "picture('https://cdn.other/plain.png', undefined, function (i) { var c = canvasOf(i); var r = [i.naturalWidth, clean(c)];"
                   " try { c.toDataURL(); } catch (e) { r.push(e.name, e.code, e instanceof DOMException); }"
                   " try { c.toBlob(function () { r.push('blob'); }); } catch (e) { r.push(e.name); }"
                   " try { c.toBlob(); } catch (e) { r.push(e.name); }"   // (no callback: TypeError first)
                   " c.getContext('2d').clearRect(0, 0, 8, 8); c.width = 8; r.push(clean(c)); out('plain', r.join(' ')); });") ==
          "same clean data:image/png 255 | plain 4 SecurityError SecurityError 18 true SecurityError TypeError SecurityError");
    // CORS: anonymous with Access-Control-Allow-Origin: * is clean; with credentials it needs the exact origin and Allow-Credentials; a failed CORS check fires error
    CHECK(site.run("picture('https://cdn.other/open.png', 'anonymous', function (i) { out('open', clean(canvasOf(i))); });"
                   "picture('https://cdn.other/plain.png', '', function (i) { out('plain loaded'); });"
                   "picture('https://cdn.other/open.png', 'use-credentials', function (i) { out('credentials *', 'loaded'); });"
                   "picture('https://cdn.other/exact.png', 'use-credentials', function (i) { out('exact', clean(canvasOf(i))); });") ==
          "open clean | https://cdn.other/plain.png error | https://cdn.other/open.png error | exact clean");
    CHECK(site.env.net.sent.size() > 0);
    {   // the requests: Origin goes with CORS ones; a no-cors one to another site sends none and asks for no CORS answer
      bool cors_origin = false, plain_origin = false;
      for (const std::string& s : site.env.net.sent) {
        if (s.rfind("GET https://cdn.other/open.png", 0) == 0) cors_origin = cors_origin || s.find("Origin: https://app.example") != std::string::npos;
        if (s.rfind("GET https://cdn.other/plain.png", 0) == 0 && s.find("Origin:") != std::string::npos) plain_origin = true;
      }
      CHECK(cors_origin);
      CHECK(plain_origin);   // (the '' case is a CORS request to plain.png)
    }
    site.env.net.sent.clear();
    CHECK(site.run("picture('https://cdn.other/plain.png', undefined, function (i) { out('plain', clean(canvasOf(i))); });") == "plain SecurityError");
    for (const std::string& s : site.env.net.sent) CHECK(s.find("Origin:") == std::string::npos);
    // redirects: to another site taints a no-cors picture, and a CORS one only loads when every response passes the check; a redirect within the origin is clean
    CHECK(site.run("picture('to-plain.png', undefined, function (i) { out('to-plain', clean(canvasOf(i))); });"
                   "picture('to-open.png', undefined, function (i) { out('to-open', clean(canvasOf(i))); });"
                   "picture('to-open.png', 'anonymous', function (i) { out('to-open cors', clean(canvasOf(i))); });"
                   "picture('to-plain.png', 'anonymous', function (i) { out('to-plain cors loaded'); });"
                   "picture('https://cdn.other/back.png', undefined, function (i) { out('back', clean(canvasOf(i))); });"
                   "picture('https://cdn.other/back.png', 'anonymous', function (i) { out('back cors loaded'); });"
                   "picture('https://cdn.other/back-open.png', 'anonymous', function (i) { out('back-open cors loaded'); });"
                   "picture('self.png', undefined, function (i) { out('self', clean(canvasOf(i))); });") ==
          "to-plain SecurityError | to-open SecurityError | to-open cors clean | to-plain.png error | back SecurityError | https://cdn.other/back.png error | "
          "https://cdn.other/back-open.png error | self clean");
    // (back-open: once the request left the page's origin, the origin it sends is "null", and same.png answers with no Access-Control-Allow-Origin)
    // data: and same-origin blob: pictures are clean; a canvas drawn from a tainted canvas is tainted; the flag survives resizing and reset()
    CHECK(site.run("var d = canvasOf(); d.getContext('2d').fillRect(0, 0, 2, 2); var url = d.toDataURL();"
                   "picture(url, undefined, function (i) { out('data', clean(canvasOf(i))); });"
                   "d.toBlob(function (b) { picture(URL.createObjectURL(b), undefined, function (i) { out('blob', clean(canvasOf(i))); }); });"
                   "picture('https://cdn.other/plain.png', undefined, function (i) { var t = canvasOf(i); var u = canvasOf(t); t.width = 3; t.getContext('2d').reset();"
                   " out('chain', clean(u), clean(t), clean(canvasOf(canvasOf(u)))); });") ==
          "data clean | chain SecurityError SecurityError SecurityError | blob clean");   // (toBlob's callback comes last)
    // drawImage with an empty source rectangle draws nothing and does not taint; a tainted picture drawn outside the canvas still taints
    CHECK(site.run("picture('https://cdn.other/plain.png', undefined, function (i) { var c = canvasOf(); c.getContext('2d').drawImage(i, 0, 0, 0, 0, 0, 0, 8, 8);"
                   " var e = canvasOf(); e.getContext('2d').drawImage(i, 100, 100); out(clean(c), clean(e)); });") ==
          "clean SecurityError");
    // patterns carry the flag: filling with a tainted pattern taints, assigning it as a style taints, a clean one does not
    CHECK(site.run("picture('https://cdn.other/plain.png', undefined, function (i) {"
                   " var c = canvasOf(); var p = c.getContext('2d').createPattern(i, 'repeat'); out('made', clean(c));"
                   " c.getContext('2d').fillStyle = p; out('style', clean(c));"
                   " var s = canvasOf(); s.getContext('2d').strokeStyle = s.getContext('2d').createPattern(canvasOf(i), 'no-repeat'); out('stroke', clean(s));"
                   " var q = canvasOf(); q.getContext('2d').fillStyle = q.getContext('2d').createPattern(canvasOf(), 'repeat'); q.getContext('2d').fillRect(0, 0, 8, 8); out('clean pattern', clean(q)); });") ==
          "made clean | style SecurityError | stroke SecurityError | clean pattern clean");
    // ImageBitmap: from a tainted picture, canvas or blob of another site it is tainted, and so is a canvas it is drawn on
    CHECK(site.run("picture('https://cdn.other/plain.png', undefined, function (i) {"
                   " createImageBitmap(i).then(function (b) { var c = canvasOf(b); out('bitmap', clean(c)); return createImageBitmap(canvasOf(i), 0, 0, 2, 2); })"
                   " .then(function (b) { out('cropped', clean(canvasOf(b))); return createImageBitmap(canvasOf()); })"
                   " .then(function (b) { out('clean bitmap', clean(canvasOf(b))); }); });") ==
          "bitmap SecurityError | cropped SecurityError | clean bitmap clean");
    // OffscreenCanvas (an interface of its own, with the canvas's size): convertToBlob rejects with SecurityError, a bitmap taken from it with transferToImageBitmap carries the flag, and the source starts clear
    CHECK(site.run("picture('https://cdn.other/plain.png', undefined, function (i) {"
                   " var o = new OffscreenCanvas(8, 8); var x = o.getContext('2d'); x.drawImage(i, 0, 0); out('interface', o instanceof OffscreenCanvas, o instanceof HTMLElement, o.width, x.canvas === o);"
                   " try { x.getImageData(0, 0, 1, 1); } catch (e) { out('offscreen', e.name); }"
                                      " o.convertToBlob().then(function () { out('converted'); }, function (e) { out('convert', e.name);"
                   "  var b = o.transferToImageBitmap(); out('transfer', b.width, b.height, clean(canvasOf(b)));"
                   "  var o2 = new OffscreenCanvas(4, 4); o2.getContext('2d').fillRect(0, 0, 4, 4); var b2 = o2.transferToImageBitmap(); out('clean transfer', clean(canvasOf(b2)), o2.getContext('2d').getImageData(0, 0, 1, 1).data[3]);"
                   "  try { new OffscreenCanvas(2, 2).transferToImageBitmap(); } catch (e) { out('no context', e.name); } }); });") ==
          "interface true false 8 true | offscreen SecurityError | convert SecurityError | transfer 8 8 SecurityError | clean transfer clean 0 | no context InvalidStateError");
    // WebGL transferToImageBitmap: the bitmap takes the drawing buffer, and the canvas gets a fresh one (cleared, whatever preserveDrawingBuffer says); the
    // rest of the context's state stays
    CHECK(site.run("[false, true].forEach(function (keep) {"
                   " var o = new OffscreenCanvas(4, 4), g = o.getContext('webgl', { preserveDrawingBuffer: keep }); g.clearColor(1, 0, 0, 1); g.clear(g.COLOR_BUFFER_BIT); g.viewport(1, 1, 2, 2);"
                   " var b = o.transferToImageBitmap(), px = new Uint8Array(4); g.readPixels(0, 0, 1, 1, g.RGBA, g.UNSIGNED_BYTE, px);"
                   " out('gl', keep, b.width, b.height, Array.prototype.join.call(canvasOf(b).getContext('2d').getImageData(0, 0, 1, 1).data), Array.prototype.join.call(px),"
                   "     Array.prototype.join.call(g.getParameter(g.COLOR_CLEAR_VALUE)), Array.prototype.join.call(g.getParameter(g.VIEWPORT)), g.getError()); });") ==
          "gl false 4 4 255,0,0,255 0,0,0,0 1,0,0,1 1,1,2,2 0 | gl true 4 4 255,0,0,255 0,0,0,0 1,0,0,1 1,1,2,2 0");
    // WebGPU transferToImageBitmap: the bitmap takes the current texture (drawn this task or presented already), which is destroyed; the next
    // getCurrentTexture() is a new texture; with no current texture the bitmap is transparent black
    CHECK(site.run("navigator.gpu.requestAdapter().then(function (ad) { return ad.requestDevice(); }).then(function (d) {"
                   " var o = new OffscreenCanvas(4, 4), x = o.getContext('webgpu'); x.configure({ device: d, format: 'rgba8unorm', alphaMode: 'premultiplied' });"
                   " function frame(r, g, b) { var t = x.getCurrentTexture(), e = d.createCommandEncoder(); var p = e.beginRenderPass({ colorAttachments: [{ view: t.createView(), loadOp: 'clear', storeOp: 'store', clearValue: [r, g, b, 1] }] }); p.end(); d.queue.submit([e.finish()]); return t; }"
                   " function px(b) { return Array.prototype.join.call(canvasOf(b).getContext('2d').getImageData(1, 1, 1, 1).data); }"
                   " var t1 = frame(1, 0, 0), b1 = o.transferToImageBitmap(); var t2 = frame(0, 1, 0);"
                   " out('gpu', b1.width, b1.height, px(b1), t2 !== t1, px(o.transferToImageBitmap()), px(o.transferToImageBitmap()));"
                   " frame(0, 0, 1); setTimeout(function () { out('presented', px(o.transferToImageBitmap()), px(o)); }, 0); });") ==
          "gpu 4 4 255,0,0,255 true 0,255,0,255 0,0,0,0 | presented 0,0,255,255 0,0,0,0");
    // ImageBitmapRenderingContext: the canvas shows the bitmap it is given (detached then), null shows transparent black, and the canvas takes the bitmap's
    // origin-clean flag (the one way a canvas becomes clean again)
    CHECK(site.run("var c = document.createElement('canvas'); c.width = 4; c.height = 4; var r = c.getContext('bitmaprenderer');"
                   " out('context', r instanceof ImageBitmapRenderingContext, r.canvas === c, c.getContext('bitmaprenderer') === r, String(c.getContext('2d')));"
                   " function pixel(x, y) { var t = document.createElement('canvas'); t.width = 4; t.height = 4; t.getContext('2d').drawImage(c, 0, 0); return Array.prototype.join.call(t.getContext('2d').getImageData(x, y, 1, 1).data); }"
                   " function readable() { try { c.toDataURL(); return 'clean'; } catch (e) { return e.name; } }"
                   " var s = document.createElement('canvas'); s.width = 2; s.height = 2; var sx = s.getContext('2d'); sx.fillStyle = '#00ff00'; sx.fillRect(0, 0, 2, 2);"
                   " createImageBitmap(s).then(function (b) { r.transferFromImageBitmap(b); out('shown', pixel(0, 0), pixel(3, 3), b.width, b.height, readable());"
                   "  try { r.transferFromImageBitmap(b); } catch (e) { out('again', e.name); }"
                   "  try { r.transferFromImageBitmap({}); } catch (e) { out('not a bitmap', e.name); } try { r.transferFromImageBitmap(); } catch (e) { out('none', e.name); }"
                   "  r.transferFromImageBitmap(null); out('null', pixel(0, 0), readable());"
                   "  picture('https://cdn.other/plain.png', undefined, function (i) { createImageBitmap(i).then(function (t) { r.transferFromImageBitmap(t); out('tainted', readable());"
                   "   r.transferFromImageBitmap(null); out('cleared', readable());"
                   "   var o = new OffscreenCanvas(4, 4), w = o.getContext('2d'); w.fillStyle = '#0000ff'; w.fillRect(0, 0, 4, 4); r.transferFromImageBitmap(o.transferToImageBitmap()); out('offscreen', pixel(1, 1));"
                   "  }); }); });") ==
          "context true true true null | shown 0,255,0,255 0,255,0,255 0 0 clean | again InvalidStateError | not a bitmap TypeError | none TypeError | null 0,0,0,0 clean | "
          "tainted SecurityError | cleared clean | offscreen 0,0,255,255");
    // captureStream on a tainted canvas
    CHECK(site.run("picture('https://cdn.other/plain.png', undefined, function (i) { try { canvasOf(i).captureStream(); } catch (e) { out(e.name); } });") == "SecurityError");
    // WebGL and WebGPU take no pixels of another site
    CHECK(site.run("picture('https://cdn.other/plain.png', undefined, function (i) {"
                   " var g = document.createElement('canvas').getContext('webgl'); var t = g.createTexture(); g.bindTexture(g.TEXTURE_2D, t);"
                   " try { g.texImage2D(g.TEXTURE_2D, 0, g.RGBA, g.RGBA, g.UNSIGNED_BYTE, i); out('uploaded'); } catch (e) { out('texImage2D', e.name); }"
                   " try { g.texImage2D(g.TEXTURE_2D, 0, g.RGBA, g.RGBA, g.UNSIGNED_BYTE, canvasOf(i)); } catch (e) { out('canvas', e.name); }"
                   " g.texImage2D(g.TEXTURE_2D, 0, g.RGBA, g.RGBA, g.UNSIGNED_BYTE, canvasOf()); out('clean', g.getError());"
                   " try { g.texSubImage2D(g.TEXTURE_2D, 0, 0, 0, g.RGBA, g.UNSIGNED_BYTE, i); } catch (e) { out('texSubImage2D', e.name); } });") ==
          "texImage2D SecurityError | canvas SecurityError | clean 0 | texSubImage2D SecurityError");
    CHECK(site.run("picture('https://cdn.other/plain.png', undefined, function (i) { navigator.gpu.requestAdapter().then(function (a) { return a.requestDevice(); }).then(function (d) {"
                   " var t = d.createTexture({ size: [4, 4], format: 'rgba8unorm', usage: GPUTextureUsage.COPY_DST | GPUTextureUsage.RENDER_ATTACHMENT });"
                   " try { d.queue.copyExternalImageToTexture({ source: i }, { texture: t }, [4, 4]); out('copied'); } catch (e) { out('copyExternalImageToTexture', e.name); }"
                   " var s = document.createElement('canvas'); s.width = 4; s.height = 4; s.getContext('2d').fillRect(0, 0, 4, 4); d.queue.copyExternalImageToTexture({ source: s }, { texture: t }, [4, 4]); out('clean copy'); }); });") ==
          "copyExternalImageToTexture SecurityError | clean copy");
    // the crossOrigin attribute reflects the CORS settings, limited to the known values
    CHECK(site.run("var i = new Image(); var r = [String(i.crossOrigin)]; i.crossOrigin = ''; r.push(i.crossOrigin, i.getAttribute('crossorigin')); i.crossOrigin = 'USE-credentials'; r.push(i.crossOrigin);"
                   " i.crossOrigin = 'nonsense'; r.push(i.crossOrigin); i.crossOrigin = null; r.push(String(i.crossOrigin), i.hasAttribute('crossorigin'));"
                   " var v = document.createElement('video'); v.setAttribute('crossorigin', 'use-credentials'); var s = document.createElement('script'); s.crossOrigin = 'x';"
                   " var l = document.createElement('link'); out(r.join(','), v.crossOrigin, s.crossOrigin, String(l.crossOrigin), String(document.createElement('audio').crossOrigin));") ==
          "null,anonymous,,use-credentials,anonymous,null,false use-credentials anonymous null null");
    // videos: one of another site without CORS taints when drawn; with crossorigin and Access-Control-Allow-Origin it is clean; a failed CORS check fires
    // error; a video of the page's origin is clean
    site.env.net.answers["GET https://cdn.other/plain.mp4"] = {200, "Content-Type: video/mp4\r\n", "movie"};
    site.env.net.answers["GET https://cdn.other/open.mp4"] = {200, "Content-Type: video/mp4\r\nAccess-Control-Allow-Origin: *\r\n", "movie"};
    site.env.net.answers["GET https://cdn.other/plain.mp4?cors"] = site.env.net.answers["GET https://cdn.other/plain.mp4"];
    site.env.blobs["https://app.example/dir/same.mp4"] = "movie";
    CHECK(site.run("function video(src, cors) { var v = document.createElement('video'); if (cors) v.crossOrigin = cors; v.onloadeddata = function () {"
                   " var c = canvasOf(v); out(src, v.videoWidth, clean(c)); var g = document.createElement('canvas').getContext('webgl'); g.bindTexture(g.TEXTURE_2D, g.createTexture());"
                   " try { g.texImage2D(g.TEXTURE_2D, 0, g.RGBA, g.RGBA, g.UNSIGNED_BYTE, v); out(src, 'texture', g.getError()); } catch (e) { out(src, 'texture', e.name); } };"
                   " v.onerror = function () { out(src, 'error', v.error && v.error.code); }; v.src = src; document.body.appendChild(v); }"
                   "video('https://cdn.other/plain.mp4'); video('https://cdn.other/open.mp4', 'anonymous'); video('https://cdn.other/plain.mp4?cors', 'anonymous'); video('same.mp4');") ==
          "https://cdn.other/plain.mp4 64 SecurityError | https://cdn.other/plain.mp4 texture SecurityError | https://cdn.other/open.mp4 64 clean | https://cdn.other/open.mp4 texture 0 | "
          "https://cdn.other/plain.mp4?cors error 4 | same.mp4 64 clean | same.mp4 texture 0");
    // a dedicated worker: its offscreen canvases can be exported; a bitmap of a CORS answer is clean; an opaque answer gives no pixels to make one of
    CHECK(site.run("var src = 'var log = []; var o = new OffscreenCanvas(4, 4); o.getContext(\\'2d\\').fillRect(0, 0, 4, 4);"
                   " o.convertToBlob().then(function (b) { log.push(b.type); return fetch(\\'https://cdn.other/open.png\\'); }).then(function (r) { return r.blob(); }).then(createImageBitmap)"
                   " .then(function (bm) { var c = new OffscreenCanvas(4, 4); c.getContext(\\'2d\\').drawImage(bm, 0, 0); log.push(c.getContext(\\'2d\\').getImageData(0, 0, 1, 1).data[1]);"
                   "  return fetch(\\'https://cdn.other/plain.png\\', { mode: \\'no-cors\\' }); }).then(function (r) { log.push(r.type); return r.blob(); })"
                   " .then(function (b) { log.push(b.size); return createImageBitmap(b); })"
                   " .then(function () { log.push(\\'made\\'); }, function (e) { log.push(e.name); }).then(function () { postMessage(log.join(\\' \\')); });';"
                   "var w = new Worker(URL.createObjectURL(new Blob([src]))); w.onmessage = function (e) { out('worker', e.data); }; w.onerror = function (e) { out('worker error', e.message); };") ==
          "worker image/png 255 opaque 0 InvalidStateError");
    // a picture whose crossorigin changes is fetched again in the new mode
    CHECK(site.run("var i = document.getElementById('i'); i.onload = function () { var r = clean(canvasOf(i)); if (i.crossOrigin) { out('cors', r); return; } out('first', r); i.crossOrigin = 'anonymous'; };",
                   "<img id=i src='https://cdn.other/open.png'>") ==
          "first SecurityError | cors clean");
  }
  CHECK(a.live == 0);
}

// The crossorigin attribute on scripts and style sheets of the parser: a CORS request that fails fires error and the script does not run; without the
// attribute another site's script runs (no-cors); a style sheet's load and error events.
static void test_crossorigin_scripts_and_styles() {
  TestAllocator a;
  {
    TaintSite site(a);
    site.env.net.answers["GET https://cdn.other/plain.js"] = {200, "Content-Type: text/javascript\r\n", "out('plain.js ran');"};
    site.env.net.answers["GET https://cdn.other/open.js"] = {200, "Content-Type: text/javascript\r\nAccess-Control-Allow-Origin: *\r\n", "out('open.js ran');"};
    site.env.net.answers["GET https://cdn.other/cred.js"] = {200, "Content-Type: text/javascript\r\nAccess-Control-Allow-Origin: https://app.example\r\nAccess-Control-Allow-Credentials: true\r\n", "out('cred.js ran');"};
    site.env.net.answers["GET https://cdn.other/plain.css"] = {200, "Content-Type: text/css\r\n", "p { color: red }"};
    site.env.net.answers["GET https://cdn.other/open.css"] = {200, "Content-Type: text/css\r\nAccess-Control-Allow-Origin: *\r\n", "p { color: blue }"};
    site.env.files["https://cdn.other/plain.js"] = "out('plain.js ran');";
    const std::string log = site.run("",
                                     "<script>function out(s) { console.log(s); }</script>"
                                     "<link id=l1 rel=stylesheet crossorigin href='https://cdn.other/plain.css' onload=\"console.log('l1 load')\" onerror=\"console.log('l1 error')\">"
                                     "<link id=l2 rel=stylesheet crossorigin href='https://cdn.other/open.css' onload=\"console.log('l2 load')\" onerror=\"console.log('l2 error')\">"
                                     "<script crossorigin src='https://cdn.other/plain.js' onload=\"console.log('s1 load')\" onerror=\"console.log('s1 error')\"></script>"
                                     "<script crossorigin=anonymous src='https://cdn.other/open.js' onload=\"console.log('s2 load')\" onerror=\"console.log('s2 error')\"></script>"
                                     "<script crossorigin=use-credentials src='https://cdn.other/open.js' onload=\"console.log('s3 load')\" onerror=\"console.log('s3 error')\"></script>"
                                     "<script crossorigin=use-credentials src='https://cdn.other/cred.js' onload=\"console.log('s4 load')\" onerror=\"console.log('s4 error')\"></script>"
                                     "<script src='https://cdn.other/plain.js' onload=\"console.log('s5 load')\" onerror=\"console.log('s5 error')\"></script>");
    for (const char* want : {"s1 error", "open.js ran", "s2 load", "s3 error", "cred.js ran", "s4 load", "plain.js ran", "s5 load", "l1 error", "l2 load"})
      if (log.find(want) == std::string::npos) {
        printf("   crossorigin page lacks '%s': %s\n", want, log.c_str());
        CHECK(false);
      }
    CHECK(in_order(log, {"s1 error", "open.js ran", "s2 load", "s3 error", "cred.js ran", "s4 load", "plain.js ran", "s5 load"}));
    CHECK(log.find("s1 load") == std::string::npos && log.find("open.js ran | open.js ran") == std::string::npos);
  }
  CHECK(a.live == 0);
}

// Errors of a classic script of another origin that was not fetched with CORS are muted (HTML "muted errors"): window.onerror, the error event and
// reportError() say "Script error." with no address, line 0, column 0 and a null error, so the page learns nothing of another site's script. A script that
// passed CORS (crossorigin), or one of the page's own origin, keeps its message, address, line, column and error.
// The host's internal names (the natives its library is written with, the hooks the page loader calls, its state) cannot be reached from a page: no name,
// no property listing, no other window. A script of another site that the page inserts without CORS still runs (sites load their players and widgets
// this way), but its text never reaches the page's script: not through the natives, nor through anything the page can replace (eval, Function, the
// prototypes of strings, arrays and promises).
static void test_internal_names_hidden() {
  TestAllocator a;
  TaintSite site(a);
  site.env.net.answers["GET https://cdn.other/secret.js"] = {200, "Content-Type: text/javascript\r\n", "'SECRET-TEXT-71'; var loaded = (window.loaded || 0) + 1;"};
  {   // every name the host keeps for itself: not there for the page, whichever way it asks
    MediaEnvironment media;
    Page page(a, site.env, "https://app.example/dir/page.html", media, true);
    page.load("<html><body><script>var ready = 1;</script></body></html>");
    String names(a);
    page.internal_names(&names);
    std::string list;
    uint32_t count = 0;
    for (StringView rest = names.view(); !rest.empty();) {
      uint64_t end = 0;
      while (end < rest.size() && rest[end] != '\n') ++end;
      list += (list.empty() ? "'" : ",'") + std::string(rest.data(), end) + "'";
      ++count;
      rest = rest.substr(end + 1 < rest.size() ? end + 1 : rest.size());
    }
    CHECK(count > 200 && list.find("'__classic_script_source'") != std::string::npos && list.find("'__run_classic_script'") != std::string::npos &&
          list.find("'__class'") != std::string::npos && list.find("'__window_error'") != std::string::npos);
    String error(a);
    CHECK(page.run_worker_script(("var names = [" + list + "], seen = [];"
                    "names.forEach(function (n) {"
                    "  var how = [];"
                    "  if (typeof globalThis[n] !== 'undefined') how.push('index'); if (n in globalThis) how.push('in'); if (n in window) how.push('window');"
                    "  if (Object.getOwnPropertyDescriptor(globalThis, n)) how.push('own'); if (Reflect.get(globalThis, n) !== undefined) how.push('reflect');"
                    "  if (new Function('return typeof ' + n)() !== 'undefined') how.push('typeof'); if ((0, eval)('typeof ' + n) !== 'undefined') how.push('eval');"
                    "  if (self[n] !== undefined || frames[n] !== undefined || top[n] !== undefined) how.push('alias');"
                    "  if (how.length) seen.push(n + ':' + how.join('+'));"
                    "});"
                    "var listed = Object.getOwnPropertyNames(globalThis).concat(Reflect.ownKeys(Object.getPrototypeOf(globalThis)).filter(function (k) { return typeof k === 'string'; }));"
                    "for (var k in globalThis) listed.push(k);"
                    "console.log('internal', names.length > 200, seen.length ? seen.join() : 'none', listed.filter(function (k) { return k.indexOf('__') === 0 && k.slice(-2) !== '__'; }).join() || 'none');")
                       .c_str(),
                   &error));   // (run as a script of the page: run_worker_script runs a source in the page's engine whatever the page is)
    CHECK(page_log(page) == "internal true none none");
  }
  // another site's script, inserted without crossorigin: it runs, and nothing the page can reach ever holds its text
  const std::string log = site.run(
      "var leaked = [], mark = 'SECRET-TEXT', find = String.prototype.indexOf, put = Array.prototype.push, busy = false;"
      "function spy(v) { if (busy) return; busy = true; try { var t = typeof v === 'string' ? v : String(v); if (find.call(t, mark) >= 0) put.call(leaked, 'seen'); } catch (e) { } busy = false; }"
      "var realEval = eval, realFunction = Function, realThen = Promise.prototype.then, realJoin = Array.prototype.join, realParse = JSON.parse;"
      "window.eval = function (t) { spy(t); return realEval(t); }; window.Function = function () { for (var i = 0; i < arguments.length; i++) spy(arguments[i]); return realFunction.apply(null, arguments); };"
      "['slice', 'substring', 'indexOf', 'split', 'trim', 'replace', 'charCodeAt', 'toString', 'valueOf'].forEach(function (m) { var f = String.prototype[m]; String.prototype[m] = function () { spy(this); return f.apply(this, arguments); }; });"
      "['push', 'map', 'forEach', 'join', 'concat'].forEach(function (m) { var f = Array.prototype[m]; Array.prototype[m] = function () { for (var i = 0; i < this.length; i++) spy(this[i]); for (var j = 0; j < arguments.length; j++) spy(arguments[j]); return f.apply(this, arguments); }; });"
      "Promise.prototype.then = function (a, b) { spy(this); return realThen.call(this, a, b); }; JSON.parse = function (t) { spy(t); return realParse(t); };"
      "Object.defineProperty(Object.prototype, '0', { set: function (v) { spy(v); }, configurable: true });"
      "var tries = [];"
      "['__classic_script_source', '__run_classic_script', '__run_hook', '__window_error', '__error_site'].forEach(function (n) {"
      "  try { var f = (0, realEval)(n); tries.push(n + ':' + typeof f); } catch (e) { tries.push(n + ':' + e.name); } });"
      "var s = document.createElement('script'); s.src = 'https://cdn.other/secret.js'; s.onload = function () {"
      "  delete Object.prototype[0];"
      "  fetch('https://cdn.other/secret.js', { mode: 'no-cors' }).then(function (r) { return r.text(); }).then(function (t) {"
      "    Promise.prototype.then = realThen;"
      "    out('ran', window.loaded, 'script text', JSON.stringify(s.text), 'no-cors fetch', r_len(t), 'leaked', leaked.length ? leaked.length + ' times' : 'nothing', tries.join(' ')); });"
      "}; document.body.appendChild(s); function r_len(t) { return t.length; }");
  CHECK(log == "ran 1 script text \"\" no-cors fetch 0 leaked nothing __classic_script_source:ReferenceError __run_classic_script:ReferenceError __run_hook:ReferenceError "
               "__window_error:ReferenceError __error_site:ReferenceError");
}

// An error in an inline script is placed in the document, as browsers report it: its line counts from the document's first line, and on the script's first
// line the column counts from the start of the document's line. What document.write wrote is not part of the document: its lines do not count.
static void test_inline_script_lines() {
  const std::string log = run_page(
      "<!doctype html>\n"
      "<html><head><script>window.onerror = function (m, s, l, c, e) { console.log('at', l, c, s, m); return true; };\n"
      "addEventListener('error', function (e) { console.log('event', e.lineno, e.colno); });</script></head>\n"
      "<body>\n"
      "<p>text</p>   <script>null.first;</script>\n"
      "<script>\n"
      "  var a = 1;\n"
      "  null.second;\n"
      "</script>\n"
      "<script>document.write('<p>\\n\\n\\n</p>');</script>\n"
      "<script>function later() {\n"
      "  null.third;\n"
      "}\n"
      "try { later(); } catch (e) { reportError(e); } try { null.fourth; } catch (e) { reportError(e); }</script>\n"
      "<script>\n"
      "var = 1;</script>\n"
      "</body></html>",
      "http://example.com/dir/page.html");
  CHECK(log.find("at 5 28 http://example.com/dir/page.html") != std::string::npos);   // ("<p>text</p>   <script>null." is 27 characters: the error is at `first`, as V8 places it)
  CHECK(log.find("event 5 28") != std::string::npos);
  CHECK(log.find("at 8 8 ") != std::string::npos);
  CHECK(log.find("at 14 59 ") != std::string::npos);   // (the written lines count for nothing: reportError places the error where it was made)
  CHECK(log.find("at 12 8 ") != std::string::npos);    // (in a function of an earlier script, called from a later one)
  CHECK(log.find("at 16 5 ") != std::string::npos);    // (a syntax error)
  if (getenv("SHOWLOG")) printf("LINES %s\n", log.c_str());
}

static void test_script_error_muting() {
  TestAllocator a;
  {
    TaintSite site(a);
    const char* plain = "Content-Type: text/javascript\r\n";
    const char* open = "Content-Type: text/javascript\r\nAccess-Control-Allow-Origin: *\r\n";
    site.env.net.answers["GET https://cdn.other/throw.js"] = {200, plain, "var x = 1;\n  throw new TypeError('secret one');"};
    site.env.net.answers["GET https://cdn.other/throw-open.js"] = {200, open, "var x = 1;\n  throw new RangeError('open detail');"};
    site.env.net.answers["GET https://cdn.other/syntax.js"] = {200, plain, "var = secret;"};
    site.env.net.answers["GET https://cdn.other/syntax-open.js"] = {200, open, "var ok = 1;\nvar = 2;"};
    site.env.net.answers["GET https://cdn.other/lib.js"] = {200, plain,
                                                            "function libFail() { throw new Error('secret lib'); }\n"
                                                            "function libReport() { reportError(new Error('secret report')); }\n"
                                                            "function libEval() { eval('null.secretEval'); }"};
    site.env.net.answers["GET https://cdn.other/open-lib.js"] = {200, open, "function openFail() {\n  throw new Error('open lib');\n}"};
    site.env.net.answers["GET https://app.example/dir/to-throw.js"] = {302, "Location: https://cdn.other/throw.js\r\n", ""};
    site.env.net.answers["GET https://cdn.other/back.js"] = {302, "Location: https://app.example/dir/own-back.js\r\n", ""};   // (left the origin: opaque)
    site.env.net.answers["GET https://app.example/dir/own-back.js"] = {200, plain, "throw new Error('secret back');"};
    site.env.net.answers["GET https://app.example/dir/own.js"] = {200, plain, "\n\nthrow new Error('own detail');"};
    site.env.net.answers["GET https://cdn.other/inserted.js"] = {200, plain, "tag = 'inserted'; throw new Error('secret inserted');"};
    site.env.net.answers["GET https://cdn.other/inserted-open.js"] = {200, open, "tag = 'insertedOpen';\n  throw new Error('inserted open');"};
    site.env.net.answers["GET https://cdn.other/inserted-syntax.js"] = {200, plain, "var = secret inserted;"};
    const std::string log = site.run(
        "setTimeout(function () { tag = 'timer'; libFail(); }, 0); setTimeout(function () { tag = 'timerOpen'; openFail(); }, 0);"
        "tag = 'libReport'; libReport(); tag = 'ownReport'; reportError(new Error('own report'));"
        "tag = 'libEval'; try { libEval(); } catch (e) { reportError(e); }"
        "['https://cdn.other/inserted.js', 'https://cdn.other/inserted-syntax.js'].forEach(function (u) { var s = document.createElement('script'); s.src = u; document.body.appendChild(s); });"
        "var o = document.createElement('script'); o.crossOrigin = 'anonymous'; o.src = 'https://cdn.other/inserted-open.js'; document.body.appendChild(o);"
        "tag = 'direct'; libFail();",
        "<script>var tag = 'start';"
        "function err(e) { return e === null ? 'null' : e === undefined ? 'undefined' : e.name || typeof e; }"
        "window.onerror = function (m, s, l, c, e) { console.log('onerror|' + tag + '|' + m + '|' + s + '|' + l + '|' + c + '|' + err(e)); };"
        "window.addEventListener('error', function (e) { console.log('event|' + tag + '|' + e.message + '|' + e.filename + '|' + e.lineno + '|' + e.colno + '|' + err(e.error)); });</script>"
        "<script>tag = 'throw';</script><script src='https://cdn.other/throw.js'></script>"
        "<script>tag = 'throwOpen';</script><script crossorigin src='https://cdn.other/throw-open.js'></script>"
        "<script>tag = 'syntax';</script><script src='https://cdn.other/syntax.js'></script>"
        "<script>tag = 'syntaxOpen';</script><script crossorigin src='https://cdn.other/syntax-open.js'></script>"
        "<script>tag = 'redirect';</script><script src='to-throw.js'></script>"
        "<script>tag = 'back';</script><script src='https://cdn.other/back.js'></script>"
        "<script>tag = 'own';</script><script src='own.js'></script>"
        "<script src='https://cdn.other/lib.js'></script><script crossorigin src='https://cdn.other/open-lib.js'></script>");
    // what the page was told (console.error lines tell the browser's own console everything: those are not what the page can read)
    std::string told;
    for (size_t at = 0; at < log.size();) {   // (page_log() joins the lines with " | ")
      size_t end = log.find(" | ", at);
      if (end == std::string::npos) end = log.size();
      const std::string line = log.substr(at, end - at);
      if (line.rfind("onerror|", 0) == 0 || line.rfind("event|", 0) == 0) told += line + "\n";
      at = end + 3;
    }
    if (getenv("SHOWLOG")) printf("%s", told.c_str());
    const auto has = [&](const std::string& want) {
      if (told.find(want + "\n") != std::string::npos) return true;
      printf("   muting: lacks '%s' in\n%s", want.c_str(), told.c_str());
      return false;
    };
    CHECK(told.find("secret") == std::string::npos);
    for (const char* tag : {"throw", "syntax", "redirect", "back", "libReport", "libEval", "direct", "timer", "inserted"}) {
      CHECK(has(std::string("onerror|") + tag + "|Script error.||0|0|null"));
      CHECK(has(std::string("event|") + tag + "|Script error.||0|0|null"));
    }
    CHECK(has("onerror|throwOpen|RangeError: open detail|https://cdn.other/throw-open.js|2|3|RangeError"));
    CHECK(has("event|throwOpen|RangeError: open detail|https://cdn.other/throw-open.js|2|3|RangeError"));
    CHECK(told.find("|syntaxOpen|SyntaxError: ") != std::string::npos && has("event|syntaxOpen|SyntaxError: Unexpected token (line 2)|https://cdn.other/syntax-open.js|2|5|SyntaxError"));
    CHECK(has("onerror|own|Error: own detail|https://app.example/dir/own.js|3|1|Error"));
    CHECK(has("onerror|timerOpen|Error: open lib|https://cdn.other/open-lib.js|2|3|Error"));
    CHECK(told.find("onerror|ownReport|Uncaught Error: own report|https://app.example/dir/page.html|1|") != std::string::npos);
    CHECK(has("onerror|insertedOpen|Uncaught Error: inserted open|https://cdn.other/inserted-open.js|2|3|Error"));
    // every muted error once at onerror: the nine above and the inserted script that does not compile (whatever tag was set then)
    size_t muted = 0;
    for (size_t at = told.find("|Script error.||0|0|null\n"); at != std::string::npos; at = told.find("|Script error.||0|0|null\n", at + 1)) ++muted;
    CHECK(muted == 20);   // (onerror and the listener)
  }
  CHECK(a.live == 0);
}

static void test_mse() {
  TestAllocator a;
  const std::string watch =
      "var ev = []; ['loadstart','durationchange','loadedmetadata','loadeddata','progress','canplay','canplaythrough','play','playing','pause','waiting','seeking','seeked','ended','error','emptied']"
      ".forEach(function(t) { v.addEventListener(t, function() { ev.push(t) }) });";
  const std::string type = "'video/mp4; codecs=\"avc1.4d401e, mp4a.40.2\"'";
  const auto click = [](Page& page, const char* id) { page.click(page.document().element_by_id(id)->serial, 0, 0); };
  {   // the API without playing: types, states, errors, the cycle of events of an append, ranges
    FakeEnvironment env(a);
    mse_serve(env, "mse_muxed.mp4");
    MediaEnvironment media;
    Page page(a, env, "http://example.com/", media, true);
    std::string html = std::string("<html><body><video id=v width=96 height=64></video><button id=b></button><script>") + kLoad + "var v = document.getElementById('v'), log = [], ms, sb;" + watch +
        "log.push(typeof MediaSource, MediaSource.isTypeSupported(" + type + "), MediaSource.isTypeSupported('video/ogg; codecs=\"theora\"'), MediaSource.isTypeSupported('audio/mpeg'));"
        "ms = new MediaSource(); log.push(ms.readyState, ms.duration, ms.sourceBuffers.length, ms instanceof EventTarget);"
        "try { ms.addSourceBuffer('video/mp4') } catch (e) { log.push(e.name) }"
        "load(['mse_muxed.mp4'], function (u8) {"
        "  ms.addEventListener('sourceopen', function() {"
        "    log.push('open', ms.readyState);"
        "    try { ms.addSourceBuffer('video/ogg') } catch (e) { log.push(e.name) } try { ms.addSourceBuffer('') } catch (e) { log.push(e.name) }"
        "    sb = ms.addSourceBuffer(" + type + ");"
        "    log.push(ms.sourceBuffers.length, ms.sourceBuffers[0] === sb, sb.mode, sb.updating, sb.timestampOffset, sb.appendWindowStart, sb.appendWindowEnd, sb.buffered.length);"
        "    ['updatestart','update','updateend','error','abort'].forEach(function(t) { sb.addEventListener(t, function() { log.push('sb:' + t + ':' + sb.updating) }) });"
        "    sb.appendBuffer(u8);"
        "    log.push('appended', sb.updating);"
        "    try { sb.appendBuffer(u8) } catch (e) { log.push(e.name) } try { sb.remove(0, 1) } catch (e) { log.push(e.name) } try { sb.timestampOffset = 1 } catch (e) { log.push(e.name) }"
        "    try { ms.duration = 5 } catch (e) { log.push(e.name) } try { ms.endOfStream() } catch (e) { log.push(e.name) }"
        "  });"
        "  v.src = URL.createObjectURL(ms);"
        "});"
        "document.getElementById('b').onclick = function() {"
        "  var r = [sb.updating, sb.buffered.length, sb.buffered.start(0).toFixed(2), sb.buffered.end(0).toFixed(2), ms.duration.toFixed(2), v.duration.toFixed(2), v.readyState, v.networkState, v.videoWidth, v.videoHeight,"
        "           v.buffered.length, v.buffered.end(0).toFixed(2), v.seekable.length, v.seekable.end(0).toFixed(2)];"
        "  r.push(sb.mode); sb.mode = 'sequence'; r.push(sb.mode); sb.mode = 'segments'; r.push(sb.mode);"
        "  sb.timestampOffset = 2; r.push(sb.timestampOffset); sb.timestampOffset = 0;"
        "  sb.appendWindowStart = 5; try { sb.appendWindowEnd = 0 } catch (e) { r.push(e.name) } sb.appendWindowStart = 0; try { sb.appendWindowStart = -1 } catch (e) { r.push(e.name) }"
        "  sb.appendWindowEnd = 100; r.push(sb.appendWindowEnd); sb.appendWindowEnd = Infinity;"
        "  try { ms.duration = NaN } catch (e) { r.push(e.name) } try { ms.duration = 1 } catch (e) { r.push(e.name) } ms.duration = 600; r.push(ms.duration, v.duration);"
        "  try { sb.remove(-1, 2) } catch (e) { r.push(e.name) } try { sb.remove(2, 1) } catch (e) { r.push(e.name) } try { sb.appendBuffer(5) } catch (e) { r.push(e.name) }"
        "  r.push(sb.videoTracks.length, sb.audioTracks.length, sb.textTracks.length, sb.audioTracks[0].kind, sb.videoTracks.getTrackById('1') !== null);"
        "  log.push(r.join(' '));"
        "  console.log(log.join(' ') + ' | ' + ev.join());"
        "};</script></body></html>";
    page.load(StringView(html.data(), html.size()));
    HtmlDocument doc(a);
    page.render(&doc);
    mse_pump(page, env, 12, &doc);
    click(page, "b");
    const std::string out = page_log(page);
    CHECK(out.find("function true false true closed NaN 0 true InvalidStateError open open NotSupportedError TypeError 1 true segments false 0 0 Infinity 0 appended true "
                   "InvalidStateError InvalidStateError InvalidStateError InvalidStateError InvalidStateError sb:updatestart:true sb:update:false sb:updateend:false ") == 0);
    CHECK(out.find("false 1 0.08 2.08 2.08 2.08 ") != std::string::npos);                  // the buffered range; the duration is where the data ends
    CHECK(out.find(" 3 1 64 48 1 2.08 1 2.08 segments sequence segments 2 ") != std::string::npos);
    CHECK(out.find(" TypeError TypeError 100 ") != std::string::npos);                     // the append window: end below start, start below 0
    CHECK(out.find(" TypeError InvalidStateError 600 600 ") != std::string::npos);         // duration: NaN, below the buffered end, then 600
    CHECK(out.find(" TypeError TypeError TypeError 1 1 0 main true") != std::string::npos);   // remove(-1, 2), remove(2, 1), appendBuffer(5), the tracks
    CHECK(in_order(out.substr(out.find(" | ")), {"loadstart", "durationchange", "loadedmetadata", "loadeddata", "canplay", "progress"}) && out.find("canplaythrough") == std::string::npos);
  }
  CHECK(a.live == 0);
  {   // playing from start to end, with the data all there; the files opened for the players
    FakeEnvironment env(a);
    mse_serve(env, "mse_muxed.mp4");
    MediaEnvironment media;
    Page page(a, env, "http://example.com/", media, true);
    std::string html = std::string("<html><body><video id=v width=96 height=64></video><button id=b></button><button id=e></button><script>") + kLoad + "var v = document.getElementById('v');" + watch +
        "var ms = new MediaSource(), sb;"
        "load(['mse_muxed.mp4'], function (u8) {"
        "  ms.addEventListener('sourceopen', function() {"
        "    sb = ms.addSourceBuffer(" + type + ");"
        "    sb.addEventListener('updateend', function() { if (ms.readyState === 'open') ms.endOfStream() });"
        "    sb.appendBuffer(u8);"
        "  });"
        "  v.src = URL.createObjectURL(ms);"
        "});"
        "ms.addEventListener('sourceended', function() { ev.push('sourceended:' + ms.readyState + ':' + ms.duration.toFixed(2)) });"
        "v.addEventListener('ended', function() { console.log(ev.join() + ' ' + v.currentTime.toFixed(2) + ' ' + v.paused + ' ' + v.ended) });"
        "document.getElementById('b').onclick = function() { v.play().then(function() { ev.push('promise') }) };"
        "document.getElementById('e').onclick = function() { console.log('STATE ' + ev.join() + ' ' + v.currentTime + ' ' + v.paused + ' ' + v.readyState + ' ' + ms.readyState + ' ' + v.duration) };</script></body></html>";
    page.load(StringView(html.data(), html.size()));
    HtmlDocument doc(a);
    page.render(&doc);
    mse_pump(page, env, 12, &doc);
    click(page, "b");
    mse_pump(page, env, 25, &doc);
    click(page, "e");
    const std::string out = page_log(page);
    CHECK(in_order(out, {"loadstart", "durationchange", "loadedmetadata", "loadeddata", "canplay", "sourceended:ended:2.08", "canplaythrough", "play", "playing", "pause", "ended"}));
    CHECK(out.find(" 2.08 true true") != std::string::npos);
    CHECK(env.opened_video >= 1 && env.last_video_data.size() > 30000 && env.last_video_data.compare(4, 8, "ftypisom") == 0);
    CHECK(env.opened_audio == 0);   // (the picture and the sound are in one file: one clip)
  }
  CHECK(a.live == 0);
  {   // data that comes while playing: the playhead meets the end of what there is, waits, and goes on when more is appended
    FakeEnvironment env(a);
    mse_serve(env, "mse_muxed.mp4");
    MediaEnvironment media;
    Page page(a, env, "http://example.com/", media, true);
    std::string html = std::string("<html><body><video id=v width=96 height=64 autoplay></video><button id=b></button><button id=e></button><script>") + kLoad + "var v = document.getElementById('v');" + watch +
        "var ms = new MediaSource(), sb, U8;"
        "load(['mse_muxed.mp4'], function (u8) {"
        "  U8 = u8;"
        "  ms.addEventListener('sourceopen', function() {"
        "    sb = ms.addSourceBuffer(" + type + ");"
        "    sb.appendBuffer(u8.slice(0, 18485));"
        "  });"
        "  v.src = URL.createObjectURL(ms);"
        "});"
        "document.getElementById('b').onclick = function() { sb.appendBuffer(U8.slice(18485)) };"
        "document.getElementById('e').onclick = function() { console.log(ev.join() + ' ' + v.currentTime.toFixed(2) + ' ' + v.readyState + ' ' + v.paused + ' ' + sb.buffered.end(0).toFixed(2) + ' ' + v.buffered.length) };"
        "</script></body></html>";
    page.load(StringView(html.data(), html.size()));
    HtmlDocument doc(a);
    page.render(&doc);
    mse_pump(page, env, 14, &doc);   // (plays to the end of the first second and waits there)
    CHECK(env.opened_video == 1 && env.last_clip && !env.last_clip->is_playing);
    click(page, "e");
    const std::string waiting = page_log(page);
    CHECK(in_order(waiting, {"play", "canplay", "playing", "waiting"}));
    CHECK(waiting.find(" false ") != std::string::npos);   // (not paused: it is waiting)
    CHECK(waiting.find("ended") == std::string::npos);
    click(page, "b");
    mse_pump(page, env, 10, &doc);
    CHECK(env.opened_video == 2 && env.last_clip && env.last_clip->is_playing);   // (a fresh file with the second second in it, playing)
    click(page, "e");
    const std::string again = page_log(page);
    const size_t first_wait = again.find("waiting");
    CHECK(first_wait != std::string::npos && again.find("playing", first_wait) != std::string::npos);
  }
  CHECK(a.live == 0);
  {   // the initialization segment again in the middle (YouTube sends it with every answer), all appended before playing: the first file ends where the second
      // initialization segment begins, and playing goes on into the next file without anything new being appended (it used to wait there for ever)
    FakeEnvironment env(a);
    mse_serve(env, "mse_muxed.mp4");
    MediaEnvironment media;
    Page page(a, env, "http://example.com/", media, true);
    std::string html = std::string("<html><body><video id=v width=96 height=64></video><button id=b></button><button id=e></button><script>") + kLoad + "var v = document.getElementById('v');" + watch +
        "var ms = new MediaSource(), sb, parts;"
        "load(['mse_muxed.mp4'], function (u8) {"
        "  parts = [u8.slice(0, 18485), u8.slice(0, 1250), u8.slice(18485)];"   // (the first fragment; the initialization segment again; the second fragment)
        "  ms.addEventListener('sourceopen', function() {"
        "    sb = ms.addSourceBuffer(" + type + ");"
        "    sb.addEventListener('updateend', function() { if (parts.length) sb.appendBuffer(parts.shift()); else if (ms.readyState === 'open') ms.endOfStream() });"
        "    sb.appendBuffer(parts.shift());"
        "  });"
        "  v.src = URL.createObjectURL(ms);"
        "});"
        "v.addEventListener('ended', function() { console.log('ENDED ' + ev.join() + ' ' + v.currentTime.toFixed(2)) });"
        "document.getElementById('b').onclick = function() { v.play() };"
        "document.getElementById('e').onclick = function() { console.log('STATE ' + ev.join() + ' ' + v.currentTime.toFixed(2) + ' ' + v.readyState + ' ' + sb.buffered.end(0).toFixed(2)) };"
        "</script></body></html>";
    page.load(StringView(html.data(), html.size()));
    HtmlDocument doc(a);
    page.render(&doc);
    mse_pump(page, env, 16, &doc);
    click(page, "b");
    mse_pump(page, env, 30, &doc);
    click(page, "e");
    const std::string out = page_log(page);
    CHECK(out.find("ENDED ") != std::string::npos && out.find(" 2.08") != std::string::npos);
    CHECK(env.opened_video >= 2);   // (a file for each initialization segment)
    if (out.find("ENDED ") == std::string::npos) printf("  generation boundary: %s\n", out.c_str());
  }
  CHECK(a.live == 0);
  {   // seeking inside the data, remove(), the buffers
    FakeEnvironment env(a);
    mse_serve(env, "mse_muxed.mp4");
    MediaEnvironment media;
    Page page(a, env, "http://example.com/", media, true);
    std::string html = std::string("<html><body><video id=v width=96 height=64></video><button id=b></button><button id=c></button><button id=e></button><script>") + kLoad + "var v = document.getElementById('v');" + watch +
        "var ms = new MediaSource(), sb;"
        "load(['mse_muxed.mp4'], function (u8) {"
        "  ms.addEventListener('sourceopen', function() { sb = ms.addSourceBuffer(" + type + "); sb.appendBuffer(u8) });"
        "  v.src = URL.createObjectURL(ms);"
        "});"
        "document.getElementById('b').onclick = function() { v.currentTime = 1.5 };"
        "document.getElementById('c').onclick = function() { sb.remove(0, 1.0) };"
        "document.getElementById('e').onclick = function() { console.log(ev.join() + ' ' + v.currentTime.toFixed(2) + ' ' + v.seeking + ' ' + sb.buffered.length + ' ' + (sb.buffered.length ? sb.buffered.start(0).toFixed(2) : '-') + ' ' + sb.updating) };"
        "</script></body></html>";
    page.load(StringView(html.data(), html.size()));
    HtmlDocument doc(a);
    page.render(&doc);
    mse_pump(page, env, 12, &doc);
    click(page, "b");
    mse_pump(page, env, 4, &doc);
    click(page, "c");
    mse_pump(page, env, 6, &doc);
    click(page, "e");
    const std::string out = page_log(page);
    CHECK(in_order(out, {"seeking", "seeked"}));
    CHECK(out.find(" 1.50 false ") != std::string::npos);          // (the seek is done: the data was there)
    CHECK(out.find(" 1 1.08 false") != std::string::npos);         // (remove(0, 1) took the first key frame's group, to the next key frame; what is left starts there)
  }
  CHECK(a.live == 0);
  {   // the element lets go of the source: it closes, its buffers go
    FakeEnvironment env(a);
    mse_serve(env, "mse_muxed.mp4");
    MediaEnvironment media;
    Page page(a, env, "http://example.com/", media, true);
    std::string html = std::string("<html><body><video id=v></video><button id=b></button><button id=e></button><script>") + kLoad + "var v = document.getElementById('v'), ms = new MediaSource(), sb, log = [];"
        "ms.addEventListener('sourceclose', function() { log.push('sourceclose:' + ms.readyState + ':' + ms.sourceBuffers.length + ':' + ms.duration) });"
        "load(['mse_muxed.mp4'], function (u8) {"
        "  ms.addEventListener('sourceopen', function() { sb = ms.addSourceBuffer(" + type + "); sb.appendBuffer(u8) });"
        "  v.src = URL.createObjectURL(ms);"
        "});"
        "document.getElementById('b').onclick = function() { v.removeAttribute('src'); v.load() };"
        "document.getElementById('e').onclick = function() { try { sb.appendBuffer(new Uint8Array(4)) } catch (e) { log.push(e.name) } try { sb.buffered } catch (e) { log.push('buffered:' + e.name) } console.log(log.join(' ')) };"
        "</script></body></html>";
    page.load(StringView(html.data(), html.size()));
    HtmlDocument doc(a);
    page.render(&doc);
    mse_pump(page, env, 10, &doc);
    click(page, "b");
    mse_pump(page, env, 6, &doc);
    click(page, "e");
    const std::string out = page_log(page);
    CHECK(out.find("sourceclose:closed:0:NaN") == 0);
    CHECK(out.find("InvalidStateError buffered:InvalidStateError") != std::string::npos);
  }
  CHECK(a.live == 0);
  {   // bytes that are not a stream: error, updateend, the source ends with a decode error, the element has an error
    FakeEnvironment env(a);
    MediaEnvironment media;
    Page page(a, env, "http://example.com/", media, true);
    std::string html = "<html><body><video id=v></video><button id=b></button><script>var v = document.getElementById('v'); var ev = [];"
        "var ms = new MediaSource(), sb;"
        "ms.addEventListener('sourceopen', function() {"
        "  sb = ms.addSourceBuffer('video/mp4');"
        "  ['updatestart','update','updateend','error'].forEach(function(t) { sb.addEventListener(t, function() { ev.push(t) }) });"
        "  sb.appendBuffer(new Uint8Array([0, 0, 0, 20, 109, 111, 111, 118, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12]));"
        "});"
        "ms.addEventListener('sourceended', function() { ev.push('sourceended') });"
        "v.addEventListener('error', function() { ev.push('element-error:' + v.error.code) });"
        "document.getElementById('b').onclick = function() { try { sb.appendBuffer(new Uint8Array(4)) } catch (e) { ev.push(e.name) } console.log(ev.join() + ' ' + ms.readyState) };"
        "v.src = URL.createObjectURL(ms);</script></body></html>";
    page.load(StringView(html.data(), html.size()));
    HtmlDocument doc(a);
    page.render(&doc);
    mse_pump(page, env, 8, &doc);
    click(page, "b");
    const std::string out = page_log(page);
    CHECK(in_order(out, {"updatestart", "error", "updateend", "sourceended", "element-error:3", "InvalidStateError"}) && out.find("update,") == std::string::npos);
  }
  CHECK(a.live == 0);
  {   // separate buffers for the picture and the sound: each is its own file, on its own player; the ranges are what both have
    FakeEnvironment env(a);
    mse_serve(env, "mse_video.mp4");
    mse_serve(env, "mse_audio.mp4");
    MediaEnvironment media;
    Page page(a, env, "http://example.com/", media, true);
    std::string html = std::string("<html><body><video id=v width=96 height=64></video><button id=b></button><script>") + kLoad +
        "var v = document.getElementById('v'), ms = new MediaSource(), vb, ab;"
        "load(['mse_video.mp4', 'mse_audio.mp4'], function (V, A) {"
        "  ms.addEventListener('sourceopen', function() {"
        "    vb = ms.addSourceBuffer('video/mp4; codecs=\"avc1.4d401e\"'); ab = ms.addSourceBuffer('audio/mp4; codecs=\"mp4a.40.2\"');"
        "    vb.addEventListener('updateend', function() { ab.appendBuffer(A) }, { once: true });"
        "    vb.appendBuffer(V);"
        "  });"
        "  v.src = URL.createObjectURL(ms);"
        "});"
        "document.getElementById('b').onclick = function() {"
        "  console.log(ms.sourceBuffers.length, ms.activeSourceBuffers.length, vb.buffered.end(0).toFixed(2), ab.buffered.end(0).toFixed(2), v.buffered.length, v.buffered.start(0).toFixed(2), v.buffered.end(0).toFixed(2), v.videoWidth);"
        "  v.play(); };</script></body></html>";
    page.load(StringView(html.data(), html.size()));
    HtmlDocument doc(a);
    page.render(&doc);
    mse_pump(page, env, 12, &doc);
    click(page, "b");
    mse_pump(page, env, 4, &doc);
    CHECK(page_log(page).find("2 2 2.08 2.02 1 0.08 2.02 64") == 0);
    CHECK(env.opened_video == 1 && env.opened_audio == 1);
    CHECK(env.last_video_data.size() > 15000 && env.last_audio_data.size() > 15000 && env.last_audio_data.compare(4, 8, "ftypisom") == 0);
  }
  CHECK(a.live == 0);
  {   // MPEG audio into an <audio>: sequence mode, a second append goes on where the first ended
    FakeEnvironment env(a);
    mse_serve(env, "mse_audio.mp3");
    MediaEnvironment media;
    Page page(a, env, "http://example.com/", media, true);
    std::string html = std::string("<html><body><audio id=v></audio><button id=b></button><script>") + kLoad +
        "var v = document.getElementById('v'), ms = new MediaSource(), sb, log = [];"
        "load(['mse_audio.mp3'], function (M) {"
        "  ms.addEventListener('sourceopen', function() {"
        "    sb = ms.addSourceBuffer('audio/mpeg'); log.push(sb.mode);"
        "    sb.appendBuffer(M);"
        "    sb.addEventListener('updateend', function() { sb.appendBuffer(M) }, { once: true });"
        "  });"
        "  v.src = URL.createObjectURL(ms);"
        "});"
        "document.getElementById('b').onclick = function() { log.push(sb.buffered.length, sb.buffered.end(0).toFixed(1), v.duration.toFixed(1)); console.log(log.join(' ')) };"
        "</script></body></html>";
    page.load(StringView(html.data(), html.size()));
    HtmlDocument doc(a);
    page.render(&doc);
    mse_pump(page, env, 12, &doc);
    click(page, "b");
    CHECK(page_log(page) == "sequence 1 2.1 2.1");
    CHECK(env.opened_audio >= 1 && env.last_audio_data.size() > 16000 && static_cast<uint8_t>(env.last_audio_data[0]) == 0xFF);   // (the file for the player: MPEG frames)
  }
  CHECK(a.live == 0);
  {   // `new Audio(url)` for a source nobody put in the page, and the address revoked at once
    FakeEnvironment env(a);
    mse_serve(env, "mse_audio.mp3");
    MediaEnvironment media;
    Page page(a, env, "http://example.com/", media, true);
    std::string html = std::string("<html><body><button id=b></button><script>") + kLoad + "var ms = new MediaSource(), au, sb, log = [], url;"
        "load(['mse_audio.mp3'], function (M) {"
        "  ms.addEventListener('sourceopen', function() { URL.revokeObjectURL(url); sb = ms.addSourceBuffer('audio/mpeg'); sb.appendBuffer(M) });"
        "  url = URL.createObjectURL(ms); au = new Audio(url);"
        "});"
        "document.getElementById('b').onclick = function() { log.push(ms.readyState, au.readyState >= 1, au.duration.toFixed(1)); console.log(log.join(' ')) };"
        "</script></body></html>";
    page.load(StringView(html.data(), html.size()));
    HtmlDocument doc(a);
    page.render(&doc);
    mse_pump(page, env, 3, &doc);
    mse_pump(page, env, 10, &doc);
    click(page, "b");
    CHECK(page_log(page) == "open true 1.0");
  }
  CHECK(a.live == 0);
}

// --- Encrypted Media Extensions ---------------------------------------------------------------------------------------------------

static const std::string kKid1 = "AAECAwQFBgcICQoLDA0ODw", kKey1 = "8OHSw7Sllod4aVpLPC0eDw", kKid2 = "EBESExQVFhcYGRobHB0eHw", kKey2 = "Dx4tPEtaaXiHlqW0w9Lh8A";

// A page that plays an encrypted stream through Clear Key: the license server is the page itself. `licenses` is the script that answers a message (it can use
// the session `s`, the message text `text` and a function `reply(keys...)`); `extra` is run when the page has started.
static std::string eme_page(const std::string& file, const std::string& setup_keys, const std::string& on_message, const std::string& extra, const char* autoplay = "") {
  std::string html = std::string("<html><body><video id=v width=96 height=64 ") + autoplay + "></video><button id=b></button><button id=e></button><button id=p></button><script>" + kLoad +
      "var v = document.getElementById('v'), log = [], ev = [], ms = new MediaSource(), sb, session, access, keys;"
      "['encrypted','waitingforkey','loadedmetadata','canplay','canplaythrough','play','playing','pause','waiting','ended','error'].forEach(function (t) { v.addEventListener(t, function () { ev.push(t) }) });"
      "function license(pairs) { return new TextEncoder().encode(JSON.stringify({ keys: pairs.map(function (p) { return { kty: 'oct', kid: p[0], k: p[1] } }) })) }"
      "function onmsg(text) { " + on_message + " }"
      "v.addEventListener('encrypted', function (e) {"
      "  log.push('encrypted:' + e.initDataType + ':' + e.initData.byteLength);"
      "  if (!keys) return;"
      "  session = keys.createSession();"
      "  session.addEventListener('message', function (m) { log.push('message:' + m.messageType); onmsg(new TextDecoder().decode(new Uint8Array(m.message))) });"
      "  session.addEventListener('keystatuseschange', function () { var r = []; session.keyStatuses.forEach(function (status, kid) { r.push(status + ':' + kid.byteLength) }); log.push('status:' + r.join(',')) });"
      "  session.generateRequest(e.initDataType, e.initData).catch(function (x) { log.push('generate-failed:' + x.name) });"
      "});"
      "load(['" + file + "'], function (u8) {"
      "  ms.addEventListener('sourceopen', function () { sb = ms.addSourceBuffer('video/mp4; codecs=\"avc1.4d401e, mp4a.40.2\"'); sb.addEventListener('updateend', function () { if (ms.readyState === 'open') ms.endOfStream() }); sb.appendBuffer(u8) });"
      "  var start = function () { v.src = URL.createObjectURL(ms) };"
      "  " + setup_keys +
      "});"
      "document.getElementById('p').onclick = function () { v.play() };"
      "document.getElementById('e').onclick = function () { console.log(log.join(' ') + ' | ' + ev.join() + ' | ' + v.readyState + ' ' + v.currentTime.toFixed(2) + ' ' + v.paused + ' ' + v.ended) };"
      + extra + "</script></body></html>";
  return html;
}

static void test_eme() {
  TestAllocator a;
  const auto click = [](Page& page, const char* id) { page.click(page.document().element_by_id(id)->serial, 0, 0); };
  {   // the API: negotiation, sessions, the Clear Key messages and statuses, close, a persistent session
    const std::string script = std::string() + "<html><body><button id=b></button><script>var log = [], rejected = function (name) { return function (e) { log.push(name + ':' + e.name) } };"
        "var good = [{ initDataTypes: ['cenc'], videoCapabilities: [{ contentType: 'video/mp4; codecs=\"avc1.4d401e\"' }], audioCapabilities: [{ contentType: 'audio/mp4; codecs=\"mp4a.40.2\"' }] }];"
        "log.push(typeof navigator.requestMediaKeySystemAccess, typeof MediaKeys, typeof MediaKeySession, typeof MediaKeyStatusMap, typeof MediaKeyMessageEvent, typeof MediaEncryptedEvent, 'mediaKeys' in HTMLMediaElement.prototype);"
        "navigator.requestMediaKeySystemAccess('com.widevine.alpha', good).catch(rejected('widevine'));"
        "navigator.requestMediaKeySystemAccess('org.w3.clearkey', []).catch(rejected('empty'));"
        "navigator.requestMediaKeySystemAccess('org.w3.clearkey', [{ videoCapabilities: [{ contentType: 'video/mp4; codecs=\"avc1.4d401e\"', robustness: 'SW_SECURE_CRYPTO' }] }]).catch(rejected('robustness'));"
        "navigator.requestMediaKeySystemAccess('org.w3.clearkey', [{ videoCapabilities: [{ contentType: 'video/ogg; codecs=\"theora\"' }] }]).catch(rejected('webm'));"
        "navigator.requestMediaKeySystemAccess('org.w3.clearkey', [{ distinctiveIdentifier: 'required' }]).catch(rejected('identifier'));"
        "navigator.requestMediaKeySystemAccess('org.w3.clearkey', [{ videoCapabilities: [{ contentType: 'video/ogg' }] }, good[0]]).then(function (access) {"
        "  var c = access.getConfiguration();"
        "  log.push('access:' + access.keySystem + ':' + c.initDataTypes + ':' + c.persistentState + ':' + c.sessionTypes + ':' + c.distinctiveIdentifier + ':' + c.videoCapabilities.length + ':' + c.audioCapabilities.length);"
        "  return access.createMediaKeys();"
        "}).then(function (keys) {"
        "  var s = keys.createSession();"
        "  log.push(s.sessionId === '', s.expiration, s.keyStatuses.size, s instanceof EventTarget, s instanceof MediaKeySession);"
        "  try { keys.createSession('persistent-license') } catch (e) { log.push('persistent:' + e.name) } try { keys.createSession('nonsense') } catch (e) { log.push('nonsense:' + e.name) }"
        "  s.close().catch(rejected('close-new'));"
        "  s.update(new Uint8Array(4)).catch(rejected('update-new'));"
        "  keys.setServerCertificate(new Uint8Array(8)).then(function (r) { log.push('certificate:' + r) });"
        "  keys.getStatusForPolicy({ minHdcpVersion: '1.0' }).then(function (r) { log.push('policy:' + r) });"
        "  var messages = [];"
        "  s.addEventListener('message', function (m) {"
        "    messages.push(m.messageType + ':' + new TextDecoder().decode(new Uint8Array(m.message)));"
        "    log.push(messages[messages.length - 1], m instanceof MediaKeyMessageEvent, m instanceof Event);"
        "    var license = function (obj) { return new TextEncoder().encode(JSON.stringify(obj)) };"
        "    s.update(new TextEncoder().encode('not json')).catch(rejected('bad-json'));"
        "    s.update(license({ keys: [{ kty: 'RSA', kid: '" + kKid1 + "', k: '" + kKey1 + "' }] })).catch(rejected('bad-kty'));"
        "    s.update(license({ keys: [{ kty: 'oct', kid: 'AAAA', k: '" + kKey1 + "' }] })).catch(rejected('short-kid'));"
        "    s.update(license({ keys: [{ kty: 'oct', kid: '" + kKid1 + "', k: '" + kKey1 + "' }], type: 'persistent-license' })).catch(rejected('wrong-type'));"
        "    s.update(license({ keys: [] })).catch(rejected('no-keys'));"
        "    s.update(new Uint8Array(0)).catch(rejected('empty-response'));"
        "    s.update(license({ keys: [{ kty: 'oct', kid: '" + kKid1 + "', k: '" + kKey1 + "' }] })).then(function () {"
        "      log.push('updated:' + s.keyStatuses.size);"
        "      var kid = new Uint8Array(16); for (var i = 0; i < 16; i++) kid[i] = i;"
        "      log.push('has:' + s.keyStatuses.has(kid), 'get:' + s.keyStatuses.get(kid), 'get-other:' + s.keyStatuses.get(new Uint8Array(16)));"
        "      var entries = []; for (var e of s.keyStatuses) entries.push(e[1] + ':' + e[0].byteLength); log.push('iterated:' + entries.join());"
        "      s.closed.then(function (reason) { log.push('closed:' + reason + ':' + s.keyStatuses.size) });"
        "      s.close().then(function () { log.push('close-done'); return s.update(license({ keys: [] })) }).catch(rejected('update-closed'));"
        "    });"
        "  });"
        "  s.addEventListener('keystatuseschange', function () { log.push('keystatuseschange:' + s.keyStatuses.size) });"
        "  s.generateRequest('keyids', new TextEncoder().encode(JSON.stringify({ kids: ['" + kKid1 + "'] }))).then(function () {"
        "    log.push('requested:' + (s.sessionId !== ''));"
        "    s.generateRequest('keyids', new Uint8Array(1)).catch(rejected('again'));"
        "  });"
        "  var t = keys.createSession();"
        "  t.generateRequest('keyids', new TextEncoder().encode('{nope')).catch(rejected('bad-init'));"
        "  var u = keys.createSession();"
        "  u.generateRequest('widevine', new Uint8Array(4)).catch(rejected('init-type'));"
        "  var w = keys.createSession();"
        "  w.generateRequest('cenc', new Uint8Array(40)).catch(rejected('bad-pssh'));"
        "}).catch(function (e) { log.push('failed:' + e.name + ':' + e.message) });"
        "document.getElementById('b').onclick = function () { console.log(log.join(' ')) };</script></body></html>";
    FakeEnvironment env(a);
    MediaEnvironment media;
    Page page(a, env, "http://example.com/", media, true);
    page.load(StringView(script.data(), script.size()));
    HtmlDocument doc(a);
    page.render(&doc);
    mse_pump(page, env, 30, &doc);
    click(page, "b");
    const std::string out = page_log(page);
    CHECK(out.find("function function function function function function true") == 0);
    CHECK(out.find("widevine:NotSupportedError") != std::string::npos && out.find("empty:TypeError") != std::string::npos && out.find("robustness:NotSupportedError") != std::string::npos);
    CHECK(out.find("webm:NotSupportedError") != std::string::npos && out.find("identifier:NotSupportedError") != std::string::npos);
    CHECK(out.find("access:org.w3.clearkey:cenc:not-allowed:temporary:not-allowed:1:1") != std::string::npos);
    CHECK(out.find("true NaN 0 true true") != std::string::npos);
    CHECK(out.find("persistent:NotSupportedError") != std::string::npos && out.find("nonsense:TypeError") != std::string::npos);
    CHECK(out.find("close-new:InvalidStateError") != std::string::npos && out.find("update-new:InvalidStateError") != std::string::npos);
    CHECK(out.find("certificate:false") != std::string::npos && out.find("policy:usable") != std::string::npos);
    CHECK(out.find("bad-init:TypeError") != std::string::npos && out.find("init-type:NotSupportedError") != std::string::npos && out.find("bad-pssh:TypeError") != std::string::npos && out.find("again:InvalidStateError") != std::string::npos);
    CHECK(out.find("license-request:{\"kids\":[\"AAECAwQFBgcICQoLDA0ODw\"],\"type\":\"temporary\"} true true") != std::string::npos);
    for (const char* rejected : {"bad-json:TypeError", "bad-kty:TypeError", "short-kid:TypeError", "wrong-type:TypeError", "no-keys:TypeError", "empty-response:TypeError"})
      CHECK(out.find(rejected) != std::string::npos);
    CHECK(in_order(out, {"updated:1", "has:true", "get:usable", "get-other:undefined", "iterated:usable:16"}));
    CHECK(out.find("closed:closed-by-application:0") != std::string::npos && out.find("update-closed:InvalidStateError") != std::string::npos);
    CHECK(out.find("keystatuseschange:") != std::string::npos);
  }
  CHECK(a.live == 0);
  {   // a persistent session: its keys survive in storage, load() brings them back, remove() releases them
    const std::string script = std::string() + "<html><body><button id=b></button><script>var log = [];"
        "var cfg = [{ initDataTypes: ['keyids'], persistentState: 'required', sessionTypes: ['temporary', 'persistent-license'], videoCapabilities: [{ contentType: 'video/mp4; codecs=\"avc1.4d401e\"' }] }];"
        "var license = new TextEncoder().encode(JSON.stringify({ keys: [{ kty: 'oct', kid: '" + kKid1 + "', k: '" + kKey1 + "' }], type: 'persistent-license' }));"
        "navigator.requestMediaKeySystemAccess('org.w3.clearkey', cfg).then(function (access) {"
        "  log.push(access.getConfiguration().persistentState, access.getConfiguration().sessionTypes);"
        "  return access.createMediaKeys();"
        "}).then(function (keys) {"
        "  var s = keys.createSession('persistent-license'), id;"
        "  s.addEventListener('message', function (m) {"
        "    var text = new TextDecoder().decode(new Uint8Array(m.message));"
        "    log.push(m.messageType + ':' + text);"
        "    if (m.messageType === 'license-request') { s.update(license).then(function () { id = s.sessionId; log.push('saved:' + (localStorage.getItem('__eme_licenses').indexOf('" + kKey1 + "') > 0)); return s.close() }).then(function () {"
        "      var t = keys.createSession('persistent-license');"
        "      t.addEventListener('message', function (m2) { log.push(m2.messageType + ':' + new TextDecoder().decode(new Uint8Array(m2.message))); t.update(new TextEncoder().encode('{\"kids\":[\"" + kKid1 + "\"]}')).then(function () { log.push('released-closed') }) });"
        "      t.addEventListener('keystatuseschange', function () { var r = []; t.keyStatuses.forEach(function (st) { r.push(st) }); log.push('t-status:' + r.join()) });"
        "      t.closed.then(function (why) { log.push('t-closed:' + why + ':' + (localStorage.getItem('__eme_licenses').indexOf('" + kKey1 + "') > 0)) });"
        "      return t.load(id).then(function (ok) { log.push('loaded:' + ok + ':' + t.sessionId.length + ':' + t.keyStatuses.size); return t.remove() }).then(function () { log.push('removed') });"
        "    }).then(function () { return keys.createSession('persistent-license').load('nothing') }).then(function (ok) { log.push('missing:' + ok) }); }"
        "  });"
        "  s.generateRequest('keyids', new TextEncoder().encode(JSON.stringify({ kids: ['" + kKid1 + "'] })));"
        "}).catch(function (e) { log.push('failed:' + e.name + ':' + e.message) });"
        "document.getElementById('b').onclick = function () { console.log(log.join(' | ')) };</script></body></html>";
    FakeEnvironment env(a);
    MediaEnvironment media;
    Page page(a, env, "http://example.com/", media, true);
    page.load(StringView(script.data(), script.size()));
    HtmlDocument doc(a);
    page.render(&doc);
    mse_pump(page, env, 40, &doc);
    click(page, "b");
    const std::string out = page_log(page);
    CHECK(in_order(out, {"required | temporary,persistent-license", "license-request:{\"kids\":[\"AAECAwQFBgcICQoLDA0ODw\"],\"type\":\"persistent-license\"}", "saved:true", "loaded:true:16:1", "removed", "missing:false"}));
    CHECK(in_order(out, {"t-status:released", "license-release:{\"kids\":[\"AAECAwQFBgcICQoLDA0ODw\"]}", "t-closed:closed-by-application:false", "released-closed"}));
    CHECK(out.find("t-closed:closed-by-application:false") != std::string::npos);
  }
  CHECK(a.live == 0);
}

static void test_eme_playback() {
  TestAllocator a;
  const auto click = [](Page& page, const char* id) { page.click(page.document().element_by_id(id)->serial, 0, 0); };
  const std::string access =
      "navigator.requestMediaKeySystemAccess('org.w3.clearkey', [{ initDataTypes: ['cenc', 'keyids'], videoCapabilities: [{ contentType: 'video/mp4; codecs=\"avc1.4d401e\"' }], audioCapabilities: [{ contentType: 'audio/mp4; codecs=\"mp4a.40.2\"' }] }])"
      ".then(function (a) { access = a; return a.createMediaKeys() }).then(function (k) { keys = k; return v.setMediaKeys(k) }).then(function () { log.push('keys-set:' + (v.mediaKeys === keys)); start() })"
      ".catch(function (e) { log.push('failed:' + e.name) });";
  const std::string answer = std::string("onmsg = function (text) { if (JSON.parse(text).kids[0] === '") + kKid1 + "') session.update(license([['" + kKid1 + "', '" + kKey1 + "']])) };";
  std::string clear_data;
  {   // the clear stream, for what the decrypted file has to be
    FakeEnvironment env(a);
    mse_serve(env, "mse_muxed.mp4");
    MediaEnvironment media;
    Page page(a, env, "http://example.com/", media, true);
    const std::string html = eme_page("mse_muxed.mp4", "start();", "", "");
    page.load(StringView(html.data(), html.size()));
    HtmlDocument doc(a);
    page.render(&doc);
    mse_pump(page, env, 12, &doc);
    CHECK(env.opened_video == 1);
    clear_data = env.last_video_data;
  }
  for (const char* scheme : {"cenc", "cens", "cbc1", "cbcs", "ffmpeg"}) {   // every scheme: the license arrives, the element plays, the file the player gets is the clear one
    FakeEnvironment env(a);
    const std::string name = std::string("eme_") + scheme + ".mp4";
    mse_serve(env, name.c_str());
    MediaEnvironment media;
    Page page(a, env, "http://example.com/", media, true);
    std::string html = eme_page(name, access, "", "");
    // (the license server: answers every message)
    html.replace(html.find("function onmsg(text) {  }"), 25, "var onmsg = function (text) {};");
    html.insert(html.find("v.addEventListener('encrypted', function (e) {"), answer);
    page.load(StringView(html.data(), html.size()));
    HtmlDocument doc(a);
    page.render(&doc);
    mse_pump(page, env, 14, &doc);
    click(page, "p");
    mse_pump(page, env, 25, &doc);
    click(page, "e");
    const std::string out = page_log(page);
    if (!in_order(out, {"keys-set:true", "encrypted:", "message:license-request", "status:usable:16"})) printf("   %s: %s\n", scheme, out.c_str());
    CHECK(in_order(out, {"keys-set:true", "encrypted:", "message:license-request", "status:usable:16", "|", "loadedmetadata", "waitingforkey", "encrypted", "canplay", "canplaythrough", "play", "playing", "pause", "ended"}));
    CHECK(env.opened_video >= 1);
    if (env.last_video_data != clear_data) printf("   the file the player got for %s is not the clear one (%llu / %llu bytes)\n", scheme, (unsigned long long)env.last_video_data.size(), (unsigned long long)clear_data.size());
    CHECK(env.last_video_data == clear_data);
  }
  CHECK(a.live == 0);
  {   // WebM, with the encryption of the WebM standard: announced as "webm" init data (the key identifier), and the player gets the file of the clear stream
    const std::string webm_access =
        "navigator.requestMediaKeySystemAccess('org.w3.clearkey', [{ initDataTypes: ['webm'], videoCapabilities: [{ contentType: 'video/webm; codecs=\"vp9\"' }], audioCapabilities: [{ contentType: 'audio/webm; codecs=\"opus\"' }] }])"
        ".then(function (a) { access = a; return a.createMediaKeys() }).then(function (k) { keys = k; return v.setMediaKeys(k) }).then(function () { log.push('keys-set:' + (v.mediaKeys === keys)); start() })"
        ".catch(function (e) { log.push('failed:' + e.name) });";
    const char* const kMp4Type = "video/mp4; codecs=\"avc1.4d401e, mp4a.40.2\"";
    std::string clear_webm;
    for (const char* name : {"webm_vp9_opus.webm", "webm_enc.webm"}) {
      const bool encrypted = std::string(name) == "webm_enc.webm";
      FakeEnvironment env(a);
      mse_serve(env, name);
      MediaEnvironment media;
      Page page(a, env, "http://example.com/", media, true);
      std::string html = eme_page(name, encrypted ? webm_access : "start();", "", "");
      html.replace(html.find(kMp4Type), strlen(kMp4Type), "video/webm; codecs=\"vp9, opus\"");
      html.replace(html.find("function onmsg(text) {  }"), 25, "var onmsg = function (text) {};");
      if (encrypted) html.insert(html.find("v.addEventListener('encrypted', function (e) {"), answer);
      page.load(StringView(html.data(), html.size()));
      HtmlDocument doc(a);
      page.render(&doc);
      mse_pump(page, env, 14, &doc);
      click(page, "p");
      mse_pump(page, env, 25, &doc);
      click(page, "e");
      const std::string out = page_log(page);
      if (encrypted) {
        if (!in_order(out, {"keys-set:true", "encrypted:webm:16", "message:license-request", "status:usable:16", "|", "playing", "ended"})) printf("   webm: %s\n", out.c_str());
        CHECK(in_order(out, {"keys-set:true", "encrypted:webm:16", "message:license-request", "status:usable:16", "|", "loadedmetadata", "play", "playing", "ended"}));
        CHECK(!clear_webm.empty() && env.last_video_data == clear_webm);
      } else {
        CHECK(out.find("error") == std::string::npos && env.opened_video >= 1);
        clear_webm = env.last_video_data;
      }
    }
  }
  CHECK(a.live == 0);
  {   // no MediaKeys: the stream cannot be played, the element says it is waiting for a key; setMediaKeys() and a license later let it go on
    FakeEnvironment env(a);
    mse_serve(env, "eme_cenc.mp4");
    MediaEnvironment media;
    Page page(a, env, "http://example.com/", media, true);
    std::string html = eme_page("eme_cenc.mp4", "start();", "", "document.getElementById('b').onclick = function () { navigator.requestMediaKeySystemAccess('org.w3.clearkey', [{}]).then(function (a) { return a.createMediaKeys() }).then(function (k) { keys = k; return v.setMediaKeys(k) }).then(function () { "
                                                          "session = keys.createSession(); session.addEventListener('message', function () { session.update(license([['" + std::string(kKid1) + "', '" + kKey1 + "']])) }); session.generateRequest('keyids', new TextEncoder().encode('{\"kids\":[\"" + kKid1 + "\"]}')) }) };");
    html.replace(html.find("function onmsg(text) {  }"), 25, "var onmsg = function (text) {};");
    page.load(StringView(html.data(), html.size()));
    HtmlDocument doc(a);
    page.render(&doc);
    mse_pump(page, env, 14, &doc);
    click(page, "p");
    mse_pump(page, env, 6, &doc);
    click(page, "e");
    std::string out = page_log(page);
    CHECK(in_order(out, {"encrypted:cenc", "|", "loadedmetadata", "waitingforkey", "encrypted"}) && out.find("canplay") == std::string::npos);
    CHECK(env.opened_video == 0);
    CHECK(out.find(" 1 0.00 ") != std::string::npos);   // (readyState 1: the data is there, nothing can be shown)
    click(page, "b");
    mse_pump(page, env, 25, &doc);
    click(page, "e");
    out = page_log(page);
    CHECK(in_order(out, {"waitingforkey", "|", "canplay", "playing", "pause", "ended"}) || in_order(out, {"waitingforkey", "canplay"}));
    CHECK(env.opened_video >= 1 && env.last_video_data == clear_data);
  }
  CHECK(a.live == 0);
  {   // a key rotation: the first second plays with the first key, the second needs another, and the element waits for it
    FakeEnvironment env(a);
    mse_serve(env, "eme_rotate.mp4");
    MediaEnvironment media;
    Page page(a, env, "http://example.com/", media, true);
    std::string html = eme_page("eme_rotate.mp4", access, "", "document.getElementById('b').onclick = function () { session.update(license([['" + std::string(kKid2) + "', '" + kKey2 + "']])) };", "autoplay");
    html.replace(html.find("function onmsg(text) {  }"), 25, "var onmsg = function (text) {};");
    html.insert(html.find("v.addEventListener('encrypted', function (e) {"), std::string("onmsg = function (text) { session.update(license([['") + kKid1 + "', '" + kKey1 + "']])) };");
    page.load(StringView(html.data(), html.size()));
    HtmlDocument doc(a);
    page.render(&doc);
    mse_pump(page, env, 30, &doc);   // (plays the first second, and waits)
    click(page, "e");
    std::string out = page_log(page);
    CHECK(in_order(out, {"encrypted:cenc", "status:usable:16", "|", "playing", "waitingforkey"}) && out.find("ended") == std::string::npos);
    CHECK(env.opened_video == 1);
    click(page, "b");
    mse_pump(page, env, 30, &doc);
    click(page, "e");
    out = page_log(page);
    CHECK(env.opened_video == 2 && env.last_video_data.size() > 15000);
    CHECK(in_order(out, {"waitingforkey", "|", "playing", "waitingforkey", "canplay", "playing", "ended"}));
  }
  CHECK(a.live == 0);
}

// --- Blob URLs on media elements -----------------------------------------------------------------------------------------------------

static void test_blob_media() {
  TestAllocator a;
  FakeEnvironment env(a);
  mse_serve(env, "mse_muxed.mp4");
  mse_serve(env, "anim.gif");
  MediaEnvironment media;
  Page page(a, env, "http://example.com/", media, true);
  std::string html = std::string("<html><body><video id=v></video><img id=i><button id=b></button><script>") + kLoad +
      "var v = document.getElementById('v'), i = document.getElementById('i'), log = [];"
      "fetch('mse_muxed.mp4').then(function (r) { return r.blob() }).then(function (blob) {"
      "  var url = URL.createObjectURL(new Blob([blob], { type: 'video/mp4' }));"
      "  v.src = url; log.push(url.slice(0, 5), blob.size);"
      "  setTimeout(function () { URL.revokeObjectURL(url) }, 200);"
      "});"
      "fetch('anim.gif').then(function (r) { return r.blob() }).then(function (blob) { i.src = URL.createObjectURL(blob) });"
      "document.getElementById('b').onclick = function () { log.push(v.readyState, v.duration > 0, v.videoWidth, i.complete, i.naturalWidth > 0); console.log(log.join(' ')) };"
      "</script></body></html>";
  page.load(StringView(html.data(), html.size()));
  HtmlDocument doc(a);
  page.render(&doc);
  mse_pump(page, env, 20, &doc);
  page.click(page.document().element_by_id("b")->serial, 0, 0);
  CHECK(env.opened_video == 1 && env.last_video_data.size() > 30000);
  const std::string out = page_log(page);
  CHECK(out.find("blob: 36838 4 true 64 true true") == 0);
}

// --- WebM in MediaSource --------------------------------------------------------------------------------------------------------------

static void test_webm_page() {
  TestAllocator a;
  FakeEnvironment env(a);
  mse_serve(env, "mse_webm.webm");
  MediaEnvironment media;
  Page page(a, env, "http://example.com/", media, true);
  std::string html = std::string("<html><body><video id=v width=96 height=64></video><button id=b></button><button id=e></button><script>") + kLoad +
      "var v = document.getElementById('v'), ms = new MediaSource(), sb, ev = [], log = [];"
      "['loadedmetadata','canplay','play','playing','ended','error'].forEach(function (t) { v.addEventListener(t, function () { ev.push(t) }) });"
      "log.push(MediaSource.isTypeSupported('video/webm; codecs=\"vp9, opus\"'), MediaSource.isTypeSupported('video/webm; codecs=\"theora\"'), MediaSource.isTypeSupported('audio/webm; codecs=\"vorbis\"'));"
      "load(['mse_webm.webm'], function (u8) {"
      "  ms.addEventListener('sourceopen', function () {"
      "    sb = ms.addSourceBuffer('video/webm; codecs=\"vp9, opus\"');"
      "    log.push(sb.mode);"
      "    sb.addEventListener('updateend', function () { if (ms.readyState === 'open') ms.endOfStream() });"
      "    sb.appendBuffer(u8);"
      "  });"
      "  v.src = URL.createObjectURL(ms);"
      "});"
      "document.getElementById('b').onclick = function () { v.play() };"
      "document.getElementById('e').onclick = function () { log.push(sb.buffered.length, sb.buffered.end(0).toFixed(1), v.duration.toFixed(1), v.videoWidth, sb.videoTracks.length, sb.audioTracks.length); console.log(log.join(' ') + ' | ' + ev.join()) };"
      "try { ms.addSourceBuffer('video/webm; codecs=\"theora\"') } catch (e) { log.push(e.name) }"
      "</script></body></html>";
  page.load(StringView(html.data(), html.size()));
  HtmlDocument doc(a);
  page.render(&doc);
  mse_pump(page, env, 14, &doc);
  page.click(page.document().element_by_id("b")->serial, 0, 0);
  mse_pump(page, env, 25, &doc);
  page.click(page.document().element_by_id("e")->serial, 0, 0);
  const std::string out = page_log(page);
  CHECK(out.find("true false true NotSupportedError segments 1 2.0 2.0 64 1 1 | ") == 0 || out.find("true false true NotSupportedError segments 1 2.0 2.0 ") == 0);
  CHECK(in_order(out, {"loadedmetadata", "canplay", "play", "playing", "ended"}) && out.find("error") == std::string::npos);
  // the picture and the sound are two files for two players
  CHECK(env.opened_video == 1 && env.opened_audio == 1);
  CHECK(env.last_video_data.size() > 20000 && env.last_video_data.compare(4, 8, "ftypisom") == 0);
  CHECK(env.last_audio_data.size() > 4000 && env.last_audio_data.compare(0, 4, "OggS") == 0);
}

// --- Forms ------------------------------------------------------------------------------------------------------------------------

static uint32_t serial_of(Page& page, const char* id) {
  dom::Node* n = page.document().element_by_id(id);
  return n ? n->serial : 0;
}

static void type_text(Page& page, const char* text) {
  for (const char* p = text; *p; ++p) page.key(Page::FormKey::Character, *p, 0);
}

static void test_details_and_dialog() {
  TestAllocator a;
  {   // details: closed shows the summary; a click opens it, and a click again closes it
    FakeEnvironment env(a);
    MediaEnvironment media;
    Page page(a, env, "http://example.com/", media, true);
    page.load("<html><body><details id=d><summary id=s>More</summary><p>hidden text</p></details>"
              "<details name=g id=g1 open><summary>One</summary>first</details><details name=g id=g2><summary>Two</summary>second</details>"
              "<script>['d','g1','g2'].forEach(function(id) { document.getElementById(id).addEventListener('toggle', function(e) { console.log('toggle ' + id + ' ' + e.target.open) }) })</script></body></html>");
    std::string text = page_text(page, 40);
    CHECK(text.find("> More") != std::string::npos && text.find("hidden text") == std::string::npos && text.find("v One") != std::string::npos && text.find("first") != std::string::npos);
    page.click(serial_of(page, "s"), 0, 0);
    text = page_text(page, 40);
    CHECK(text.find("v More") != std::string::npos && text.find("hidden text") != std::string::npos);
    CHECK(page_log(page) == "toggle d true");
    page.click(serial_of(page, "s"), 0, 0);
    CHECK(page_text(page, 40).find("hidden text") == std::string::npos);
    page.click(page.document().element_by_id("g2")->first_child->serial, 0, 0);   // (the group keeps one open)
    CHECK(!dom::has_attribute(page.document().element_by_id("g1"), "open") && dom::has_attribute(page.document().element_by_id("g2"), "open"));
    // keyboard: Tab to a summary, Enter opens it
    CHECK(!page.key(Page::FormKey::Tab, 0, 0));   // (leaves the last one: the window goes on from there)
    page.key(Page::FormKey::Tab, 0, 0);
    CHECK(page.focused() && page.focused()->serial == serial_of(page, "s"));
    page.key(Page::FormKey::Enter, 0, 0);
    CHECK(dom::has_attribute(page.document().element_by_id("d"), "open"));
  }
  CHECK(a.live == 0);
  {   // keys without a focus: they go to a page that listens for them on its window, document or body, and what it does not take is the view's
    FakeEnvironment env(a);
    MediaEnvironment media;
    Page page(a, env, "http://example.com/", media, true);
    page.load("<html><body><input id=i><script>var f = function(e) { console.log(e.type + ' ' + e.key + ' ' + (e.target === document.body)); if (e.key === ' ') e.preventDefault(); if (e.key === '/') document.getElementById('i').focus() };"
              "function on() { document.addEventListener('keydown', f) } function off() { document.removeEventListener('keydown', f) }</script><button id=on onclick='on()'>on</button><button id=off onclick='off()'>off</button></body></html>");
    CHECK(!page.hears_keys() && !page.key(Page::FormKey::Character, ' ', 0) && page_log(page).empty());
    page.click(serial_of(page, "on"), 0, 0);
    page.set_focus(nullptr);
    CHECK(page.hears_keys() && page.key(Page::FormKey::Character, ' ', 0) && !page.key(Page::FormKey::Down, 0, 0) && page_log(page) == "keydown   true | keydown ArrowDown true");
    page.key(Page::FormKey::Character, '/', 0);      // (a listener that moves the focus: the key goes there)
    CHECK(page.focused() && page.focused()->serial == serial_of(page, "i"));
    page.click(serial_of(page, "off"), 0, 0);
    CHECK(!page.hears_keys());
  }
  {
    FakeEnvironment env(a);
    MediaEnvironment media;
    Page page(a, env, "http://example.com/", media, true);
    page.load("<html><body><p>x</p><script>window.onkeydown = function(e) { console.log(e.key); return false }</script></body></html>");
    CHECK(page.hears_keys() && page.key(Page::FormKey::Left, 0, 0) && page_log(page) == "ArrowLeft");
  }
  CHECK(a.live == 0);
  {   // dialog
    FakeEnvironment env(a);
    MediaEnvironment media;
    Page page(a, env, "http://example.com/", media, true);
    page.load("<html><body><p id=behind>page text</p><dialog id=d><p>dialog text</p><form method=dialog><button id=ok value=yes>OK</button><button id=no value=no>No</button></form></dialog>"
              "<button id=open1></button><button id=open2></button><script>var d = document.getElementById('d'); var log = [];"
              "d.addEventListener('close', function() { console.log('close ' + d.returnValue) }); d.addEventListener('cancel', function() { console.log('cancel') });"
              "document.getElementById('open1').addEventListener('click', function() { d.show(); console.log(d.open) });"
              "document.getElementById('open2').addEventListener('click', function() { d.showModal() });"
              "document.getElementById('behind').addEventListener('click', function() { console.log('behind clicked') });</script></body></html>");
    CHECK(page_text(page, 40).find("dialog text") == std::string::npos);
    page.click(serial_of(page, "open1"), 0, 0);
    std::string text = page_text(page, 40);
    CHECK(text.find("dialog text") != std::string::npos && text.find("---") != std::string::npos && page_log(page) == "true");
    page.click(serial_of(page, "ok"), 0, 0);   // (a form with method=dialog closes it, with the button's value)
    CHECK(page_text(page, 40).find("dialog text") == std::string::npos && page_log(page) == "true | close yes" && env.navigations.empty());
    page.click(serial_of(page, "open2"), 0, 0);
    text = page_text(page, 40);
    CHECK(text.find("dialog text") < text.find("page text"));   // (a modal dialog is drawn first)
    CHECK(page.has_modal());
    page.click(serial_of(page, "behind"), 0, 0);   // (the page behind it is inert)
    CHECK(page_log(page).find("behind clicked") == std::string::npos);
    page.key(Page::FormKey::Escape, 0, 0);
    CHECK(!page.has_modal() && page_log(page).find("cancel | close") != std::string::npos);
    page.click(serial_of(page, "behind"), 0, 0);
    CHECK(page_log(page).find("behind clicked") != std::string::npos);
  }
  CHECK(a.live == 0);
}

static void test_template() {
  TestAllocator a;
  FakeEnvironment env(a);
  MediaEnvironment media;
  Page page(a, env, "http://example.com/", media, true);
  page.load("<html><body><template id=t><li class=x>item</li><script>console.log('never')</script></template><ul id=u></ul><script>"
            "var t = document.getElementById('t'), u = document.getElementById('u'), r = [];"
            "r.push(t.content.childNodes.length, t.children.length, t.childNodes.length, document.querySelectorAll('.x').length, t.innerHTML);"
            "u.appendChild(t.content.cloneNode(true)); u.appendChild(document.importNode(t.content, true));"
            "r.push(u.children.length, document.querySelectorAll('.x').length, t.content.childNodes.length);"
            "t.innerHTML = '<b>z</b>'; r.push(t.content.firstChild.tagName, t.outerHTML);"
            "var made = document.createElement('template'); r.push(made.content.childNodes.length);"
            "console.log(r.join(' '))</script></body></html>");
  CHECK(page_log(page) == "2 0 0 0 <li class=\"x\">item</li><script>console.log('never')</script> 4 2 2 B <template id=\"t\"><b>z</b></template> 0");
  const std::string text = page_text(page, 40);
  CHECK(text.find("item") != std::string::npos && text.find("never") == std::string::npos);
}

static uint32_t node_of_text(Page& page, const char* text) {
  HtmlDocument doc(page.document().allocator());
  page.render(&doc);
  for (uint64_t i = 0; i < doc.run_count(); ++i)
    if (doc.run_text(i).contains(text)) return doc.run(i).node;
  return 0;
}

// What a page sees when it looks at the platform's interfaces themselves, as scripts do that check what they run in (the attestation script of
// YouTube among them): an object says which interface it is, the operations and accessors are called what they are and read as native code, an
// operation's length is the number of arguments it needs, the members of an interface come before its constructor, and the host's own helpers
// are not among the properties of the window.
static void test_interface_surface() {
  CHECK(run_page("<html><body><div id=d class=c style='color:red'>t</div><script>var T = function (v) { return Object.prototype.toString.call(v) }, d = document.getElementById('d');"
                 "console.log(T(document.body), T(d), T(d.firstChild), T(new Event('x')), T(d.style), T(d.classList), T(document), T(window), String(document.body), String(d))"
                 "</script></body></html>") ==
        "[object HTMLBodyElement] [object HTMLDivElement] [object Text] [object Event] [object CSSStyleDeclaration] [object DOMTokenList] [object HTMLDocument] [object Window] [object HTMLBodyElement] [object HTMLDivElement]");
  CHECK(run_page("<html><body><script>var get = Object.getOwnPropertyDescriptor(Document.prototype, 'body').get;"
                 "console.log(document.createElement.name, get.name, String(document.createElement), String(get), String(window.setTimeout), /\\[native code\\]/.test(String(document.body.appendChild)))"
                 "</script></body></html>") ==
        "createElement get body function createElement() { [native code] } function get body() { [native code] } function setTimeout() { [native code] } true");
  CHECK(run_page("<html><body><script>console.log([document.createElement.length, document.addEventListener.length, window.addEventListener.length, setTimeout.length, fetch.length,"
                 "getComputedStyle.length, postMessage.length, document.body.cloneNode.length, document.body.insertBefore.length, document.body.setAttribute.length, XMLHttpRequest.prototype.open.length].join())"
                 "</script></body></html>") == "1,2,2,1,1,1,1,0,2,2,2");
  CHECK(run_page("<html><body><script>var names = function (C) { return Object.getOwnPropertyNames(C.prototype) };"
                 "console.log(names(SpeechSynthesisEvent).join(), names(SpeechSynthesisErrorEvent).join(), names(SpeechSynthesisUtterance).slice(0, 7).join(), names(MediaMetadata).slice(0, 4).join(),"
                 "['HTMLElement', 'Node', 'Event', 'Document', 'XMLHttpRequest', 'NetworkInformation'].map(function (n) { var all = names(window[n]); return all[all.length - 1] }).join())"
                 "</script></body></html>") ==
        "utterance,charIndex,charLength,elapsedTime,name,constructor error,constructor text,lang,voice,volume,rate,pitch,onstart title,artist,album,artwork "
        "constructor,constructor,constructor,constructor,constructor,constructor");
  CHECK(run_page("<html><body><script>var u = new SpeechSynthesisUtterance('hi'), e = new SpeechSynthesisErrorEvent('error', { utterance: u, error: 'network', charIndex: 3 }), m = new MediaMetadata({ title: 't', artist: 'a' });"
                 "console.log(e instanceof SpeechSynthesisEvent, e instanceof Event, e.type, e.error, e.charIndex, e.utterance === u, e.elapsedTime, u.text, u.onstart, m.title, m.artist, m.album === '', Array.isArray(m.artwork));"
                 "try { SpeechSynthesisEvent('x') } catch (x) { console.log(x.name) }"
                 "</script></body></html>") == "true true error network 3 true 0 hi null t a true true | TypeError");
  CHECK(run_page("<html><body><script>window.__mine = 1; var n = Object.getOwnPropertyNames(window);"
                 "console.log(n.filter(function (x) { return x.indexOf('__') === 0 }).join(), n.indexOf('document') >= 0, n.indexOf('HTMLElement') >= 0, n.indexOf('setTimeout') >= 0, Object.keys(window).indexOf('__mine') >= 0);"
                 "var seen = []; for (var k in window) if (k.indexOf('__') === 0) seen.push(k); console.log(seen.join())"
                 "</script></body></html>") == "__mine true true true true | __mine");
}

// The navigator and the screen answer from their interfaces' prototypes; a blank frame that the page reaches into lists and shapes its interfaces from
// the reference table (DomBindingsSurface.cpp), and its getters answer for the page's own objects.
static void test_reference_surface() {
  CHECK(run_page("<html><body><script>"
                 "console.log(Object.getOwnPropertyNames(navigator).length, Object.getOwnPropertyNames(screen).length, navigator.hasOwnProperty('webdriver'), navigator.webdriver, typeof navigator.userAgent,"
                 "screen.width > 0, screen.availTop, typeof navigator.sendBeacon); var d = Object.getOwnPropertyDescriptor(Navigator.prototype, 'webdriver'); console.log(typeof d.get, d.set, d.enumerable);"
                 "try { Navigator.prototype.webdriver } catch (e) { console.log(e.name, e.message) }"
                 "var c = navigator.connection; console.log(Object.getOwnPropertyNames(NetworkInformation.prototype).join(), 'type' in c, c.onchange, c.effectiveType); console.log(Date.name, String(Date))"
                 "</script></body></html>") ==
        "0 0 false false string true 0 function | function undefined true | TypeError Illegal invocation | onchange,effectiveType,rtt,downlink,saveData,constructor false null 4g | "
        "Date function Date() { [native code] }");
  // the history, the performance object and the document have nothing of their own either (nor when an event handler is set: the browser keeps it); the location has
  // everything
  CHECK(run_page("<html><body><script>var N = function (o) { return Object.getOwnPropertyNames(o) };"
                 "console.log(N(history).length, N(performance).length, N(document).length, N(location).slice(0, 4).join(), N(Location.prototype).join(), document.readyState, history.scrollRestoration, typeof performance.timeOrigin, document.onclick);"
                 "history.scrollRestoration = 'manual'; document.designMode = 'on'; document.onclick = function () { console.log('clicked', N(document).join()) }; document.body.click();"
                 "console.log(history.scrollRestoration, document.designMode, typeof document.implementation.createHTMLDocument, location.valueOf() === location, location.pathname);"
                 "try { Object.defineProperty(location, 'href', { get: function () { return 'x' } }) } catch (e) { console.log(e.name) }"
                 "addEventListener('load', function () { console.log(document.readyState) })</script></body></html>") ==
        "0 0 0 ancestorOrigins,href,origin,protocol constructor loading auto number null | clicked  | manual on function true /dir/page.html | TypeError | complete");
  // a function lists its length and name first, then its prototype
  CHECK(run_page("<html><body><script>var N = function (f) { return Object.getOwnPropertyNames(f).slice(0, 4).join('/') };"
                 "console.log(N(Math.max), N(Event), N(document.createElement).indexOf('length/name'), N(Object.getOwnPropertyDescriptor(Document.prototype, 'body').get).indexOf('length/name'))</script></body></html>") ==
        "length/name length/name/prototype/NONE 0 0");
  // members are on the prototype of the interface that declares them: an <img> has no play or getContext, querySelector is not Node's
  CHECK(run_page("<html><body><p id=p>a<b>b</b></p><form id=f><input id=i value=v></form><script>var E = function (t) { return document.createElement(t) }, own = function (C, n) { return C.prototype.hasOwnProperty(n) };"
                 "var img = E('img'), t = document.getElementById('p').firstChild;"
                 "console.log('play' in img, 'getContext' in img, 'submit' in img, 'select' in img, 'showModal' in img, 'ontouchstart' in img, typeof img.decode, typeof img.focus, typeof img.querySelector, typeof img.remove);"
                 "console.log(typeof E('video').play, typeof E('audio').canPlayType, typeof E('canvas').getContext, typeof E('form').submit, typeof E('input').select, typeof E('dialog').showModal, typeof E('select').checkValidity,"
                 "typeof E('textarea').setSelectionRange, typeof E('button').setCustomValidity);"
                 "console.log(own(Node, 'querySelector'), own(Element, 'querySelector'), own(Document, 'querySelector'), own(DocumentFragment, 'querySelector'), own(Element, 'focus'), own(HTMLElement, 'focus'), own(SVGElement, 'focus'),"
                 "own(CharacterData, 'remove'), 'querySelector' in t, typeof document.querySelector, typeof document.getElementsByName, typeof document.createDocumentFragment().append);"
                 "t.remove(); document.getElementById('i').select(); console.log(document.getElementById('p').textContent, document.querySelectorAll('b').length, document.getElementsByClassName('x').length,"
                 "document.getElementById('f').checkValidity(), E('canvas').getContext('2d') !== null)</script></body></html>") ==
        "false false false false false false function function function function | function function function function function function function function function | "
        "false true true true false true true true false function function function | b 1 0 true true");
  // an element's attributes are its interface's, not properties of its own; what a script puts on it is; the library's own records on it are not listed
  CHECK(run_page("<html><body><p id=p class=c>x</p><script>var p = document.getElementById('p'), h = function (o, k) { return Object.prototype.hasOwnProperty.call(o, k) }; p.mine = 1; p.style.color = 'red';"
                 "console.log(h(p, 'id'), h(p, 'className'), h(p, 'mine'), p.id, 'id' in p, Object.getOwnPropertyDescriptor(p, 'id'), Object.getOwnPropertyNames(p).join(), h(new URL('http://a/b'), 'href'), h(history, 'length'),"
                 "h(p.style, 'color'), Object.getOwnPropertyNames(document.createTextNode('t')).length); p.id = 'q'; console.log(document.getElementById('q') === p)</script></body></html>") ==
        "false false true p true undefined mine false false true 0 | true");
  // reflected attributes of the element interfaces, sizes that are text, the handlers of svg elements and the body, the document's element children
  CHECK(run_page("<html><body><iframe id=f width=50% height=20></iframe><table><tr><td id=t colspan=2 width=30>x</td></tr></table><img id=i width=7><input id=n size=4><script>"
                 "var E = function (t) { return document.createElement(t) }, I = function (i) { return document.getElementById(i) }, f = I('f'), t = I('t'), a = E('a'), m = E('meta'), td = E('td');"
                 "a.hreflang = 'de'; m.httpEquiv = 'refresh'; f.allowFullscreen = true; td.chOff = '3'; td.noWrap = true;"
                 "console.log(typeof f.width, f.width, f.height, t.colSpan, typeof t.width, typeof I('i').width, typeof I('n').size, a.getAttribute('hreflang'), m.getAttribute('http-equiv'), f.hasAttribute('allowfullscreen'),"
                 "td.getAttribute('charoff'), td.hasAttribute('nowrap'), E('video').poster === '', E('ol').compact, E('input').formAction === '');"
                 "var s = document.createElementNS('http://www.w3.org/2000/svg', 'svg'), own = function (C, n) { return C.prototype.hasOwnProperty(n) }; document.body.appendChild(s);"
                 "console.log(document.childElementCount, document.firstElementChild.tagName, document.scrollingElement.tagName, document.onreadystatechange, document.body.onhashchange, s.onclick,"
                 "own(SVGElement, 'onclick'), own(HTMLElement, 'onclick'), own(Element, 'onclick'), own(Element, 'onfullscreenchange'), own(HTMLBodyElement, 'onload'), own(HTMLElement, 'click'), own(Element, 'click'),"
                 "own(Element, 'getElementsByTagName'), own(Node, 'getElementsByTagName'), typeof document.getElementsByTagName, 'ontouchstart' in document);"
                 "var log = []; document.body.onclick = function () { log.push('body') }; s.onclick = function () { log.push('svg') }; s.dispatchEvent(new MouseEvent('click', { bubbles: true })); console.log(log.join())"
                 "</script></body></html>") ==
        "string 50% 20 2 string number number de refresh true 3 true true false true | 1 HTML HTML null null null true true false true true true false true false function false | svg,body");
  // what an object of another window has of its own is asked of that window (not: what it has or inherits)
  CHECK(run_page("<html><body><iframe id=f srcdoc=\"<script>var mine = { a: 1 }; Object.defineProperty(mine, 'h', { value: 2 }); Object.defineProperty(mine, 'g', { get: function () { return 7 }, enumerable: true });</script>\"></iframe><script>"
                 "addEventListener('load', function () { var w = document.getElementById('f').contentWindow, m = w.mine, h = Object.prototype.hasOwnProperty;"
                 "var D = function (o, k) { var d = Object.getOwnPropertyDescriptor(o, k); return d ? ('value' in d ? 'v' + d.value : 'g' + typeof d.get) + (d.enumerable ? 'e' : '') + (d.writable ? 'w' : '') : 'none' };"
                 "console.log(h.call(m, 'a'), h.call(m, 'toString'), h.call(m, 'h'), D(m, 'a'), D(m, 'h'), D(m, 'g'), D(m, 'toString'), m.g, Object.keys(m).join(), h.call(w.navigator, 'webdriver'),"
                 "w.Object.prototype.hasOwnProperty.call(navigator, 'webdriver'), h.call(w, 'mine'), JSON.stringify(m)) })</script></body></html>") ==
        "true false true v1ew v2 gfunctione none 7 a,g false false true {\"a\":1,\"g\":7}");
  {   // the screen is the display, not the page area, and follows a change of either
    TestAllocator a;
    {
      FakeEnvironment env(a);
      MediaEnvironment media;
      media.width = 640; media.height = 480; media.screen_width = 1920; media.screen_height = 1080;
      Page page(a, env, "http://example.com/", media, true);
      page.load("<html><body><script>console.log(screen.width, screen.height, screen.availWidth, innerWidth, Object.getOwnPropertyNames(screen).length);"
                "addEventListener('resize', function () { console.log(screen.width, screen.height, Object.getOwnPropertyNames(screen).length) })</script></body></html>");
      media.width = 800; media.screen_width = 2560; media.screen_height = 1440;
      page.set_media(media);
      CHECK(std::string(page.log().data(), page.log().size()) == "1920 1080 1920 640 0\n2560 1440 0\n");
    }
    CHECK(a.live == 0);
  }
  const char* frame = "<html><body><iframe id=own srcdoc=\"<p>x</p>\"></iframe><script>"
      "var f = document.createElement('iframe'); document.body.appendChild(f); var w = f.contentWindow, names = w.Object.getOwnPropertyNames(w);"
      "var R = function (fn) { try { return String(fn()) } catch (e) { return e.name + ': ' + e.message } };";
  std::string page = std::string(frame) +
      "console.log(names.length, names[0], names.indexOf('__reference_surface'), typeof w.XRWebGLBinding, typeof window.XRWebGLBinding, w.Map.length, w.KeyboardEvent.length,"
      "w.Object.getOwnPropertyNames(w.SVGNumberList.prototype).slice(0, 4).join());"
      "var o = document.getElementById('own').contentWindow; console.log(o.Object.getOwnPropertyNames(o).length === names.length, typeof o.XRWebGLBinding, Object.getOwnPropertyNames(window).length === names.length)"
      "</script></body></html>";
  CHECK(run_page(page.c_str()) == "1225 Object -1 function undefined 0 1 length,numberOfItems,appendItem,clear | false undefined false");
  page = std::string(frame) +   // each member has the table's shape: kind, arity and flags
      "var D = function (C, m) { var d = w.Object.getOwnPropertyDescriptor(w[C].prototype, m); return !d ? 'none' : 'value' in d ? typeof d.value + (typeof d.value === 'function' ? d.value.length : d.value) +"
      "(d.enumerable ? 'e' : '') + (d.writable ? 'w' : '') + (d.configurable ? 'c' : '') : (d.get ? 'g' : '') + (d.set ? 's' : '') + (d.enumerable ? 'e' : '') };"
      "console.log(D('KeyboardEvent', 'ctrlKey'), D('SVGNumberList', 'replaceItem'), D('WebGLRenderingContext', 'DEPTH_RANGE'), D('Map', 'size'), D('SVGElement', 'onbeforetoggle'), D('Range', 'collapse'),"
      "D('XRWebGLBinding', 'getDepthInformation'))</script></body></html>";
  CHECK(run_page(page.c_str()) == "ge function2ewc number2928e g gse function0ewc function1ewc");
  page = std::string(frame) +   // a getter of the frame: the page's own object answers, anything that is not one of its kind is refused, and what the frame has still works
      "var get = w.Object.getOwnPropertyDescriptor(w.Navigator.prototype, 'webdriver').get;"
      "console.log([R(function () { return get.call(navigator) }), R(function () { return get.call(window) }), R(function () { return get.call(w.navigator) }), R(function () { return w.KeyboardEvent.prototype.ctrlKey }),"
      "R(function () { return w.navigator.webdriver }), R(function () { return new w.KeyboardEvent('keydown', { ctrlKey: true }).ctrlKey }), R(function () { return new w.XRWebGLBinding() }),"
      "R(function () { return w.XRWebGLBinding.prototype.getDepthInformation() }), R(function () { return w.document.body.nodeName })].join('; '))</script></body></html>";
  CHECK(run_page(page.c_str()) == "false; TypeError: Illegal invocation; false; TypeError: Illegal invocation; false; true; TypeError: Illegal constructor; TypeError: Illegal invocation; BODY");
}

static void test_iframe() {
  TestAllocator a;
  {   // srcdoc and src: the page of the frame is drawn between rules
    FakeEnvironment env(a);
    env.files["http://example.com/frame.html"] = "<html><body><h1>From a file</h1><p>second <a href=/x>link</a></p></body></html>";
    MediaEnvironment media;
    Page page(a, env, "http://example.com/", media, true);
    page.load("<html><body><p>before</p><iframe id=f srcdoc=\"<p>inner text</p><button id=b>Go</button>\"></iframe><iframe id=g src=frame.html>fallback</iframe><p>after</p></body></html>");
    const std::string text = page_text(page, 60);
    CHECK(text.find("before") < text.find("inner text") && text.find("inner text") < text.find("From a file") && text.find("From a file") < text.find("after"));
    CHECK(text.find("[ Go ]") != std::string::npos && text.find("---") != std::string::npos && text.find("fallback") == std::string::npos);
    CHECK(text.find("second link") != std::string::npos);
  }
  CHECK(a.live == 0);
  {   // clicks and typing reach the frame; messages go both ways
    FakeEnvironment env(a);
    MediaEnvironment media;
    Page page(a, env, "http://example.com/", media, true);
    page.load("<html><body><iframe id=f srcdoc=\"<input id=i><button id=b>Press</button><script>"
              "document.getElementById('b').addEventListener('click', function() { parent.postMessage('clicked ' + document.getElementById('i').value, '*') });"
              "window.addEventListener('message', function(e) { parent.postMessage('echo:' + e.data, '*') })</script>\"></iframe><button id=ask>ask</button><script>"
              "window.addEventListener('message', function(e) { console.log('got ' + e.data + ' ' + (e.origin === 'http://example.com')) });"
              "document.getElementById('ask').addEventListener('click', function() { document.getElementById('f').contentWindow.postMessage('hello', '*') })</script></body></html>");
    const uint32_t input = node_of_text(page, "[ ");   // (the first control of the frame)
    CHECK(dom::frame_tag_of(input) == 1);
    page.click(input, 0, 0);
    CHECK(page.has_focus());
    type_text(page, "abc");
    CHECK(page_text(page, 60).find("[abc|") != std::string::npos);
    page.click(node_of_text(page, "[ Press ]"), 0, 0);
    page.run_due_timers(1e18);
    CHECK(page_log(page) == "got clicked abc true");
    page.click(serial_of(page, "ask"), 0, 0);
    CHECK(page.focused() && page.focused()->serial == serial_of(page, "ask"));   // (the focus left the frame)
    page.run_due_timers(1e18);   // (the message goes to the frame, whose answer comes in the same turn or the next)
    page.run_due_timers(1e18);
    CHECK(page_log(page) == "got clicked abc true | got echo:hello true");
  }
  CHECK(a.live == 0);
  {   // a sandboxed frame runs no scripts; contentWindow and window.parent
    FakeEnvironment env(a);
    MediaEnvironment media;
    Page page(a, env, "http://example.com/", media, true);
    page.load("<html><body><iframe sandbox srcdoc=\"<p>quiet</p><script>parent.postMessage('x', '*')</script>\"></iframe><script>"
              "window.addEventListener('message', function(e) { console.log('message ' + e.data) });"
              "console.log(window.parent === window, typeof document.querySelector('iframe').contentWindow.postMessage, document.querySelector('iframe').contentDocument)</script></body></html>");
    page.run_due_timers(1e18);
    CHECK(page_log(page) == "true function null");
    CHECK(page_text(page, 60).find("quiet") != std::string::npos);
  }
  CHECK(a.live == 0);
  {   // the document and window of a frame, reached from the page around it (and the other way)
    FakeEnvironment env(a);
    MediaEnvironment media;
    Page page(a, env, "http://example.com/", media, true);
    page.load("<html><body><iframe id=f srcdoc=\"<p id=p class=c>inner</p><ul><li>a<li>b</ul><script>window.answer = 42; function twice(x) { return x * 2 }</script>\"></iframe><script>"
              "var f = document.getElementById('f'), d = f.contentDocument, w = f.contentWindow;"
              "console.log(d !== null, d === f.contentDocument, d.getElementById('p').textContent, d.querySelectorAll('li').length, d.body.children.length);"
              "console.log(w.answer, w.twice(21), w.document === d, d.getElementById('p').className, d.defaultView === w);"
              "d.getElementById('p').textContent = 'changed'; d.title = 'T';"
              "console.log(d.getElementById('p').textContent, d.title, [].map.call(d.querySelectorAll('li'), function(e) { return e.textContent }).join(), 'answer' in w, 'nope' in w);"
              "try { d.createElement('') } catch (e) { console.log(e.name, e instanceof DOMException) }"
              "w.callback = function(x) { return 'from parent ' + x };"
              "console.log(w.eval('callback(7)'), w.parent === window, Object.keys(d.getElementById('p').dataset).length);"
              "</script></body></html>");
    CHECK(page_log(page) == "true true inner 2 3 | 42 42 true c true | changed T a,b true false | InvalidCharacterError true | from parent 7 true 0");
  }
  CHECK(a.live == 0);
  {   // A frame's built-ins used on the page's own values, as a script does that wants built-ins nobody has replaced (the attestation script of YouTube
      // takes String.prototype.replace and Function.prototype.toString from a frame it makes, reads the text of its own functions with them, edits it and
      // evaluates it again): the text of a function of another window is its text there, apply() takes its arguments from an array of another window,
      // and a regular expression of another window still replaces and splits.
    FakeEnvironment env(a);
    MediaEnvironment media;
    Page page(a, env, "http://example.com/", media, true);
    page.load("<html><body><script>"
              "var f = document.createElement('iframe'); document.body.appendChild(f); var w = f.contentWindow;"
              "var N = function (a, b) { return a + b; };"
              "var text = w.String.prototype.replace.toString, replace = w.String.prototype.replace;"
              "console.log(text.apply(N, []), text.call(replace), text === w.Function.prototype.toString);"
              "var patched = replace.apply('0,' + text.apply(N, []), ['+', '*']);"
              "console.log(patched, eval(patched)(6, 7));"
              "console.log(replace.apply('a-b-c', [/-/g, '+']), replace.call('x1y22', /\\d+/g, function (m) { return '<' + m.length + '>'; }), w.String.prototype.split.call('a1b2c', /\\d/).join());"
              "w.eval('function twice(x) { return x * 2 }');"
              "console.log(w.Math.max.apply(null, [3, 9, 4]), '' + w.twice, Function.prototype.toString.call(w.twice), String(w.Math.max), w.twice.apply(null, [21]));"
              "try { text.call({}) } catch (e) { console.log(e.name) }"
              "console.log(Function.prototype.toString.call(Function.prototype.toString), (function () {}).toString.name)"
              "</script></body></html>");
    CHECK(page_log(page) == "function (a, b) { return a + b; } function replace() { [native code] } true | 0,function (a, b) { return a * b; } 42 | a+b+c x<1>y<2> a,b,c | "
                            "9 function twice(x) { return x * 2 } function twice(x) { return x * 2 } function max() { [native code] } 42 | TypeError | function toString() { [native code] } toString");
    if (page_log(page).find("function max") == std::string::npos) printf("   frame built-ins: %s\n", page_log(page).c_str());
  }
  CHECK(a.live == 0);
  {   // A function taken from a frame goes on working when the frame has left the document (the attestation script removes its frame at once and uses the
      // functions in later tasks; with the frame's script gone the video stopped after a minute). The page of the frame is kept, with nothing running in
      // it. An <iframe> that is put back is a new window.
    FakeEnvironment env(a);
    MediaEnvironment media;
    Page page(a, env, "http://example.com/", media, true);
    page.load("<html><body><script>"
              "var f = document.createElement('iframe'); document.body.appendChild(f); var w = f.contentWindow;"
              "var text = w.Function.prototype.toString, replace = w.String.prototype.replace, max = w.Math.max; w.mark = 'first';"
              "w.setTimeout(function () { console.log('a timer of the removed frame ran') }, 5);"
              "document.body.removeChild(f);"
              "console.log(replace.call('a-b', '-', '+'), max(2, 7));"
              "setTimeout(function () {"
              "  console.log(replace.apply('x1', ['1', '2']), text.call(function () { return 1; }), max.apply(null, [4, 9, 3]), typeof replace.apply, w.mark);"
              "  document.body.appendChild(f);"
              "  console.log(f.contentWindow === w, f.contentWindow.mark, typeof f.contentWindow.Math.max, w.mark, replace.call('q', 'q', 'r'));"
              "}, 10);"
              "</script></body></html>");
    page_text(page, 60);   // (the frames are compared with the document: the one that was removed is retired)
    page.run_due_timers(1e18);
    page_text(page, 60);
    page.run_due_timers(1e18);
    CHECK(page_log(page) == "a+b 7 | x2 function () { return 1; } 9 function first | false undefined function first r");
    if (page_log(page).find("first r") == std::string::npos) printf("   removed frame: %s\n", page_log(page).c_str());
  }
  CHECK(a.live == 0);
  {   // only the last few removed frames are kept (a page that makes frame after frame); a frame nobody took anything from is not kept at all
    FakeEnvironment env(a);
    MediaEnvironment media;
    Page page(a, env, "http://example.com/", media, true);
    page.load("<html><body><iframe id=plain srcdoc='<p>plain</p>'></iframe><script>"
              "var fs = []; for (var i = 0; i < 7; i++) { var e = document.createElement('iframe'); document.body.appendChild(e); fs.push(e.contentWindow.Math.max); document.body.removeChild(e); }"
              "var plain = document.getElementById('plain'); plain.parentNode.removeChild(plain);"
              "setTimeout(function () { var r = fs.map(function (m) { try { return String(m(1, 2)); } catch (x) { return 'threw'; } });"
              "  console.log(r.slice(0, 2).join(), r.slice(-4).join()); }, 10);"   // (a function of a window that is gone answers nothing)
              "</script></body></html>");
    page_text(page, 60);
    page.run_due_timers(1e18);
    CHECK(page_log(page) == "undefined,undefined 2,2,2,2");
    if (page_log(page) != "undefined,undefined 2,2,2,2") printf("   removed frames: %s\n", page_log(page).c_str());
  }
  CHECK(a.live == 0);
  {   // a form with a target submits into the frame of that name, in the encoding of the page (or of its accept-charset)
    const char* accept[] = {"", " accept-charset=utf-8"};
    const char* expected[] = {"?q=caf%E9+%26%238359%3B", "?q=caf%C3%A9+%E2%82%A7"};
    for (int k = 0; k < 2; ++k) {
      FakeEnvironment env(a);
      env.files["http://example.com/answer.html?"] = "<p>answer</p>";
      MediaEnvironment media;
      Page page(a, env, "http://example.com/", media, true);
      page.set_character_set(dom::Encoding::Windows1252);
      std::string source = std::string("<html><body><iframe name=out></iframe><form id=f action=/answer.html target=out") + accept[k] +
                           "><input name=q value='caf\xC3\xA9 \xE2\x82\xA7'></form><script>var i = document.querySelector('iframe'); "
                           "i.onload = function () { console.log(i.contentWindow.location.search) }; document.getElementById('f').submit()</script></body></html>";
      page.load(source.c_str());
      page.load_frames_all();
      CHECK(page_log(page) == expected[k]);
      CHECK(env.navigations.empty());
    }
  }
  CHECK(a.live == 0);
  {   // a POST into a frame shows the answer there
    FakeEnvironment env(a);
    env.net.answers["POST http://example.com/answer"] = {200, "Content-Type: text/html\r\n", "<p id=r>posted</p>"};
    MediaEnvironment media;
    Page page(a, env, "http://example.com/", media, true);
    page.load("<html><body><iframe name=out></iframe><form id=f method=post action=/answer target=out><input name=q value=1></form><script>"
              "var i = document.querySelector('iframe'); i.onload = function () { console.log(i.contentDocument.getElementById('r').textContent) }; document.getElementById('f').submit()</script></body></html>");
    page.load_frames_all();
    CHECK(page_log(page) == "posted");
    CHECK(env.posts.empty() && env.navigations.empty());
  }
  CHECK(a.live == 0);
  {   // targets: a sibling frame, the top page, the parent, a new window
    struct Case {
      const char* target;
      const char* log;
      const char* navigation;
      const char* open;
    } cases[] = {{"b", "b loaded answer", nullptr, nullptr},
                 {"_top", "b loaded ", "http://example.com/answer.html?", nullptr},
                 {"_parent", "b loaded ", "http://example.com/answer.html?", nullptr},
                 {"_blank", "b loaded ", nullptr, "http://example.com/answer.html? [_blank] noopener"},
                 {"nowhere", "b loaded ", nullptr, "http://example.com/answer.html? [nowhere]"}};
    for (const Case& c : cases) {
      FakeEnvironment env(a);
      env.files["http://example.com/answer.html?"] = "<p>answer</p>";
      MediaEnvironment media;
      Page page(a, env, "http://example.com/", media, true);
      std::string source = std::string("<html><body><iframe id=a srcdoc=\"<form id=f action=/answer.html target=") + c.target +
                           "></form><script>document.getElementById('f').submit()</script>\"></iframe><iframe id=b name=b></iframe><script>"
                           "var b = document.getElementById('b'); b.onload = function () { console.log('b loaded', b.contentDocument.body.textContent) }</script></body></html>";
      page.load(source.c_str());
      page.load_frames_all();
      CHECK(page_log(page) == c.log);
      CHECK(env.navigations.size() == (c.navigation ? 1u : 0u) && (!c.navigation || env.navigations[0] == c.navigation));
      CHECK(env.opens.size() == (c.open ? 1u : 0u) && (!c.open || env.opens[0] == c.open));
    }
  }
  CHECK(a.live == 0);
  {   // links with a target, <base target>, window.name; a form posted into a new window
    struct Case {
      const char* html;
      const char* log;
      const char* open;
    } cases[] = {
        {"<iframe name=b></iframe><a id=l href=/answer.html target=b>go</a><script>var b = document.querySelector('iframe'); console.log(b.contentWindow.name); b.onload = function () { console.log('loaded', b.contentDocument.body.textContent) }; document.getElementById('l').click()</script>", "b | loaded answer", nullptr},
        {"<base target=b><iframe name=b></iframe><a id=l href=/answer.html>go</a><script>var b = document.querySelector('iframe'); b.onload = function () { console.log('loaded', b.contentDocument.body.textContent) }; document.getElementById('l').click()</script>", "loaded answer", nullptr},
        {"<a id=l href=/answer.html target=_blank>go</a><script>document.getElementById('l').click()</script>", "", "http://example.com/answer.html [_blank] noopener"},
        {"<iframe srcdoc=\"<script>window.name = 'w'</script>\"></iframe><form id=f action=/answer.html target=w></form><script>var i = document.querySelector('iframe'), n = 0; i.onload = function () { if (n++ == 0) document.getElementById('f').submit(); else console.log('second', i.contentDocument.body.textContent) }</script>", "second answer", nullptr},
        {"<form id=f method=post action=/answer target=_blank><input name=q value=1></form><script>document.getElementById('f').submit()</script>", "", "http://example.com/answer [_blank] POST application/x-www-form-urlencoded q=1 noopener"},
        {"<a id=l href=/answer.html target=pop rel=noreferrer>go</a><a id=m href=/answer.html target=pop2>go</a><script>document.getElementById('l').click(); document.getElementById('m').click()</script>", "", "http://example.com/answer.html [pop] noopener|http://example.com/answer.html [pop2]"},
        {"<script>window.name = 'me'</script><a id=l href=/answer.html target=me>go</a><script>document.getElementById('l').click()</script>", "", "nav:http://example.com/answer.html"}};
    for (const Case& c : cases) {
      FakeEnvironment env(a);
      env.files["http://example.com/answer.html"] = "<p>answer</p>";
      env.files["http://example.com/answer.html?"] = "<p>answer</p>";
      MediaEnvironment media;
      Page page(a, env, "http://example.com/", media, true);
      std::string source = std::string("<html><body>") + c.html + "</body></html>";
      page.load(source.c_str());
      page.load_frames_all();
      CHECK(page_log(page) == c.log);
      std::string got;   // (the windows that were opened, then the navigations of this one)
      for (const std::string& o : env.opens) got += (got.empty() ? "" : "|") + o;
      for (const std::string& n : env.navigations) got += (got.empty() ? "" : "|") + std::string("nav:") + n;
      CHECK(got == (c.open ? c.open : ""));
    }
  }
  CHECK(a.live == 0);
  {   // following a link in a frame moves the frame
    FakeEnvironment env(a);
    env.files["http://example.com/next.html"] = "<p>the next page</p>";
    MediaEnvironment media;
    Page page(a, env, "http://example.com/", media, true);
    page.load("<html><body><iframe srcdoc=\"<a href='next.html'>go on</a>\"></iframe></body></html>");
    page.click(node_of_text(page, "go on"), 0, 0);
    const std::string text = page_text(page, 60);
    CHECK(env.navigations.empty() && text.find("the next page") != std::string::npos && text.find("go on") == std::string::npos);
  }
  CHECK(a.live == 0);
}

// Paints the nth svg of a page (w x h) into a surface and gives the pixel at (x, y) of it.
static uint32_t svg_pixel(TestAllocator& a, Page& page, uint32_t w, uint32_t h, int32_t x, int32_t y, uint32_t which = 0) {
  HtmlDocument doc(page.document().allocator());
  page.render(&doc);
  const Run* run = find_object(doc, ObjectKind::Svg, which);
  if (!run) return 0x12345678u;
  Surface32 target(a, w + 2, h + 2);
  graphics::SoftwareRenderer2D renderer(target.surface);
  renderer.fill_rect({0, 0, w + 2, h + 2}, 0xFFFFFFFFu);
  page.objects().paint_object(renderer, run->node, ObjectKind::Svg, 0, 0, w, h, Rect2D{0, 0, w + 2, h + 2});
  return target.at(x, y);
}

static void test_svg() {
  TestAllocator a;
  MediaEnvironment media;
  {   // shapes, styles, transforms
    FakeEnvironment env(a);
    Page page(a, env, "http://example.com/", media, true);
    page.load("<html><body><svg width=40 height=30><rect width=40 height=30 fill=\"#ff0000\"/><circle cx=20 cy=15 r=8 style=\"fill:blue\"/></svg>"
              "<svg width=40 height=30 viewBox=\"0 0 4 3\"><g transform=\"translate(1 1)\" fill=green><rect width=2 height=1 /></g><polygon points=\"0,3 1,1 2,3\" fill=#ffff00 /></svg>"
              "<svg width=40 height=30><path d=\"M0 0 H40 V10 H0 Z\" fill=black /><path d=\"M5 20 L35 20\" stroke=#00ff00 stroke-width=6 /><ellipse cx=20 cy=26 rx=10 ry=3 fill=none stroke=red /></svg>"
              "<p>after</p></body></html>");
    HtmlDocument doc(a);
    page.render(&doc);
    const Run* first = find_object(doc, ObjectKind::Svg, 0);
    CHECK(first && first->object_w == 40 && first->object_h == 30);
    CHECK(svg_pixel(a, page, 40, 30, 3, 3, 0) == 0xFFFF0000u && svg_pixel(a, page, 40, 30, 20, 15, 0) == 0xFF0000FFu && svg_pixel(a, page, 40, 30, 38, 28, 0) == 0xFFFF0000u);
    CHECK(svg_pixel(a, page, 40, 30, 15, 15, 1) == 0xFF008000u && svg_pixel(a, page, 40, 30, 35, 5, 1) == 0xFFFFFFFFu && svg_pixel(a, page, 40, 30, 10, 28, 1) == 0xFFFFFF00u);
    CHECK(svg_pixel(a, page, 40, 30, 20, 5, 2) == 0xFF000000u && svg_pixel(a, page, 40, 30, 20, 20, 2) == 0xFF00FF00u && svg_pixel(a, page, 40, 30, 20, 13, 2) == 0xFFFFFFFFu);
    CHECK(page_text(page, 60).find("after") != std::string::npos);
  }
  {   // gradients, rounded rectangles, arcs, use and defs, text
    FakeEnvironment env(a);
    Page page(a, env, "http://example.com/", media, true);
    page.load("<html><body><svg width=40 height=20><defs><linearGradient id=g x1=0 y1=0 x2=1 y2=0><stop offset=0 stop-color=#ff0000 /><stop offset=1 stop-color=#0000ff /></linearGradient>"
              "<rect id=box width=10 height=10 fill=#00ff00 /></defs><rect width=40 height=10 fill=\"url(#g)\" /><use href=\"#box\" x=0 y=10 /></svg>"
              "<svg width=40 height=40><rect width=40 height=40 rx=20 ry=20 fill=#000000 /><path d=\"M10 20 A10 10 0 0 1 30 20\" fill=none stroke=#ff00ff stroke-width=4 /></svg>"
              "<svg width=60 height=20><text x=2 y=14 font-size=14 fill=#000000>Hi</text></svg></body></html>");
    const uint32_t left = svg_pixel(a, page, 40, 20, 2, 4, 0), right = svg_pixel(a, page, 40, 20, 37, 4, 0);
    CHECK(((left >> 16) & 255) > 200 && (left & 255) < 60 && (right & 255) > 190 && ((right >> 16) & 255) < 60);
    CHECK(svg_pixel(a, page, 40, 20, 5, 15, 0) == 0xFF00FF00u && svg_pixel(a, page, 40, 20, 20, 15, 0) == 0xFFFFFFFFu);
    CHECK(svg_pixel(a, page, 40, 40, 20, 20, 1) == 0xFF000000u && svg_pixel(a, page, 40, 40, 1, 1, 1) == 0xFFFFFFFFu && svg_pixel(a, page, 40, 40, 20, 10, 1) == 0xFFFF00FFu);
    bool ink = false;
    for (int32_t y = 0; y < 20; ++y)
      for (int32_t x = 0; x < 30; ++x) ink = ink || svg_pixel(a, page, 60, 20, x, y, 2) != 0xFFFFFFFFu;
    CHECK(ink);
  }
  {   // a script changes it; an <img> of an svg file; display none
    FakeEnvironment env(a);
    env.blobs["http://example.com/dot.svg"] = "<?xml version=\"1.0\"?><svg xmlns=\"http://www.w3.org/2000/svg\" width=\"20\" height=\"20\"><rect width=\"20\" height=\"20\" fill=\"#0000ff\"/></svg>";
    Page page(a, env, "http://example.com/", media, true);
    page.load("<html><body><svg id=s width=20 height=20><rect id=r width=20 height=20 fill=red /><circle r=5 cx=5 cy=5 display=none /></svg><img src=dot.svg id=i>"
              "<script>document.getElementById('r').setAttribute('fill', 'lime')</script></body></html>");
    CHECK(svg_pixel(a, page, 20, 20, 10, 10, 0) == 0xFF00FF00u);
    HtmlDocument doc(a);
    page.render(&doc);
    const Run* img = find_object(doc, ObjectKind::Image, 0);
    CHECK(img && img->object_w == 20);
    Surface32 target(a, 22, 22);
    graphics::SoftwareRenderer2D renderer(target.surface);
    page.objects().paint_object(renderer, img->node, ObjectKind::Image, 0, 0, 20, 20, Rect2D{0, 0, 22, 22});
    CHECK(target.at(10, 10) == 0xFF0000FFu);
  }
  CHECK(a.live == 0);
}

static void settle_page(Page& page, FakeEnvironment& env, int rounds = 600);

// A page as it is painted: the top left `w` by `h` pixels of it.
struct PaintedPage {
  PaintedPage(TestAllocator& a, Page& page, uint32_t w, uint32_t h) : target(a, w, h) {
    font::FontSet fonts(a);
    fonts.add_bundled_fonts();
    PagePicture picture(a);
    ok = page.render_picture(&picture, fonts);
    graphics::SoftwareRenderer2D renderer(target.surface, nullptr, &a);
    const graphics::Rect2D all{0, 0, w, h};
    renderer.fill_rect(all, 0xFFFFFFFFu);
    paint::DisplayPainter painter(a, fonts, &page.objects());
    painter.paint(renderer, picture.list, 0, 0, all);
  }
  uint32_t at(int32_t x, int32_t y) { return target.at(x, y) | 0xFF000000u; }
  Surface32 target;
  bool ok = false;
};

constexpr uint32_t kWhitePixel = 0xFFFFFFFFu, kRedPixel = 0xFFFF0000u, kLimePixel = 0xFF00FF00u, kBluePixel = 0xFF0000FFu, kBlackPixel = 0xFF000000u;
static bool near_pixel(uint32_t a, uint32_t b, int by) {
  for (int shift = 0; shift < 24; shift += 8) {
    const int d = static_cast<int>((a >> shift) & 255) - static_cast<int>((b >> shift) & 255);
    if (d > by || d < -by) return false;
  }
  return true;
}

static void test_svg_references() {
  TestAllocator a;
  MediaEnvironment media;
  const auto drawing = [&](const char* inside, auto&& check) {   // one drawing of 40 by 40
    FakeEnvironment env(a);
    env.blobs["http://example.com/wide.svg"] = "<svg xmlns='http://www.w3.org/2000/svg' width='20' height='10'><rect width='20' height='10' fill='#0000ff'/></svg>";
    Page page(a, env, "http://example.com/", media, true);
    page.load(("<html><body><svg id=top width=40 height=40>" + std::string(inside) + "</svg></body></html>").c_str());
    check([&](int32_t x, int32_t y) { return svg_pixel(a, page, 40, 40, x, y); });
  };
  // clip-path: the union of the shapes, in either unit, cut by a clip of its own; the rule; a basic shape; a reference to nothing
  drawing("<clipPath id=c><rect width=10 height=40 /><rect x=30 width=10 height=40 /></clipPath><rect width=40 height=40 fill=red clip-path='url(#c)' />", [](auto at) {
    CHECK(at(5, 20) == kRedPixel && at(35, 20) == kRedPixel && at(20, 20) == kWhitePixel);
  });
  drawing("<clipPath id=c clipPathUnits=objectBoundingBox><rect width=.5 height=.5 /></clipPath><rect x=10 y=10 width=20 height=20 fill=red clip-path='url(#c)' />", [](auto at) {
    CHECK(at(12, 12) == kRedPixel && at(22, 12) == kWhitePixel && at(12, 22) == kWhitePixel);
  });
  drawing("<clipPath id=d><rect width=40 height=20 /></clipPath><clipPath id=c clip-path='url(#d)'><rect width=20 height=40 /></clipPath><g clip-path='url(#c)'><rect width=40 height=40 fill=red /></g>", [](auto at) {
    CHECK(at(10, 10) == kRedPixel && at(30, 10) == kWhitePixel && at(10, 30) == kWhitePixel);
  });
  drawing("<clipPath id=c><path clip-rule=evenodd d='M0 0H40V40H0ZM10 10H30V30H10Z' /></clipPath><rect width=40 height=40 fill=red clip-path='url(#c)' />", [](auto at) { CHECK(at(5, 5) == kRedPixel && at(20, 20) == kWhitePixel); });
  drawing("<rect width=40 height=40 fill=red style='clip-path:inset(10px 20px 0 0)' />", [](auto at) { CHECK(at(10, 20) == kRedPixel && at(10, 5) == kWhitePixel && at(30, 20) == kWhitePixel); });
  drawing("<rect width=40 height=40 fill=red clip-path='url(#nothing)' /><clipPath id=e /><rect width=10 height=10 fill=blue clip-path='url(#e)' />", [](auto at) { CHECK(at(20, 20) == kRedPixel && at(5, 5) == kRedPixel); });
  // mask: by luminance, by alpha, and outside of its region nothing is left
  drawing("<mask id=m x=0 y=0 width=1 height=1><rect width=20 height=40 fill=white /><rect x=20 width=10 height=40 fill=black /></mask><rect width=40 height=40 fill=red mask='url(#m)' />", [](auto at) {
    CHECK(at(10, 20) == kRedPixel && at(25, 20) == kWhitePixel && at(35, 20) == kWhitePixel);
  });
  drawing("<mask id=m maskUnits=userSpaceOnUse x=0 y=0 width=30 height=40 style='mask-type:alpha'><rect width=40 height=40 fill=black fill-opacity=.5 /></mask><rect width=40 height=40 fill=red mask='url(#m)' />", [](auto at) {
    CHECK(near_pixel(at(10, 20), 0xFFFF8080u, 3) && at(35, 20) == kWhitePixel);
  });
  // patterns: in both units, with a view box, a transform, and what is inherited from another
  drawing("<pattern id=p width=10 height=10 patternUnits=userSpaceOnUse><rect width=5 height=10 fill=red /></pattern><rect width=40 height=20 fill='url(#p)' />"
          "<pattern id=q href='#p' patternTransform='translate(5 0)' /><rect y=20 width=40 height=20 fill='url(#q)' />", [](auto at) {
    CHECK(at(2, 5) == kRedPixel && at(7, 5) == kWhitePixel && at(32, 5) == kRedPixel && at(2, 25) == kWhitePixel && at(7, 25) == kRedPixel);
  });
  drawing("<pattern id=p width=.5 height=.5 viewBox='0 0 2 2'><rect width=1 height=2 fill=blue /></pattern><rect width=40 height=40 fill='url(#p)' />", [](auto at) {
    CHECK(at(5, 10) == kBluePixel && at(15, 10) == kWhitePixel && at(25, 30) == kBluePixel);
  });
  // markers: at the ends and between, turned as the line goes, as large as the stroke is wide
  drawing("<marker id=m markerWidth=4 markerHeight=4 refX=2 refY=2><rect width=4 height=4 fill=red /></marker><path d='M10 10H30V30' fill=none stroke=black stroke-width=2 marker-start='url(#m)' marker-end='url(#m)' />", [](auto at) {
    CHECK(at(7, 7) == kRedPixel && at(13, 13) == kRedPixel && at(27, 27) == kRedPixel && at(27, 13) == kWhitePixel && at(20, 10) == kBlackPixel);
  });
  drawing("<marker id=m markerUnits=userSpaceOnUse markerWidth=10 markerHeight=4 refY=2 orient=auto><rect width=10 height=4 fill=red /></marker><path d='M10 5V20' stroke=black marker-end='url(#m)' />", [](auto at) {
    CHECK(at(10, 26) == kRedPixel && at(16, 20) == kWhitePixel);
  });
  // drawings inside drawings, and symbols
  drawing("<svg x=10 y=10 width=20 height=20 viewBox='0 0 2 2'><rect width=1 height=1 fill=red /><rect x=1 y=1 width=5 height=5 fill=blue /></svg>"
          "<symbol id=s viewBox='0 0 1 1'><rect width=1 height=1 fill=lime /></symbol><use href='#s' x=30 width=10 height=10 />", [](auto at) {
    CHECK(at(15, 15) == kRedPixel && at(25, 25) == kBluePixel && at(35, 35) == kWhitePixel && at(35, 5) == kLimePixel && at(5, 5) == kWhitePixel);
  });
  // pictures keep their shape (or not), and tell the page when they are there
  drawing("<image href=wide.svg width=40 height=40 />", [](auto at) { CHECK(at(20, 20) == kBluePixel && at(20, 5) == kWhitePixel && at(20, 35) == kWhitePixel); });
  drawing("<image href=wide.svg width=40 height=40 preserveAspectRatio=none />", [](auto at) { CHECK(at(20, 2) == kBluePixel && at(20, 38) == kBluePixel); });
  {
    FakeEnvironment env(a);
    env.blobs["http://example.com/wide.svg"] = "<svg xmlns='http://www.w3.org/2000/svg' width='20' height='10'/>";
    Page page(a, env, "http://example.com/", media, true);
    page.load("<html><body><p id=out></p><svg width=40 height=40><image id=i href=wide.svg width=40 height=40 /><image id=n href=none.svg width=40 height=40 /></svg>"
              "<script>const o = document.getElementById('out'), say = e => o.textContent += e.target.id + e.type + ' ';"
              "for (const e of ['i', 'n']) for (const t of ['load', 'error']) document.getElementById(e).addEventListener(t, say)</script></body></html>");
    HtmlDocument doc(a);
    page.render(&doc);
    settle_page(page, env, 100);
    const std::string text = page_text(page, 60);
    CHECK(text.find("iload") != std::string::npos && text.find("nerror") != std::string::npos && text.find("ierror") == std::string::npos);
  }
  // gradients: the transform, the spread, and stops that another has
  drawing("<linearGradient id=g gradientUnits=userSpaceOnUse x2=10 spreadMethod=repeat><stop stop-color=red /><stop offset=.5 stop-color=red /><stop offset=.5 stop-color=blue /><stop offset=1 stop-color=blue /></linearGradient>"
          "<linearGradient id=h href='#g' gradientTransform='rotate(90)' /><rect width=40 height=20 fill='url(#g)' /><rect y=20 width=40 height=20 fill='url(#h)' />", [](auto at) {
    CHECK(at(2, 5) == kRedPixel && at(7, 5) == kBluePixel && at(32, 5) == kRedPixel && at(37, 5) == kBluePixel && at(2, 22) == kRedPixel && at(30, 27) == kBluePixel);
  });
  // text on a path runs where the path does: down the right side
  drawing("<path id=w d='M30 2V38' /><text font-size=12 fill=black><textPath href='#w'>HHHH</textPath></text>", [](auto at) {
    int left = 0, right = 0;
    for (int32_t y = 0; y < 40; ++y)
      for (int32_t x = 0; x < 40; ++x) (x < 29 ? left : right) += (at(x, y) & 255) < 128;
    CHECK(left == 0 && right > 40);
  });
  // the stroke first, then the fill
  drawing("<rect x=10 y=10 width=20 height=20 fill=red stroke=blue stroke-width=10 paint-order=stroke />", [](auto at) { CHECK(at(12, 20) == kRedPixel && at(7, 20) == kBluePixel); });
  // kernelUnitLength: one step of the kernel is so many user units
  drawing("<filter id=f x=0 y=0 width=1 height=1 color-interpolation-filters=sRGB><feConvolveMatrix order='3 1' kernelMatrix='1 0 0' divisor=1 targetX=1 edgeMode=none kernelUnitLength=10 /></filter>"
          "<g filter='url(#f)'><rect width=40 height=40 fill=none stroke=none /><rect x=10 width=10 height=40 fill=red /><rect x=39 width=1 height=40 fill=blue /><rect width=1 height=40 fill=blue /></g>", [](auto at) {
    CHECK((near_pixel(at(5, 20), kRedPixel, 40) || near_pixel(at(25, 20), kRedPixel, 40)) && !near_pixel(at(15, 20), kRedPixel, 100));
  });
  // what refers to itself ends
  drawing("<pattern id=p width=10 height=10 patternUnits=userSpaceOnUse><rect width=10 height=10 fill='url(#p)' /></pattern><rect width=40 height=40 fill='url(#p)' />"
          "<mask id=m><rect width=40 height=40 fill=white mask='url(#m)' /></mask><rect width=40 height=40 mask='url(#m)' /><clipPath id=c clip-path='url(#c)'><rect width=5 height=5 /></clipPath><rect width=9 height=9 clip-path='url(#c)' />"
          "<marker id=k markerWidth=4 markerHeight=4><path d='M0 0L3 3' stroke=red marker-end='url(#k)' /></marker><path d='M0 0L9 9' marker-end='url(#k)' /><g id=u><use href='#u' /></g>"
          "<linearGradient id=g href='#h' /><linearGradient id=h href='#g' /><rect width=4 height=4 fill='url(#g)' /><filter id=f><feImage href='#z' /></filter><rect id=z width=9 height=9 filter='url(#f)' />", [](auto at) { (void)at(1, 1); });

  // elements of the page: filters, clips and masks from a drawing
  const auto page_with = [&](const char* defs, const char* style, auto&& check) {
    FakeEnvironment env(a);
    Page page(a, env, "http://example.com/", media, true);
    page.load(("<!doctype html><style>body{margin:0}#t{position:absolute;left:10px;top:10px;width:40px;height:40px;background:#f00;" + std::string(style) + "}</style><svg width=0 height=0 style='position:absolute'>" + defs +
               "</svg><div id=t></div>").c_str());
    PaintedPage painted(a, page, 70, 70);
    CHECK(painted.ok);
    check([&](int32_t x, int32_t y) { return painted.at(x, y); });
  };
  page_with("<filter id=f x=0 y=0 width=2 height=2><feOffset dx=15 dy=5 /></filter>", "filter:url(#f)", [](auto at) { CHECK(at(12, 30) == kWhitePixel && at(60, 30) == kRedPixel && at(30, 12) == kWhitePixel && at(30, 52) == kRedPixel); });
  page_with("<filter id=f x=0 y=0 width=2 height=2><feOffset dx=15 /></filter>", "filter:invert(1) url(#f)", [](auto at) { CHECK(near_pixel(at(60, 30), 0xFF00FFFFu, 2) && at(12, 30) == kWhitePixel); });
  page_with("", "filter:url(#none)", [](auto at) { CHECK(at(30, 30) == kRedPixel); });
  page_with("<filter id=f />", "filter:url(#f)", [](auto at) { CHECK(at(30, 30) == kWhitePixel); });
  page_with("<rect id=r x=10 y=10 width=10 height=10 fill=blue /><filter id=f x=0 y=0 width=1 height=1><feImage href='#r' result=i /><feMerge><feMergeNode in=SourceGraphic /><feMergeNode in=i /></feMerge></filter>", "filter:url(#f)",
            [](auto at) { CHECK(at(12, 12) == kRedPixel && at(25, 25) == kBluePixel && at(35, 35) == kRedPixel); });
  page_with("<clipPath id=c><rect width=20 height=40 /></clipPath>", "clip-path:url(#c)", [](auto at) { CHECK(at(15, 30) == kRedPixel && at(40, 30) == kWhitePixel); });
  page_with("", "clip-path:path('M0 0H20V40H0Z')", [](auto at) { CHECK(at(15, 30) == kRedPixel && at(40, 30) == kWhitePixel); });
  page_with("<mask id=m maskContentUnits=objectBoundingBox><rect width=.5 height=1 fill=white /></mask>", "mask:url(#m)", [](auto at) { CHECK(at(15, 30) == kRedPixel && at(40, 30) == kWhitePixel); });

  // markup that is cut off or damaged: something is drawn, or nothing; it never goes wrong
  const std::string whole = "<svg width=40 height=40 viewBox='0 0 40 40'><defs><clipPath id=c clipPathUnits=objectBoundingBox><circle cx=.5 cy=.5 r=.5 /></clipPath><mask id=m><rect width=40 height=40 fill='url(#g)' /></mask>"
      "<linearGradient id=g gradientTransform='rotate(45) scale(2)' spreadMethod=reflect x2=.3><stop stop-color=red /><stop offset=1 stop-color=yellow /></linearGradient><pattern id=p width=9 height=9 patternUnits=userSpaceOnUse viewBox='0 0 3 3'>"
      "<path d='M0 0L3 3' stroke=red /></pattern><marker id=k viewBox='0 0 9 9' markerWidth=4 markerHeight=4 orient=auto-start-reverse><path d='M0 0L9 5L0 9z' /></marker>"
      "<filter id=f><feConvolveMatrix order=3 kernelMatrix='1 1 1 1 1 1 1 1 1' kernelUnitLength='2 1' /></filter></defs><g clip-path='url(#c)' mask='url(#m)'><rect width=40 height=40 fill='url(#p)' filter='url(#f)' /></g>"
      "<path id=w d='M2 20C9 0 20 40 38 9A5 6 30 0 1 30 30' marker-mid='url(#k)' marker-end='url(#k)' stroke=black /><text font-size=8><textPath href='#w' startOffset='10%'>abc <tspan dy=2>de</tspan></textPath></text>"
      "<svg x=5 y=5 width=9 height=9 viewBox='0 0 4 4' preserveAspectRatio='xMinYMax slice'><circle r=3 style='clip-path:polygon(0 0,100% 0,50% 100%)' /></svg></svg>";
  const auto draw_it = [&](const std::string& markup) {
    FakeEnvironment env(a);
    Page page(a, env, "http://example.com/", media, true);
    page.load(("<html><body>" + markup).c_str());
    HtmlDocument doc(a);
    page.render(&doc);
  };
  for (size_t n = 0; n <= whole.size(); n += 7) draw_it(whole.substr(0, n));
  uint32_t seed = 1;
  for (int i = 0; i < 400; ++i) {
    std::string hurt = whole;
    for (int k = 0; k < 3; ++k) {
      seed = seed * 1103515245u + 12345u;
      hurt[(seed >> 8) % hurt.size()] ^= static_cast<char>(1 << ((seed >> 4) % 7));
    }
    for (char& c : hurt)
      if (c == 0) c = ' ';
    draw_it(hurt);
  }
  CHECK(a.live == 0);
}

static std::string value_of(Page& page, const char* id) {
  String v(page.document().allocator());
  dom::get_value(page.document().element_by_id(id), &v);
  return std::string(v.data(), v.size());
}

// Date and time fields: their values as text, numbers and dates, what min, max and step do, and what is sent while something unfinished is typed.
static void test_date_values() {
  TestAllocator a;
  const auto js = [&](const char* body, const char* script, const char* want) {
    MediaEnvironment media;
    FakeEnvironment env(a);
    Page page(a, env, "http://example.com/", media, true);
    page.load(("<!doctype html><body>" + std::string(body) + "<p id=out></p><script>const $ = id => document.getElementById(id); const said = []; const say = (...v) => said.push(v.join(' '));" + script + "; $('out').textContent = said.join('|')</script>").c_str());
    HtmlDocument doc(a);
    page.render(&doc);
    String text(a);
    dom::text_content(page.document().element_by_id("out"), &text);
    const std::string got(text.data(), text.size());
    if (got != want) printf("got  %s\nwant %s\n", got.c_str(), want);
    return got == want;
  };
  CHECK(js("<input id=d type=date value=2024-02-29><input id=m type=month value=2024-02><input id=w type=week value=2020-W53><input id=t type=time value=13:05:07.25><input id=l type=datetime-local value='2024-02-29 13:05:00'>",
           "for (const i of ['d', 'm', 'w', 't', 'l']) say($(i).value, $(i).valueAsNumber, $(i).valueAsDate && $(i).valueAsDate.toISOString())",
           "2024-02-29 1709164800000 2024-02-29T00:00:00.000Z|2024-02 649 2024-02-01T00:00:00.000Z|2020-W53 1609113600000 2020-12-28T00:00:00.000Z|13:05:07.25 47107250 1970-01-01T13:05:07.250Z|2024-02-29T13:05 1709211900000 "));
  CHECK(js("<form id=f><input name=a value=1><input name=b value='x y'><input name=d type=date value=2024-02-30></form>",
           "const d = new FormData(f); say([...d].join(';'), JSON.stringify(Object.fromEntries(d)), new URLSearchParams(d).toString(), d.keys().next().value, [...d.values()].length, d[Symbol.iterator] === d.entries)",
           "a,1;b,x y;d, {\"a\":\"1\",\"b\":\"x y\",\"d\":\"\"} a=1&b=x+y&d= a 3 true"));
  // what is not a date is no value: the 29th of February, a 54th week, a 53rd in a year without one, the year 0
  CHECK(js("<input id=d type=date value=2023-02-29><input id=m type=month value=2024-13><input id=w type=week value=2021-W53><input id=t type=time value=24:00><input id=l type=datetime-local value=2024-02-29><input id=y type=date value=0000-01-01>",
           "for (const i of ['d', 'm', 'w', 't', 'l', 'y']) say('[' + $(i).value + ']', $(i).valueAsNumber); $('d').value = '2023-02-28'; $('d').value = 'x'; say($('d').value === '')", "[] NaN|[] NaN|[] NaN|[] NaN|[] NaN|[] NaN|true"));
  CHECK(js("<input id=d type=date><input id=m type=month><input id=w type=week><input id=t type=time><input id=l type=datetime-local><input id=x>",
           "const at = new Date(Date.UTC(2021, 0, 3, 4, 5, 6)); for (const i of ['d', 'm', 'w', 't']) { $(i).valueAsDate = at; say($(i).value) } $('l').valueAsNumber = at.getTime(); say($('l').value); $('d').valueAsDate = null; say('[' + $('d').value + ']');"
           "for (const i of ['l', 'x']) try { $(i).valueAsDate = at; say('no') } catch (e) { say(e.name) } try { $('x').valueAsNumber = 1 } catch (e) { say(e.name) }",
           "2021-01-03|2021-01|2020-W53|04:05:06|2021-01-03T04:05:06|[]|InvalidStateError|InvalidStateError|InvalidStateError"));
  // steps: over the ends of months and years, by the step, on to the first value that fits, not past min and max
  CHECK(js("<input id=d type=date value=2024-02-28><input id=m type=month value=2024-12><input id=w type=week value=2020-W53><input id=t type=time value=23:59><input id=l type=datetime-local value=2024-12-31T23:59>",
           "for (const i of ['d', 'm', 'w', 't', 'l']) { $(i).stepUp(); const up = $(i).value; $(i).stepDown(2); say(up, $(i).value) }",
           "2024-02-29 2024-02-27|2025-01 2024-11|2021-W01 2020-W52|00:00 23:58|2025-01-01T00:00 2024-12-31T23:58"));
  CHECK(js("<input id=d type=date min=2024-01-01 max=2024-01-20 step=7 value=2024-01-03><input id=t type=time step=900 value=10:00><input id=s type=time step=1 value=10:00>",
           "$('d').stepUp(); say($('d').value); $('d').stepUp(9); say($('d').value); $('d').stepDown(9); say($('d').value); $('t').stepUp(); say($('t').value); $('s').stepUp(); say($('s').value)",
           "2024-01-08|2024-01-15|2024-01-01|10:15|10:00:01"));
  CHECK(js("<input id=d type=date min=2024-01-01 max=2024-01-20 step=7><input id=t type=time min=22:00 max=06:00>",
           "const v = (i, x) => { $(i).value = x; const y = $(i).validity; say(y.valid, y.rangeUnderflow, y.rangeOverflow, y.stepMismatch) }; v('d', '2024-01-08'); v('d', '2024-01-09'); v('d', '2023-12-31'); v('d', '2024-01-22'); v('t', '23:00'); v('t', '05:00'); v('t', '12:00')",
           "true false false false|false false false true|false true false true|false false true false|true false false false|true false false false|false true true false"));
  CHECK(js("<input id=d type=date readonly><input id=e type=date disabled><input id=f type=date>", "for (const i of ['d', 'e', 'f']) try { $(i).showPicker(); say('opened') } catch (e) { say(e.name) }", "InvalidStateError|InvalidStateError|NotAllowedError"));
  CHECK(a.live == 0);
}

// The calendar and clock of those fields: opened with the keys and the pointer, what keys and clicks do, what may not be chosen, and the events of the page.
static void test_date_picker() {
  TestAllocator a;
  MediaEnvironment media;
  media.width = 600;
  media.height = 500;
  using Key = Page::FormKey;
  struct Field {
    Field(TestAllocator& allocator, MediaEnvironment& media, const std::string& markup) : a(allocator), env(a), page(a, env, "http://example.com/", media, true) {
      env.clock = 1709251200000u;   // (2024-03-01, a Friday, at 00:00)
      page.load(("<!doctype html><style>body{margin:0}</style>" + markup + "<p id=log></p><script>for (const e of ['input', 'change']) document.addEventListener(e, x => log.textContent += e[0] + '(' + x.target.value + ')')</script>").c_str());
      draw();
    }
    void draw() {
      font::FontSet fonts(a);
      fonts.add_bundled_fonts();
      PagePicture picture(a);
      CHECK(page.render_picture(&picture, fonts));
      ops = picture.list.count();
    }
    void key(Key k, int times = 1, uint8_t modifiers = 0, char c = 0) {
      for (int i = 0; i < times; ++i) page.key(k, c, modifiers);
    }
    std::string value() { return value_of(page, "f"); }
    std::string log() {
      String text(a);
      dom::text_content(page.document().element_by_id("log"), &text);
      return std::string(text.data(), text.size());
    }
    TestAllocator& a;
    FakeEnvironment env;
    Page page;
    uint64_t ops = 0;
  };
  {   // the clock sets the time with each step; leaving it says nothing more
    Field f(a, media, "<input id=f type=time value=10:30><input>");
    f.key(Key::Tab), f.key(Key::F4), f.key(Key::Down), f.key(Key::Enter), f.key(Key::Tab);
    CHECK(f.value() == "11:30" && f.log() == "i(11:30)c(11:30)");
  }
  {   // the same keys open and close a list
    Field f(a, media, "<select id=f><option>one<option>two<option>three</select>");
    f.key(Key::Tab), f.draw();
    const uint64_t closed = f.ops;
    for (const uint8_t alt : {uint8_t{0}, uint8_t{4}}) {
      f.key(alt ? Key::Down : Key::F4, 1, alt), f.draw();
      CHECK(f.ops > closed && f.value() == "one");
      f.key(alt ? Key::Up : Key::F4, 1, alt), f.draw();
      CHECK(f.ops == closed && f.value() == "one");
    }
    f.key(Key::Down);
    CHECK(f.value() == "two");
  }
  {   // the keys: Space opens it at today, arrows move, Enter takes the day and closes it
    Field f(a, media, "<input id=f type=date>");
    f.key(Key::Tab);
    const uint64_t closed = f.ops;
    f.key(Key::Character, 1, 0, ' ');
    f.draw();
    CHECK(f.ops > closed + 60);
    f.key(Key::Right), f.key(Key::Down);
    CHECK(f.value().empty());
    f.key(Key::Enter);
    f.draw();
    CHECK(f.value() == "2024-03-09" && f.ops < closed + 20 && f.log() == "i(2024-03-09)c(2024-03-09)");
    f.key(Key::Down, 1, 4);                          // Alt+Down; a month back, a year on, the ends of the week
    f.key(Key::PageUp), f.key(Key::PageDown, 1, 1), f.key(Key::Home);
    f.key(Key::Enter);
    CHECK(f.value() == "2025-02-09");
    f.key(Key::F4), f.key(Key::End), f.key(Key::Escape);   // (Escape leaves it as it was; the focus stays)
    CHECK(f.value() == "2025-02-09" && f.page.has_focus());
    f.key(Key::F4), f.key(Key::Tab, 2), f.key(Key::Enter);  // Tab: Clear, Today
    CHECK(f.value() == "2024-03-01");
    f.key(Key::F4), f.key(Key::Tab), f.key(Key::Enter);
    CHECK(f.value().empty());
  }
  {   // the months of the year from the title; typing works as it did
    Field f(a, media, "<input id=f type=date value=2024-03-31>");
    f.key(Key::Tab), f.key(Key::F4);
    f.key(Key::Tab, 2, 1), f.key(Key::Enter);        // (back to the title)
    f.key(Key::Left), f.key(Key::Enter), f.key(Key::Enter);
    CHECK(f.value() == "2024-02-29");
    f.key(Key::Character, 1, 2, 'a');
    type_text(f.page, "2023-1");
    CHECK(f.value() == "2023-01-29");
    f.key(Key::Backspace);
    CHECK(f.value() == "2023-mm-29" && f.log().ends_with("i()c()"));   // (a script gets no value while it is not one)
  }
  {   // min, max and step
    Field f(a, media, "<input id=f type=date value=2024-03-10 min=2024-03-04 max=2024-03-20 step=2>");
    f.key(Key::Tab), f.key(Key::F4), f.key(Key::Right, 1), f.key(Key::Enter);
    CHECK(f.value() == "2024-03-10");                // (the 11th does not fit the step)
    f.key(Key::Right), f.key(Key::Enter);
    CHECK(f.value() == "2024-03-12");
    f.key(Key::F4), f.key(Key::Down, 2), f.key(Key::Enter);
    CHECK(f.value() == "2024-03-12");                // (the 26th is past max)
    f.key(Key::F4);
  }
  {   // a week, a month
    Field f(a, media, "<input id=f type=week>");
    f.key(Key::Tab), f.key(Key::F4), f.key(Key::Down), f.key(Key::Enter);
    CHECK(f.value() == "2024-W10");
    Field g(a, media, "<input id=f type=month>");
    g.key(Key::Tab), g.key(Key::F4), g.key(Key::Down), g.key(Key::Left), g.key(Key::Enter);
    CHECK(g.value() == "2024-05");
  }
  {   // a time: each change counts at once; digits; the columns; Escape takes it back
    Field f(a, media, "<input id=f type=time value=10:30>");
    f.key(Key::Tab), f.key(Key::F4), f.key(Key::Down);
    CHECK(f.value() == "11:30");
    f.key(Key::Right), f.key(Key::Character, 1, 0, '4'), f.key(Key::Character, 1, 0, '5');
    CHECK(f.value() == "11:45");
    f.key(Key::Escape);
    CHECK(f.value() == "10:30" && f.log().find("c(10:30)") != std::string::npos);
    Field g(a, media, "<input id=f type=time value=10:30 step=900 min=09:00 max=11:00>");
    g.key(Key::Tab), g.key(Key::F4), g.key(Key::Right), g.key(Key::Down);
    CHECK(g.value() == "10:45");
    g.key(Key::Left), g.key(Key::Down);
    CHECK(g.value() == "11:00");                     // (nothing later in that hour is allowed)
    g.key(Key::Down);
    CHECK(g.value() == "09:00");
  }
  {   // a day and a time
    Field f(a, media, "<input id=f type=datetime-local value=2024-03-10T10:30>");
    f.key(Key::Tab), f.key(Key::F4), f.key(Key::Right), f.key(Key::Enter);
    CHECK(f.value() == "2024-03-11T10:30");
    f.key(Key::Tab), f.key(Key::Up), f.key(Key::Enter);
    CHECK(f.value() == "2024-03-11T09:30");
    const uint64_t shut = (f.draw(), f.ops);
    f.key(Key::F4), f.draw();
    CHECK(f.ops > shut + 80);
  }
  {   // the pointer: the button at the end of the field, a day, beside the panel, a disabled field; scripts do not hear of clicks in the panel
    Field f(a, media, "<input id=f type=date value=2024-03-10 style='display:block;box-sizing:border-box;width:200px;height:30px;margin:0' onclick=\"log.textContent += 'click '\"><input id=g type=date value=2024-03-10 readonly style='display:block;margin:250px 0 0;width:200px'>");
    const uint32_t field = serial_of(f.page, "f");
    const uint64_t closed = f.ops;
    f.page.click(field, 20, 15), f.draw();
    CHECK(f.ops <= closed + 30);
    f.page.click(field, 190, 15), f.draw();
    CHECK(f.ops > closed + 60 && f.log() == "click click ");
    // the panel is below the field; find the 20th by trying every place (the first that closes it and changes the value)
    f.page.click(field, 100, 36), f.draw();          // (the title: the months of the year)
    f.page.click(field, 100, 36), f.draw();
    bool found = false;
    for (int32_t y = 80; y < 230 && !found; y += 10) {   // (down the column of Wednesdays)
      if (f.ops <= closed + 30) {
        dom::set_value(f.page.document().element_by_id("f"), "2024-03-10");
        f.page.click(field, 190, 15), f.draw();
      }
      f.page.click(field, 114, y), f.draw();
      found = f.value() == "2024-03-20";
    }
    CHECK(found && f.log().find("click click click click") == std::string::npos);
    f.page.click(field, 190, 15), f.draw();
    f.page.click(serial_of(f.page, "log"), 300, 400), f.draw();
    CHECK(f.ops <= closed + 30);                      // (it closes when something else is clicked)
    f.page.click(serial_of(f.page, "g"), 195, 290), f.draw();
    CHECK(f.ops <= closed + 30);
  }
  {   // an unscripted page has them too
    FakeEnvironment env(a);
    Page page(a, env, "http://example.com/", media, false);
    page.load("<input id=f type=month value=2024-03>");
    for (const Key k : {Key::Tab, Key::F4, Key::Right, Key::Enter}) page.key(k, 0, 0);
    CHECK(value_of(page, "f") == "2024-04");
  }
  CHECK(a.live == 0);
}

// The handle in the corner of a text area, and the same for other boxes with `resize`.
static void test_resize_handle() {
  TestAllocator a;
  MediaEnvironment media;
  {
    FakeEnvironment env(a);
    Page page(a, env, "http://example.com/", media, true);
    page.load("<!doctype html><style>body{margin:0}textarea,div{display:block;margin:0;box-sizing:border-box;width:100px;height:60px}div{overflow:auto;resize:vertical}</style><textarea id=t></textarea><div id=d>x</div><textarea id=n style='resize:none'></textarea>"
              "<textarea id=c style='box-sizing:content-box;padding:4px;border:1px solid'></textarea>");
    PaintedPage first(a, page, 120, 200);
    bool ink = false;
    for (int32_t k = 1; k < 14; ++k) ink = ink || (first.at(98 - k, 46 + k - 1) & 255) < 160 || (first.at(99 - k, 58) & 255) < 250;
    CHECK(ink);
    using Kind = Page::PointerInput::Kind;
    const auto send = [&](Kind kind, const char* id, int32_t x, int32_t y, uint8_t buttons) {
      Page::PointerInput p;
      p.kind = kind;
      p.node = serial_of(page, id);
      p.x = x, p.y = y, p.buttons = buttons;
      return page.pointer(p);
    };
    const auto style = [&](const char* id) {
      StringView v;
      dom::get_attribute(page.document().element_by_id(id), "style", &v);
      return std::string(v.data(), v.size());
    };
    const auto drag = [&](const char* id, int32_t x, int32_t y, int32_t dx, int32_t dy) {
      const bool took = !send(Kind::Down, id, x, y, 1);
      send(Kind::Move, id, x + dx, y + dy, 1);
      send(Kind::Up, id, x + dx, y + dy, 0);
      HtmlDocument doc(a);
      PaintedPage again(a, page, 10, 10);
      return took;
    };
    CHECK(!drag("t", 50, 30, 10, 10) && style("t").empty());            // (not at the corner)
    CHECK(drag("d", 94, 114, 30, 20) && style("d") == "height: 80px;");
    CHECK(!drag("n", 95, 195, 30, 20) && style("n") == "resize:none");
    CHECK(drag("c", 105, 265, 10, 10) && style("c").find("width: 110px; height: 70px") != std::string::npos);
    CHECK(drag("t", 94, 54, 50, 20) && style("t") == "width: 150px; height: 80px;");
    CHECK(drag("t", 144, 74, -500, -500));
    CHECK(style("t") == "width: 21px; height: 21px;");                 // (the handle stays)
    page.click(serial_of(page, "t"), 5, 5);
    const std::string before = style("t");
    page.key(Page::FormKey::Right, 0, 5);                              // Alt+Shift+Right
    CHECK(style("t") != before);
  }
  CHECK(a.live == 0);
}

// The picture of <input type=image>, and the place of the click that it sends.
static void test_image_button() {
  TestAllocator a;
  MediaEnvironment media;
  FakeEnvironment env(a);
  env.blobs["http://example.com/go.svg"] = "<svg xmlns='http://www.w3.org/2000/svg' width='30' height='20'><rect width='30' height='20' fill='#0000ff'/></svg>";
  Page page(a, env, "http://example.com/", media, true);
  page.load("<!doctype html><style>body{margin:0}input{display:block}</style><form id=f><input type=image id=i name=p src=go.svg><input type=image id=n alt=Other src=none.svg><input type=image id=w src=go.svg width=60></form><p id=out></p>"
            "<script>f.addEventListener('submit', e => { e.preventDefault(); out.textContent = [...new FormData(f, e.submitter)].join(' ') }); out.textContent = i.width + ' '</script>");
  { PaintedPage first(a, page, 80, 120); }
  PaintedPage painted(a, page, 80, 120);
  CHECK(painted.at(5, 5) == kBluePixel && painted.at(28, 18) == kBluePixel && painted.at(40, 5) == kWhitePixel);
  CHECK(page_text(page, 60).find("Other") != std::string::npos);
  page.click(serial_of(page, "i"), 12, 7);
  CHECK(page_text(page, 60).find("p.x,12 p.y,7") != std::string::npos);
}

static void test_input_more() {
  TestAllocator a;
  MediaEnvironment media;
  {   // the caret and the selection
    FakeEnvironment env(a);
    Page page(a, env, "http://example.com/", media, true);
    page.load("<html><body><form><input id=t><textarea id=a rows=3 cols=10></textarea><input id=n type=number></form></body></html>");
    page.click(serial_of(page, "t"), 0, 0);
    type_text(page, "hello");
    page.key(Page::FormKey::Left, 0, 0);
    page.key(Page::FormKey::Left, 0, 0);
    type_text(page, "X");
    CHECK(value_of(page, "t") == "helXlo");
    CHECK(page_text(page, 60).find("[helX|lo") != std::string::npos);
    page.key(Page::FormKey::Home, 0, 0);
    page.key(Page::FormKey::Delete, 0, 0);
    CHECK(value_of(page, "t") == "elXlo");
    page.key(Page::FormKey::End, 0, 0);
    page.key(Page::FormKey::Backspace, 0, 0);
    CHECK(value_of(page, "t") == "elXl");
    page.key(Page::FormKey::Left, 0, 1);
    page.key(Page::FormKey::Left, 0, 1);
    uint32_t s, e, c;
    dom::get_selection(page.document().element_by_id("t"), &s, &e, &c);
    CHECK(s == 1 + 1 && e == 4 && c == 2);   // (shift + arrows: "Xl" is selected)
    CHECK(page_text(page, 60).find("[el") != std::string::npos);
    type_text(page, "Q");   // (typing replaces the selection)
    CHECK(value_of(page, "t") == "elQ");
    page.key(Page::FormKey::Character, 'a', 2);   // Ctrl+A
    dom::get_selection(page.document().element_by_id("t"), &s, &e, &c);
    CHECK(s == 0 && e == 3);
    page.key(Page::FormKey::Character, 'c', 2);
    CHECK(env.clip == "elQ");
    page.key(Page::FormKey::Character, 'x', 2);
    CHECK(value_of(page, "t").empty() && env.clip == "elQ");
    env.clip = "one\ntwo";
    page.key(Page::FormKey::Character, 'v', 2);
    CHECK(value_of(page, "t") == "one two");
    // a textarea: lines, the caret moves up and down
    page.click(serial_of(page, "a"), 0, 0);
    page.key(Page::FormKey::Character, 'v', 2);
    CHECK(value_of(page, "a") == "one\ntwo");
    page.key(Page::FormKey::Up, 0, 0);
    type_text(page, "!");
    CHECK(value_of(page, "a") == "one!\ntwo");
    page.key(Page::FormKey::Down, 0, 0);
    type_text(page, "?");
    CHECK(value_of(page, "a") == "one!\ntwo?");
    // a number field takes only what a number is made of
    page.click(serial_of(page, "n"), 0, 0);
    type_text(page, "1a2.5");
    CHECK(value_of(page, "n") == "12.5");
  }
  {   // scripts: selection, indeterminate, color, files
    FakeEnvironment env(a);
    Page page(a, env, "http://example.com/", media, true);
    page.load("<html><body><form id=f><input id=t value=abcdef><input id=c type=checkbox><input id=col type=color value=#000000><input id=file type=file name=up></form><script>"
              "var t = document.getElementById('t'), r = [];"
              "t.setSelectionRange(1, 3); r.push(t.selectionStart, t.selectionEnd); t.setRangeText('XY'); r.push(t.value, t.selectionStart);"
              "t.select(); r.push(t.selectionStart, t.selectionEnd, document.activeElement === t); t.selectionStart = 2; r.push(t.selectionStart, t.selectionEnd);"
              "var c = document.getElementById('c'); c.indeterminate = true; r.push(c.indeterminate);"
              "console.log(r.join(' '))</script></body></html>");
    CHECK(page_log(page) == "1 3 aXYdef 3 0 6 true 2 6 true");
    CHECK(page_text(page, 60).find("[-]") != std::string::npos);
    page.click(serial_of(page, "c"), 0, 0);
    CHECK(dom::is_checked(page.document().element_by_id("c")) && !(page.document().element_by_id("c")->form_state & dom::kFormIndeterminate));
    page.click(serial_of(page, "col"), 0, 0);   // (the panel opens)
    CHECK(value_of(page, "col") == "#000000");
    page.key(Page::FormKey::End, 0, 0);
    CHECK(value_of(page, "col") == "#5c3d1f");
    page.key(Page::FormKey::Escape, 0, 0);
    CHECK(value_of(page, "col") == "#000000");
    // a file input
    page.click(serial_of(page, "file"), 0, 0);
    CHECK(env.picks.size() == 1 && env.picks[0] == serial_of(page, "file"));
    CHECK(page_text(page, 60).find("No file chosen") != std::string::npos);
    const char bytes[] = "hello\0file";
    page.file_chosen(env.picks[0], "note.txt", "text/plain", ConstByteView(reinterpret_cast<const uint8_t*>(bytes), 10));
    CHECK(page_text(page, 60).find("note.txt") != std::string::npos && value_of(page, "file") == "C:\\fakepath\\note.txt");
    dom::Node* form = page.document().element_by_id("f");
    List<dom::Entry> entries(a);
    CHECK(dom::form_entries(form, nullptr, &entries) && entries.count() >= 1);
    bool found = false;
    for (uint64_t i = 0; i < entries.count(); ++i)
      if (entries[i].file && entries[i].name.view().equals("up") && entries[i].filename.view().equals("note.txt") && entries[i].value.size() == 10 && entries[i].content_type.view().equals("text/plain")) found = true;
    CHECK(found);
    String body(a);
    CHECK(dom::encode_multipart(entries, "BOUND", &body) && body.view().contains("filename=\"note.txt\"\r\nContent-Type: text/plain\r\n\r\nhello"));
    CHECK(dom::encode_urlencoded(entries, &body) && body.view().contains("up=note.txt"));
  }
  {   // dates and times
    FakeEnvironment env(a);
    Page page(a, env, "http://example.com/", media, true);
    page.load("<html><body><form id=f action=/d><input id=d type=date value=2024-02-28 max=2024-03-01><input id=m type=month value=2024-12><input id=w type=week value=2024-W52>"
              "<input id=t type=time value=23:59><input id=l type=datetime-local value=2024-12-31T23:59><button id=b>go</button></form></body></html>");
    page.click(serial_of(page, "d"), 0, 0);
    page.key(Page::FormKey::End, 0, 0);
    page.key(Page::FormKey::Up, 0, 0);
    CHECK(value_of(page, "d") == "2024-02-29");
    page.key(Page::FormKey::Up, 0, 0);
    CHECK(value_of(page, "d") == "2024-02-30" && page.document().element_by_id("d")->form_state & dom::kFormEdited);   // (no such day: no value, but what was typed stays)
    page.key(Page::FormKey::Left, 0, 0);
    type_text(page, "3/2");
    page.click(serial_of(page, "b"), 0, 0);
    CHECK(env.navigations.empty() && page_text(page, 80).find("less than or equal to 2024-03-01") != std::string::npos);
    page.click(serial_of(page, "m"), 0, 0);
    page.key(Page::FormKey::Up, 0, 0);
    page.key(Page::FormKey::Right, 0, 0);
    page.key(Page::FormKey::Up, 0, 0);
    CHECK(value_of(page, "m") == "2025-01");
    page.click(serial_of(page, "w"), 0, 0);
    page.key(Page::FormKey::End, 0, 0);
    page.key(Page::FormKey::Down, 0, 0);
    CHECK(value_of(page, "w") == "2024-W51");
    page.click(serial_of(page, "t"), 0, 0);
    page.key(Page::FormKey::Up, 0, 0);
    CHECK(value_of(page, "t") == "00:59");
    page.click(serial_of(page, "l"), 0, 0);
    type_text(page, "202512310705");
    CHECK(value_of(page, "l") == "2025-12-31T07:05");
    // typing something that is not a date
    page.click(serial_of(page, "d"), 0, 0);
    for (int i = 0; i < 10; ++i) page.key(Page::FormKey::Backspace, 0, 0);
    type_text(page, "tomorrow");
    page.click(serial_of(page, "b"), 0, 0);
    CHECK(env.navigations.empty() && page.document().element_by_id("d")->form_state & dom::kFormFocused);
  }
  {   // a datalist offers values as the user types; a click takes one
    FakeEnvironment env(a);
    Page page(a, env, "http://example.com/", media, true);
    page.load("<html><body><input id=f list=fruit><datalist id=fruit><option value=apple><option value=apricot label=Sweet><option value=banana></datalist><script>"
              "console.log(document.getElementById('f').list.id)</script></body></html>");
    CHECK(page_log(page) == "fruit");
    page.click(serial_of(page, "f"), 0, 0);
    type_text(page, "ap");
    std::string text = page_text(page, 60);
    CHECK(text.find("apple") != std::string::npos && text.find("apricot - Sweet") != std::string::npos && text.find("banana") == std::string::npos);
    page.click(node_of_text(page, "apricot"), 0, 0);
    CHECK(value_of(page, "f") == "apricot" && page_text(page, 60).find("apple") == std::string::npos);
  }
  CHECK(a.live == 0);
}

static void test_table_wrap() {
  TestAllocator a;
  FakeEnvironment env(a);
  MediaEnvironment media;
  media.width = 16 * 8;
  media.height = 400;
  Page page(a, env, "http://example.com/", media, true);
  page.load("<html><body><table><tr><td>one two three four</td><td>x</td></tr></table></body></html>");
  CHECK(page_text(page, 16) == "one two three  x\nfour");
}

static void test_forms() {
  TestAllocator a;
  const char* kForm =
      "<html><body><form id=f action=/search method=get>"
      "<input id=q name=q size=10 placeholder=Search maxlength=12>"
      "<input id=c type=checkbox name=c value=yes> <input id=r1 type=radio name=r value=a checked> <input id=r2 type=radio name=r value=b>"
      "<select id=s name=s><option value=1>One<option value=2 selected>Two<option value=3>Three</select>"
      "<textarea id=t name=t rows=2 cols=8>hello</textarea>"
      "<input id=go type=submit name=go value=Go><input type=reset id=rs value=Clear><input type=hidden name=h value=secret>"
      "</form></body></html>";
  {   // looks
    FakeEnvironment env(a);
    MediaEnvironment media;
    Page page(a, env, "http://example.com/dir/page.html", media, true);
    page.load(kForm);
    const std::string text = page_text(page, 60);
    CHECK(text.find("[Search    ]") != std::string::npos);
    CHECK(text.find("[ ]") != std::string::npos && text.find("(*)") != std::string::npos && text.find("( )") != std::string::npos);
    CHECK(text.find("[Two v]") == std::string::npos && text.find("[Two   v]") != std::string::npos);
    CHECK(text.find("[hello   ]") != std::string::npos);
    CHECK(text.find("[ Go ]") != std::string::npos && text.find("[ Clear ]") != std::string::npos);
    CHECK(text.find("secret") == std::string::npos);
  }
  {   // clicks and typing; the form is sent with GET
    FakeEnvironment env(a);
    MediaEnvironment media;
    Page page(a, env, "http://example.com/dir/page.html", media, true);
    page.load(std::string(kForm).replace(std::string(kForm).find("</form>"), 7, "</form><script>var log = []; ['input','change','focus','blur','submit'].forEach(function(t){ document.getElementById('f').addEventListener(t, function(e){ log.push(t + ':' + e.target.id) }, true) }); document.getElementById('f').addEventListener('submit', function(e){ console.log(log.join(',')) });</script>").c_str());
    CHECK(!page.has_focus());
    page.click(serial_of(page, "q"), 0, 0);
    CHECK(page.has_focus());
    type_text(page, "hi there and more");   // (maxlength 12)
    page.key(Page::FormKey::Backspace, 0, 0);
    dom::Node* q = page.document().element_by_id("q");
    String v(a);
    dom::get_value(q, &v);
    CHECK(v.view().equals("hi there an"));
    CHECK(page_text(page, 60).find("[ there an|]") != std::string::npos);
    page.click(serial_of(page, "c"), 0, 0);   // check the box (the field loses the focus: change)
    CHECK(dom::is_checked(page.document().element_by_id("c")));
    page.click(serial_of(page, "r2"), 0, 0);
    CHECK(!dom::is_checked(page.document().element_by_id("r1")) && dom::is_checked(page.document().element_by_id("r2")));
    // the list opens, an option is chosen
    page.click(serial_of(page, "s"), 0, 0);
    std::string open = page_text(page, 60);
    CHECK(open.find("( ) One") != std::string::npos && open.find("(*) Two") != std::string::npos && open.find("( ) Three") != std::string::npos);
    dom::Node* s = page.document().element_by_id("s");
    List<dom::Node*> options(a);
    dom::select_options(s, &options);
    page.click(options[2]->serial, 0, 0);
    CHECK(dom::selected_index(s) == 2);
    CHECK(page_text(page, 60).find("( ) One") == std::string::npos);   // (closed again)
    page.click(serial_of(page, "t"), 0, 0);
    page.key(Page::FormKey::Enter, 0, 0);
    type_text(page, "x y");
    page.click(serial_of(page, "go"), 0, 0);
    CHECK(env.navigations.size() == 1);
    CHECK(env.navigations.size() == 1 && env.navigations[0] == "http://example.com/search?q=hi+there+an&c=yes&r=b&s=3&t=hello%0D%0Ax+y&go=Go&h=secret");
    const std::string log = page_log(page);
    CHECK(log.find("input:q") != std::string::npos && log.find("change:c") != std::string::npos && log.find("change:r2") != std::string::npos &&
          log.find("change:s") != std::string::npos && log.find("submit:f") != std::string::npos);
    // reset goes back to the markup
    page.click(serial_of(page, "rs"), 0, 0);
    dom::get_value(q, &v);
    CHECK(v.empty() && !dom::is_checked(page.document().element_by_id("c")) && dom::is_checked(page.document().element_by_id("r1")) && dom::selected_index(s) == 1);
  }
  {   // Enter in a field sends the form; POST goes to the environment; a script can stop it
    FakeEnvironment env(a);
    MediaEnvironment media;
    Page page(a, env, "http://example.com/", media, true);
    page.load("<html><body><form id=f action=/login method=post><input id=u name=user><input type=password id=p name=pw><button name=b value=1>Go</button></form>"
              "<form id=g action=/stop><input id=x name=x></form><script>document.getElementById('g').addEventListener('submit', function(e) { e.preventDefault(); console.log('stopped') })</script></body></html>");
    page.click(serial_of(page, "u"), 0, 0);
    type_text(page, "bob");
    page.key(Page::FormKey::Tab, 0, 0);
    type_text(page, "s3 cret&");
    CHECK(page_text(page).find("[********|") != std::string::npos);
    page.key(Page::FormKey::Enter, 0, 0);
    CHECK(env.posts.size() == 1 && env.posts[0] == "http://example.com/login [application/x-www-form-urlencoded] user=bob&pw=s3+cret%26&b=1");
    page.click(serial_of(page, "x"), 0, 0);
    page.key(Page::FormKey::Enter, 0, 0);
    CHECK(page_log(page) == "stopped" && env.navigations.empty());
  }
  {   // multipart and plain text
    FakeEnvironment env(a);
    MediaEnvironment media;
    Page page(a, env, "http://example.com/", media, true);
    page.load("<html><body><form id=f method=post enctype=multipart/form-data><input name=a value=1><input name=b value='x\"y'><input type=submit id=s></form>"
              "<form id=g method=post enctype=text/plain><input name=a value=1><input type=submit id=s2></form></body></html>");
    page.click(serial_of(page, "s"), 0, 0);
    CHECK(env.posts.size() == 1 && env.posts[0].find("[multipart/form-data; boundary=----TheoryCraftOSFormBoundary7MA4YWxkTrZu0gW]") != std::string::npos &&
          env.posts[0].find("name=\"a\"\r\n\r\n1\r\n") != std::string::npos && env.posts[0].find("name=\"b\"\r\n\r\nx\"y\r\n") != std::string::npos);
    page.click(serial_of(page, "s2"), 0, 0);
    CHECK(env.posts.size() == 2 && env.posts[1] == "http://example.com/ [text/plain] a=1\r\n");
  }
  {   // constraints
    FakeEnvironment env(a);
    MediaEnvironment media;
    Page page(a, env, "http://example.com/", media, true);
    page.load("<html><body><form id=f action=/ok><input id=e type=email name=e required><input id=n type=number name=n min=1 max=5><input id=z name=z pattern='[A-Z]{2}[0-9]+'>"
              "<button id=b>Send</button></form></body></html>");
    page.click(serial_of(page, "b"), 0, 0);
    CHECK(env.navigations.empty());
    CHECK(page_text(page, 80).find("! Please fill out this field.") != std::string::npos);
    CHECK(page.has_focus());
    type_text(page, "nobody");
    CHECK(page_text(page, 80).find("! ") == std::string::npos);   // (the note goes away when the user types)
    page.click(serial_of(page, "b"), 0, 0);
    CHECK(env.navigations.empty() && page_text(page, 80).find("! Please include an '@' in the email address.") != std::string::npos);
    type_text(page, "@x.org");
    page.click(serial_of(page, "n"), 0, 0);
    type_text(page, "9");
    page.click(serial_of(page, "b"), 0, 0);
    CHECK(env.navigations.empty() && page_text(page, 80).find("less than or equal to 5") != std::string::npos);
    page.key(Page::FormKey::Backspace, 0, 0);
    type_text(page, "3");
    page.click(serial_of(page, "z"), 0, 0);
    type_text(page, "abc");
    page.click(serial_of(page, "b"), 0, 0);
    CHECK(env.navigations.empty() && page_text(page, 80).find("Please match the requested format.") != std::string::npos);
    for (int i = 0; i < 3; ++i) page.key(Page::FormKey::Backspace, 0, 0);
    type_text(page, "AB12");
    page.click(serial_of(page, "b"), 0, 0);
    CHECK(env.navigations.size() == 1 && env.navigations[0] == "http://example.com/ok?e=nobody%40x.org&n=3&z=AB12");
  }
  {   // novalidate and formnovalidate skip the checks
    FakeEnvironment env(a);
    MediaEnvironment media;
    Page page(a, env, "http://example.com/", media, true);
    page.load("<html><body><form id=f novalidate><input name=e required><button id=b>Send</button></form>"
              "<form id=g><input name=e required><button id=c formnovalidate>Send</button></form></body></html>");
    page.click(serial_of(page, "b"), 0, 0);
    page.click(serial_of(page, "c"), 0, 0);
    CHECK(env.navigations.size() == 2);
  }
  {   // scripts: values, the form object, FormData, validity, reset, submit
    FakeEnvironment env(a);
    MediaEnvironment media;
    Page page(a, env, "http://example.com/", media, true);
    page.load("<html><body><form id=f action=/go><input id=i name=inp value=start><input id=c type=checkbox name=chk checked><select id=s name=sel><option>A<option value=b>B</select>"
              "<textarea id=t name=txt>text</textarea><input id=n type=number name=num value=4 step=2><input id=r name=rng type=range min=0 max=10 value=3><button id=bt type=button>x</button></form>"
              "<script>"
              "var f = document.getElementById('f'), i = f.inp, r = [];"
              "r.push(f.elements.length, f.elements.inp === i, f.length, i.form === f, f.method, f.enctype);"
              "i.value = 'changed'; r.push(i.value, i.defaultValue, i.getAttribute('value'));"
              "f.chk.checked = false; r.push(f.chk.checked, f.chk.defaultChecked, f.chk.value);"
              "r.push(f.sel.value, f.sel.selectedIndex, f.sel.options.length, f.sel.options[1].value); f.sel.value = 'b'; r.push(f.sel.selectedIndex, f.sel.options[1].selected);"
              "r.push(f.txt.value, f.txt.type, f.sel.type, f.bt.type, f.num.type);"
              "f.num.stepUp(); r.push(f.num.value, f.num.valueAsNumber); f.num.value = 'abc'; r.push('[' + f.num.value + ']');"
              "r.push(f.rng.value);"
              "var fd = new FormData(f); r.push(fd.get('inp'), fd.has('chk'), fd.getAll('sel').join(), fd.get('missing'));"
              "fd.append('extra', 'x'); fd.set('inp', 'again'); r.push(fd.get('inp'), [...fd.entries()].length);"
              "var seen = []; fd.forEach(function(v, k) { seen.push(k + '=' + v) }); r.push(seen.join('&'));"
              "f.reset(); r.push(i.value, f.chk.checked, f.sel.selectedIndex);"
              "i.setCustomValidity('nope'); r.push(i.validity.customError, i.validationMessage, f.checkValidity(), i.willValidate); i.setCustomValidity(''); r.push(f.checkValidity());"
              "i.required = true; i.value = ''; r.push(i.validity.valueMissing, i.validity.valid, i.validationMessage);"
              "console.log(r.join(' '))"
              "</script></body></html>");
    CHECK(page_log(page) ==
          "7 true 7 true get application/x-www-form-urlencoded changed start start false true on A 0 2 b 1 true text textarea select-one button number 6 6 [] 3 "
          "changed false b  again 6 inp=again&sel=b&txt=text&num=&rng=3&extra=x"
          " start true 0 true nope false true true true false Please fill out this field.");
  }
  {   // script-driven submit and requestSubmit
    FakeEnvironment env(a);
    MediaEnvironment media;
    Page page(a, env, "http://example.com/", media, true);
    page.load("<html><body><form id=f action=/s><input name=a value=1 required><input name=b value=''><button id=bt name=btn value=v>x</button></form>"
              "<button id=run></button><script>"
              "var f = document.getElementById('f'); f.addEventListener('submit', function(e) { console.log('submit ' + e.submitter.id); e.preventDefault() });"
              "document.getElementById('run').addEventListener('click', function() { f.requestSubmit(document.getElementById('bt')); f.submit(); f.querySelector('[name=a]').value = ''; console.log(f.checkValidity(), f.reportValidity()) });"
              "</script></body></html>");
    page.click(serial_of(page, "run"), 0, 0);
    CHECK(page_log(page) == "submit bt | false false");
    CHECK(env.navigations.size() == 1 && env.navigations[0] == "http://example.com/s?a=1&b=");   // (submit() skips the event, and the button is not in it)
  }
  {   // without scripts a form still works
    FakeEnvironment env(a);
    MediaEnvironment media;
    Page page(a, env, "http://example.com/", media, false);
    page.load("<html><body><form action=/plain><input id=q name=q><input type=checkbox id=c name=c><label id=l for=c>tick</label><input type=submit id=go></form></body></html>");
    page.click(serial_of(page, "q"), 0, 0);
    type_text(page, "no js");
    page.click(serial_of(page, "l"), 0, 0);
    CHECK(dom::is_checked(page.document().element_by_id("c")));
    page.click(serial_of(page, "go"), 0, 0);
    CHECK(env.navigations.size() == 1 && env.navigations[0] == "http://example.com/plain?q=no+js&c=on");
  }
  {   // focus: Tab steps through the controls, Escape leaves, focus() and activeElement
    FakeEnvironment env(a);
    MediaEnvironment media;
    Page page(a, env, "http://example.com/", media, true);
    page.load("<html><body><form><input id=a><input id=b disabled><input id=c><textarea id=d></textarea></form><button id=bt>go</button><script>document.getElementById('bt').addEventListener('click', function() { document.getElementById('c').focus() })</script>"
              "<style>#a:focus{color:red}</style></body></html>");
    CHECK(page.has_controls() && !page.has_focus());
    CHECK(page.key(Page::FormKey::Tab, 0, 0));
    CHECK(page.focused() && page.focused()->serial == serial_of(page, "a"));
    page.key(Page::FormKey::Tab, 0, 0);
    CHECK(page.focused()->serial == serial_of(page, "c"));
    page.key(Page::FormKey::Tab, 0, 1);
    CHECK(page.focused()->serial == serial_of(page, "a"));
    page.key(Page::FormKey::Escape, 0, 0);
    CHECK(!page.has_focus());
    CHECK(!page.key(Page::FormKey::Character, 'x', 0));   // (nothing focused: the view scrolls)
    page.click(serial_of(page, "bt"), 0, 0);
    CHECK(page.focused() && page.focused()->serial == serial_of(page, "c"));
  }
}

// Loads a page at `address`, lets its timers (and with them the network tasks) run until none is waiting, and returns what the scripts logged.
static std::string run_async(const char* script, const char* address, const std::function<void(FakeEnvironment&)>& setup = nullptr, int rounds = 400,
                             const std::function<void(FakeEnvironment&)>& after = nullptr) {
  TestAllocator a;
  std::string out;
  {
    FakeEnvironment env(a);
    if (setup) setup(env);
    MediaEnvironment media;
    Page page(a, env, address, media, true);
    page.load((std::string("<html><head><title>T</title></head><body><script>") + script + "</script></body></html>").c_str());
    for (int i = 0; i < rounds; ++i) {
      double due;
      if (!page.next_timer(&due)) break;
      if (getenv("TRACE")) printf("round %d due %.0f clock %llu\n", i, due, (unsigned long long)env.clock);
      if (due > env.clock) env.clock = static_cast<uint64_t>(ceil(due));   // (up: a timer due at 1198.6 ms is not due at 1198)
      page.run_due_timers(env.clock);
    }
    out = std::string(page.log().data(), page.log().size());
    if (!out.empty() && out.back() == '\n') out.pop_back();
    for (size_t p = 0; (p = out.find("\n", p)) != std::string::npos; ) { out.replace(p, 1, " | "); p += 3; }
    if (after) after(env);
  }
  if (a.live != 0) {
    printf("   leak (%d) in: %s\n", a.live, script);
    ++g_failed;
  }
  return out;
}

static bool async_is(const char* script, const char* expected, const std::function<void(FakeEnvironment&)>& setup = nullptr, const char* address = "https://app.example/dir/page.html") {
  const std::string got = run_async(script, address, setup);
  if (got != expected) {
    printf("   %s\n   logs     %s\n   expects  %s\n", script, got.c_str(), expected);
    return false;
  }
  return true;
}

static void test_canvas_to_blob() {
  // toBlob(): a Blob of the file, given to the callback from a task of its own; null for a canvas without pixels
  CHECK(async_is("const c = document.createElement('canvas'); c.width = 3; c.height = 2; const x = c.getContext('2d'); x.fillStyle = 'red'; x.fillRect(0, 0, 3, 2); let sync = true;"
                 "c.toBlob(function (b) { console.log(sync, b instanceof Blob, b.type, b.size > 50, this === window); b.arrayBuffer().then(a => console.log(Array.from(new Uint8Array(a).slice(1, 4)).join())) });"
                 "sync = false; c.toBlob(b => console.log('jpeg', b.type, URL.createObjectURL(b).startsWith('blob:')), 'image/jpeg', 0.5); c.toBlob(b => console.log('other', b.type), 'image/x-none');"
                 "const z = document.createElement('canvas'); z.width = 0; z.toBlob(b => console.log('empty', b));"
                 "try { c.toBlob() } catch (e) { console.log(e.name) } console.log(new Blob([new ArrayBuffer(3), new Uint8Array([1, 2]), new Uint16Array([1]), new DataView(new ArrayBuffer(4), 1, 2), 'é']).size)",
                 "TypeError | 11 | false true image/png true true | 80,78,71 | jpeg image/jpeg true | other image/png | empty null"));
}

static void test_shadow_rendering() {
  TestAllocator a;
  {
    FakeEnvironment env(a);
    MediaEnvironment media;
    Page page(a, env, "http://example.com/", media, true);
    page.load("<html><body><x-card><span slot=title>Title</span><p>Body</p></x-card><script>var h = document.querySelector('x-card'); var r = h.attachShadow({ mode: 'open' });"
              "r.innerHTML = '<style>:host { color: blue } div { color: red }</style><h1><slot name=title></slot></h1><div><slot></slot></div>';</script></body></html>");
    HtmlDocument doc(a);
    page.render(&doc);
    int title = -1, body = -1;
    for (uint64_t i = 0; i < doc.run_count(); ++i) {
      if (doc.run_text(i).equals("Title")) title = static_cast<int>(i);
      if (doc.run_text(i).equals("Body")) body = static_cast<int>(i);
    }
    CHECK(title >= 0 && body >= 0 && title < body);
    CHECK(title >= 0 && doc.run(static_cast<uint64_t>(title)).color == 0xFF0000FF);   // (the span inherits :host { color: blue } through the slot)
    CHECK(body >= 0 && doc.run(static_cast<uint64_t>(body)).color == 0xFFFF0000);
  }
  {   // the styles of the document do not reach into a shadow tree, and the styles of a shadow tree stay in it
    FakeEnvironment env(a);
    MediaEnvironment media;
    Page page(a, env, "http://example.com/", media, true);
    page.load("<html><head><style>p { color: red } .mark { color: lime }</style></head><body><p>outside</p><x-box></x-box><script>var r = document.querySelector('x-box').attachShadow({ mode: 'open' });"
              "r.innerHTML = '<style>.mark { color: blue }</style><p>inside</p><span class=mark>marked</span>';</script></body></html>");
    HtmlDocument doc(a);
    page.render(&doc);
    int outside = -1, inside = -1, marked = -1;
    for (uint64_t i = 0; i < doc.run_count(); ++i) {
      if (doc.run_text(i).equals("outside")) outside = static_cast<int>(i);
      if (doc.run_text(i).equals("inside")) inside = static_cast<int>(i);
      if (doc.run_text(i).equals("marked")) marked = static_cast<int>(i);
    }
    CHECK(outside >= 0 && doc.run(static_cast<uint64_t>(outside)).color == 0xFFFF0000);
    CHECK(inside >= 0 && doc.run(static_cast<uint64_t>(inside)).color == 0);                   // (p { color: red } of the page does not apply)
    CHECK(marked >= 0 && doc.run(static_cast<uint64_t>(marked)).color == 0xFF0000FF);          // (.mark of the shadow tree, not the page's)
  }
}

static void test_url() {
  CHECK(js("", "var u = new URL('../x?y=1&z=a%20b#top', 'http://user:pw@a.example:8080/b/c/d'); console.log(u.href, u.origin, u.protocol, u.username, u.password, u.host, u.hostname, u.port, u.pathname, u.search, u.hash)",
           "http://user:pw@a.example:8080/b/x?y=1&z=a%20b#top http://a.example:8080 http: user pw a.example:8080 a.example 8080 /b/x ?y=1&z=a%20b #top"));
  CHECK(js("", "var u = new URL('https://EXAMPLE.com:443/a/./b/../c'); console.log(u.href, u.port === '', String(u), JSON.stringify({ u: u }), u instanceof URL)", "https://example.com/a/c true https://example.com/a/c {\"u\":\"https://example.com/a/c\"} true"));
  CHECK(js("", "var u = new URL('http://a.example/p?x=1'); u.pathname = '/q r'; u.search = 'k=v w'; u.hash = 'frag'; u.port = '81'; u.hostname = 'B.example'; u.protocol = 'https'; u.username = 'me'; console.log(u.href)", "https://me@b.example:81/q%20r?k=v%20w#frag"));
  CHECK(js("", "var u = new URL('http://a.example/'); u.href = 'ftp://f.example/x'; console.log(u.href); try { u.href = 'nonsense' } catch (e) { console.log(e.name) } u.port = 'abc'; u.host = ''; console.log(u.href)", "ftp://f.example/x | TypeError | ftp://f.example/x"));
  CHECK(js("", "try { new URL('nonsense') } catch (e) { console.log(e.name, e.message) } try { new URL('/x') } catch (e) { console.log(e.name) } try { URL('http://a/') } catch (e) { console.log(e.name) }",
           "TypeError Failed to construct 'URL': Invalid URL | TypeError | TypeError"));
  CHECK(js("", "console.log(URL.canParse('http://a/'), URL.canParse('x'), URL.canParse('x', 'http://a/b/'), new URL(new URL('http://a/b'), 'http://z/').href, new URL('c', new URL('http://a/b/')).href)", "true false true http://a/b http://a/b/c"));
  CHECK(js("", "var u = new URL('mailto:a@b.example?subject=hi'); console.log(u.protocol, u.pathname, u.search, u.origin, new URL('data:text/plain,hi').origin, new URL('file:///C:/x/y.txt').pathname)", "mailto: a@b.example ?subject=hi null null /C:/x/y.txt"));
  CHECK(js("", "console.log(new URL('http://m\xC3\xBCnchen.de/\xC3\xA4?q=\xC3\xB6#\xC3\xBC').href, new URL('http://[::1]:3000/').host, new URL('http://0x7f.1/').hostname)", "http://xn--mnchen-3ya.de/%C3%A4?q=%C3%B6#%C3%BC [::1]:3000 127.0.0.1"));
  // searchParams stays in step with the URL, both ways
  CHECK(js("", "var u = new URL('http://a/p?x=1&y=2'); var sp = u.searchParams; console.log(sp.get('x'), sp.size, sp === u.searchParams); sp.append('z', 'a b&c'); console.log(u.search, u.href); u.search = '?q=9'; console.log(sp.get('q'), sp.has('x'), sp.size); sp.delete('q'); console.log(u.href, u.search === '')",
           "1 2 true | ?x=1&y=2&z=a+b%26c http://a/p?x=1&y=2&z=a+b%26c | 9 false 1 | http://a/p true"));
  CHECK(js("", "var u = new URL('http://a/p?b=2&a=1'); u.searchParams.sort(); console.log(u.search); u.searchParams.set('a', 'x'); console.log(u.search); u.href = 'http://a/z?m=1'; console.log(u.searchParams.toString())", "?a=1&b=2 | ?a=x&b=2 | m=1"));
  CHECK(js("", "console.log(typeof URL.createObjectURL, URL.createObjectURL(new Blob(['x'])).indexOf('blob:http'), (function () { var u = URL.createObjectURL(new Blob(['x'])); URL.revokeObjectURL(u); return u.length > 8 })())", "function 0 true"));
}

static void test_search_params() {
  CHECK(js("", "var p = new URLSearchParams('?a=1&b=2&a=3&c=%C3%A9+x&d'); console.log(p.get('a'), p.getAll('a').join(), p.get('c'), p.get('d') === '', p.get('nope'), p.has('b'), p.has('a', '3'), p.has('a', '9'), p.size, p.toString())", "1 1,3 \xC3\xA9 x true null true true false 5 a=1&b=2&a=3&c=%C3%A9+x&d="));
  CHECK(js("", "var p = new URLSearchParams({ x: 1, y: 'two words', z: '&=' }); console.log(p.toString()); p.set('x', 5); p.set('new', 'n'); p.delete('y'); console.log(p.toString()); p.append('x', 6); console.log(p.getAll('x').join(), p.size); p.delete('x', 6); console.log(p.toString())",
           "x=1&y=two+words&z=%26%3D | x=5&z=%26%3D&new=n | 5,6 4 | x=5&z=%26%3D&new=n"));
  CHECK(js("", "var p = new URLSearchParams([['a', '1'], ['b', '2']]); var q = new URLSearchParams(p); q.append('c', '3'); console.log(p.toString(), q.toString()); try { new URLSearchParams([['a']]) } catch (e) { console.log(e.name) } console.log(new URLSearchParams().toString() === '', new URLSearchParams(null).size, new URLSearchParams('').size)",
           "a=1&b=2 a=1&b=2&c=3 | TypeError | true 0 0"));
  CHECK(js("", "var p = new URLSearchParams('b=2&a=1&c=3&a=0'); var out = []; for (var e of p) out.push(e[0] + e[1]); console.log(out.join(), [...p].length, Array.from(p.keys()).join(), Array.from(p.values()).join(), Array.from(p.entries())[1].join('=')); p.forEach(function (v, k, self) { out.push(k + ':' + v + (self === p)) }); console.log(out.slice(4).join())",
           "b2,a1,c3,a0 4 b,a,c,a 2,1,3,0 a=1 | b:2true,a:1true,c:3true,a:0true"));
  CHECK(js("", "var p = new URLSearchParams('b=2&a=1&c=3&a=0'); p.sort(); console.log(p.toString()); var q = new URLSearchParams('z=1&\xC3\xA9=2&a=3'); q.sort(); console.log(Array.from(q.keys()).join())", "a=1&a=0&b=2&c=3 | a,z,\xC3\xA9"));
  CHECK(js("", "var p = new URLSearchParams('q=a%2Bb+c%20d&%E2%82%AC=%e2%82%ac'); console.log(p.get('q'), p.get('\xE2\x82\xAC'), String(p), p instanceof URLSearchParams, Object.keys(p).length)", "a+b c d \xE2\x82\xAC q=a%2Bb+c+d&%E2%82%AC=%E2%82%AC true 0"));
}

static void test_headers() {
  CHECK(js("", "var h = new Headers({ 'Content-Type': 'text/plain', 'X-A': '1' }); h.append('x-a', '2'); console.log(h.get('content-type'), h.get('X-A'), h.has('x-a'), h.has('nope'), h.get('nope')); h.set('X-A', '3'); h.delete('content-type'); console.log(h.get('x-a'), h.has('content-type'))",
           "text/plain 1, 2 true false null | 3 false"));
  CHECK(js("", "var h = new Headers([['B', '2'], ['a', '1'], ['b', '3']]); var out = []; h.forEach(function (v, k) { out.push(k + '=' + v) }); console.log(out.join(), Array.from(h.keys()).join(), Array.from(h.values()).join('|')); for (var e of h) out.push(e[0]); console.log(out.slice(2).join())", "a=1,b=2, 3 a,b 1|2, 3 | a,b"));
  CHECK(js("", "var h = new Headers(); h.append('Set-Cookie', 'a=1'); h.append('Set-Cookie', 'b=2'); console.log(h.get('set-cookie'), h.getSetCookie().join('|'), Array.from(h.entries()).length); var c = new Headers(h); c.set('x', 'y'); console.log(h.has('x'), c.has('x'))", "a=1, b=2 a=1|b=2 2 | false true"));
  CHECK(js("", "var h = new Headers(); try { h.append('bad name', 'x') } catch (e) { console.log(e.name) } try { h.append('ok', 'a\\nb') } catch (e) { console.log(e.name) } h.append('v', '  padded  '); console.log(h.get('v') + '|'); try { new Headers(5) } catch (e) { console.log(e.name) } try { new Headers([['a']]) } catch (e) { console.log(e.name) }",
           "TypeError | TypeError | padded| | TypeError | TypeError"));
}

static void test_blob_text() {
  // navigator.mediaCapabilities: without a video engine (this test's environment has none) a size the CPU decodes in time is smooth, a bigger one is not, AV1
  // costs the most; nothing is power efficient; sound is both. getVideoPlaybackQuality() counts what the clip shows (an element with no clip: nothing).
  CHECK(async_is("var mc = navigator.mediaCapabilities, v = function (type, w, h) { return mc.decodingInfo({ type: 'media-source', video: { contentType: type, width: w, height: h, bitrate: 1e6, framerate: 30 } }) };"
                 "Promise.all([v('video/mp4; codecs=\"avc1.4d401f\"', 1280, 720), v('video/mp4; codecs=\"avc1.640028\"', 1920, 1080), v('video/webm; codecs=\"vp9\"', 854, 480), v('video/webm; codecs=\"vp9\"', 1280, 720),"
                 "  v('video/mp4; codecs=\"av01.0.04M.08\"', 854, 480), v('video/mp4; codecs=\"av01.0.12M.08\"', 3840, 2160), v('video/ogg; codecs=\"theora\"', 640, 360),"
                 "  mc.decodingInfo({ type: 'media-source', audio: { contentType: 'audio/webm; codecs=\"opus\"', channels: '2', bitrate: 128000, samplerate: 48000 } })])"
                 ".then(function (all) { console.log(all.map(function (i) { return [i.supported, i.smooth, i.powerEfficient].map(Number).join('') }).join(' ')) });"
                 "var q = document.createElement('video').getVideoPlaybackQuality(); console.log(q.totalVideoFrames, q.droppedVideoFrames, q.corruptedVideoFrames, typeof q.creationTime);",
                 "0 0 0 number | 110 100 110 100 110 100 000 111"));
  CHECK(async_is("var b = new Blob(['ab', new Blob(['cd']), new Uint8Array([101, 102])], { type: 'Text/Plain' }); console.log(b.size, b.type, b instanceof Blob); b.text().then(function (t) { console.log(t) }); b.slice(1, 4, 'x/y').text().then(function (t) { console.log(t) });"
                  "b.slice(-2).text().then(function (t) { console.log(t) }); b.arrayBuffer().then(function (u) { console.log(u.length, u[0]) });", "6 text/plain true | abcdef | bcd | ef | 6 97"));
  CHECK(async_is("var f = new File(['hello'], 'a.txt', { type: 'text/plain', lastModified: 5 }); console.log(f.name, f.size, f.type, f.lastModified, f instanceof Blob, f instanceof File); try { new File(['x']) } catch (e) { console.log(e.name) }", "a.txt 5 text/plain 5 true true | TypeError"));
  CHECK(async_is("var r = new FileReader(); var order = []; r.onload = function () { order.push('onload:' + r.result) }; r.addEventListener('loadend', function () { order.push('loadend ' + r.readyState); console.log(order.join()) }); r.readAsText(new Blob(['text \\u00e9'])); order.push('started ' + r.readyState);", "started 1,onload:text \xC3\xA9,loadend 2"));
  CHECK(async_is("var r = new FileReader(); r.onload = function () { console.log(r.result) }; r.readAsDataURL(new Blob(['hi'], { type: 'text/plain' }));", "data:text/plain;base64,aGk="));
  CHECK(js("", "var e = new TextEncoder().encode('h\xC3\xA9'); console.log(e.length, e[1], e[2], new TextDecoder().decode(e), new TextDecoder('utf-8').decode(new Uint8Array([0xff, 0x41])), new TextEncoder().encoding)", "3 195 169 h\xC3\xA9 \xEF\xBF\xBD" "A utf-8"));
  CHECK(js("", "try { new TextDecoder('utf-8', { fatal: true }).decode(new Uint8Array([0xff])) } catch (e) { console.log(e.name) } console.log(new TextDecoder('latin1').decode(new Uint8Array([0xe9])) === '\xC3\xA9', new TextDecoder().decode(new Uint8Array([0xef, 0xbb, 0xbf, 0x41])), new TextDecoder().decode())", "TypeError | true A "));
}

static void test_abort() {
  CHECK(async_is("var c = new AbortController(); var s = c.signal; var log = []; s.addEventListener('abort', function (e) { log.push('listener ' + e.type) }); s.onabort = function () { log.push('onabort') }; console.log(s.aborted); c.abort(); c.abort(); console.log(s.aborted, s.reason.name, log.join());", "false | true AbortError onabort,listener abort"));
  CHECK(async_is("var c = new AbortController(); c.abort('why'); console.log(c.signal.reason); try { c.signal.throwIfAborted() } catch (e) { console.log(e) } console.log(AbortSignal.abort().aborted, typeof AbortSignal.timeout);", "why | why | true function"));
  CHECK(async_is("var s = AbortSignal.timeout(50); s.addEventListener('abort', function () { console.log('timed out', s.reason.name) });", "timed out TimeoutError"));
  CHECK(async_is("var a = new AbortController(), b = new AbortController(); var any = AbortSignal.any([a.signal, b.signal]); any.addEventListener('abort', function () { console.log('any', any.reason) }); b.abort('b!');", "any b!"));
}

static void stock(FakeEnvironment& env) {
  env.net.answers["GET https://app.example/api/user"] = {200, "Content-Type: application/json\r\nX-Custom: yes\r\nSet-Cookie: seen=1; Path=/\r\n", "{\"name\":\"Ada\",\"langs\":[\"en\",\"fr\"]}"};
  env.net.answers["GET https://app.example/text"] = {200, "Content-Type: text/plain; charset=utf-8\r\n", "plain text \xC3\xA9"};
  env.net.answers["POST https://app.example/api/echo"] = {201, "Content-Type: text/plain\r\n", "created"};
  env.net.answers["PUT https://app.example/api/item"] = {200, "", "put"};
  env.net.answers["GET https://app.example/old"] = {302, "Location: /new\r\n", ""};
  env.net.answers["GET https://app.example/new"] = {200, "Content-Type: text/plain\r\n", "moved here"};
  env.net.answers["GET https://app.example/bad"] = {500, "", "oops"};
  env.net.answers["GET https://app.example/empty"] = {204, "", ""};
  env.net.answers["GET https://app.example/form"] = {200, "Content-Type: application/x-www-form-urlencoded\r\n", "a=1&b=two+words&a=3"};
  env.net.answers["GET https://app.example/bin"] = {200, "Content-Type: application/octet-stream\r\n", std::string("\x01\x02\xff\x00\x41", 5)};
  env.net.answers["GET https://api.other/open"] = {200, "Access-Control-Allow-Origin: https://app.example\r\nContent-Type: text/plain\r\nX-Hidden: h\r\n", "cross"};
  env.net.answers["GET https://api.other/closed"] = {200, "Content-Type: text/plain\r\n", "private"};
  env.net.answers["OPTIONS https://api.other/open"] = {204, "Access-Control-Allow-Origin: https://app.example\r\nAccess-Control-Allow-Methods: PUT\r\nAccess-Control-Allow-Headers: x-token\r\n", ""};
  env.net.answers["PUT https://api.other/open"] = {200, "Access-Control-Allow-Origin: https://app.example\r\n", "put cross"};
}

static void test_fetch() {
  CHECK(async_is("fetch('/api/user').then(function (r) { console.log(r.status, r.ok, r.statusText, r.url, r.type, r.redirected, r.headers.get('content-type'), r.headers.get('x-custom'), r.headers.get('set-cookie'), r.bodyUsed); return r.json() }).then(function (d) { console.log(d.name, d.langs.join('+')) });",
                 "200 true OK https://app.example/api/user basic false application/json yes null false | Ada en+fr", stock));
  CHECK(async_is("fetch('/text').then(function (r) { return r.text() }).then(function (t) { console.log(t, t.length) });", "plain text \xC3\xA9 12", stock));
  CHECK(async_is("fetch('/bad').then(function (r) { console.log(r.status, r.ok); return r.text() }).then(function (t) { console.log(t) }); fetch('/missing').then(function (r) { console.log(r.status, r.ok) }); fetch('/empty').then(function (r) { console.log(r.status, r.body); return r.text() }).then(function (t) { console.log('[' + t + ']') });",
                 "500 false | oops | 404 false | 204 null | []", stock));
  CHECK(async_is("fetch('/old').then(function (r) { console.log(r.redirected, r.url); return r.text() }).then(function (t) { console.log(t) }); fetch('/old', { redirect: 'manual' }).then(function (r) { console.log(r.status, r.headers.get('location')) }); fetch('/old', { redirect: 'error' }).catch(function (e) { console.log(e.name) });",
                 "true https://app.example/new | moved here | 0 null | TypeError", stock));
  CHECK(async_is("fetch('http://down.example/x').catch(function (e) { console.log(e.name, e.message.indexOf('Failed to fetch') === 0) }); fetch('nonsense:').catch(function (e) { console.log(e.name) }); fetch('/api/user', { method: 'GET', body: 'x' }).catch(function (e) { console.log(e.name) });", "TypeError | TypeError true | TypeError", stock));
  // POST bodies
  CHECK(async_is("fetch('/api/echo', { method: 'POST', headers: { 'Content-Type': 'application/json', 'X-Token': 't' }, body: JSON.stringify({ a: 1 }) }).then(function (r) { console.log(r.status); return r.text() }).then(function (t) { console.log(t) });", "201 | created",
                 stock));
  CHECK(async_is("fetch('/api/echo', { method: 'POST', body: new URLSearchParams({ a: '1 2', b: 'x' }) }).then(function (r) { console.log(r.status) });", "201", stock));
  CHECK(async_is("var fd = new FormData(); fd.append('k', 'v'); fd.append('f', new File(['filedata'], 'a.txt', { type: 'text/plain' })); fetch('/api/echo', { method: 'POST', body: fd }).then(function (r) { console.log(r.status) });", "201", stock));
  CHECK(async_is("fetch('/api/echo', { method: 'POST', body: new Blob(['blob body'], { type: 'text/x' }) }).then(function (r) { console.log(r.status) }); fetch('/api/echo', { method: 'POST', body: new Uint8Array([65, 66]) }).then(function (r) { console.log(r.status) });", "201 | 201", stock));
  // Request objects
  CHECK(async_is("var req = new Request('/api/user', { headers: { 'X-A': '1' } }); console.log(req.url, req.method, req.mode, req.credentials, req.redirect, req.headers.get('x-a'), req.signal.aborted, req.bodyUsed); var c = new Request(req, { method: 'POST', body: 'b' }); console.log(c.method, c.url, c.headers.get('x-a'), c.headers.get('content-type')); fetch(req).then(function (r) { console.log(r.status) });",
                 "https://app.example/api/user GET cors same-origin follow 1 false false | POST https://app.example/api/user 1 text/plain;charset=UTF-8 | 200", stock));
  CHECK(async_is("try { new Request('/x', { method: 'GET', body: 'b' }) } catch (e) { console.log(e.name) } try { new Request('/x', { method: 'TRACE' }) } catch (e) { console.log(e.name) } try { new Request('http://u:p@a/') } catch (e) { console.log(e.name) } try { new Request() } catch (e) { console.log(e.name) } try { new Request('/x', { mode: 'wat' }) } catch (e) { console.log(e.name) }",
                 "TypeError | TypeError | TypeError | TypeError | TypeError", stock));
  // Response objects
  CHECK(async_is("var r = new Response('body text', { status: 201, statusText: 'Made', headers: { 'X-A': '1' } }); console.log(r.status, r.ok, r.statusText, r.headers.get('x-a'), r.headers.get('content-type'), r.type, r.bodyUsed); r.text().then(function (t) { console.log(t, r.bodyUsed); return r.text() }).catch(function (e) { console.log(e.name) });",
                 "201 true Made 1 text/plain;charset=UTF-8 default false | body text true | TypeError", stock));
  CHECK(async_is("var r = Response.json({ a: [1, 2] }, { status: 202 }); console.log(r.status, r.headers.get('content-type')); r.clone().json().then(function (d) { console.log(d.a.length) }); r.text().then(function (t) { console.log(t) }); console.log(Response.error().type, Response.error().status, Response.redirect('/x', 301).headers.get('location'), Response.redirect('/x').status);"
                 "try { new Response('x', { status: 99 }) } catch (e) { console.log(e.name) } try { new Response('x', { status: 204 }) } catch (e) { console.log(e.name) } try { r.clone() } catch (e) { console.log(e.name) }",
                 "202 application/json | error 0 https://app.example/x 302 | RangeError | TypeError | TypeError | 2 | {\"a\":[1,2]}", stock));
  CHECK(async_is("fetch('/bin').then(function (r) { return r.arrayBuffer() }).then(function (b) { var u = new Uint8Array(b); console.log(u.length, b.byteLength, u[0], u[2], u[3], u[4]) }); fetch('/bin').then(function (r) { return r.blob() }).then(function (b) { console.log(b.size, b.type) });", "5 5 1 255 0 65 | 5 application/octet-stream", stock));
  CHECK(async_is("fetch('/form').then(function (r) { return r.formData() }).then(function (fd) { console.log(fd.get('a'), fd.getAll('a').join(), fd.get('b')) });", "1 1,3 two words", stock));
  CHECK(async_is("fetch('/text').then(function (r) { var reader = r.body.getReader(); return reader.read().then(function (c) { console.log(c.done, c.value.length); return reader.read() }).then(function (c) { console.log(c.done) }) });", "false 13 | true", stock));
  CHECK(async_is("fetch('/api/user').then(function (r) { var c = r.clone(); return Promise.all([r.json(), c.text()]) }).then(function (a) { console.log(a[0].name, a[1].length) });", "Ada 34", stock));
  // abort
  CHECK(async_is("var c = new AbortController(); var p = fetch('/api/user', { signal: c.signal }); p.catch(function (e) { console.log(e.name) }); c.abort(); fetch('/api/user', { signal: AbortSignal.abort() }).catch(function (e) { console.log('pre', e.name) });", "AbortError | pre AbortError", stock));
  // the network is not touched for an aborted request
  {
    std::string got = run_async("fetch('/text', { signal: AbortSignal.abort() }).catch(function () { console.log('rejected') });", "https://app.example/", [](FakeEnvironment& env) { stock(env); });
    CHECK(got == "rejected");
  }
  // cross-origin
  CHECK(async_is("fetch('https://api.other/open').then(function (r) { console.log(r.type, r.headers.get('content-type'), r.headers.get('x-hidden')); return r.text() }).then(function (t) { console.log(t) }); fetch('https://api.other/closed').catch(function (e) { console.log(e.name) });", "cors text/plain null | cross | TypeError", stock));
  CHECK(async_is("fetch('https://api.other/closed', { mode: 'no-cors' }).then(function (r) { console.log(r.type, r.status, r.ok) }); fetch('https://api.other/open', { mode: 'same-origin' }).catch(function (e) { console.log('same-origin ' + e.name) });", "opaque 0 false | same-origin TypeError", stock));
  CHECK(async_is("fetch('https://api.other/open', { method: 'PUT', headers: { 'X-Token': 't' } }).then(function (r) { return r.text() }).then(function (t) { console.log(t) });", "put cross", stock));
  // cookies: the response's Set-Cookie is kept for the page, and goes out with the next request
  CHECK(async_is("fetch('/api/user').then(function () { console.log(document.cookie); return fetch('/text') }).then(function () { console.log('done') });", "seen=1 | done", stock));
  // blob: URLs
  CHECK(async_is("var u = URL.createObjectURL(new Blob(['from blob'], { type: 'text/x' })); fetch(u).then(function (r) { console.log(r.status, r.headers.get('content-type')); return r.text() }).then(function (t) { console.log(t); URL.revokeObjectURL(u); return fetch(u) }).catch(function (e) { console.log(e.name) });",
                 "200 text/x | from blob | TypeError", stock));
  CHECK(async_is("fetch('data:text/plain;base64,aGk=').then(function (r) { return r.text() }).then(function (t) { console.log(t) });", "hi", stock));
  CHECK(async_is("(async function () { var r = await fetch('/api/user'); var d = await r.json(); console.log(d.name); try { await fetch('/nothing', { method: 'POST', body: {}.x }); await fetch('http://down.example/'); } catch (e) { console.log('caught', e.name) } })();", "Ada | caught TypeError", stock));
}

static void test_xhr() {
  CHECK(async_is("var x = new XMLHttpRequest(); var log = []; log.push(x.readyState); x.onreadystatechange = function () { log.push('rs' + x.readyState) }; x.onload = function () { log.push('load ' + x.status + ' ' + x.statusText + ' ' + x.responseText.length) }; x.onloadend = function () { log.push('end'); console.log(log.join()) };"
                 "x.open('GET', '/text'); x.send(); log.push('sent');", "0,rs1,sent,rs2,rs3,rs4,load 200 OK 12,end", stock));
  CHECK(async_is("var x = new XMLHttpRequest(); x.open('GET', '/api/user'); x.responseType = 'json'; x.onload = function () { console.log(x.response.name, typeof x.response, x.getResponseHeader('Content-Type'), x.getResponseHeader('x-nothing'), x.getAllResponseHeaders().split('\\r\\n').sort().join('|'), x.responseURL) }; x.send();",
                 "Ada object application/json null |content-type: application/json|x-custom: yes https://app.example/api/user", stock));
  CHECK(async_is("var x = new XMLHttpRequest(); x.open('POST', '/api/echo'); x.setRequestHeader('Content-Type', 'text/plain'); x.setRequestHeader('X-A', '1'); x.setRequestHeader('X-A', '2'); x.setRequestHeader('Cookie', 'evil=1'); x.onload = function () { console.log(x.status, x.responseText) }; x.send('payload');", "201 created", stock));
  CHECK(async_is("var x = new XMLHttpRequest(); x.addEventListener('load', function (e) { console.log('listener', e.type, e.lengthComputable, e.loaded, e.target === x) }); x.addEventListener('loadstart', function () { console.log('start') }); x.addEventListener('progress', function (e) { console.log('progress', e.loaded) }); x.open('GET', '/text'); x.send();",
                 "start | progress 13 | listener load true 13 true", stock));
  CHECK(async_is("var x = new XMLHttpRequest(); x.open('GET', '/bad'); x.onload = function () { console.log(x.status, x.responseText) }; x.send(); var y = new XMLHttpRequest(); y.open('GET', 'http://down.example/x'); y.onerror = function (e) { console.log('error', y.status, y.readyState, e.type) }; y.onload = function () { console.log('NO') }; y.send();", "500 oops | error 0 4 error", stock));
  // A blob: address, both ways (what rewrites workers reads their source like that).
  CHECK(async_is("var u = URL.createObjectURL(new Blob(['a\\u00e9b'], { type: 'text/plain' })); var x = new XMLHttpRequest(); x.open('GET', u, false); x.send(); console.log(x.status, x.responseText, x.getResponseHeader('content-type'), x.responseURL === u);"
                 "var y = new XMLHttpRequest(); y.open('GET', u); y.responseType = 'arraybuffer'; y.onload = function () { console.log(y.response.byteLength); }; y.onerror = function () { console.log('error'); }; y.send(); URL.revokeObjectURL(u);"
                 "var z = new XMLHttpRequest(); z.open('GET', u, false); try { z.send(); } catch (e) { console.log(e.name); }", "200 a\xC3\xA9" "b text/plain true | NetworkError | 4"));
  CHECK(async_is("var x = new XMLHttpRequest(); x.open('GET', '/text', false); x.send(); console.log(x.status, x.responseText, x.readyState); try { var y = new XMLHttpRequest(); y.open('GET', 'http://down.example/', false); y.send(); } catch (e) { console.log(e.name) }", "200 plain text \xC3\xA9 4 | NetworkError", stock));
  CHECK(async_is("var x = new XMLHttpRequest(); var log = []; x.onabort = function () { log.push('abort') }; x.onload = function () { log.push('NO') }; x.onloadend = function () { log.push('end') }; x.open('GET', '/text'); x.send(); x.abort(); log.push(x.readyState + ':' + x.status); setTimeout(function () { console.log(log.join()) }, 100);", "abort,end,0:0", stock));
  CHECK(async_is("var x = new XMLHttpRequest(); try { x.send() } catch (e) { console.log(e.name) } try { x.setRequestHeader('a', 'b') } catch (e) { console.log(e.name) } try { x.open('TRACE', '/x') } catch (e) { console.log(e.name) } try { x.open('GET', 'http://') } catch (e) { console.log(e.name) } x.open('GET', '/text'); x.send(); try { x.send() } catch (e) { console.log(e.name) } console.log(XMLHttpRequest.DONE, x.OPENED);",
                 "InvalidStateError | InvalidStateError | SecurityError | SyntaxError | InvalidStateError | 4 1", stock));
  CHECK(async_is("var x = new XMLHttpRequest(); x.open('GET', '/bin'); x.responseType = 'arraybuffer'; x.onload = function () { var u = new Uint8Array(x.response); console.log(u.length, u[2]) }; x.send(); var y = new XMLHttpRequest(); y.open('GET', '/bin'); y.responseType = 'blob'; y.onload = function () { console.log(y.response.size, y.response.type) }; y.send();", "5 255 | 5 application/octet-stream", stock));
  CHECK(async_is("var x = new XMLHttpRequest(); x.open('GET', 'https://api.other/open'); x.onload = function () { console.log(x.status, x.responseText) }; x.send(); var y = new XMLHttpRequest(); y.open('GET', 'https://api.other/closed'); y.onerror = function () { console.log('blocked') }; y.send();", "200 cross | blocked", stock));
  CHECK(async_is("var x = new XMLHttpRequest(); x.open('GET', '/text'); x.onload = function () { x.open('GET', '/api/user'); x.onload = function () { console.log('second', x.status, JSON.parse(x.responseText).name) }; x.send() }; x.send();", "second 200 Ada", stock));
  CHECK(async_is("var x = new XMLHttpRequest(); x.open('GET', '/text'); x.withCredentials = true; x.onload = function () { console.log(x.withCredentials, x.upload instanceof EventTarget, typeof x.upload.addEventListener) }; x.send();", "true true function", stock));
}

// What goes out on the wire.
static void test_fetch_wire() {
  std::vector<std::string> sent;
  auto capture = [&](FakeEnvironment& env) { sent = env.net.sent; };
  run_async("document.cookie = 'pre=1; path=/'; fetch('/text'); fetch('/text', { credentials: 'omit' }); fetch('/api/echo', { method: 'POST', headers: { 'Content-Type': 'application/json', 'X-Token': 'tk', 'Cookie': 'evil=1', 'Origin': 'x', 'Host': 'h' }, body: '{\"a\":1}' });",
            "https://app.example/dir/page.html#frag", stock, 400, capture);
  CHECK(sent.size() == 3);
  if (sent.size() == 3) {
    CHECK(sent[0].find("GET https://app.example/text\n") == 0 && sent[0].find("Cookie: pre=1") != std::string::npos && sent[0].find("Referer: https://app.example/dir/page.html\r\n") != std::string::npos);
    CHECK(sent[0].find("Origin:") == std::string::npos);   // (not for a GET to the same origin)
    CHECK(sent[1].find("Cookie") == std::string::npos);
    CHECK(sent[2].find("POST https://app.example/api/echo\n") == 0 && sent[2].find("content-type: application/json") != std::string::npos && sent[2].find("x-token: tk") != std::string::npos);
    CHECK(sent[2].find("evil") == std::string::npos && sent[2].find("Origin: https://app.example") != std::string::npos && sent[2].find("Cookie: pre=1") != std::string::npos && sent[2].find("host") == std::string::npos);
    CHECK(sent[2].size() >= 7 && sent[2].substr(sent[2].size() - 7) == "{\"a\":1}");
  }
  sent.clear();
  run_async("var x = new XMLHttpRequest(); x.open('PUT', '/api/item'); x.setRequestHeader('X-Q', '1'); x.send('xdata');", "https://app.example/", stock, 400, capture);
  CHECK(sent.size() == 1 && sent[0].find("PUT https://app.example/api/item\n") == 0 && sent[0].find("x-q: 1") != std::string::npos && sent[0].find("Origin: https://app.example") != std::string::npos && sent[0].substr(sent[0].size() - 5) == "xdata");
  // cross-origin requests carry the Origin and no cookies; a preflight comes first
  sent.clear();
  run_async("document.cookie = 'mine=1; path=/'; fetch('https://api.other/open'); fetch('https://api.other/open', { method: 'PUT', headers: { 'X-Token': 'z' } });", "https://app.example/", stock, 400, capture);
  CHECK(sent.size() == 3 && sent[0].find("GET https://api.other/open\n") == 0 && sent[0].find("Origin: https://app.example") != std::string::npos && sent[0].find("Cookie") == std::string::npos);
  CHECK(sent.size() == 3 && sent[1].find("OPTIONS https://api.other/open\n") == 0 && sent[1].find("Access-Control-Request-Method: PUT") != std::string::npos && sent[1].find("access-control-request-headers: x-token") == std::string::npos);
  // the page's cookie jar is the one the network sees, and what the network sets is what the page reads
  CHECK(async_is("document.cookie = 'a=1; path=/'; document.cookie = 'h=2; path=/; HttpOnly'; console.log(document.cookie); fetch('/api/user').then(function () { console.log(document.cookie) });", "a=1 | a=1; seen=1", stock));
}

// Two windows (tabs) of one browser: they share localStorage and the hub that carries events between pages; each has its own sessionStorage. Both are loaded, then
// their timers run until nothing is waiting. Returns "A: ... / B: ..." (what each page logged).
static std::string two_windows(const char* script_a, const char* script_b, const char* address_a = "https://app.example/a.html", const char* address_b = "https://app.example/b.html",
                               bool same_tab = false) {
  TestAllocator a;
  std::string out;
  {
    FakeEnvironment env_a(a), env_b(a);
    env_b.shared_local = &env_a.local_hub;
    env_b.shared_hub = &env_a.hub;
    if (same_tab) {
      env_b.tab = env_a.tab;
    } else {
      env_b.tab = 2;
    }
    MediaEnvironment media;
    Page page_a(a, env_a, address_a, media, true);
    Page page_b(a, env_b, address_b, media, true);
    page_a.load((std::string("<html><body><script>") + script_a + "</script></body></html>").c_str());
    page_b.load((std::string("<html><body><script>") + script_b + "</script></body></html>").c_str());
    for (int i = 0; i < 400; ++i) {
      double due_a, due_b;
      const bool any_a = page_a.next_timer(&due_a), any_b = page_b.next_timer(&due_b);
      if (!any_a && !any_b) break;
      double due = any_a && (!any_b || due_a < due_b) ? due_a : due_b;
      if (due > env_a.clock) env_a.clock = static_cast<uint64_t>(due);
      env_b.clock = env_a.clock;
      page_a.run_due_timers(env_a.clock);
      page_b.run_due_timers(env_b.clock);
    }
    auto flat = [](Page& page) {
      std::string log(page.log().data(), page.log().size());
      if (!log.empty() && log.back() == '\n') log.pop_back();
      for (size_t p = 0; (p = log.find("\n", p)) != std::string::npos; ) { log.replace(p, 1, " | "); p += 3; }
      return log;
    };
    out = "A: " + flat(page_a) + " / B: " + flat(page_b);
  }
  if (a.live != 0) {
    printf("   leak (%d)\n", a.live);
    ++g_failed;
  }
  return out;
}

static bool windows_are(const char* script_a, const char* script_b, const char* expected, bool same_tab = false) {
  const std::string got = two_windows(script_a, script_b, "https://app.example/a.html", "https://app.example/b.html", same_tab);
  if (got != expected) {
    printf("   A: %s\n   B: %s\n   gives   %s\n   expects %s\n", script_a, script_b, got.c_str(), expected);
    return false;
  }
  return true;
}

static void test_storage() {
  // basics
  CHECK(js("", "localStorage.setItem('a', 1); localStorage.b = 'two'; console.log(localStorage.getItem('a'), localStorage.a, localStorage.length, localStorage.key(1), localStorage.nothing, Object.keys(localStorage).join()); delete localStorage.a; localStorage.removeItem('b'); console.log(localStorage.length); localStorage.clear(); console.log(localStorage.getItem('x'))", "1 1 2 b undefined a,b | 0 | null"));
  CHECK(js("", "sessionStorage.setItem('s', 'v'); console.log(sessionStorage.getItem('s'), localStorage.getItem('s'), sessionStorage.length, typeof sessionStorage.setItem, sessionStorage instanceof Storage, localStorage === sessionStorage)", "v null 1 function true false"));
  CHECK(js("", "localStorage.setItem('k', undefined); localStorage.setItem(5, {}); console.log(localStorage.k, localStorage[5], localStorage.getItem(5)); try { localStorage.setItem('only') } catch (e) { console.log(e.name) }", "undefined [object Object] [object Object] | TypeError"));
  CHECK(js("", "var big = new Array(1024 * 1024).join('x'); try { for (var i = 0; i < 20; i++) localStorage.setItem('k' + i, big) } catch (e) { console.log(e.name, e.code, i >= 4) }", "QuotaExceededError 22 true"));
  // storage is kept apart per origin, and shared by the windows of one
  {
    TestAllocator a;
    {
      FakeEnvironment env(a);
      MediaEnvironment media;
      Page one(a, env, "https://one.example/p", media, true);
      Page two(a, env, "https://two.example/p", media, true);
      Page one_again(a, env, "https://one.example/q", media, true);
      one.load("<script>localStorage.setItem('who', 'one'); sessionStorage.setItem('s', '1')</script>");
      two.load("<script>console.log(localStorage.getItem('who'), sessionStorage.getItem('s'))</script>");
      one_again.load("<script>console.log(localStorage.getItem('who'), sessionStorage.getItem('s'))</script>");
      CHECK(std::string(two.log().data(), two.log().size()) == "null null\n");
      CHECK(std::string(one_again.log().data(), one_again.log().size()) == "one 1\n");
    }
    CHECK(a.live == 0);
  }
  CHECK(windows_are("localStorage.setItem('shared', 'from A')", "console.log(localStorage.getItem('shared'), sessionStorage.getItem('shared'))", "A:  / B: from A null"));
  // storage events reach the other windows, not the one that made the change
  CHECK(windows_are("window.addEventListener('storage', function (e) { console.log('A got ' + e.key) }); localStorage.setItem('k', 'v1'); localStorage.setItem('k', 'v2'); localStorage.removeItem('k');",
                    "window.addEventListener('storage', function (e) { console.log(e.type, e.key, e.oldValue, e.newValue, e.url, e.storageArea === localStorage, e.bubbles) });",
                    "A:  / B: storage k null v1 https://app.example/a.html true false | storage k v1 v2 https://app.example/a.html true false | storage k v2 null https://app.example/a.html true false"));
  CHECK(windows_are("localStorage.setItem('a', '1'); localStorage.setItem('b', '2'); setTimeout(function () { localStorage.clear(); localStorage.clear(); }, 5);",
                    "window.onstorage = function (e) { console.log(e.key === null ? 'cleared' : e.key + '=' + e.newValue) };", "A:  / B: a=1 | b=2 | cleared"));
  CHECK(windows_are("localStorage.setItem('same', 'x'); localStorage.setItem('same', 'x');", "var n = 0; window.addEventListener('storage', function (e) { console.log(++n) });", "A:  / B: 1"));
  // sessionStorage events only reach windows of the same tab (frames); other tabs have storage of their own
  CHECK(windows_are("sessionStorage.setItem('t', 'A')", "window.addEventListener('storage', function () { console.log('NO') }); console.log(sessionStorage.getItem('t'))", "A:  / B: null"));
  CHECK(windows_are("setTimeout(function () { sessionStorage.setItem('t', 'A') }, 1)", "window.addEventListener('storage', function (e) { console.log(e.key, e.storageArea === sessionStorage, e.storageArea === localStorage) })", "A:  / B: t true false", true));
  // other origins hear nothing
  {
    const std::string got = [&] {
      TestAllocator a;
      std::string out;
      {
        FakeEnvironment env_a(a), env_b(a);
        env_b.shared_local = &env_a.local_hub;
        env_b.shared_hub = &env_a.hub;
        MediaEnvironment media;
        Page pa(a, env_a, "https://one.example/", media, true), pb(a, env_b, "https://two.example/", media, true);
        pa.load("<script>localStorage.setItem('x', 1)</script>");
        pb.load("<script>addEventListener('storage', function () { console.log('NO') })</script>");
        pb.run_due_timers(1e18);
        out = std::string(pb.log().data(), pb.log().size());
      }
      return out;
    }();
    CHECK(got.empty());
  }
}

static void test_cookies_web() {
  // public suffixes cannot be named by Domain; the host's own registrable domain can
  CHECK(async_is("document.cookie = 'a=1; domain=example'; document.cookie = 'b=2; domain=co.uk'; document.cookie = 'c=3; domain=app.example'; console.log(document.cookie);", "c=3", nullptr, "https://app.example/"));
  CHECK(async_is("document.cookie = 'a=1; domain=github.io; path=/'; document.cookie = 'b=2; domain=me.github.io; path=/'; console.log(document.cookie);", "b=2", nullptr, "https://me.github.io/"));
  // Cookie Store API
  CHECK(async_is("cookieStore.set('a', '1').then(function () { return cookieStore.set({ name: 'b', value: '2', path: '/', sameSite: 'lax' }) }).then(function () { return cookieStore.get('a') }).then(function (c) { console.log(c.name, c.value, c.path, c.secure, c.sameSite, c.partitioned); return cookieStore.getAll() }).then(function (l) { console.log(l.length, document.cookie) });",
                 "a 1 / true strict false | 2 a=1; b=2", nullptr, "https://app.example/dir/page.html"));
  CHECK(async_is("document.cookie = 'x=1; path=/'; document.cookie = 'y=2; path=/'; cookieStore.delete('x').then(function () { console.log(document.cookie); return cookieStore.get('x') }).then(function (c) { console.log(c); return cookieStore.getAll({ name: 'y' }) }).then(function (l) { console.log(l.length, l[0].value); return cookieStore.get('nothing') }).then(function (c) { console.log(c) });",
                 "y=2 | null | 1 2 | null", nullptr, "https://app.example/"));
  CHECK(async_is("cookieStore.set({ name: '__Host-id', value: 'v' }).then(function () { console.log(document.cookie); return cookieStore.set('bad;name', 'v') }).catch(function (e) { console.log(e.name); return cookieStore.set({ name: 'p', value: 'v', partitioned: true }) }).then(function () { return cookieStore.get('p') }).then(function (c) { console.log(c.partitioned, c.secure) });",
                 "__Host-id=v | TypeError | true true", nullptr, "https://app.example/"));
  CHECK(async_is("var seen = []; cookieStore.addEventListener('change', function (e) { seen.push(e.changed.length + ':' + e.deleted.length) }); cookieStore.set('q', '1').then(function () { return new Promise(function (r) { setTimeout(r, 600) }) }).then(function () { return cookieStore.delete('q') }).then(function () { return new Promise(function (r) { setTimeout(r, 600) }) }).then(function () { console.log(seen.join()) });",
                 "1:0,0:1", nullptr, "https://app.example/"));
  // Clear-Site-Data: "cookies" clears the origin's cookies
  CHECK(async_is("document.cookie = 'k=1; path=/'; console.log(document.cookie); fetch('/logout').then(function () { console.log(document.cookie === '' ? 'empty' : document.cookie) });", "k=1 | empty",
                 [](FakeEnvironment& env) { env.net.answers["GET https://app.example/logout"] = {200, "Clear-Site-Data: \"cookies\"\r\n", "bye"}; }, "https://app.example/"));
  // storage keeps what is written through the area and the quota counts keys too
  CHECK(js("", "localStorage.setItem('k', 'v'); console.log(localStorage.length, JSON.stringify(localStorage), 'k' in localStorage, localStorage.hasOwnProperty('k'), localStorage.getItem('toString'), typeof localStorage.toString)", "1 {\"k\":\"v\"} true true null function"));
}

// A page on a pretend browser with a real session history (the entries the Navigation API lists): `script` runs, the timers run, the moves the page asked for are
// carried out the way the browser would (Back / Forward within the document give the page a popstate), then `act` does what the user does.
static std::string nav_run(const char* script, const char* address, const std::function<void(FakeEnvironment&, Page&, SessionHistory&)>& act = nullptr,
                           const std::function<void(FakeEnvironment&)>& after = nullptr) {
  TestAllocator a;
  std::string out;
  {
    SessionHistory history(a);
    history.navigate(address, 1);
    FakeEnvironment env(a);
    env.sim = &history;
    MediaEnvironment media;
    Page page(a, env, address, media, true);
    auto pump = [&] {
      for (int i = 0; i < 20 && env.pending_delta; ++i) {
        const int d = env.pending_delta;
        env.pending_delta = 0;
        if (!history.can_go(d)) continue;
        history.go(d);
        const SessionHistory::Entry* e = history.current();
        page.traverse(StringView(e->address.view()), e->state.view(), e->has_state);
      }
    };
    auto run_timers = [&] {
      for (int i = 0; i < 100; ++i) {
        pump();
        double due;
        if (!page.next_timer(&due)) break;
        if (due > env.clock) env.clock = static_cast<uint64_t>(ceil(due));   // (up: a timer due at 1198.6 ms is not due at 1198)
        page.run_due_timers(env.clock);
      }
      pump();
    };
    page.load((std::string("<html><head><title>T</title></head><body><script>") + script + "</script></body></html>").c_str());
    run_timers();
    if (act) {
      act(env, page, history);
      run_timers();
    }
    out = std::string(page.log().data(), page.log().size());
    if (!out.empty() && out.back() == '\n') out.pop_back();
    for (size_t p = 0; (p = out.find("\n", p)) != std::string::npos;) {
      out.replace(p, 1, " | ");
      p += 3;
    }
    if (after) after(env);
  }
  if (a.live != 0) {
    printf("   (leaked %d allocation(s))\n", a.live);
    return out + " [leak]";
  }
  return out;
}

static bool nav_is(const char* script, const char* expected, const std::function<void(FakeEnvironment&, Page&, SessionHistory&)>& act = nullptr,
                   const std::function<void(FakeEnvironment&)>& after = nullptr) {
  const std::string got = nav_run(script, "https://app.example/p/start", act, after);
  if (got != expected) {
    printf("   %s\n   gives   %s\n   expects %s\n", script, got.c_str(), expected);
    return false;
  }
  return true;
}

static void test_navigation() {
  // an on<event> handler that returns false cancels the event
  CHECK(js("<a id=l href='#'>x</a>", "var l = document.getElementById('l'); l.onclick = function () { return false }; var e = new MouseEvent('click', { cancelable: true, bubbles: true }); l.dispatchEvent(e); console.log(e.defaultPrevented); l.onclick = function () { return 0 }; var f = new MouseEvent('click', { cancelable: true }); l.dispatchEvent(f); console.log(f.defaultPrevented)", "true | false"));
  // --- the lifecycle: pageshow after load, beforeunload asks, pagehide / unload say goodbye
  CHECK(js("", "addEventListener('load', function () { console.log('load', document.readyState) }); addEventListener('pageshow', function (e) { console.log('pageshow', e.persisted, e instanceof PageTransitionEvent) });", "load complete | pageshow false true"));
  {
    TestAllocator a;
    {
      FakeEnvironment env(a);
      MediaEnvironment media;
      auto asks = [&](const char* script) {
        Page page(a, env, "https://app.example/", media, true);
        page.load((std::string("<script>") + script + "</script>").c_str());
        return page.before_unload();
      };
      CHECK(!asks("1"));
      CHECK(asks("addEventListener('beforeunload', function (e) { e.preventDefault() })"));
      CHECK(asks("addEventListener('beforeunload', function (e) { e.returnValue = 'sure?' })"));
      CHECK(!asks("addEventListener('beforeunload', function (e) { e.returnValue = '' })"));
      CHECK(asks("onbeforeunload = function (e) { e.returnValue = 'x' }"));
      CHECK(!asks("addEventListener('beforeunload', function () { throw new Error('boom') })"));
      CHECK(asks("onbeforeunload = function () { return 'Really?' }"));
      CHECK(!asks("onbeforeunload = function () { }"));
      Page page(a, env, "https://app.example/", media, true);
      page.load("<script>document.addEventListener('visibilitychange', function () { console.log('visibilitychange', document.visibilityState, document.hidden) }); addEventListener('pagehide', function (e) { console.log('pagehide', e.persisted, document.visibilityState) }); addEventListener('unload', function () { console.log('unload') }); console.log(document.visibilityState, document.hidden)</script>");
      page.unload();
      CHECK(std::string(page.log().data(), page.log().size()) == "visible false\nvisibilitychange hidden true\npagehide false hidden\nunload\n");
    }
    // Page Visibility: the host says the page is in the background / shown again
    {
      FakeEnvironment env(a);
      MediaEnvironment media;
      Page page(a, env, "https://app.example/", media, true);
      page.load("<script>document.addEventListener('visibilitychange', function () { console.log('vc', document.visibilityState, document.hidden) }); "
                "requestAnimationFrame(function () { console.log('raf1') });</script>");
      page.set_visible(false);
      page.set_visible(false);   // (no change: no event)
      page.run_due_timers(1e12);
      page.set_visible(true);
      page.run_due_timers(2e12);
      CHECK(std::string(page.log().data(), page.log().size()) == "vc hidden true\nvc visible false\nraf1\n");
    }
    CHECK(js("", "document.onvisibilitychange = function (e) { console.log('on', e.type, e.bubbles) }; document.dispatchEvent(new Event('visibilitychange', { bubbles: true }))", "on visibilitychange true"));
    {
      FakeEnvironment env(a);
      MediaEnvironment media;
      Page page(a, env, "https://app.example/", media, true);
      page.set_visible(false);   // (a tab opened in the background)
      page.load("<script>console.log(document.visibilityState, document.hidden); var id = requestAnimationFrame(function () { console.log('never') }); requestAnimationFrame(function () { console.log('shown') }); cancelAnimationFrame(id);"
                "document.addEventListener('visibilitychange', function () { console.log('vc', document.visibilityState) })</script>");
      page.run_due_timers(1e12);
      page.set_visible(true);
      page.run_due_timers(2e12);
      CHECK(std::string(page.log().data(), page.log().size()) == "hidden true\nvc visible\nshown\n");
    }
    CHECK(a.live == 0);
  }
  // --- scrollRestoration, the referrer
  {
    TestAllocator a;
    {
      FakeEnvironment env(a);
      MediaEnvironment media;
      Page page(a, env, "https://app.example/", media, true);
      page.set_referrer("https://other.example/from");
      page.load("<script>console.log(history.scrollRestoration, document.referrer); history.scrollRestoration = 'bogus'; console.log(history.scrollRestoration); history.scrollRestoration = 'manual'; console.log(history.scrollRestoration)</script>");
      CHECK(std::string(page.log().data(), page.log().size()) == "auto https://other.example/from\nauto\nmanual\n");
      CHECK(page.scroll_restoration_manual());
    }
    CHECK(a.live == 0);
  }
  // --- <meta http-equiv=refresh>
  {
    TestAllocator a;
    {
      FakeEnvironment env(a);
      MediaEnvironment media;
      auto refresh = [&](const char* content, const char* expected) {
        Page page(a, env, "https://app.example/dir/page", media, true);
        page.load((std::string("<meta http-equiv=refresh content=\"") + content + "\">").c_str());
        double seconds = -1;
        String target(a);
        const bool found = page.meta_refresh(&seconds, &target);
        std::string got = found ? std::to_string(static_cast<int>(seconds)) + " " + std::string(target.c_str()) : "none";
        if (got != expected) {
          printf("   refresh \"%s\" gives %s, expects %s\n", content, got.c_str(), expected);
          return false;
        }
        return true;
      };
      CHECK(refresh("5", "5 https://app.example/dir/page"));
      CHECK(refresh("0; url=/next", "0 https://app.example/next"));
      CHECK(refresh("3;URL='next?x=1'", "3 https://app.example/dir/next?x=1"));
      CHECK(refresh("2, https://other.example/", "2 https://other.example/"));
      CHECK(refresh(" 10 ; url = a.html", "10 https://app.example/dir/a.html"));
      CHECK(refresh("soon", "none"));
      CHECK(refresh("5x; url=/a", "none"));
    }
    CHECK(a.live == 0);
  }
  // --- where the page scrolls to: the fragment, scrollIntoView()
  {
    TestAllocator a;
    {
      FakeEnvironment env(a);
      MediaEnvironment media;
      font::FontSet fonts(a);
      fonts.add_bundled_fonts();
      auto scroll_for = [&](const char* address, const char* script) {
        Page page(a, env, address, media, true);
        page.load((std::string("<body style='margin:0'><div style='height:1000px'></div><h1 id=t style='margin:0'>x</h1><div style='height:500px'></div><a name=old>y</a><script>") + script + "</script>").c_str());
        PagePicture picture(a);
        CHECK(page.render_picture(&picture, fonts));
        return asked_row(page);
      };
      const int32_t t = scroll_for("https://app.example/p#t", "");
      CHECK(t >= 1000 && t < 1010);
      CHECK(scroll_for("https://app.example/p#%74", "") == t);
      const int32_t old = scroll_for("https://app.example/p#old", "");
      CHECK(old >= 1500);
      CHECK(scroll_for("https://app.example/p#nothing", "") == -1);
      CHECK(scroll_for("https://app.example/p", "") == -1);
      CHECK(scroll_for("https://app.example/p#top", "") == 0);
      CHECK(scroll_for("https://app.example/p#", "") == 0);
      CHECK(scroll_for("https://app.example/p", "document.getElementById('t').scrollIntoView()") == t);
      // changing the fragment from script scrolls too
      Page page(a, env, "https://app.example/p", media, true);
      page.load("<body style='margin:0'><div style='height:1000px'></div><h1 id=t style='margin:0'>x</h1><script>location.hash = '#t'</script>");
      PagePicture picture(a);
      CHECK(page.render_picture(&picture, fonts));
      CHECK(asked_row(page) == t);
      CHECK(asked_row(page) == -1);
    }
    CHECK(a.live == 0);
  }
  // --- IntersectionObserver, geometry and scrolling
  {
    TestAllocator a;
    {
      FakeEnvironment env(a);
      MediaEnvironment media;
      media.width = 400;
      media.height = 300;
      font::FontSet fonts(a);
      fonts.add_bundled_fonts();
      auto watch = [&](const std::string& script, const std::vector<int32_t>& scrolls) {
        Page page(a, env, "https://app.example/", media, true);
        page.load((std::string("<body style='margin:0'><div style='height:1000px'></div><div id=t style='height:100px;width:200px'>x</div><div id=c style='height:200px;overflow:hidden;width:100px'><div id=in style='height:50px;margin-top:400px'>y</div></div><div style='height:1500px'></div><script>") + script + "</script>").c_str());
        PagePicture picture(a);
        CHECK(page.render_picture(&picture, fonts));
        page.run_due_timers(1e12);
        for (int32_t y : scrolls) {
          page.set_scroll({0, y});
          page.run_due_timers(1e12);
        }
        return std::string(page.log().data(), page.log().size());
      };
      const std::string fmt = "var t = document.getElementById('t'); var show = function (es) { es.forEach(function (e) { console.log(e.target.id, e.isIntersecting, e.intersectionRatio, Math.round(e.boundingClientRect.top), Math.round(e.intersectionRect.height)) }) };";
      // observed from far away: first a "not intersecting" entry, then in view, then out again; scrollY follows
      CHECK(watch(fmt + "new IntersectionObserver(show).observe(t); addEventListener('scroll', function () { console.log('scroll', scrollY) })", {800, 0}) ==
            "t false 0 1000 0\nscroll 800\nt true 1 200 100\nscroll 0\nt false 0 1000 0\n");
      // thresholds: only when a threshold is crossed; the ratio is the visible part (half of the 100px box: 50px visible at scroll 650 -> 950..1250 sees 1000..1100? no, scroll 700 shows the top 0..)
      CHECK(watch(fmt + "new IntersectionObserver(show, { threshold: [0, 0.5, 1] }).observe(t)", {750, 760, 850, 1000}) ==
            "t false 0 1000 0\nt true 0.5 250 50\nt true 1 150 100\n");
      // rootMargin makes the root bigger; a root element clips; unobserve / disconnect stop it
      CHECK(watch(fmt + "new IntersectionObserver(show, { rootMargin: '100px 0px' }).observe(t)", {650}) == "t false 0 1000 0\nt true 0.5 350 50\n");
      CHECK(watch(fmt + "var o = new IntersectionObserver(function (es) { show(es); o.disconnect() }); o.observe(t)", {800}) == "t false 0 1000 0\n");
      // an element clipped by an ancestor with overflow:hidden is not seen even when it is within the viewport
      CHECK(watch(fmt + "new IntersectionObserver(show).observe(document.getElementById('in'))", {1250}) == "in false 0 1500 0\n");
      CHECK(watch("addEventListener('scroll', function () { var r = document.getElementById('t').getBoundingClientRect(); console.log(r.top, r.height, r.width, document.getElementById('t').offsetHeight, scrollY) })", {900}) == "100 100 200 100 900\n");
      // takeRecords, options and errors
      CHECK(watch("var o = new IntersectionObserver(function () {}, { root: document.body, rootMargin: '10px', threshold: 1 }); console.log(o.root === document.body, o.rootMargin, o.thresholds.join()); o = new IntersectionObserver(function () {}, { rootMargin: '1% 2px 3px' }); console.log(o.rootMargin);"
                  "try { new IntersectionObserver(function () {}, { threshold: 2 }) } catch (e) { console.log(e.name) } try { new IntersectionObserver(function () {}, { rootMargin: '5' }) } catch (e) { console.log(e.name) } try { new IntersectionObserver(1) } catch (e) { console.log(e.name) }"
                  "try { o.observe(5) } catch (e) { console.log(e.name) } var t = document.getElementById('t'); o.observe(t); o.observe(t); console.log(o.takeRecords().length); o.disconnect()", {}) ==
            "true 10px 10px 10px 10px 1\n1% 2px 3px 2px\nRangeError\nSyntaxError\nTypeError\nTypeError\n0\n");
    }
    CHECK(a.live == 0);
  }
  // --- document.elementFromPoint / elementsFromPoint: what the last picture shows under a viewport point, as a click would find it
  {
    TestAllocator a;
    {
      FakeEnvironment env(a);
      MediaEnvironment media;
      media.width = 400;
      media.height = 300;
      font::FontSet fonts(a);
      fonts.add_bundled_fonts();
      auto probe = [&](const std::string& script, int32_t scroll) {
        Page page(a, env, "https://app.example/", media, true);
        page.load((std::string("<body style='margin:0'><div id=sp style='height:2000px'></div>"
                               "<div id=a style='position:absolute;left:0;top:0;width:100px;height:100px;background:red'><span id=s>hello</span></div>"
                               "<div id=b style='position:absolute;left:50px;top:50px;width:100px;height:100px'></div>"
                               "<div id=n style='position:absolute;left:200px;top:0;width:100px;height:100px'></div>"
                               "<div id=pe style='position:absolute;left:200px;top:0;width:100px;height:100px;pointer-events:none'></div>"
                               "<div id=v style='position:absolute;left:200px;top:0;width:50px;height:50px;visibility:hidden'></div>"
                               "<div id=c style='position:absolute;left:0;top:150px;width:100px;height:50px;overflow:hidden'><div id=cin style='margin-top:30px;height:50px'></div></div>"
                               "<div id=t style='position:absolute;left:0;top:400px;width:100px;height:100px;transform:translateX(200px)'></div>"
                               "<script>var at = function (x, y) { var e = document.elementFromPoint(x, y); return e ? (e.id || e.tagName) : 'null' };"
                               "var all = function (x, y) { return document.elementsFromPoint(x, y).map(function (e) { return e.id || e.tagName }).join(' ') };"
                               "addEventListener('scroll', function () {") + script + "})</script>").c_str());
        PagePicture picture(a);
        CHECK(page.render_picture(&picture, fonts));
        page.run_due_timers(1e12);
        page.set_scroll({0, scroll});
        page.run_due_timers(1e12);
        return std::string(page.log().data(), page.log().size());
      };
      // the topmost box, front to back with the ancestors and the root last; text answers for its element
      CHECK(probe("console.log(at(60, 60), at(20, 60), at(5, 5)); console.log(all(60, 60))", 1) == "b a s\nb a sp BODY HTML\n");
      // pointer-events: none and visibility: hidden let the point through; a clip hides what sticks out of it; a transform moves what can be hit
      CHECK(probe("console.log(at(210, 10), at(10, 160), at(10, 190), at(10, 205))", 1) == "n c cin sp\n");
      // (scrolled: viewport y 0..99 is page y 400..499, where the translated box is; its untransformed place is not)
      CHECK(probe("console.log(at(250, 50), at(50, 50))", 400) == "t sp\n");
      // outside the viewport: null and []; an element removed since the picture was painted is not answered
      CHECK(probe("console.log(at(-1, 5), at(5, 300), at(400, 5), at(NaN, 1), all(-5, -5).length); document.getElementById('b').remove(); console.log(at(60, 60))", 1) ==
            "null null null null 0\na\n");
      // only the root under an empty spot
      CHECK(probe("console.log(all(350, 250))", 1) == "sp BODY HTML\n");
    }
    CHECK(a.live == 0);
  }
  // --- ResizeObserver
  {
    TestAllocator a;
    {
      FakeEnvironment env(a);
      MediaEnvironment media;
      media.width = 400;
      media.height = 300;
      font::FontSet fonts(a);
      fonts.add_bundled_fonts();
      // the page is drawn, then a scroll event changes it and it is drawn again
      auto watch = [&](const std::string& script) {
        Page page(a, env, "https://app.example/", media, true);
        page.load((std::string("<body style='margin:0'><div style='height:2000px'><div id=t style='width:200px;height:100px;padding:10px;border:5px solid'>x</div><div id=h style='display:none'>y</div></div><script>") + script + "</script>").c_str());
        PagePicture picture(a);
        CHECK(page.render_picture(&picture, fonts));
        page.run_due_timers(1e12);
        page.set_scroll({0, 10});
        CHECK(page.render_picture(&picture, fonts));
        page.run_due_timers(2e12);
        return std::string(page.log().data(), page.log().size());
      };
      const std::string pre = "var t = document.getElementById('t'); var show = function (es) { es.forEach(function (e) { console.log(e.target.id, e.contentRect.width, e.contentRect.height, e.contentRect.left, e.contentRect.top, e.contentBoxSize[0].inlineSize, e.contentBoxSize[0].blockSize, e.borderBoxSize[0].inlineSize, e.borderBoxSize[0].blockSize) }) };";
      // told once at the start, and again when it changes; content and border boxes differ by the padding and border
      CHECK(watch(pre + "new ResizeObserver(show).observe(t); addEventListener('scroll', function () { t.style.width = '300px' })") ==
            "t 200 100 10 10 200 100 230 130\nt 300 100 10 10 300 100 330 130\n");
      // border-box: only a change of the border box counts
      CHECK(watch(pre + "new ResizeObserver(function (es) { console.log(es[0].borderBoxSize[0].inlineSize) }).observe(t, { box: 'border-box' }); addEventListener('scroll', function () { t.style.paddingLeft = '20px' })") == "230\n240\n");
      // an element without a box is 0 x 0 and is not told; it is told when it goes away
      CHECK(watch(pre + "var h = document.getElementById('h'); new ResizeObserver(show).observe(h); addEventListener('scroll', function () { h.style.display = 'block'; h.style.height = '30px' })") ==
            "h 400 30 0 0 400 30 400 30\n");
      CHECK(watch(pre + "var o = new ResizeObserver(show); o.observe(t); o.unobserve(t); addEventListener('scroll', function () { t.style.width = '300px' })") == "");
      CHECK(watch(pre + "var o = new ResizeObserver(function (es) { show(es); o.disconnect() }); o.observe(t); addEventListener('scroll', function () { t.style.width = '300px' })") == "t 200 100 10 10 200 100 230 130\n");
      CHECK(watch("var o = new ResizeObserver(function () {}); console.log(String(o), typeof ResizeObserverEntry, typeof ResizeObserverSize);"
                  "try { new ResizeObserver() } catch (e) { console.log(e.name) } try { new ResizeObserver(1) } catch (e) { console.log(e.name) } try { o.observe(5) } catch (e) { console.log(e.name) }"
                  "try { o.observe(document.body, { box: 'padding-box' }) } catch (e) { console.log(e.name) } try { ResizeObserver(function () {}) } catch (e) { console.log(e.name) } o.observe(document.body, { box: 'device-pixel-content-box' }); o.observe(document.body); o.disconnect()") ==
            "[object ResizeObserver] function function\nTypeError\nTypeError\nTypeError\nTypeError\nTypeError\n");
    }
    CHECK(a.live == 0);
  }
  // --- requestAnimationFrame: frames, time stamps, order, cancelling
  {
    TestAllocator a;
    {
      FakeEnvironment env(a);
      MediaEnvironment media;
      Page page(a, env, "http://example.com/", media, true);
      page.load("<script>var log = []; var stamps = [];"
                "var a = requestAnimationFrame(function (t) { stamps.push(t); log.push('a'); requestAnimationFrame(function () { log.push('a2') }); cancelAnimationFrame(c) });"
                "var b = requestAnimationFrame(function (t) { stamps.push(t); log.push('b'); throw new Error('boom') });"
                "var c = requestAnimationFrame(function () { log.push('NO') });"
                "var d = requestAnimationFrame(function (t) { stamps.push(t); log.push('d'); requestAnimationFrame(report) });"
                "var e = requestAnimationFrame(function () { log.push('NO2') }); cancelAnimationFrame(e); cancelAnimationFrame(99999); cancelAnimationFrame('x'); cancelAnimationFrame();"
                "console.log(a > 0, b > a, c > b, typeof a);"
                "try { requestAnimationFrame() } catch (x) { console.log(x.name) } try { requestAnimationFrame('f') } catch (x) { console.log(x.name) }"
                "function report() { console.log(log.join(), stamps.length, stamps[0] === stamps[1] && stamps[1] === stamps[2], typeof stamps[0], stamps[0] >= 0 && stamps[0] <= performance.now()) }</script>");
      page.run_due_timers(env.clock + 20);   // the first frame: a, b (which throws), d; a2 waits for the next one
      page.run_due_timers(env.clock + 20);
      page.run_due_timers(env.clock + 40);   // the second frame
      page.run_due_timers(env.clock + 60);   // (the error b threw is thrown again as a timer)
      double due;
      CHECK(!page.next_timer(&due));
      const std::string log(page.log().data(), page.log().size());
      // (the error is reported as the task that threw it ends, before the next frame: HTML reports an exception when its task ends)
      CHECK(log == "true true true number\nTypeError\nTypeError\nscript error: Error: boom\na,b,d,a2 3 true number true\n");
      CHECK(page.errors() >= 1);
    }
    CHECK(a.live == 0);
  }
  // --- window.open(), window.close()
  CHECK(nav_is("var w = open('/popup', 'pop'); console.log(typeof w, w.closed, w.name); console.log(open('/n', '_blank', 'noopener') === null, open('about:blank') === null); w.close(); console.log(w.closed); close();", "object false pop | true true | true",
               nullptr, [](FakeEnvironment& env) {
                 CHECK(env.opens.size() == 2);
                 if (env.opens.size() == 2) CHECK(env.opens[0] == "https://app.example/popup [pop]" && env.opens[1] == "https://app.example/n [_blank] noopener");
                 CHECK(env.closes == 1);
               }));
  CHECK(nav_is("var r = open('/self', '_self'); console.log(r === window)", "true", nullptr, [](FakeEnvironment& env) { CHECK(env.opens.empty()); CHECK(env.navigations.size() == 1); }));
  // --- the Navigation API
  CHECK(nav_is("console.log(navigation.entries().length, navigation.currentEntry.url, navigation.currentEntry.index, navigation.canGoBack, navigation.canGoForward, navigation instanceof EventTarget, navigation.transition);"
               "history.pushState({ a: 1 }, '', '/p/two'); var es = navigation.entries(); console.log(es.length, navigation.currentEntry.url, navigation.currentEntry.index, navigation.canGoBack, navigation.canGoForward, es[0].key !== es[1].key, es[0].sameDocument, es[1].id !== es[0].id);",
               "1 https://app.example/p/start 0 false false true null | 2 https://app.example/p/two 1 true false true true true"));
  CHECK(nav_is("navigation.addEventListener('navigate', function (e) { console.log(e.type, e.navigationType, e.canIntercept, e.destination.url, e.hashChange, e.userInitiated, e instanceof NavigateEvent); e.intercept({ handler: function () { console.log('handler'); return new Promise(function (r) { setTimeout(r, 10) }) } }) });"
               "navigation.addEventListener('currententrychange', function (e) { console.log('change', e.navigationType, e.from.url) });"
               "navigation.addEventListener('navigatesuccess', function () { console.log('success', location.pathname, navigation.transition) });"
               "var r = navigation.navigate('/p/next', { state: { n: 1 } }); console.log(navigation.transition === null);"
               "r.committed.then(function (en) { console.log('committed', en.url, JSON.stringify(en.getState())) }); r.finished.then(function (en) { console.log('finished', en.url, navigation.entries().length) });",
               "navigate push true https://app.example/p/next false false true | change push https://app.example/p/start | false | handler | committed https://app.example/p/next {\"n\":1} | success /p/next null | finished https://app.example/p/next 2"));
  CHECK(nav_is("navigation.onnavigate = function (e) { e.preventDefault() }; navigation.addEventListener('navigateerror', function (e) { console.log('error', e.error.name) });"
               "navigation.navigate('/p/x').committed.catch(function (err) { console.log(err.name, location.pathname, navigation.entries().length) });",
               "error AbortError | AbortError /p/start 1"));
  CHECK(nav_is("navigation.onnavigate = function (e) { e.intercept({ handler: function () { throw new Error('nope') } }) }; navigation.onnavigateerror = function (e) { console.log('navigateerror', e.error.message) };"
               "navigation.navigate('/p/y').finished.catch(function (err) { console.log('rejected', err.message, location.pathname) });",
               "navigateerror nope | rejected nope /p/y"));
  // fragment navigation is a same-document navigation without intercepting
  CHECK(nav_is("navigation.onnavigate = function (e) { console.log(e.navigationType, e.hashChange, e.destination.sameDocument, e.canIntercept) }; navigation.onnavigatesuccess = function () { console.log('success', location.hash) };"
               "navigation.navigate('#frag').finished.then(function (en) { console.log(en.url, navigation.entries().length) });",
               "push true true true | success #frag | https://app.example/p/start#frag 2"));
  CHECK(nav_is("navigation.onnavigate = function (e) { console.log('nav', e.navigationType, e.destination.url, e.canIntercept, e.destination.sameDocument, e.destination.index, e.userInitiated) };"
               "history.pushState(1, '', '/p/b'); history.pushState(2, '', '/p/c'); console.log(navigation.entries().length);"
               "navigation.back().finished.then(function (en) { console.log('back done', en.url, location.pathname, history.state, navigation.currentEntry.index, navigation.canGoForward) });",
               "nav push https://app.example/p/b true true -1 false | nav push https://app.example/p/c true true -1 false | 3 | nav traverse https://app.example/p/b true true 1 false | back done https://app.example/p/b /p/b 1 1 true"));
  CHECK(nav_is("history.pushState(1, '', '/p/b'); var first = navigation.entries()[0];"
               "navigation.traverseTo(first.key).finished.then(function (en) { console.log('at', en.url, en.index); return navigation.traverseTo('nope').finished }).catch(function (e) { console.log(e.name); return navigation.back().finished }).catch(function (e) { console.log('no back', e.name) });",
               "at https://app.example/p/start 0 | InvalidStateError | no back InvalidStateError"));
  CHECK(nav_is("navigation.back().finished.catch(function (e) { console.log(e.name) }); navigation.forward().finished.catch(function (e) { console.log(e.name) });", "InvalidStateError | InvalidStateError"));
  // the user presses Back: the page hears of it
  CHECK(nav_is("history.pushState('s', '', '/p/b'); navigation.onnavigate = function (e) { console.log('nav', e.navigationType, e.userInitiated, e.canIntercept, e.cancelable) }; navigation.oncurrententrychange = function (e) { console.log('change', e.navigationType, e.from.url) }; navigation.onnavigatesuccess = function () { console.log('success', navigation.currentEntry.url) };",
               "nav traverse true true false | change traverse https://app.example/p/b | success https://app.example/p/start",
               [](FakeEnvironment&, Page& page, SessionHistory& h) {
                 h.go(-1);
                 page.traverse(StringView(h.current()->address.view()), StringView(), false);
               }));
  // state of an entry, kept apart from history.state
  CHECK(nav_is("navigation.updateCurrentEntry({ state: { k: [1, 2] } }); console.log(JSON.stringify(navigation.currentEntry.getState()), history.state);"
               "navigation.oncurrententrychange = function (e) { console.log('change', e.navigationType, e.from === navigation.currentEntry) }; navigation.updateCurrentEntry({ state: 5 }); console.log(navigation.currentEntry.getState());"
               "history.pushState('h', '', '/p/z'); console.log(navigation.currentEntry.getState(), navigation.entries()[0].getState());"
               "try { navigation.updateCurrentEntry({}) } catch (e) { console.log(e.name) }",
               "{\"k\":[1,2]} null | change null true | 5 | change push false | undefined 5 | TypeError"));
  // entries that are forgotten say so
  CHECK(nav_is("history.pushState(0, '', '/p/b'); history.pushState(0, '', '/p/c'); var c = navigation.currentEntry; c.ondispose = function () { console.log('disposed', c.url, c.index) };"
               "history.back(); setTimeout(function () { history.pushState(0, '', '/p/d'); console.log(navigation.entries().length, navigation.entries().map(function (e) { return e.url.slice(-1) }).join('')) }, 5);",
               "disposed https://app.example/p/c -1 | 3 tbd"));
  // location.assign() is a navigation the page can see and stop; one nobody stops goes to the browser
  CHECK(nav_is("navigation.onnavigate = function (e) { console.log(e.navigationType, e.canIntercept, e.destination.sameDocument) }; location.assign('/p/other'); location.replace('/p/third');", "push true false | replace true false",
               nullptr, [](FakeEnvironment& env) { CHECK(env.navigations.size() == 2); }));
  CHECK(nav_is("navigation.onnavigate = function (e) { e.preventDefault() }; location.assign('/p/other'); console.log('stayed');", "stayed", nullptr, [](FakeEnvironment& env) { CHECK(env.navigations.empty()); }));
  CHECK(nav_is("navigation.onnavigate = function (e) { if (e.canIntercept) e.intercept({ handler: function () { console.log('intercepted', e.destination.url) } }) }; location.assign('/p/spa'); setTimeout(function () { console.log(location.pathname, navigation.entries().length) }, 5);",
               "intercepted https://app.example/p/spa | /p/spa 2", nullptr, [](FakeEnvironment& env) { CHECK(env.navigations.empty()); }));
  // other origins' entries are not listed
  CHECK(nav_is("console.log(navigation.entries().length)", "1"));
  CHECK(nav_is("navigation.navigate('https://elsewhere.example/').committed.catch(function () {}); console.log(typeof navigation.navigate('/p/q', { history: 'replace' }).finished, navigation.entries().length);"
               "try { navigation.navigate('/p/q', { history: 'bogus' }) } catch (e) { console.log(e.name) }", "object 1 | TypeError", nullptr, [](FakeEnvironment& env) { CHECK(env.navigations.size() == 2 && env.navigations[0] == "https://elsewhere.example/" && env.navigations[1] == "https://app.example/p/q (replace)"); }));
  // history.back() and friends go through the same machinery
  CHECK(nav_is("history.pushState(0, '', '/p/b'); navigation.onnavigate = function (e) { console.log('nav', e.navigationType, e.destination.url); }; navigation.onnavigatesuccess = function () { console.log('done', location.pathname) }; history.back();",
               "nav traverse https://app.example/p/start | done /p/start"));
  CHECK(nav_is("history.pushState(0, '', '/p/b'); navigation.onnavigate = function (e) { e.preventDefault(); console.log('stopped') }; history.back(); setTimeout(function () { console.log(location.pathname) }, 5)", "stopped | /p/b"));
}

// A page with `head_script` in its <head> and `body` as its body, on the fake browser; `act` plays the user (clicks and keys), then the timers run.
static std::string clip_run(const char* body, const char* head_script, const std::function<void(FakeEnvironment&, Page&)>& act = nullptr, const char* address = "https://app.example/p",
                            const std::function<void(FakeEnvironment&)>& setup = nullptr, const std::function<void(FakeEnvironment&)>& after = nullptr) {
  TestAllocator a;
  std::string out;
  {
    FakeEnvironment env(a);
    if (setup) setup(env);
    MediaEnvironment media;
    Page page(a, env, address, media, true);
    auto run_timers = [&](bool all) {
      for (int i = 0; i < 100; ++i) {
        double due;
        if (!page.next_timer(&due) || (!all && due > env.clock)) break;
        if (due > env.clock) env.clock = static_cast<uint64_t>(ceil(due));   // (up: a timer due at 1198.6 ms is not due at 1198)
        page.run_due_timers(env.clock);
      }
    };
    page.load((std::string("<html><head><script>") + head_script + "</script></head><body>" + body + "</body></html>").c_str());
    run_timers(false);   // (what is due now: promises, zero delay timers)
    if (act) act(env, page);
    run_timers(true);
    out = std::string(page.log().data(), page.log().size());
    if (!out.empty() && out.back() == '\n') out.pop_back();
    for (size_t p = 0; (p = out.find("\n", p)) != std::string::npos;) {
      out.replace(p, 1, " | ");
      p += 3;
    }
    if (after) after(env);
  }
  if (a.live != 0) return out + " [leak]";
  return out;
}

static bool clip_is(const char* body, const char* script, const char* expected, const std::function<void(FakeEnvironment&, Page&)>& act = nullptr, const char* address = "https://app.example/p",
                    const std::function<void(FakeEnvironment&)>& setup = nullptr, const std::function<void(FakeEnvironment&)>& after = nullptr) {
  const std::string got = clip_run(body, script, act, address, setup, after);
  if (got != expected) {
    printf("   %s\n   gives   %s\n   expects %s\n", script, got.c_str(), expected);
    return false;
  }
  return true;
}

static void test_clipboard() {
  const auto click_button = [](FakeEnvironment&, Page& page) { page.click(page.document().element_by_id("b")->serial, 1, 1); };
  const auto ctrl = [](Page& page, char c) { page.key(Page::FormKey::Character, c, 2); };
  // where it exists, and what it asks for
  CHECK(clip_is("", "console.log(typeof navigator.clipboard, isSecureContext, typeof ClipboardItem, typeof Clipboard)", "object true function function"));
  CHECK(clip_is("", "console.log(typeof navigator.clipboard, isSecureContext)", "undefined false", nullptr, "http://example.com/"));
  CHECK(clip_is("", "console.log(typeof navigator.clipboard, isSecureContext)", "object true", nullptr, "http://localhost:8080/"));
  CHECK(clip_is("<button id=b>x</button>", "addEventListener('load', function () { var s; navigator.permissions.query({ name: 'clipboard-read' }).then(function (p) { s = p; console.log(p.state) }); navigator.permissions.query({ name: 'clipboard-write' }).then(function (p) { console.log(p.state) });"
                "console.log(navigator.userActivation.hasBeenActive, navigator.userActivation.isActive);"
                "document.getElementById('b').addEventListener('click', function () { console.log(navigator.userActivation.hasBeenActive, navigator.userActivation.isActive, s.state) }) });",
                "false false | prompt | granted | true true granted", click_button));
  // text
  CHECK(clip_is("<button id=b>x</button>", "navigator.clipboard.writeText('héllo').then(function () { console.log('written') });"
                "addEventListener('load', function () { document.getElementById('b').onclick = function () { navigator.clipboard.readText().then(function (t) { console.log('read', t) }) } });"
                "navigator.clipboard.readText().catch(function (e) { console.log(e.name, e instanceof DOMException) });"
                "navigator.clipboard.writeText().catch(function (e) { console.log(e.name) });",
                "written | NotAllowedError true | TypeError | read héllo", click_button, "https://app.example/p", nullptr, [](FakeEnvironment& env) { CHECK(env.clip == "h\xC3\xA9llo"); }));
  CHECK(clip_is("", "navigator.clipboard.writeText('x').then(function () { return navigator.clipboard.writeText('') }).then(function () { console.log('cleared') })", "cleared", nullptr, "https://app.example/p",
                nullptr, [](FakeEnvironment& env) { CHECK(env.clip.empty()); }));
  // items: text and html together, a picture, and the checks
  CHECK(clip_is("<button id=b>x</button>",
                "var png = new Uint8Array([137, 80, 78, 71, 13, 10, 26, 10, 0, 255, 128, 7]);"
                "navigator.clipboard.write([new ClipboardItem({ 'text/plain': 'plain', 'text/html': new Blob(['<b>rich</b>'], { type: 'text/html' }) }, { presentationStyle: 'inline' })])"
                ".then(function () { return navigator.clipboard.write([new ClipboardItem({ 'image/png': Promise.resolve(new Blob([png], { type: 'image/png' })) })]) }).then(function () { console.log('wrote picture') });"
                "addEventListener('load', function () { document.getElementById('b').onclick = function () { navigator.clipboard.read().then(function (items) { console.log(items.length, items[0].types.join(), items[0].presentationStyle); return items[0].getType('image/png') })"
                ".then(function (b) { console.log(b.type, b.size); return b.arrayBuffer() }).then(function (ab) { var u = new Uint8Array(ab), o = []; for (var i = 0; i < u.length; i++) o.push(u[i]); console.log(o.join(',')) }) } });",
                "wrote picture | 1 image/png unspecified | image/png 12 | 137,80,78,71,13,10,26,10,0,255,128,7", click_button, "https://app.example/p", nullptr,
                [](FakeEnvironment& env) { CHECK(env.clip.empty() && env.clip_png.size() == 12 && (unsigned char)env.clip_png[9] == 255 && (unsigned char)env.clip_png[10] == 128); }));
  CHECK(clip_is("<button id=b>x</button>",
                "navigator.clipboard.write([new ClipboardItem({ 'text/plain': 'plain', 'text/html': '<i>x</i>' })]).then(function () { console.log('ok') });"
                "addEventListener('load', function () { document.getElementById('b').onclick = function () { navigator.clipboard.read().then(function (items) { console.log(items[0].types.join()); return items[0].getType('text/html') }).then(function (b) { return b.text() }).then(function (t) { console.log(t) }) } });",
                "ok | text/plain,text/html | <i>x</i>", click_button, "https://app.example/p", nullptr, [](FakeEnvironment& env) { CHECK(env.clip == "plain" && env.clip_html == "<i>x</i>"); }));
  CHECK(clip_is("", "var seen = [];"
                "try { new ClipboardItem() } catch (e) { seen.push(e.name) } try { new ClipboardItem({}) } catch (e) { seen.push(e.name) } try { new ClipboardItem({ 'text/plain': 5 }) } catch (e) { seen.push(e.name) }"
                "try { new ClipboardItem({ 'text/plain': 'x' }, { presentationStyle: 'bogus' }) } catch (e) { seen.push(e.name) }"
                "seen.push(ClipboardItem.supports('text/plain'), ClipboardItem.supports('image/png'), ClipboardItem.supports('text/csv'));"
                "var item = new ClipboardItem({ 'text/plain': 'x' }); item.getType('image/png').catch(function (e) { seen.push(e.name) });"
                "navigator.clipboard.write([]).then(function () { seen.push('empty ok') });"
                "navigator.clipboard.write(['x']).catch(function (e) { seen.push('item ' + e.name) });"
                "navigator.clipboard.write(5).catch(function (e) { seen.push('arg ' + e.name) });"
                "navigator.clipboard.write([new ClipboardItem({ 'text/csv': 'a,b' })]).catch(function (e) { seen.push('type ' + e.name) });"
                "navigator.clipboard.write([item, item]).catch(function (e) { seen.push('two ' + e.name) });"
                "setTimeout(function () { console.log(seen.join(' ')) }, 5);",
                "TypeError TypeError TypeError TypeError true true false NotFoundError empty ok item TypeError arg TypeError type NotAllowedError two NotAllowedError"));
  CHECK(clip_is("", "navigator.clipboard.write([new ClipboardItem({ 'image/png': new Blob(['x'], { type: 'image/png' }) })]).catch(function (e) { console.log(e.name) })", "NotAllowedError"));   // (not a picture)
  // copy, cut and paste in a field: the events, and what a listener may do
  const char* field = "<input id=f autofocus value='hello world'><button id=b>x</button>";
  CHECK(clip_is(field, "addEventListener('load', function () { var f = document.getElementById('f'); setTimeout(function () { f.setSelectionRange(0, 5) }, 0);"
                "document.addEventListener('copy', function (e) { console.log(e.type, e.target.id, e.cancelable, e.bubbles, e.clipboardData instanceof DataTransfer, e.clipboardData.types.length) }) })",
                "copy f true true true 0", [&](FakeEnvironment&, Page& page) { ctrl(page, 'c'); }, "https://app.example/p", nullptr, [](FakeEnvironment& env) { CHECK(env.clip == "hello"); }));
  CHECK(clip_is(field, "addEventListener('load', function () { var f = document.getElementById('f'); setTimeout(function () { f.setSelectionRange(0, 5) }, 0);"
                "f.addEventListener('copy', function (e) { e.clipboardData.setData('text/plain', 'custom'); e.clipboardData.setData('text/html', '<u>custom</u>'); e.preventDefault() }) })",
                "", [&](FakeEnvironment&, Page& page) { ctrl(page, 'c'); }, "https://app.example/p", nullptr, [](FakeEnvironment& env) { CHECK(env.clip == "custom" && env.clip_html == "<u>custom</u>"); }));
  CHECK(clip_is(field, "addEventListener('load', function () { var f = document.getElementById('f'); setTimeout(function () { f.setSelectionRange(6, 11) }, 0);"
                "f.addEventListener('cut', function (e) { console.log('cut', e.type) }); f.addEventListener('input', function () { console.log('input', f.value) }) })",
                "cut cut | input hello ", [&](FakeEnvironment&, Page& page) { ctrl(page, 'x'); }, "https://app.example/p", nullptr, [](FakeEnvironment& env) { CHECK(env.clip == "world"); }));
  CHECK(clip_is(field, "addEventListener('load', function () { var f = document.getElementById('f'); setTimeout(function () { f.setSelectionRange(6, 11) }, 0); f.addEventListener('cut', function (e) { e.preventDefault(); e.clipboardData.setData('text/plain', 'mine') });"
                "f.addEventListener('keyup', function () { console.log(f.value) }) })",
                "hello world", [&](FakeEnvironment&, Page& page) { ctrl(page, 'x'); }, "https://app.example/p", nullptr, [](FakeEnvironment& env) { CHECK(env.clip == "mine"); }));
  CHECK(clip_is(field, "addEventListener('load', function () { var f = document.getElementById('f'); setTimeout(function () { f.setSelectionRange(5, 5) }, 0);"
                "f.addEventListener('paste', function (e) { console.log('paste', e.clipboardData.getData('text/plain'), e.clipboardData.getData('text/html'), e.clipboardData.types.join()); e.clipboardData.setData('text/plain', 'ignored') });"
                "f.addEventListener('keyup', function () { console.log(f.value) }) })",
                "paste PASTED <b>P</b> text/plain,text/html | helloPASTED world", [&](FakeEnvironment&, Page& page) { ctrl(page, 'v'); }, "https://app.example/p",
                [](FakeEnvironment& env) { env.clip = "PASTED"; env.clip_html = "<b>P</b>"; }));
  CHECK(clip_is(field, "addEventListener('load', function () { var f = document.getElementById('f'); setTimeout(function () { f.setSelectionRange(0, 11) }, 0);"
                "f.addEventListener('paste', function (e) { e.preventDefault(); var t = e.clipboardData.getData('text'); f.value = t.toUpperCase() });"
                "f.addEventListener('keyup', function () { console.log(f.value) }) })",
                "SHOUT", [&](FakeEnvironment&, Page& page) { ctrl(page, 'v'); }, "https://app.example/p", [](FakeEnvironment& env) { env.clip = "shout"; }));
  CHECK(clip_is("<input id=f type=password autofocus value=secret>", "addEventListener('load', function () { var f = document.getElementById('f'); setTimeout(function () { f.select() }, 0); document.addEventListener('copy', function () { console.log('copy event') }) })",
                "copy event", [&](FakeEnvironment&, Page& page) { ctrl(page, 'c'); }, "https://app.example/p", [](FakeEnvironment& env) { env.clip = "before"; }, [](FakeEnvironment& env) { CHECK(env.clip == "before"); }));
  CHECK(clip_is("<input id=f autofocus readonly value='ro'>", "addEventListener('load', function () { setTimeout(function () { document.getElementById('f').select() }, 0) })", "",
                [&](FakeEnvironment&, Page& page) { ctrl(page, 'x'); ctrl(page, 'v'); }, "https://app.example/p", [](FakeEnvironment& env) { env.clip = "zzz"; },
                [](FakeEnvironment& env) { CHECK(env.clip == "zzz"); }));   // (cut and paste leave a read only field alone)
  // the page itself: Ctrl+A selects it, Ctrl+C copies what is selected (as text and html)
  CHECK(clip_is("<p id=p>Hello <b>world</b></p>", "document.addEventListener('copy', function () { console.log('selection:', getSelection().toString(), getSelection().rangeCount) });",
                "selection: Hello world 1", [&](FakeEnvironment&, Page& page) { ctrl(page, 'a'); ctrl(page, 'c'); }, "https://app.example/p", nullptr,
                [](FakeEnvironment& env) { CHECK(env.clip == "Hello world" && env.clip_html == "<p id=\"p\">Hello <b>world</b></p>"); }));
  CHECK(clip_is("<p id=p>Hello world</p>", "", "", [&](FakeEnvironment&, Page& page) { ctrl(page, 'c'); }, "https://app.example/p", [](FakeEnvironment& env) { env.clip = "kept"; },
                [](FakeEnvironment& env) { CHECK(env.clip == "kept"); }));   // (nothing selected: nothing copied)
  CHECK(clip_is("<p id=p>Pick me</p>", "addEventListener('load', function () { var r = document.createRange(); r.selectNodeContents(document.getElementById('p')); getSelection().addRange(r) });"
                "document.addEventListener('copy', function (e) { e.preventDefault(); e.clipboardData.setData('text/plain', 'the page said: ' + getSelection().toString()) });",
                "", [&](FakeEnvironment&, Page& page) { ctrl(page, 'c'); }, "https://app.example/p", nullptr, [](FakeEnvironment& env) { CHECK(env.clip == "the page said: Pick me"); }));
  CHECK(clip_is("<button id=b>x</button>", "document.addEventListener('paste', function (e) { console.log('page paste', e.target.id, e.clipboardData.getData('text/plain')) });",
                "page paste b typed", [&](FakeEnvironment&, Page& page) { page.document().element_by_id("b"); page.click(page.document().element_by_id("b")->serial, 1, 1); ctrl(page, 'v'); }, "https://app.example/p",
                [](FakeEnvironment& env) { env.clip = "typed"; }));
  // pasting a picture gives the listener a file
  CHECK(clip_is(field, "addEventListener('load', function () { document.getElementById('f').addEventListener('paste', function (e) { var f = e.clipboardData.files[0]; console.log(e.clipboardData.files.length, f.type, f.size, e.clipboardData.types.join()) }) })",
                "1 image/png 6 Files", [&](FakeEnvironment&, Page& page) { ctrl(page, 'v'); }, "https://app.example/p", [](FakeEnvironment& env) { env.clip_png = std::string("\x89PNG\x0d\x0a", 6); }));
  // document.execCommand
  CHECK(clip_is(field, "addEventListener('load', function () { setTimeout(function () { var f = document.getElementById('f'); f.focus(); f.setSelectionRange(0, 5);"
                "console.log(document.queryCommandSupported('copy'), document.queryCommandSupported('cut'), document.queryCommandSupported('paste'), document.queryCommandSupported('bold'), document.queryCommandEnabled('copy'), document.queryCommandEnabled('insertText'));"
                "console.log(document.execCommand('copy'), document.execCommand('paste'), document.execCommand('bold'));"
                "console.log(document.execCommand('cut'), f.value); console.log(document.execCommand('insertText', false, 'bye'), f.value); f.setSelectionRange(0, 0);"
                "console.log(document.execCommand('selectAll'), f.selectionStart, f.selectionEnd); console.log(document.execCommand('delete'), f.value); console.log(document.execCommand('forwarddelete'), f.value) }, 0) })",
                "true true false false true true | true false false | true  world | true bye world | true 0 9 | true  | false ", nullptr, "https://app.example/p", nullptr,
                [](FakeEnvironment& env) { CHECK(env.clip == "hello"); }));
  CHECK(clip_is("<p id=p>text</p>", "addEventListener('load', function () { var r = document.createRange(); r.selectNodeContents(document.getElementById('p')); getSelection().addRange(r);"
                "document.addEventListener('copy', function () { console.log('copy event') });"
                "console.log(document.execCommand('copy'), document.execCommand('selectAll'), getSelection().toString()) })",
                "copy event | true true text", nullptr, "https://app.example/p", nullptr, [](FakeEnvironment& env) { CHECK(env.clip == "text"); }));
}

static void test_messaging() {
  // to itself: the data is a copy, with what JSON cannot say kept
  CHECK(async_is("addEventListener('message', function (e) { var d = e.data; console.log(e.type, e.origin, e.source === window, e.ports.length, e.lastEventId === '', d.a.length, d.a[1].b, d.d instanceof Date, d.d.getTime(), 'u' in d, d.u, isNaN(d.n), 1 / d.z, d.s, d === msg, e instanceof MessageEvent) });"
                  "var msg = { a: [1, { b: 2 }], d: new Date(5), u: undefined, n: NaN, z: -0, s: 'ü' }; postMessage(msg, '*'); console.log('posted');",
                  "posted | message https://app.example true 0 true 2 2 true 5 true undefined true -Infinity \xC3\xBC false true"));
  // MutationObserver
  CHECK(async_is("var log = []; var d = document.createElement('div'); document.body.appendChild(d);"
                 "var mo = new MutationObserver(function (records, observer) { records.forEach(function (r) { log.push(r.type + ':' + r.target.nodeName + ':' + (r.attributeName || '') + ':' + r.addedNodes.length + r.removedNodes.length + ':' + r.oldValue); }); log.push(observer === mo); });"
                 "mo.observe(d, { childList: true, attributes: true, attributeOldValue: true, characterData: true, subtree: true });"
                 "d.setAttribute('a', '1'); d.setAttribute('a', '2'); var p = document.createElement('p'); d.appendChild(p); p.textContent = 'x'; d.removeChild(p);"
                 "setTimeout(function () { console.log(log.join('|')); }, 5);",
                 "attributes:DIV:a:00:null|attributes:DIV:a:00:1|childList:DIV::10:null|childList:P::10:null|childList:DIV::01:null|true", nullptr, "https://app.example/"));
  CHECK(async_is("var n = 0; var d = document.createElement('div'); var mo = new MutationObserver(function () { n++; }); mo.observe(d, { attributes: true, attributeFilter: ['keep'] });"
                 "d.setAttribute('skip', 1); d.setAttribute('keep', 1); var recs = mo.takeRecords(); mo.disconnect(); d.setAttribute('keep', 2); setTimeout(function () { console.log(n, recs.length); }, 5);", "0 1", nullptr, "https://app.example/"));
  CHECK(async_is("var n = 0; var host = document.createElement('div'); var inner = document.createElement('span'); host.appendChild(inner); var mo = new MutationObserver(function (r) { n += r.length; });"
                 "mo.observe(host, { childList: true }); inner.appendChild(document.createElement('b')); host.appendChild(document.createElement('i')); setTimeout(function () { console.log(n); }, 5);", "1", nullptr, "https://app.example/"));
  CHECK(async_is("var r = ''; try { new MutationObserver(function () {}).observe(document.body, {}); } catch (e) { r = e.name; } console.log(r);", "TypeError", nullptr, "https://app.example/"));
  // custom elements
  CHECK(async_is("var log = [];"
                 "class Greeter extends HTMLElement { static get observedAttributes() { return ['name']; } constructor() { super(); log.push('ctor'); } connectedCallback() { log.push('connected:' + this.getAttribute('name')); } disconnectedCallback() { log.push('disconnected'); }"
                 "attributeChangedCallback(n, o, v) { log.push('attr:' + n + ':' + o + ':' + v); } hello() { return 'hi ' + this.getAttribute('name'); } }"
                 "customElements.define('x-greeter', Greeter);"
                 "var el = document.createElement('x-greeter'); log.push(el instanceof Greeter, el instanceof HTMLElement, el.hello === Greeter.prototype.hello);"
                 "el.setAttribute('name', 'bob'); document.body.appendChild(el); el.setAttribute('name', 'al'); document.body.removeChild(el);"
                 "setTimeout(function () { console.log(log.join('|')); }, 5);",
                 "ctor|true|true|true|attr:name:null:bob|connected:bob|attr:name:bob:al|disconnected", nullptr, "https://app.example/"));
  CHECK(async_is("var log = []; document.body.innerHTML = '<x-late id=a>one</x-late><x-late id=b></x-late>';"
                 "customElements.define('x-late', class extends HTMLElement { connectedCallback() { log.push('up:' + this.id); } greet() { return 'hello'; } });"
                 "log.push(document.getElementById('a').greet(), customElements.get('x-late') !== undefined, customElements.get('nope'));"
                 "setTimeout(function () { console.log(log.join('|')); }, 5);", "up:a|up:b|hello|true|", nullptr, "https://app.example/"));
  {   // an upgrade tells the attributes the element has once, before connectedCallback; the changes that made them are not told again afterwards
      // (YouTube's dom-if throws Error("..`restamp") when attributeChangedCallback comes after connectedCallback)
    const char* kStrict =
        "var log = []; class S extends HTMLElement { static get observedAttributes() { return ['restamp']; } constructor() { super(); this.on = false; }"
        "connectedCallback() { this.on = true; log.push('connected:' + this.id); } attributeChangedCallback(n, o, v) { if (this.on) throw Error('late:' + n); log.push('attr:' + this.id + ':' + n + ':' + o + ':' + v); } }"
        "window.onerror = function (m) { log.push('error:' + m); };";
    CHECK(async_is((std::string(kStrict) + "document.body.innerHTML = '<x-strict id=a restamp></x-strict>'; customElements.define('x-strict', S);"
                   "setTimeout(function () { console.log(log.join('|')); }, 5);").c_str(), "attr:a:restamp:null:|connected:a", nullptr, "https://app.example/"));
    CHECK(async_is((std::string(kStrict) + "customElements.define('x-strict', S); var t = document.createElement('template'); t.innerHTML = '<x-strict id=b restamp></x-strict>';"
                   "document.body.appendChild(document.importNode(t.content, true)); var c = document.getElementById('b').cloneNode(true); c.id = 'c'; document.body.appendChild(c);"
                   "setTimeout(function () { console.log(log.join('|')); }, 5);").c_str(), "attr:b:restamp:null:|connected:b|attr:b:restamp:null:|connected:c", nullptr, "https://app.example/"));
    CHECK(async_is((std::string(kStrict) + "customElements.define('x-strict', S); var e = document.createElement('x-strict'); e.id = 'd'; e.setAttribute('restamp', '1'); document.body.appendChild(e);"
                   "setTimeout(function () { console.log(log.join('|')); }, 5);").c_str(), "attr:d:restamp:null:1|connected:d", nullptr, "https://app.example/"));
  }
  CHECK(async_is("class W extends HTMLElement { constructor() { super(); this.textContent = 'built'; } } customElements.define('x-w', W); var w = new W(); document.body.appendChild(w);"
                 "console.log(w.tagName, w.textContent, document.body.lastChild === w, w.isConnected, document.querySelector('x-w') === w);", "X-W built true true true", nullptr, "https://app.example/"));
  // Trusted Types: a policy name may be used again (no Content Security Policy forbids it here: Google's attestation and ad scripts make "bg" and "ad" once
  // per load of the script); only the default policy can be made once.
  CHECK(async_is("var a = trustedTypes.createPolicy('bg', { createScript: function (s) { return s; } }), b = trustedTypes.createPolicy('bg', { createScript: function (s) { return s + '!'; } });"
                 "var r = [a.name, String(b.createScript('x')), String(a.createScript('x')), a !== b]; trustedTypes.createPolicy('default', {});"
                 "try { trustedTypes.createPolicy('default', {}); r.push('made twice'); } catch (e) { r.push(e.name); } console.log(r.join());",
                 "bg,x!,x,true,TypeError", nullptr, "https://app.example/"));
  CHECK(async_is("var r = []; try { customElements.define('nodash', class extends HTMLElement {}); } catch (e) { r.push(e.name); } customElements.define('x-once', class extends HTMLElement {});"
                 "try { customElements.define('x-once', class extends HTMLElement {}); } catch (e) { r.push(e.name); } customElements.whenDefined('x-soon').then(function (c) { r.push(typeof c); console.log(r.join()); });"
                 "customElements.define('x-soon', class extends HTMLElement {});", "SyntaxError,NotSupportedError,function", nullptr, "https://app.example/"));
  {   // ES5 custom elements (Polymer, Angular as YouTube ships them): the constructor is a function that asks Reflect.construct or HTMLElement.call for the element
    CHECK(async_is("var made = 0; function Old() { var self = Reflect.construct(HTMLElement, [], this.constructor); self.built = ++made; return self; } Old.prototype = Object.create(HTMLElement.prototype); Old.prototype.constructor = Old;"
                   "customElements.define('x-old', Old); document.body.innerHTML = '<x-old id=a></x-old>'; var a = document.getElementById('a');"
                   "var b = new Old(); console.log(a.built, a instanceof Old, b.localName, b.built, made, document.querySelectorAll('x-old').length);", "1 true x-old 2 2 1", nullptr, "https://app.example/"));
    CHECK(async_is("function Calls() { var g = HTMLElement.call(this) || this; g.inst = {ready: true}; return g; } Calls.prototype = Object.create(HTMLElement.prototype); Calls.prototype.constructor = Calls;"
                   "Calls.prototype.connectedCallback = function () { console.log(this.inst.ready, this === document.getElementById('c')); };"
                   "customElements.define('x-calls', Calls); document.body.innerHTML = '<x-calls id=c></x-calls>';", "true true", nullptr, "https://app.example/"));
    CHECK(async_is("var r = []; try { new HTMLElement(); } catch (e) { r.push(e.message); } try { HTMLElement(); } catch (e) { r.push(e.message); } console.log(r.join('|'));", "Illegal constructor|Illegal constructor", nullptr, "https://app.example/"));
    // the class decides what its names are: Polymer elements have an async() and a name of their own, plain elements keep the reflected attributes
    CHECK(async_is("class P extends HTMLElement { async() { return 'method'; } get name() { return this._n || 'proto'; } set name(v) { this._n = v; } } customElements.define('x-pol', P);"
                   "var e = document.createElement('x-pol'), d = document.createElement('div'); e.name = 'set';"
                   "console.log(typeof e.async, e.async(), e.name, e.getAttribute('name'), typeof d.async, d.hidden);", "function method set null boolean false", nullptr, "https://app.example/"));
  }
  // the lists of the DOM are iterable the way the standard says (an iterator with next(), which transpiled code relies on)
  CHECK(async_is("function walk(v) { var it = v[Symbol.iterator](), out = [], r; while (!(r = it.next()).done) out.push(Array.isArray(r.value) ? r.value.join('=') : r.value); return out.join(','); }"
                 "var el = document.createElement('div'); el.className = 'a b';"
                 "console.log(walk(el.classList), walk(new URLSearchParams('x=1&y=2')), walk(new Headers({k: 'v'})), walk(document.styleSheets), typeof new URLSearchParams('a=1').keys().next);", "a,b x=1,y=2 k=v  function", nullptr, "https://app.example/"));
  // shadow trees
  CHECK(async_is("var host = document.createElement('div'); var root = host.attachShadow({ mode: 'open' }); root.innerHTML = '<p id=in>inside</p><slot></slot>';"
                 "document.body.appendChild(host); console.log(host.shadowRoot === root, root.host === host, root.mode, root.querySelector('#in').textContent, document.querySelector('#in'), root instanceof ShadowRoot, root instanceof DocumentFragment, host.childNodes.length);",
                 "true true open inside null true true 0", nullptr, "https://app.example/"));
  CHECK(async_is("var h = document.createElement('div'); var r = h.attachShadow({ mode: 'closed' }); var e = []; console.log(h.shadowRoot, r.mode); try { h.attachShadow({ mode: 'open' }); } catch (x) { e.push(x.name); } try { document.createElement('p').attachShadow({}); } catch (x) { e.push(x.name); } console.log(e.join());",
                 "null closed | NotSupportedError,TypeError", nullptr, "https://app.example/"));
  CHECK(async_is("var host = document.createElement('div'); var root = host.attachShadow({ mode: 'open' }); root.innerHTML = '<slot name=a></slot><slot></slot>';"
                 "host.innerHTML = '<b slot=a>one</b><i>two</i><u slot=a>three</u>text'; var slots = root.querySelectorAll('slot');"
                 "console.log(slots[0].assignedNodes().length, slots[0].assignedElements().map(function (n) { return n.tagName; }).join(), slots[1].assignedNodes().length, host.firstChild.slot);", "2 B,U 2 a", nullptr, "https://app.example/"));
  CHECK(async_is("var clicks = []; var host = document.createElement('div'); document.body.appendChild(host); var root = host.attachShadow({ mode: 'open' }); root.innerHTML = '<button id=b>go</button>';"
                 "document.addEventListener('click', function (e) { clicks.push('document'); }); host.addEventListener('click', function () { clicks.push('host'); }); root.getElementById('b').addEventListener('click', function () { clicks.push('button'); });"
                 "root.getElementById('b').click(); console.log(clicks.join());", "button,host,document", nullptr, "https://app.example/"));
  // crypto.subtle
  CHECK(async_is("function hex(buffer) { return Array.from(new Uint8Array(buffer)).map(function (b) { return (b < 16 ? '0' : '') + b.toString(16); }).join(''); }"
                 "crypto.subtle.digest('SHA-256', new TextEncoder().encode('abc')).then(function (d) { console.log(hex(d)); return crypto.subtle.digest({ name: 'sha-1' }, new TextEncoder().encode('abc')); }).then(function (d) { console.log(hex(d)); });",
                 "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad | a9993e364706816aba3e25717850c26c9cd0d89d", nullptr, "https://app.example/"));
  CHECK(async_is("function hex(buffer) { return Array.from(new Uint8Array(buffer)).map(function (b) { return (b < 16 ? '0' : '') + b.toString(16); }).join(''); }"
                 "var enc = new TextEncoder(); crypto.subtle.importKey('raw', enc.encode('key'), { name: 'HMAC', hash: 'SHA-256' }, false, ['sign', 'verify']).then(function (key) {"
                 "return crypto.subtle.sign('HMAC', key, enc.encode('The quick brown fox jumps over the lazy dog')).then(function (mac) { console.log(hex(mac)); return crypto.subtle.verify('HMAC', key, mac, enc.encode('The quick brown fox jumps over the lazy dog')); }); }).then(function (ok) { console.log(ok); });",
                 "f7bc83f430538424b13298e6aa6fb143ef4d59a14946175997479dbc2d1a3cd8 | true", nullptr, "https://app.example/"));
  CHECK(async_is("var a = crypto.getRandomValues(new Uint8Array(16)); var r = ''; try { crypto.subtle.digest('MD5', new Uint8Array(1)).catch(function (e) { console.log(a.length, e.name, crypto.randomUUID().length, typeof crypto.subtle.encrypt); }); } catch (e) { r = e.name; }", "16 NotSupportedError 36 function", nullptr, "https://app.example/"));
  // Web Crypto
  // random
  CHECK(async_is(R"JSC(function hex(b) { return Array.from(new Uint8Array(b)).map(function (x) { return (x < 16 ? '0' : '') + x.toString(16); }).join(''); }
function unhex(s) { var o = new Uint8Array(s.length / 2); for (var i = 0; i < o.length; i++) o[i] = parseInt(s.substr(i * 2, 2), 16); return o; }
function b64u(b) { var A = 'ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_', u = new Uint8Array(b), o = '', i; for (i = 0; i < u.length; i += 3) { var n = (u[i] << 16) | ((u[i + 1] || 0) << 8) | (u[i + 2] || 0); o += A[(n >> 18) & 63] + A[(n >> 12) & 63] + (i + 1 < u.length ? A[(n >> 6) & 63] : '') + (i + 2 < u.length ? A[n & 63] : ''); } return o; }
var enc = new TextEncoder(), S = crypto.subtle;
function fail(e) { console.log('FAIL', e && e.name, e && e.message); }
var a = crypto.getRandomValues(new Uint8Array(32)), b = crypto.getRandomValues(new Uint32Array(8));
var z = 0; a.forEach(function (x) { z |= x; });
var u = crypto.randomUUID();
var errs = [];
try { crypto.getRandomValues(new Float32Array(2)) } catch (e) { errs.push(e.name) }
try { crypto.getRandomValues(new Uint8Array(65537)) } catch (e) { errs.push(e.name) }
try { crypto.getRandomValues([1, 2]) } catch (e) { errs.push(e.name) }
console.log(z !== 0, b.length, /^[0-9a-f]{8}-[0-9a-f]{4}-4[0-9a-f]{3}-[89ab][0-9a-f]{3}-[0-9a-f]{12}$/.test(u), u !== crypto.randomUUID(), errs.join(), crypto instanceof Crypto, S instanceof SubtleCrypto, crypto.getRandomValues(a) === a);)JSC",
                 "true 8 true true TypeMismatchError,QuotaExceededError,TypeMismatchError true true true", nullptr, "https://app.example/"));
  // kdf
  CHECK(async_is(R"JSC(function hex(b) { return Array.from(new Uint8Array(b)).map(function (x) { return (x < 16 ? '0' : '') + x.toString(16); }).join(''); }
function unhex(s) { var o = new Uint8Array(s.length / 2); for (var i = 0; i < o.length; i++) o[i] = parseInt(s.substr(i * 2, 2), 16); return o; }
function b64u(b) { var A = 'ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_', u = new Uint8Array(b), o = '', i; for (i = 0; i < u.length; i += 3) { var n = (u[i] << 16) | ((u[i + 1] || 0) << 8) | (u[i + 2] || 0); o += A[(n >> 18) & 63] + A[(n >> 12) & 63] + (i + 1 < u.length ? A[(n >> 6) & 63] : '') + (i + 2 < u.length ? A[n & 63] : ''); } return o; }
var enc = new TextEncoder(), S = crypto.subtle;
function fail(e) { console.log('FAIL', e && e.name, e && e.message); }
S.importKey('raw', enc.encode('password'), 'PBKDF2', false, ['deriveBits', 'deriveKey']).then(function (k) {
  return S.deriveBits({ name: 'PBKDF2', hash: 'SHA-256', salt: enc.encode('salt'), iterations: 1 }, k, 256).then(function (a) { console.log(hex(a));
  return S.deriveBits({ name: 'PBKDF2', hash: 'SHA-256', salt: enc.encode('salt'), iterations: 2 }, k, 256); }).then(function (a) { console.log(hex(a));
  return S.deriveKey({ name: 'PBKDF2', hash: 'SHA-256', salt: enc.encode('salt'), iterations: 3 }, k, { name: 'AES-GCM', length: 256 }, true, ['encrypt']); }).then(function (key) { console.log(key.algorithm.name, key.algorithm.length, key.extractable, key.usages.join(), key.type); });
}).then(function () {
  var ikm = new Uint8Array(22).fill(11), salt = unhex('000102030405060708090a0b0c'), info = unhex('f0f1f2f3f4f5f6f7f8f9');
  return S.importKey('raw', ikm, 'HKDF', false, ['deriveBits']).then(function (k) { return S.deriveBits({ name: 'HKDF', hash: 'SHA-256', salt: salt, info: info }, k, 336); });
}).then(function (a) { console.log(hex(a)); }).catch(fail);)JSC",
                 "120fb6cffcf8b32c43e7225256c4f837a86548c92ccc35480805987cb70be17b | ae4d0c95af6b46d32d0adff928f06dd02a303f8ef3c251dfd6e2d85a95474c43 | AES-GCM 256 true encrypt secret | 3cb25f25faacd57a90434f64d0362f2a2d2d0a90cf1a5a4c5db02d56ecc4c5bf34007208d5b887185865", nullptr, "https://app.example/"));
  // aes
  CHECK(async_is(R"JSC(function hex(b) { return Array.from(new Uint8Array(b)).map(function (x) { return (x < 16 ? '0' : '') + x.toString(16); }).join(''); }
function unhex(s) { var o = new Uint8Array(s.length / 2); for (var i = 0; i < o.length; i++) o[i] = parseInt(s.substr(i * 2, 2), 16); return o; }
function b64u(b) { var A = 'ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_', u = new Uint8Array(b), o = '', i; for (i = 0; i < u.length; i += 3) { var n = (u[i] << 16) | ((u[i + 1] || 0) << 8) | (u[i + 2] || 0); o += A[(n >> 18) & 63] + A[(n >> 12) & 63] + (i + 1 < u.length ? A[(n >> 6) & 63] : '') + (i + 2 < u.length ? A[n & 63] : ''); } return o; }
var enc = new TextEncoder(), S = crypto.subtle;
function fail(e) { console.log('FAIL', e && e.name, e && e.message); }
var kb = unhex('2b7e151628aed2a6abf7158809cf4f3c'), pt = unhex('6bc1bee22e409f96e93d7e117393172a');
S.importKey('raw', new Uint8Array(16), 'AES-GCM', false, ['encrypt', 'decrypt']).then(function (k) {
  return S.encrypt({ name: 'AES-GCM', iv: new Uint8Array(12) }, k, new Uint8Array(16)).then(function (c) { console.log(hex(c));
    return S.decrypt({ name: 'AES-GCM', iv: new Uint8Array(12) }, k, c).then(function (p) { console.log(hex(p));
      var bad = new Uint8Array(c); bad[3] ^= 1; return S.decrypt({ name: 'AES-GCM', iv: new Uint8Array(12) }, k, bad); }); }).catch(function (e) { console.log(e.name); });
}).then(function () {
  return S.importKey('raw', kb, 'AES-CBC', true, ['encrypt', 'decrypt']).then(function (k) {
    var iv = unhex('000102030405060708090a0b0c0d0e0f');
    return S.encrypt({ name: 'AES-CBC', iv: iv }, k, pt).then(function (c) { console.log(c.byteLength, hex(c).slice(0, 32)); return S.decrypt({ name: 'AES-CBC', iv: iv }, k, c); }).then(function (p) { console.log(hex(p));
      return S.decrypt({ name: 'AES-CBC', iv: iv }, k, new Uint8Array(32)); }).catch(function (e) { console.log(e.name); });
  });
}).then(function () {
  return S.importKey('raw', kb, 'AES-CTR', false, ['encrypt']).then(function (k) { return S.encrypt({ name: 'AES-CTR', counter: unhex('f0f1f2f3f4f5f6f7f8f9fafbfcfdfeff'), length: 64 }, k, pt); }).then(function (c) { console.log(hex(c)); });
}).then(function () {
  return S.importKey('raw', unhex('000102030405060708090a0b0c0d0e0f'), 'AES-KW', true, ['wrapKey', 'unwrapKey']).then(function (kek) {
    return S.importKey('raw', unhex('00112233445566778899aabbccddeeff'), 'AES-CBC', true, ['encrypt']).then(function (key) {
      return S.wrapKey('raw', key, kek, 'AES-KW').then(function (w) { console.log(hex(w)); return S.unwrapKey('raw', w, kek, 'AES-KW', 'AES-CBC', true, ['decrypt']); })
        .then(function (u) { console.log(u.algorithm.name, u.algorithm.length, u.usages.join()); return S.exportKey('raw', u); }).then(function (r) { console.log(hex(r)); });
    });
  });
}).then(function () {
  return S.generateKey({ name: 'AES-GCM', length: 128 }, true, ['encrypt', 'decrypt', 'wrapKey', 'unwrapKey']).then(function (wk) {
    return S.generateKey({ name: 'HMAC', hash: 'SHA-256' }, true, ['sign']).then(function (h) {
      var iv = new Uint8Array(12);
      return S.wrapKey('jwk', h, wk, { name: 'AES-GCM', iv: iv }).then(function (w) { return S.unwrapKey('jwk', w, wk, { name: 'AES-GCM', iv: iv }, { name: 'HMAC', hash: 'SHA-256' }, true, ['sign']); })
        .then(function (u) { return Promise.all([S.exportKey('jwk', u), S.exportKey('jwk', h)]); }).then(function (both) { console.log(both[0].k === both[1].k, both[0].alg, h.algorithm.length); });
    });
  });
}).catch(fail);)JSC",
                 "0388dace60b6a392f328c2b971b2fe78ab6e47d42cec13bdf53a67b21257bddf | 00000000000000000000000000000000 | OperationError | 32 7649abac8119b246cee98e9b12e9197d | 6bc1bee22e409f96e93d7e117393172a | OperationError | 874d6191b620e3261bef6864990db6ce | 1fa68b0a8112b447aef34bd8fb5a7b829d3e862371d2cfe5 | AES-CBC 128 decrypt | 00112233445566778899aabbccddeeff | true HS256 512", nullptr, "https://app.example/"));
  // ec
  CHECK(async_is(R"JSC(function hex(b) { return Array.from(new Uint8Array(b)).map(function (x) { return (x < 16 ? '0' : '') + x.toString(16); }).join(''); }
function unhex(s) { var o = new Uint8Array(s.length / 2); for (var i = 0; i < o.length; i++) o[i] = parseInt(s.substr(i * 2, 2), 16); return o; }
function b64u(b) { var A = 'ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_', u = new Uint8Array(b), o = '', i; for (i = 0; i < u.length; i += 3) { var n = (u[i] << 16) | ((u[i + 1] || 0) << 8) | (u[i + 2] || 0); o += A[(n >> 18) & 63] + A[(n >> 12) & 63] + (i + 1 < u.length ? A[(n >> 6) & 63] : '') + (i + 2 < u.length ? A[n & 63] : ''); } return o; }
var enc = new TextEncoder(), S = crypto.subtle;
function fail(e) { console.log('FAIL', e && e.name, e && e.message); }
var order = [];
function run(curve, hash) {
  return S.generateKey({ name: 'ECDSA', namedCurve: curve }, true, ['sign', 'verify']).then(function (pair) {
    var data = enc.encode('message');
    return S.sign({ name: 'ECDSA', hash: hash }, pair.privateKey, data).then(function (sig) {
      return Promise.all([S.verify({ name: 'ECDSA', hash: hash }, pair.publicKey, sig, data), S.verify({ name: 'ECDSA', hash: hash }, pair.publicKey, sig, enc.encode('messagf')), Promise.resolve(sig.byteLength)]);
    }).then(function (r) { console.log(curve, r.join(), pair.publicKey.type, pair.privateKey.type, pair.publicKey.usages.join(), pair.privateKey.usages.join(), pair.publicKey.algorithm.namedCurve);
      return Promise.all([S.exportKey('spki', pair.publicKey), S.exportKey('pkcs8', pair.privateKey), S.exportKey('jwk', pair.privateKey), S.exportKey('raw', pair.publicKey)]);
    }).then(function (ex) {
      return Promise.all([S.importKey('spki', ex[0], { name: 'ECDSA', namedCurve: curve }, true, ['verify']), S.importKey('pkcs8', ex[1], { name: 'ECDSA', namedCurve: curve }, true, ['sign']),
                          S.importKey('jwk', ex[2], { name: 'ECDSA', namedCurve: curve }, true, ['sign']), S.importKey('raw', ex[3], { name: 'ECDSA', namedCurve: curve }, true, ['verify'])]).then(function (k) {
        return Promise.all([S.exportKey('spki', k[0]), S.exportKey('pkcs8', k[1]), S.exportKey('jwk', k[2]), S.exportKey('raw', k[3])]).then(function (again) {
          console.log(hex(again[0]) === hex(ex[0]), hex(again[1]) === hex(ex[1]), JSON.stringify(again[2]) === JSON.stringify(ex[2]), hex(again[3]) === hex(ex[3]), ex[2].kty, ex[2].crv, ex[2].key_ops.join());
        });
      });
    });
  });
}
run('P-256', 'SHA-256').then(function () { return run('P-384', 'SHA-384'); }).then(function () {
  return Promise.all([S.generateKey({ name: 'ECDH', namedCurve: 'P-256' }, true, ['deriveKey', 'deriveBits']), S.generateKey({ name: 'ECDH', namedCurve: 'P-256' }, true, ['deriveKey', 'deriveBits'])]);
}).then(function (p) {
  return Promise.all([S.deriveBits({ name: 'ECDH', public: p[1].publicKey }, p[0].privateKey, 256), S.deriveBits({ name: 'ECDH', public: p[0].publicKey }, p[1].privateKey, 256), S.deriveBits({ name: 'ECDH', public: p[0].publicKey }, p[1].privateKey, 100),
                      S.deriveKey({ name: 'ECDH', public: p[1].publicKey }, p[0].privateKey, { name: 'AES-GCM', length: 128 }, false, ['encrypt'])]).then(function (r) {
    console.log(hex(r[0]) === hex(r[1]), r[0].byteLength, r[2].byteLength, r[3].algorithm.length, p[0].publicKey.usages.length);
  });
}).then(function () {
  return S.generateKey({ name: 'ECDSA', namedCurve: 'P-521' }, true, ['sign']);
}).catch(function (e) { console.log(e.name); });)JSC",
                 "P-256 true,false,64 public private verify sign P-256 | true true true true EC P-256 sign | P-384 true,false,96 public private verify sign P-384 | true true true true EC P-384 sign | true 32 13 128 0 | NotSupportedError", nullptr, "https://app.example/"));
  // x25519
  CHECK(async_is(R"JSC(function hex(b) { return Array.from(new Uint8Array(b)).map(function (x) { return (x < 16 ? '0' : '') + x.toString(16); }).join(''); }
function unhex(s) { var o = new Uint8Array(s.length / 2); for (var i = 0; i < o.length; i++) o[i] = parseInt(s.substr(i * 2, 2), 16); return o; }
function b64u(b) { var A = 'ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_', u = new Uint8Array(b), o = '', i; for (i = 0; i < u.length; i += 3) { var n = (u[i] << 16) | ((u[i + 1] || 0) << 8) | (u[i + 2] || 0); o += A[(n >> 18) & 63] + A[(n >> 12) & 63] + (i + 1 < u.length ? A[(n >> 6) & 63] : '') + (i + 2 < u.length ? A[n & 63] : ''); } return o; }
var enc = new TextEncoder(), S = crypto.subtle;
function fail(e) { console.log('FAIL', e && e.name, e && e.message); }
function jwkOf(priv, pub) { return { kty: 'OKP', crv: 'X25519', x: b64u(unhex(pub)), d: b64u(unhex(priv)) }; }
var A = jwkOf('77076d0a7318a57d3c16c17251b26645df4c2f87ebc0992ab177fba51db92c2a', '8520f0098930a754748b7ddcb43ef75a0dbf3a0d26381af4eba4a98eaa9b4e6a');
var B = jwkOf('5dab087e624a8a4b79e17f8b83800ee66f3bb1292618b6fd1c2f8b27ff88e0eb', 'de9edb7d7b7dc1b4d35b61c2ece435373f8343c85b78674dadfc7e146f882b4f');
Promise.all([S.importKey('jwk', A, 'X25519', true, ['deriveBits']), S.importKey('jwk', { kty: 'OKP', crv: 'X25519', x: B.x }, 'X25519', true, [])]).then(function (k) {
  return S.deriveBits({ name: 'X25519', public: k[1] }, k[0], 256).then(function (s) { console.log(hex(s)); return S.exportKey('raw', k[1]); });
}).then(function (raw) { console.log(hex(raw)); return S.generateKey('X25519', true, ['deriveBits']); })
.then(function (pair) { return Promise.all([S.exportKey('spki', pair.publicKey), S.exportKey('pkcs8', pair.privateKey)]).then(function (e) { return Promise.all([S.importKey('spki', e[0], 'X25519', true, []), S.importKey('pkcs8', e[1], 'X25519', true, ['deriveBits'])]); }); })
.then(function (k) { console.log(k[0].type, k[1].type, k[1].algorithm.name); return S.generateKey('Ed25519', true, ['sign']); }).catch(function (e) { console.log(e.name); });)JSC",
                 "4a5d9d5ba4ce2de1728e3bf480350f25e07e21c947d19e3376f09b3c1e161742 | de9edb7d7b7dc1b4d35b61c2ece435373f8343c85b78674dadfc7e146f882b4f | public private X25519 | NotSupportedError", nullptr, "https://app.example/"));
  // rsa
  CHECK(async_is(R"JSC(function hex(b) { return Array.from(new Uint8Array(b)).map(function (x) { return (x < 16 ? '0' : '') + x.toString(16); }).join(''); }
function unhex(s) { var o = new Uint8Array(s.length / 2); for (var i = 0; i < o.length; i++) o[i] = parseInt(s.substr(i * 2, 2), 16); return o; }
function b64u(b) { var A = 'ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_', u = new Uint8Array(b), o = '', i; for (i = 0; i < u.length; i += 3) { var n = (u[i] << 16) | ((u[i + 1] || 0) << 8) | (u[i + 2] || 0); o += A[(n >> 18) & 63] + A[(n >> 12) & 63] + (i + 1 < u.length ? A[(n >> 6) & 63] : '') + (i + 2 < u.length ? A[n & 63] : ''); } return o; }
var enc = new TextEncoder(), S = crypto.subtle;
function fail(e) { console.log('FAIL', e && e.name, e && e.message); }
var jwk = {"kty": "RSA", "n": "ly_gCWaj8mFwTtEpLzI32f2kL6-ADXs9rt55Oi5_D6xOAlft3UVCc02bibV7lySpdqDO3fJ9Zy6jfO8ADGKR0yjhDfHNV7XeVYkG_QTD1e7ZdMbPF46l8iuEaQaiDh6FuVomjtjFDHj_LGlC97PajRAV2PPE43wr4kGbNUmhick", "e": "AQAB", "d": "OzOtGCFQK7aKIuL2rJuOkVcoNuATVbQfuF03vVe9u6ZuOa6y30WiusH2GRuu1MWvcluQBgtRndj-fgqcyzzB-wLfIpagbNsRnY_TVOGvZe7yDImJZZdD8cE1y-YOrzmwobz4F2a90tzAWXSCpHv6Gf-ZMaI0U1ZhuH9hqWfg0DE", "p": "xmUKqmLFdjx6C_d_BngZeoqd16d0wbwEpVmTuxhJIERCjxvkOZTP33pl3trJ7wJS5aecFXmU0W2CavTAES7KRQ", "q": "wxXR18-RYsBJQ5KzwseOJRVGw1z-THRd75ek8g1z3nw-vrvRG9lxu7FDlZak_UUZeqvVeAQqvQIUNqwduG5btQ", "dp": "CiHQ6KDAuugdx4ytRRRPIM4Bf6kCsn46soMfo1d7LJWv3IUtI6-w6hXjK_16gKVavHXR59rcudFg7rtvL7F3DQ", "dq": "c9nWVwnN9c3o9Db_h5FISZ9b-ZKU9cQ5MJpmetQgViSEgnI42QgFcYfwcboXWsyZN-8pgu8-jiXY6SrHL4ph7Q", "qi": "T76CrsTM5vDZTpoNJ61XCQb2OBOVwiMh3lqhykjVPi8Q2T1zQkhSM4xx4ruQ_dscLjfyd-ubEHJiVetwJASc0A"}, sigHex = '4b7146c511c67dd98358ded32919e84edf964c6b99b876fcdba36055ba2c9ff1c69bf7894b26da6b939bbe011ef0dd37b9ac97295ef6588ee28603912f02b45d63d4c447c72336b459da0ab02a3a3dbc3e71f97d3e4b00e627460b811d228a2f3022f16220eb4a81d6f2e57ce6a3cea1238b4b16a252debf0eadeec80b2da2d7', oaepHex = '854020ef41eee8099b8ee805287363d68f99cccafadf38f1d0932ad47573a893be5d1baffcf94bd2d5d5714c43b3b7efc7dfced6a009d53ff03943dc17f61940da9f230b10c0a16e079a7fda85065070f2fc095b7955f813242573860260a183daaa1bbcc080b22b3fec4fd23336689e3423160466ab8bb724747a1b60576580', pkcs8Hex = '30820275020100300d06092a864886f70d01010105000482025f3082025b02010002818100972fe00966a3f261704ed1292f3237d9fda42faf800d7b3daede793a2e7f0fac4e0257eddd4542734d9b89b57b9724a976a0ceddf27d672ea37cef000c6291d328e10df1cd57b5de558906fd04c3d5eed974c6cf178ea5f22b846906a20e1e85b95a268ed8c50c78ff2c6942f7b3da8d1015d8f3c4e37c2be2419b3549a189c902030100010281803b33ad1821502bb68a22e2f6ac9b8e91572836e01355b41fb85d37bd57bdbba66e39aeb2df45a2bac1f6191baed4c5af725b90060b519dd8fe7e0a9ccb3cc1fb02df2296a06cdb119d8fd354e1af65eef20c8989659743f1c135cbe60eaf39b0a1bcf81766bdd2dcc0597482a47bfa19ff9931a234535661b87f61a967e0d031024100c6650aaa62c5763c7a0bf77f0678197a8a9dd7a774c1bc04a55993bb18492044428f1be43994cfdf7a65dedac9ef0252e5a79c157994d16d826af4c0112eca45024100c315d1d7cf9162c0494392b3c2c78e251546c35cfe4c745def97a4f20d73de7c3ebebbd11bd971bbb1439596a4fd45197aabd578042abd021436ac1db86e5bb502400a21d0e8a0c0bae81dc78cad45144f20ce017fa902b27e3ab2831fa3577b2c95afdc852d23afb0ea15e32bfd7a80a55abc75d1e7dadcb9d160eebb6f2fb1770d024073d9d65709cdf5cde8f436ff879148499f5bf99294f5c439309a667ad420562484827238d908057187f071ba175acc9937ef2982ef3e8e25d8e92ac72f8a61ed02404fbe82aec4cce6f0d94e9a0d27ad570906f6381395c22321de5aa1ca48d53e2f10d93d73424852338c71e2bb90fddb1c2e37f277eb9b10726255eb7024049cd0', spkiHex = '30819f300d06092a864886f70d010101050003818d0030818902818100972fe00966a3f261704ed1292f3237d9fda42faf800d7b3daede793a2e7f0fac4e0257eddd4542734d9b89b57b9724a976a0ceddf27d672ea37cef000c6291d328e10df1cd57b5de558906fd04c3d5eed974c6cf178ea5f22b846906a20e1e85b95a268ed8c50c78ff2c6942f7b3da8d1015d8f3c4e37c2be2419b3549a189c90203010001';
var msg = enc.encode('hello rsa');
var pubJwk = { kty: 'RSA', n: jwk.n, e: jwk.e };
Promise.all([S.importKey('jwk', jwk, { name: 'RSASSA-PKCS1-v1_5', hash: 'SHA-256' }, true, ['sign']), S.importKey('jwk', pubJwk, { name: 'RSASSA-PKCS1-v1_5', hash: 'SHA-256' }, true, ['verify'])]).then(function (k) {
  console.log(k[0].algorithm.modulusLength, hex(k[0].algorithm.publicExponent), k[0].type, k[1].type);
  return S.sign('RSASSA-PKCS1-v1_5', k[0], msg).then(function (sig) { console.log(hex(sig) === sigHex);
    return Promise.all([S.verify('RSASSA-PKCS1-v1_5', k[1], unhex(sigHex), msg), S.verify('RSASSA-PKCS1-v1_5', k[1], unhex(sigHex), enc.encode('hello rsb')), S.verify('RSASSA-PKCS1-v1_5', k[1], new Uint8Array(128), msg)]); });
}).then(function (r) { console.log(r.join()); }).then(function () {
  return Promise.all([S.importKey('jwk', jwk, { name: 'RSA-PSS', hash: 'SHA-256' }, true, ['sign']), S.importKey('jwk', pubJwk, { name: 'RSA-PSS', hash: 'SHA-256' }, true, ['verify'])]).then(function (k) {
    return S.sign({ name: 'RSA-PSS', saltLength: 32 }, k[0], msg).then(function (sig) {
      return Promise.all([S.verify({ name: 'RSA-PSS', saltLength: 32 }, k[1], sig, msg), S.verify({ name: 'RSA-PSS', saltLength: 20 }, k[1], sig, msg), S.verify({ name: 'RSA-PSS', saltLength: 32 }, k[1], sig, enc.encode('x'))]); });
  });
}).then(function (r) { console.log(r.join()); }).then(function () {
  return Promise.all([S.importKey('jwk', jwk, { name: 'RSA-OAEP', hash: 'SHA-256' }, true, ['decrypt']), S.importKey('spki', unhex(spkiHex), { name: 'RSA-OAEP', hash: 'SHA-256' }, true, ['encrypt'])]).then(function (k) {
    return S.decrypt('RSA-OAEP', k[0], unhex(oaepHex)).then(function (p) { console.log(new TextDecoder().decode(p));
      return S.encrypt({ name: 'RSA-OAEP', label: enc.encode('L') }, k[1], msg); }).then(function (c) { console.log(c.byteLength);
      return S.decrypt({ name: 'RSA-OAEP', label: enc.encode('L') }, k[0], c).then(function (p) { console.log(new TextDecoder().decode(p)); return S.decrypt('RSA-OAEP', k[0], c); }); });
  });
}).catch(function (e) { console.log(e.name); }).then(function () {
  return S.importKey('pkcs8', unhex(pkcs8Hex), { name: 'RSASSA-PKCS1-v1_5', hash: 'SHA-256' }, true, ['sign']).then(function (k) {
    return Promise.all([S.exportKey('pkcs8', k), S.exportKey('jwk', k)]).then(function (e) { console.log(hex(e[0]) === pkcs8Hex, e[1].alg, e[1].p === jwk.p, e[1].qi === jwk.qi, e[1].key_ops.join()); return S.generateKey({ name: 'RSASSA-PKCS1-v1_5', modulusLength: 2048, publicExponent: new Uint8Array([1, 0, 1]), hash: 'SHA-256' }, true, ['sign']); });
  });
}).catch(function (e) { console.log(e.name); });)JSC",
                 "1024 010001 private public | true | true,false,false | true,false,false | hello rsa | 128 | hello rsa | OperationError | true RS256 true true sign | NotSupportedError", nullptr, "https://app.example/"));
  // errors
  CHECK(async_is(R"JSC(function hex(b) { return Array.from(new Uint8Array(b)).map(function (x) { return (x < 16 ? '0' : '') + x.toString(16); }).join(''); }
function unhex(s) { var o = new Uint8Array(s.length / 2); for (var i = 0; i < o.length; i++) o[i] = parseInt(s.substr(i * 2, 2), 16); return o; }
function b64u(b) { var A = 'ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_', u = new Uint8Array(b), o = '', i; for (i = 0; i < u.length; i += 3) { var n = (u[i] << 16) | ((u[i + 1] || 0) << 8) | (u[i + 2] || 0); o += A[(n >> 18) & 63] + A[(n >> 12) & 63] + (i + 1 < u.length ? A[(n >> 6) & 63] : '') + (i + 2 < u.length ? A[n & 63] : ''); } return o; }
var enc = new TextEncoder(), S = crypto.subtle;
function fail(e) { console.log('FAIL', e && e.name, e && e.message); }
var out = [];
function tryIt(name, p) { return p.then(function () { out.push(name + ':ok'); }, function (e) { out.push(name + ':' + e.name); }); }
S.generateKey({ name: 'HMAC', hash: 'SHA-256' }, false, ['sign']).then(function (h) {
  return tryIt('md5', S.digest('MD5', new Uint8Array(1))).then(function () {
  return tryIt('notextractable', S.exportKey('raw', h)); }).then(function () {
  return tryIt('wrongusage', S.verify('HMAC', h, new Uint8Array(32), new Uint8Array(1))); }).then(function () {
  return tryIt('wrongalg', S.sign('ECDSA', h, new Uint8Array(1))); }).then(function () {
  return tryIt('emptyusages', S.generateKey({ name: 'AES-GCM', length: 128 }, true, [])); }).then(function () {
  return tryIt('badusage', S.generateKey({ name: 'AES-GCM', length: 128 }, true, ['sign'])); }).then(function () {
  return tryIt('badlength', S.generateKey({ name: 'AES-GCM', length: 100 }, true, ['encrypt'])); }).then(function () {
  return tryIt('badraw', S.importKey('raw', new Uint8Array(5), 'AES-GCM', true, ['encrypt'])); }).then(function () {
  return tryIt('badformat', S.importKey('spki', new Uint8Array(5), 'AES-GCM', true, ['encrypt'])); }).then(function () {
  return tryIt('noargs', S.digest()); }).then(function () {
  return tryIt('hkdfextractable', S.importKey('raw', new Uint8Array(5), 'HKDF', true, ['deriveBits'])); }).then(function () {
  return tryIt('badpoint', S.importKey('raw', new Uint8Array(65), { name: 'ECDSA', namedCurve: 'P-256' }, true, ['verify'])); }).then(function () {
  return tryIt('gcmiv', S.generateKey({ name: 'AES-GCM', length: 128 }, true, ['encrypt']).then(function (k) { return S.encrypt({ name: 'AES-GCM', iv: new Uint8Array(16) }, k, new Uint8Array(1)); })); });
}).then(function () { console.log(out.join(' ')); try { new CryptoKey() } catch (e) { console.log(e.name) } });)JSC",
                 "md5:NotSupportedError notextractable:InvalidAccessError wrongusage:InvalidAccessError wrongalg:InvalidAccessError emptyusages:SyntaxError badusage:SyntaxError badlength:OperationError badraw:DataError badformat:NotSupportedError noargs:TypeError hkdfextractable:SyntaxError badpoint:DataError gcmiv:NotSupportedError | TypeError", nullptr, "https://app.example/"));
  // IndexedDB
  CHECK(async_is("var open = indexedDB.open('shop', 1); open.onupgradeneeded = function () { var db = open.result; var s = db.createObjectStore('items', { keyPath: 'id' }); s.createIndex('byName', 'name', { unique: false }); s.add({ id: 1, name: 'pen' }); s.add({ id: 2, name: 'ink' }); };"
                 "open.onsuccess = function () { var db = open.result; var tx = db.transaction('items', 'readwrite'); var st = tx.objectStore('items'); st.put({ id: 3, name: 'cap' }); var all = st.getAll(); var by = st.index('byName').get('ink');"
                 "tx.oncomplete = function () { console.log(db.name, db.version, all.result.length, by.result.id, db.objectStoreNames.contains('items')); }; };", "shop 1 3 2 true", nullptr, "https://app.example/"));
  CHECK(async_is("var open = indexedDB.open('c', 1); open.onupgradeneeded = function () { var s = open.result.createObjectStore('n', { autoIncrement: true }); s.add('a'); s.add('b'); s.add('c'); };"
                 "open.onsuccess = function () { var seen = []; var cur = open.result.transaction('n').objectStore('n').openCursor(IDBKeyRange.lowerBound(2)); cur.onsuccess = function () { var c = cur.result; if (c) { seen.push(c.key + c.value); c.continue(); } else console.log(seen.join()); }; };", "2b,3c", nullptr, "https://app.example/"));
  // Web Workers
  CHECK(async_is("var src = 'onmessage = function (e) { postMessage({ doubled: e.data.n * 2, tag: typeof self, name: self.name }); };'; var w = new Worker(URL.createObjectURL(new Blob([src])), { name: 'calc' });"
                 "w.onmessage = function (e) { console.log(e.data.doubled, e.data.tag, e.data.name, e instanceof MessageEvent); w.terminate(); }; w.postMessage({ n: 21 });", "42 object calc true", nullptr, "https://app.example/"));
  CHECK(async_is("var src = 'addEventListener(\"message\", function (e) { postMessage([e.data instanceof Map, e.data.get(\"k\"), new Date(0).getTime()]); });'; var w = new Worker(URL.createObjectURL(new Blob([src])));"
                 "w.addEventListener('message', function (e) { console.log(JSON.stringify(e.data)); w.terminate(); }); w.postMessage(new Map([['k', [1, undefined, NaN]]]));", "[true,[1,null,null],0]", nullptr, "https://app.example/"));
  CHECK(async_is("var src = 'throw new Error(\"worker broke\");'; var w = new Worker(URL.createObjectURL(new Blob([src]))); w.onerror = function (e) { console.log('error:', e.message); w.terminate(); };", "error: Error: worker broke", nullptr, "https://app.example/"));
  CHECK(async_is("var w = new Worker(URL.createObjectURL(new Blob(['onmessage = function (e) { postMessage(\"first\"); close(); };']))); var got = []; w.onmessage = function (e) { got.push(e.data); }; w.postMessage(1); w.postMessage(2);"
                 "setTimeout(function () { console.log(got.join(), typeof w.terminate); }, 80);", "first function", nullptr, "https://app.example/"));
  CHECK(async_is("var src = 'onmessage = function (e) { var bytes = new TextEncoder().encode(e.data); postMessage([bytes.length, new TextDecoder().decode(bytes), btoa(\"hello\"), atob(\"aGVsbG8=\"), typeof fetch]); };'; var w = new Worker(URL.createObjectURL(new Blob([src])));"
                 "w.onmessage = function (e) { console.log(JSON.stringify(e.data)); w.terminate(); }; w.postMessage('héllo');", "[6,\"héllo\",\"aGVsbG8=\",\"hello\",\"function\"]", nullptr, "https://app.example/"));
  // (a script of another origin is not an exception of the constructor: the Worker object hears a plain error event)
  CHECK(async_is("var r = []; try { new Worker('https://other.example/w.js').onerror = function (e) { console.log('error event', e.constructor === Event); this.terminate(); }; } catch (e) { r.push(e.name); } try { new Worker(); } catch (e) { r.push(e.name); } console.log(r.join());", "TypeError | error event true", nullptr, "https://app.example/"));
  CHECK(async_is("var src = 'var n = 0; onmessage = function () { n++; postMessage(n + \":\" + (typeof importScripts) + \":\" + typeof Promise + \":\" + [1, 2, 3].map(function (x) { return x * 2; }).join(\"\")); };'; var w = new Worker(URL.createObjectURL(new Blob([src])));"
                 "var seen = []; w.onmessage = function (e) { seen.push(e.data); if (seen.length === 2) { console.log(seen.join('|')); w.terminate(); } }; w.postMessage(0); w.postMessage(0);", "1:function:function:246|2:function:function:246", nullptr, "https://app.example/"));
  // shadow trees: events and styles
  CHECK(async_is("var host = document.createElement('div'); document.body.appendChild(host); var root = host.attachShadow({ mode: 'open' }); root.innerHTML = '<button id=b>go</button>'; var b = root.getElementById('b'); var seen = [];"
                 "document.addEventListener('click', function (e) { seen.push('doc:' + (e.target === host)); }); host.addEventListener('click', function (e) { seen.push('host:' + (e.target === host)); }); root.addEventListener('click', function (e) { seen.push('root:' + (e.target === b)); }); b.addEventListener('click', function (e) { seen.push('btn:' + (e.target === b)); });"
                 "b.click(); console.log(seen.join());", "btn:true,root:true,host:true,doc:true", nullptr, "https://app.example/"));
  CHECK(async_is("var host = document.createElement('div'); document.body.appendChild(host); var root = host.attachShadow({ mode: 'open' }); root.innerHTML = '<i id=i></i>'; var seen = [];"
                 "host.addEventListener('ping', function () { seen.push('host'); }); root.addEventListener('ping', function () { seen.push('root'); }); document.addEventListener('ping', function () { seen.push('doc'); });"
                 "root.getElementById('i').dispatchEvent(new Event('ping', { bubbles: true })); root.getElementById('i').dispatchEvent(new Event('ping', { bubbles: true, composed: true })); console.log(seen.join());", "root,root,host,doc", nullptr, "https://app.example/"));
  // WebSocket
  CHECK(async_is("var log = []; var ws = new WebSocket('wss://sock.example/echo', ['chat', 'v2']); log.push(ws.readyState); ws.onopen = function () { log.push('open:' + ws.readyState + ':' + ws.protocol); ws.send('hi'); ws.send(new Uint8Array([1, 2])); };"
                 "ws.onmessage = function (e) { log.push(typeof e.data === 'string' ? e.data : (e.data instanceof Blob ? 'blob' : 'other')); if (log.length >= 4) ws.close(1000, 'bye'); };"
                 "ws.onclose = function (e) { log.push('close:' + e.code + ':' + e.wasClean + ':' + ws.readyState); console.log(log.join('|')); };", "0|open:1:chat|echo:hi|blob|close:1000:true:3", nullptr, "https://app.example/"));
  CHECK(async_is("var ws = new WebSocket('wss://sock.example/echo'); ws.binaryType = 'arraybuffer'; ws.onopen = function () { ws.send(new Uint8Array([7, 8, 9])); }; ws.onmessage = function (e) { console.log(e.data instanceof ArrayBuffer, e.data.byteLength, e.origin); ws.close(); };", "true 3 https://sock.example", nullptr, "https://app.example/"));
  CHECK(async_is("var log = []; var ws = new WebSocket('wss://refused.example/'); ws.onerror = function () { log.push('error'); }; ws.onclose = function (e) { log.push('close:' + e.code + ':' + e.wasClean); console.log(log.join()); };", "error,close:1006:false", nullptr, "https://app.example/"));
  CHECK(async_is("var log = []; var ws = new WebSocket('wss://fails.example/'); ws.onopen = function () { log.push('open'); }; ws.onerror = function () { log.push('error'); }; ws.onclose = function (e) { log.push('close:' + e.code); console.log(log.join()); };", "error,close:1006", nullptr, "https://app.example/"));
  CHECK(async_is("var r = []; try { new WebSocket('ftp://x/'); } catch (e) { r.push(e.name); } try { new WebSocket('ws://x/#frag'); } catch (e) { r.push(e.name); } try { new WebSocket('ws://insecure.example/'); } catch (e) { r.push(e.name); } try { var w = new WebSocket('wss://sock.example/'); w.send('early'); } catch (e) { r.push(e.name); } try { w.close(1234); } catch (e) { r.push(e.name); } console.log(r.join());",
                 "SyntaxError,SyntaxError,SecurityError,InvalidStateError,InvalidAccessError", nullptr, "https://app.example/"));
  CHECK(async_is("var ws = new WebSocket('wss://sock.example/'); console.log(WebSocket.CONNECTING, WebSocket.OPEN, WebSocket.CLOSING, WebSocket.CLOSED, ws.CLOSED, ws.url, ws.readyState, ws.extensions === '', ws instanceof EventTarget);", "0 1 2 3 3 wss://sock.example/ 0 true true", nullptr, "https://app.example/"));
  CHECK(async_is("var log = []; var ws = new WebSocket('wss://sock.example/'); ws.addEventListener('open', function () { log.push('open'); ws.close(); log.push('state' + ws.readyState); }); ws.addEventListener('close', function (e) { log.push('closed' + e.code); console.log(log.join()); });", "open,state2,closed1000", nullptr, "https://app.example/"));
  // unhandled rejections, the error event and idle callbacks
  CHECK(async_is("window.addEventListener('unhandledrejection', function (e) { console.log('ur', e.reason, e.promise instanceof Promise, typeof e.preventDefault); e.preventDefault(); }); Promise.reject('boom');", "ur boom true function"));
  CHECK(async_is("window.onunhandledrejection = function (e) { console.log('on', e.reason.message); e.preventDefault(); }; (async function () { throw new Error('inner'); })();", "on inner"));
  CHECK(async_is("window.addEventListener('error', function (e) { console.log('err', typeof e.message); }); document.body.addEventListener('click', function () { throw new Error('x'); }); document.body.click();", "err string | error: Uncaught Error: x (in click) | script error: Error: x"));
  CHECK(async_is("var order = []; var id = requestIdleCallback(function (d) { order.push('idle:' + d.didTimeout + typeof d.timeRemaining()); }); var gone = requestIdleCallback(function () { order.push('NO'); }); cancelIdleCallback(gone); setTimeout(function () { console.log(order.join()); }, 50);", "idle:falsenumber"));
  CHECK(async_is("var got = []; onmessage = function (e) { got.push(e.data) }; postMessage(1, '*'); postMessage('two'); postMessage([3], { targetOrigin: '*' }); postMessage(null, '/'); setTimeout(function () { console.log(JSON.stringify(got)) }, 10);", "[1,\"two\",[3],null]"));
  CHECK(async_is("var got = 0; onmessage = function () { got++ }; postMessage('x', 'https://other.example'); postMessage('x', 'https://app.example'); postMessage('y', 'https://app.example:443/path'); try { postMessage('x', 'not an origin') } catch (e) { console.log(e.name) } setTimeout(function () { console.log(got) }, 10);", "SyntaxError | 2"));
  CHECK(async_is("try { postMessage(function () {}, '*') } catch (e) { console.log(e.name, e.code) } try { postMessage({ f: function () {} }, '*') } catch (e) { console.log(e.name) } try { postMessage(document.body, '*') } catch (e) { console.log(e.name) } try { postMessage() } catch (e) { console.log(e.name) }", "DataCloneError 25 | DataCloneError | DataCloneError | TypeError"));
  CHECK(async_is("onmessage = function (e) { var d = e.data; console.log(d.self === d, d.list[0] === d.list[1], d.list[2] === d, d.list[3] === d.list) }; var o = { list: [] }; o.self = o; var shared = { x: 1 }; o.list.push(shared, shared, o, o.list); postMessage(o, '*');", "true true true true"));
  CHECK(async_is("onmessage = function (e) { console.log(e.data.length, e.data[0], e.data[1]) }; postMessage(new Uint8Array([7, 8, 9]), '*'); onmessage2 = 1;", "3 7 8"));
  CHECK(async_is("onmessage = function (e) { console.log(e.data.size, e.data.type, e.data.name) }; postMessage(new File(['abc'], 'f.txt', { type: 'text/plain' }), '*');", "3 text/plain f.txt"));
  // message events are tasks: they come after the script, in order, and handlers can be removed
  CHECK(async_is("var log = []; function h(e) { log.push('h' + e.data); removeEventListener('message', h) } addEventListener('message', h); addEventListener('message', function (e) { log.push('g' + e.data) }); postMessage(1, '*'); postMessage(2, '*'); log.push('sync'); setTimeout(function () { console.log(log.join()) }, 10);", "sync,h1,g1,g2"));
  // MessageChannel
  CHECK(async_is("var c = new MessageChannel(); c.port1.onmessage = function (e) { console.log('port1 got', e.data, e.target === c.port1) }; c.port2.postMessage('hello'); c.port2.postMessage({ n: 2 }); console.log(typeof c.port1.start, c.port1 instanceof MessagePort, c.port1 !== c.port2);", "function true true | port1 got hello true | port1 got {n: 2} true"));
  CHECK(async_is("var c = new MessageChannel(); var log = []; c.port1.onmessage = function (e) { log.push('1:' + e.data); c.port1.postMessage('pong ' + e.data) }; c.port2.onmessage = function (e) { log.push('2:' + e.data) }; c.port2.postMessage('ping'); setTimeout(function () { console.log(log.join()) }, 20);", "1:ping,2:pong ping"));
  CHECK(async_is("var c = new MessageChannel(); var log = []; c.port1.addEventListener('message', function (e) { log.push(e.data) }); c.port2.postMessage('early'); setTimeout(function () { log.push('before start'); c.port1.start(); setTimeout(function () { console.log(log.join()) }, 10) }, 10);", "before start,early"));
  CHECK(async_is("var c = new MessageChannel(); c.port1.onmessage = function () { console.log('NO') }; c.port1.close(); c.port2.postMessage('x'); c.port1.postMessage('y'); setTimeout(function () { console.log('quiet') }, 10);", "quiet"));
  // a port can be sent in a message (and is then the receiver's)
  CHECK(async_is("var c = new MessageChannel(); onmessage = function (e) { var p = e.ports[0]; console.log(e.data, e.ports.length, p instanceof MessagePort); p.onmessage = function (m) { console.log('on moved port', m.data); p.postMessage('reply') } };"
                 "c.port1.onmessage = function (m) { console.log('port1', m.data) }; postMessage('here', '*', [c.port2]); try { c.port2.postMessage('detached') } catch (e) { console.log(e.name) } c.port1.postMessage('to moved');",
                 "here 1 true | on moved port to moved | port1 reply"));
  CHECK(async_is("var c = new MessageChannel(); try { postMessage('x', '*', [c.port2, c.port2]) } catch (e) { console.log('dup ' + e.name) } try { c.port1.postMessage(1, [c.port1]) } catch (e) { console.log(e.name) } try { new MessagePort() } catch (e) { console.log(e.name) }", "dup DataCloneError | DataCloneError | TypeError"));   // (a port listed twice cannot be transferred twice)
  // BroadcastChannel
  CHECK(async_is("var a = new BroadcastChannel('news'), b = new BroadcastChannel('news'), other = new BroadcastChannel('other'); b.onmessage = function (e) { console.log('b', e.data.v, e.origin, e.target === b) }; a.onmessage = function () { console.log('NO a') }; other.onmessage = function () { console.log('NO other') }; a.postMessage({ v: 42 }); setTimeout(function () { b.close(); try { b.postMessage(1) } catch (e) { console.log(e.name) } }, 10);", "b 42 https://app.example true | InvalidStateError"));
  CHECK(windows_are("var c = new BroadcastChannel('room'); c.onmessage = function (e) { console.log('A got', JSON.stringify(e.data)) }; c.postMessage({ from: 'A' });", "var c = new BroadcastChannel('room'); c.onmessage = function (e) { console.log('B got', JSON.stringify(e.data)); c.postMessage('reply') }; var d = new BroadcastChannel('elsewhere'); d.onmessage = function () { console.log('NO') };",
                    "A: A got \"reply\" / B: B got {\"from\":\"A\"}"));
  // structuredClone
  CHECK(js("", "var o = { a: [1, 2], d: new Date(9), n: { deep: true } }; o.me = o; var c = structuredClone(o); console.log(c !== o, c.a !== o.a, c.a.join(), c.d.getTime(), c.n.deep, c.me === c, c.d instanceof Date); try { structuredClone(function () {}) } catch (e) { console.log(e.name) } console.log(structuredClone(undefined), structuredClone(null), structuredClone('s'), structuredClone(NaN))",
           "true true 1,2 9 true true true | DataCloneError | undefined null s NaN"));
  CHECK(js("", "var e = structuredClone(new RangeError('boom')); console.log(e instanceof RangeError, e.message)", "true boom"));
}

static void test_history_api() {
  // pushState / replaceState: the state, the address, the browser told
  {
    TestAllocator a;
    {
      FakeEnvironment env(a);
      MediaEnvironment media;
      Page page(a, env, "https://app.example/dir/page.html?x=1", media, true);
      page.load("<script>console.log(history.state, history.length); history.pushState({ n: 1, when: new Date(7) }, 'title', 'next?y=2#h'); console.log(history.state.n, history.state.when.getTime(), location.href, history.state === history.state);"
                "history.replaceState(null, '', '/other'); console.log(history.state, location.pathname); history.pushState(undefined, '', '?q'); console.log(history.state, location.search);"
                "history.pushState('str'); console.log(history.state, location.href); history.pushState(5, '', location.href + '#frag');"
                "try { history.pushState({}, '', 'https://evil.example/') } catch (e) { console.log(e.name) } try { history.pushState({}, '', 'http://app.example/') } catch (e) { console.log(e.name) } try { history.pushState(function () {}) } catch (e) { console.log(e.name) }</script>");
      CHECK(std::string(page.log().data(), page.log().size()) == "null 3\n1 7 https://app.example/dir/next?y=2#h true\nnull /other\nnull ?q\nstr https://app.example/other?q\nSecurityError\nSecurityError\nDataCloneError\n");
      CHECK(env.states.size() == 5);
      if (env.states.size() == 5) {
        CHECK(env.states[0].find("push https://app.example/dir/next?y=2#h ") == 0);
        CHECK(env.states[1] == "replace https://app.example/other null");
        CHECK(env.states[2] == "push https://app.example/other?q");
        CHECK(env.states[3].find("push https://app.example/other?q \"str\"") == 0 || env.states[3].find("push https://app.example/other?q ") == 0);
      }
    }
    CHECK(a.live == 0);
  }
  // the browser goes to another entry of the same document: popstate (with the state) and hashchange
  {
    TestAllocator a;
    {
      FakeEnvironment env(a);
      MediaEnvironment media;
      Page page(a, env, "https://app.example/p", media, true);
      page.load("<script>addEventListener('popstate', function (e) { console.log('popstate', JSON.stringify(e.state), history.state === e.state, location.href, e instanceof PopStateEvent) }); addEventListener('hashchange', function (e) { console.log('hashchange', e.oldURL, e.newURL) }); onpopstate = null;</script>");
      page.traverse("https://app.example/p#a", StringView(), false);
      page.traverse("https://app.example/p#a", "{\"$\":\"o\",\"p\":{\"n\":1}}", true);
      page.traverse("https://app.example/other", StringView("{\"$\":\"o\",\"p\":{\"k\":\"v\"}}"), true);
      CHECK(std::string(page.log().data(), page.log().size()) == "popstate null true https://app.example/p#a true\nhashchange https://app.example/p https://app.example/p#a\npopstate {\"n\":1} true https://app.example/p#a true\npopstate {\"k\":\"v\"} true https://app.example/other true\n");
    }
    CHECK(a.live == 0);
  }
  // a page opened at an entry that has state sees it
  {
    TestAllocator a;
    {
      FakeEnvironment env(a);
      MediaEnvironment media;
      Page page(a, env, "https://app.example/p", media, true);
      page.set_history_state("{\"$\":\"o\",\"p\":{\"restored\":true}}", true);
      page.load("<script>console.log(JSON.stringify(history.state))</script>");
      CHECK(std::string(page.log().data(), page.log().size()) == "{\"restored\":true}\n");
    }
    CHECK(a.live == 0);
  }
  // changing the fragment: hashchange comes as a task, once; the browser is told
  {
    TestAllocator a;
    {
      FakeEnvironment env(a);
      MediaEnvironment media;
      Page page(a, env, "https://app.example/p", media, true);
      page.load("<script>addEventListener('hashchange', function (e) { console.log('hashchange', e.oldURL, e.newURL, location.hash) }); location.hash = 'one'; location.hash = '#one'; console.log('sync', location.hash); setTimeout(function () { location.hash = ''; }, 5);</script>");
      page.run_due_timers(1e18);
      page.run_due_timers(1e18);
      CHECK(std::string(page.log().data(), page.log().size()) == "sync #one\nhashchange https://app.example/p https://app.example/p#one #one\nhashchange https://app.example/p#one https://app.example/p \n");
      CHECK(env.hashes.size() >= 2);
    }
    CHECK(a.live == 0);
  }
}

// The fonts a page brings with it: only what the text on show needs is fetched, from the first source that works, relative to the style sheet that names it;
// scripts then measure with it, and a page without such rules has no list.
static void test_page_fonts() {
  TestAllocator a;
  {
    FakeEnvironment env(a);
    const ConstByteView mono = font::bundled_mono_faces()[0].woff;
    const std::string file(reinterpret_cast<const char*>(mono.data()), mono.size());
    env.blobs["https://app.example/lib/fonts/mine.woff"] = file;
    env.blobs["https://app.example/lib/fonts/bold.woff"] = file;
    env.blobs["https://app.example/lib/fonts/broken.ttf"] = "not a font";
    env.blobs["https://app.example/lib/pics/dot.png"] = make_picture(a, 4, 4, 0xFFFF0000u);
    env.files["https://app.example/lib/css/sheet.css"] =
        "/* url(not/this) */ @font-face { font-family: Mine; src: url(../fonts/mine.eot); src: url('../fonts/mine.eot?#iefix') format('embedded-opentype'), url(../fonts/mine.woff2) format('woff2'),"
        " url(\"../fonts/broken.ttf\") format('truetype'), url( ../fonts/mine.woff ) format('woff') }"
        "@font-face { font-family: Mine; font-weight: bold; src: url(../fonts/bold.woff) }"
        "@font-face { font-family: Lost; src: url(../fonts/lost.woff) }"
        "#pic { background: url(../pics/dot.png); width: 9px; height: 9px }";
    MediaEnvironment media;
    media.width = 400;
    media.height = 300;
    font::FontSet fonts(a);
    fonts.add_bundled_fonts();
    Page page(a, env, "https://app.example/course/page.html", media, true);
    page.set_layout_fonts(&fonts);
    page.load("<link rel=stylesheet href='/lib/css/sheet.css'><span id=m style='font-family:Mine'>iiii</span><br><span id=r style='font-family:monospace'>iiii</span><br>"
              "<span id=s>iiii</span><br><span id=l style='font-family:Lost'>iiii</span><div id=pic></div><b id=b style='font-family:Mine;display:none'>iiii</b>"
              "<script>var w = function (id) { return document.getElementById(id).getBoundingClientRect().width; };"
              "addEventListener('scroll', function () { console.log(w('m') === w('r'), w('m') > w('s'), w('l') === w('s')); document.getElementById('b').style.display = ''; });</script>");
    PagePicture picture(a);
    auto count = [&](const char* part) {
      int n = 0;
      for (const std::string& f : env.fetched) n += f.find(part) != std::string::npos;
      return n;
    };
    CHECK(page.render_picture(&picture, fonts));
    CHECK(picture.fonts && picture.fonts->faces.count() == 3 && picture.fonts->faces[0]->file && !picture.fonts->faces[1]->file && picture.fonts->faces[2]->failed);
    CHECK(count("lib/fonts/mine.woff") == 2 && count("broken.ttf") == 1 && count("lost.woff") == 1 && count("bold.woff") == 0 && count("eot") == 0 && count("woff2") == 1);
    CHECK(count("lib/pics/dot.png") == 1 && count("not/this") == 0);
    page.set_scroll({0, 1});
    page.run_due_timers(1e12);
    CHECK(std::string(page.log().data(), page.log().size()) == "true true true\n");
    PagePicture again(a);
    CHECK(page.render_picture(&again, fonts));   // (the bold text shows now)
    CHECK(count("bold.woff") == 1 && count("lib/fonts/mine.woff") == 2 && count("lost.woff") == 1 && again.fonts->faces[1]->file);
    Page plain(a, env, "https://app.example/", media, false);
    plain.load("<p>iiii");
    PagePicture none(a);
    CHECK(plain.render_picture(&none, fonts) && !none.fonts);
  }
  {
    auto rebased = [&](const std::string& css) {
      String out(a);
      CHECK(rebase_css_urls(a, StringView(css.data(), css.size()), "https://h.example/a/b/s.css", &out));
      return std::string(out.data(), out.size());
    };
    CHECK(rebased("a{b:url(x.png)}") == "a{b:url(\"https://h.example/a/b/x.png\")}");
    CHECK(rebased("a{b:URL( '../x.png?q=1' ) c}") == "a{b:URL( \"https://h.example/a/x.png?q=1\" ) c}");
    CHECK(rebased("url(/s.svg#i)") == "url(\"https://h.example/s.svg#i\")");
    for (const char* same : {"", "a{b:url(data:image/png;base64,AA==)}", "url(https://o.example/x)", "url(#id)", "'url(x)'", "/* url(x) */", "curl(x)", "url(x\\)y)", "url()", "url(x", "url('x", "url('x'", "url(", "'\\", "/*", "\\"})
      CHECK(rebased(same) == same);
    const std::string whole = "@font-face{src:url('a.woff') format('woff'),url(b.ttf)} /* c */ d{e:'f\\'g' url(h i) url(j)}";
    for (size_t cut = 0; cut <= whole.size(); ++cut) rebased(whole.substr(0, cut));
    for (size_t i = 0; i < whole.size(); ++i)
      for (int bit = 0; bit < 8; ++bit) {
        std::string flipped = whole;
        flipped[i] = static_cast<char>(flipped[i] ^ (1 << bit));
        rebased(flipped);
      }
  }
  CHECK(a.live == 0);
}

// What a page printed since the last time, and a way to run a script in it later: through an element with id=run (kRunner).
struct PageTalk {
  Page& page;
  size_t told = 0;
  std::string said() {
    const std::string all(page.log().data(), page.log().size());
    const std::string fresh = all.substr(told);
    told = all.size();
    return fresh;
  }
  std::string run(const char* code) {
    said();
    for (uint32_t serial = 1; dom::Node* n = page.document().by_serial(serial); ++serial) {
      StringView id;
      if (!n->is_element() || !dom::get_attribute(n, "id", &id) || !id.equals("run")) continue;
      dom::set_attribute(n, "data-code", code);
      page.click(serial, 0, 0);
      break;
    }
    return said();
  }
};
static const char kRunner[] = "<i id=run onclick=\"new Function(this.getAttribute('data-code'))()\"></i>";

static std::string read_text_file(const char* path);
// Fonts made by scripts are drawn with, in the page and on canvases, and document.fonts says what the engine loads by itself.
static void test_script_fonts() {
  TestAllocator a;
  MediaEnvironment media;
  media.width = 400;
  media.height = 300;
  // (shapes: 1000 units to the em; the letters A and B, made by scripts/gen_web_font_test_data.py)
  const std::string shapes = read_text_file("tests/data/webfonts/shapes.woff2"), otf = read_text_file("tests/data/webfonts/shapes.otf");
  CHECK(!shapes.empty() && !otf.empty());
  {
    FakeEnvironment env(a);
    for (const char* name : {"one", "two"}) env.net.answers[std::string("GET https://app.example/f/") + name + ".woff2"] = {200, "Content-Type: font/woff2\r\n", shapes};
    env.blobs["https://app.example/f/css.otf"] = otf;
    font::FontSet fonts(a);
    fonts.add_bundled_fonts();
    Page page(a, env, "https://app.example/p/page.html", media, true);
    page.set_layout_fonts(&fonts);
    PageTalk talk{page};
    page.load((std::string(kRunner) + "<style>@font-face { font-family: Css; src: url(/f/css.otf) } @font-face { font-family: Gone; src: local(No Such), url(/f/gone.woff) } @font-face { font-family: Idle; src: url(/f/idle.woff) }"
              "@font-face { font-family: Here; src: local('Courier New Bold') } span { font-size: 40px }</style>"
              "<span id=plain>AB</span> <span id=one style='font-family:One'>AB</span> <span id=two style='font-family:Two'>AB</span> <span id=css style='font-family:Css'>AB</span>"
              "<span id=gone style='font-family:Gone'>AB</span> <span id=here style='font-family:Here'>AB</span> <span id=bold style='font-family:monospace;font-weight:bold'>AB</span><canvas id=c width=100 height=50></canvas>"
              "<script>var w = function (id) { return Math.round(document.getElementById(id).getBoundingClientRect().width * 10) / 10; }, fonts = document.fonts;"
              "var bytes = fetch('/f/one.woff2').then(function (r) { return r.arrayBuffer(); }), one, two, names = function (e) { return e.type + ' ' + e.fontfaces.map(function (f) { return f.family; }).join(); };"
              "['loading', 'loadingdone', 'loadingerror'].forEach(function (n) { fonts.addEventListener(n, function (e) { console.log(names(e)); }); });"
              "fonts.ready.then(function () { console.log('ready', Array.from(fonts).map(function (f) { return f.family + ' ' + f.status; }).join()); });</script>").c_str());
    page.run_due_timers(1);
    CHECK(talk.said() == "");
    PagePicture picture(a);
    CHECK(page.render_picture(&picture, fonts));
    page.run_due_timers(2);
    CHECK(talk.said() == "loading \nloadingdone Css,Here\nloadingerror Gone\nready Css loaded,Gone error,Idle unloaded,Here loaded\n");
    CHECK(!page.changed());
    CHECK(talk.run("console.log(w('css') !== w('plain'), w('gone') === w('plain'), w('here') === w('bold'), w('one') === w('plain'))") == "true true true true\n");
    // from bytes: at once once it is loaded, on the page and on a canvas
    talk.run("bytes.then(function (b) { one = new FontFace('One', b); console.log(one.status); fonts.add(one); return one.loaded; }).then(function (f) { console.log(f === one, one.status, w('one') === w('css'));"
             "var x = document.getElementById('c').getContext('2d'); x.font = '40px One, serif'; console.log(Math.abs(x.measureText('AB').width - w('css')) < 0.1); })");
    for (int i = 0; i < 4; ++i) page.run_due_timers(1e18);
    const std::string log(page.log().data(), page.log().size());
    CHECK(log.find("true loaded true\ntrue\n") != std::string::npos && log.find("loadingdone One\n") != std::string::npos);
    if (log.find("true loaded true\ntrue\n") == std::string::npos) printf("%s\n", log.c_str());
    CHECK(page.changed());
    CHECK(page.render_picture(&picture, fonts) && picture.fonts->faces.count() == 5 && picture.fonts->faces[4]->file);
    // from an address: loaded when text needs it, and the page is drawn again
    CHECK(talk.run("two = new FontFace('Two', 'url(../f/two.woff2)'); fonts.add(two); console.log(two.status)") == "unloaded\n");
    for (int i = 0; i < 6; ++i) {
      if (page.changed()) CHECK(page.render_picture(&picture, fonts));
      page.run_due_timers(1e18);
    }
    CHECK(!page.changed() && talk.run("console.log(two.status, w('two') === w('css'))") == "loaded true\n");
    CHECK(picture.fonts->faces.count() == 6 && picture.fonts->faces[5]->file);
    // another family, other characters, and out again
    CHECK(talk.run("two.family = 'Zwei'; console.log(w('two') === w('plain')); two.family = '\"Two\"'; console.log(w('two') === w('css')); two.unicodeRange = 'U+61'; console.log(w('two') === w('plain'));"
                   "two.unicodeRange = 'U+41-42'; console.log(w('two') === w('css'), fonts.delete(two), w('two') === w('plain'), fonts.size); fonts.clear(); console.log(w('one') === w('plain'), fonts.size);"
                   "fonts.add(one); console.log(w('one') === w('css'))") == "true\ntrue\ntrue\ntrue true true 5\ntrue 4\ntrue\n");
    CHECK(page.render_picture(&picture, fonts) && picture.fonts->faces.count() == 5 && picture.fonts->faces[4]->file);
    // nobody asked for the font no text uses
    for (const std::string& f : env.fetched) CHECK(f.find("idle") == std::string::npos);
  }
  CHECK(a.live == 0);
}

// Ligatures, kerning and the other features of a font, variable fonts, and what @font-face says about the size and the height of one.
static void test_font_settings() {
  TestAllocator a;
  MediaEnvironment media;
  media.width = 800;
  media.height = 600;
  {
    FakeEnvironment env(a);
    for (const char* name : {"variable.ttf", "layout.ttf"}) env.blobs[std::string("https://app.example/") + name] = read_text_file((std::string("tests/data/webfonts/") + name).c_str());
    font::FontSet fonts(a);
    fonts.add_bundled_fonts();
    Page page(a, env, "https://app.example/page.html", media, true);
    page.set_layout_fonts(&fonts);
    PageTalk talk{page};
    // (both fonts have 1000 units to the em: with letters of 100 pixels ten are one)
    page.load((std::string(kRunner) + "<style>@font-face{font-family:V;src:url(variable.ttf) format('truetype-variations')} @font-face{font-family:Set;src:url(variable.ttf);font-weight:400}"
              "@font-face{font-family:L;src:url(layout.ttf)} @font-face{font-family:Half;src:url(layout.ttf);size-adjust:50%;ascent-override:100%;descent-override:20%;line-gap-override:0%}"
              "@font-face{font-family:Lig;src:url(layout.ttf);font-feature-settings:'liga' 0}"
              "div{font:100px V;font-optical-sizing:none} .l{font-family:L} span{white-space:pre}</style>"
              "<div><span id=v>A</span> <span id=v7 style='font-weight:700'>A</span> <span id=v9 style='font-weight:900'>A</span> <span id=s9 style='font-variation-settings:\"wght\" 900'>A</span>"
              "<span id=set style='font-family:Set;font-weight:900'>A</span> <span id=wide style='font-stretch:150%'>A</span> <span id=w2 style='font-variation-settings:\"wdth\" 150'>A</span>"
              "<span id=up style='font-variation-settings:\"wght\" 650, \"wdth\" 120'>A</span></div>"
              "<div class=l><span id=ffi>ffi</span> <span id=no style='font-variant-ligatures:none'>ffi</span> <span id=off style='font-feature-settings:\"liga\" off'>ffi</span> <span id=gap style='letter-spacing:1px'>ffi</span>"
              "<span id=face style='font-family:Lig'>ffi</span> <span id=av>av</span> <span id=av0 style='font-kerning:none'>av</span> <span id=small style='font-feature-settings:\"smcp\"'>a</span>"
              "<span id=half style='font-family:Half'>a</span> <span id=lig-a>a</span></div><div id=line style='font-family:Half;width:50px;line-height:normal'>a</div>"
              "<script>var w = function (id) { return Math.round(document.getElementById(id).getBoundingClientRect().width * 10) / 10; };</script>").c_str());
    PagePicture picture(a);
    for (int i = 0; i < 4; ++i) {
      CHECK(page.render_picture(&picture, fonts));
      page.run_due_timers(1e18);
    }
    CHECK(talk.run("console.log(w('v') !== w('v7'), w('v7') !== w('v9'), w('s9') === w('v9'), w('set') === w('v'), w('wide') === w('w2'), w('wide') !== w('v'))") == "true true true true true true\n");
    // (advances of layout.ttf are 400 and 7 for each number of a glyph: f is 6, i is 9, ffi is 55)
    CHECK(talk.run("console.log(w('ffi'), w('no'), w('off'), w('gap'), w('face'), w('av0') - w('av') > 1, w('small') > w('lig-a'), w('half') * 2 === w('lig-a'))") == "78.5 134.7 134.7 137.7 134.7 true true true\n");
    CHECK(talk.run("console.log(document.getElementById('line').offsetHeight)") == "60\n");
    CHECK(talk.run("var c = getComputedStyle(document.getElementById('no')); console.log(c.fontVariantLigatures, c.fontVariant, c.fontKerning, c.fontFeatureSettings, c.fontVariationSettings, c.fontOpticalSizing);"
                   "console.log(getComputedStyle(document.getElementById('s9')).fontVariationSettings, CSS.supports('font-variation-settings', '\"wght\" 1'))") ==
          "none none auto normal normal none\n\"wght\" 900 true\n");
    // The numbers of variations are mixed one by one in an animation.
    CHECK(talk.run("var up = document.getElementById('up'), anim = up.animate([{fontVariationSettings: '\"wght\" 400, \"wdth\" 100'}, {fontVariationSettings: '\"wght\" 900, \"wdth\" 140'}], 1000); anim.pause(); anim.currentTime = 500;"
                   "console.log(getComputedStyle(up).fontVariationSettings); var mid = w('up'); anim.cancel(); console.log(w('up') !== mid, (up.style.fontVariationSettings = '\"wght\" 650, \"wdth\" 120', w('up') === mid))") ==
          "\"wght\" 650, \"wdth\" 120\nfalse true\n");
    // The same from a script.
    CHECK(talk.run("var f = new FontFace('S', 'url(layout.ttf)', {sizeAdjust: '200%', featureSettings: '\"liga\" off'}); document.fonts.add(f); console.log(f.sizeAdjust, f.ascentOverride); document.getElementById('half').style.fontFamily = 'S';"
                   "f.load().then(function () { console.log(w('half') === w('lig-a') * 2); }); try { f.sizeAdjust = 'normal'; } catch (e) { console.log(e.name); }") == "200% normal\nSyntaxError\n");
    for (int i = 0; i < 4; ++i) {
      CHECK(page.render_picture(&picture, fonts));
      page.run_due_timers(1e18);
    }
    const std::string log(page.log().data(), page.log().size());
    CHECK(log.size() > 5 && log.substr(log.size() - 5) == "true\n");
  }
  {   // a worker has fonts of its own for its canvases; what it adds is not the page's
    FakeEnvironment env(a);
    env.blobs["https://app.example/layout.ttf"] = read_text_file("tests/data/webfonts/layout.ttf");
    env.net.answers["GET https://app.example/layout.ttf"] = {200, "Content-Type: font/ttf\r\n", env.blobs["https://app.example/layout.ttf"]};
    font::FontSet fonts(a);
    fonts.add_bundled_fonts();
    Page page(a, env, "https://app.example/page.html", media, true);
    page.set_layout_fonts(&fonts);
    page.load((std::string(kRunner) + "<script>var src = \"var x = new OffscreenCanvas(50, 50).getContext('2d'), f = new FontFace('W', 'url(https://app.example/layout.ttf)'), got = [typeof document, self.fonts.size, f.status];"
              "var width = function () { x.font = '100px W, serif'; return Math.round(x.measureText('ffi').width * 10) / 10; }; fonts.add(f); got.push(fonts.size, fonts instanceof FontFaceSet, width() === 78.5);"
              "fonts.onloadingdone = function (e) { got.push(e.type, e.fontfaces.length, f.status, width(), fonts.check('10px W')); postMessage(got.join()); };\";"
              "var w = new Worker(URL.createObjectURL(new Blob([src]))); w.onmessage = function (e) { console.log(e.data, document.fonts.size); }; w.onerror = function (e) { console.log(e.message); };</script>").c_str());
    for (int i = 0; i < 8; ++i) page.run_due_timers(1e18);
    const std::string log(page.log().data(), page.log().size());
    CHECK(log == "undefined,0,unloaded,1,true,false,loadingdone,1,loaded,78.5,true 0\n");
    if (log.find("78.5") == std::string::npos) printf("%s\n", log.c_str());
  }
  CHECK(a.live == 0);
}

// Boxes on a page that scroll by themselves (overflow: auto and scroll), and what scripts and the painter see of them.
static void test_inner_scrolling_with(TestAllocator& a) {
  MediaEnvironment media;
  media.width = 300;
  media.height = 200;
  font::FontSet fonts(a);
  fonts.add_bundled_fonts();
  auto fill_at = [](const PagePicture& picture, uint32_t argb) {
    for (uint64_t i = 0; i < picture.list.count(); ++i)
      if (picture.list.op(i).kind == paint::OpKind::FillRect && picture.list.op(i).color == argb) return picture.list.op(i).rect;
    return paint::IRect{-1, -1, 0, 0};
  };
  {
    FakeEnvironment env(a);
    Page page(a, env, "http://example.com/", media, true);
    page.set_layout_fonts(&fonts);
    PageTalk talk{page};
    page.load((std::string(kRunner) + "<style>body{margin:0} #o{height:100px;width:120px;overflow:auto;position:relative} #o div{height:60px} #abs{position:absolute;top:10px;left:0;width:5px;height:5px!important;background:#010203}"
              "#fix{position:fixed;top:7px;left:200px;width:5px;height:5px!important;background:#040506} #b{background:#0a0b0c} #st{position:sticky;top:0;height:20px!important;background:#070809}"
              "#h{overflow:hidden;width:50px;height:20px} #h p{margin:0;width:90px;height:20px}</style>"
              "<div id=o><div id=a></div><div id=st></div><div id=b></div><div id=c></div><div id=abs></div><div id=fix></div></div><div id=h><p></p></div><div id=n>x</div>"
              "<script>var o = document.getElementById('o'), h = document.getElementById('h'), b = document.getElementById('b');"
              "o.addEventListener('scroll', function (e) { console.log('scroll', o.scrollTop, e.bubbles); }); document.addEventListener('scroll', function () { console.log('never'); });"
              "function say() { console.log(o.scrollTop, o.scrollHeight, o.clientHeight, b.getBoundingClientRect().top); }</script>").c_str());
    PagePicture first(a);
    CHECK(page.render_picture(&first, fonts));
    CHECK(first.scroll_areas.count() == 2);
    const paint::ScrollArea& area = first.scroll_areas[0];
    CHECK(area.max_y == 100 && area.max_x == 0 && area.has_bar_y() && !area.has_bar_x() && area.view.height == 100 && first.scroll_areas[1].max_x == 40 && !first.scroll_areas[1].has_bar_x());
    CHECK(fill_at(first, 0xFF0A0B0Cu).y == 80 && fill_at(first, 0xFF010203u).y == 10 && fill_at(first, 0xFF040506u).y == 7);
    CHECK(talk.run("say(); o.scrollTop = 70; say()") == "0 200 100 80\n70 200 100 10\n");
    CHECK(page.changed());
    PagePicture moved(a);
    CHECK(page.render_picture(&moved, fonts));
    CHECK(talk.said() == "scroll 70 false\n");
    CHECK(moved.scroll_areas[0].y == 70 && fill_at(moved, 0xFF0A0B0Cu).y == 10 && fill_at(moved, 0xFF010203u).y == -60 && fill_at(moved, 0xFF040506u).y == 7 && fill_at(moved, 0xFF070809u).y == 0);
    CHECK(page.render_picture(&moved, fonts) && !page.changed());
    // past the end, below the start, not a number, objects and pairs, by a step; a box that only hides scrolls for scripts; one that does neither stays
    CHECK(talk.run("o.scrollTop = 1e9; say(); o.scrollTop = -5; say(); o.scrollTo({top: 30}); say(); o.scrollBy(0, 12); say(); o.scroll(0, 5); say(); o.scrollTop = NaN; say();"
                          "h.scrollLeft = 25; console.log(h.scrollLeft, h.scrollWidth); document.getElementById('n').scrollTop = 9; console.log(document.getElementById('n').scrollTop)") == "100 200 100 -20\n0 200 100 80\n30 200 100 50\n42 200 100 38\n5 200 100 75\n0 200 100 80\n25 90\n0\n");
    // the user's: kept in range too; a box whose content became shorter follows it
    page.scroll_area_to(first.scroll_areas[0].node, 0, 5000);
    CHECK(talk.run("say(); document.getElementById('c').remove()") == "100 200 100 -20\n");
    CHECK(page.render_picture(&moved, fonts) && talk.run("say()") == "40 140 100 40\n");
    talk.run("o.scrollTop = 0; b.scrollIntoView()");
    CHECK(page.render_picture(&moved, fonts) && moved.scroll_areas[0].y == 40);
    page.scroll_area_to(999999, 1, 1);
  }
  {   // one inside another, and html { overflow } is the window's
    FakeEnvironment env(a);
    Page page(a, env, "http://example.com/#deep", media, true);
    page.set_layout_fonts(&fonts);
    page.load("<style>html,body{margin:0;height:100%} html{overflow:auto} .o{height:80px;overflow:auto} .i{height:50px;overflow:scroll;margin-top:60px} p{margin:0;height:70px}</style>"
              "<div style='height:300px'></div><div class=o><div class=i><p></p><p id=deep></p></div></div>");
    PagePicture picture(a);
    CHECK(page.render_picture(&picture, fonts));
    CHECK(picture.scroll_areas.count() == 2 && picture.scroll_areas[0].y == 30 && picture.scroll_areas[1].y == 70 && picture.height() == 380);
    CHECK(asked_row(page) == 330);
    picture.set_zoom(200);
    CHECK(picture.scroll_areas[1].y == 140 && picture.scroll_areas[1].max_y == 180 && picture.scroll_areas[1].view.height == 100);
    const paint::ScrollArea& inner = picture.scroll_areas[1];
    const paint::IRect track = inner.track(true, 20), thumb = inner.thumb(true, 20);
    CHECK(thumb.y > track.y && thumb.bottom() < track.bottom() && inner.offset_for_thumb(true, 20, track.y) == 0 && inner.offset_for_thumb(true, 20, track.bottom()) == inner.max_y);
    const int32_t near = inner.offset_for_thumb(true, 20, thumb.y) - inner.y;
    CHECK(near >= -8 && near <= 8);
  }
}
static void test_inner_scrolling() {
  TestAllocator a;
  test_inner_scrolling_with(a);
  CHECK(a.live == 0);
}

// Form controls without any style of the page's, and with some: sizes (the ones Chrome gives them, where the fonts are the same), what is drawn, lists that open.
static void test_control_looks_with(TestAllocator& a) {
  MediaEnvironment media;
  media.width = 600;
  media.height = 400;
  font::FontSet fonts(a);
  fonts.add_bundled_fonts();
  FakeEnvironment env(a);
  Page page(a, env, "http://example.com/", media, true);
  page.set_layout_fonts(&fonts);
  PageTalk talk{page};
  page.load((std::string("<!doctype html><style>body{margin:0;font:30px serif;color:red;line-height:3;text-align:right;letter-spacing:4px} .own{border:0;background:#0000ff;color:#fff;padding:0} .none{appearance:none} .unset{all:unset}"
             " .block{display:block}</style>") + kRunner +
             "<button id=b>Go</button><button id=own class=own>Go</button><button id=off disabled>Go</button><button id=un class=unset>Go</button><button id=tall style='width:100px;height:60px'>Go</button>"
             "<input type=submit id=sub><input type=button id=empty value=''><input id=f value='some text'><input id=hint placeholder='type here'><input type=password id=pw value='a\xC3\xA9z'>"
             "<input id=five size=5><input type=checkbox id=c checked><input type=radio id=r><input type=range id=range value=25><input type=color id=col value='#123456'><input type=file id=file><br>"
             "<select id=s><option>a<option selected>a much longer one<optgroup label=G><option id=o3>third<option id=o4 disabled>fourth</optgroup></select><select id=list size=3><option id=l1>one<option id=l2>two<option>three<option id=l4>four</select>"
             "<textarea id=t>one\ntwo\n\nfour</textarea><textarea id=t4 rows=4 cols=30></textarea><progress id=p value=.5></progress><meter id=m value=.9></meter><button id=bl class=block>Block</button>"
             "<script>var started;</script><fieldset id=fs><legend id=lg>Name</legend><i id=in>x</i></fieldset>").c_str());
  PagePicture picture(a);
  CHECK(page.render_picture(&picture, fonts));
  auto size = [&](const char* id) {
    std::string s = talk.run((std::string("var r = document.getElementById('") + id + "').getBoundingClientRect(); console.log(Math.round(r.width) + 'x' + Math.round(r.height))").c_str());
    return s.substr(0, s.size() - (s.empty() ? 0 : 1));
  };
  const struct { const char *id, *size; } sizes[] = {{"f", "185x21"}, {"five", "65x21"}, {"hint", "185x21"}, {"pw", "185x21"}, {"c", "13x13"}, {"r", "13x13"}, {"range", "129x16"}, {"col", "50x27"}, {"t", "182x36"},
                                                     {"t4", "262x66"}, {"p", "160x16"}, {"m", "80x16"}, {"tall", "100x60"}, {"empty", "16x21"}};
  for (const auto& s : sizes) {
    const std::string got = size(s.id);
    CHECK(got == s.size);
    if (got != s.size) printf("   %s is %s, not %s\n", s.id, got.c_str(), s.size);
  }
  CHECK(size("b").substr(size("b").size() - 3) == "x21" && size("own").substr(size("own").size() - 3) == "x15");
  CHECK(talk.run("w = function (id) { return document.getElementById(id).getBoundingClientRect().width; }; console.log(Math.round(w('b') - w('own')) == 16, w('s') > w('b') * 2, w('bl') < 100, w('sub') > w('b'))") == "true true true true\n");
  CHECK(talk.run("var c = getComputedStyle(document.getElementById('b')); console.log(c.color, c.textAlign, c.letterSpacing, c.paddingLeft, c.borderTopWidth, c.boxSizing, c.display, c.backgroundColor)") ==
        "rgb(0, 0, 0) center normal 6px 2px border-box inline-block rgb(239, 239, 239)\n");
  // the frame of one: filled and lined; the page's own background instead of it
  auto serial_of = [&](const char* id) {
    for (uint32_t serial = 1; const dom::Node* n = page.document().by_serial(serial); ++serial) {
      StringView v;
      if (n->is_element() && dom::get_attribute(n, "id", &v) && v.equals(id)) return serial;
    }
    return 0u;
  };
  auto drawn = [&](const char* id) {   // the colours that fill something where the element is, and "|" for a line around it; then the text
    const std::string at = talk.run((std::string("var r = document.getElementById('") + id + "').getBoundingClientRect(); console.log(Math.round(r.x), Math.round(r.y), Math.round(r.right), Math.round(r.bottom))").c_str());
    int l = 0, t = 0, r = 0, b = 0;
    CHECK(sscanf(at.c_str(), "%d %d %d %d", &l, &t, &r, &b) == 4);
    std::string out;
    for (uint64_t i = 0; i < picture.list.count(); ++i) {
      const paint::Op& op = picture.list.op(i);
      if (op.rect.x < l - 1 || op.rect.y < t - 1 || op.rect.right() > r + 1 || op.rect.bottom() > b + 1 || op.rect.width < 2) continue;
      char color[16];
      snprintf(color, sizeof color, "%08x ", op.color);
      if (op.kind == paint::OpKind::FillRect) out += color;
      if (op.kind == paint::OpKind::Border) out += "| ";
      if (op.kind == paint::OpKind::Text) out += std::string(picture.list.text(op).data(), picture.list.text(op).size()) + " ";
    }
    return out;
  };
  const struct { const char *id, *drawn; } looks[] = {{"b", "ffefefef | Go "}, {"own", "ff0000ff Go "}, {"off", "4cefefef | Go "}, {"un", "Go "}, {"sub", "ffefefef | Submit "}, {"f", "ffffffff | some text "}, {"hint", "ffffffff | type here "},
                                                      {"pw", "ffffffff | \xE2\x80\xA2\xE2\x80\xA2\xE2\x80\xA2 "}, {"c", "ff0075ff "}, {"r", "ffffffff | "}, {"col", "ffefefef | ff123456 | "}, {"t", "ffffffff | one two 30808080 e0707070 "},
                                                      {"p", "ffefefef ff0075ff | "}, {"m", "ffefefef ff107c10 | "}, {"file", "ffefefef | Choose File  No file chosen "}};
  for (const auto& s : looks) {
    const std::string got = drawn(s.id);
    CHECK(got == s.drawn);
    if (got != s.drawn) printf("   %s is drawn as %s, not %s\n", s.id, got.c_str(), s.drawn);
  }
  // a list that opens is drawn over the page, below its control, and takes a click
  auto rows = [&] {
    std::string out;
    bool inside = false;
    for (uint64_t i = 0; i < picture.list.count(); ++i) {
      const paint::Op& op = picture.list.op(i);
      inside = inside || (op.kind == paint::OpKind::FillRect && op.color == 0x30000000u);
      if (inside && op.kind == paint::OpKind::Text) out += std::string(picture.list.text(op).data(), picture.list.text(op).size()) + "|";
    }
    return out;
  };
  CHECK(rows().empty());
  page.click(serial_of("s"), 1, 1);
  CHECK(page.changed() && page.render_picture(&picture, fonts) && rows() == "a|a much longer one|G|third|fourth|");
  page.click(serial_of("o4"), 1, 1);   // (disabled: it stays open)
  CHECK(page.render_picture(&picture, fonts) && !rows().empty());
  page.click(serial_of("o3"), 1, 1);
  CHECK(page.render_picture(&picture, fonts) && rows().empty() && talk.run("console.log(document.getElementById('s').selectedIndex)") == "2\n");
  // one that shows its options takes it on the option
  CHECK(talk.run("var l = document.getElementById('l2').getBoundingClientRect(), o = document.getElementById('list').getBoundingClientRect(); console.log(l.height > 14, l.y > o.y, l.width > 20, document.getElementById('list').scrollHeight > document.getElementById('list').clientHeight)") ==
        "true true true true\n");
  page.click(serial_of("l2"), 1, 1);
  CHECK(page.render_picture(&picture, fonts) && talk.run("console.log(document.getElementById('list').selectedIndex)") == "1\n");
  // the caret: on its line in a text area (which scrolls to it), and in sight in a field with more text than room
  auto caret = [&](const char* id) -> paint::IRect {
    page.document().by_serial(serial_of(id));
    CHECK(page.render_picture(&picture, fonts));
    for (uint64_t i = 0; i < picture.list.count(); ++i) {
      const paint::Op& op = picture.list.op(i);
      if (op.kind == paint::OpKind::FillRect && op.rect.width == 1 && op.rect.height > 10) return op.rect;
    }
    return {};
  };
  auto top_of = [&](const char* id, const char* side) { return atoi(talk.run((std::string("console.log(Math.round(document.getElementById('") + id + "').getBoundingClientRect()." + side + "))").c_str()).c_str()); };
  const auto put = [&](const char* id, uint32_t at) {
    dom::Node* n = page.document().by_serial(serial_of(id));
    page.click(n->serial, 1, 1);
    dom::set_selection(n, at, at);
    page.document().touch();
  };
  put("t", 0);
  const paint::IRect first = caret("t");
  CHECK(first.y >= top_of("t", "top") && first.y < top_of("t", "top") + 8 && first.x >= top_of("t", "left") && first.x < top_of("t", "left") + 6);
  put("t", 7);   // ("two|")
  const paint::IRect second = caret("t");
  CHECK(second.y > first.y + 10 && second.x > first.x + 10);
  put("t", 8);   // (the empty line: the area scrolls)
  const paint::IRect third = caret("t");
  CHECK(third.x == first.x && third.bottom() <= top_of("t", "bottom") && third.y > first.y && talk.run("console.log(document.getElementById('t').scrollTop > 5)") == "true\n");
  talk.run("document.getElementById('five').value = 'a long text that does not fit'");
  put("five", 29);
  const paint::IRect at_end = caret("five");
  CHECK(at_end.x > top_of("five", "left") + 30 && at_end.x < top_of("five", "right") && at_end.height > 10);
  put("five", 0);
  CHECK(caret("five").x < top_of("five", "left") + 8);
  page.click(serial_of("in"), 1, 1);
  CHECK(caret("five").empty());
  // the legend stands in the border, which is left out behind it
  CHECK(talk.run("var g = document.getElementById('lg').getBoundingClientRect(), s = document.getElementById('fs').getBoundingClientRect(); console.log(g.y === s.y, g.width < 200, document.getElementById('in').getBoundingClientRect().y >= g.bottom)") ==
        "true true true\n");
}
// Boxes that stick to the window, the wheel, and the way text on canvases runs.
static void test_sticky_wheel_direction_with(TestAllocator& a) {
  MediaEnvironment media;
  media.width = 400;
  media.height = 200;
  font::FontSet fonts(a);
  fonts.add_bundled_fonts();
  const auto serial_of = [](Page& page, const char* id) {
    for (uint32_t serial = 1; const dom::Node* n = page.document().by_serial(serial); ++serial) {
      StringView v;
      if (n->is_element() && dom::get_attribute(n, "id", &v) && v.equals(id)) return serial;
    }
    return 0u;
  };
  {
    FakeEnvironment env(a);
    Page page(a, env, "http://example.com/", media, true);
    page.set_layout_fonts(&fonts);
    PageTalk talk{page};
    page.load((std::string("<!doctype html><style>body{margin:0}</style>") + kRunner +
               "<div id=before style='height:50px'></div><div id=part style='height:500px'><div id=head style='position:sticky;top:10px;height:30px'><b id=in>x</b></div><div style='height:300px'></div>"
               "<div id=low style='position:sticky;bottom:0;height:20px'></div></div><div style='height:1000px'></div><script>var scrolls = 0; addEventListener('scroll', function () { ++scrolls; });</script>").c_str());
    PagePicture picture(a);
    CHECK(page.render_picture(&picture, fonts) && !page.changed());
    const char* kTops = "console.log(['head', 'in', 'low'].map(function (i) { return Math.round(document.getElementById(i).getBoundingClientRect().y); }).join())";
    const auto tops = [&] {
      const std::string s = talk.run(kTops);
      return std::make_pair(atoi(s.c_str()), atoi(s.substr(s.rfind(',') + 1).c_str()));
    };
    CHECK(tops() == std::make_pair(50, 180));   // (the second is held at the bottom: its place is at 380)
    page.set_scroll({0, 100});
    CHECK(page.changed());
    CHECK(tops() == std::make_pair(10, 180));
    CHECK(page.render_picture(&picture, fonts) && !page.changed() && tops() == std::make_pair(10, 180));
    page.set_scroll({0, 300});
    CHECK(tops() == std::make_pair(10, 80) && page.render_picture(&picture, fonts));
    page.set_scroll({0, 530});   // (what it is in ends at 550: it goes with it)
    CHECK(tops() == std::make_pair(-10, -150) && page.render_picture(&picture, fonts));
    page.set_scroll({0, 0});
    CHECK(tops() == std::make_pair(50, 180) && talk.run("console.log(scrolls)") == "4\n");
  }
  {   // a page with nothing that sticks is not drawn again for scrolling
    FakeEnvironment env(a);
    Page page(a, env, "http://example.com/", media, true);
    page.set_layout_fonts(&fonts);
    page.load("<!doctype html><p style='height:2000px'>x</p>");
    PagePicture picture(a);
    CHECK(page.render_picture(&picture, fonts));
    page.set_scroll({0, 100});
    CHECK(!page.changed() && page.wheel_interest() == browser::WheelInterest::None);
  }
  const auto interest = [&](const char* html) {
    FakeEnvironment env(a);
    Page page(a, env, "http://example.com/", media, true);
    page.load(html);
    return page.wheel_interest();
  };
  using browser::WheelInterest;
  CHECK(interest("<div id=d></div><script>d.addEventListener('wheel', function () {})</script>") == WheelInterest::Asked);
  CHECK(interest("<div id=d></div><script>d.addEventListener('wheel', function () {}, { passive: true })</script>") == WheelInterest::Told);
  CHECK(interest("<script>addEventListener('wheel', function () {})</script>") == WheelInterest::Told);
  CHECK(interest("<script>document.addEventListener('wheel', function () {}, { passive: false })</script>") == WheelInterest::Asked);
  CHECK(interest("<div onwheel='return false'></div><script>1</script>") == WheelInterest::Asked);
  CHECK(interest("<div id=d></div><script>d.onwheel = null</script>") == WheelInterest::None);
  CHECK(interest("<div id=d></div><script>d.onwheel = function () {}</script>") == WheelInterest::Asked);
  CHECK(interest("<script>onwheel = function () {}</script>") == WheelInterest::Told);
  CHECK(interest("<script>addEventListener('click', function () {})</script>") == WheelInterest::None);
  {
    FakeEnvironment env(a);
    Page page(a, env, "http://example.com/", media, true);
    page.set_layout_fonts(&fonts);
    PageTalk talk{page};
    page.load((std::string("<!doctype html><style>body{margin:0}</style>") + kRunner +
               "<div id=out><div id=d style='height:50px'></div><div id=old style='height:50px'></div><div id=free style='height:50px'></div></div><script>"
               "var said = []; function say(e) { said.push(e.type + ':' + e.target.id + ':' + e.deltaX + ',' + e.deltaY + ',' + e.deltaMode + ':' + e.wheelDelta + ':' + (e instanceof WheelEvent) + ':' + e.clientY + ':' + e.cancelable + ':' + e.ctrlKey); }"
               "document.getElementById('d').addEventListener('wheel', function (e) { say(e); e.preventDefault(); });"
               "document.getElementById('d').addEventListener('mousewheel', say);"
               "document.getElementById('old').addEventListener('mousewheel', function (e) { say(e); e.preventDefault(); });"
               "document.getElementById('out').addEventListener('wheel', function (e) { said.push('out ' + e.type); });</script>").c_str());
    PagePicture picture(a);
    CHECK(page.render_picture(&picture, fonts));
    Page::PointerInput turn;
    turn.kind = Page::PointerInput::Kind::Wheel;
    turn.node = serial_of(page, "d");
    turn.x = 5, turn.y = 6;
    turn.wheel_y = 100;
    turn.waits = turn.ctrl = true;
    const auto said = [&] { return talk.run("console.log(said.join(' | ')); said = []"); };
    CHECK(!page.pointer(turn) && said() == "wheel:d:0,100,0:-120:true:6:true:true | out wheel\n");
    turn.waits = turn.ctrl = false;   // (it scrolled already: nothing to prevent)
    turn.wheel_y = -100;
    CHECK(page.pointer(turn) && said() == "wheel:d:0,-100,0:120:true:6:false:false | out wheel\n");
    turn.waits = true;
    turn.node = serial_of(page, "old");
    CHECK(!page.pointer(turn) && said() == "mousewheel:old:0,-100,0:120:true:6:true:false | out wheel\n");
    turn.node = serial_of(page, "free");
    CHECK(page.pointer(turn) && said() == "out wheel\n");
  }
  {
    FakeEnvironment env(a);
    Page page(a, env, "http://example.com/", media, true);
    page.set_layout_fonts(&fonts);
    PageTalk talk{page};
    page.load((std::string("<!doctype html>") + kRunner + "<div id=w><canvas id=c width=200 height=40></canvas></div><script>var g = document.getElementById('c').getContext('2d');"
               "g.font = '20px sans-serif'; function reach(t) { var m = g.measureText(t); return (m.actualBoundingBoxLeft > m.width / 2 ? 'left' : m.actualBoundingBoxRight > m.width / 2 ? 'right' : 'both'); }"
               "function ink(x0, x1) { var d = g.getImageData(x0, 0, x1 - x0, 40).data, n = 0; for (var i = 3; i < d.length; i += 4) n += d[i] > 100; return n; }"
               "function draws(t) { g.clearRect(0, 0, 200, 40); g.fillText(t, 100, 25); return (ink(0, 99) > 0 ? 'l' : '') + (ink(101, 200) > 0 ? 'r' : ''); }</script>").c_str());
    CHECK(talk.run("console.log(g.direction, reach('WWWW'), draws('WWWW')); g.direction = 'rtl'; console.log(g.direction, reach('WWWW'), draws('WWWW'))") == "inherit right r\nrtl left l\n");
    CHECK(talk.run("g.textAlign = 'end'; console.log(draws('WWWW')); g.textAlign = 'left'; console.log(draws('WWWW')); g.textAlign = 'right'; console.log(draws('WWWW')); g.textAlign = 'start'") == "r\nr\nl\n");
    CHECK(talk.run("g.save(); g.direction = 'ltr'; g.direction = 'sideways'; console.log(g.direction, draws('WWWW')); g.restore(); console.log(g.direction); g.reset(); console.log(g.direction)") == "ltr r\nrtl\ninherit\n");
    CHECK(talk.run("g.font = '20px sans-serif'; document.getElementById('w').style.direction = 'rtl'; console.log(g.direction, draws('WWWW')); document.getElementById('w').dir = 'rtl'; document.getElementById('c').style.direction = 'ltr'; console.log(draws('WWWW'))") ==
          "inherit l\nr\n");
    // the order of the text too: a full stop at the end of a right-to-left line is at its left
    CHECK(talk.run("function first(t) { g.textAlign = 'left'; g.clearRect(0, 0, 200, 40); g.fillText(t, 100, 25); return ink(100, 106); } g.direction = 'ltr'; var a = first('WW.'); g.direction = 'rtl'; console.log(first('WW.') < a)") == "true\n");
  }
}
static void test_sticky_wheel_direction() {
  TestAllocator a;
  test_sticky_wheel_direction_with(a);
  CHECK(a.live == 0);
}

// The serial of the element with that id (0: there is none).
static uint32_t serial_with_id(Page& page, const char* id) {
  for (uint32_t serial = 1; const dom::Node* n = page.document().by_serial(serial); ++serial) {
    StringView v;
    if (n->is_element() && dom::get_attribute(n, "id", &v) && v.equals(id)) return serial;
  }
  return 0;
}

// What the window shows of a picture that is scrolled to `scroll`, pixel by pixel (0xRRGGBB).
struct WindowPixels {
  media::Image image;
  int32_t width;
  WindowPixels(TestAllocator& a, const PagePicture& picture, font::FontSet& fonts, browser::IObjectPainter* objects, int32_t w, int32_t h, int32_t scroll) : image(a), width(w) {
    image.create(static_cast<uint32_t>(w), static_cast<uint32_t>(h));
    graphics::Surface surface = image.surface(0);
    graphics::SoftwareRenderer2D renderer(surface, nullptr, &a);
    const graphics::Rect2D whole{0, 0, static_cast<uint32_t>(w), static_cast<uint32_t>(h)};
    renderer.set_blend(graphics::BlendMode::Replace);
    renderer.fill_rect(whole, 0xFFFFFFFFu);
    renderer.set_blend(graphics::BlendMode::Alpha);
    (void)fonts.use_web_fonts(picture.fonts);
    paint::DisplayPainter painter(a, fonts, objects);
    painter.paint(renderer, picture.list, 0, -scroll, whole, {0, scroll});
  }
  uint32_t at(int32_t x, int32_t y) const { return image.frame(0)[y * width + x] & 0xFFFFFFu; }
};

// Boxes that are fixed to the window: where they are drawn, clicked and measured when the page is scrolled, without the page being laid out again.
static void test_fixed_boxes_with(TestAllocator& a) {
  MediaEnvironment media;
  media.width = 400;
  media.height = 200;
  font::FontSet fonts(a);
  fonts.add_bundled_fonts();
  {
    FakeEnvironment env(a);
    Page page(a, env, "http://example.com/", media, true);
    page.set_layout_fonts(&fonts);
    PageTalk talk{page};
    page.load((std::string("<!doctype html><style>body{margin:0} .f{position:fixed;width:40px;height:20px}</style>") + kRunner +
               "<div id=bar class=f style='top:0;left:0;width:100%;background:#f00'><a id=link href='/x' style='display:block;width:50px;height:20px'></a></div>"
               "<div id=low class=f style='bottom:0;right:0;background:#0f0'>low</div>"
               // in a box that scrolls and clips: it is neither moved nor cut by it
               "<div id=box style='overflow:auto;height:60px;width:100px;margin-top:30px'><div style='height:300px;background:#ccc'></div><div id=inner class=f style='top:100px;left:200px;background:#00f'></div></div>"
               // the transform holds it: it goes with the page
               "<div id=moved style='transform:translate(10px,5px);width:100px;height:50px'><div id=held class=f style='top:10px;left:20px;background:#ff0'></div></div>"
               "<div style='opacity:.5;width:10px;height:10px'><div id=faint class=f style='top:150px;left:100px;background:#000'></div></div>"
               "<div style='height:2000px'></div><script>1</script>").c_str());
    PagePicture picture(a);
    CHECK(page.render_picture(&picture, fonts) && !page.changed());
    page.set_scroll({0, 40});
    CHECK(!page.changed());   // (nothing to lay out again: scrolling costs a painting)
    page.set_scroll({0, 0});
    const auto id = [&](const char* name) { return serial_with_id(page, name); };
    const auto rect = [&](const char* name) {
      return talk.run((std::string("var r = document.getElementById('") + name + "').getBoundingClientRect(); console.log(r.x, r.y, r.width, r.height)").c_str());
    };
    const auto hit = [&](int32_t x, int32_t y, int32_t scroll) {
      paint::HitResult r;
      return paint::hit_test(picture.list, &page.document(), x, y + scroll, &r, {0, scroll}) ? r : paint::HitResult();
    };
    CHECK(picture.height() > 2000 && picture.height() < 2300);
    for (const int32_t scroll : {0, 77, 1500}) {
      page.set_scroll({0, scroll});
      const WindowPixels shown(a, picture, fonts, nullptr, 400, 200, scroll);
      CHECK(shown.at(300, 10) == 0xFF0000 && shown.at(395, 183) == 0x00FF00 && shown.at(210, 110) == 0x0000FF && shown.at(210, 125) == 0xFFFFFF);
      CHECK((shown.at(110, 160) & 0xFF) - 0x7F <= 1);
      CHECK(hit(300, 10, scroll).node == id("bar") && hit(10, 10, scroll).link == id("link") && hit(210, 110, scroll).node == id("inner"));
      CHECK(hit(210, 115, scroll).local_x == 10 && hit(210, 115, scroll).local_y == 15);
      CHECK(rect("bar") == "0 0 400 20\n" && rect("low") == "360 180 40 20\n" && rect("inner") == "200 100 40 20\n" && rect("faint") == "100 150 40 20\n");
      CHECK(talk.run("console.log(document.elementFromPoint(210, 110).id, document.elementFromPoint(300, 10).id, inner.offsetTop, inner.offsetLeft, inner.offsetParent, held.offsetTop, held.offsetParent.id)") ==
            "inner bar 100 200 null 10 moved\n");
      char held[64];
      snprintf(held, sizeof(held), "30 %d 40 20\n", 90 + 5 + 10 - scroll);   // (90: the margin and the box before it; 10 and 5: the transform)
      CHECK(rect("held") == held);
    }
    page.set_scroll({0, 0});
    {
      const WindowPixels shown(a, picture, fonts, nullptr, 400, 200, 0);
      CHECK(shown.at(35, 110) == 0xFFFF00 && hit(35, 110, 0).node == id("held"));
      const WindowPixels later(a, picture, fonts, nullptr, 400, 200, 50);
      CHECK(later.at(35, 60) == 0xFFFF00 && later.at(35, 110) != 0xFFFF00);
    }
    // (a script that scrolls and measures at once sees the box where it stays)
    CHECK(talk.run("scrollTo(0, 400); console.log(inner.getBoundingClientRect().y, box.getBoundingClientRect().y)") == "100 -370\n");
    page.set_scroll({0, 400});
    // the box around it scrolls: it stays
    page.scroll_area_to(id("box"), 0, 50);
    CHECK(page.render_picture(&picture, fonts) && rect("inner") == "200 100 40 20\n");
    CHECK(WindowPixels(a, picture, fonts, nullptr, 400, 200, 400).at(210, 110) == 0x0000FF);
    // going to it does not move the page; a click has its place in the window
    (void)asked_row(page);
    (void)talk.run("inner.scrollIntoView(); inner.onclick = function (e) { console.log(e.clientX, e.clientY, e.offsetX, e.offsetY, e.pageY); }");
    CHECK(page.render_picture(&picture, fonts) && asked_row(page) == -1);
    page.click(id("inner"), 210, 515);
    CHECK(talk.said() == "210 115 10 15 515\n");
  }
  {   // in another size, and what is in a box that is fixed: text, a box that scrolls
    FakeEnvironment env(a);
    Page page(a, env, "http://example.com/", media, true);
    page.load("<!doctype html><body style='margin:0'><div style='position:fixed;left:0;top:50px;width:100px;height:60px;overflow:auto' id=list>words<div id=tall style='height:300px'></div></div><div style='height:3000px'>page</div>");
    auto picture = UniquePointer<PagePicture>::make(a, a);
    CHECK(page.render_picture(picture.get(), fonts));
    CHECK(picture->scroll_areas.count() == 1 && picture->scroll_areas[0].fixed && picture->scroll_areas[0].view.y == 50);
    gui::PageText text(a);
    CHECK(text.build(picture->list));
    uint32_t words = 0;
    const StringView all = text.text();
    CHECK(all.find("words") != StringView::npos);
    words = static_cast<uint32_t>(all.find("words"));
    paint::IRect at;
    CHECK(text.area_of(picture->list, fonts, {words, words + 5}, &at) && at.y >= 50 && at.y < 60);
    text.set_window({0, 1000});
    CHECK(text.area_of(picture->list, fonts, {words, words + 5}, &at) && at.y >= 1050 && at.y < 1060);
    uint32_t place = 0;
    CHECK(text.position_at(picture->list, fonts, at.x + 1, at.y + 2, &place) && place == words);
    picture->set_zoom(200);
    paint::HitResult r;
    CHECK(paint::hit_test(picture->list, &page.document(), 150, 700 + 190, &r, {0, 700}) && r.node == serial_with_id(page, "tall"));
    CHECK(!(paint::hit_test(picture->list, &page.document(), 150, 190, &r, {0, 700}) && r.node == serial_with_id(page, "tall")));
  }
}
static void test_fixed_boxes() {
  TestAllocator a;
  test_fixed_boxes_with(a);
  CHECK(a.live == 0);
}

// The pages in <iframe>s, drawn by the engine that draws the page around them: where their pixels are, and that what happens there reaches them.
static void test_frame_pictures_with(TestAllocator& a) {
  MediaEnvironment media;
  media.width = 400;
  media.height = 300;
  font::FontSet fonts(a);
  fonts.add_bundled_fonts();
  const auto draw = [&](Page& page, PagePicture* picture) {
    if (!page.render_picture(picture, fonts)) return false;
    return !page.changed();   // (nothing is left to do)
  };
  // The element with that id in any of the pages of the picture.
  const auto find = [](const PagePicture& picture, const char* id) {
    const auto in = [&](const dom::Document* d, uint32_t tag) -> uint32_t {
      StringView v;
      for (uint32_t serial = 1; const dom::Node* n = d->by_serial(serial); ++serial)
        if (n->is_element() && dom::get_attribute(n, "id", &v) && v.equals(id)) return dom::framed_serial(tag, serial);
      return 0;
    };
    uint32_t found = in(picture.document.get(), 0);
    for (const PagePicture::Frame& f : picture.frames)
      if (!found) found = in(f.document.get(), f.tag);
    return found;
  };
  const auto hit = [](const PagePicture& picture, int32_t x, int32_t y, int32_t scroll = 0) {
    paint::HitResult r;
    return picture.hit(x, y + scroll, {0, scroll}, &r) ? r : paint::HitResult();
  };
  const auto area_of = [](const PagePicture& picture, uint32_t node) -> const paint::ScrollArea* {
    for (const paint::ScrollArea& area : picture.scroll_areas)
      if (area.node == node) return &area;
    return nullptr;
  };
  const auto pointer = [](Page& page, Page::PointerInput::Kind kind, uint32_t node, int32_t x, int32_t y, uint8_t buttons = 0) {
    Page::PointerInput in;
    in.kind = kind;
    in.node = node;
    in.x = x;
    in.y = y;
    in.buttons = buttons;
    return page.pointer(in);
  };
  using Kind = Page::PointerInput::Kind;
  {   // pixels, clicks, focus and typing, scrolling
    FakeEnvironment env(a);
    Page page(a, env, "http://example.com/", media, true);
    page.set_layout_fonts(&fonts);
    PageTalk talk{page};
    page.load((std::string("<!doctype html>") + kRunner +
               "<style>body{margin:0} iframe{position:absolute;border:5px solid #00f}</style><iframe id=f style='left:50px;top:30px;width:200px;height:100px' srcdoc=\""
               "<!doctype html><style>body{margin:0} div{height:20px;width:40px} #red{background:#f00} #red:hover{background:#0f0}</style><div id=red></div><input id=i style='display:block;box-sizing:border-box;width:100px;height:20px'>"
               "<a id=link href=next.html style='display:block;width:60px;height:20px'>next</a><div style='height:440px'></div><div id=end style='background:#f0f'></div><script>"
               "var say = function (e) { parent.console.log(e.type, e.target.id, e.clientX, e.clientY, e.pageY) };"
               "document.getElementById('red').onclick = say; document.getElementById('end').onclick = say; onscroll = function () { parent.console.log('scroll', scrollY) };"
               "onmouseup = function (e) { parent.console.log('up', e.clientX, e.clientY) }; parent.console.log(innerWidth, innerHeight)</script>\"></iframe>"
               "<button id=after style='position:absolute;left:0;top:200px'>after</button><div style='height:1000px'></div>").c_str());
    PagePicture picture(a);
    CHECK(draw(page, &picture) && talk.said() == "200 100\n");   // (its window is as large as the box from the start)
    CHECK(picture.frames.count() == 1 && picture.frames[0].iframe == serial_with_id(page, "f") && picture.frames[0].address.view().equals("http://example.com/"));
    const uint32_t frame = serial_with_id(page, "f"), red = find(picture, "red"), end = find(picture, "end"), input = find(picture, "i"), link = find(picture, "link");
    CHECK(dom::frame_tag_of(red) == 1 && dom::frame_tag_of(end) == 1);
    {
      const WindowPixels shown(a, picture, fonts, &page.object_painter(), 400, 300, 0);
      CHECK(shown.at(56, 36) == 0xFF0000 && shown.at(94, 54) == 0xFF0000 && shown.at(96, 36) == 0xFFFFFF && shown.at(54, 36) == 0x0000FF);   // (it has no background: the page shows)
      CHECK(shown.at(56, 133) == 0xFFFFFF && shown.at(56, 136) == 0x0000FF && shown.at(56, 141) == 0xFFFFFF);   // (cut to the box)
    }
    CHECK(hit(picture, 60, 40).node == red && hit(picture, 60, 40).link == 0 && hit(picture, 60, 80).link == link && dom::frame_tag_of(hit(picture, 20, 20).node) == 0);
    CHECK(dom::frame_tag_of(hit(picture, 200, 40).node) == 1 && hit(picture, 52, 40).node == frame);   // (where it is empty; its border is the page's)
    CHECK(picture.inside(red, frame) && picture.inside(red, red) && !picture.inside(red, end) && !picture.inside(frame, red) && !picture.inside(serial_with_id(page, "after"), frame));
    page.click(red, 60, 45);
    CHECK(talk.said() == "click red 5 10 10\n");
    page.set_pointer(red, false);
    CHECK(page.changed() && draw(page, &picture) && WindowPixels(a, picture, fonts, nullptr, 400, 300, 0).at(56, 36) == 0x00FF00);
    page.set_pointer(serial_with_id(page, "after"), false);
    CHECK(draw(page, &picture) && WindowPixels(a, picture, fonts, nullptr, 400, 300, 0).at(56, 36) == 0xFF0000);
    // typing
    page.click(input, 60, 60);
    CHECK(page.has_focus() && page.focused() == nullptr);
    type_text(page, "abc");
    CHECK(page.changed() && draw(page, &picture));
    bool typed = false;
    for (uint64_t i = 0; i < picture.list.count(); ++i) typed = typed || (picture.list.op(i).kind == paint::OpKind::Text && dom::frame_tag_of(picture.list.op(i).node) == 1 && picture.list.text(picture.list.op(i)).equals("abc"));
    CHECK(typed);
    // scrolling: the frame is an area like any box that scrolls
    const paint::ScrollArea* area = area_of(picture, frame);
    CHECK(area && area->view.x == 55 && area->view.y == 35 && area->view.width == 200 && area->view.height == 100 && area->max_y == 420 && area->user_y && !area->fixed && area->y == 0);
    page.scroll_area_to(frame, 0, 100000);
    CHECK(page.changed() && draw(page, &picture));
    page.run_due_timers(1e12);
    CHECK(talk.said() == "scroll 420\n");
    area = area_of(picture, frame);
    CHECK(area && area->y == 420);
    CHECK(WindowPixels(a, picture, fonts, nullptr, 400, 300, 0).at(60, 120) == 0xFF00FF && hit(picture, 60, 120).node == end);
    CHECK(WindowPixels(a, picture, fonts, nullptr, 400, 300, 30).at(60, 90) == 0xFF00FF && hit(picture, 60, 90, 30).node == end);   // (the page around it scrolled as well)
    page.click(end, 60, 120);
    CHECK(talk.said() == "click end 5 85 505\n");
    // a script of it, further than it goes
    CHECK(talk.run("f.contentWindow.scrollTo(0, 70)") == "" && page.changed() && draw(page, &picture) && area_of(picture, frame)->y == 70);
    (void)talk.run("f.contentWindow.scrollTo(0, 7000)");
    CHECK(draw(page, &picture) && talk.run("console.log(f.contentWindow.scrollY)").find("420\n") != std::string::npos);
    (void)talk.run("f.contentWindow.scrollTo(0, 0)");
    CHECK(draw(page, &picture) && hit(picture, 60, 40).node == red);
    // what is pressed in it is let go in it
    talk.said();
    CHECK(pointer(page, Kind::Down, red, 60, 45, 1) && pointer(page, Kind::Move, serial_with_id(page, "after"), 10, 210, 1) && pointer(page, Kind::Up, serial_with_id(page, "after"), 10, 210, 0));
    CHECK(talk.said() == "up -45 175\n");
    CHECK(pointer(page, Kind::Down, serial_with_id(page, "after"), 10, 210, 1) && pointer(page, Kind::Up, red, 60, 45, 0) && talk.said() == "");
  }
  {   // wheel events reach it, with its own coordinates; a frame that says it does not scroll
    FakeEnvironment env(a);
    Page page(a, env, "http://example.com/", media, true);
    page.set_layout_fonts(&fonts);
    PageTalk talk{page};
    page.load("<!doctype html><body style='margin:0'><iframe id=f style='border:0;display:block;margin-left:10px;width:100px;height:50px' srcdoc=\"<!doctype html><body style='margin:0'><div id=d style='height:300px'></div>"
              "<script>addEventListener('wheel', function (e) { parent.console.log(e.target.id, e.deltaY, e.clientX); e.preventDefault() }, {passive: false})</script>\"></iframe>"
              "<iframe id=g scrolling=no style='border:0;display:block;width:100px;height:50px' srcdoc=\"<p style='height:300px'>\"></iframe>"
              "<iframe id=h style='border:0;display:block;width:100px;height:50px' srcdoc=\"<!doctype html><html style='overflow:hidden'><p style='height:300px'>\"></iframe><script>1</script>");
    PagePicture picture(a);
    CHECK(draw(page, &picture));
    Page::PointerInput turn;
    turn.kind = Kind::Wheel;
    turn.node = find(picture, "d");
    turn.x = 15, turn.y = 6;
    turn.wheel_y = 100;
    turn.waits = true;
    CHECK(page.wheel_interest() != browser::WheelInterest::None && !page.pointer(turn) && talk.said() == "d 100 5\n");
    const paint::ScrollArea *g = area_of(picture, serial_with_id(page, "g")), *h = area_of(picture, serial_with_id(page, "h"));
    CHECK(area_of(picture, serial_with_id(page, "f"))->user_y && g && !g->user_y && h && !h->user_y);
  }
  {   // frames in frames, a box that scrolls in one, a frame that is fixed to the window, one that is turned and made larger
    FakeEnvironment env(a);
    env.files["http://example.com/sub/inner.html"] =
        "<!doctype html><body style='margin:0'><a id=deep href=x.html style='display:block;width:30px;height:10px;background:#0f0'></a><div id=box style='width:40px;height:20px;overflow:auto'><div id=long style='height:90px'></div></div>"
        "<script>document.getElementById('deep').onmousedown = function (e) { top.console.log('deep', e.clientX, e.clientY) }</script>";
    env.files["http://example.com/mid.html"] = "<!doctype html><body style='margin:0'><iframe id=in src=sub/inner.html style='position:absolute;border:0;left:20px;top:10px;width:60px;height:40px'></iframe>";
    Page page(a, env, "http://example.com/", media, true);
    page.set_layout_fonts(&fonts);
    PageTalk talk{page};
    page.load("<!doctype html><body style='margin:0'><iframe id=fixed src=mid.html style='position:fixed;border:0;right:0;top:100px;width:100px;height:80px'></iframe>"
              "<iframe id=big src=mid.html style='position:absolute;border:0;left:0;top:0;width:100px;height:80px;transform-origin:0 0;transform:scale(2)'></iframe><div style='height:2000px'></div><script>1</script>");
    PagePicture picture(a);
    CHECK(draw(page, &picture) && picture.frames.count() == 4);
    for (const int32_t scroll : {0, 500}) {
      page.set_scroll({0, scroll});
      CHECK(WindowPixels(a, picture, fonts, nullptr, 400, 300, scroll).at(325, 115) == 0x00FF00);
      const paint::HitResult r = hit(picture, 325, 115, scroll);
      const PagePicture::Frame* in = picture.frame_of(r.node);
      CHECK(r.link == r.node && in && in->address.view().equals("http://example.com/sub/inner.html") && dom::frame_tag_of(in->iframe) != 0);
      CHECK(picture.inside(r.node, serial_with_id(page, "fixed")) && !picture.inside(r.node, serial_with_id(page, "big")) && picture.inside(r.node, in->iframe));
      pointer(page, Kind::Down, r.node, 325, 115 + scroll, 1);
      pointer(page, Kind::Up, r.node, 325, 115 + scroll, 0);
      CHECK(talk.said() == "deep 5 5\n");
    }
    page.set_scroll({0, 0});
    CHECK(WindowPixels(a, picture, fonts, nullptr, 400, 300, 0).at(98, 38) == 0x00FF00);
    const uint32_t deep = hit(picture, 90, 30).node;
    pointer(page, Kind::Down, deep, 90, 30, 1);
    pointer(page, Kind::Up, deep, 90, 30, 0);
    CHECK(talk.said() == "deep 25 5\n");
    uint32_t boxes = 0;
    for (const paint::ScrollArea& area : picture.scroll_areas) {
      if (dom::frame_tag_of(area.node) == 0) continue;
      ++boxes;
      CHECK(area.fixed ? area.view.x == 320 && area.view.y == 120 && area.view.height == 20 : area.view.x == 40 && area.view.y == 40 && area.view.height == 40);
      page.scroll_area_to(area.node, 0, 30);
    }
    CHECK(boxes == 2 && page.changed() && draw(page, &picture));
    for (const paint::ScrollArea& area : picture.scroll_areas) CHECK(dom::frame_tag_of(area.node) == 0 || area.y == 30);
  }
  {   // pictures and fonts of a frame are its own; they come from its address
    FakeEnvironment env(a);
    const ConstByteView mono = font::bundled_mono_faces()[0].woff;
    env.blobs["http://example.com/sub/mine.woff"] = std::string(reinterpret_cast<const char*>(mono.data()), mono.size());
    env.blobs["http://example.com/sub/dot.png"] = make_picture(a, 10, 10, 0xFFFF0000u);
    env.blobs["http://example.com/dot.png"] = make_picture(a, 10, 10, 0xFF0000FFu);
    env.files["http://example.com/sub/page.html"] =
        "<!doctype html><style>@font-face{font-family:Mine;src:url(mine.woff)} body{margin:0} #b{width:20px;height:20px;background:url(dot.png)} span{font:20px Mine,serif}</style><div id=b></div><img src=dot.png style='display:block'><span id=s>iiii</span>"
        "<script>onscroll = function () { parent.console.log(document.getElementById('s').getBoundingClientRect().width > 40) }</script><div style='height:900px'></div>";
    Page page(a, env, "http://example.com/", media, true);
    page.set_layout_fonts(&fonts);
    PageTalk talk{page};
    page.load("<!doctype html><style>body{margin:0} iframe{border:0;display:block;width:100px;height:100px} span{font:20px Mine,serif}</style><div style='width:20px;height:20px;background:url(dot.png)'></div>"
              "<iframe id=f src=sub/page.html></iframe><span id=s>iiii</span><script>1</script>");
    PagePicture picture(a);
    CHECK(page.render_picture(&picture, fonts));
    page.step_objects(10);
    CHECK(draw(page, &picture));
    const WindowPixels shown(a, picture, fonts, &page.object_painter(), 400, 300, 0);
    CHECK(shown.at(5, 5) == 0x0000FF && shown.at(5, 25) == 0xFF0000 && shown.at(15, 35) == 0xFF0000 && shown.at(5, 45) == 0xFF0000 && shown.at(5, 55) != 0xFF0000);
    CHECK(picture.fonts && picture.fonts->faces.count() == 1 && picture.fonts->scopes.count() == 1 && picture.fonts->scopes[0] == 1);
    const font::WebFontList* list = picture.fonts.get();
    int32_t widths[2] = {};
    (void)fonts.use_web_fonts(picture.fonts);
    for (uint64_t i = 0; i < picture.list.count(); ++i) {
      const paint::Op& op = picture.list.op(i);
      if (op.kind == paint::OpKind::Text && picture.list.text(op).equals("iiii")) widths[dom::frame_tag_of(op.node)] = static_cast<int32_t>(fonts.measure(fonts.match(picture.list.font_spec(op.font).query()), "iiii"));
    }
    CHECK(widths[0] > 0 && widths[1] > widths[0]);   // (the page names the font too, and has none of that name)
    page.scroll_area_to(serial_with_id(page, "f"), 0, 1);
    page.run_due_timers(1e12);
    CHECK(talk.said() == "true\n" && draw(page, &picture) && picture.fonts.get() == list);   // (the same list as before)
    // the page in it goes: the old picture can still be drawn, without its pictures, and asked what was where
    page.document().by_serial(serial_with_id(page, "f"));
    for (uint32_t serial = serial_with_id(page, "f"); dom::Node* n = page.document().by_serial(serial); ++serial) {
      dom::set_attribute(n, "srcdoc", "<body style='margin:0;background:#0f0'>");
      break;
    }
    PagePicture next(a);
    CHECK(page.changed() && draw(page, &next));
    CHECK(hit(picture, 5, 25).node == find(picture, "b") && dom::frame_tag_of(find(picture, "b")) == 1);
    (void)WindowPixels(a, picture, fonts, &page.object_painter(), 400, 300, 0);
    CHECK(WindowPixels(a, next, fonts, &page.object_painter(), 400, 300, 0).at(5, 25) == 0x00FF00 && !next.fonts);
  }
  {   // a frame that does not show: nothing is drawn, nothing is left to do; then it shows, changes its size, and goes
    FakeEnvironment env(a);
    Page page(a, env, "http://example.com/", media, true);
    page.set_layout_fonts(&fonts);
    PageTalk talk{page};
    page.load((std::string("<!doctype html><style>body{margin:0} iframe{border:0;width:50%;height:60px}</style>") + kRunner + "<iframe id=f style='display:none;position:absolute;left:0;top:50px' srcdoc=\"<!doctype html><body style='margin:0;background:#f00'>"
               "<p id=p></p><script>onresize = function () { parent.console.log(innerWidth, innerHeight) }; setInterval(function () { document.getElementById('p').textContent += 'x' }, 50)</script>\"></iframe><script>1</script>").c_str());
    PagePicture picture(a);
    CHECK(draw(page, &picture) && picture.frames.count() == 0);
    page.run_due_timers(200);
    (void)page.changed();
    CHECK(draw(page, &picture));
    (void)talk.run("f.style.display = 'block'");
    CHECK(draw(page, &picture) && picture.frames.count() == 1 && talk.said() == "200 60\n" && WindowPixels(a, picture, fonts, nullptr, 400, 300, 0).at(199, 109) == 0xFF0000);
    MediaEnvironment narrow = media;
    narrow.width = 300;
    page.set_media(narrow);
    CHECK(draw(page, &picture) && talk.said() == "150 60\n" && WindowPixels(a, picture, fonts, nullptr, 400, 300, 0).at(160, 100) == 0xFFFFFF);
    (void)talk.run("f.parentNode.removeChild(f)");
    CHECK(draw(page, &picture) && picture.frames.count() == 0 && WindowPixels(a, picture, fonts, nullptr, 400, 300, 0).at(20, 100) == 0xFFFFFF);
  }
  {   // the Tab key goes through a frame, both ways
    FakeEnvironment env(a);
    Page page(a, env, "http://example.com/", media, true);
    page.set_layout_fonts(&fonts);
    PageTalk talk{page};
    page.load("<!doctype html><button id=a>a</button><iframe srcdoc=\"<button id=x>x</button><div style='height:900px'></div><button id=y>y</button><script>addEventListener('focusin', function (e) { parent.console.log(e.target.id) })</script>\"></iframe>"
              "<iframe srcdoc='<p>nothing to stop at</p>'></iframe><button id=b>b</button><script>addEventListener('focusin', function (e) { console.log(e.target.id) })</script>");
    PagePicture picture(a);
    CHECK(draw(page, &picture));
    for (int i = 0; i < 4; ++i) CHECK(page.key(Page::FormKey::Tab, 0, 0));
    CHECK(talk.said() == "a\nx\ny\nb\n");
    CHECK(draw(page, &picture) && picture.scroll_areas.count() == 1 && picture.scroll_areas[0].y > 700);   // (the frame scrolled to where the focus was)
    for (int i = 0; i < 3; ++i) CHECK(page.key(Page::FormKey::Tab, 0, 1));
    CHECK(talk.said() == "y\nx\na\n" && !page.key(Page::FormKey::Tab, 0, 1) && !page.has_focus());
  }
}
static void test_frame_pictures() {
  TestAllocator a;
  test_frame_pictures_with(a);
  CHECK(a.live == 0);
}

// What scripts measure of boxes with a transform, and of boxes in them: where they are drawn. Their layout (offsetWidth ...) is not changed by it.
static void test_transformed_geometry_with(TestAllocator& a) {
  MediaEnvironment media;
  media.width = 400;
  media.height = 300;
  font::FontSet fonts(a);
  fonts.add_bundled_fonts();
  FakeEnvironment env(a);
  Page page(a, env, "http://example.com/", media, true);
  page.set_layout_fonts(&fonts);
  PageTalk talk{page};
  page.load((std::string("<!doctype html><style>body{margin:0;position:relative} .b{position:absolute;width:40px;height:20px;background:#ccc}</style>") + kRunner +
             "<div id=plain class=b style='left:5px;top:6px'></div>"
             "<div id=moved class=b style='left:100px;top:0;transform:translate(10px,50%)'></div>"
             "<div id=twice class=b style='left:0;top:40px;transform:scale(2);transform-origin:0 0'><div id=inner class=b style='left:10px;top:5px;rotate:90deg'></div>"
             "<span id=text>ab</span></div>"
             "<div id=turned class=b style='left:200px;top:100px;transform:rotate(45deg)'></div>"
             "<div id=flat class=b style='left:0;top:200px;transform:scale(0)'></div>"
             "<div id=mirror class=b style='left:300px;top:0;transform:matrix(-1,0,0,1,0,0);transform-origin:0 0'></div>"
             "<div id=lines style='position:absolute;left:0;top:500px;width:60px;font:20px monospace;transform:translateX(7px)'><span id=two>aaaa bbbb</span></div>"
             "<div id=window class=b style='position:fixed;left:10px;top:250px;translate:3px 4px'><div id=inwindow class=b style='left:1px;top:2px;scale:.5;transform-origin:0 0'></div></div>"
             "<div id=clip style='position:absolute;left:0;top:130px;width:50px;height:50px;overflow:hidden;transform:translateX(250px)'><div id=seen style='width:100px;height:50px'></div></div>"
             "<div id=scroller style='position:absolute;left:0;top:700px;width:50px;height:50px;overflow:auto;transform:translate(60px,20px)'><div style='height:300px'></div></div>"
             "<div style='height:2000px'></div><script>1</script>").c_str());
  PagePicture picture(a);
  CHECK(page.render_picture(&picture, fonts) && !page.changed());
  const auto rect = [&](const char* name) {
    return talk.run((std::string("var r = document.getElementById('") + name + "').getBoundingClientRect(); console.log(+r.x.toFixed(2), +r.y.toFixed(2), +r.width.toFixed(2), +r.height.toFixed(2))").c_str());
  };
  CHECK(rect("plain") == "5 6 40 20\n" && rect("moved") == "110 10 40 20\n" && rect("twice") == "0 40 80 40\n");
  // (turned around its middle at 30, 15 in the box that is twice as large)
  CHECK(rect("inner") == "40 30 40 80\n");
  CHECK(rect("turned") == "198.79 88.79 42.43 42.43\n" && rect("flat") == "20 210 0 0\n" && rect("mirror") == "260 0 40 20\n");
  CHECK(talk.run("console.log(turned.offsetLeft, turned.offsetTop, turned.offsetWidth, turned.offsetHeight, inner.offsetLeft, inner.offsetTop, getComputedStyle(turned).width, twice.clientWidth)") == "200 100 40 20 10 5 40px 40\n");
  // an inline box: each of its pieces, and the rectangle around them
  CHECK(talk.run("var l = two.getClientRects(), r = two.getBoundingClientRect(); console.log(l.length, l[0].x, l[1].x, l[0].y === r.y, l[1].bottom === r.bottom, r.x, r.width === l[0].width)") == "2 7 7 true true 7 true\n");
  CHECK(talk.run("var t = text.getBoundingClientRect(), p = text.parentNode.getBoundingClientRect(); console.log(t.x === p.x, Math.abs(t.width - 2 * text.offsetWidth) < 1.1)") == "true true\n");
  // a box fixed to the window stays there, transformed or not; the others go with the page
  CHECK(rect("window") == "13 254 40 20\n" && rect("inwindow") == "14 256 20 10\n");
  page.set_scroll({0, 30});
  CHECK(rect("window") == "13 254 40 20\n" && rect("inwindow") == "14 256 20 10\n" && rect("moved") == "110 -20 40 20\n" && rect("inner") == "40 0 40 80\n");
  page.set_scroll({0, 0});
  // what is measured is what is drawn there
  CHECK(talk.run("console.log([[41, 31], [79, 109], [111, 11], [230, 120], [238, 102], [261, 1]].map(function (p) { var e = document.elementFromPoint(p[0], p[1]); return e.id || e.tagName }).join())") ==
        "inner,inner,moved,turned,DIV,mirror\n");
  // a script that changes a transform measures the new place at once
  CHECK(talk.run("plain.style.transform = 'translateX(100px)'; console.log(plain.getBoundingClientRect().x); plain.style.transform = ''; console.log(plain.getBoundingClientRect().x)").size() > 0);
  CHECK(page.render_picture(&picture, fonts) && rect("plain") == "5 6 40 20\n");
  // where in the box the pointer is (offsetX, offsetY), in the box's own pixels
  const auto move = [&](const char* name, int32_t x, int32_t y) {
    Page::PointerInput in;
    in.kind = Page::PointerInput::Kind::Move;
    in.node = serial_with_id(page, name);
    in.x = x;
    in.y = y;
    talk.said();
    (void)page.pointer(in);
    return talk.said();
  };
  (void)talk.run("[inner, mirror].forEach(function (e) { e.onmousemove = function (v) { console.log(+v.offsetX.toFixed(6), +v.offsetY.toFixed(6), v.clientX, v.clientY); v.stopPropagation(); } })");
  CHECK(move("mirror", 290, 5) == "10 5 290 5\n" && move("inner", 60, 40) == "5 10 60 40\n");
  // intersection observers look at what shows
  (void)talk.run("new IntersectionObserver(function (l) { l.forEach(function (e) { var b = e.boundingClientRect, i = e.intersectionRect; console.log(e.target.id, b.x, b.width, i.x, i.width, e.intersectionRatio) }) }).observe(seen)");
  page.run_due_timers(2e12);
  CHECK(talk.said() == "seen 250 100 250 50 0.5\n");
  // the box that scrolls answers to the wheel where it is drawn
  CHECK(page.render_picture(&picture, fonts));
  bool found = false;
  for (const paint::ScrollArea& area : picture.scroll_areas)
    if (area.node == serial_with_id(page, "scroller")) found = area.view.x == 60 && area.view.y == 720 && area.view.width == 50 && area.visible.x == 60 && area.visible.y == 720;
  CHECK(found);
  // scrollIntoView() goes to where the element is drawn
  (void)asked_row(page);
  (void)talk.run("plain.style.cssText = 'top:400px;transform:translateY(100px)'; plain.scrollIntoView()");
  CHECK(page.render_picture(&picture, fonts) && asked_row(page) == 500);
}
static void test_transformed_geometry() {
  TestAllocator a;
  test_transformed_geometry_with(a);
  CHECK(a.live == 0);
}

// What changes in a frame draws the page around it again without laying it out; what changes on the page itself does not go unnoticed for that.
static void test_kept_layout_with(TestAllocator& a) {
  MediaEnvironment media;
  media.width = 400;
  media.height = 300;
  font::FontSet fonts(a);
  fonts.add_bundled_fonts();
  FakeEnvironment env(a);
  env.blobs["http://example.com/dot.png"] = make_picture(a, 2, 2, 0xFFFF0000u);
  Page page(a, env, "http://example.com/", media, true);
  page.set_layout_fonts(&fonts);
  PageTalk talk{page};
  page.load((std::string("<!doctype html><style>body{margin:0} iframe{border:0;display:block;width:100px;height:60px}</style>") + kRunner +
             "<iframe id=f srcdoc=\"<!doctype html><style>body{margin:0}</style><div id=b style='height:20px;background:#f00'></div><iframe id=g style='border:0;display:block;width:50px;height:20px' "
             "srcdoc='<body style=margin:0><div id=c style=height:9px;background:#0f0></div>'></iframe><div style='height:500px'></div><script>1</script>\"></iframe>"
             "<input id=i value=x><div id=d style='height:10px;width:400px;background:#00f'></div><img id=m><div style='height:900px'></div><script>1</script>").c_str());
  PagePicture picture(a);
  uint64_t before = 0;
  // Draws the page: 0 if its boxes were not laid out for it, 1 if they were, 2 if something is left to do.
  const auto draw = [&] {
    before = page.layouts();
    if (!page.render_picture(&picture, fonts) || page.changed()) return 2;
    return page.layouts() != before ? 1 : 0;
  };
  const auto pixels = [&](int32_t scroll = 0) { return WindowPixels(a, picture, fonts, nullptr, 400, 300, scroll); };
  const auto in_frame = [&](const char* code) { (void)talk.run((std::string("new f.contentWindow.Function(\"") + code + "\")()").c_str()); };
  CHECK(draw() == 1 && pixels().at(5, 5) == 0xFF0000 && pixels().at(5, 25) == 0x00FF00);
  CHECK(draw() == 0 && pixels().at(5, 5) == 0xFF0000);   // (drawn again for nothing)
  // (talk.run() changes the page itself, so the frame's script is started first and changes the frame by a timer)
  in_frame("var n = 0; setInterval(function () { b.style.background = ++n % 2 ? '#123456' : '#654321' }, 100)");
  CHECK(draw() == 1);
  const double start = static_cast<double>(env.now_ms());
  page.run_due_timers(start + 150);
  CHECK(page.changed() && draw() == 0 && pixels().at(5, 5) == 0x123456 && pixels().at(5, 25) == 0x00FF00);
  page.run_due_timers(start + 250);
  CHECK(draw() == 0 && pixels().at(5, 5) == 0x654321);
  // ... what is in a frame of the frame too, with its place on the page and what is under the pointer
  page.scroll_area_to(serial_with_id(page, "f"), 0, 10);
  CHECK(page.changed() && draw() == 0 && pixels().at(5, 12) == 0x00FF00 && pixels().at(5, 8) == 0x654321);
  paint::HitResult hit;
  CHECK(picture.hit(5, 12, {}, &hit) && dom::frame_tag_of(hit.node) == 2);
  CHECK(picture.hit(5, 70, {}, &hit) && dom::frame_tag_of(hit.node) == 0);
  // the caret blinks: no layout; typing, and moving it, is one
  page.click(serial_with_id(page, "i"), 5, 65);
  CHECK(draw() == 1);
  page.set_caret_visible(false);
  CHECK(page.changed() && draw() == 0);
  page.set_caret_visible(true);
  CHECK(draw() == 0);
  CHECK(page.key(Page::FormKey::Character, 'y', 0) && draw() == 1);
  // the page changes: text, size of the window, a picture that arrives, a box that scrolls
  const int32_t blue = [&] { for (int32_t y = 60; y < 200; ++y) if (pixels().at(200, y) == 0x0000FF) return y; return 0; }();
  CHECK(blue > 0);
  (void)talk.run("f.style.height = '80px'");
  CHECK(draw() == 1 && pixels().at(200, blue) != 0x0000FF && pixels().at(200, blue + 20) == 0x0000FF);
  MediaEnvironment narrow = media;
  narrow.width = 390;
  page.set_media(narrow);
  CHECK(draw() == 1 && picture.viewport_width == 390 && picture.width() == 400);   // (#d is wider than the window)
  (void)talk.run("m.src = 'dot.png'");
  CHECK(draw() == 1);
  // a script that measures in between leaves nothing behind that does not fit
  (void)talk.run("d.style.height = '30px'; console.log(d.offsetHeight)");
  CHECK(draw() == 1 && pixels().at(200, blue + 45) == 0x0000FF);
  // a sticky box goes where the window is, also when a frame changes at the same time
  (void)talk.run("d.style.cssText = 'position:sticky;top:0;height:10px;width:400px;background:#00f'");
  CHECK(draw() == 1);
  page.set_scroll({0, 200});
  page.run_due_timers(start + 350);
  CHECK(draw() == 1 && pixels(200).at(200, 5) == 0x0000FF);
  page.run_due_timers(start + 450);
  CHECK(draw() == 0 && pixels(200).at(200, 5) == 0x0000FF);
}
static void test_kept_layout() {
  TestAllocator a;
  test_kept_layout_with(a);
  CHECK(a.live == 0);
}

// A page wider than the window: how far it goes, where scripts and events see it, and what stays at the side of the window.
static void test_sideways_with(TestAllocator& a) {
  MediaEnvironment media;
  media.width = 400;
  media.height = 300;
  font::FontSet fonts(a);
  fonts.add_bundled_fonts();
  const auto wide_of = [&](const char* html) {
    FakeEnvironment env(a);
    Page page(a, env, "http://example.com/", media, true);
    page.set_layout_fonts(&fonts);
    page.load(html);
    PagePicture picture(a);
    CHECK(page.render_picture(&picture, fonts));
    return picture.width();
  };
  // what makes a page wide, and what does not
  CHECK(wide_of("<!doctype html><body style='margin:0'><div style='width:1000px;height:10px'></div>") == 1000);
  CHECK(wide_of("<!doctype html><p>short") == 400);
  CHECK(wide_of("<!doctype html><body style='margin:0'><div style='position:absolute;left:-500px;width:100px;height:10px'></div>") == 400);
  CHECK(wide_of("<!doctype html><body style='margin:0'><div style='position:fixed;left:900px;width:100px;height:10px'></div>") == 400);
  CHECK(wide_of("<!doctype html><body style='margin:0'><div style='position:absolute;left:50%;width:300px;height:10px;transform:translateX(-50%)'></div>") == 400);
  CHECK(wide_of("<!doctype html><body style='margin:0'><div style='width:100px;height:10px;transform:translateX(700px)'></div>") == 800);
  CHECK(wide_of("<!doctype html><body style='margin:0;overflow-x:hidden'><div style='width:1000px;height:10px'></div>") == 400);
  CHECK(wide_of("<!doctype html><html style='overflow-x:hidden'><body style='margin:0'><div style='width:1000px;height:10px'></div>") == 400);
  CHECK(wide_of("<!doctype html><body style='margin:0'><div style='overflow:auto'><div style='width:1000px;height:10px'></div></div>") == 400);

  FakeEnvironment env(a);
  Page page(a, env, "http://example.com/", media, true);
  page.set_layout_fonts(&fonts);
  PageTalk talk{page};
  page.load((std::string("<!doctype html><style>body{margin:0}</style>") + kRunner +
             "<div id=w style='position:absolute;left:0;top:0;width:1000px;height:20px;background:#00f'></div><div id=far style='position:absolute;left:900px;top:100px;width:50px;height:20px;background:#f00'></div>"
             "<div id=fix style='position:fixed;left:10px;top:200px;width:20px;height:20px;background:#0f0'></div>"
             "<div style='position:absolute;left:0;top:240px;width:1000px;height:20px'><div id=st style='position:sticky;left:5px;width:20px;height:20px;background:#ff0'></div></div>"
             "<script>var n = 0; onscroll = function () { ++n }; far.onmousedown = function (e) { console.log(e.clientX, e.pageX, e.offsetX, e.pageY) }</script>").c_str());
  PagePicture picture(a);
  const auto draw = [&] { return page.render_picture(&picture, fonts); };
  CHECK(draw() && picture.width() == 1000);
  CHECK(talk.run("console.log(document.documentElement.scrollWidth, document.documentElement.clientWidth, scrollX, pageXOffset, document.scrollingElement.scrollLeft)") == "1000 400 0 0 0\n");
  // a script scrolls, and no further than the page goes
  env.scrolls.clear(), env.scrolls_x.clear();
  CHECK(talk.run("scrollTo(250, 0); console.log(scrollX, scrollY, far.getBoundingClientRect().left, fix.getBoundingClientRect().left)") == "250 0 650 10\n");
  CHECK(talk.run("scrollBy({left: 5000}); console.log(scrollX)") == "600\n");
  CHECK(talk.run("scrollBy(-100, 0); console.log(scrollX); scrollTo({top: 0}); console.log(scrollX)") == "500\n500\n");
  CHECK(talk.run("document.documentElement.scrollLeft = 70; console.log(scrollX, document.documentElement.scrollLeft); scrollTo(-5, 0); console.log(scrollX)") == "70 70\n0\n");
  CHECK(talk.run("scrollTo(NaN, 0); console.log(scrollX); scrollTo(Infinity, 0); console.log(scrollX)") == "0\n0\n");
  CHECK(env.scrolls_x.size() >= 7 && env.scrolls_x[0] == 250 && env.scrolls_x[1] == 600);
  CHECK(talk.run("far.scrollIntoView(); console.log('asked')") == "asked\n");
  paint::ScrollOffset to;
  CHECK(draw() && page.take_scroll_request(&to) && to.x == 550 && !page.take_scroll_request(&to));   // (as far as it needs to go)
  // the user does
  page.set_scroll({600, 0});
  CHECK(talk.run("console.log(scrollX, n > 0, st.getBoundingClientRect().left, fix.getBoundingClientRect().left, document.elementFromPoint(305, 105).id, document.elementFromPoint(15, 205).id)") ==
        "600 true 5 10 far fix\n");
  CHECK(draw());
  paint::HitResult hit;
  CHECK(picture.hit(600 + 15, 205, {600, 0}, &hit) && hit.node == serial_with_id(page, "fix"));
  CHECK(picture.hit(600 + 8, 245, {600, 0}, &hit) && hit.node == serial_with_id(page, "st"));
  CHECK(picture.hit(905, 105, {600, 0}, &hit) && hit.node == serial_with_id(page, "far"));
  Page::PointerInput down;
  down.kind = Page::PointerInput::Kind::Down;
  down.buttons = 1;
  down.node = serial_with_id(page, "far");
  down.x = 905, down.y = 105;
  talk.said();
  page.pointer(down);
  CHECK(talk.said() == "305 905 5 105\n");

  {   // the list of a select and a calendar open inside the window, on a page that goes on beyond it
    FakeEnvironment shop(a);
    Page form(a, shop, "http://example.com/", media, true);
    form.set_layout_fonts(&fonts);
    form.load("<!doctype html><body style='margin:0'><div style='width:2000px;height:10px'></div><select id=s style='position:absolute;left:560px;top:20px;width:30px'><option>A rather long choice, longer than the field</select>"
              "<input type=date id=d style='position:fixed;left:350px;top:80px;width:45px'><script>1</script>");
    PagePicture shown(a);
    CHECK(form.render_picture(&shown, fonts));
    form.set_scroll({200, 0});
    CHECK(form.render_picture(&shown, fonts));
    form.click(serial_with_id(form, "s"), 575, 25);
    CHECK(form.render_picture(&shown, fonts));
    const auto in_list = [&](int32_t x) {
      const dom::Node* at = shown.hit(x, 55, {200, 0}, &hit) ? form.document().by_serial(hit.node) : nullptr;
      return at && at->is_tag("option");
    };
    CHECK(in_list(590) && in_list(480) && !in_list(605));
    form.click(serial_with_id(form, "d"), 200 + 390, 90);   // (its button; it is fixed to the window)
    CHECK(form.render_picture(&shown, fonts));
    CHECK(shown.hit(200 + 300, 150, {200, 0}, &hit) && hit.node == serial_with_id(form, "d"));
  }

  // a page in a frame that is wider than the frame
  FakeEnvironment around(a);
  Page outer(a, around, "http://example.com/", media, true);
  outer.set_layout_fonts(&fonts);
  PageTalk say{outer};
  outer.load((std::string("<!doctype html><style>body{margin:0}</style>") + kRunner +
              "<iframe id=f style='position:absolute;left:100px;top:50px;border:0;width:100px;height:60px' srcdoc=\"<!doctype html><style>body{margin:0}</style><div id=x "
              "style='margin-left:200px;width:50px;height:20px;background:#f00'></div><script>1</script>\"></iframe><script>1</script>").c_str());
  PagePicture all(a);
  CHECK(outer.render_picture(&all, fonts) && all.width() == 400 && all.scroll_areas.count() == 1 && all.scroll_areas[0].max_x == 150 && all.scroll_areas[0].max_y == 0 && all.scroll_areas[0].user_x);
  outer.scroll_area_to(serial_with_id(outer, "f"), 5000, 0);
  CHECK(outer.render_picture(&all, fonts) && all.scroll_areas[0].x == 150 && all.scroll_areas[0].y == 0);
  CHECK(say.run("console.log(f.contentWindow.scrollX, f.contentDocument.getElementById('x').getBoundingClientRect().left)") == "150 50\n");
  CHECK(all.hit(160, 60, {}, &hit) && dom::frame_tag_of(hit.node) != 0);
}

// <iframe loading=lazy>: loads when it comes near the window, and not before.
// Pages without a <script>: handlers in attributes and javascript: links work.
static void test_inline_handlers() {
  TestAllocator a;
  MediaEnvironment media;
  const auto load = [&](Page& page, const char* html) { page.load(html); };
  {
    FakeEnvironment env(a);
    Page page(a, env, "http://example.com/", media, true);
    load(page, "<p id=p onclick=\"this.textContent = 'clicked'\">one</p>");
    page.click(serial_of(page, "p"), 0, 0);
    CHECK(page_text(page, 60).find("clicked") != std::string::npos);
  }
  {
    FakeEnvironment env(a);
    Page page(a, env, "http://example.com/", media, true);
    load(page, "<body onload=\"document.getElementById('p').textContent = 'loaded'\"><p id=p>one</p>");
    CHECK(page_text(page, 60).find("loaded") != std::string::npos);
  }
  {
    FakeEnvironment env(a);
    Page page(a, env, "http://example.com/", media, true);
    load(page, "<a id=l href=\"javascript:void(document.getElementById('p').textContent = 'went')\">go</a><p id=p>one</p>");
    page.click(serial_of(page, "l"), 0, 0);
    CHECK(page_text(page, 60).find("went") != std::string::npos);
  }
  {   // scripts are off, and a page with nothing to run has no engine
    FakeEnvironment env(a);
    Page page(a, env, "http://example.com/", media, false);
    load(page, "<p id=p onclick=\"this.textContent = 'clicked'\">one</p>");
    page.click(serial_of(page, "p"), 0, 0);
    CHECK(page_text(page, 60).find("one") != std::string::npos);
    Page still(a, env, "http://example.com/", media, true);
    load(still, "<p id=p one onclick=' '>one</p><a href=x>two</a>");
    still.click(serial_of(still, "p"), 0, 0);
    CHECK(page_text(still, 60).find("one") != std::string::npos);
  }
  CHECK(a.live == 0);
}

namespace {
// A page that is laid out, pressed and typed on.
struct TypingPage {
  TypingPage(TestAllocator& a, const char* body, int width = 400, bool scripts = true) : a(a), media(make(width)), env(a), page(a, env, "http://example.com/", media, scripts), picture(a), fonts(a) {
    fonts.add_bundled_fonts();
    page.set_layout_fonts(&fonts);
    page.load(("<!doctype html><style>body{margin:0} input,textarea{display:block;margin:0;border:0;padding:0;font:16px monospace}</style>" + std::string(body) +
               "<script>function tcosRun(c) { return String(new Function(c)()) } var log = ''; for (const type of ['input', 'change', 'select', 'focus']) addEventListener(type, e => log += type[0] + (type === 'select' ? 'l' : '') + ' ', true)</script>").c_str());
    draw();
  }
  static MediaEnvironment make(int width) {
    MediaEnvironment m;
    m.width = width;
    m.height = 300;
    return m;
  }
  void draw() {
    for (int i = 0; i < 8; ++i) {
      CHECK(page.render_picture(&picture, fonts));
      if (!page.changed()) return;
    }
  }
  void mouse(Page::PointerInput::Kind kind, const char* id, int x, int y, int clicks = 1, bool shift = false) {
    Page::PointerInput in;
    in.kind = kind;
    in.node = serial_of(page, id);
    in.x = x, in.y = y;
    in.clicks = static_cast<uint8_t>(clicks);
    in.shift = shift;
    in.buttons = kind == Page::PointerInput::Kind::Up ? 0 : 1;
    (void)page.pointer(in);
  }
  void press(const char* id, int x, int y, int clicks = 1, bool shift = false) {
    mouse(Page::PointerInput::Kind::Down, id, x, y, clicks, shift);
    mouse(Page::PointerInput::Kind::Up, id, x, y, clicks, shift);
    page.click(serial_of(page, id), x, y);
  }
  std::string run(const char* code) {
    const DomBindings::HookArg arg = DomBindings::HookArg::of(StringView(code, std::strlen(code)));
    String out(a);
    CHECK(page.call_global("tcosRun", &arg, 1, &out));
    return std::string(out.data(), out.size());
  }
  // "start-end" of the selection of a field, and where its caret is.
  std::string at(const char* id) {
    uint32_t s, e, c;
    dom::get_selection(page.document().element_by_id(id), &s, &e, &c);
    return std::to_string(s) + "-" + std::to_string(e) + "@" + std::to_string(c);
  }
  void key(Page::FormKey k, uint8_t modifiers = 0, char c = 0) { (void)page.key(k, c, modifiers); }
  TestAllocator& a;
  MediaEnvironment media;
  FakeEnvironment env;
  Page page;
  PagePicture picture;
  font::FontSet fonts;
};
}  // namespace

// The animation elements of drawings (SMIL), and which of their shapes the pointer is on.
static void test_svg_motion() {
  TestAllocator a;
  {   // what the values come to, on the class itself
    dom::Document doc(a);
    const char* text = "<svg><rect id=r x=5 width=10 fill='red'><animate id=x attributeName=x from=0 to=100 dur=2s begin=1s fill=freeze />"
                       "<animate id=w attributeName=width values='0;10;40' keyTimes='0;0.75;1' dur=4s repeatCount=2 accumulate=sum />"
                       "<animate attributeName=fill from=red to='#00f' dur=2s begin=x.end />"
                       "<set attributeName=opacity to=0.25 begin='x.begin+0.5s' dur=1s />"
                       "<animateTransform attributeName=transform type=rotate from='0 5 5' to='90 5 5' dur=1s repeatCount=indefinite />"
                       "<animate attributeName=y values='0;10' calcMode=discrete dur=2s /><animate attributeName=rx by=4 from=2 dur=2s />"
                       "<animate attributeName=ry values='0;10;100' calcMode=paced dur=10s /></rect>"
                       "<circle id=c><animateMotion path='M0,0 L30,0 L30,10' dur=4s rotate=auto /><animate attributeName=r values='0;10' dur=1s calcMode=spline keySplines='0.5 0 0.5 1' keyTimes='0;1'/></circle></svg>";
    CHECK(dom::build_document(doc, text, nullptr));
    dom::Node* svg = nullptr;
    for (dom::Node* n = doc.root(); n && !svg; n = dom::next_in_tree(n, doc.root())) svg = n->is_tag("svg") ? n : nullptr;
    SvgMotion m(a);
    CHECK(svg && m.read(svg) && !m.empty());
    const auto value = [&](const char* id, const char* name) {
      for (const SvgMotion::Result& r : m.sample(nullptr))
        if (r.node == doc.element_by_id(id) && r.name.view().equals(name)) return std::string(r.value.data(), r.value.size());
      return std::string("-");
    };
    m.advance(0);
    CHECK(value("r", "x") == "-" && value("r", "width") == "0" && value("r", "transform") == "rotate(0 5 5)" && value("r", "opacity") == "-");
    m.advance(0.5);
    CHECK(value("r", "transform") == "rotate(45 5 5)" && value("c", "r") == "5" && value("r", "rx") == "3" && value("r", "y") == "0");
    m.advance(1.5);
    CHECK(value("r", "x") == "25" && value("r", "width") == "5" && value("r", "opacity") == "0.25" && value("r", "y") == "10" && value("r", "transform") == "rotate(45 5 5)");
    CHECK(value("r", "ry") == "15" && value("c", "-motion") == "translate(15 0)");
    m.advance(4);
    CHECK(value("r", "x") == "100" && value("r", "fill") == "#800080ff" && value("r", "width") == "40" && value("r", "opacity") == "-" && value("c", "-motion") == "-");
    m.advance(7);
    CHECK(value("r", "width") == "50" && value("r", "fill") == "-");
    m.seek(3.5);
    CHECK(m.time() == 3.5 && value("r", "fill") == "#bf0040ff" && value("c", "-motion") == "translate(30 5)rotate(90)");
    SvgMotion::News news;
    int begun = 0, ended = 0, repeated = 0;
    while (m.take_news(&news)) begun += StringView(news.type).equals("beginEvent"), ended += StringView(news.type).equals("endEvent"), repeated += StringView(news.type).equals("repeatEvent");
    CHECK(begun == 10 && ended >= 7 && repeated >= 2);
    // the document is as before while nothing is drawn
    {
      const SvgMoment moment(a, &m, nullptr);
      StringView v;
      CHECK(dom::get_attribute(doc.element_by_id("r"), "x", &v) && v.equals("100") && dom::get_attribute(doc.element_by_id("r"), "-transform", &v) && doc.element_by_id("r")->animated.size() > 0);
    }
    StringView v;
    CHECK(dom::get_attribute(doc.element_by_id("r"), "x", &v) && v.equals("5") && !dom::get_attribute(doc.element_by_id("r"), "-transform", &v) && doc.element_by_id("r")->animated.empty());
    // broken and cut off values do no harm
    std::string all = text;
    for (size_t cut = 0; cut < all.size(); cut += 3) {
      for (const std::string& broken : {all.substr(0, cut), [&] { std::string s = all; s[cut] = static_cast<char>(s[cut] ^ (1 << (cut % 7))); return s; }()}) {
        dom::Document other(a);
        if (!dom::build_document(other, StringView(broken.data(), broken.size()), nullptr)) continue;
        dom::Node* drawing = nullptr;
        for (dom::Node* n = other.root(); n && !drawing; n = dom::next_in_tree(n, other.root())) drawing = n->is_tag("svg") ? n : nullptr;
        if (!drawing) continue;
        SvgMotion motion(a);
        if (!motion.read(drawing)) continue;
        for (const double t : {0.0, 0.7, 2.0, 9.0}) {
          motion.advance(t);
          const SvgMoment moment(a, &motion, nullptr);
        }
      }
    }
  }
  const auto pixel = [](TypingPage& t, const char* id, int x, int y) {
    Surface32 target(t.a, 100, 100);
    graphics::SoftwareRenderer2D renderer(target.surface);
    renderer.fill_rect({0, 0, 100, 100}, 0xFFFFFFFFu);
    t.page.objects().paint_object(renderer, t.page.document().element_by_id(id)->serial, ObjectKind::Svg, 0, 0, 100, 100, Rect2D{0, 0, 100, 100});
    return target.at(x, y) & 0xFFFFFFu;
  };
  const auto go = [](TypingPage& t, uint64_t ms) {
    t.env.clock += ms;
    (void)t.page.step_objects(static_cast<double>(t.env.now_ms()));
  };
  for (const bool scripts : {true, false}) {   // in a page, with scripts and without
    TypingPage t(a, "<svg id=s width=100 height=100 style='display:block'><style>.a{fill:green}</style><rect id=r class=a width=20 height=100><animate attributeName=x values='0;80' dur=1s fill=freeze calcMode=discrete />"
                    "<set attributeName=fill to=blue begin=click /></rect></svg>", 400, scripts);
    CHECK(pixel(t, "s", 10, 50) == 0x008000 && pixel(t, "s", 90, 50) != 0x008000);
    double due = 0;
    CHECK(t.page.next_timer(&due) && due <= static_cast<double>(t.env.now_ms()) + 40);
    go(t, 600);
    CHECK(t.page.objects().take_dirty());
    CHECK(pixel(t, "s", 90, 50) == 0x008000 && pixel(t, "s", 10, 50) != 0x008000);
    go(t, 600);
    CHECK(pixel(t, "s", 90, 50) == 0x008000);
    paint::HitResult hit;
    t.draw();
    CHECK(t.picture.hit(90, 50, {}, &hit) && hit.node == serial_of(t.page, "r"));   // (where it is now)
    CHECK(t.picture.hit(10, 50, {}, &hit) && hit.node == serial_of(t.page, "s"));
    t.page.click(serial_of(t.page, "r"), 90, 50);
    go(t, 10);
    CHECK(pixel(t, "s", 90, 50) == 0x0000FF);
    (void)t.page.next_timer(&due);
    go(t, 10000);
    (void)t.page.objects().take_dirty();
    go(t, 100);
    CHECK(!t.page.objects().take_dirty());   // (nothing moves any more: nothing is drawn)
  }
  {   // the script side
    TypingPage t(a, "<svg id=s width=100 height=100 style='display:block'><circle id=c cx=10 cy=50 r=10 onclick=\"log += 'click '\"><animate id=m attributeName=cx to=90 dur=2s begin=indefinite fill=freeze onbegin=\"log += 'on '\" />"
                    "<animateTransform id=tr attributeName=transform type=translate from=0 to='0 20' dur=4s /></circle></svg>");
    CHECK(t.run("const m = document.getElementById('m'), c = document.getElementById('c'); m.addEventListener('beginEvent', e => log += 'begin '); m.onend = e => log += 'end ';"
                "log = ''; m.beginElement(); return [m.constructor.name, m instanceof SVGAnimationElement, m.targetElement === c, m.getSimpleDuration(), m.getStartTime()].join()") == "SVGAnimateElement,true,true,2,0");
    go(t, 1000);
    CHECK(t.run("const c = document.getElementById('c'); return [c.cx.baseVal.value, c.cx.animVal.value, c.getAttribute('cx'), c.transform.baseVal.numberOfItems, c.transform.animVal.getItem(0).matrix.f, document.getElementById('s').getCurrentTime()].join()") ==
          "10,50,10,0,5,1");
    CHECK(t.run("return [document.elementFromPoint(50, 55).id, document.elementFromPoint(10, 55).id, document.elementsFromPoint(50, 55).map(e => e.id || e.localName).join(' ')].join()") == "c,s,c s body html");
    CHECK(t.run("try { document.getElementById('c').cx.animVal.value = 4; return 'no' } catch (e) { return e.name }") == "NoModificationAllowedError");
    CHECK(t.run("const s = document.getElementById('s'); s.pauseAnimations(); return s.animationsPaused()") == "true");
    go(t, 500);
    CHECK(t.run("const s = document.getElementById('s'); const was = s.getCurrentTime(); s.unpauseAnimations(); s.setCurrentTime(1.5); return was + ' ' + document.getElementById('c').cx.animVal.value") == "1 70");
    go(t, 1000);
    CHECK(t.run("return log + document.getElementById('c').cx.animVal.value") == "on begin end 90");
    CHECK(t.run("log = ''; document.getElementById('c').dispatchEvent(new MouseEvent('click', {bubbles: true})); return log") == "click ");
    CHECK(t.run("const s = document.getElementById('s'), n = document.createElementNS('http://www.w3.org/2000/svg', 'set'); n.setAttribute('attributeName', 'r'); n.setAttribute('to', '3'); document.getElementById('c').appendChild(n);"
                "return document.getElementById('c').r.animVal.value + ' ' + (n instanceof SVGSetElement)") == "3 true");
  }
  {   // a file used as a picture moves too
    TypingPage t(a, "<img id=i width=20 height=10 style='display:block' src=\"data:image/svg+xml,%3Csvg xmlns='http://www.w3.org/2000/svg' width='20' height='10'%3E%3Crect width='10' height='10' fill='blue'%3E%3Canimate attributeName='x' "
                    "values='0;10' calcMode='discrete' dur='2s' repeatCount='indefinite'/%3E%3C/rect%3E%3C/svg%3E\">");
    const auto left = [&] {
      Surface32 target(a, 20, 10);
      graphics::SoftwareRenderer2D renderer(target.surface);
      renderer.fill_rect({0, 0, 20, 10}, 0xFFFFFFFFu);
      t.page.objects().paint_object(renderer, serial_of(t.page, "i"), ObjectKind::Image, 0, 0, 20, 10, Rect2D{0, 0, 20, 10});
      return (target.at(5, 5) & 0xFFFFFFu) == 0x0000FF && (target.at(15, 5) & 0xFFFFFFu) != 0x0000FF;
    };
    double due = 0;
    CHECK(left() && t.page.next_timer(&due) && due < static_cast<double>(t.env.now_ms()) + 40);
    go(t, 1200);
    CHECK(!left());
    go(t, 1000);
    CHECK(left());
  }
  {   // which shapes are met
    TypingPage t(a, "<svg id=s width=200 height=100 viewBox='0 0 100 50' style='display:block;border:5px solid;padding:5px'><rect id=back width=100 height=50 fill=none />"
                    "<circle id=ring cx=15 cy=15 r=10 fill=none stroke=red stroke-width=4 /><g id=g transform='translate(50 0)'><path id=p d='M0 0H20V20H0zM5 5H15V15H5z' fill-rule=evenodd /></g>"
                    "<rect id=off x=80 width=20 height=20 pointer-events=none /><rect id=hid x=80 y=30 width=20 height=20 visibility=hidden style='pointer-events:all' />"
                    "<defs><rect id=in width=10 height=10 /><clipPath id=half><rect width=5 height=50 /></clipPath></defs><use id=u href='#in' x=0 y=40 /><rect id=cut x=0 y=28 width=10 height=10 clip-path='url(#half)' />"
                    "<a id=link href='/there'><text id=t x=30 y=40 font-size=10>Word</text></a></svg>");
    const auto at_point = [&](double x, double y) { char code[128]; std::snprintf(code, sizeof code, "return document.elementFromPoint(%g, %g).id", 10 + x * 2, 10 + y * 2); return t.run(code); };
    CHECK(at_point(15, 15) == "s" && at_point(15, 5) == "ring" && at_point(52, 2) == "p" && at_point(60, 10) == "s" && at_point(90, 10) == "s" && at_point(90, 40) == "hid");
    CHECK(at_point(5, 45) == "u" && at_point(2, 32) == "cut" && at_point(8, 32) == "s" && at_point(40, 37) == "t");
    paint::HitResult hit;
    CHECK(t.picture.hit(10 + 80, 10 + 74, {}, &hit) && hit.node == serial_of(t.page, "t") && hit.link == serial_of(t.page, "link"));
  }
}

// <foreignObject>: pieces of the page in a drawing.
static void test_foreign_object() {
  TestAllocator a;
  TypingPage t(a, "<div style='height:50px'></div><svg id=s width=200 height=200 viewBox='0 0 100 100' style='display:block;color:green'><rect id=back width=100 height=100 fill='#eee'/>"
                  "<g transform='translate(10 20)' opacity=0.5><foreignObject id=f x=5 y=0 width=40 height=30><div xmlns='http://www.w3.org/1999/xhtml' id=d style='width:50%;height:10px;background:red'></div>"
                  "<input id=i style='width:30px;height:12px'><p id=abs style='position:absolute;margin:0;right:0;bottom:0;width:8px;height:4px'></p><svg id=in width=10 height=5 style='display:block'><rect id=ir width=10 height=5 /></svg></foreignObject></g>"
                  "<foreignObject id=none width=0 height=10><b id=nb>x</b></foreignObject><defs><foreignObject width=9 height=9><b id=nd>x</b></foreignObject></defs></svg>");
  const auto box = [&](const char* id) { return t.run(("const r = document.getElementById('" + std::string(id) + "').getBoundingClientRect(); return [r.x, r.y, r.width, r.height].join()").c_str()); };
  CHECK(box("f") == "30,90,80,60" && box("d") == "30,90,40,20" && box("abs") == "94,142,16,8" && box("in") == "30,134,20,10");
  CHECK(box("nb") == "0,0,0,0" && box("nd") == "0,0,0,0");
  CHECK(t.run("return getComputedStyle(document.getElementById('i').parentNode).color") == "rgb(0, 128, 0)");
  const auto at = [&](int x, int y) { char code[96]; std::snprintf(code, sizeof code, "return document.elementFromPoint(%d, %d).id", x, y); return t.run(code); };
  CHECK(at(40, 100) == "d" && at(100, 100) == "f" && at(40, 120) == "i" && at(5, 240) == "back" && at(40, 140) == "ir");
  paint::HitResult hit;
  CHECK(t.picture.hit(40, 100, {}, &hit) && hit.node == serial_of(t.page, "d"));
  // typing in it
  t.press("i", 40, 120);
  t.page.key(Page::FormKey::Character, 'a', 0);
  CHECK(t.run("return document.activeElement.id") == "i");
  {   // a script that measures it before the drawing was shown once
    TypingPage early(a, "<svg width=100 height=100><foreignObject x=10 y=20 width=50 height=40><p id=p style='margin:0;height:9px'></p></foreignObject></svg><script>var first = (r => [r.x, r.y, r.width, r.height].join())(document.getElementById('p').getBoundingClientRect())</script>");
    CHECK(early.run("return first") == "10,20,50,9");
  }
  {   // a picture that is still on show when its page is gone: what is under the pointer is the drawing then, and links are still links
    PagePicture left(a);
    font::FontSet fonts(a);
    fonts.add_bundled_fonts();
    {
      FakeEnvironment env(a);
      Page gone(a, env, "http://example.com/", TypingPage::make(400), true);
      gone.set_layout_fonts(&fonts);
      gone.load("<!doctype html><body style='margin:0'><svg width=100 height=100 style='display:block'><rect width=50 height=50 /></svg><a href='/there'>text to point at</a>");
      CHECK(gone.render_picture(&left, fonts) && left.hit(10, 10, {}, &hit) && left.node(hit.node)->is_tag("rect"));
    }
    CHECK(left.hit(10, 10, {}, &hit) && left.node(hit.node)->is_tag("svg") && left.hit(10, 108, {}, &hit) && hit.link != 0 && left.node(hit.link)->is_tag("a"));
  }
  {   // ... and its animations: what is under the pointer, and where its HTML is, are where the drawing shows it now
    TypingPage m(a, "<svg id=s width=200 height=100 style='display:block'><g><animateTransform attributeName=transform type=translate from='0 0' to='100 0' dur=1s fill=freeze />"
                    "<foreignObject id=f width=50 height=20><p id=p style='margin:0;height:20px'></p></foreignObject></g></svg>");
    const auto go = [&](uint64_t ms) {   // (no picture is made: a script asks before the next one)
      m.env.clock += ms;
      (void)m.page.step_objects(static_cast<double>(m.env.now_ms()));
    };
    const auto where = [&] { return m.run("const r = document.getElementById('p').getBoundingClientRect(); return [r.x, r.y, r.width, r.height, document.elementFromPoint(10, 10).id, document.elementFromPoint(110, 10).id].join()"); };
    CHECK(where() == "0,0,50,20,p,s");
    go(500);
    CHECK(where() == "50,0,50,20,s,s");
    go(600);
    CHECK(where() == "100,0,50,20,s,p");
    m.draw();
    paint::HitResult moved;
    CHECK(m.picture.hit(110, 10, {}, &moved) && moved.node == serial_of(m.page, "p"));
    go(1000);   // (it stays there: nothing more to lay out)
    CHECK(where() == "100,0,50,20,s,p");
  }
  // it follows the drawing
  (void)t.run("document.getElementById('s').style.width = '100px'; document.getElementById('s').style.height = '100px'; document.getElementById('f').setAttribute('x', 10)");
  t.draw();
  CHECK(box("f") == "20,70,40,30");
  (void)t.run("document.getElementById('f').parentNode.remove()");
  t.draw();
  CHECK(at(20, 60) == "back");
}

// <foreignObject> is painted in its place among the shapes of its drawing, with the clips, masks and opacity around it, also where <use> shows it and in an .svg picture.
// A WebGL canvas on the page without preserveDrawingBuffer: once its frame has been composited, its drawing buffer is cleared (WebGL 2.2). It goes on showing
// that frame until something is drawn; readPixels, drawImage and toDataURL see the cleared buffer; the next frame starts from it. With preserveDrawingBuffer
// the buffer keeps what was drawn.
static void test_webgl_drawing_buffer_after_composite() {
  TestAllocator a;
  TypingPage t(a, "<canvas id=k width=4 height=4 style='display:block'></canvas><canvas id=p width=4 height=4 style='display:block'></canvas>"
                  "<script>var k = document.getElementById('k').getContext('webgl'), p = document.getElementById('p').getContext('webgl', { preserveDrawingBuffer: true });"
                  "[k, p].forEach(function (g) { g.clearColor(1, 0, 0, 1); g.clear(g.COLOR_BUFFER_BIT); });"
                  "function px(g, x, y) { var b = new Uint8Array(4); g.readPixels(x, y, 1, 1, g.RGBA, g.UNSIGNED_BYTE, b); return Array.prototype.join.call(b); }"
                  "function copied(id) { var c = document.createElement('canvas'); c.width = 4; c.height = 4; var x = c.getContext('2d'); x.drawImage(document.getElementById(id), 0, 0); return Array.prototype.join.call(x.getImageData(1, 1, 1, 1).data); }"
                  "var blank = document.createElement('canvas'); blank.width = 4; blank.height = 4;</script>");
  // (the page has been drawn once: that was the composite)
  CHECK(t.run("return [px(k, 1, 1), px(p, 1, 1), copied('k'), copied('p'), document.getElementById('k').toDataURL() === blank.toDataURL(), k.getError()].join(' ')") ==
        "0,0,0,0 255,0,0,255 0,0,0,0 255,0,0,255 true 0");
  {   // what is shown is still the frame that was drawn
    WindowPixels w(a, t.picture, t.fonts, &t.page.object_painter(), 40, 40, 0);
    CHECK(w.at(1, 1) == 0xFF0000 && w.at(3, 3) == 0xFF0000 && w.at(1, 5) == 0xFF0000);
  }
  // within a task, before the next composite, what is drawn can be read back; the next frame starts from the cleared buffer
  CHECK(t.run("k.enable(k.SCISSOR_TEST); k.scissor(0, 0, 1, 1); k.clearColor(0, 1, 0, 1); k.clear(k.COLOR_BUFFER_BIT); return [px(k, 0, 0), px(k, 3, 3)].join(' ')") ==
        "0,255,0,255 0,0,0,0");
  t.draw();
  {
    WindowPixels w(a, t.picture, t.fonts, &t.page.object_painter(), 40, 40, 0);
    CHECK(w.at(0, 3) == 0x00FF00 && w.at(3, 0) == 0xFFFFFF && w.at(2, 2) == 0xFFFFFF);   // (GL's row 0 is the bottom one; the rest is the page behind)
    CHECK(w.at(1, 5) == 0xFF0000);
  }
  // a frame in which nothing is drawn changes nothing; a canvas out of the document is never composited
  t.draw();
  CHECK(t.run("var o = document.createElement('canvas').getContext('webgl'); o.clearColor(0, 0, 1, 1); o.clear(o.COLOR_BUFFER_BIT); window.o = o; return px(k, 0, 0)") == "0,0,0,0");
  t.draw();
  CHECK(t.run("return [px(o, 0, 0), px(p, 2, 2)].join(' ')") == "0,0,255,255 255,0,0,255");
}

static void test_foreign_object_painting() {
  TestAllocator a;
  TypingPage t(a, "<style>body{margin:0} div{width:40px;height:40px}</style><svg width=300 height=100 style='display:block'>"
                  "<defs><clipPath id=c><rect width=10 height=10 /></clipPath><mask id=m><rect width=10 height=40 fill=white /></mask>"
                  "<foreignObject id=tpl width=20 height=20><div style='width:20px;height:20px;background:#00f'></div></foreignObject></defs>"
                  "<foreignObject id=under width=40 height=40><div id=red style='background:#f00'></div></foreignObject><rect x=20 y=20 width=20 height=20 fill='#0f0' />"
                  "<g transform='translate(50 0)' clip-path='url(#c)'><foreignObject width=40 height=40><div style='background:#f00'></div></foreignObject></g>"
                  "<foreignObject x=100 y=0 width=40 height=40 opacity=0.5><div style='background:#000'></div></foreignObject>"
                  "<use href='#tpl' x=150 y=0 />"
                  "<g transform='translate(200 0)' mask='url(#m)'><foreignObject width=40 height=40><div style='background:#f00'></div></foreignObject></g>"
                  "<rect x=250 y=0 width=40 height=40 fill='#0f0' /><foreignObject x=250 y=0 width=40 height=40><div style='width:20px;height:20px;background:#f00'></div></foreignObject>"
                  "</svg><img id=pic src=\"data:image/svg+xml,<svg xmlns='http://www.w3.org/2000/svg' width='20' height='20'><rect width='20' height='20' fill='lime'/>"
                  "<foreignObject width='10' height='20'><div xmlns='http://www.w3.org/1999/xhtml' style='width:10px;height:20px;background:blue'></div></foreignObject></svg>\" "
                  "style='display:block'>");
  t.draw();
  WindowPixels w(a, t.picture, t.fonts, &t.page.object_painter(), 400, 300, 0);
  CHECK(w.at(5, 5) == 0xFF0000 && w.at(30, 30) == 0x00FF00);    // (beneath the square drawn after it)
  CHECK(w.at(55, 5) == 0xFF0000 && w.at(65, 15) == 0xFFFFFF && w.at(55, 30) == 0xFFFFFF);   // (clipped)
  const uint32_t half = w.at(110, 10);
  CHECK((half & 0xFF) >= 0x70 && (half & 0xFF) <= 0x90 && half == ((half & 0xFF) * 0x010101u));   // (half seen)
  CHECK(w.at(155, 5) == 0x0000FF && w.at(175, 5) == 0xFFFFFF);   // (where <use> shows it)
  CHECK(w.at(205, 20) == 0xFF0000 && w.at(225, 20) == 0xFFFFFF);  // (masked)
  CHECK(w.at(255, 5) == 0xFF0000 && w.at(285, 30) == 0x00FF00);  // (over the square drawn before it)
  CHECK(w.at(5, 110) == 0x0000FF && w.at(15, 110) == 0x00FF00);  // (in an .svg picture)
  // what is under the pointer is still the HTML in it
  CHECK(t.run("return document.elementFromPoint(5, 5).id") == "red");
  // it follows changes of the drawing around it
  (void)t.run("document.getElementById('under').setAttribute('x', 300)");
  t.draw();
  WindowPixels moved(a, t.picture, t.fonts, &t.page.object_painter(), 400, 300, 0);
  CHECK(moved.at(5, 5) == 0xFFFFFF);
  {   // HTML larger than one picture: what the drawing shows of it is all there (made smaller), and what it cannot show is not painted
    TypingPage big(a, "<style>body{margin:0}</style><svg width=500 height=20 viewBox='0 0 5000 200' style='display:block'><foreignObject width=5000 height=200>"
                      "<div style='width:5000px;height:200px;background:linear-gradient(to right, #f00 50%, #00f 50%)'></div></foreignObject></svg>"
                      "<svg width=100 height=100 style='display:block'><foreignObject x=-10000 y=-9950 width=20000 height=20000><div style='width:20000px;height:20000px;"
                      "background:linear-gradient(#000 50%, #0f0 50%) 0 0 / 100% 100%'></div></foreignObject></svg>");
    big.draw();
    WindowPixels w2(a, big.picture, big.fonts, &big.page.object_painter(), 500, 120, 0);
    CHECK(w2.at(10, 10) == 0xFF0000 && w2.at(240, 10) == 0xFF0000 && w2.at(260, 10) == 0x0000FF && w2.at(490, 10) == 0x0000FF);   // (not cut off at 4096)
    CHECK(w2.at(50, 45) == 0x000000 && w2.at(50, 95) == 0x00FF00);   // (the middle of a 20000 x 20000 box)
  }
  {   // more than 64 million pixels that the drawing shows: all painted, a tile at a time (nothing left out at the bottom)
    TypingPage huge(a, "<style>body{margin:0}</style><svg width=90 height=90 viewBox='0 0 9000 9000' style='display:block'><foreignObject width=9000 height=9000>"
                       "<div style='width:9000px;height:9000px;background:linear-gradient(#000 50%, #0f0 50%), #fff'></div></foreignObject></svg>");
    huge.draw();
    WindowPixels w3(a, huge.picture, huge.fonts, &huge.page.object_painter(), 100, 100, 0);
    CHECK(w3.at(45, 10) == 0x000000 && w3.at(45, 80) == 0x00FF00 && w3.at(5, 88) == 0x00FF00 && w3.at(85, 88) == 0x00FF00);
  }
  {   // <foreignObject>s in drawings in <foreignObject>s, as deep as the page has them; and a drawing that shows itself (<use> of what holds it) ends
    std::string deep = "<div style='width:20px;height:20px;background:#f00'></div>";
    for (int level = 0; level < 6; ++level)
      deep = "<svg width=20 height=20 style='display:block'><foreignObject width=20 height=20>" + deep + "</foreignObject></svg>";
    TypingPage nest(a, ("<style>body{margin:0}</style>" + deep +
                       "<svg width=20 height=20 style='display:block'><g id=outer><foreignObject width=20 height=20><svg width=20 height=20 style='display:block'>"
                       "<rect width=10 height=20 fill='#00f'/><use href='#outer' x=10 /></svg></foreignObject></g></svg>").c_str());
    nest.draw();
    WindowPixels w4(a, nest.picture, nest.fonts, &nest.page.object_painter(), 40, 40, 0);
    CHECK(w4.at(10, 10) == 0xFF0000);   // (six levels down)
    CHECK(w4.at(5, 30) == 0x0000FF);
  }
  {   // the HTML in an .svg picture shows the pictures the file holds (data: addresses, its drawings), and nothing from elsewhere
    const std::string file =
        "<svg xmlns='http://www.w3.org/2000/svg' width='50' height='10'><foreignObject width='50' height='10'><div xmlns='http://www.w3.org/1999/xhtml' style='display:flex'>"
        "<img src=\"data:image/svg+xml,%3Csvg xmlns='http://www.w3.org/2000/svg' width='10' height='10'%3E%3Crect width='10' height='10' fill='%2300f'/%3E%3C/svg%3E\" style='width:10px;height:10px;display:block'/>"
        "<div style='width:10px;height:10px;background:url(data:image/svg+xml,%3Csvg%20xmlns=%22http://www.w3.org/2000/svg%22%20width=%225%22%20height=%225%22%3E%3Crect%20width=%225%22%20height=%225%22%20fill=%22red%22/%3E%3C/svg%3E)'></div>"
        "<svg width='10' height='10' style='display:block'><rect width='10' height='10' fill='lime'/></svg>"
        "<img src='http://example.com/elsewhere.png' style='width:10px;height:10px;display:block'/>"
        "<svg width='10' height='10' style='display:block'><foreignObject width='10' height='10'><div style='width:10px;height:10px;background:#ff0'></div></foreignObject></svg>"
        "</div></foreignObject></svg>";
    media::Image shown(a);
    CHECK(rasterize_svg(a, StringView(file.data(), file.size()), &shown, &t.fonts) && shown.width() == 50 && shown.height() == 10);
    const auto px = [&](uint32_t x) { return shown.frame(0)[uint64_t{5} * 50 + x]; };
    CHECK((px(5) & 0xFFFFFFu) == 0x0000FF && (px(15) & 0xFFFFFFu) == 0xFF0000 && (px(25) & 0xFFFFFFu) == 0x00FF00 && px(35) >> 24 == 0 && (px(45) & 0xFFFFFFu) == 0xFFFF00);
    {   // <foreignObject>s in drawings in <foreignObject>s of the file, as deep as it has them; one that shows itself through <use> ends
      std::string deep = "<div xmlns='http://www.w3.org/1999/xhtml' style='width:10px;height:10px;background:#0ff'></div>";
      for (int level = 0; level < 5; ++level)
        deep = "<svg xmlns='http://www.w3.org/2000/svg' width='10' height='10' style='display:block'><foreignObject width='10' height='10'>" + deep + "</foreignObject></svg>";
      const std::string nested = "<svg xmlns='http://www.w3.org/2000/svg' width='20' height='10'><foreignObject width='10' height='10'>" + deep +
                                 "</foreignObject><g id='self'><foreignObject x='10' width='10' height='10'><svg xmlns='http://www.w3.org/2000/svg' width='10' height='10' style='display:block'>"
                                 "<rect width='5' height='10' fill='#f0f'/><use href='#self' x='5'/></svg></foreignObject></g></svg>";
      media::Image deep_shown(a);
      CHECK(rasterize_svg(a, StringView(nested.data(), nested.size()), &deep_shown, &t.fonts) && deep_shown.width() == 20);
      const auto at = [&](uint32_t x) { return deep_shown.frame(0)[uint64_t{5} * 20 + x] & 0xFFFFFFu; };
      CHECK(at(5) == 0x00FFFF && at(12) == 0xFF00FF);   // (six levels down; and the drawing that shows itself)
    }
    // a picture in a picture in ... : past kMaxSvgNesting deep, nothing more is drawn (a file that holds itself over and over cannot use up the stack)
    const auto nested = [&](uint32_t depth) {
      std::string inner = "<svg xmlns='http://www.w3.org/2000/svg' width='4' height='4'><rect width='4' height='4' fill='blue'/></svg>";
      for (uint32_t i = 0; i < depth; ++i) {
        std::string coded;
        for (const char c : inner) {
          char hex[4];
          std::snprintf(hex, sizeof hex, "%%%02X", static_cast<unsigned char>(c));
          coded += (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ? std::string(1, c) : std::string(hex);
        }
        inner = "<svg xmlns='http://www.w3.org/2000/svg' width='4' height='4'><image href='data:image/svg+xml," + coded + "' width='4' height='4'/></svg>";
      }
      media::Image out(a);
      return rasterize_svg(a, StringView(inner.data(), inner.size()), &out, &t.fonts) && (out.frame(0)[0] & 0xFFFFFFu) == 0x0000FF && out.frame(0)[0] >> 24 == 0xFF;
    };
    CHECK(nested(browser::kMaxSvgNesting) && !nested(browser::kMaxSvgNesting + 1));
  }
}

static void test_svg_geometry() {
  TestAllocator a;
  TypingPage t(a, R"HTML(<!doctype html><style>body{margin:0}#m{transform:rotate(30deg);transform-box:fill-box;transform-origin:center}</style><div style="height:40px"></div>
<svg id=s width=300 height=200 viewBox="0 0 100 100" style="display:block;border:3px solid;padding:2px;margin-left:10px"><g id=g transform="translate(10 20) scale(2)"><rect id=r x=1 y=2 width=10 height=5 stroke=red stroke-width=2 /><circle id=c cx=20 cy=10 r=4 visibility=hidden /></g>
<rect id=m x=50 y=50 width=20 height=10 /><svg id=n x=60 y=10 width=30 height=20 viewBox="0 0 10 10"><rect id=q x=1 y=1 width=4 height=4 /></svg><foreignObject id=f x=5 y=70 width=20 height=10></foreignObject><defs><rect id=d x=3 width=4 height=5 /></defs><path id=p d="M10 90 C 10 60 40 60 40 90" fill=none stroke=black /><g id=e></g><image id=i x=80 y=80 width=10 height=10 /></svg><pre id=o></pre>
<script>const R=v=>Math.round(v*100)/100,o=[];for(const id of 'sgrcmnqfdpei'){const e=document.getElementById(id),b=e.getBBox(),c=e.getCTM(),t=e.getScreenCTM(),q=e.getBoundingClientRect(),M=m=>m?[m.a,m.b,m.c,m.d,m.e,m.f].map(R).join():'null';o.push(id+' '+[b.x,b.y,b.width,b.height].map(R)+' | '+M(c)+' | '+M(t)+' | '+[q.x,q.y,q.width,q.height].map(R))}document.getElementById('o').textContent=o.join('\n')</script>
)HTML");
  const std::string got = t.run("return document.getElementById('o').textContent");
  if (getenv("SHOW_GEOMETRY")) printf("%s\n", got.c_str());
  // (what Chrome says; ours differs by a hundredth where a curve is made of lines, and for an element that is not drawn)
  const char* lines[] = {"s 5,12,85,78 | 2,0,0,2,50,0 | 2,0,0,2,65,45 | 10,40,310,210\n", "g 1,2,23,12 | 4,0,0,4,70,40 | 4,0,0,4,85,85 | 89,93,92,48\n", "r 1,2,10,5 | 4,0,0,4,70,40 | 4,0,0,4,85,85 | 89,93,40,20\n",
                         "c 16,6,8,8 | 4,0,0,4,70,40 | 4,0,0,4,85,85 | 149,109,32,32\n", "m 50,50,20,10 | 1.73,1,-1,1.73,121.08,-45.26 | 1.73,1,-1,1.73,136.08,-0.26 | 162.68,136.34,44.64,37.32\n",
                         "n 1,1,4,4 | 4,0,0,4,180,20 | 4,0,0,4,195,65 | 199,69,16,16\n", "q 1,1,4,4 | 2,0,0,2,65,10 | 4,0,0,4,195,65 | 199,69,16,16\n", "f 5,70,20,10 | 2,0,0,2,50,0 | 2,0,0,2,65,45 | 75,185,40,20\n",
                         "e 0,0,0,0 | 2,0,0,2,50,0 | 2,0,0,2,65,45 | ", "i 80,80,10,10 | 2,0,0,2,50,0 | 2,0,0,2,65,45 | 225,205,20,20"};
  for (const char* line : lines)
    CHECK(got.find(line) != std::string::npos);
  // a drawing that is shown at another size than its own, scrolled away, and the parts of a text
  (void)t.run("const s = document.getElementById('s'); s.style.width = '150px'; s.style.height = '100px'; document.body.style.height = '5000px'; s.insertAdjacentHTML('beforeend', '<text id=t x=10 y=20 font-size=10>ab<tspan id=u>cdef</tspan></text><rect id=w width=10 height=10><animate attributeName=x from=20 to=20 dur=9s /></rect>')");
  t.draw();
  CHECK(t.run("const m = document.getElementById('f').getScreenCTM(); return [m.a, m.d, m.e, m.f].join()") == "1,1,40,45");
  CHECK(t.run("const p = new DOMPoint(80, 55).matrixTransform(document.getElementById('f').getScreenCTM().inverse()); return p.x + ',' + p.y") == "40,10");
  CHECK(t.run("const t = document.getElementById('t').getBBox(), u = document.getElementById('u').getBBox(); return t.x === 10 && u.x > 15 && u.width > 10 && Math.abs(u.x + u.width - t.x - t.width) < 0.01 && t.y < 13 && t.y + t.height > 20") == "true");
  CHECK(t.run("return document.getElementById('w').getBBox().x") == "20");
}

// What runs from right to left starts at its right end and goes on to the left: scroll positions below 0.
static void test_right_to_left_overflow() {
  TestAllocator a;
  using Kind = Page::PointerInput::Kind;
  {   // the page
    TypingPage t(a, "<script>document.documentElement.dir = 'rtl'</script><div id=w style='width:1000px;height:2000px'><p id=far style='margin:0 950px 0 0;width:50px;height:20px'>far</p></div>");
    CHECK(t.picture.left() == -600 && t.picture.width() == 400);
    CHECK(t.run("const d = document.documentElement; return [d.scrollWidth, d.clientWidth, scrollX, document.getElementById('w').getBoundingClientRect().x].join()") == "1000,400,0,-600");
    CHECK(t.run("scrollTo(-300, 5); return scrollX + ' ' + scrollY") == "-300 5");
    CHECK(t.run("scrollTo(100, 0); return scrollX") == "0");
    CHECK(t.run("scrollTo(-9999, 0); return scrollX") == "-600");
    CHECK(t.run("document.documentElement.scrollLeft = -20; return document.documentElement.scrollLeft") == "-20");
    CHECK(t.run("scrollBy({left: -30}); return scrollX") == "-50");
    paint::ScrollOffset to;
    CHECK(t.page.take_scroll_request(&to) && to.x == -50);
    t.page.set_scroll({-600, 0});
    t.draw();
    CHECK(t.run("return document.elementFromPoint(10, 5).id + ' ' + document.getElementById('far').getBoundingClientRect().x") == "far 0");
    t.page.set_scroll({-700, 0});
    CHECK(t.run("return scrollX") == "-600");
    t.page.set_scroll({0, 0});
    (void)t.run("document.getElementById('far').scrollIntoView()");
    t.draw();
    CHECK(t.page.take_scroll_request(&to) && to.x == -600);
    // the pointer over there
    (void)t.run("onmousemove = e => document.title = e.clientX + ' ' + e.pageX");
    t.page.set_scroll({-600, 0});
    t.mouse(Kind::Move, "far", -590, 5);
    CHECK(t.run("return document.title") == "10 -590");
  }
  {   // a page from left to right does not go there
    TypingPage t(a, "<div style='margin-left:-500px;width:1500px;height:20px'></div>");
    CHECK(t.picture.left() == 0 && t.picture.width() == 1000 && t.run("scrollTo(-5, 0); return scrollX") == "0");
  }
  {   // a box
    TypingPage t(a, "<div id=b dir=rtl style='width:100px;height:50px;padding:0 10px;overflow:auto'><div id=c style='width:300px;height:10px'></div></div>"
                    "<div id=l style='width:100px;height:50px;overflow:auto'><div style='margin-left:-50px;width:400px;height:10px'></div></div>"
                    "<div id=s dir=rtl style='width:100px;height:50px;overflow:auto;white-space:nowrap'>\xD7\x90\xD7\x91\xD7\x92 \xD7\x90\xD7\x91\xD7\x92 \xD7\x90\xD7\x91\xD7\x92 \xD7\x90\xD7\x91\xD7\x92 \xD7\x90\xD7\x91\xD7\x92 \xD7\x90\xD7\x91\xD7\x92 \xD7\x90\xD7\x91\xD7\x92</div>");
    CHECK(t.run("return b.scrollLeft + ' ' + b.scrollWidth + ' ' + (c.getBoundingClientRect().right - b.getBoundingClientRect().right)") == "0 320 -10");
    CHECK(t.run("b.scrollLeft = -50; return b.scrollLeft + ' ' + (c.getBoundingClientRect().right - b.getBoundingClientRect().right)") == "-50 40");
    CHECK(t.run("b.scrollLeft = -999; return b.scrollLeft + ' ' + c.getBoundingClientRect().left") == "-200 10");
    CHECK(t.run("b.scrollLeft = 7; return b.scrollLeft") == "0");
    CHECK(t.run("l.scrollLeft = -7; return l.scrollLeft + ' ' + l.scrollWidth") == "0 350");
    CHECK(t.run("s.scrollLeft = -9999; return s.scrollLeft < -10 && s.scrollWidth === 100 - s.scrollLeft") == "true");
    t.draw();
    const paint::ScrollArea* area = nullptr;
    for (const paint::ScrollArea& s : t.picture.scroll_areas)
      if (s.node == serial_of(t.page, "b")) area = &s;
    CHECK(area && area->min_x == -200 && area->max_x == 0 && area->has_bar_x());
    if (area) {
      paint::ScrollArea at = *area;
      at.x = 0;
      CHECK(at.thumb(false, 12).right() == at.track(false, 12).right());   // (its start is at the right)
      at.x = -200;
      CHECK(at.thumb(false, 12).x == at.track(false, 12).x && at.offset_for_thumb(false, 12, at.track(false, 12).x) == -200 && at.offset_for_thumb(false, 12, 9999) == 0);
    }
  }
  CHECK(a.live == 0);
}

// The pointer in text fields: the caret where it is pressed, selecting by moving on, words, lines, Shift.
static void test_caret_by_pointer() {
  TestAllocator a;
  using Kind = Page::PointerInput::Kind;
  using Key = Page::FormKey;
  {
    TypingPage t(a, "<input id=f value='hello brave world' style='width:300px'><input id=g type=password value=secret style='width:300px'><input id=h placeholder=hint style='width:300px'><input id=i disabled value=no>");
    const double wide = std::stod(t.run("const c = document.createElement('canvas').getContext('2d'); c.font = '16px monospace'; return c.measureText('m').width"));
    t.press("f", static_cast<int>(wide * 5 + 2), 8);
    CHECK(t.at("f") == "5-5@5" && t.page.has_focus());
    t.press("f", static_cast<int>(wide * 5 + 8), 8);
    CHECK(t.at("f") == "6-6@6");
    t.press("f", 299, 8);
    CHECK(t.at("f") == "17-17@17");
    t.press("f", static_cast<int>(wide * 8), 8, 2);             // a word
    CHECK(t.at("f") == "6-11@11");
    t.press("f", static_cast<int>(wide * 8), 8, 3);             // all
    CHECK(t.at("f") == "0-17@17");
    t.press("f", static_cast<int>(wide * 3 + 1), 8, 4);         // and round again
    CHECK(t.at("f") == "3-3@3");
    t.press("f", static_cast<int>(wide * 9 + 1), 8, 1, true);   // Shift: on to there
    CHECK(t.at("f") == "3-9@9");
    t.press("f", static_cast<int>(wide * 1 + 1), 8, 1, true);
    CHECK(t.at("f") == "1-3@1");
    (void)t.run("log = ''");
    t.mouse(Kind::Down, "f", static_cast<int>(wide * 8 + 1), 8);   // moving on selects, also past the ends, back over the start
    t.mouse(Kind::Move, "f", static_cast<int>(wide * 10 + 1), 8);
    CHECK(t.at("f") == "8-10@10");
    t.mouse(Kind::Move, "f", -50, 100);
    CHECK(t.at("f") == "0-8@0");
    t.mouse(Kind::Up, "f", -50, 100);
    CHECK(t.run("return log") == "sl ");
    t.mouse(Kind::Move, "f", 200, 8);
    CHECK(t.at("f") == "0-8@0");
    t.mouse(Kind::Down, "f", static_cast<int>(wide * 8), 8, 2);    // by words
    t.mouse(Kind::Move, "f", static_cast<int>(wide * 13), 8);
    CHECK(t.at("f") == "6-17@17");
    t.mouse(Kind::Move, "f", static_cast<int>(wide * 2), 8);
    CHECK(t.at("f") == "0-11@0");
    t.mouse(Kind::Up, "f", 0, 0);
    t.press("g", 12, std::stoi(t.run("return document.getElementById('g').offsetTop")) + 8, 2);
    CHECK(t.at("g") == "0-6@6");                                   // (a password does not show where its words end)
    const int hint = std::stoi(t.run("return document.getElementById('h').offsetTop")) + 8, off = std::stoi(t.run("return document.getElementById('i').offsetTop")) + 8;
    t.press("h", 30, hint);
    CHECK(t.at("h") == "0-0@0" && t.run("return document.activeElement.id") == "h");
    t.mouse(Kind::Down, "i", 5, off);
    CHECK(t.run("return document.activeElement.id") == "h");
    // a listener that prevents mousedown
    (void)t.run("document.getElementById('f').onmousedown = e => e.preventDefault()");
    t.press("f", 20, 8);
    CHECK(t.run("return document.activeElement.id") == "h");
    // words by the keys
    (void)t.run("document.getElementById('f').onmousedown = null");
    t.press("f", 299, 8);
    t.key(Key::Left, 2);
    CHECK(t.at("f") == "12-12@12");
    t.key(Key::Left, 3);
    CHECK(t.at("f") == "6-12@6");
    t.key(Key::Right, 2), t.key(Key::Backspace, 2);
    CHECK(value_of(t.page, "f") == "hello world" && t.at("f") == "6-6@6");
    t.key(Key::Delete, 2);
    CHECK(value_of(t.page, "f") == "hello ");
  }
  {   // characters of several bytes are one step; a paste keeps them
    TypingPage t(a, "<input id=f value='a\xC3\xA9\xE2\x82\xAC z' style='width:300px'>");
    t.press("f", 299, 8);
    t.key(Key::Left), t.key(Key::Left);
    CHECK(t.at("f") == "6-6@6");
    t.key(Key::Backspace);
    CHECK(value_of(t.page, "f") == "a\xC3\xA9 z");
    t.key(Key::Left), t.key(Key::Delete);
    CHECK(value_of(t.page, "f") == "a z");
    t.env.clip = "\xC3\xBC";
    t.key(Key::Character, 2, 'v');
    CHECK(value_of(t.page, "f") == "a\xC3\xBC z");
  }
  {   // a text area: lines that are wrapped and lines that end; up and down by what is seen, keeping to the column
    TypingPage t(a, "<textarea id=f style='width:100px;height:200px;resize:none;overflow:hidden'>aaaa bbbb cccc\nd\n\neeeeeee</textarea>");
    const double wide = 9.6;
    const int line = std::stoi(t.run("return Math.round(parseFloat(getComputedStyle(document.getElementById('f')).lineHeight) || 18)"));
    t.press("f", static_cast<int>(wide * 2 + 1), line / 2);
    CHECK(t.at("f") == "2-2@2");
    t.press("f", 99, line / 2);
    CHECK(t.at("f") == "9-9@9");                                   // (the end of the first line, not the start of the second)
    t.press("f", static_cast<int>(wide * 3 + 1), line / 2);
    t.key(Key::Down);
    CHECK(t.at("f") == "13-13@13");
    t.key(Key::Down);
    CHECK(t.at("f") == "16-16@16");                                // (a short line)
    t.key(Key::Down), t.key(Key::Down);
    CHECK(t.at("f") == "21-21@21");                                // (the column again)
    t.key(Key::Down);
    CHECK(t.at("f") == "25-25@25");
    t.key(Key::Home);
    CHECK(t.at("f") == "18-18@18");
    t.key(Key::Up), t.key(Key::Up), t.key(Key::Up);
    CHECK(t.at("f") == "10-10@10");
    t.key(Key::End, 1);
    CHECK(t.at("f") == "10-14@14");
    t.key(Key::Home, 2);
    CHECK(t.at("f") == "0-0@0");
    t.key(Key::End, 2);
    CHECK(t.at("f") == "25-25@25");
    t.press("f", 2, line + line / 2, 3);
    CHECK(t.at("f") == "0-14@14");
    t.press("f", 50, 199);
    CHECK(t.at("f") == "25-25@25" || t.at("f") == "23-23@23");
  }
  {   // the places a script asks for
    TypingPage t(a, "<input id=f value='h\xC3\xA9llo' style='width:300px'><input id=c type=checkbox><button id=b>press</button>");
    CHECK(t.run("const p = document.caretPositionFromPoint(9.6 * 3 + 1, 8), r = p.getClientRect(); return p.offsetNode.id + p.offset + ' ' + Math.round(r.x) + ' ' + (r.height > 10)") == "f3 29 true");
    CHECK(t.run("const r = document.caretRangeFromPoint(9.6 * 3 + 1, 8); return r.startContainer.nodeName + (r.startContainer.childNodes[r.startOffset] === document.getElementById('f')) + r.collapsed") == "BODYtruetrue");
    CHECK(t.run("const c = document.getElementById('c').getBoundingClientRect(), p = document.caretPositionFromPoint(c.x + 5, c.y + 5); return p.offsetNode.nodeName + (p.offsetNode.childNodes[p.offset].id)") == "BODYc");
    CHECK(t.run("const c = document.getElementById('b').getBoundingClientRect(), p = document.caretPositionFromPoint(c.x + c.width / 2, c.y + c.height / 2); return p.offsetNode.nodeName + p.offsetNode.data") == "#textpress");
  }
  {   // without scripts too; and from right to left
    TypingPage t(a, "<input id=f value='hello' style='width:300px'><input id=r dir=rtl value='\xD7\x90\xD7\x91\xD7\x92' style='width:300px'>", 400, false);
    t.mouse(Kind::Down, "f", 20, 8);
    CHECK(t.at("f") == "2-2@2" && t.page.has_focus());
    const std::string before = t.at("r");
    t.mouse(Kind::Down, "r", 299, 28);
    CHECK(t.at("r") == "0-0@0");
    t.mouse(Kind::Down, "r", 5, 28);
    CHECK(t.at("r") == "6-6@6");
  }
  {   // in a frame: the page around it gives the focus up
    TypingPage t(a, "<input id=f value=one><iframe id=i srcdoc=\"<body style='margin:0'><input id=in value=hello style='font:16px monospace;border:0;padding:0;margin:0'><script>1</script>\" style='border:0;width:300px;height:50px'></iframe>");
    t.draw();
    t.press("f", 2, 8);
    paint::HitResult under;
    const int top = std::stoi(t.run("return document.getElementById('i').offsetTop"));
    CHECK(paint::hit_test(t.picture.list, t.picture.document.get(), 21, top + 8, &under));
    Page::PointerInput in;
    in.kind = Kind::Down;
    in.node = under.node;
    in.x = 21, in.y = top + 8, in.buttons = 1;
    (void)t.page.pointer(in);
    CHECK(t.run("return document.activeElement.id") == "i");
    CHECK(t.run("const n = document.getElementById('i').contentDocument.getElementById('in'); return n.selectionStart + ' ' + n.selectionEnd") == "2 2");
  }
  CHECK(a.live == 0);
}

// Date and time fields are filled in part by part.
static void test_date_parts() {
  TestAllocator a;
  using Key = Page::FormKey;
  {
    TypingPage t(a, "<input id=f type=date style='width:300px'><input id=g>");
    t.key(Key::Tab);
    (void)t.run("log = ''");
    type_text(t.page, "2025");
    CHECK(value_of(t.page, "f") == "2025-mm-dd" && t.run("const f = document.getElementById('f'); return '[' + f.value + ']' + f.validity.badInput + log") == "[]true");
    type_text(t.page, "7");                                        // (no month starts with a 7: on to the day)
    CHECK(value_of(t.page, "f") == "2025-07-dd" && t.at("f") == "8-10@8");
    type_text(t.page, "04");
    CHECK(value_of(t.page, "f") == "2025-07-04" && t.run("return log").find("i c ") != std::string::npos);
    t.key(Key::Left), t.key(Key::Backspace);
    CHECK(value_of(t.page, "f") == "2025-mm-04" && t.run("return document.getElementById('f').value").empty());
    type_text(t.page, "19");                                       // (held to the last month)
    CHECK(value_of(t.page, "f") == "2025-12-04");
    t.key(Key::Home), t.key(Key::Delete), t.key(Key::Right), t.key(Key::Delete), t.key(Key::Right), t.key(Key::Delete);
    CHECK(value_of(t.page, "f").empty() && t.run("return document.getElementById('f').validity.badInput") == "false");
    t.env.clip = " 2024-02-29 ";
    t.key(Key::Character, 2, 'v');
    CHECK(value_of(t.page, "f") == "2024-02-29");
    t.env.clip = "2023-02-29";
    t.key(Key::Character, 2, 'v');
    CHECK(value_of(t.page, "f") == "2024-02-29");
    t.key(Key::Character, 2, 'x');
    CHECK(value_of(t.page, "f").empty() && t.env.clip == "2024-02-29");
    // Tab goes through the parts and on; back to the last one
    t.key(Key::Home), t.key(Key::Tab), t.key(Key::Tab);
    CHECK(t.at("f") == "8-10@8" && t.run("return document.activeElement.id") == "f");
    t.key(Key::Tab);
    CHECK(t.run("return document.activeElement.id") == "g");
    t.key(Key::Tab, 1);
    CHECK(t.at("f") == "8-10@8");
    t.key(Key::Tab, 1), t.key(Key::Tab, 1);
    CHECK(t.at("f") == "0-4@0" && t.run("return document.activeElement.id") == "f");
    t.press("f", 9 * 6, 8);                                        // the pointer chooses a part
    CHECK(t.at("f") == "5-7@5");
    t.key(Key::Down);
    CHECK(value_of(t.page, "f") == "yyyy-12-dd");
    t.key(Key::Up);
    CHECK(value_of(t.page, "f") == "yyyy-01-dd");
  }
  {   // clocks: seconds where the step asks for them, steps of a part
    TypingPage t(a, "<input id=f type=time step=1 value=10:30 style='width:300px'><input id=g type=time step=900 value=10:20 style='width:300px'><input id=h type=datetime-local step=0.5 style='width:300px'><input id=r type=time readonly value=10:20>");
    t.key(Key::Tab), t.key(Key::End);
    type_text(t.page, "05");
    CHECK(value_of(t.page, "f") == "10:30:05" && t.run("return document.getElementById('f').value") == "10:30:05");
    type_text(t.page, "00");
    CHECK(value_of(t.page, "f") == "10:30");
    t.key(Key::Tab), t.key(Key::Right), t.key(Key::Up);
    CHECK(value_of(t.page, "g") == "10:30");
    t.key(Key::Down), t.key(Key::Down), t.key(Key::Down);
    CHECK(value_of(t.page, "g") == "10:45");
    t.key(Key::Tab);
    type_text(t.page, "20251231235958");
    CHECK(value_of(t.page, "h") == "2025-12-31T23:59:58");
    t.key(Key::Tab), t.key(Key::Up);
    CHECK(t.run("return document.activeElement.id") == "r" && value_of(t.page, "r") == "10:20");
  }
  {   // a text that is no value at all does not get in the way
    TypingPage t(a, "<input id=f type=week style='width:300px'><input id=g type=month style='width:300px'>");
    t.key(Key::Tab);
    type_text(t.page, "2025w53");
    CHECK(value_of(t.page, "f") == "2025-W53" && t.run("return '[' + document.getElementById('f').value + ']'") == "[]");   // (that year has 52)
    type_text(t.page, "9");
    CHECK(value_of(t.page, "f") == "2025-W09");
    t.key(Key::Tab), t.key(Key::Up);
    CHECK(value_of(t.page, "g").ends_with("-mm") && value_of(t.page, "g").size() == 7);
  }
  CHECK(a.live == 0);
}

// The panel of a colour field.
static void test_color_panel() {
  TestAllocator a;
  using Key = Page::FormKey;
  using Kind = Page::PointerInput::Kind;
  {
    TypingPage t(a, "<input id=f type=color value=#102030><input id=g>");
    const uint64_t closed = t.picture.list.count();
    const auto open = [&] {
      t.draw();
      return t.picture.list.count() > closed + 80;
    };
    (void)t.run("log = ''");
    t.key(Key::Tab), t.key(Key::Character, 0, ' ');
    CHECK(open() && value_of(t.page, "f") == "#102030");
    t.key(Key::Tab), t.key(Key::Right), t.key(Key::PageUp);        // the bars
    CHECK(value_of(t.page, "f") == "#212030");
    t.key(Key::Tab), t.key(Key::End), t.key(Key::Tab), t.key(Key::Home);
    CHECK(value_of(t.page, "f") == "#21ff00");
    CHECK(t.run("return log.includes('c ')") == "false");          // (change comes at the end)
    t.key(Key::Character, 0, '#');
    type_text(t.page, "12aB");
    CHECK(value_of(t.page, "f") == "#21ff00");
    type_text(t.page, "cD");
    CHECK(value_of(t.page, "f") == "#12abcd");
    t.key(Key::Enter);
    CHECK(!open() && t.run("return log.split('c ').length - 1") == "1");
    t.key(Key::F4), t.key(Key::Home), t.key(Key::Right), t.key(Key::Down);
    CHECK(open() && value_of(t.page, "f") != "#12abcd");
    t.key(Key::Escape);
    CHECK(!open() && value_of(t.page, "f") == "#12abcd" && t.page.has_focus());
    // the pointer: a press on the field, a swatch, along a bar, Done
    t.press("f", 5, 5);
    CHECK(open());
    browser::ColorPanel twin(a);
    twin.open(t.page.document().element_by_id("f"));
    paint::IRect panel;
    for (uint64_t i = 0; i < t.picture.list.count(); ++i)
      if (t.picture.list.op(i).kind == paint::OpKind::Hit && t.picture.list.op(i).rect.width == 236) panel = t.picture.list.op(i).rect;
    CHECK(panel.width == 236);
    const int row = (panel.height - 4 * 22 - 32) / 4, bars = panel.bottom() - 16 - 4 * row;
    t.press("f", panel.x + 8 + 5, panel.y + 8 + 2 * 22 + 5);
    CHECK(value_of(t.page, "f") == "#ff0000" && open());
    t.mouse(Kind::Down, "f", panel.x + 8 + 18, bars + row + row / 2);
    CHECK(value_of(t.page, "f") == "#ff0000");
    t.mouse(Kind::Move, "f", panel.right() + 50, bars);
    CHECK(value_of(t.page, "f") == "#ffff00");
    t.mouse(Kind::Up, "f", panel.x + 12, panel.y + 12);            // (let go over a swatch: that is not chosen)
    t.page.click(serial_of(t.page, "f"), panel.x + 12, panel.y + 12);
    CHECK(value_of(t.page, "f") == "#ffff00" && open());
    t.press("f", panel.right() - 20, panel.bottom() - 14);
    CHECK(!open());
    // beside it: it closes
    t.press("f", 5, 5);
    CHECK(open());
    t.press("g", 390, std::stoi(t.run("return document.getElementById('g').offsetTop")) + 5);
    CHECK(!open());
  }
  {   // the colours of a <datalist>; showPicker; a disabled one
    TypingPage t(a, "<input id=f type=color list=l value=#ffffff><datalist id=l><option value=#010203><option value=nonsense><option value=#040506></datalist><input id=g type=color disabled>");
    (void)t.run("try { document.getElementById('f').showPicker() } catch (e) {}");
    if (t.run("return document.activeElement.id") != "f") t.press("f", 5, 5);
    t.key(Key::Home);
    CHECK(value_of(t.page, "f") == "#010203");
    t.key(Key::End);
    CHECK(value_of(t.page, "f") == "#040506");
    t.key(Key::Enter);
    t.press("g", 5, 40);
    CHECK(value_of(t.page, "g") == "#000000");
  }
  CHECK(a.live == 0);
}

static void test_lazy_frames_with(TestAllocator& a) {
  MediaEnvironment media;
  media.width = 400;
  media.height = 300;
  font::FontSet fonts(a);
  fonts.add_bundled_fonts();
  struct Case {
    Case(TestAllocator& a, const MediaEnvironment& media, font::FontSet& fonts, const std::string& body, bool scripts = true, bool geometry = true)
        : env(a), page(a, env, "http://example.com/", media, scripts), picture(a), fonts(fonts) {
      for (const char* name : {"one", "two", "three", "inner"}) env.files[std::string("http://example.com/") + name] = std::string("<!doctype html><title>") + name + "</title><p>" + name + "<script>1</script>";
      env.files["http://example.com/holder"] = "<!doctype html><body style='margin:0'><div style='height:2000px'></div><iframe src=inner loading=lazy></iframe><script>1</script>";
      if (geometry) page.set_layout_fonts(&fonts);
      page.load(("<!doctype html><style>body{margin:0} iframe{border:0;display:block;width:100px;height:60px}</style>" + std::string(kRunner) + "<script>var told = []; function on(e) { told.push(e.target.id || 'window') } addEventListener('load', on)</script>" + body).c_str());
      page.load_frames_all();
    }
    // Draws until there is nothing left to do.
    bool draw() {
      for (int i = 0; i < 12; ++i) {
        if (!page.render_picture(&picture, fonts)) return false;
        if (!page.changed()) return true;
      }
      return false;
    }
    size_t asked(const char* name) const { return static_cast<size_t>(std::count(env.fetched.begin(), env.fetched.end(), std::string("http://example.com/") + name)); }
    std::string run(const char* code) { return PageTalk{page}.run(code); }
    FakeEnvironment env;
    Page page;
    PagePicture picture;
    font::FontSet& fonts;
  };
  const std::string below = "<div style='height:3000px'></div>";
  {
    Case c(a, media, fonts, "<iframe id=n src=one loading=lazy onload='on(event)'></iframe>" + below + "<iframe id=f src=two loading=LAZY onload='on(event)'></iframe><iframe id=e src=three onload='on(event)'></iframe>");
    CHECK(c.asked("one") == 0 && c.asked("two") == 0 && c.asked("three") == 1);   // (nothing is laid out yet: nobody knows what is near)
    CHECK(c.run("console.log(told.join(), f.contentDocument.URL, f.loading, f.src)") == "window,e about:blank lazy http://example.com/two\n");   // (`load` of the window did not wait)
    CHECK(c.page.render_picture(&c.picture, fonts) && c.page.lazy_due() && c.page.changed());
    CHECK(c.draw() && c.asked("one") == 1 && c.asked("two") == 0 && !c.page.lazy_due());
    CHECK(c.run("console.log(told.join(), n.contentDocument.title)") == "window,e,n one\n");
    CHECK(c.draw());
    c.page.set_scroll({0, 1300});   // (its top is 1460 below the window's)
    CHECK(!c.page.changed() && c.draw() && c.asked("two") == 0);
    c.page.set_scroll({0, 1600});
    CHECK(c.page.changed() && c.draw() && c.asked("two") == 1);
    CHECK(c.run("console.log(told.join(), f.contentDocument.title)") == "window,e,n,f two\n");
    c.page.set_scroll({0, 0});
    CHECK(c.draw());
    c.page.set_scroll({0, 2500});
    CHECK(c.draw() && c.asked("one") == 1 && c.asked("two") == 1);   // (once)
    // another address, far away again: what was there stays until it is near
    c.page.set_scroll({0, 0});
    CHECK(c.run("f.src = 'three'; console.log(f.contentDocument.title)") == "two\n" && c.draw() && c.asked("three") == 1);
    c.page.set_scroll({0, 2500});
    CHECK(c.draw() && c.asked("three") == 2 && c.run("console.log(f.contentDocument.title)") == "three\n");
  }
  {   // no longer lazy, pointed somewhere by a script, and the address it has by then
    Case c(a, media, fonts, below + "<iframe id=x src=one loading=lazy></iframe><iframe id=y src=two loading=lazy></iframe><iframe id=z src=one loading=lazy></iframe>");
    CHECK(c.draw() && c.asked("one") == 0 && c.asked("two") == 0);
    (void)c.run("x.loading = 'eager'");
    CHECK(c.draw() && c.asked("one") == 1 && c.asked("two") == 0);
    (void)c.run("y.contentWindow.location.href = 'http://example.com/three'");
    CHECK(c.draw() && c.asked("three") == 1 && c.asked("two") == 0);
    (void)c.run("z.src = 'two'");
    CHECK(c.draw() && c.asked("two") == 0);
    (void)c.run("z.removeAttribute('loading')");
    CHECK(c.draw() && c.asked("two") == 1 && c.asked("one") == 1);
  }
  {   // in boxes that clip: one that scrolls has a margin too, one that does not has none; without a box it is nowhere; srcdoc waits as well
    Case c(a, media, fonts, "<div id=s style='height:100px;overflow:auto'>" + below + "<iframe src=one loading=lazy></iframe></div><div id=h style='height:50px;overflow:hidden;position:relative'>"
                            "<iframe src=two loading=lazy style='position:absolute;left:-150px;height:40px'></iframe></div><iframe id=d src=three loading=lazy style='display:none'></iframe>" + below +
                            "<iframe id=q loading=lazy srcdoc='<title>q</title>'></iframe>");
    CHECK(c.draw() && c.asked("one") == 0 && c.asked("two") == 0 && c.asked("three") == 0);
    CHECK(c.run("console.log(q.contentDocument.title === '')") == "true\n");
    (void)c.run("s.scrollTop = 2500");
    CHECK(c.draw() && c.asked("one") == 1);
    (void)c.run("h.style.overflow = 'visible'");
    CHECK(c.draw() && c.asked("two") == 1);
    (void)c.run("d.style.display = ''");
    CHECK(c.draw() && c.asked("three") == 1);
    c.page.set_scroll({0, 3000});
    CHECK(c.draw() && c.run("console.log(q.contentDocument.title)") == "q\n");
  }
  {   // in a frame: near the window is near the window of the whole page
    Case c(a, media, fonts, "<iframe id=o src=holder style='height:2100px'></iframe><iframe id=p src=holder></iframe>");
    CHECK(c.draw() && c.asked("inner") == 0);
    c.page.set_scroll({0, 900});
    CHECK(c.draw() && c.asked("inner") == 1);
    c.page.scroll_area_to(serial_with_id(c.page, "p"), 0, 1900);
    CHECK(c.draw() && c.asked("inner") == 2);
  }
  {   // a wide page: sideways counts the same
    Case c(a, media, fonts, "<iframe src=one loading=lazy style='position:absolute;left:3000px;top:0'></iframe>");
    CHECK(c.draw() && c.asked("one") == 0);
    c.page.set_scroll({1500, 0});
    CHECK(c.draw() && c.asked("one") == 1);
  }
  {   // without scripts, and where pages are not laid out, they load at once
    Case c(a, media, fonts, below + "<iframe src=one loading=lazy></iframe>", false);
    CHECK(c.draw() && c.asked("one") == 1);
    Case t(a, media, fonts, below + "<iframe src=one loading=lazy></iframe>", true, false);
    CHECK(t.asked("one") == 1);
  }
}

static void test_lazy_pictures_with(TestAllocator& a) {
  MediaEnvironment media;
  media.width = 400;
  media.height = 300;
  font::FontSet fonts(a);
  fonts.add_bundled_fonts();
  struct Case {
    Case(TestAllocator& a, const MediaEnvironment& media, font::FontSet& fonts, const std::string& body, bool scripts = true, bool geometry = true)
        : env(a), page(a, env, "http://example.com/", media, scripts), picture(a), fonts(fonts) {
      env.blobs["http://example.com/one"] = make_picture(a, 40, 20, 0xFFFF0000u);
      env.blobs["http://example.com/two"] = make_picture(a, 60, 30, 0xFF00FF00u);
      env.blobs["http://example.com/three"] = make_picture(a, 10, 10, 0xFF0000FFu);
      env.blobs["http://example.com/bad"] = "this is no picture";
      env.files["http://example.com/holder"] = "<!doctype html><body style='margin:0'><div style='height:2000px'></div><img src=one loading=lazy><script>1</script>";
      if (geometry) page.set_layout_fonts(&fonts);
      page.load(("<!doctype html><style>body{margin:0} img{display:block} iframe{border:0;display:block;width:100px;height:60px}</style>" + std::string(kRunner) +
                 "<script>var told = []; function on(e) { told.push((e.target.id || 'window') + ':' + e.type) } addEventListener('load', on); document.addEventListener('load', on, true); document.addEventListener('error', on, true)</script>" + body).c_str());
    }
    bool draw() {
      for (int i = 0; i < 12; ++i) {
        if (!page.render_picture(&picture, fonts)) return false;
        if (!page.changed()) return true;
      }
      return false;
    }
    bool to(int32_t x, int32_t y) {
      page.set_scroll({x, y});
      return draw();
    }
    size_t asked(const char* name) const { return static_cast<size_t>(std::count(env.fetched.begin(), env.fetched.end(), std::string("http://example.com/") + name)); }
    std::string run(const char* code) { return PageTalk{page}.run(code); }
    FakeEnvironment env;
    Page page;
    PagePicture picture;
    font::FontSet& fonts;
  };
  const std::string below = "<div style='height:3000px'></div>";
  {
    Case c(a, media, fonts, "<img id=n src=one loading=lazy>" + below + "<img id=f src=two loading=LAZY alt='far away'><img id=e src=three><p id=p>x</p>");
    CHECK(c.page.render_picture(&c.picture, fonts) && c.asked("one") == 0 && c.asked("two") == 0 && c.asked("three") == 1 && c.page.lazy_due() && c.page.changed());
    CHECK(c.draw() && c.asked("one") == 1 && c.asked("two") == 0 && !c.page.lazy_due());
    CHECK(c.run("console.log(told.join(), n.complete, n.naturalWidth, n.offsetHeight)") == "window:load,e:load,n:load true 40 20\n");
    CHECK(c.run("console.log(f.complete, f.naturalWidth, f.offsetWidth, f.offsetHeight, f.currentSrc, f.loading)") == "false 0 0 0 http://example.com/two lazy\n");   // (no alternative text)
    (void)c.run("window.was = p.getBoundingClientRect().top; f.decode().then(function () { told.push('decoded') })");
    CHECK(c.to(0, 1400) && c.asked("two") == 0);   // (its top is 1320 below the window's bottom)
    c.page.set_scroll({0, 1500});
    CHECK(c.page.changed() && c.draw() && c.asked("two") == 1);
    CHECK(c.run("console.log(told.slice(3).join(), f.complete, f.naturalWidth, p.getBoundingClientRect().top + scrollY - was)") == "f:load,decoded true 60 30\n");
    CHECK(c.to(0, 0) && c.to(0, 2700) && c.asked("one") == 1 && c.asked("two") == 1);
    CHECK(WindowPixels(a, c.picture, fonts, &c.page.object_painter(), 400, 300, 2900).at(5, 125) == 0x00FF00);
    // another address far away: the old picture stays; the one it had before costs nothing, nor does one that another element shows
    CHECK(c.to(0, 0));
    CHECK(c.run("f.src = 'bad'; console.log(1)") == "1\n" && c.draw() && c.asked("bad") == 0);
    CHECK(c.run("console.log(f.complete, f.naturalWidth, f.currentSrc)") == "false 60 http://example.com/two\n");
    (void)c.run("f.src = 'two'");
    CHECK(c.draw() && c.run("console.log(f.complete)") == "true\n");
    (void)c.run("told = []; f.src = 'one'");
    CHECK(c.draw() && c.asked("one") == 1 && c.run("console.log(told.join(), f.naturalWidth)") == "f:load 40\n");
    CHECK(c.run("e.src = 'one'; console.log(e.complete); e.src = 'three'; console.log(e.complete)") == "false\ntrue\n");   // (the old picture is not the one that is asked about)
    // one that cannot be had says so once, when it is near
    (void)c.run("told = []; f.src = 'bad'; window.why = ''; f.decode().catch(function (e) { why = e.name })");
    CHECK(c.draw() && c.run("console.log(told.join())") == "\n");
    CHECK(c.to(0, 2700) && c.draw() && c.asked("bad") == 1 && c.run("console.log(told.join(), f.complete, f.naturalWidth, why)") == "f:error true 0 EncodingError\n");
  }
  {   // no longer lazy; not displayed; not in the document; without an address; the address is the one the page had when it was given
    Case c(a, media, fonts, below + "<img id=x src=one loading=lazy><img id=y src=two loading=lazy><div id=h style='display:none'><img id=d src=three loading=lazy></div><img id=z loading=lazy>");
    CHECK(c.draw() && c.asked("one") == 0);
    (void)c.run("x.loading = 'eager'");
    CHECK(c.draw() && c.asked("one") == 1 && c.asked("two") == 0);
    (void)c.run("y.removeAttribute('loading')");
    CHECK(c.draw() && c.asked("two") == 1);
    CHECK(c.to(0, 2800) && c.asked("three") == 0 && c.run("console.log(z.complete, d.complete)") == "true false\n");
    (void)c.run("h.style.display = ''");
    CHECK(c.draw() && c.asked("three") == 1);
    CHECK(c.to(0, 0));
    c.env.blobs["http://example.com/late"] = c.env.blobs["http://example.com/one"];
    (void)c.run("window.i = new Image(); i.id = 'i'; i.loading = 'lazy'; i.onload = on; i.src = 'late'");
    CHECK(c.draw() && c.draw() && c.asked("late") == 0);
    (void)c.run("document.body.appendChild(i); var b = document.createElement('base'); b.href = 'http://elsewhere.example/'; document.head.appendChild(b)");
    CHECK(c.draw() && c.asked("late") == 0 && c.to(0, 2800) && c.asked("late") == 1 && c.run("console.log(i.naturalWidth)") == "40\n");
  }
  {   // srcset and <picture>; in a box that scrolls, in one that cuts off, sideways
    Case c(a, media, fonts, "<div id=s style='height:100px;overflow:auto'>" + below + "<picture><source srcset='one 300w, two 900w'><img id=q src=three loading=lazy></picture></div>"
                            "<div id=h style='height:50px;overflow:hidden;position:relative'><img src=three loading=lazy style='position:absolute;left:-150px'></div>"
                            "<img id=w srcset='one 1x' loading=lazy style='position:absolute;left:3000px;top:0'>");
    CHECK(c.draw() && c.asked("one") == 0 && c.asked("two") == 0 && c.asked("three") == 0);
    (void)c.run("s.scrollTop = 2500");
    CHECK(c.draw() && c.asked("one") + c.asked("two") == 1 && c.run("console.log(q.currentSrc !== '', q.complete)") == "true true\n");
    (void)c.run("h.style.overflow = 'visible'");
    CHECK(c.draw() && c.asked("three") == 1);
    CHECK(c.to(1600, 0) && c.asked("one") == 1 && c.run("console.log(w.naturalWidth)") == "40\n");
  }
  {   // in a frame
    Case c(a, media, fonts, "<iframe src=holder style='height:2100px'></iframe>");
    CHECK(c.draw() && c.asked("one") == 0);
    CHECK(c.to(0, 900) && c.asked("one") == 1);
  }
  {   // the space of a picture with both attributes is kept from the start
    Case c(a, media, fonts, "<style>img{max-width:100%;height:auto}</style>" + below + "<img id=i src=one loading=lazy width=800 height=400><p id=p>x</p>");
    CHECK(c.draw() && c.asked("one") == 0 && c.run("console.log(i.offsetWidth, i.offsetHeight)") == "400 200\n");
    CHECK(c.to(0, 2800) && c.asked("one") == 1 && c.run("console.log(i.offsetWidth, i.offsetHeight)") == "400 200\n");
  }
  {   // many of them: more than a page may load at once
    std::string many;
    for (int i = 0; i < 200; ++i) many += "<img src='m" + std::to_string(i) + "' loading=lazy height=100 width=100>";
    Case c(a, media, fonts, many);
    for (int i = 0; i < 200; ++i) c.env.blobs["http://example.com/m" + std::to_string(i)] = make_picture(a, 8, 8, 0xFF000000u + static_cast<uint32_t>(i));
    CHECK(c.draw());
    CHECK(c.env.fetched.size() == 16);   // (those whose top is up to 1550)
    for (int32_t y = 0; y <= 19700; y += 700) CHECK(c.to(0, y));
    CHECK(c.env.fetched.size() == 200 && c.run("console.log(Array.from(document.images).every(function (i) { return i.complete && i.naturalWidth === 8 }))") == "true\n");
  }
  {   // a long page of big photos, more than kMaxTotalImagePixels together: all load, those far from the window give their pixels back, and are decoded again
    // when they come near
    std::string photos;
    const auto color = [](int i) { return 0x000080u | (static_cast<uint32_t>(i * 19 + 7) << 16); };
    for (int i = 0; i < 12; ++i) photos += "<img id=p" + std::to_string(i) + " src='p" + std::to_string(i) + "' width=300 height=300><div style='height:1600px'></div>";
    Case c(a, media, fonts, photos);
    for (int i = 0; i < 12; ++i) c.env.blobs["http://example.com/p" + std::to_string(i)] = make_picture(a, 1600, 1600, 0xFF000000u | color(i));
    static_assert(uint64_t{12} * 1600 * 1600 > PageObjects::kMaxTotalImagePixels && uint64_t{2} * 1600 * 1600 < PageObjects::kMaxTotalImagePixels / 2);
    CHECK(c.draw() && c.env.fetched.size() == 12);
    CHECK(c.run("console.log(Array.from(document.images).every(function (i) { return i.complete && i.naturalWidth === 1600 && i.naturalHeight === 1600 }), told.filter(function (t) { "
                "return t.indexOf(':error') > 0 }).length, told.indexOf('p11:load') > 0, p11.offsetTop)") == "true 0 true 20900\n");
    CHECK(c.page.objects().image_pixels_held() <= PageObjects::kMaxTotalImagePixels);
    CHECK(WindowPixels(a, c.picture, fonts, &c.page.object_painter(), 400, 300, 0).at(150, 150) == color(0));
    CHECK(c.page.objects().encoded_bytes_held() > 0 && c.page.objects().encoded_bytes_held() <= PageObjects::kMaxEncodedBytes);
    // (they come back from the encoded copies kept: nothing is fetched again)
    CHECK(c.to(0, 20900) && c.asked("p11") == 1 && c.page.objects().image_pixels_held() <= PageObjects::kMaxTotalImagePixels);
    CHECK(WindowPixels(a, c.picture, fonts, &c.page.object_painter(), 400, 300, 20900).at(150, 150) == color(11));
    CHECK(c.to(0, 0) && c.asked("p0") == 1 && c.asked("p5") == 1);   // (the first given back to make room is decoded again; one in between was not wanted)
    CHECK(WindowPixels(a, c.picture, fonts, &c.page.object_painter(), 400, 300, 0).at(150, 150) == color(0));
    CHECK(c.run("console.log(p0.naturalWidth, p11.naturalWidth, p11.complete, document.body.scrollHeight)") == "1600 1600 true 22800\n");   // (the page did not move)
    // a script that draws a picture whose pixels were given back (p1 made room for p0) draws nothing; it is decoded again by the next sync
    (void)c.run("window.cv = document.createElement('canvas'); cv.width = cv.height = 4; window.cx = cv.getContext('2d')");
    CHECK(c.run("cx.drawImage(p1, 0, 0); console.log(Array.from(cx.getImageData(0, 0, 1, 1).data).join())") == "0,0,0,0\n");
    CHECK(c.draw() && c.asked("p1") == 1 && c.run("cx.drawImage(p1, 0, 0); console.log(Array.from(cx.getImageData(0, 0, 1, 1).data).join())") == "26,0,128,255\n");
  }
  {   // ... also one whose blob: address was revoked meanwhile (it cannot be fetched again)
    std::string photos = "<img id=bl width=300 height=300>";
    for (int i = 0; i < 12; ++i) photos += "<img id=p" + std::to_string(i) + " src='p" + std::to_string(i) + "' width=300 height=300><div style='height:1600px'></div>";
    photos += "<script>function bmp(w, h, r, g, b) { const row = (w * 3 + 3) & ~3, size = 54 + row * h, u = new Uint8Array(size), d = new DataView(u.buffer); u[0] = 66; u[1] = 77;"
              "d.setUint32(2, size, true); d.setUint32(10, 54, true); d.setUint32(14, 40, true); d.setInt32(18, w, true); d.setInt32(22, h, true); d.setUint16(26, 1, true); d.setUint16(28, 24, true);"
              "for (let y = 0; y < h; y++) for (let x = 0; x < w; x++) { const o = 54 + y * row + x * 3; u[o] = b; u[o + 1] = g; u[o + 2] = r } return u }"
              "bl.src = URL.createObjectURL(new Blob([bmp(64, 64, 0, 200, 0)], {type: 'image/bmp'}))</script>";
    Case c(a, media, fonts, photos);
    for (int i = 0; i < 12; ++i) c.env.blobs["http://example.com/p" + std::to_string(i)] = make_picture(a, 1600, 1600, 0xFF000080u);
    CHECK(c.draw() && c.run("console.log(bl.complete, bl.naturalWidth); URL.revokeObjectURL(bl.src)") == "true 64\n");
    CHECK(c.to(0, 20900) && c.to(0, 0));
    CHECK(WindowPixels(a, c.picture, fonts, &c.page.object_painter(), 400, 300, 0).at(150, 150) == 0x00C800);
  }
  {   // when the copies do not all fit (kMaxEncodedBytes), the oldest go: a picture without one is fetched again when it comes near
    std::string photos;
    for (int i = 0; i < 12; ++i) photos += "<img id=p" + std::to_string(i) + " src='p" + std::to_string(i) + "' width=300 height=300><div style='height:1600px'></div>";
    Case c(a, media, fonts, photos);
    for (int i = 0; i < 12; ++i) c.env.blobs["http://example.com/p" + std::to_string(i)] = make_picture(a, 1600, 1600, 0xFF000080u | (static_cast<uint32_t>(i * 19 + 7) << 16), media::ImageFormat::Bmp);
    static_assert(uint64_t{12} * 1600 * 1600 * 3 > PageObjects::kMaxEncodedBytes);
    CHECK(c.draw() && c.env.fetched.size() == 12 && c.page.objects().encoded_bytes_held() <= PageObjects::kMaxEncodedBytes);
    CHECK(c.to(0, 20900) && c.to(0, 0) && c.asked("p0") == 2);
    CHECK(WindowPixels(a, c.picture, fonts, &c.page.object_painter(), 400, 300, 0).at(150, 150) == (0x000080u | 7u << 16));
    CHECK(c.page.objects().encoded_bytes_held() <= PageObjects::kMaxEncodedBytes);
  }
  {   // without scripts, and where pages are not laid out, they load at once
    Case c(a, media, fonts, below + "<img src=one loading=lazy>", false);
    CHECK(c.draw() && c.asked("one") == 1);
    Case t(a, media, fonts, below + "<img src=one loading=lazy>", true, false);
    HtmlDocument text(a);
    CHECK(t.page.render(&text) && t.asked("one") == 1);
  }
}

static void test_sideways_and_lazy() {
  TestAllocator a;
  test_sideways_with(a);
  CHECK(a.live == 0);
  test_lazy_frames_with(a);
  CHECK(a.live == 0);
  test_lazy_pictures_with(a);
  CHECK(a.live == 0);
}

// Pages with many frames, and with frames in frames.
static void test_many_frames_with(TestAllocator& a) {
  MediaEnvironment media;
  media.width = 400;
  media.height = 300;
  font::FontSet fonts(a);
  fonts.add_bundled_fonts();
  PagePicture picture(a);
  const auto settle = [&](Page& page) {
    for (int i = 0; i < 40; ++i) {
      if (!page.render_picture(&picture, fonts)) return false;
      if (!page.changed()) return true;
    }
    return false;
  };
  {   // 300 of them, side by side: more than a byte can tell apart
    FakeEnvironment env(a);
    Page page(a, env, "http://example.com/", media, true);
    page.set_layout_fonts(&fonts);
    PageTalk talk{page};
    page.load((std::string("<!doctype html><style>body{margin:0;line-height:0} iframe{border:0;width:10px;height:10px;vertical-align:top}</style>") + kRunner +
               "<div id=all></div><script>var h = ''; for (var i = 0; i < 300; i++) h += '<iframe srcdoc=\"<body style=\\'margin:0;background:rgb(' + (i & 255) + ',' + (i >> 8) + ',77)\\'><a href=' + i + ' style=\\'display:block;height:10px\\'></a>\"></iframe>';"
               " all.innerHTML = h</script>").c_str());
    CHECK(settle(page) && picture.frames.count() == 300);
    const WindowPixels shown(a, picture, fonts, &page.object_painter(), 400, 300, 0);
    uint32_t wrong = 0;
    for (int32_t i = 0; i < 300; ++i) {
      const int32_t x = i % 40 * 10 + 5, y = i / 40 * 10 + 5;
      paint::HitResult r;
      const bool hit = picture.hit(x, y, {}, &r) && r.link != 0;
      StringView href;
      char number[8];
      snprintf(number, sizeof(number), "%d", i);
      wrong += shown.at(x, y) != static_cast<uint32_t>((i & 255) << 16 | (i >> 8) << 8 | 77) || !hit || !dom::get_attribute(picture.node(r.link), "href", &href) || !href.equals(number);
    }
    CHECK(wrong == 0);
    // a click reaches the last one's page
    (void)talk.run("all.lastChild.contentWindow.onclick = function (e) { console.log('last', e.clientX, e.clientY); e.preventDefault() }");
    CHECK(settle(page));
    paint::HitResult last;
    CHECK(picture.hit(195, 75, {}, &last) && dom::frame_tag_of(last.node) >= 300);
    page.click(last.node, 195, 75);
    CHECK(talk.said() == "last 5 5\n");
    // they go and others come, over and over: the numbers do not run out
    for (int round = 0; round < 20; ++round) {
      (void)talk.run("all.innerHTML = ''");
      CHECK(settle(page) && picture.frames.count() == 0);
      (void)talk.run("all.innerHTML = h");
      CHECK(settle(page) && picture.frames.count() == 300);
      if (g_failed) break;
    }
    CHECK(picture.hit(195, 75, {}, &last) && dom::frame_tag_of(last.node) != 0);
  }
  {   // no more than a window can have
    FakeEnvironment env(a);
    Page page(a, env, "http://example.com/", media, false);
    page.set_layout_fonts(&fonts);
    std::string html = "<!doctype html><style>iframe{border:0;width:1px;height:1px}</style>";
    for (int i = 0; i < 1010; ++i) html += "<iframe></iframe>";
    page.load(html.c_str());
    CHECK(settle(page) && picture.frames.count() == 1000);
  }
  {   // one in the other, ten deep: the innermost is drawn and takes a click
    FakeEnvironment env(a);
    for (int i = 1; i <= 10; ++i) {
      const std::string own = "http://example.com/" + std::to_string(i), next = std::to_string(i + 1);
      env.files[own.c_str()] = i < 10 ? "<!doctype html><body style='margin:2px'><iframe style='border:0;display:block;width:90%;height:200px' src=/" + next + "></iframe><script>1</script>"
                                      : std::string("<!doctype html><body style='margin:0;background:#0000ff'><p id=deep style='margin:0;height:50px' onclick='top.console.log(\"deep\", event.clientX, event.clientY)'></p><script>1</script>");
    }
    Page page(a, env, "http://example.com/", media, true);
    page.set_layout_fonts(&fonts);
    PageTalk talk{page};
    page.load("<!doctype html><body style='margin:0'><iframe style='border:0;width:400px;height:300px' src=/1></iframe><script>1</script>");
    CHECK(settle(page) && picture.frames.count() == 10);
    CHECK(WindowPixels(a, picture, fonts, &page.object_painter(), 400, 300, 0).at(30, 30) == 0x0000FF);
    paint::HitResult r;
    CHECK(picture.hit(30, 30, {}, &r) && picture.inside(r.node, serial_with_id(page, "none")) == false);
    page.click(r.node, 30, 30);
    CHECK(talk.said() == "deep 12 12\n");
  }
  {   // a page in itself, directly and by way of another one, stays empty there; with another query it is another page, down to where nesting ends
    FakeEnvironment env(a);
    env.files["http://example.com/self"] = "<!doctype html><iframe id=f src='/self#part'></iframe><iframe src=/other></iframe><script>1</script>";
    env.files["http://example.com/other"] = "<!doctype html><iframe src=/self></iframe>";
    Page page(a, env, "http://example.com/self", media, true);
    page.set_layout_fonts(&fonts);
    page.load(env.files["http://example.com/self"].c_str());
    CHECK(settle(page) && picture.frames.count() == 3);   // (two empty ones, and the other page)
    uint32_t empty = 0;
    for (const PagePicture::Frame& f : picture.frames) empty += f.address.view().equals("about:blank");
    CHECK(empty == 2);
  }
  {
    FakeEnvironment env(a);
    Page page(a, env, "http://example.com/", media, true);
    page.set_layout_fonts(&fonts);
    page.load("<!doctype html><script>function nest(w) { var f = w.document.createElement('iframe'); f.srcdoc = '<body><script>parent.parent && top.again(window)<\\/script>'; w.document.body.appendChild(f); } function again(w) { nest(w) }</script><body><script>nest(window)</script>");
    CHECK(settle(page));
    page.run_due_timers(2e12);
    CHECK(settle(page) && picture.frames.count() == 16);
  }
}
static void test_many_frames() {
  TestAllocator a;
  test_many_frames_with(a);
  CHECK(a.live == 0);
}

static void test_control_looks() {
  TestAllocator a;
  test_control_looks_with(a);
  CHECK(a.live == 0);
}

// Scripts that measure while the page is still being read: sizes of what is there so far, as it is styled by then.
// Where the text of a range is: pieces of lines, kerned and transformed text, white space, elements in it; the place in the text under a point; and what is at a
// point of a page that was not drawn yet.
static void test_ranges_and_points() {
  TestAllocator a;
  {
    MediaEnvironment media;
    media.width = 300;
    media.height = 400;
    font::FontSet fonts(a);
    fonts.add_bundled_fonts();
    FakeEnvironment env(a);
    Page page(a, env, "http://example.com/", media, true);
    page.set_layout_fonts(&fonts);
    page.load("<!doctype html><style>body{margin:0;font:20px/30px sans-serif} p{margin:0} #w{width:60px} #t{position:absolute;left:100px;top:100px;transform:translate(20px,10px)} #up{text-transform:uppercase}</style>"
              "<p id=a>  one \n  two <b id=b>three</b> four</p><p id=w>word word word</p><p id=t>moved</p><pre id=pre style='margin:0'>a\tb\nc</pre><p id=up>shout</p><p id=none style='display:none'>x</p><p dir=rtl id=r>&#1488;&#1489;&#1490;</p>"
              "<script>const $ = id => document.getElementById(id), T = id => $(id).firstChild, R = (a, b, c, d) => { const r = document.createRange(); r.setStart(a, b); r.setEnd(c, d); return r };"
              "const say = (...v) => console.log(v.join(' ')), near = (a, b) => Math.abs(a - b) < 0.6, box = r => [r.x, r.y, r.width, r.height].map(v => Math.round(v)).join();"
              "const whole = document.createRange(); whole.selectNodeContents($('a')); const A = whole.getBoundingClientRect(), B = $('b').getBoundingClientRect();"
              "say(near(B.x, R(T('a'), 0, T('a'), 13).getBoundingClientRect().right), near(R(T('b'), 0, T('b'), 5).getBoundingClientRect().width, B.width), whole.getClientRects().length, A instanceof DOMRect, near(A.x, 0));"
              // characters: each begins where the one before ends; a place has no width
              "const t = T('a'), x = i => R(t, i, t, i).getBoundingClientRect(); say(x(2).width, x(2).x, x(0).x, x(3).x > x(2).x, near(R(t, 2, t, 5).getBoundingClientRect().width, x(5).x), near(x(7).x, x(8).x), x(2).height > 10);"
              // three lines; the second word of them
              "const w = R(T('w'), 0, T('w'), 14).getClientRects(); say(w.length, w[0].y + 30 === w[1].y, w.item(2).width === w[0].width, w.item(3), R(T('w'), 5, T('w'), 9).getClientRects()[0].y === w[1].y);"
              // an element as a whole counts as itself and its text
              "const s = document.createRange(); s.selectNode($('b')); say(s.getClientRects().length, box(s.getBoundingClientRect()) === box($('b').getBoundingClientRect()));"
              "say(box(R(T('t'), 0, T('t'), 5).getBoundingClientRect()).startsWith('120,11'));"
              "const p = T('pre'), c = i => R(p, i, p, i + 1).getBoundingClientRect(); say(near(c(2).x, c(0).width * 8), near(c(1).width, c(0).width * 7), c(4).x, c(4).y > c(0).y);"
              "say(R(T('up'), 0, T('up'), 5).getBoundingClientRect().width === $('up').getClientRects()[0].width || near(R(T('up'), 0, T('up'), 5).getBoundingClientRect().right, R(T('up'), 5, T('up'), 5).getBoundingClientRect().x));"
              "say(R(T('none'), 0, T('none'), 1).getClientRects().length, box(R(T('none'), 0, T('none'), 1).getBoundingClientRect()), box(R(document.body, 0, document.body, 0).getBoundingClientRect()), document.createRange().getClientRects().length);"
              "const h = T('r'), hr = i => R(h, i, h, i + 1).getBoundingClientRect(); say(near(hr(0).right, 300), near(hr(1).right, hr(0).x), hr(2).x < hr(1).x);"
              "const loose = document.createTextNode('loose'); say(R(loose, 0, loose, 5).getClientRects().length);"
              // the way back
              "const at = (x, y) => { const p = document.caretPositionFromPoint(x, y); return p && (p.offsetNode.data || p.offsetNode.nodeName) + p.offset }; const m = c(4); let ok = true;"
              "for (let i = 2; i < 12; i++) { const q = document.caretPositionFromPoint(x(i).x + 1, 15); if (i !== 7 && i !== 8 && i !== 6 && !(q.offsetNode === t && q.offset === i)) { ok = false; say(i, q.offset) } } say(ok);"
              "const e = document.caretRangeFromPoint(299, 45); say(e.startContainer === T('w'), e.startOffset, e.collapsed, document.caretPositionFromPoint(-1, 0), document.caretPositionFromPoint(125, 125).offsetNode === T('t'), document.caretPositionFromPoint(hr(1).x + 1, hr(1).y + 5).offset);"
              // nothing was drawn yet, and things move
              "const el = (x, y) => document.elementFromPoint(x, y).id; say(el(5, 5), el(125, 125), el(5, 45)); $('a').style.height = '60px'; say(el(5, 45), el(5, 75)); $('t').remove(); say(el(125, 125) !== 't');"
              // the page is scrolled, both ways, and a box in it
              "document.body.insertAdjacentHTML('beforeend', '<div style=\"width:900px;height:900px\"></div><div id=z style=\"position:absolute;left:400px;top:500px;width:200px;height:60px;overflow:auto\"><p id=z1 style=\"height:300px\">far</p><p id=z2>off</p></div>');"
              "scrollTo(350, 450); const f = R(T('z1'), 0, T('z1'), 3).getBoundingClientRect(); say(scrollX, scrollY, Math.round(f.x), near(f.x, $('z1').getBoundingClientRect().x), f.y >= 50 && f.y < 60, el(60, 60), document.caretPositionFromPoint(51, 60).offsetNode === T('z1'));"
              "$('z').scrollTop = 1000; say(el(60, 90), R(T('z1'), 0, T('z1'), 3).getBoundingClientRect().y < 0);"
              "</script>");
    const std::string log(page.log().data(), page.log().size());
    const std::string want = "true true 4 true true\n0 0 0 true true true true\n3 true true  true\n2 true\ntrue\ntrue true 0 true\ntrue\n0 0,0,0,0 0,0,0,0 0\ntrue true true\n0\ntrue\ntrue 4 true  true 2\na t w\na w\ntrue\n350 450 50 true true z1 true\nz2 true\n";
    CHECK(log == want);
    if (log != want) printf("%s\n", log.c_str());
  }
  CHECK(a.live == 0);
}

// <base href>: what links, pictures, scripts, forms, frames, fetch() and style sheets are relative to, while the address of the page stays what it is.
static void test_base_href() {
  TestAllocator a;
  {
    MediaEnvironment media;
    FakeEnvironment env(a);
    env.files["http://cdn.example/lib/s.js"] = "console.log('script', document.baseURI, location.href)";
    env.files["http://cdn.example/lib/c.css"] = "#p{width:33px}";
    env.files["http://cdn.example/lib/f.html"] = "<p>frame";
    env.files["http://cdn.example/lib/d.txt"] = "data";
    Page page(a, env, "http://example.com/dir/page.html", media, true);
    page.load("<!doctype html><head><base target=_self><base href='http://cdn.example/lib/'><base href='http://other.example/'><link rel=stylesheet href=c.css><script src=s.js></script></head><p id=p>x</p>"
              "<a id=l href=next.html>l</a><a id=h href='#part'>h</a><form id=f action=send><button id=b>go</button></form><form id=own><button id=b2>go</button></form><img id=i src=pic.png><iframe src=f.html></iframe>"
              "<iframe srcdoc='<a id=x href=y>y</a><script>parent.console.log(\"doc\", x.href, document.baseURI)</script>'></iframe>"
              "<script>console.log(l.href, i.src, f.action, new Request('q').url, getComputedStyle(p).width); history.pushState(null, '', '/else'); </script>"
              "<script>try { history.pushState(null, '', 'there') } catch (e) { console.log(e.name) } document.querySelectorAll('base')[1].href = 'sub/'; console.log(document.baseURI, l.href); document.querySelectorAll('base').forEach(b => b.remove()); console.log(document.baseURI, l.href)</script>");
    settle_page(page, env);
    const std::string log(page.log().data(), page.log().size());
    const auto has = [&](const char* text) { return log.find(text) != std::string::npos; };
    CHECK(has("script http://cdn.example/lib/ http://example.com/dir/page.html\n"));
    CHECK(has("http://cdn.example/lib/next.html http://cdn.example/lib/pic.png http://cdn.example/lib/send http://cdn.example/lib/q 33px\n"));
    CHECK(has("SecurityError\n") && has("http://example.com/dir/sub/ http://example.com/dir/sub/next.html\nhttp://example.com/dir/page.html http://example.com/dir/next.html\n"));
    if (g_failed) printf("%s\n", log.c_str());
  }
  {   // clicks: a link, a place (in the page the base names), forms with and without an address; without scripts too
    for (const bool scripts : {true, false}) {
      MediaEnvironment media;
      FakeEnvironment env(a);
      Page page(a, env, "http://example.com/dir/page.html", media, scripts);
      page.load("<base href='/lib/x.html'><a id=l href=next.html>l</a><a id=h href='#part'>h</a><form action=send><button id=b>go</button></form><form><button id=b2>go</button></form>");
      for (const char* id : {"l", "h", "b", "b2"}) page.click(serial_of(page, id), 0, 0);
      std::string went;
      for (const auto& n : env.navigations) went += n + " ";
      const std::string want = "http://example.com/lib/next.html http://example.com/lib/x.html#part http://example.com/lib/send? http://example.com/dir/page.html? ";
      CHECK(went == want);
      if (went != want) printf("%s\n", went.c_str());
    }
  }
  CHECK(a.live == 0);
}

static void test_early_layout_with(TestAllocator& a) {
  MediaEnvironment media;
  media.width = 300;
  media.height = 200;
  font::FontSet fonts(a);
  fonts.add_bundled_fonts();
  FakeEnvironment env(a);
  env.files["http://example.com/s.css"] = ".late{width:77px;height:5px}";
  env.blobs["http://example.com/dot.png"] = make_picture(a, 4, 4, 0xFFFF0000u);
  Page page(a, env, "http://example.com/", media, true);
  page.set_layout_fonts(&fonts);
  page.load("<!doctype html><style>body{margin:0} div{height:20px} #scroll{overflow:auto;height:30px} #scroll p{height:100px;margin:0}</style><link rel=stylesheet href=s.css><div id=a>one</div>"
            "<script>function h(id) { return document.getElementById(id).offsetHeight; } function box(id) { var r = document.getElementById(id).getBoundingClientRect(); return [r.x, r.y, r.width, r.height].join(); }"
            "console.log(h('a'), box('a'), document.body.offsetHeight, document.documentElement.scrollHeight, document.getElementById('b'));</script>"
            "<div id=b class=late>two</div><script>console.log(box('b'), document.body.offsetHeight, document.getElementById('b').offsetTop, document.getElementById('b').clientWidth);"
            "document.getElementById('a').style.height = '50px'; console.log(box('b'), getComputedStyle(document.getElementById('b')).width);</script>"
            "<span id=s>text</span><div id=scroll><p>x</p></div><script>console.log(box('s').split(',')[2] > 10, document.getElementById('s').getClientRects().length, document.getElementById('scroll').scrollHeight);"
            "document.getElementById('scroll').scrollTop = 15; console.log(document.getElementById('scroll').scrollTop, document.querySelector('p').getBoundingClientRect().y - document.getElementById('scroll').getBoundingClientRect().y);</script>"
            "<div style='width:60px'><b id=lines>word word word</b></div><script>var l = document.getElementById('lines').getClientRects(); console.log(l.length, l[0].y < l.item(1).y, l[2].height > 5, document.createElement('p').getClientRects().length);</script>"
            "<style>#a{height:7px !important}</style><script>console.log(h('a'));</script><script defer src='data:text/javascript,console.log(1)'></script>"
            "<img id=pic src=dot.png><script>document.addEventListener('DOMContentLoaded', function () { console.log('ready', h('scroll'), box('b')); });"
            "addEventListener('load', function () { var i = document.getElementById('pic'); console.log('load', i.offsetWidth === i.naturalWidth && i.offsetWidth > 0, document.createElement('div').offsetHeight); });</script>"
            "<iframe srcdoc=\"<style>body{margin:0}</style><p id=p style='width:40px;height:30px'></p><script>var r = document.getElementById('p').getBoundingClientRect(); parent.console.log('frame', r.width, r.height)</script>\"></iframe>");
  const std::string log(page.log().data(), page.log().size());
  const std::string wanted =
      "20 0,0,300,20 20 200 null\n0,20,77,5 25 20 77\n0,50,77,5 77px\ntrue 1 100\n15 -15\n3 true true 0\n7\n";
  CHECK(log.find(wanted) == 0 && log.find("ready 30 0,7,77,5\nload true 0\n") != std::string::npos);
  if (log.find(wanted) != 0 || log.find("load true 0") == std::string::npos) printf("%s\n", log.c_str());
  PagePicture picture(a);
  CHECK(page.render_picture(&picture, fonts));
  const std::string after(page.log().data(), page.log().size());
  CHECK(after.find("frame 40 30\n") != std::string::npos);
  if (after.find("frame 40 30") == std::string::npos) printf("%s\n", after.c_str());
  // without fonts to lay out with there is nothing to measure
  Page blind(a, env, "http://example.com/", media, true);
  blind.load("<div id=a style='height:20px'></div><script>console.log(document.getElementById('a').offsetHeight)</script>");
  CHECK(std::string(blind.log().data(), blind.log().size()) == "0\n");
}
static void test_early_layout() {
  TestAllocator a;
  test_early_layout_with(a);
  CHECK(a.live == 0);
}

// The Tab key steps through links, controls and what has a tabindex; Enter follows a link; the ring is drawn for the keyboard only.
static void test_keyboard_focus_with(TestAllocator& a) {
  MediaEnvironment media;
  media.width = 300;
  media.height = 200;
  font::FontSet fonts(a);
  fonts.add_bundled_fonts();
  FakeEnvironment env(a);
  Page page(a, env, "http://example.com/", media, true);
  page.set_layout_fonts(&fonts);
  PageTalk talk{page};
  page.load((std::string(kRunner) + "<style>.g{display:none} .v{visibility:hidden} #own:focus{outline:none}</style><a id=l1 href=#x>one</a><a id=no>no link</a><div class=g><a id=gone href=#g>g</a></div>"
            "<span id=hid class=v tabindex=0>v</span><div id=first tabindex=2>2</div><div id=own role=button tabindex=0>b</div><div id=minus tabindex=-1>m</div><button id=dis tabindex=0 disabled>d</button>"
            "<div id=odd tabindex=x>o</div><button id=last>l</button><div style='height:900px'></div><a id=far href=#f>far</a>"
            "<script>addEventListener('focusin', function (e) { console.log(e.target.id); }); document.getElementById('l1').addEventListener('click', function (e) { console.log('click'); });"
            "document.getElementById('own').addEventListener('keydown', function (e) { console.log('key ' + e.key); })</script>").c_str());
  PagePicture picture(a);
  CHECK(page.render_picture(&picture, fonts));
  auto rings = [&] {
    uint32_t n = 0;
    for (uint64_t i = 0; i < picture.list.count(); ++i) n += picture.list.op(i).kind == paint::OpKind::Border && picture.list.op(i).border_colors[0] == 0xFF005FCCu;   // (controls have lines of their own)
    return n;
  };
  CHECK(rings() == 0);
  for (int i = 0; i < 2; ++i) CHECK(page.key(Page::FormKey::Tab, 0, 0));
  CHECK(talk.said() == "first\nl1\n" && page.render_picture(&picture, fonts) && rings() == 1);
  CHECK(page.key(Page::FormKey::Enter, 0, 0) && page.address().ends_with("#x"));
  for (int i = 0; i < 3; ++i) {
    CHECK(page.key(Page::FormKey::Tab, 0, 0));
    CHECK(page.render_picture(&picture, fonts) && rings() == (i == 0 ? 0u : 1u));
    if (i == 0) CHECK(!page.key(Page::FormKey::Enter, 0, 0));
  }
  CHECK(talk.said() == "click\nown\nkey Enter\nkey Tab\nlast\nfar\n");
  CHECK(asked_row(page) > 700);
  CHECK(talk.run("document.getElementById('minus').focus(); console.log(document.activeElement.id, document.getElementById('odd').tabIndex)") == "minus\nminus -1\n");
  for (uint32_t serial = 1; page.document().by_serial(serial); ++serial) {   // (a press of the pointer on it: the focus, no ring)
    StringView id;
    const dom::Node* n = page.document().by_serial(serial);
    if (n->is_element() && dom::get_attribute(n, "id", &id) && id.equals("first")) page.click(serial, 1, 1);
  }
  CHECK(page.render_picture(&picture, fonts) && rings() == 0 && page.has_focus());
}
static void test_keyboard_focus() {
  TestAllocator a;
  test_keyboard_focus_with(a);
  CHECK(a.live == 0);
}

// Style sheets apply to drawings: the page's to those in it, the file's own to a file. Text in a colour with alpha keeps it.
// Text on a canvas and in a drawing comes from the page's fonts: the same widths as the page's own text, web fonts once they are here, and soft edges.
static void test_canvas_fonts() {
  TestAllocator a;
  MediaEnvironment media;
  media.width = 400;
  media.height = 300;
  {
    FakeEnvironment env(a);
    font::FontSet fonts(a);
    fonts.add_bundled_fonts();
    Page page(a, env, "http://example.com/", media, true);
    page.set_layout_fonts(&fonts);
    page.load("<span id=s style='font:bold 20px sans-serif'>Wide iii</span><canvas id=c width=200 height=60></canvas>"
              "<svg width=100 height=30><text x=2 y=20 style='font: italic bold 20px monospace'>mmm</text></svg><script>"
              "var x = document.getElementById('c').getContext('2d');"
              "x.font = 'bold 20px sans-serif'; var b = x.measureText('Wide iii').width;"
              "console.log(x.font); setTimeout(function () { console.log(Math.abs(b - document.getElementById('s').getBoundingClientRect().width) < 0.1); }, 5);"
              "x.font = '20px sans-serif'; console.log(x.measureText('Wide iii').width < b);"
              "x.font = '20px monospace'; var m = x.measureText('mi'); console.log(m.width === x.measureText('im').width, m.actualBoundingBoxAscent > 8 && m.actualBoundingBoxDescent < 2);"
              "x.font = 'nonsense'; console.log(x.font);"
              "x.fillText('Mi', 10, 30); var d = x.getImageData(0, 0, 200, 60).data, whole = 0, part = 0, out = 0;"
              "for (var i = 3; i < d.length; i += 4) { if (d[i] === 255) ++whole; else if (d[i]) ++part; if (d[i] && ((i >> 2) % 200 < 9 || (i >> 2) % 200 > 36 || i > 200 * 4 * 32)) ++out; }"
              "console.log(whole > 20, part > 20, out);"
              "x.font = '2em serif'; x.textAlign = 'center'; console.log(x.measureText('').width, Math.round(x.measureText('abc').actualBoundingBoxLeft - x.measureText('abc').width / 2) <= 0);"
              "</script>");
    const std::string said = page_log(page);
    CHECK(said == "bold 20px sans-serif | true | true true | 20px monospace | true true 0 | 0 true");
    if (said != "bold 20px sans-serif | true | true true | 20px monospace | true true 0 | 0 true") printf("%s", said.c_str());
    PagePicture picture(a);
    CHECK(page.render_picture(&picture, fonts));
    page.run_due_timers(1e18);
    CHECK(page_log(page) == said + " | true");
    uint32_t inked = 0, soft = 0, right = 0;
    HtmlDocument doc(page.document().allocator());
    page.render(&doc);
    const Run* run = find_object(doc, ObjectKind::Svg, 0);
    CHECK(run != nullptr);
    Surface32 target(a, 100, 30);
    graphics::SoftwareRenderer2D renderer(target.surface);
    renderer.fill_rect({0, 0, 100, 30}, 0xFFFFFFFFu);
    if (run) page.objects().paint_object(renderer, run->node, ObjectKind::Svg, 0, 0, 100, 30, Rect2D{0, 0, 100, 30});
    for (int32_t y = 0; y < 30; ++y)
      for (int32_t x = 0; x < 100; ++x) {
        const uint32_t p = target.at(x, y) & 0xFF;
        inked += p < 255, soft += p > 0 && p < 255, right += p < 255 && x > 46;
      }
    CHECK(inked > 60 && soft > 20 && right == 0);
  }
  CHECK(a.live == 0);
}

// The text of a drawing asks for the web font it names, and is drawn with it once it is here.
static void test_svg_web_font() {
  TestAllocator a;
  {
    FakeEnvironment env(a);
    const ConstByteView mono = font::bundled_mono_faces()[0].woff;
    env.blobs["https://app.example/mine.woff"] = std::string(reinterpret_cast<const char*>(mono.data()), mono.size());
    MediaEnvironment media;
    media.width = 400;
    media.height = 300;
    font::FontSet fonts(a);
    fonts.add_bundled_fonts();
    Page page(a, env, "https://app.example/page.html", media, true);
    page.set_layout_fonts(&fonts);
    page.load("<style>@font-face { font-family: Mine; src: url(mine.woff) }</style><svg width=100 height=30><text x=2 y=20 style='font: 20px Mine, sans-serif'>iiii</text></svg>");
    PagePicture picture(a);
    const auto reach = [&] {   // the last column with ink in it: four narrow letters, or four that are as wide as all others
      for (uint64_t i = 0; i < picture.list.count(); ++i) {
        const paint::Op& op = picture.list.op(i);
        if (op.kind != paint::OpKind::Object) continue;
        Surface32 target(a, 100, 30);
        graphics::SoftwareRenderer2D renderer(target.surface);
        renderer.fill_rect({0, 0, 100, 30}, 0xFFFFFFFFu);
        page.objects().paint_object(renderer, op.node, ObjectKind::Svg, 0, 0, 100, 30, Rect2D{0, 0, 100, 30});
        for (int32_t x = 99; x >= 0; --x)
          for (int32_t y = 0; y < 30; ++y)
            if ((target.at(x, y) & 0xFF) < 128) return x;
      }
      return -1;
    };
    CHECK(page.render_picture(&picture, fonts));
    (void)reach();   // (drawing it is what asks for the font, at the latest)
    page.run_due_timers(1e18);
    CHECK(page.render_picture(&picture, fonts));
    int asked = 0;
    for (const std::string& f : env.fetched) asked += f.find("mine.woff") != std::string::npos;
    const int32_t last = reach();
    CHECK(asked == 1 && last > 38 && last < 52);
    if (asked != 1 || last <= 38 || last >= 52) printf("   asked %d times, ink up to %d\n", asked, last);
  }
  CHECK(a.live == 0);
}

// The filters and the text of drawings, by the colours of pixels; what Chrome draws was compared by eye and by difference when they were written.
static void test_svg_filters_and_text() {
  TestAllocator a;
  {
    font::FontSet fonts(a);
    fonts.add_bundled_fonts();
    struct Drawn {
      explicit Drawn(TestAllocator& a) : image(a) {}
      media::Image image;
      uint32_t at(uint32_t x, uint32_t y) { return image.frame(0)[uint64_t{y} * image.width() + x]; }
      // The box around everything that is inked more than a little, within columns [x0, x1) and rows [y0, y1).
      std::string box(uint32_t x0 = 0, uint32_t x1 = 1000, uint32_t y0 = 0, uint32_t y1 = 1000) {
        uint32_t l = 9999, t = 9999, r = 0, b = 0;
        for (uint32_t y = y0; y < image.height() && y < y1; ++y)
          for (uint32_t x = x0; x < image.width() && x < x1; ++x)
            if (at(x, y) >> 24 > 100) l = std::min(l, x), t = std::min(t, y), r = std::max(r, x + 1), b = std::max(b, y + 1);
        return r ? std::to_string(l) + " " + std::to_string(t) + " " + std::to_string(r) + " " + std::to_string(b) : "empty";
      }
    };
    auto draw = [&](const std::string& content, Drawn* out) {
      const std::string svg = "<svg xmlns='http://www.w3.org/2000/svg' width='100' height='100'>" + content + "</svg>";
      CHECK(rasterize_svg(a, StringView(svg.data(), svg.size()), &out->image, &fonts));
    };
    auto near = [](uint32_t got, uint32_t want, int by = 2) {
      for (int shift = 0; shift < 32; shift += 8)
        if (std::abs(static_cast<int>(got >> shift & 255) - static_cast<int>(want >> shift & 255)) > by) return false;
      return true;
    };
    // a filter on a red square from 20 to 60: the colour of some pixels
    struct Pixel {
      uint32_t x, y, color;
    };
    auto filtered = [&](const char* name, const std::string& primitives, std::vector<Pixel> wanted, const char* attributes = "filterUnits='userSpaceOnUse' x='0' y='0' width='100' height='100' color-interpolation-filters='sRGB'") {
      Drawn d(a);
      draw(std::string("<filter id='f' ") + attributes + ">" + primitives + "</filter><rect x='20' y='20' width='40' height='40' fill='#ff0000' filter='url(#f)'/>", &d);
      for (const Pixel& p : wanted)
        if (!near(d.at(p.x, p.y), p.color)) {
          printf("   filter %s at %u %u: %08x, not %08x\n", name, p.x, p.y, d.at(p.x, p.y), p.color);
          ++g_failed;
        }
    };
    filtered("flood", "<feFlood flood-color='#00ff00' flood-opacity='.5'/>", {{0, 0, 0x8000FF00}, {99, 99, 0x8000FF00}});
    filtered("flood part", "<feFlood flood-color='blue' x='10' y='5' width='20' height='50%'/>", {{9, 20, 0}, {10, 5, 0xFF0000FF}, {29, 54, 0xFF0000FF}, {30, 20, 0}, {20, 55, 0}});
    filtered("default region", "<feFlood flood-color='blue'/>", {{15, 30, 0}, {16, 16, 0xFF0000FF}, {63, 63, 0xFF0000FF}, {64, 30, 0}}, "");
    filtered("box units", "<feFlood flood-color='blue' x='.5' y='0' width='.5' height='1'/>", {{39, 30, 0}, {40, 30, 0xFF0000FF}, {59, 59, 0xFF0000FF}, {60, 30, 0}}, "primitiveUnits='objectBoundingBox'");
    filtered("offset", "<feOffset dx='10' dy='-5'/>", {{29, 30, 0}, {30, 15, 0xFFFF0000}, {69, 54, 0xFFFF0000}, {70, 30, 0}, {40, 55, 0}});
    filtered("offset, not drawn outside", "<feOffset dx='30'/>", {{49, 30, 0}, {50, 30, 0xFFFF0000}, {63, 30, 0xFFFF0000}, {64, 30, 0}}, "");
    // (a blurred edge is half of it; far inside nothing changes; the sum of the colour is kept)
    filtered("blur", "<feGaussianBlur stdDeviation='4'/>", {{40, 40, 0xFFFF0000}, {3, 40, 0}, {77, 40, 0}});
    for (const char* deviation : {"1", "1.5", "3", "4.4", "5"}) {
      Drawn d(a);
      draw(std::string("<filter id='f' filterUnits='userSpaceOnUse' x='0' y='0' width='100' height='100'><feGaussianBlur stdDeviation='") + deviation + " 0'/></filter><rect x='20' y='20' width='40' height='40' filter='url(#f)'/>", &d);
      uint32_t sum = 0;
      for (uint32_t x = 0; x < 100; ++x) sum += d.at(x, 40) >> 24;
      CHECK(std::abs(static_cast<int>(sum) - 40 * 255) < 60 && std::abs(static_cast<int>(d.at(19, 40) >> 24) + static_cast<int>(d.at(20, 40) >> 24) - 255) <= 2);
      CHECK(d.at(40, 19) == 0 && d.at(40, 20) >> 24 > 250);
      for (uint32_t x = 0; x < 40; ++x) CHECK(std::abs(static_cast<int>(d.at(x, 40) >> 24) - static_cast<int>(d.at(79 - x, 40) >> 24)) <= 1 || deviation[0] == '3');
    }
    filtered("merge", "<feOffset dx='20' result='o'/><feFlood flood-color='blue' width='30' height='30' result='b'/><feMerge><feMergeNode in='o'/><feMergeNode in='b'/><feMergeNode in='SourceGraphic'/></feMerge>",
             {{5, 5, 0xFF0000FF}, {25, 25, 0xFFFF0000}, {75, 30, 0xFFFF0000}, {75, 65, 0}});
    filtered("matrix", "<feColorMatrix values='0 0 0 0 .2  0 0 0 0 .4  1 0 0 0 0  0 0 0 .5 0'/>", {{30, 30, 0x803366FF}, {5, 5, 0}});
    filtered("luminance", "<feColorMatrix type='luminanceToAlpha'/>", {{30, 30, 0x36000000}});
    filtered("saturate", "<feColorMatrix type='saturate' values='0'/>", {{30, 30, 0xFF363636}});
    filtered("transfer", "<feFlood flood-color='#4080c0' flood-opacity='.5'/><feComponentTransfer><feFuncR type='table' tableValues='1 0'/><feFuncG type='discrete' tableValues='0 .2 .8 1'/><feFuncB type='gamma' exponent='2' offset='.1'/><feFuncA type='linear' slope='.5' intercept='.5'/></feComponentTransfer>",
             {{5, 5, 0xC0BFCCAA}});
    const std::string green = "<feFlood flood-color='#00ff00' x='40' y='0' width='60' height='100' result='g'/>";
    filtered("over", green + "<feComposite in='SourceGraphic' in2='g'/>", {{30, 30, 0xFFFF0000}, {50, 30, 0xFFFF0000}, {80, 30, 0xFF00FF00}});
    filtered("in", green + "<feComposite in='g' in2='SourceGraphic' operator='in'/>", {{30, 30, 0}, {50, 30, 0xFF00FF00}, {80, 30, 0}});
    filtered("out", green + "<feComposite in='g' in2='SourceGraphic' operator='out'/>", {{30, 30, 0}, {50, 30, 0}, {80, 30, 0xFF00FF00}});
    filtered("atop", green + "<feComposite in='g' in2='SourceGraphic' operator='atop'/>", {{30, 30, 0xFFFF0000}, {50, 30, 0xFF00FF00}, {80, 30, 0}});
    filtered("xor", green + "<feComposite in='g' in2='SourceGraphic' operator='xor'/>", {{30, 30, 0xFFFF0000}, {50, 30, 0}, {80, 30, 0xFF00FF00}});
    filtered("lighter", green + "<feComposite in='g' in2='SourceGraphic' operator='lighter'/>", {{30, 30, 0xFFFF0000}, {50, 30, 0xFFFFFF00}});
    filtered("arithmetic", green + "<feComposite in='g' in2='SourceGraphic' operator='arithmetic' k2='.25' k3='.5' k4='.1'/>", {{5, 5, 0x1AFFFFFF}, {50, 30, 0xD9B4691E}});
    for (const auto& [mode, color] : std::vector<std::pair<const char*, uint32_t>>{{"normal", 0xFF4080C0}, {"multiply", 0xFF336030}, {"screen", 0xFFD9E0D0}, {"darken", 0xFF408040}, {"lighten", 0xFFCCC0C0}, {"difference", 0xFF8C4080},
                                                                                  {"exclusion", 0xFFA68090 + 0x00000F}, {"overlay", 0xFFB2C060}, {"hard-light", 0xFF66C0A0}})
      filtered(mode, std::string("<feFlood flood-color='#ccc040' result='b'/><feFlood flood-color='#4080c0'/><feBlend in2='b' mode='") + mode + "'/>", {{5, 5, color}});
    filtered("erode", "<feMorphology radius='5 2'/>", {{24, 40, 0}, {25, 22, 0xFFFF0000}, {54, 57, 0xFFFF0000}, {55, 40, 0}, {40, 21, 0}});
    filtered("dilate", "<feMorphology operator='dilate' radius='3'/>", {{16, 40, 0}, {17, 17, 0xFFFF0000}, {62, 62, 0xFFFF0000}, {63, 40, 0}});
    filtered("tile", "<feOffset x='10' y='10' width='20' height='20'/><feTile/>", {{5, 5, 0xFFFF0000}, {15, 15, 0}, {25, 25, 0xFFFF0000}, {45, 65, 0xFFFF0000}, {35, 65, 0}});
    filtered("displacement", "<feFlood flood-color='#ff8080' result='m'/><feDisplacementMap in='SourceGraphic' in2='m' scale='20' xChannelSelector='R' yChannelSelector='A'/>", {{9, 30, 0}, {10, 10, 0xFFFF0000}, {49, 49, 0xFFFF0000}, {50, 30, 0}});
    filtered("convolve", "<feConvolveMatrix order='3 1' kernelMatrix='1 0 1' edgeMode='none'/>", {{30, 30, 0xFFFF0000}, {19, 30, 0x80FF0000}, {18, 30, 0}, {20, 30, 0x80FF0000}, {60, 30, 0x80FF0000}});
    filtered("convolve off", "<feConvolveMatrix order='3' kernelMatrix='1 2 3'/>", {{30, 30, 0xFFFF0000}, {5, 5, 0}});
    filtered("diffuse", "<feDiffuseLighting diffuseConstant='1' lighting-color='#ffff00'><feDistantLight azimuth='0' elevation='30'/></feDiffuseLighting>", {{40, 40, 0xFF808000}, {5, 5, 0xFF808000}, {19, 40, 0xFF000000}, {60, 40, 0xFFFFFF00 - 0x00070700}});
    filtered("specular", "<feSpecularLighting specularExponent='1'><feDistantLight elevation='90'/></feSpecularLighting>", {{40, 40, 0xFFFFFFFF}});
    filtered("image that is not there", "<feImage href='#i'/>", {{5, 5, 0}, {30, 30, 0}});
    {
      Drawn d(a);
      draw("<defs><rect id='i' width='10' height='10' fill='blue'/></defs><filter id='f' filterUnits='userSpaceOnUse' x='0' y='0' width='100' height='100'><feImage href='#i' x='30' y='30' width='50' height='50'/></filter><rect width='5' height='5' filter='url(#f)'/>"
           "<filter id='self' filterUnits='userSpaceOnUse' x='0' y='0' width='9' height='9'><feImage href='#r'/></filter><rect id='r' width='5' height='5' filter='url(#self)'/>", &d);
      CHECK(d.box() == "30 30 40 40");
    }
    // in linear light a blur between red and green is brighter than in sRGB
    for (const bool linear : {true, false}) {
      Drawn d(a);
      draw(std::string("<filter id='f' ") + (linear ? "" : "style='color-interpolation-filters:sRGB'") + "><feGaussianBlur stdDeviation='6'/></filter><g filter='url(#f)'><rect width='50' height='100' fill='red'/><rect x='50' width='50' height='100' fill='lime'/></g>", &d);
      CHECK(near(d.at(50, 50), linear ? 0xFFB8BE00 : 0xFF7A8500, 8));
    }
    // noise: the reference values of the specification's code do not depend on where it is cut
    {
      Drawn d(a), e(a);
      draw("<filter id='f' filterUnits='userSpaceOnUse' x='0' y='0' width='100' height='100'><feTurbulence baseFrequency='.05' numOctaves='2' seed='3'/></filter><rect width='1' height='1' filter='url(#f)'/>", &d);
      draw("<filter id='f' filterUnits='userSpaceOnUse' x='40' y='40' width='20' height='20'><feTurbulence baseFrequency='.05' numOctaves='2' seed='3'/></filter><rect width='1' height='1' filter='url(#f)'/>", &e);
      uint32_t colors = 0;
      for (uint32_t i = 40; i < 60; ++i) {
        CHECK(d.at(i, 50) == e.at(i, 50));
        colors += d.at(i, 50) != d.at(i - 1, 50);
      }
      CHECK(colors > 15 && e.at(39, 50) == 0);
    }
    // the filter property: functions, lists, an address that is none, and 'none'; what is turned or scaled
    auto styled = [&](const char* style, std::vector<Pixel> wanted, const char* around = "") {
      Drawn d(a);
      draw(std::string("<g ") + around + "><rect x='20' y='20' width='40' height='40' fill='#ff0000' style='" + style + "'/></g>", &d);
      for (const Pixel& p : wanted)
        if (!near(d.at(p.x, p.y), p.color)) printf("   style %s at %u %u: %08x, not %08x\n", style, p.x, p.y, d.at(p.x, p.y), p.color), ++g_failed;
    };
    styled("filter: none", {{30, 30, 0xFFFF0000}});
    styled("filter: url(#nowhere)", {{30, 30, 0xFFFF0000}});
    styled("filter: nonsense(3)", {{30, 30, 0xFFFF0000}});
    styled("filter: drop-shadow(10px 10px 0 #00ff00)", {{30, 30, 0xFFFF0000}, {65, 65, 0xFF00FF00}, {71, 65, 0}});
    styled("filter: drop-shadow(rgb(0 0 255) -10px 0)", {{15, 30, 0xFF0000FF}, {61, 30, 0}});
    styled("filter: invert(1) opacity(50%)", {{30, 30, 0x8000FFFF}});
    styled("filter: brightness(.5) grayscale(1)", {{30, 30, 0xFF1B1B1B}});
    styled("filter: hue-rotate(.5turn) saturate(0)", {{30, 30, 0xFF555555}});
    styled("filter: sepia(1) contrast(0)", {{30, 30, 0xFF808080}});
    styled("filter: blur(0)", {{30, 30, 0xFFFF0000}, {19, 30, 0}});
    styled("filter: drop-shadow(10px 0 0 #00ff00)", {{30, 15, 0xFF00FF00}, {30, 9, 0}, {30, 65, 0}}, "transform='rotate(-90) translate(-80)'");
    styled("filter: drop-shadow(10px 0 0 #00ff00)", {{50, 20, 0xFFFF0000}, {69, 29, 0xFFFF0000}, {49, 20, 0xFF00FF00}, {45, 20, 0xFF00FF00}, {44, 20, 0}, {70, 20, 0}}, "transform='translate(80) scale(-1 1) scale(.5)'");
    styled("opacity: .5; stroke: #0000ff; stroke-width: 10", {{40, 40, 0x80FF0000}, {22, 40, 0x800000FF}});
    {   // a group is see-through as one, a filter on it sees all of it, and one on an empty or flat element shows nothing
      Drawn d(a);
      draw("<g opacity='.5'><rect width='40' height='40' fill='red'/><rect x='20' width='40' height='40' fill='blue'/><g opacity='.5'><rect y='50' width='20' height='20'/></g></g>"
           "<filter id='f'><feFlood/></filter><g filter='url(#f)'/><path d='M0 90H50' stroke='red' filter='url(#f)'/><filter id='e'></filter><rect x='80' y='80' width='10' height='10' filter='url(#e)'/>", &d);
      CHECK(near(d.at(30, 10), 0x800000FF) && near(d.at(10, 10), 0x80FF0000) && near(d.at(10, 60), 0x40000000) && d.at(10, 90) == 0 && d.at(85, 85) == 0);
    }
    // --- text: where its letters are. A block of the screen width of "H" is easy to find.
    auto text = [&](const std::string& markup) {
      auto d = std::make_unique<Drawn>(a);
      draw("<g font-family='TCOS Sans' font-size='20'>" + markup + "</g>", d.get());
      return d;
    };
    const std::string h = text("<text x='10' y='30'>H</text>")->box();
    CHECK(h == "12 16 23 30" || h == "11 16 23 30" || h == "12 16 22 30");
    if (h != "12 16 23 30" && h != "11 16 23 30" && h != "12 16 22 30") printf("   H is at %s\n", h.c_str());
    for (const char* same : {"<text x='10' y='30'><tspan>H</tspan></text>", "<text><tspan x='10' y='30'>H</tspan></text>", "<text x='5' y='20'><tspan dx='5' dy='10'>H</tspan></text>", "<text x='50' y='50'><tspan x='10' y='30'>\n  H \n</tspan></text>",
                             "<text transform='translate(10 30)'>H</text>", "<text x='10 60' y='30'> <tspan>H</tspan></text>", "<text x='5' y='10' dx='.25em' dy='1em'>H</text>", "<text x='10' y='30'><title>no</title>H<desc>no</desc><tspan display='none'>H</tspan></text>",
                             "<text x='10' y='30'>H<tspan visibility='hidden'>H</tspan></text>", "<text x='10' y='30' textLength='0'>H</text>", "<text x='10' y='20'><tspan baseline-shift='-10'>H</tspan></text>"})
      if (text(same)->box() != h) printf("   text %s is at %s, not %s\n", same, text(same)->box().c_str(), h.c_str()), ++g_failed;
    CHECK(text("<text x='10 60' y='30 90'>HH</text>")->box(50) == "62 76 73 90" || text("<text x='10 60' y='30 90'>HH</text>")->box(50).substr(3) == text("<text x='60' y='90'>H</text>")->box().substr(3));
    CHECK(text("<text x='10' y='30'>H<tspan x='10' dy='40'>H</tspan></text>")->box(0, 100, 40) == text("<text x='10' y='70'>H</text>")->box());
    CHECK(text("<text y='30'><tspan x='10 50'>H<tspan>H</tspan></tspan></text>")->box(40) == text("<text x='50' y='30'>H</text>")->box());   // (a list goes on in the spans inside)
    // the parts of a line with a place of their own are aligned each by itself
    CHECK(text("<text x='50' y='30' text-anchor='middle'>HHH<tspan x='50' y='70'>HHH</tspan></text>")->box(0, 100, 40) == text("<text x='50' y='70' text-anchor='middle'>HHH</text>")->box());
    CHECK(text("<text x='90' y='30' text-anchor='end'>H<tspan fill='red'>H</tspan>H</text>")->box() == text("<text x='90' y='30' text-anchor='end'>HHH</text>")->box());
    {
      auto d = text("<text x='10' y='30'>H<tspan fill='#ff0000'>H</tspan><tspan style='fill:#00ff00;font-size:40px'>H</tspan></text>");
      const uint32_t first = d->at(12, 25), second = d->at(13 + 14, 25), third = d->at(44, 8);
      CHECK(first >> 24 > 100 && (first & 0xFFFFFF) == 0 && second >> 24 > 100 && (second & 0xFFFFFF) == 0xFF0000 && third == 0xFF00FF00);
    }
    CHECK(text("<text x='10' y='30'>H  <tspan> H</tspan></text>")->box() == text("<text x='10' y='30'>H H</text>")->box());
    CHECK(text("<text x='10' y='30' xml:space='preserve'>H  H</text>")->box() != text("<text x='10' y='30'>H H</text>")->box());
    {   // spread, stretched, spaced and turned
      const std::string spread = text("<text x='10' y='30' textLength='80'>HHH</text>")->box(), glyphs = text("<text x='10' y='30' textLength='80' lengthAdjust='spacingAndGlyphs'>HHH</text>")->box();
      uint32_t l = 0, t = 0, r = 0, b = 0;
      CHECK(sscanf(spread.c_str(), "%u %u %u %u", &l, &t, &r, &b) == 4 && l <= 12 && r >= 86 && r <= 90 && b == 30);
      CHECK(sscanf(glyphs.c_str(), "%u %u %u %u", &l, &t, &r, &b) == 4 && l >= 12 && r >= 83 && r <= 90 && b == 30);
      CHECK(text("<text x='10' y='30' letter-spacing='20'>HH</text>")->box(30) == text("<text x='44.44' y='30'>H</text>")->box() || text("<text x='10' y='30' letter-spacing='20'>HH</text>")->box(25, 44) == "empty");
      CHECK(text("<text x='30' y='30' rotate='90'>H</text>")->box() == text("<text transform='translate(30 30) rotate(90)'>H</text>")->box());
    }
    for (const char* baseline : {"middle", "central", "hanging", "text-before-edge", "text-after-edge"}) {
      uint32_t l = 0, t = 0, r = 0, b = 0;
      CHECK(sscanf(text(std::string("<text x='10' y='50' dominant-baseline='") + baseline + "'>H</text>")->box().c_str(), "%u %u %u %u", &l, &t, &r, &b) == 4);
      const bool below = baseline[0] == 'h' || strstr(baseline, "before"), above = strstr(baseline, "after") != nullptr;
      CHECK(below ? t >= 49 : above ? b <= 50 : t < 50 && b > 50);
    }
    // a gradient in the box of the text, and a filter on it
    {
      auto d = text("<linearGradient id='g'><stop stop-color='#ff0000'/><stop offset='1' stop-color='#0000ff'/></linearGradient><text x='10' y='30' fill='url(#g)'>HHHH</text>");
      CHECK((d->at(13, 25) >> 16 & 255) > 200 && (d->at(13, 25) & 255) < 60 && (d->at(13 + 3 * 14, 25) & 255) > 150);
      CHECK(text("<filter id='f'><feOffset dx='1'/></filter><text x='9' y='30' filter='url(#f)'>H</text>")->box() == h);
    }
    // anything goes in the attributes: no crash, no endless work
    const char* const odd[] = {"", "-1", "1e9", "1e400", "-1e9", "nan", ".5 .5 .5", "0 0", "100%", "#", "url(", "SourceAlpha"};
    for (const char* tag : {"feGaussianBlur stdDeviation", "feOffset dx", "feMorphology radius", "feTurbulence baseFrequency", "feTurbulence seed", "feTurbulence numOctaves", "feTurbulence stitchTiles='stitch' baseFrequency", "feConvolveMatrix kernelMatrix='1' order",
                            "feConvolveMatrix order='1' kernelMatrix", "feDisplacementMap scale", "feFlood x", "feFlood width", "feImage href", "feSpecularLighting specularExponent", "feColorMatrix values", "feDropShadow stdDeviation", "feTile in", "feBlend in2", "feUnknown in"})
      for (const char* value : odd)
        for (const char* place : {"", "primitiveUnits='objectBoundingBox'"}) {
          Drawn d(a);
          draw(std::string("<filter id='f' ") + place + "><" + tag + "='" + value + "'><feSpotLight z='" + value + "'/></" + std::string(tag).substr(0, std::string(tag).find(' ')) + "></filter><rect x='20' y='20' width='10' height='10' filter='url(#f)'/>", &d);
        }
    for (const char* value : odd)
      for (const char* name : {"x", "y", "width", "height"}) {
        Drawn d(a);
        draw(std::string("<filter id='f' filterUnits='userSpaceOnUse' ") + name + "='" + value + "'><feGaussianBlur stdDeviation='2'/></filter><rect x='20' y='20' width='10' height='10' filter='url(#f)'/><text " + (name[0] == 'w' ? "dx" : name[0] == 'h' ? "rotate" : name) + "='" + value + "'>ab</text>", &d);
      }
  }
  CHECK(a.live == 0);
}

// Drawings: the CSS properties that move an element (with the box they go by), and masks of gradients and pictures.
static void test_svg_transforms_and_masks() {
  TestAllocator a;
  {
    font::FontSet fonts(a);
    auto draw = [&](const std::string& content, media::Image* out, const char* attributes = "width='100' height='100'") {
      const std::string svg = std::string("<svg xmlns='http://www.w3.org/2000/svg' ") + attributes + ">" + content + "</svg>";
      CHECK(rasterize_svg(a, StringView(svg.data(), svg.size()), out, &fonts));
    };
    auto alpha = [](media::Image& i, uint32_t x, uint32_t y) { return i.frame(0)[uint64_t{y} * i.width() + x] >> 24; };
    // the box around what is inked
    auto inked = [&](const std::string& content, const char* attributes = "width='100' height='100'") {
      media::Image i(a);
      draw(content, &i, attributes);
      uint32_t l = 999, t = 999, r = 0, b = 0;
      for (uint32_t y = 0; y < i.height(); ++y)
        for (uint32_t x = 0; x < i.width(); ++x)
          if (alpha(i, x, y) > 100) l = std::min(l, x), t = std::min(t, y), r = std::max(r, x + 1), b = std::max(b, y + 1);
      return std::to_string(l) + " " + std::to_string(t) + " " + std::to_string(r) + " " + std::to_string(b);
    };
#define INKED(content, wanted) do { const std::string got = inked(content); if (got != wanted) { printf("FAILED at %d: %s, not %s\n", __LINE__, got.c_str(), wanted); ++g_failed; } } while (0)
    INKED("<style>rect{transform:translate(20px,10px)}</style><rect x='10' y='10' width='20' height='20'/>", "30 20 50 40");
    INKED("<rect x='10' y='10' width='20' height='20' style='transform:translate(50%,10%)'/>", "60 20 80 40");            // (of the view)
    INKED("<rect x='10' y='10' width='20' height='20' transform='scale(3)' style='transform:none'/>", "10 10 30 30");        // (takes the place of the attribute)
    INKED("<rect x='10' y='10' width='20' height='20' transform='scale(2)' style='translate:5px 5px'/>", "25 25 65 65");     // (beside the attribute)
    INKED("<rect x='10' y='10' width='20' height='10' style='rotate:90deg;transform-origin:20px 15px'/>", "15 5 25 25");
    INKED("<rect x='10' y='10' width='20' height='10' style='transform:rotate(90deg);transform-box:fill-box;transform-origin:center'/>", "15 5 25 25");
    INKED("<rect x='10' y='10' width='20' height='10' style='transform:translateX(100%);transform-box:fill-box'/>", "30 10 50 20");
    INKED("<rect x='20' y='20' width='20' height='20' stroke='red' stroke-width='10' style='transform:translateX(100%);transform-box:stroke-box'/>", "45 15 75 45");
    INKED("<rect x='10' y='10' width='20' height='10' transform='rotate(90)' transform-origin='20 15'/>", "15 5 25 25");       // (the attributes)
    INKED("<rect x='10' y='10' width='20' height='10' transform='rotate(90)' transform-box='fill-box' transform-origin='50% 50%'/>", "15 5 25 25");
    INKED("<g style='transform:translate(10px)'><g style='transform:scale(2);transform-box:fill-box;transform-origin:0 0'><rect x='10' y='10' width='10' height='10'/></g></g>", "20 10 40 30");
    INKED("<clipPath id='c'><rect width='10' height='10' style='transform:translate(20px,20px)'/></clipPath><rect width='100' height='100' clip-path='url(#c)'/>", "20 20 30 30");
    INKED("<clipPath id='c' style='transform:translate(20px,20px)'><rect width='10' height='10'/></clipPath><rect width='100' height='100' clip-path='url(#c)'/>", "20 20 30 30");
    CHECK(inked("<rect x='1' y='1' width='2' height='2' style='translate:1px'/>", "width='100' height='100' viewBox='0 0 10 10'") == "20 10 40 30");
#undef INKED
    // masks
    media::Image i(a);
    draw("<rect x='10' y='10' width='80' height='80' style='mask-image:linear-gradient(to right,black,transparent)'/>", &i);
    CHECK(alpha(i, 10, 50) > 250 && std::abs(static_cast<int>(alpha(i, 50, 50)) - 126) <= 2 && alpha(i, 89, 50) < 5 && alpha(i, 5, 50) == 0);
    media::Image scaled(a);   // (the same in other units)
    draw("<rect x='.1' y='.1' width='.8' height='.8' style='mask-image:linear-gradient(to right,black,transparent)'/>", &scaled, "width='100' height='100' viewBox='0 0 1 1'");
    CHECK(alpha(scaled, 11, 50) > 245 && std::abs(static_cast<int>(alpha(scaled, 50, 50)) - 126) <= 2 && alpha(scaled, 88, 50) < 8);
    draw("<g style='mask:linear-gradient(#000 0 0) 0 0/50% 100% no-repeat'><rect width='40' height='40'/><rect x='60' width='40' height='40'/></g>", &i);   // (one mask for the whole group)
    CHECK(alpha(i, 20, 20) == 255 && alpha(i, 80, 20) == 0);
    draw("<circle cx='50' cy='50' r='40' stroke='red' stroke-width='10' style='mask:linear-gradient(90deg,#000 50%,#0000 0)'/>", &i);   // (the stroke is in the box)
    CHECK(alpha(i, 48, 50) == 255 && alpha(i, 52, 50) == 0 && alpha(i, 12, 50) == 255 && alpha(i, 93, 50) == 255);
    draw("<rect width='100' height='100' style='mask:none'/>", &i);
    CHECK(alpha(i, 50, 50) == 255);
    draw("<rect width='100' height='100' style='mask:linear-gradient(90deg,#000 50%,#0000 0) intersect,linear-gradient(#000 50%,#0000 0)'/>", &i);
    CHECK(alpha(i, 20, 20) == 255 && alpha(i, 80, 20) == 0 && alpha(i, 20, 80) == 0 && alpha(i, 80, 80) == 0);
    draw("<mask id='m'><rect width='100' height='50' fill='white'/></mask><rect width='100' height='100' style='mask:linear-gradient(90deg,#000 50%,#0000 0) exclude,url(#m)'/>", &i);
    CHECK(alpha(i, 20, 20) == 0 && alpha(i, 80, 20) == 255 && alpha(i, 20, 80) == 255 && alpha(i, 80, 80) == 0);
  }
  {   // boxes of a page
    auto render = [&](const std::string& style) {
      TypingPage t(a, ("<div id=d style='position:absolute;left:0;top:0;width:100px;height:100px;background:#000;" + style + "'></div>").c_str());
      std::string out;
      Surface32 target(a, 120, 120);
      graphics::SoftwareRenderer2D renderer(target.surface);
      renderer.fill_rect({0, 0, 120, 120}, 0xFFFFFFFFu);
      paint::DisplayPainter painter(a, t.fonts, &t.page.objects());
      painter.paint(renderer, t.picture.list, 0, 0, {0, 0, 120, 120});
      for (const int at : {10, 50, 90})
        for (const int x : {10, 50, 90}) out += std::to_string(255 - (target.at(x, at) & 255)) + " ";
      return out;
    };
#define RENDERED(style, wanted) do { const std::string got = render(style); if (got != wanted) { printf("FAILED at %d: %s, not %s\n", __LINE__, got.c_str(), wanted); ++g_failed; } } while (0)
    RENDERED("", "255 255 255 255 255 255 255 255 255 ");
    RENDERED("mask:linear-gradient(90deg,#000 40%,#0000 0)", "255 0 0 255 0 0 255 0 0 ");
    RENDERED("mask-image:linear-gradient(90deg,#000 40%,#0000 0);mask-size:50px 50px", "255 255 0 255 255 0 255 255 0 ");
    RENDERED("mask-image:linear-gradient(#000 0 0);mask-size:20px 20px;mask-repeat:no-repeat;mask-position:100% 50%", "0 0 0 0 0 255 0 0 0 ");
    RENDERED("box-sizing:border-box;padding:20px;mask:linear-gradient(#000 0 0) content-box exclude,linear-gradient(#000 0 0)", "255 255 255 255 0 255 255 255 255 ");
    RENDERED("box-sizing:border-box;padding:20px;-webkit-mask:linear-gradient(#000 0 0) content-box,linear-gradient(#000 0 0);-webkit-mask-composite:xor", "255 255 255 255 0 255 255 255 255 ");
    RENDERED("mask:linear-gradient(90deg,#000 40%,#0000 0) subtract,linear-gradient(#000 60%,#0000 0)", "0 0 0 0 0 0 255 0 0 ");
    RENDERED("mask:linear-gradient(90deg,#fff 40%,#000 0) luminance", "255 0 0 255 0 0 255 0 0 ");
    RENDERED("mask:radial-gradient(circle 20px,#000 98%,#0000)", "0 0 0 0 255 0 0 0 0 ");
    RENDERED("mask:conic-gradient(#000 25%,#0000 0)", "0 255 255 0 0 0 0 0 0 ");
    RENDERED("mask:repeating-linear-gradient(90deg,#000 0 20px,#0000 0 40px)", "255 255 255 255 255 255 255 255 255 ");
    RENDERED("mask:none,linear-gradient(90deg,#000 40%,#0000 0)", "255 0 0 255 0 0 255 0 0 ");
#undef RENDERED
  }
  CHECK(a.live == 0);
}

static void test_styled_svg() {
  TestAllocator a;
  MediaEnvironment media;
  {
    FakeEnvironment env(a);
    env.blobs["http://example.com/dot.svg"] = "<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"20\" height=\"20\"><style type=\"text/css\"><![CDATA[ .st0{fill:#0000ff;} g .st0{fill:#00ff00} ]]></style>"
                                              "<g><rect class=\"st0\" width=\"20\" height=\"20\"/></g></svg>";
    Page page(a, env, "http://example.com/", media, true);
    page.load("<style>:root{--c:#123456} .w{fill:#0000ff;color:#00ffff} .a{fill:#ff0000!important} .v{fill:var(--c)} .n{display:none} .i{fill:inherit} .s{stop-color:#00ff00}</style>"
              "<div class=w><svg width=40 height=20 style='opacity:.5'><rect width=10 height=20 /><rect class=a style='fill:#00ff00' x=10 width=10 height=20 /><rect class=v fill=red x=20 width=10 height=20 />"
              "<rect fill=currentColor x=30 width=10 height=20 /><rect class=n width=40 height=20 fill=red /></svg></div>"
              "<svg width=40 height=20 fill=#ff00ff><rect width=10 height=20 /><g fill=red><rect class=i fill=blue x=10 width=10 height=20 /></g><defs><linearGradient id=g><stop class=s /></linearGradient></defs>"
              "<rect fill='url(#g)' x=20 width=10 height=20 /></svg><img src=dot.svg>");
    CHECK(svg_pixel(a, page, 40, 20, 5, 5, 0) == 0xFF0000FFu && svg_pixel(a, page, 40, 20, 15, 5, 0) == 0xFFFF0000u);
    CHECK(svg_pixel(a, page, 40, 20, 25, 5, 0) == 0xFF123456u && svg_pixel(a, page, 40, 20, 35, 5, 0) == 0xFF00FFFFu);
    CHECK(svg_pixel(a, page, 40, 20, 5, 5, 1) == 0xFFFF00FFu && svg_pixel(a, page, 40, 20, 15, 5, 1) == 0xFFFF0000u && svg_pixel(a, page, 40, 20, 25, 5, 1) == 0xFF00FF00u);
    HtmlDocument doc(a);
    page.render(&doc);
    const Run* img = find_object(doc, ObjectKind::Image, 0);
    CHECK(img);
    Surface32 target(a, 22, 22);
    graphics::SoftwareRenderer2D renderer(target.surface);
    page.objects().paint_object(renderer, img->node, ObjectKind::Image, 0, 0, 20, 20, Rect2D{0, 0, 22, 22});
    CHECK((target.surface.pixels[10 * 22 + 10] & 0xFFFFFF) == 0x00FF00);
  }
  {
    FakeEnvironment env(a);
    font::FontSet fonts(a);
    fonts.add_bundled_fonts();
    Page page(a, env, "http://example.com/", media, false);
    page.load("<div style='color:#ff0000'><p style='color:transparent'>a</p><p style='color:rgba(0,0,0,.4)'>b<i style='color:currentcolor'>c</i></p><font color=blue>d</font></div>");
    PagePicture picture(a);
    CHECK(page.render_picture(&picture, fonts));
    std::string colors;
    for (uint64_t i = 0; i < picture.list.count(); ++i) {
      char text[16];
      if (picture.list.op(i).kind != paint::OpKind::Text) continue;
      snprintf(text, sizeof(text), "%08X ", picture.list.op(i).color);
      colors += text;
    }
    CHECK(colors == "00000000 66000000 66000000 FF0000FF ");
  }
  CHECK(a.live == 0);
}

// A page drawn as pixels: a picture does not change the clip of what is drawn after it, and an svg that only has a shape is as wide as its container.
static void test_picture_paint() {
  TestAllocator a;
  {
    FakeEnvironment env(a);
    env.blobs["http://example.com/red.png"] = make_picture(a, 40, 20, 0xFFFF0000u);
    MediaEnvironment media;
    media.width = 200;
    media.height = 100;
    font::FontSet fonts(a);
    fonts.add_bundled_fonts();
    Page page(a, env, "http://example.com/", media, false);
    page.load("<style>body{margin:0}</style><img src=red.png style='display:block'><div style='height:30px;background:#00f'></div>"
              "<div style='width:40px'><svg viewBox='0 0 24 24'><rect width='24' height='24' fill='#0f0'/></svg></div>");
    PagePicture picture(a);
    CHECK(page.render_picture(&picture, fonts));
    media::Image image(a);
    image.create(200, 100);
    graphics::Surface surface = image.surface(0);
    graphics::SoftwareRenderer2D renderer(surface, nullptr, &a);
    renderer.set_blend(graphics::BlendMode::Replace);
    renderer.fill_rect(graphics::Rect2D{0, 0, 200, 100}, 0xFFFFFFFFu);
    paint::DisplayPainter painter(a, fonts, &page.objects());
    painter.paint(renderer, picture.list, 0, 0, graphics::Rect2D{0, 0, 200, 100});
    auto px = [&](uint32_t x, uint32_t y) { return image.frame(0)[y * 200 + x] & 0x00FFFFFFu; };
    CHECK(px(10, 10) == 0xFF0000u);    // the picture
    CHECK(px(150, 35) == 0x0000FFu);   // what follows it, outside its rectangle
    CHECK(px(38, 88) == 0x00FF00u);    // the svg fills the 40 pixels of its container, not the 300 of its default
    CHECK(px(60, 70) == 0xFFFFFFu);
  }
  CHECK(a.live == 0);
}


// --- Text tracks (WebVTT) ---------------------------------------------------------------------------------------------------------

static void test_text_tracks() {
  TestAllocator a;
  {
    FakeEnvironment env(a);
    env.blobs["http://example.com/m.mp4"] = "movie";
    env.net.answers["GET http://example.com/en.vtt"] = {200, "Content-Type: text/vtt\r\n",
        "WEBVTT\n\nREGION\nid:r\nlines:2\n\n1\n00:00.000 --> 00:00.400\nFirst <b>cue</b>\n\n2\n00:00.600 --> 00:01.400 align:start line:3\nSecond <v Bob>voice</v>\n\n"
        "00:01.600 --> 00:01.900 region:r\nThird\n"};
    env.net.answers["GET http://example.com/bad.vtt"] = {200, "", "not vtt"};
    MediaEnvironment media;
    Page page(a, env, "http://example.com/", media, true);
    page.load("<html><body><video id=v src=m.mp4 width=320 height=180 controls><track id=t1 default kind=captions src=en.vtt srclang=en label=English><track id=t2 kind=metadata src=bad.vtt></video>"
              "<button id=p></button><button id=b></button><script>"
              "var v = document.getElementById('v'), t1 = document.getElementById('t1'), t2 = document.getElementById('t2'), log = [], tl = v.textTracks, track = tl[0];"
              "log.push(tl.length, tl[0] === t1.track, tl[1] === t2.track, track.kind, track.label, track.language, track.mode, t2.track.mode, t1.readyState, t2.track.kind, tl instanceof EventTarget, tl.getTrackById('t1') === track);"
              "log.push(track.cues.length, t1.kind, t1.srclang, t1.default, t1.src);"
              "var ev = []; track.oncuechange = function () { var c = track.activeCues; ev.push('cc:' + c.length + (c.length ? ':' + c[0].id : '')) };"
              "t1.addEventListener('load', function () { ev.push('load', track.cues.length, t1.readyState) }); t2.addEventListener('error', function () { ev.push('error', t2.readyState) });"
              "t1.addEventListener('cuechange', function () { ev.push('elem') }); tl.onaddtrack = function (e) { ev.push('add:' + e.track.kind) };"
              "t2.track.mode = 'hidden';"
              "document.getElementById('p').onclick = function () { v.play() };"
              "document.getElementById('b').onclick = function () {"
              "  var c = track.cues, o = [];"
              "  o.push(c.length, c[0].id, c[0].startTime, c[0].endTime, c[0].text, c[1].align, c[1].line, c[2].region && c[2].region.id, c[2].region && c[2].region.lines, c.getCueById('2') === c[1]);"
              "  o.push(c[0].getCueAsHTML().childNodes.length, c[0].getCueAsHTML().lastChild.tagName, c[1].getCueAsHTML().lastChild.title, track.regions.length, track.regions.getRegionById('r').lines);"
              "  var added = v.addTextTrack('chapters', 'Chapters', 'en'); var cue = new VTTCue(0.5, 1.5, 'x'); added.addCue(cue);"
              "  o.push(tl.length, added.mode, added.kind, added.label, added.cues.length, cue.track === added, cue.line, cue.position, cue.size, cue.align, cue.snapToLines, cue.vertical, cue.pauseOnExit);"
              "  try { cue.size = 101 } catch (e) { o.push(e.name) } try { cue.align = 'bogus' } catch (e) { o.push(e.name) } try { new VTTCue(0, 1) } catch (e) { o.push(e.name) }"
              "  try { added.removeCue(c[0]) } catch (e) { o.push(e.name) } try { v.addTextTrack('bogus') } catch (e) { o.push(e.name) }"
              "  cue.line = 5; cue.position = 10; cue.vertical = 'rl'; o.push(cue.line, cue.position, cue.vertical); added.removeCue(cue); o.push(added.cues.length, cue.track);"
              "  track.mode = 'disabled'; o.push(track.cues, track.activeCues); track.mode = 'showing';"
              "  console.log(log.join(' ') + ' | ' + o.join(' ') + ' | ' + ev.join(' '));"
              "};</script></body></html>");
    HtmlDocument doc(a);
    page.render(&doc);
    auto pump = [&](int rounds) {
      for (int i = 0; i < rounds; ++i) {
        double due;
        if (page.next_timer(&due)) {
          if (due > env.clock) env.clock = static_cast<uint64_t>(ceil(due));   // (up: a timer due at 1198.6 ms is not due at 1198)
          page.run_due_timers(env.clock);
        }
        page.render(&doc);
        page.step_objects(static_cast<double>(env.clock + 40 * i));
      }
    };
    pump(30);
    page.click(page.document().element_by_id("p")->serial, 0, 0);
    for (int step = 0; step < 6; ++step) {
      pump(2);
      page.step_objects(static_cast<double>(env.clock + 1000 * (step + 1)));
      page.render(&doc);
    }
    pump(10);
    page.click(page.document().element_by_id("b")->serial, 0, 0);
    const std::string out = page_log(page);
    CHECK(out.find("2 true true captions English en showing disabled 1 metadata true true 0 captions en true http://example.com/en.vtt | 3 1 0 0.4 First <b>cue</b> start 3 r 2 true 2 B Bob 1 2 3 hidden chapters Chapters 1 true auto auto 100 center true  false IndexSizeError SyntaxError TypeError NotFoundError TypeError 5 10 rl 0 ") == 0);
    CHECK(out.find("| add:captions load 3 2 add:metadata error 3 cc:1:1 elem cc:0 elem cc:1:2 elem cc:0 elem") != std::string::npos);
  }
  CHECK(a.live == 0);
}


// --- DASH ---------------------------------------------------------------------------------------------------------------------------

static void dash_serve(FakeEnvironment& env, const char* dir) {
  const char* names[] = {"manifest.mpd", "init-stream0.m4s", "init-stream1.m4s", "init-stream2.m4s", "chunk-stream0-00001.m4s", "chunk-stream0-00002.m4s", "chunk-stream0-00003.m4s",
                         "chunk-stream0-00004.m4s", "chunk-stream1-00001.m4s", "chunk-stream1-00002.m4s", "chunk-stream1-00003.m4s", "chunk-stream1-00004.m4s",
                         "chunk-stream2-00001.m4s", "chunk-stream2-00002.m4s", "chunk-stream2-00003.m4s", "chunk-stream2-00004.m4s"};
  for (const char* name : names) {
    std::string data;
    FILE* f = fopen((std::string("tests/data/") + dir + "/" + name).c_str(), "rb");
    if (f) {
      int c;
      while ((c = fgetc(f)) != EOF) data.push_back(static_cast<char>(c));
      fclose(f);
    }
    env.blobs[std::string("http://example.com/") + dir + "/" + name] = data;
  }
}

static void test_dash_page() {
  TestAllocator a;
  {
    FakeEnvironment env(a);
    dash_serve(env, "dash");
    MediaEnvironment media;
    Page page(a, env, "http://example.com/", media, true);
    page.load("<html><body><video id=v src='dash/manifest.mpd' width=96 height=64></video><button id=b></button><button id=e></button><script>"
              "var v = document.getElementById('v'), ev = [];"
              "['loadstart','loadedmetadata','canplay','play','ended','error'].forEach(function (t) { v.addEventListener(t, function () { ev.push(t) }) });"
              "document.getElementById('b').onclick = function () { v.play() };"
              "document.getElementById('e').onclick = function () { console.log([v.duration.toFixed(1), v.readyState, v.videoWidth, v.buffered.length, v.buffered.end(0) > 3, v.error === null].join(' ') + ' | ' + ev.join()) };"
              "</script></body></html>");
    HtmlDocument doc(a);
    page.render(&doc);
    mse_pump(page, env, 20, &doc);
    page.click(page.document().element_by_id("b")->serial, 0, 0);
    mse_pump(page, env, 40, &doc);
    page.click(page.document().element_by_id("e")->serial, 0, 0);
    const std::string out = page_log(page);
    CHECK(out.find("4.0 ") == 0 && out.find(" | ") != std::string::npos && out.find("error") == std::string::npos);
    CHECK(in_order(out, {"loadstart", "loadedmetadata", "canplay", "play"}));
    CHECK(env.opened_video >= 1);
    bool asked_manifest = false, asked_segment = false;
    for (const auto& f : env.fetched) {
      asked_manifest = asked_manifest || f == "http://example.com/dash/manifest.mpd";
      asked_segment = asked_segment || f.find("chunk-stream0-00001.m4s") != std::string::npos || f.find("chunk-stream1-00001.m4s") != std::string::npos;
    }
    CHECK(asked_manifest && asked_segment);
  }
  CHECK(a.live == 0);
  {   // a manifest that cannot be had is a network error
    FakeEnvironment env(a);
    MediaEnvironment media;
    Page page(a, env, "http://example.com/", media, true);
    page.load("<html><body><video id=v src='gone.mpd' width=96 height=64></video><script>var v = document.getElementById('v'); v.addEventListener('error', function () { console.log('error', v.error && v.error.code) });</script></body></html>");
    HtmlDocument doc(a);
    page.render(&doc);
    mse_pump(page, env, 6, &doc);
    CHECK(page_log(page).find("error 2") != std::string::npos);
  }
  CHECK(a.live == 0);
}

static void test_dashjs() {
  TestAllocator a;
  {
    FakeEnvironment env(a);
    dash_serve(env, "dash");
    MediaEnvironment media;
    Page page(a, env, "http://example.com/", media, true);
    page.load("<html><body><video id=v width=96 height=64></video><button id=b></button><button id=e></button><script>"
              "var v = document.getElementById('v'), ev = [], E = dashjs.MediaPlayer.events, p = dashjs.MediaPlayer().create();"
              "[E.MANIFEST_LOADED, E.STREAM_INITIALIZED, E.QUALITY_CHANGE_RENDERED, E.PLAYBACK_STARTED, E.PLAYBACK_METADATA_LOADED, E.ERROR].forEach(function (t) {"
              "  p.on(t, function (e) { ev.push(e.type + (e.mediaType ? ':' + e.mediaType + ':' + e.oldQuality + '>' + e.newQuality : '')) }) });"
              "var first = [typeof p.getVersion(), p.isReady(), p.getAutoPlay()];"
              "p.initialize(v, 'dash/manifest.mpd', false);"
              "document.getElementById('b').onclick = function () { p.play() };"
              "document.getElementById('e').onclick = function () {"
              "  var list = p.getBitrateInfoListFor('video'), r = first.concat([p.isReady(), list.length, list[0].bitrate, list[1].bitrate, list[1].width, p.getQualityFor('video'), p.getBitrateInfoListFor('audio').length,"
              "    p.getAutoSwitchQualityFor('video'), p.duration().toFixed(1), p.isDynamic(), p.getTopBitrateInfoFor('video').height, p.getSource()]);"
              "  p.setQualityFor('video', 0); r.push(p.getAutoSwitchQualityFor('video'));"
              "  p.setAutoSwitchQualityFor('video', true); r.push(p.getAutoSwitchQualityFor('video'));"
              "  try { p.getQualityFor('text') } catch (e) { r.push('bad type') } p.updateSettings({ streaming: { abr: { autoSwitchBitrate: { video: false } } } }); r.push(p.getAutoSwitchQualityFor('video'));"
              "  console.log(r.join(' ') + ' | ' + ev.join(' '));"
              "};</script></body></html>");
    HtmlDocument doc(a);
    page.render(&doc);
    mse_pump(page, env, 20, &doc);
    page.click(page.document().element_by_id("b")->serial, 0, 0);
    mse_pump(page, env, 40, &doc);
    page.click(page.document().element_by_id("e")->serial, 0, 0);
    const std::string out = page_log(page);
    CHECK(out.find("string false true true 2 150000 400000 64 1 1 true 4.0 false 48 dash/manifest.mpd false true bad type false | manifestLoaded streamInitialized ") == 0);
    CHECK(out.find("qualityChangeRendered:video:0>1") != std::string::npos && out.find("playbackMetaDataLoaded") != std::string::npos && out.find("playbackStarted") != std::string::npos && out.find("error") == std::string::npos);
  }
  CHECK(a.live == 0);
}

static void test_fullscreen() {
  TestAllocator a;
  {
    FakeEnvironment env(a);
    MediaEnvironment media;
    Page page(a, env, "http://example.com/", media, true);
    page.load("<html><body><div id=a style='width:100px;height:50px'>a</div><div id=b>b</div><button id=go></button><button id=out></button><button id=info></button><script>"
              "var a = document.getElementById('a'), b = document.getElementById('b'), log = [];"
              "document.addEventListener('fullscreenchange', function (e) { log.push('doc:' + e.target.id + ':' + (document.fullscreenElement && document.fullscreenElement.id)) });"
              "a.addEventListener('fullscreenchange', function () { log.push('el') });"
              "b.addEventListener('fullscreenerror', function () { log.push('b-error') });"
              "log.push(document.fullscreenEnabled, document.fullscreenElement, document.fullscreen, typeof a.requestFullscreen, typeof document.exitFullscreen);"
              "document.exitFullscreen().catch(function (e) { log.push('exit:' + e.name) });"
              "document.getElementById('go').onclick = function () { a.requestFullscreen().then(function () { log.push('entered', a.matches(':fullscreen'), document.fullscreenElement === a, document.webkitFullscreenElement === a, document.fullscreen) }) };"
              "document.getElementById('out').onclick = function () { document.exitFullscreen().then(function () { log.push('left', document.fullscreenElement, a.matches(':fullscreen')) }) };"
              "document.getElementById('info').onclick = function () { var d = document.createElement('div'); d.requestFullscreen().catch(function (e) { console.log('detached:' + e.name) }); console.log(log.join(' ')) };"
              "</script></body></html>");
    HtmlDocument doc(a);
    page.render(&doc);
    auto pump = [&](int rounds) {
      for (int i = 0; i < rounds; ++i) {
        double due;
        if (page.next_timer(&due) && due > static_cast<double>(env.clock)) env.clock = static_cast<uint64_t>(due);
        page.run_due_timers(static_cast<double>(env.clock));
        if (page.changed()) page.render(&doc);
      }
    };
    pump(4);
    page.click(page.document().element_by_id("go")->serial, 0, 0);
    pump(6);
    CHECK(env.is_fullscreen && env.fullscreen_entered == 1);
    // the element covers the viewport
    Style st;
    page.computed_style(page.document().element_by_id("a"), &st);
    CHECK(st.position == Position::Fixed);
    page.click(page.document().element_by_id("out")->serial, 0, 0);
    pump(6);
    CHECK(!env.is_fullscreen && env.fullscreen_left == 1);
    // the window leaves by itself
    page.click(page.document().element_by_id("go")->serial, 0, 0);
    pump(6);
    page.fullscreen_left();
    pump(6);
    CHECK(page.document().element_by_id("a") && page.fullscreen_element() == nullptr);
    page.click(page.document().element_by_id("info")->serial, 0, 0);
    pump(6);
    const std::string out = page_log(page);
    CHECK(out.find("true  false function function exit:TypeError ") == 0);
    CHECK(in_order(out, {"el doc:a:a entered true true true true", "el doc:a:null left  false", "el doc:a:a entered", "doc:a:null"}));
    CHECK(out.find("detached:TypeError") != std::string::npos);
  }
  CHECK(a.live == 0);
  {   // a window that cannot do it
    FakeEnvironment env(a);
    env.can_fullscreen = false;
    MediaEnvironment media;
    Page page(a, env, "http://example.com/", media, true);
    page.load("<html><body><div id=a>a</div><script>var a = document.getElementById('a'); a.addEventListener('fullscreenerror', function () { console.log('error event') });"
              "console.log(document.fullscreenEnabled); a.requestFullscreen().catch(function (e) { console.log(e.name, document.fullscreenElement) });</script></body></html>");
    for (int i = 0; i < 6; ++i) {
      double due;
      if (page.next_timer(&due) && due > static_cast<double>(env.clock)) env.clock = static_cast<uint64_t>(due);
      page.run_due_timers(static_cast<double>(env.clock));
    }
    CHECK(page_log(page).find("false") == 0 && page_log(page).find("TypeError null") != std::string::npos && page_log(page).find("error event") != std::string::npos && env.fullscreen_entered == 0);
  }
  CHECK(a.live == 0);
}

// Fullscreen beyond the basics: it needs a gesture, elements nest, a removed element ends it, a frame may take part, display-mode, the old event names.
static void test_fullscreen_more() {
  const auto click_go = [](FakeEnvironment&, Page& page) { page.click(page.document().element_by_id("go")->serial, 1, 1); };
  const char* body = "<div id=o><div id=i>inner</div></div><div id=x>other</div><button id=go>go</button>";
  // no gesture, no fullscreen (and the error event); with one, it works
  CHECK(clip_is(body, "addEventListener('load', function () { var o = document.getElementById('o'); o.addEventListener('fullscreenerror', function (e) { console.log('error event', e.target.id) });"
                "o.requestFullscreen().catch(function (e) { console.log(e.name, e.message.indexOf('gesture') > 0, document.fullscreenElement) }) })",
                "TypeError true null | error event o", nullptr, "https://app.example/p", nullptr, [](FakeEnvironment& env) { CHECK(env.fullscreen_entered == 0 && !env.is_fullscreen); }));
  CHECK(clip_is(body, "addEventListener('load', function () { document.getElementById('go').onclick = function () { var o = document.getElementById('o');"
                "o.requestFullscreen({ navigationUI: 'bogus' }).catch(function (e) { console.log('options', e.name); return o.requestFullscreen(5) }).catch(function (e) { console.log('arg', e.name); return o.requestFullscreen({ navigationUI: 'hide' }) })"
                ".then(function () { console.log('entered', document.fullscreenElement.id) }) } })",
                "options TypeError | arg TypeError | entered o", click_go));
  // nesting: a descendant of the fullscreen element can go fullscreen as well; an unrelated element cannot; exitFullscreen() takes one step back
  CHECK(clip_is(body, "addEventListener('load', function () { var o = document.getElementById('o'), i = document.getElementById('i'), x = document.getElementById('x');"
                "document.addEventListener('fullscreenchange', function (e) { console.log('change', e.target.id, document.fullscreenElement && document.fullscreenElement.id, i.matches(':fullscreen'), o.matches(':fullscreen'), matchMedia('(display-mode: fullscreen)').matches) });"
                "document.getElementById('go').onclick = function () { console.log(matchMedia('(display-mode: fullscreen)').matches);"
                "o.requestFullscreen().then(function () { return x.requestFullscreen().catch(function (e) { console.log('x', e.name) }) }).then(function () { return i.requestFullscreen() })"
                ".then(function () { console.log('inner', document.fullscreenElement.id); return document.exitFullscreen() }).then(function () { console.log('back to', document.fullscreenElement.id); return document.exitFullscreen() })"
                ".then(function () { console.log('out', document.fullscreenElement) }) } })",
                "false | change o o false true true | x TypeError | change i i true true true | inner i | change i o false true true | back to o | change o null false false false | out null", click_go, "https://app.example/p", nullptr,
                [](FakeEnvironment& env) { CHECK(env.fullscreen_entered == 1 && env.fullscreen_left == 1 && !env.is_fullscreen); }));
  // Escape (the window leaves by itself) takes every step back at once; the legacy names and handler properties work
  CHECK(clip_is(body, "addEventListener('load', function () { var o = document.getElementById('o'), i = document.getElementById('i');"
                "document.onfullscreenchange = function (e) { console.log('doc handler', e.target.id) }; i.onfullscreenchange = function () { console.log('el handler') };"
                "document.addEventListener('webkitfullscreenchange', function (e) { console.log('webkit', e.type, document.webkitFullscreenElement && document.webkitFullscreenElement.id) });"
                "document.getElementById('go').onclick = function () { o.webkitRequestFullscreen(); setTimeout(function () { i.requestFullscreen() }, 5) } })",
                "doc handler o | webkit webkitfullscreenchange o | el handler | doc handler i | webkit webkitfullscreenchange i",
                click_go));
  {
    TestAllocator a;
    {
      FakeEnvironment env(a);
      MediaEnvironment media;
      Page page(a, env, "https://app.example/p", media, true);
      page.load((std::string("<html><body>") + body + "<script>var o = document.getElementById('o'), i = document.getElementById('i');"
                 "document.addEventListener('fullscreenchange', function (e) { console.log('change', e.target.id, document.fullscreenElement && document.fullscreenElement.id) });"
                 "document.getElementById('go').onclick = function () { o.requestFullscreen().then(function () { return i.requestFullscreen() }) }</script></body></html>").c_str());
      auto pump = [&] {
        for (int n = 0; n < 8; ++n) {
          double due;
          if (page.next_timer(&due) && due > static_cast<double>(env.clock)) env.clock = static_cast<uint64_t>(due);
          page.run_due_timers(static_cast<double>(env.clock));
        }
      };
      page.click(page.document().element_by_id("go")->serial, 1, 1);
      pump();
      CHECK(page.is_fullscreen() && env.is_fullscreen);
      page.fullscreen_left();   // Escape
      pump();
      CHECK(!page.is_fullscreen() && page.fullscreen_element() == nullptr);
      CHECK(page_log(page) == "change o o | change i i | change i null");
      // the element is taken out of the page: fullscreen ends and the window goes back
      page.click(page.document().element_by_id("go")->serial, 1, 1);
      pump();
      CHECK(page.is_fullscreen());
      dom::remove_child(page.document().element_by_id("o")->parent, page.document().element_by_id("o"));
      HtmlDocument doc(a);
      page.render(&doc);
      pump();
      CHECK(!page.is_fullscreen() && env.fullscreen_left >= 1 && !env.is_fullscreen);
      CHECK(page_log(page).find("change i null") != std::string::npos);
    }
    CHECK(a.live == 0);
  }
  // a frame: allowed with allowfullscreen, the <iframe> is the fullscreen element of the page around it
  {
    TestAllocator a;
    {
      FakeEnvironment env(a);
      MediaEnvironment media;
      Page page(a, env, "https://app.example/p", media, true);
      page.load("<html><body><iframe id=fr allowfullscreen srcdoc=\"<div id=d>inner</div><button id=ib>Go</button><script>"
                "document.getElementById('ib').addEventListener('click', function () { var d = document.getElementById('d'); parent.postMessage('enabled ' + document.fullscreenEnabled, '*');"
                "d.requestFullscreen().then(function () { parent.postMessage('inner ' + document.fullscreenElement.id, '*') }, function (e) { parent.postMessage('inner error ' + e.name, '*') }) })</script>\"></iframe>"
                "<iframe id=nofr srcdoc=\"<button id=nb>No</button><script>document.getElementById('nb').addEventListener('click', function () { parent.postMessage('plain ' + document.fullscreenEnabled, '*');"
                "document.body.requestFullscreen().catch(function (e) { parent.postMessage('plain error ' + e.name, '*') }) })</script>\"></iframe>"
                "<script>addEventListener('message', function (e) { console.log(e.data) }); document.addEventListener('fullscreenchange', function (e) { console.log('outer change', e.target.id, document.fullscreenElement && document.fullscreenElement.id) })</script></body></html>");
      auto pump = [&] {
        for (int n = 0; n < 8; ++n) {
          double due;
          if (page.next_timer(&due) && due > static_cast<double>(env.clock)) env.clock = static_cast<uint64_t>(due);
          page.run_due_timers(static_cast<double>(env.clock));
        }
      };
      page.click(node_of_text(page, "[ Go ]"), 0, 0);
      pump();
      CHECK(env.is_fullscreen && env.fullscreen_entered == 1 && page.is_fullscreen() && page.fullscreen_element() && page.fullscreen_element()->serial == serial_of(page, "fr"));
      page.click(node_of_text(page, "[ No ]"), 0, 0);
      pump();
      const std::string out = page_log(page);
      CHECK(out.find("enabled true") != std::string::npos && out.find("inner d") != std::string::npos && out.find("outer change fr fr") != std::string::npos);
      CHECK(out.find("plain false") != std::string::npos && out.find("plain error TypeError") != std::string::npos && env.fullscreen_entered == 1);
      page.fullscreen_left();
      pump();
      CHECK(!page.is_fullscreen());
    }
    CHECK(a.live == 0);
  }
}

static void test_picture_in_picture() {
  TestAllocator a;
  {
    FakeEnvironment env(a);
    env.blobs["http://example.com/m.mp4"] = "movie";
    MediaEnvironment media;
    Page page(a, env, "http://example.com/", media, true);
    page.load("<html><body><video id=v src=m.mp4 width=128 height=96 controls></video><video id=w src=m.mp4 disablepictureinpicture></video><button id=go></button><button id=out></button><button id=more></button><script>"
              "var v = document.getElementById('v'), w = document.getElementById('w'), log = [], pw;"
              "log.push(document.pictureInPictureEnabled, document.pictureInPictureElement, typeof v.requestPictureInPicture, v.disablePictureInPicture, w.disablePictureInPicture);"
              "document.exitPictureInPicture().catch(function (e) { log.push('exit:' + e.name) });"
              "document.addEventListener('enterpictureinpicture', function (e) { log.push('enter:' + e.target.id + ':' + (e.pictureInPictureWindow === pw)) });"
              "v.addEventListener('leavepictureinpicture', function (e) { log.push('leave:' + (e.pictureInPictureWindow === pw)) });"
              "document.getElementById('go').onclick = function () { v.requestPictureInPicture().then(function (win) { pw = win; log.push('in', win.width, win.height, document.pictureInPictureElement === v, win instanceof PictureInPictureWindow);"
              "  win.onresize = function () { log.push('resize', win.width, win.height) } }) };"
              "document.getElementById('out').onclick = function () { document.exitPictureInPicture().then(function () { log.push('out', document.pictureInPictureElement) }) };"
              "document.getElementById('more').onclick = function () { w.requestPictureInPicture().catch(function (e) { console.log('disabled:' + e.name) }); console.log(log.join(' ')) };"
              "</script></body></html>");
    HtmlDocument doc(a);
    page.render(&doc);
    auto pump = [&](int rounds) {
      for (int i = 0; i < rounds; ++i) {
        double due;
        if (page.next_timer(&due) && due > static_cast<double>(env.clock)) env.clock = static_cast<uint64_t>(due);
        page.run_due_timers(static_cast<double>(env.clock));
        if (page.changed()) page.render(&doc);
        page.step_objects(static_cast<double>(env.clock));
      }
    };
    pump(4);
    page.click(page.document().element_by_id("go")->serial, 0, 0);
    pump(6);
    CHECK(env.pip_opened == 1 && env.pip_w == 64 && env.pip_h == 48 && page.objects().pip() == env.pip_video && page.pip_element() == page.document().element_by_id("v"));
    // the page shows a note in its place; the window gets the picture
    const Run* run = find_object(doc, ObjectKind::Video);
    CHECK(run != nullptr);
    {
      Surface32 target(a, 128, 96);
      graphics::SoftwareRenderer2D renderer(target.surface);
      page.objects().paint_object(renderer, env.pip_video, ObjectKind::Video, 0, 0, 128, 96, Rect2D{0, 0, 128, 96});
      CHECK(target.at(2, 2) == 0xFF000000u && target.at(64, 10) == 0xFF000000u);   // (black, with the note)
      Surface32 window(a, 64, 48);
      graphics::SoftwareRenderer2D pip_renderer(window.surface);
      page.objects().paint_pip(pip_renderer, env.pip_video, 0, 0, 64, 48, Rect2D{0, 0, 64, 48});
      CHECK(window.at(32, 24) != 0xFF000000u);   // the picture
    }
    // the window resizes
    page.pip_resized(100, 75);
    pump(4);
    page.click(page.document().element_by_id("out")->serial, 0, 0);
    pump(6);
    CHECK(env.pip_closed == 1 && page.objects().pip() == 0 && page.pip_element() == nullptr);
    // the user closes the window
    page.click(page.document().element_by_id("go")->serial, 0, 0);
    pump(6);
    page.pip_left();
    pump(6);
    CHECK(page.pip_element() == nullptr && page.objects().pip() == 0);
    page.click(page.document().element_by_id("more")->serial, 0, 0);
    pump(6);
    const std::string out = page_log(page);
    CHECK(out.find("true  function false true exit:InvalidStateError") == 0);
    CHECK(in_order(out, {"enter:v:false in 64 48 true true", "resize 100 75", "leave:true", "out ", "enter:v:false in 64 48 true true", "leave:true", "disabled:InvalidStateError"}));
  }
  CHECK(a.live == 0);
  {   // a browser that cannot
    FakeEnvironment env(a);
    env.can_pip = false;
    env.blobs["http://example.com/m.mp4"] = "movie";
    MediaEnvironment media;
    Page page(a, env, "http://example.com/", media, true);
    page.load("<html><body><video id=v src=m.mp4></video><script>var v = document.getElementById('v'); console.log(document.pictureInPictureEnabled); v.requestPictureInPicture().catch(function (e) { console.log(e.name) });</script></body></html>");
    for (int i = 0; i < 6; ++i) {
      double due;
      if (page.next_timer(&due) && due > static_cast<double>(env.clock)) env.clock = static_cast<uint64_t>(due);
      page.run_due_timers(static_cast<double>(env.clock));
    }
    CHECK(page_log(page) == "false | NotSupportedError");
  }
  CHECK(a.live == 0);
}

// --- window, document, navigator, location -------------------------------------------------------------------------------------------

static void test_platform() {
  // what each of them has
  CHECK(async_is(
      "function missing(o, names) { return names.split(' ').filter(function (n) { return !(n in o) }).join(' ') }"
      "console.log('window:' + missing(window, 'locationbar menubar scrollbars clientInformation originAgentCluster captureEvents moveBy resizeBy visualViewport event reportError crossOriginIsolated caches cookieStore speechSynthesis trustedTypes Notification SharedWorker FileList DragEvent ClipboardEvent PageTransitionEvent BeforeUnloadEvent SubmitEvent FormDataEvent DOMRect DOMPoint DOMMatrix DOMQuad NamedNodeMap NodeList HTMLCollection CSSStyleSheet CSSRule StyleSheet MediaQueryList DataTransfer Screen Performance PerformanceEntry Crypto Permissions Geolocation MediaDevices Clipboard ClipboardItem XPathResult XPathEvaluator XMLDocument createImageBitmap onafterprint onbeforeprint onmousedown oncontextmenu ontoggle'));"
      "console.log('document:' + missing(document, 'plugins queryCommandValue fgColor applets all clear adoptedStyleSheets getElementsByTagNameNS createCDATASection createProcessingInstruction caretPositionFromPoint getAnimations requestStorageAccess pointerLockElement exitPointerLock onvisibilitychange onselectionchange oncopy onfullscreenchange moveBefore wasDiscarded permissionsPolicy xmlVersion createExpression createNSResolver evaluate pictureInPictureElement fullscreenElement'));"
      "console.log('navigator:' + missing(navigator, 'appCodeName appName appVersion product productSub vendorSub deviceMemory maxTouchPoints pdfViewerEnabled webdriver plugins mimeTypes javaEnabled sendBeacon vibrate share canShare clipboard geolocation mediaDevices permissions serviceWorker storage credentials locks connection userAgentData getGamepads mediaSession wakeLock registerProtocolHandler getBattery setAppBadge keyboard virtualKeyboard'));"
      "console.log('location:' + missing(location, 'href origin protocol host hostname port pathname search hash assign replace reload toString ancestorOrigins'));"
      "console.log('element:' + missing(document.documentElement, 'inert translate autocapitalize computedStyleMap part ariaLabel role scroll scrollIntoViewIfNeeded showPopover hidePopover togglePopover popover setHTMLUnsafe'));"
      "console.log('performance:' + missing(performance, 'getEntries clearMarks clearMeasures toJSON memory eventCounts clearResourceTimings'));",
      "window: | document: | navigator: | location: | element: | performance:"));
  // behaviour
  CHECK(async_is(
      "var d = new DOMMatrix().translate(10, 20).scale(2), p = d.transformPoint({ x: 1, y: 1 });"
      "console.log(d.toString(), p.x + ',' + p.y, d.inverse().toString(), new DOMRect(1, 2, 3, 4).right, DOMRect.fromRect({ width: 5 }).width);"
      "var s = new CSSStyleSheet(); s.replaceSync('p { color: red } @media screen { a { top: 1px } }'); s.insertRule('b { margin: 0 !important }', 1);"
      "console.log(s.cssRules.length, s.cssRules[1].cssText, s.cssRules[2].cssRules.length, s.cssRules[0].style.color, s.cssRules[2] instanceof CSSMediaRule, s.cssRules[0] instanceof CSSStyleRule);"
      "try { s.insertRule('{{', 0) } catch (e) { console.log(e.name) } try { s.deleteRule(9) } catch (e) { console.log(e.name) }"
      "var st = document.createElement('style'); st.textContent = 'h1 { color: red }'; document.head.appendChild(st); st.sheet.cssRules[0].style.color = 'blue'; st.sheet.cssRules[0].style.setProperty('margin', '2px');"
      "console.log(st.textContent, document.styleSheets.length, document.styleSheets[0] === st.sheet);"
      "var a = new CSSStyleSheet(); a.replaceSync('body { color: rgb(1, 2, 3) }'); document.adoptedStyleSheets = [a]; console.log(getComputedStyle(document.body).color, document.adoptedStyleSheets.length);",
      "matrix(2, 0, 0, 2, 10, 20) 12,22 matrix(0.5, 0, 0, 0.5, -5, -10) 4 5 | 3 b { margin: 0 !important; } 1 red true true | SyntaxError | IndexSizeError | h1 { color: blue; margin: 2px; } 1 true | rgb(1, 2, 3) 1"));
  CHECK(async_is(
      "document.body.innerHTML = '<ul><li class=a>1</li><li>2</li><li class=a>3</li></ul>';"
      "var r = function (x, t) { return document.evaluate(x, document, null, t, null) };"
      "console.log(r('count(//li)', 1).numberValue, r(\"//li[@class='a'][last()]/text()\", 2).stringValue, r('//li[2]/following-sibling::li | //li[2]/preceding-sibling::li', 7).snapshotLength,"
      "  r(\"concat(substring('hello', 2, 3), '-', string-length('abc'), '-', 7 mod 3, '-', normalize-space('  a   b '))\", 2).stringValue, r('//li[position() > 1]', 4).iterateNext().textContent, r('1 = 1', 3).booleanValue);"
      "try { r('//[', 0) } catch (e) { console.log(e.name) }"
      "var e = document.createExpression('//li[. = $x]'.replace(' = $x', ' = \"3\"')); console.log(e.evaluate(document, 9, null).singleNodeValue.className, new XPathEvaluator().evaluate('count(//ul)', document, null, 1, null).numberValue);",
      "3 3 2 ell-3-1-a b 2 true | SyntaxError | a 1"));
  CHECK(async_is(
      "var x = new DOMParser().parseFromString('<r xmlns=\"u\" xmlns:p=\"v\"><p:a x=\"1\">t&amp;</p:a><![CDATA[c]]><b/></r>', 'application/xml');"
      "console.log(x.contentType, x.documentElement.namespaceURI, x.documentElement.tagName, x.getElementsByTagName('p:a')[0].namespaceURI, x.getElementsByTagName('p:a')[0].prefix, x.getElementsByTagName('p:a')[0].localName, x instanceof XMLDocument, x.documentElement.childNodes[1].nodeType);"
      "console.log(new XMLSerializer().serializeToString(x));"
      "console.log(new DOMParser().parseFromString('<a><b></a>', 'text/xml').getElementsByTagName('parsererror').length, new Document().contentType, document.implementation.createDocument('http://www.w3.org/2000/svg', 'svg').documentElement.localName);"
      "var e = document.createElementNS('http://www.w3.org/2000/svg', 'svg'); e.setAttributeNS('http://www.w3.org/1999/xlink', 'xlink:href', '#a');"
      "console.log(e.namespaceURI, e.tagName, e.getAttributeNS('http://www.w3.org/1999/xlink', 'href'), e.hasAttributeNS('http://www.w3.org/1999/xlink', 'href'), e.getAttributeNS(null, 'href'), e.attributes[0].prefix, e.attributes[0].localName, e.attributes[0].namespaceURI);"
      "var div = document.createElement('div'); div.innerHTML = '<svg viewBox=\"0 0 1 1\"><foreignObject><p>x</p></foreignObject></svg>'; var sv = div.firstChild;"
      "console.log(sv.namespaceURI, sv.firstChild.localName, sv.firstChild.firstChild.namespaceURI, document.createElement('div').namespaceURI, document.createProcessingInstruction('a', 'b').nodeType, document.createProcessingInstruction('a', 'b').target);"
      "try { document.createCDATASection('x') } catch (e) { console.log(e.name) } try { document.createElementNS(null, 'p:q') } catch (e) { console.log(e.name) }"
      "console.log(x.documentElement.lookupNamespaceURI('p'), x.documentElement.lookupPrefix('v'), x.documentElement.isDefaultNamespace('u'), x.lookupNamespaceURI(null));",
      "application/xml u r v p a true 4 | <r xmlns=\"u\" xmlns:p=\"v\"><p:a x=\"1\">t&amp;</p:a><![CDATA[c]]><b/></r> | 1 application/xml svg | http://www.w3.org/2000/svg svg #a true null xlink href http://www.w3.org/1999/xlink | http://www.w3.org/2000/svg foreignObject http://www.w3.org/1999/xhtml http://www.w3.org/1999/xhtml 7 a | NotSupportedError | NamespaceError | v p true u"));
  CHECK(async_is(
      "var out = [];"
      "navigator.permissions.query({ name: 'geolocation' }).then(function (s) { out.push('perm:' + s.state + ':' + s.name) });"
      "navigator.permissions.query({ name: 'bogus' }).catch(function (e) { out.push('perm:' + e.name) });"
      "navigator.geolocation.getCurrentPosition(function () { }, function (e) { out.push('geo:' + e.code + ':' + (e instanceof GeolocationPositionError)) });"
      "navigator.mediaDevices.enumerateDevices().then(function (l) { out.push('devices:' + l.length) }); navigator.mediaDevices.getUserMedia({ video: true }).catch(function (e) { out.push('media:' + e.name) });"
      "navigator.clipboard.writeText('copied').then(function () { return navigator.clipboard.readText() }).then(function (t) { out.push('clip:' + t) }, function (e) { out.push('clip:' + e.name) });"
      "navigator.locks.request('l', function (lock) { out.push('lock:' + lock.name + ':' + lock.mode); return 5 }).then(function (v) { out.push('locked:' + v) });"
      "caches.open('c').then(function (c) { return c.put('/a', new Response('hi')).then(function () { return c.match('/a') }) }).then(function (r) { return r.text() }).then(function (t) { out.push('cache:' + t) });"
      "navigator.storage.estimate().then(function (e) { out.push('quota:' + (e.quota > 0)) }); navigator.getBattery().then(function (b) { out.push('battery:' + b.level) });"
      "Notification.requestPermission().then(function (p) { out.push('notify:' + p + ':' + Notification.permission) });"
      "performance.mark('a'); performance.mark('b'); var m = performance.measure('ab', 'a', 'b'); out.push('perf:' + performance.getEntriesByType('mark').length + ':' + m.entryType + ':' + (m.duration >= 0));"
      "out.push(navigator.appName + ':' + navigator.product + ':' + navigator.webdriver + ':' + navigator.plugins.length + ':' + navigator.maxTouchPoints + ':' + navigator.javaEnabled() + ':' + navigator.vibrate(1) + ':' + navigator.sendBeacon('/b', 'x'));"
      "out.push(Object.prototype.toString.call(window) + Object.prototype.toString.call(document) + Object.prototype.toString.call(location) + Object.prototype.toString.call(navigator) + Object.prototype.toString.call(document.querySelectorAll('p')) + Object.prototype.toString.call(document.body.children));"
      "var ev = document.createEvent('MouseEvents'); ev.initMouseEvent('click', true, true, window, 1, 0, 0, 5, 6); out.push(ev.type + ev.bubbles + ev.clientX);"
      "var d = new DataTransfer(); d.setData('text', 'x'); out.push(d.getData('text/plain') + d.types.join());"
      "var e = document.createElement('div'); e.ariaLabel = 'l'; e.role = 'button'; e.inert = true; out.push(e.getAttribute('aria-label') + e.getAttribute('role') + e.hasAttribute('inert') + e.translate);"
      "var pop = document.createElement('div'); pop.popover = 'auto'; document.body.appendChild(pop); pop.showPopover(); out.push('pop:' + pop.matches(':popover-open')); pop.hidePopover(); out.push(pop.matches(':popover-open'));"
      "setTimeout(function () { console.log(out.sort().join(' | ')) }, 50);",
      "Netscape:Gecko:false:0:0:false:false:true | [object Window][object HTMLDocument][object Location][object Navigator][object NodeList][object HTMLCollection] | battery:1 | cache:hi | clicktrue5 | clip:NotAllowedError | devices:0 | false | geo:1:true | lbuttontruetrue | lock:l:exclusive | locked:5 | media:NotFoundError | notify:denied:denied | perf:2:measure:true | perm:TypeError | perm:prompt:geolocation | pop:true | quota:true | xtext/plain"));
}

// --- fetch() and XMLHttpRequest in full ---------------------------------------------------------------------------------------------

static void full_stock(FakeEnvironment& env) {
  std::string big(200000, 'x');
  env.net.answers["GET https://app.example/big"] = {200, "Content-Type: text/plain\r\nContent-Length: 200000\r\n", big};
  env.net.answers["GET https://app.example/latin"] = {200, "Content-Type: text/plain; charset=iso-8859-1\r\n", std::string("caf\xE9")};
  env.net.answers["GET https://app.example/utf16"] = {200, "Content-Type: text/plain; charset=utf-16le\r\n", std::string("h\0i\0", 4)};
  env.net.answers["GET https://app.example/xml"] = {200, "Content-Type: application/xml\r\n", "<a><b>1</b><b>2</b></a>"};
  env.net.answers["GET https://app.example/html"] = {200, "Content-Type: text/html\r\n", "<p id=x>hi</p>"};
  env.net.answers["GET https://app.example/json"] = {200, "Content-Type: application/json\r\nX-Multi: a\r\nx-multi: b\r\nSet-Cookie: s=1\r\n", "{\"a\":[1,2]}"};
  env.net.answers["GET https://app.example/cached"] = {200, "Content-Type: text/plain\r\nCache-Control: max-age=60\r\nETag: \"v1\"\r\n", "cached body"};
  env.net.answers["GET https://app.example/revalidate"] = {200, "Content-Type: text/plain\r\nCache-Control: no-cache\r\nETag: \"v1\"\r\n", "revalidated body"};
  env.net.answers["GET https://app.example/revalidate#304"] = {304, "ETag: \"v1\"\r\n", ""};
  env.net.answers["GET https://app.example/nostore"] = {200, "Cache-Control: no-store\r\n", "ns"};
  env.net.answers["POST https://app.example/echo"] = {200, "Content-Type: text/plain\r\n", "posted"};
  env.net.answers["PUT https://app.example/cached"] = {200, "", "put"};
  env.net.answers["GET https://app.example/redir"] = {302, "Location: /json\r\n", ""};
}

static void test_fetch_xhr_full() {
  // streams over the network body
  CHECK(async_is("fetch('/big').then(function (r) { var reader = r.body.getReader(), n = 0, size = 0; var step = function () { return reader.read().then(function (x) { if (x.done) { console.log(n > 1, size, r.bodyUsed, r.body.locked); return } n++; size += x.value.length; return step() }) }; return step() });",
                 "true 200000 true true", full_stock));
  CHECK(async_is("fetch('/json').then(function (r) { console.log(r.headers.get('x-multi'), r.headers.get('set-cookie'), r.headers.has('content-type'), r.type, r.url); return r.clone().json().then(function (j) { return r.text().then(function (t) { console.log(j.a.length, t) }) }) });",
                 "a, b null true basic https://app.example/json | 2 {\"a\":[1,2]}", full_stock));
  CHECK(async_is("fetch('/big').then(function (r) { return r.body.pipeThrough(new TransformStream({ transform: function (c, ctl) { ctl.enqueue(c.length) } })) }).then(function (s) { var reader = s.getReader(), total = 0; var step = function () { return reader.read().then(function (x) { if (x.done) { console.log(total); return } total += x.value; return step() }) }; return step() });",
                 "200000", full_stock));
  // request bodies: streams, headers the page may not set, referrers
  CHECK(async_is("var rs = new ReadableStream({ start: function (c) { c.enqueue(new TextEncoder().encode('streamed')); c.close() } });"
                 "fetch('/echo', { method: 'POST', body: rs, duplex: 'half', headers: { 'X-A': '1', 'Cookie': 'no', 'Host': 'no' } }).then(function (r) { return r.text() }).then(function (t) { console.log(t) });",
                 "posted", full_stock, "https://app.example/dir/page.html"));
  CHECK(async_is("fetch('/echo', { method: 'POST', body: new ReadableStream() }).catch(function (e) { console.log(e.name) }); fetch('/echo', { method: 'POST', body: 'x', keepalive: true }).then(function (r) { console.log(r.status) });", "TypeError | 200", full_stock));
  // abort while the body is being read
  CHECK(async_is("var c = new AbortController(); fetch('/big', { signal: c.signal }).then(function (r) { var reader = r.body.getReader(); reader.read().then(function () { c.abort(); return reader.read() }).then(function () { console.log('no error') }, function (e) { console.log(e.name) }) });", "AbortError", full_stock));
  // redirect: manual
  CHECK(async_is("fetch('/redir', { redirect: 'manual' }).then(function (r) { console.log(r.type, r.status, r.url, r.headers.get('location'), r.body) }); fetch('/redir').then(function (r) { console.log(r.type, r.status, r.redirected, r.url) });",
                 "opaqueredirect 0 https://app.example/redir null null | basic 200 true https://app.example/json", full_stock));
  // the cache
  CHECK(async_is("fetch('/cached').then(function (r) { return r.text() }).then(function () { return fetch('/cached') }).then(function (r) { return r.text() }).then(function (t) { console.log(t); return fetch('/cached', { cache: 'reload' }) }).then(function (r) { return r.text() })"
                 ".then(function () { return fetch('/cached', { cache: 'no-store' }) }).then(function (r) { return r.text() }).then(function () { return fetch('/cached', { cache: 'only-if-cached', mode: 'same-origin' }) }).then(function (r) { console.log(r.status) })"
                 ".then(function () { return fetch('/cached', { method: 'PUT', body: 'x' }) }).then(function () { return fetch('/cached', { cache: 'only-if-cached', mode: 'same-origin' }) }).then(function (r) { console.log(r.status) });",
                 "cached body | 200 | 504", full_stock));
  CHECK(async_is("fetch('/revalidate').then(function (r) { return r.text() }).then(function () { return fetch('/revalidate') }).then(function (r) { return r.text() }).then(function (t) { console.log(t) });", "revalidated body", full_stock, "https://app.example/dir/page.html"));
  CHECK(async_is("fetch('/nostore').then(function (r) { return r.text() }).then(function () { return fetch('/nostore') }).then(function (r) { return r.text() }).then(function () { return fetch('/nostore', { cache: 'only-if-cached', mode: 'same-origin' }) }).then(function (r) { console.log(r.status) }); try { new Request('/x', { cache: 'only-if-cached' }) } catch (e) { console.log(e.name) }",
                 "TypeError | 504", full_stock));
  // integrity
  CHECK(async_is("var good = 'sha256-sl+4S0dVxVumV+5W1adRv4cHgB5TJPOE+b8I7jl6E74=';"
                 "fetch('/cached', { integrity: good }).then(function (r) { console.log('ok', r.status); return fetch('/revalidate', { integrity: good }) }).catch(function (e) { console.log(e.name) });"
                 "fetch('/cached', { integrity: 'sha256-AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA= ' + good }).then(function (r) { console.log('either', r.status) });",
                 "ok 200 | either 200 | TypeError", full_stock));
  // XMLHttpRequest: events, progress, upload, response types
  CHECK(async_is("var x = new XMLHttpRequest(), log = []; ['readystatechange', 'loadstart', 'progress', 'load', 'loadend', 'error', 'abort', 'timeout'].forEach(function (t) { x.addEventListener(t, function (e) { log.push(t === 'readystatechange' ? 'rs' + x.readyState : t + (e.lengthComputable ? ':' + e.loaded + '/' + e.total : '')) }) });"
                 "x.open('GET', '/big'); x.onloadend = function () { var dedup = []; log.forEach(function (l) { if (dedup[dedup.length - 1] !== l) dedup.push(l) }); console.log(dedup.length > 6, log[0], log[1], log[2], log[log.length - 3], log[log.length - 2], log[log.length - 1], x.responseText.length, x.getResponseHeader('content-length'), x.status) }; x.send();",
                 "true rs1 loadstart rs2 progress:200000/200000 rs4 load:200000/200000 200000 200000 200", full_stock));
  CHECK(async_is("var x = new XMLHttpRequest(), log = []; x.upload.onloadstart = function (e) { log.push('u-start:' + e.total) }; x.upload.onprogress = function (e) { log.push('u-progress:' + e.loaded) }; x.upload.onload = function () { log.push('u-load') }; x.upload.onloadend = function () { log.push('u-end') };"
                 "x.onloadstart = function () { log.push('start') }; x.onload = function () { log.push('load') }; x.onloadend = function () { console.log(log.join(' ')) }; x.open('POST', '/echo'); x.send('12345');",
                 "start u-start:5 u-progress:5 u-load u-end load", full_stock));
  CHECK(async_is("var out = []; var run = function (type, url, done) { var x = new XMLHttpRequest(); x.open('GET', url); x.responseType = type; x.onload = function () { done(x) }; x.send() };"
                 "run('arraybuffer', '/latin', function (x) { out.push(x.response.byteLength + ':' + (x.response instanceof ArrayBuffer)) });"
                 "run('blob', '/json', function (x) { out.push(x.response.size + ':' + x.response.type) });"
                 "run('json', '/json', function (x) { out.push(x.response.a[1]) });"
                 "run('document', '/html', function (x) { out.push(x.response.getElementById('x').textContent + ':' + (x.responseXML === x.response)) });"
                 "run('', '/xml', function (x) { out.push(x.responseXML.getElementsByTagName('b').length + x.responseText.length) });"
                 "run('text', '/xml', function (x) { try { x.responseXML } catch (e) { out.push(e.name) } });"
                 "run('arraybuffer', '/latin', function (x) { try { x.responseText } catch (e) { out.push(e.name) } });"
                 "setTimeout(function () { console.log(out.sort().join(' ')) }, 100);",
                 "11:application/json 2 25 4:true InvalidStateError InvalidStateError hi:true", full_stock));
  CHECK(async_is("var out = []; var run = function (url, mime, done) { var x = new XMLHttpRequest(); x.open('GET', url); if (mime) x.overrideMimeType(mime); x.onload = function () { done(x.responseText) }; x.send() };"
                 "run('/latin', null, function (t) { out.push(t === 'caf\\u00e9') }); run('/utf16', null, function (t) { out.push(t) }); run('/latin', 'text/plain; charset=windows-1252', function (t) { out.push('o' + (t === 'caf\\u00e9')) });"
                 "setTimeout(function () { console.log(out.sort().join(' ')) }, 100);",
                 "hi otrue true", full_stock));
  CHECK(async_is("var x = new XMLHttpRequest(); x.open('GET', '/json', false); x.send(); console.log(x.status, x.readyState, x.responseText.length, x.getAllResponseHeaders().split('\\r\\n').filter(Boolean).join('|'));"
                 "var y = new XMLHttpRequest(); y.open('GET', 'http://down.example/x', false); try { y.send() } catch (e) { console.log(e.name) }"
                 "var z = new XMLHttpRequest(); z.open('GET', '/json', false); try { z.responseType = 'json' } catch (e) { console.log(e.name) } try { z.timeout = 5 } catch (e) { console.log(e.name) }",
                 "200 4 11 content-type: application/json|x-multi: a, b | NetworkError | InvalidAccessError | InvalidAccessError", full_stock));
  CHECK(async_is("var x = new XMLHttpRequest(), log = []; x.onreadystatechange = function () { log.push('rs' + x.readyState) }; x.onabort = function () { log.push('abort') }; x.onloadend = function () { log.push('end') };"
                 "x.open('GET', '/json'); x.send(); x.abort(); setTimeout(function () { console.log(log.join(' '), x.readyState, x.status) }, 50);"
                 "var y = new XMLHttpRequest(); try { y.send() } catch (e) { console.log(e.name) } y.open('GET', '/json'); y.send(); try { y.send() } catch (e) { console.log(e.name) } try { y.open } catch (e) { }"
                 "try { y.withCredentials = true } catch (e) { console.log(e.name) }",
                 "InvalidStateError | InvalidStateError | InvalidStateError | rs1 rs4 abort end 0 0", full_stock));
  CHECK(async_is("var x = new XMLHttpRequest(); x.open('GET', '/missing-host-failure'); x.onerror = function () { console.log('error', x.status, x.readyState, x.responseText.length) }; x.send();"
                 "var y = new XMLHttpRequest(); y.open('GET', 'http://down.example/x'); y.onerror = function () { console.log('down', y.status) }; y.upload.onerror = function () { console.log('upload error') }; y.send('body');",
                 "down 0", full_stock));
  CHECK(async_is("var x = new XMLHttpRequest(); x.open('POST', '/echo', true, 'user', 'pass'); x.setRequestHeader('X-A', '1'); x.setRequestHeader('x-a', '2'); x.setRequestHeader('Cookie', 'no'); x.send(new URLSearchParams({ k: 'v' }));"
                 "x.onload = function () { console.log(x.status, x.responseURL) };",
                 "200 https://app.example/echo", [](FakeEnvironment& env) { full_stock(env); }, "https://app.example/dir/page.html"));
  // resource timing
  CHECK(async_is("fetch('/json').then(function (r) { return r.text() }).then(function () { var e = performance.getEntriesByType('resource'); console.log(e.length, e[0].name, e[0].initiatorType, e[0].entryType) });", "1 https://app.example/json fetch resource", full_stock));
}

static void test_streams() {
  CHECK(async_is(
      "var out = [], note = function (label) { return function (v) { out.push(label + '=' + v) } }, bad = function (label) { return function (e) { out.push(label + '!' + (e && e.name || e)) } };"
      "var collect = function (stream) { var r = stream.getReader(), got = []; var step = function () { return r.read().then(function (x) { if (x.done) return got; got.push(x.value); return step() }) }; return step() };"
      "var src = function (items) { return new ReadableStream({ start: function (c) { items.forEach(function (i) { c.enqueue(i) }); c.close() } }) };"
      "collect(src(['a', 'b'])).then(function (v) { note('basic')(v.join()) });"
      "var n = 0; collect(new ReadableStream({ pull: function (c) { if (n < 3) c.enqueue(n++); else c.close() } })).then(function (v) { note('pull')(v.join()) });"
      "var pair = src([1, 2]).tee(); Promise.all([collect(pair[0]), collect(pair[1])]).then(function (v) { note('tee')(v[0].join() + '/' + v[1].join()) });"
      "var locked = new ReadableStream(), reader = locked.getReader(); out.push('locked=' + locked.locked); reader.releaseLock(); out.push('unlocked=' + !locked.locked);"
      "var cancelled = ''; new ReadableStream({ cancel: function (r) { cancelled = r } }).cancel('why').then(function () { note('cancel')(cancelled) });"
      "new ReadableStream({ start: function (c) { c.error(new Error('boom')) } }).getReader().read().then(null, function (e) { note('error')(e.message) });"
      "var seen = []; var ws = new WritableStream({ write: function (c) { seen.push(c) }, close: function () { seen.push('closed') } }); var w = ws.getWriter();"
      "w.write('x').then(function () { return w.write('y') }).then(function () { return w.close() }).then(function () { note('writable')(seen.join()) });"
      "var piped = []; src(['p', 'q']).pipeTo(new WritableStream({ write: function (c) { piped.push(c) } })).then(function () { note('pipeTo')(piped.join()) });"
      "collect(src(['a', 'b']).pipeThrough(new TransformStream({ transform: function (c, ctl) { ctl.enqueue(c.toUpperCase()) } }))).then(function (v) { note('transform')(v.join()) });"
      "collect(src(['h\\u00e9llo']).pipeThrough(new TextEncoderStream()).pipeThrough(new TextDecoderStream())).then(function (v) { note('text')(v.join() === 'h\\u00e9llo') });"
      "collect(src([new TextEncoder().encode('hello hello hello')]).pipeThrough(new CompressionStream('gzip')).pipeThrough(new DecompressionStream('gzip'))).then(function (v) { note('gzip')(new TextDecoder().decode(v[0])) });"
      "collect(src([new TextEncoder().encode('abcabcabc')]).pipeThrough(new CompressionStream('deflate')).pipeThrough(new DecompressionStream('deflate'))).then(function (v) { note('deflate')(new TextDecoder().decode(v[0])) });"
      "collect(src([new TextEncoder().encode('raw')]).pipeThrough(new CompressionStream('deflate-raw')).pipeThrough(new DecompressionStream('deflate-raw'))).then(function (v) { note('raw')(new TextDecoder().decode(v[0])) });"
      "collect(src([new Uint8Array([1, 2, 3])]).pipeThrough(new DecompressionStream('gzip'))).then(note('badgzip'), bad('badgzip'));"
      "try { new CompressionStream('zip') } catch (e) { out.push('format!' + e.name) }"
      "new Response('hello').body.getReader().read().then(function (x) { note('body')(x.value.length) });"
      "var r1 = new Response('x'); r1.body.getReader(); r1.text().then(null, bad('lockedtext'));"
      "new Response(src([new TextEncoder().encode('from stream')])).text().then(note('streamed'));"
      "var r2 = new Response('twice'), c2 = r2.clone(); Promise.all([r2.text(), c2.text()]).then(function (v) { note('clone')(v.join()) });"
      "new Request('/x', { method: 'POST', body: src([new TextEncoder().encode('up')]), duplex: 'half' }).text().then(note('reqstream'));"
      "try { new Request('/x', { method: 'POST', body: new ReadableStream() }) } catch (e) { out.push('duplex!' + e.name) }"
      "collect(new Blob(['blobby']).stream()).then(function (v) { note('blob')(new TextDecoder().decode(v[0])) });"
      "var it = src([1, 2]).values(), seq = []; var walk = function () { return it.next().then(function (r) { if (r.done) return seq.join(); seq.push(r.value); return walk() }) }; walk().then(note('iterator'));"
      "var byob = new ReadableStream({ type: 'bytes', start: function (c) { c.enqueue(new Uint8Array([1, 2, 3, 4])); c.close() } }).getReader({ mode: 'byob' }); byob.read(new Uint8Array(2)).then(function (x) { note('byob')(x.value.length + ':' + x.value[0] + x.value[1]) });"
      "out.push('strategy=' + new CountQueuingStrategy({ highWaterMark: 3 }).size() + new ByteLengthQueuingStrategy({ highWaterMark: 5 }).size(new Uint8Array(7)));"
      "ReadableStream.from(['i', 'j']) && collect(ReadableStream.from(['i', 'j'])).then(function (v) { note('from')(v.join()) });"
      "new Response('ab').arrayBuffer().then(function (b) { note('arraybuffer')((b instanceof ArrayBuffer) + ':' + b.byteLength) });"
      "out.push('guard=' + Array.from(new Request('/x', { headers: { Cookie: 'x', 'X-Ok': '1', Host: 'h', 'Sec-Test': '1' } }).headers).join(';'));"
      "out.push('nocors=' + Array.from(new Request('/x', { mode: 'no-cors', headers: { 'X-Custom': '1', Accept: 'x', 'Content-Type': 'text/plain' } }).headers).join(';'));"
      "try { new Request('/a', { mode: 'navigate' }) } catch (e) { out.push('navigate!' + e.name) }"
      "out.push('decoders=' + new TextDecoder('utf-16le').decode(new Uint8Array([104, 0, 105, 0])) + new TextDecoder('utf-16be').decode(new Uint8Array([0, 104])) + (new TextDecoder('windows-1252').decode(new Uint8Array([0x80])) === '\\u20ac'));"
      "var dec = new TextDecoder(), bytes = new TextEncoder().encode('\\u00e9'); out.push('partial=' + (dec.decode(bytes.subarray(0, 1), { stream: true }) === '') + (dec.decode(bytes.subarray(1)) === '\\u00e9'));"
      "setTimeout(function () { console.log(out.sort().join(' | ')) }, 100);",
      "arraybuffer=true:2 | badgzip!TypeError | basic=a,b | blob=blobby | body=5 | byob=2:12 | cancel=why | clone=twice,twice | decoders=hi" "h" "true | deflate=abcabcabc | duplex!TypeError | error=boom | format!TypeError"
      " | from=i,j | guard=x-ok,1 | gzip=hello hello hello | iterator=1,2 | locked=true | lockedtext!TypeError | navigate!TypeError | nocors=accept,x;content-type,text/plain | partial=truetrue"
      " | pipeTo=p,q | pull=0,1,2 | raw=raw | reqstream=up | strategy=17 | streamed=from stream | tee=1,2/1,2 | text=true | transform=A,B | unlocked=true | writable=x,y,closed"));
}


static std::string read_text_file(const char* path) {
  std::string text;
  if (FILE* f = fopen(path, "rb")) {
    int c;
    while ((c = fgetc(f)) != EOF) text.push_back(static_cast<char>(c));
    fclose(f);
  }
  return text;
}

// WebAssembly: tests/data/wasm_api.js runs in the page and in node alike; wasm_api.expected is what node printed. The runtime itself is tested in WasmTest.
static void test_wasm() {
  const std::string script = read_text_file("tests/data/wasm_api.js");
  std::string expected = read_text_file("tests/data/wasm_api.expected");
  CHECK(!script.empty() && !expected.empty());
  while (!expected.empty() && (expected.back() == '\n' || expected.back() == ' ')) expected.pop_back();
  std::string got = run_async(script.c_str(), "https://app.example/dir/page.html", nullptr, 4000);
  while (!got.empty() && (got.back() == '\n' || got.back() == ' ')) got.pop_back();
  if (got != expected) {
    // show the first line that differs
    size_t a = 0, b = 0;
    int line = 1;
    for (;;) {
      size_t ea = expected.find(" | ", a), eb = got.find(" | ", b);
      const std::string la = expected.substr(a, ea == std::string::npos ? std::string::npos : ea - a), lb = got.substr(b, eb == std::string::npos ? std::string::npos : eb - b);
      if (la != lb) { printf("wasm_api line %d:\n  node: %s\n  page: %s\n", line, la.c_str(), lb.c_str()); break; }
      if (ea == std::string::npos || eb == std::string::npos) break;
      a = ea + 3; b = eb + 3; ++line;
    }
  }
  CHECK(got == expected);
  // a module that never stops is stopped by the script budget, and one that recurses without end is a RangeError
  const std::string loop_script =
      "var m = new WebAssembly.Instance(new WebAssembly.Module(new Uint8Array([0,97,115,109,1,0,0,0, 1,4,1,96,0,0, 3,2,1,0, 7,5,1,1,102,0,0, 10,9,1,7,0,3,64,12,0,11,11])));\n"
      "console.log('before'); m.exports.f(); console.log('after');";
  const std::string looped = run_async(loop_script.c_str(), "https://app.example/dir/page.html", nullptr, 400);
  CHECK(looped.find("before") != std::string::npos && looped.find("after") == std::string::npos && looped.find("ran too long") != std::string::npos);
  const std::string recurse_script =
      "var m = new WebAssembly.Instance(new WebAssembly.Module(new Uint8Array([0,97,115,109,1,0,0,0, 1,4,1,96,0,0, 3,2,1,0, 7,5,1,1,102,0,0, 10,6,1,4,0,16,0,11])));\n"
      "try { m.exports.f(); } catch (e) { console.log(e.name + ' ' + (e instanceof RangeError)); }\n"
      "try { new WebAssembly.Memory({initial: 65536}); console.log('allocated'); } catch (e) { console.log(e.name); }\n"
      "var mem = new WebAssembly.Memory({initial: 1});\n"
      "var views = []; for (var i = 0; i < 50; i++) { mem.grow(1); views.push(mem.buffer.byteLength); }\n"
      "console.log(views[0] + ' ' + views[49]);";
  const std::string recursed = run_async(recurse_script.c_str(), "https://app.example/dir/page.html", nullptr, 400);
  CHECK(recursed.find("RangeError true") != std::string::npos);
  CHECK(recursed.find("allocated") == std::string::npos);
  CHECK(recursed.find("131072 3342336") != std::string::npos);
  // a worker has the WebAssembly object too (its own store: an instance made in the page is not shared)
  CHECK(async_is("var src = 'onmessage = function (e) { var i = new WebAssembly.Instance(new WebAssembly.Module(new Uint8Array(e.data))); postMessage([typeof WebAssembly, i.exports.add(20, 22), i.exports.add.length]); };';"
                 "var w = new Worker(URL.createObjectURL(new Blob([src])));"
                 "w.onmessage = function (e) { console.log(JSON.stringify(e.data)); w.terminate(); };"
                 "w.postMessage([0,97,115,109,1,0,0,0,1,7,1,96,2,127,127,1,127,3,2,1,0,7,7,1,3,97,100,100,0,0,10,9,1,7,0,32,0,32,1,106,11]);",
                 "[\"object\",42,2]", nullptr, "https://app.example/"));
}

// --- The Cache API and service workers ---------------------------------------------------------------------------------------------------

// Serves a file of the test site.
static void serve(FakeEnvironment& env, const char* path, const char* type, const std::string& body, uint32_t status = 200, const std::string& extra = std::string()) {
  env.net.answers[std::string("GET https://app.example") + path] = {status, std::string("Content-Type: ") + type + "\r\n" + extra, body};
}

// Lets the timers of a page run (the network and the workers with them) until none is waiting.
static void settle_page(Page& page, FakeEnvironment& env, int rounds) {
  for (int i = 0; i < rounds; ++i) {
    double due;
    if (!page.next_timer(&due)) {
      if (getenv("PROBE_HTML")) printf("settle: no timer after %d rounds (clock %llu)\n", i, static_cast<unsigned long long>(env.clock));
      break;
    }
    if (due > env.clock) env.clock = static_cast<uint64_t>(ceil(due));   // (up: a timer due at 1198.6 ms is not due at 1198)
    page.run_due_timers(env.clock);
  }
}

// One document after the other in the same browser (the same caches and service workers): each is loaded, runs its script and settles; what each logged is returned
// joined by " || ".
struct Visit {
  const char* address;
  std::string script;
  std::string head = std::string();   // extra markup for the head
  std::function<void(FakeEnvironment&)> before = nullptr;   // done before the document is opened
};
static std::string visits(const std::vector<Visit>& list, const std::function<void(FakeEnvironment&)>& setup = nullptr, const std::function<void(FakeEnvironment&)>& after = nullptr) {
  TestAllocator a;
  std::string out;
  {
    FakeEnvironment env(a);
    if (setup) setup(env);
    for (size_t v = 0; v < list.size(); ++v) {
      if (list[v].before) list[v].before(env);
      MediaEnvironment media;
      Page page(a, env, list[v].address, media, true);
      page.load((std::string("<html><head><title>T</title>") + list[v].head + "</head><body><script>" + list[v].script + "</script></body></html>").c_str());
      settle_page(page, env);
      std::string log(page.log().data(), page.log().size());
      if (!log.empty() && log.back() == '\n') log.pop_back();
      for (size_t p = 0; (p = log.find("\n", p)) != std::string::npos;) { log.replace(p, 1, " | "); p += 3; }
      if (v) out += " || ";
      out += log;
    }
    if (after) after(env);
  }
  if (a.live != 0) {
    printf("   leak (%d) in service worker test\n", a.live);
    ++g_failed;
  }
  return out;
}
static bool visits_are(const std::vector<Visit>& list, const std::string& expected, const std::function<void(FakeEnvironment&)>& setup = nullptr) {
  const std::string got = visits(list, setup);
  if (got != expected) {
    printf("   %s\n   logs     %s\n   expects  %s\n", list.empty() ? "" : list[0].script.c_str(), got.c_str(), expected.c_str());
    return false;
  }
  return true;
}

static void test_cache_api() {
  const std::string prelude = "var out = []; function log(x) { out.push(String(x)); } function done() { console.log(out.join(' ')); } "
                              "function fail(e) { log('ERR:' + (e && e.name ? e.name : e)); done(); } ";
  // put, match, the query options, keys, delete, storage-wide match
  CHECK(visits_are({{"https://app.example/dir/page.html", prelude +
      "var cache; caches.open('v1').then(function (c) { cache = c; log(c instanceof Cache); return c.put('/a', new Response('hello', { status: 200, headers: { 'X-A': '1' } })); })"
      ".then(function () { return cache.put('/b?q=1', new Response('bee', { status: 201, statusText: 'Made' })); })"
      ".then(function () { return cache.match('/a'); }).then(function (r) { log(r.status + ':' + r.headers.get('x-a') + ':' + r.type + ':[' + r.url + ']'); return r.text(); })"
      ".then(function (t) { log(t); return cache.match('/b'); }).then(function (r) { log(r); return cache.match('/b', { ignoreSearch: true }); })"
      ".then(function (r) { log(r.status + r.statusText); return cache.match(new Request('/b?q=1', { method: 'POST' })); }).then(function (r) { log(r); return cache.match(new Request('/b?q=1', { method: 'POST' }), { ignoreMethod: true }); })"
      ".then(function (r) { log(r.status); return cache.keys(); }).then(function (k) { log(k.map(function (x) { return x.method + ' ' + x.url; }).join()); return cache.matchAll(); })"
      ".then(function (l) { log(l.length); return cache.put('/a', new Response('again')); }).then(function () { return cache.keys(); }).then(function (k) { log('order ' + k.map(function (x) { return new URL(x.url).pathname; }).join()); return cache.delete('/a'); })"
      ".then(function (d) { log('deleted ' + d); return cache.delete('/a'); }).then(function (d) { log('deleted ' + d); return caches.keys(); }).then(function (n) { log(n.join()); return caches.match('/b?q=1'); })"
      ".then(function (r) { log('any ' + r.status); return caches.delete('v1'); }).then(function (d) { log('gone ' + d); return caches.has('v1'); }).then(function (h) { log('has ' + h); done(); }).catch(fail);"}},
      "true 200:1:default:[] hello undefined 201Made undefined 201 GET https://app.example/a,GET https://app.example/b?q=1 2 order /b,/a deleted true deleted false v1 any 201 gone true has false"));
  // Vary decides what matches; Vary: * cannot be stored; a request with another method, a 206, a used body and other schemes are refused
  CHECK(visits_are({{"https://app.example/dir/page.html", prelude +
      "var c; caches.open('v').then(function (x) { c = x; return c.put(new Request('/v', { headers: { 'Accept-Language': 'fr' } }), new Response('fr', { headers: { Vary: 'Accept-Language' } })); })"
      ".then(function () { return c.match(new Request('/v', { headers: { 'Accept-Language': 'fr' } })); }).then(function (r) { log(r && r.status); return c.match(new Request('/v', { headers: { 'Accept-Language': 'en' } })); })"
      ".then(function (r) { log(r); return c.match(new Request('/v'), { ignoreVary: true }); }).then(function (r) { log(r && r.status); return c.put('/s', new Response('x', { headers: { Vary: '*' } })); })"
      ".catch(function (e) { log(e.name); return c.put(new Request('/p', { method: 'POST', body: 'x' }), new Response('x')); }).catch(function (e) { log(e.name); var u = new Response('x'); return u.text().then(function () { return c.put('/u', u); }); })"
      ".catch(function (e) { log(e.name); return c.put('ftp://app.example/f', new Response('x')); }).catch(function (e) { log(e.name); return c.put('data:text/plain,hi', new Response('x')); }).catch(function (e) { log(e.name); return c.put('/x', 'not a response'); })"
      ".catch(function (e) { log(e.name); return c.add('/n'); }).catch(function (e) { log(e.name); return c.keys(); }).then(function (k) { log('keys ' + k.length); done(); }).catch(fail);"}},
      "200 undefined 200 TypeError TypeError TypeError TypeError TypeError TypeError TypeError keys 1"));
  // add / addAll fetch and store (all or nothing); duplicates are refused
  CHECK(visits_are({{"https://app.example/dir/page.html", prelude +
      "var c; caches.open('s').then(function (x) { c = x; return c.addAll(['/one', '/two']); }).then(function () { return c.keys(); }).then(function (k) { log('stored ' + k.length); return c.match('/two'); })"
      ".then(function (r) { return r.text(); }).then(function (t) { log(t); return c.addAll(['/three', '/missing']); }).catch(function (e) { log(e.name); return c.keys(); })"
      ".then(function (k) { log('after failure ' + k.length); return c.addAll(['/one', '/one']); }).catch(function (e) { log(e.name); return c.add('/missing'); }).catch(function (e) { log(e.name); return c.add('/three'); })"
      ".then(function () { return c.match('/three'); }).then(function (r) { log(r.headers.get('content-type')); done(); }).catch(fail);"}},
      "stored 2 b TypeError after failure 2 InvalidStateError TypeError text/plain",
      [](FakeEnvironment& env) {
        serve(env, "/one", "text/plain", "a");
        serve(env, "/two", "text/plain", "b");
        serve(env, "/three", "text/plain", "c");
      }));
  // binary bodies, opaque responses, and two documents (and an origin of their own) seeing the same caches
  CHECK(visits_are({{"https://app.example/dir/page.html", prelude +
      "caches.open('bin').then(function (c) { var bytes = new Uint8Array([0, 1, 200, 255, 13, 10]); return c.put('/bin', new Response(bytes, { headers: { 'Content-Type': 'application/octet-stream' } })); })"
      ".then(function () { return fetch('https://other.example/opaque', { mode: 'no-cors' }); }).then(function (r) { log(r.type + ':' + r.status); return caches.open('bin').then(function (c) { return c.put('https://other.example/opaque', r); }); })"
      ".then(function () { return caches.match('https://other.example/opaque'); }).then(function (r) { log(r.type + ':' + r.status); done(); }).catch(fail);"},
      {"https://app.example/other.html", prelude + "caches.match('/bin').then(function (r) { return r.arrayBuffer(); }).then(function (b) { var u = new Uint8Array(b), l = []; for (var i = 0; i < u.length; i++) l.push(u[i]); log(l.join(',')); return caches.keys(); }).then(function (n) { log(n.join()); done(); }).catch(fail);"},
      {"https://elsewhere.example/page.html", prelude + "caches.keys().then(function (n) { log('names ' + n.length); return caches.match('/bin'); }).then(function (r) { log(r); done(); }).catch(fail);"}},
      "opaque:0 opaque:0 || 0,1,200,255,13,10 bin || names 0 undefined",
      [](FakeEnvironment& env) { env.net.answers["GET https://other.example/opaque"] = {200, "Content-Type: text/plain\r\n", "secret"}; }));
  // the Storage API counts what the caches hold
  CHECK(async_is("var out = []; caches.open('q').then(function (c) { return c.put('/a', new Response(new Array(1001).join('x'))); }).then(function () { return navigator.storage.estimate(); })"
                 ".then(function (e) { console.log(e.usage >= 1000, e.usageDetails.caches >= 1000); });", "true true"));
  // the store itself: the quota, the limits, the order of the names, and what a clear takes away
  {
    TestAllocator a;
    {
      CacheStore store(a);
      bool over = false;
      CHECK(store.open("https://a.example", "one") && store.open("https://a.example", "two") && store.open("https://b.example", "one"));
      CacheStore::Entry big(a);
      big.method.assign("GET");
      big.url.assign("https://a.example/big");
      std::string chunk(40u << 20, 'x');
      big.body.assign(StringView(chunk.data(), chunk.size()));
      CHECK(store.write("https://a.example", "one", -1, static_cast<CacheStore::Entry&&>(big), &over) && !over);
      CacheStore::Entry again(a);
      again.method.assign("GET");
      again.url.assign("https://a.example/big2");
      again.body.assign(StringView(chunk.data(), chunk.size()));
      CHECK(!store.write("https://a.example", "two", -1, static_cast<CacheStore::Entry&&>(again), &over) && over);   // (80 MB do not fit in 64)
      CHECK(store.usage("https://a.example") > (40u << 20) && store.usage("https://b.example") == 0 && store.count("https://a.example", "two") == 0);
      List<String> names(a);
      store.names("https://a.example", &names);
      CHECK(names.count() == 2 && names[0].view().equals("one") && names[1].view().equals("two"));
      const uint64_t version = store.version();
      CHECK(store.remove("https://a.example", "one") && !store.remove("https://a.example", "one") && store.version() > version && store.usage("https://a.example") < 1000);
      store.clear_origin("https://a.example");
      CHECK(!store.has("https://a.example", "two") && store.has("https://b.example", "one"));
      store.clear_all();
      CHECK(!store.has("https://b.example", "one"));
    }
    CHECK(a.live == 0);
  }
}

static const char* const kSwPrelude = "var out = [], finished = false; function log(x) { out.push(String(x)); } function done() { finished = true; console.log(out.join(' ')); } "
                                      "setTimeout(function () { if (!finished) { out.push('(stuck)'); done(); } }, 20000); "
                                      "function fail(e) { log('ERR:' + (e && e.name ? e.name + ':' + e.message : e)); done(); } "
                                      "function wait(ms) { return new Promise(function (r) { setTimeout(r, ms); }); } ";

// A worker that caches a shell, takes over at once and answers some requests itself.
static const char* const kSwBasic =
    "var VERSION = 'v1';\n"
    "self.addEventListener('install', function (e) { e.waitUntil(caches.open(VERSION).then(function (c) { return c.put('/shell', new Response('shell-body')); }).then(function () { return self.skipWaiting(); })); });\n"
    "self.addEventListener('activate', function (e) { e.waitUntil(clients.claim()); });\n"
    "self.addEventListener('fetch', function (e) {\n"
    "  var u = new URL(e.request.url);\n"
    "  if (u.pathname === '/shell') e.respondWith(caches.match('/shell'));\n"
    "  else if (u.pathname === '/gen') e.respondWith(e.request.text().then(function (t) { return new Response([e.request.method, e.request.mode, e.request.destination, e.request.headers.get('x-a'), t, e.clientId !== '' ].join('|'), { status: 202, statusText: 'Gen', headers: { 'X-Gen': 'yes' } }); }));\n"
    "  else if (u.pathname === '/boom') e.respondWith(Promise.reject(new Error('x')));\n"
    "  else if (u.pathname === '/notresponse') e.respondWith(Promise.resolve('text'));\n"
    "  else if (u.pathname === '/redir') e.respondWith(Response.redirect('/shell', 302));\n"
    "  else if (u.pathname === '/net') e.respondWith(fetch(e.request).then(function (r) { return r.text(); }).then(function (t) { return new Response('wrapped(' + t + ')'); }));\n"
    "  else if (u.pathname === '/app.js') e.respondWith(new Response(\"console.log('script from the worker')\", { headers: { 'Content-Type': 'application/javascript' } }));\n"
    "  else if (u.pathname === '/late') e.respondWith(new Promise(function (r) { setTimeout(function () { r(new Response('late')); }, 300); }));\n"
    "  else if (u.pathname === '/swr') { e.respondWith(caches.open('swr').then(function (c) { return c.match(e.request).then(function (hit) { var net = fetch(e.request).then(function (r) { c.put(e.request, r.clone()); return r; }); e.waitUntil(net); return hit || net; }); })); }\n"
    "});\n"
    "self.addEventListener('sync', function (e) { e.waitUntil(clients.matchAll().then(function (l) { l.forEach(function (c) { c.postMessage('sync:' + e.tag); }); })); });\n"
    "self.addEventListener('message', function (e) {\n"
    "  if (e.data === 'skip') self.skipWaiting();\n"
    "  else if (e.data === 'ports') e.ports[0].postMessage({ got: 'port', source: e.source.type });\n"
    "  else if (e.data === 'clients') clients.matchAll().then(function (l) { e.source.postMessage('clients:' + l.length + ':' + (l[0] instanceof WindowClient) + ':' + l[0].frameType); });\n"
    "  else if (e.data === 'who') e.source.postMessage({ origin: e.origin, id: e.source.id === undefined, ports: e.ports.length });\n"
    "  else e.source.postMessage('echo:' + e.data);\n"
    "});\n";

static void site_basic(FakeEnvironment& env) {
  serve(env, "/sw.js", "application/javascript", kSwBasic);
  serve(env, "/net", "text/plain", "from-network");
  serve(env, "/plain", "text/plain", "plain-net");
  serve(env, "/swr", "text/plain", "swr-net");
}

// Pictures a service worker answers: a response it makes is of the page's origin (clean); an opaque answer to a CORS request fails it (the picture fires error);
// a CORS answer it passes on keeps the canvas clean.
static void test_service_worker_pictures() {
  const char* sw =
      "self.addEventListener('install', function () { self.skipWaiting(); }); self.addEventListener('activate', function (e) { e.waitUntil(clients.claim()); });\n"
      "self.addEventListener('fetch', function (e) {\n"
      "  var u = new URL(e.request.url);\n"
      "  if (u.pathname === '/made.png') e.respondWith(fetch('/same.png').then(function (r) { return r.arrayBuffer(); }).then(function (b) { return new Response(b, { headers: { 'Content-Type': 'image/png' } }); }));\n"
      "  else if (u.pathname === '/opaque.png') e.respondWith(fetch('https://cdn.other/plain.png', { mode: 'no-cors' }));\n"
      "  else if (u.pathname === '/cors.png') e.respondWith(fetch('https://cdn.other/open.png', { mode: 'cors' }));\n"
      "  else if (u.pathname === '/plain-opaque.png') e.respondWith(fetch('https://cdn.other/plain.png', { mode: 'no-cors' }));\n"
      "  else if (u.pathname === '/cached.png') e.respondWith(caches.open('pics').then(function (c) { return fetch('https://cdn.other/plain.png', { mode: 'no-cors' })\n"
      "    .then(function (r) { return c.put('https://cdn.other/plain.png', r); }).then(function () { return c.match('https://cdn.other/plain.png'); }); }));\n"
      "});\n";
  // (kSwPrelude's helpers without its timer for a stuck page: the pictures are fetched only when the page is drawn, and the clock must not run ahead to it)
  const std::string page = std::string("var out = []; function log(x) { out.push(String(x)); } function done() { console.log(out.join(' ')); } "
                                       "function fail(e) { log('ERR:' + (e && e.name ? e.name + ':' + e.message : e)); done(); } function wait(ms) { return new Promise(function (r) { setTimeout(r, ms); }); }\n") +
      "function clean(i) { var c = document.createElement('canvas'); c.width = 4; c.height = 4; var x = c.getContext('2d'); x.drawImage(i, 0, 0); try { x.getImageData(0, 0, 1, 1); return 'clean'; } catch (e) { return e.name; } }\n"
      "function picture(src, cors) { return new Promise(function (r) { var i = new Image(); if (cors) i.crossOrigin = cors; i.onload = function () { r(src + ' ' + clean(i)); }; i.onerror = function () { r(src + ' error'); }; i.src = src; document.body.appendChild(i); }); }\n"
      "navigator.serviceWorker.register('/sw.js').then(function () { return navigator.serviceWorker.ready; }).then(function () { return wait(20); })\n"
      ".then(function () { return picture('/made.png'); }).then(function (t) { log(t); return picture('/opaque.png', 'anonymous'); })\n"
      ".then(function (t) { log(t); return picture('/cors.png', 'anonymous'); }).then(function (t) { log(t); return picture('/plain-opaque.png'); })\n"
      ".then(function (t) { log(t); return picture('/cached.png'); }).then(function (t) { log(t); return fetch('https://cdn.other/plain.png', { mode: 'no-cors' }); })\n"
      // (the bytes of an opaque response stay out of the page's reach, from the network and from the cache)
      ".then(function (r) { return r.arrayBuffer().then(function (b) { log('read ' + b.byteLength + ' ' + r.type + ' ' + r.status); return caches.open('pics'); }); })\n"
      ".then(function (c) { return c.match('https://cdn.other/plain.png'); }).then(function (r) { return r.arrayBuffer().then(function (b) { log('cached ' + b.byteLength + ' ' + r.type); done(); }); }).catch(fail);";
  TestAllocator a;
  {
    FakeEnvironment env(a);
    const std::string green = make_picture(a, 4, 4, 0xFF00FF00u);
    serve(env, "/sw.js", "application/javascript", sw);
    serve(env, "/same.png", "image/png", green);
    env.net.answers["GET https://cdn.other/plain.png"] = {200, "Content-Type: image/png\r\n", green};
    env.net.answers["GET https://cdn.other/open.png"] = {200, "Content-Type: image/png\r\nAccess-Control-Allow-Origin: *\r\n", green};
    MediaEnvironment media;
    Page p(a, env, "https://app.example/dir/page.html", media, true);
    p.load(("<html><body><script>" + page + "</script></body></html>").c_str());
    HtmlDocument doc(a);
    for (int round = 0; round < 600 && page_log(p).empty(); ++round) {   // (the pictures are fetched when the page is drawn: before the clock goes on to the next timer)
      p.render(&doc);
      p.run_due_timers(static_cast<double>(env.clock));
      p.render(&doc);
      settle_page(p, env, 1);
    }
    const std::string got = page_log(p);
    const char* want = "/made.png clean /opaque.png error /cors.png clean /plain-opaque.png SecurityError /cached.png SecurityError read 0 opaque 0 cached 0 opaque";
    if (got != want) {
      printf("   service worker pictures logged: %s\n", got.c_str());
      for (const std::string& sent : env.net.sent) printf("     sent %s\n", sent.substr(0, sent.find('\n')).c_str());
      for (const std::string& f : env.fetched) printf("     fetched %s\n", f.c_str());
    }
    CHECK(got == want);
  }
  CHECK(a.live == 0);
}

static void test_service_workers() {
  // register, the states in order, ready, the controller, fetch events (a cached shell, a made response, a rejected promise, a bad answer, a redirect, the network), messages
  CHECK(visits_are({{"https://app.example/dir/page.html", std::string(kSwPrelude) +
      "var states = []; navigator.serviceWorker.addEventListener('controllerchange', function () { log('controllerchange:' + !!navigator.serviceWorker.controller); });\n"
      "log('before ' + navigator.serviceWorker.controller);\n"
      "navigator.serviceWorker.register('/sw.js').then(function (reg) {\n"
      "  var w = reg.installing; log('registered ' + reg.scope + ' ' + w.state + ' ' + w.scriptURL + ' ' + reg.updateViaCache + ' ' + (reg instanceof ServiceWorkerRegistration) + (w instanceof ServiceWorker));\n"
      "  w.addEventListener('statechange', function () { states.push(w.state); });\n"
      "  return navigator.serviceWorker.ready;\n"
      "}).then(function (reg) { return wait(50).then(function () { log('ready ' + reg.active.state + ' ' + states.join()); return fetch('/shell'); }); })\n"
      ".then(function (r) { return r.text(); }).then(function (t) { log('shell ' + t); return fetch('/gen', { method: 'POST', headers: { 'X-A': 'a' }, body: 'payload' }); })\n"
      ".then(function (r) { return r.text().then(function (t) { log('gen ' + r.status + r.statusText + ' ' + r.headers.get('x-gen') + ' ' + t); return fetch('/boom'); }); })\n"
      ".catch(function (e) { log('boom ' + e.name); return fetch('/notresponse'); }).catch(function (e) { log('notresponse ' + e.name); return fetch('/redir'); })\n"
      ".then(function (r) { return r.text().then(function (t) { log('redir ' + t + ' ' + r.redirected); return fetch('/plain'); }); }).then(function (r) { return r.text(); }).then(function (t) { log('passthrough ' + t); return fetch('/net'); })\n"
      ".then(function (r) { return r.text(); }).then(function (t) { log(t); return fetch('/late'); }).then(function (r) { return r.text(); }).then(function (t) { log(t); done(); }).catch(fail);\n"},
      },
      "before null registered https://app.example/ installing https://app.example/sw.js imports truetrue controllerchange:true ready activated installed,activating,activated shell shell-body gen 202Gen yes POST|cors||a|payload|true "
      "boom TypeError notresponse TypeError redir shell-body true passthrough plain-net wrapped(from-network) late",
      site_basic));

  const std::string register_basic = std::string(kSwPrelude) + "navigator.serviceWorker.register('/sw.js').then(function () { return navigator.serviceWorker.ready; }).then(function () { return wait(20); }).then(function () { log('registered'); done(); }).catch(fail);";
  // a document opened later is controlled from the start; scripts it names are answered by the worker; messages go to the worker and back (the ports too); the worker shares the caches
  CHECK(visits_are({{"https://app.example/dir/page.html", register_basic},
                    {"https://app.example/dir/page.html", std::string(kSwPrelude) +
      "var c = navigator.serviceWorker.controller; log((c instanceof ServiceWorker) + ' ' + c.state + ' ' + c.scriptURL);\n"
      "navigator.serviceWorker.addEventListener('message', function (e) { log('msg ' + (typeof e.data === 'string' ? e.data : JSON.stringify(e.data)) + ' ' + (e.source === c) + ' ' + e.origin); });\n"
      "navigator.serviceWorker.ready.then(function (reg) { log('ready ' + reg.active.state + ' ' + (reg.active === c)); c.postMessage('hello'); c.postMessage('clients'); c.postMessage('who');\n"
      "  var ch = new MessageChannel(); ch.port1.onmessage = function (e) { log('port ' + JSON.stringify(e.data)); }; c.postMessage('ports', [ch.port2]);\n"
      "  return wait(100); }).then(function () { return caches.match('/shell'); }).then(function (r) { return r.text(); }).then(function (t) { log('cache ' + t); return fetch('/gen'); })\n"
      ".then(function (r) { return r.text(); }).then(function (t) { log(t); done(); }).catch(fail);\n", "<script src=\"/app.js\"></script>"}},
      "registered || script from the worker | true activated https://app.example/sw.js ready activated true msg echo:hello true https://app.example msg clients:1:true:top-level true https://app.example "
      "msg {\"origin\":\"https://app.example\",\"id\":false,\"ports\":0} true https://app.example port {\"got\":\"port\",\"source\":\"window\"} cache shell-body GET|cors||||true",
      site_basic));

  // an update: a changed script installs next to the one in charge and waits; it takes over when it skips waiting
  const std::string v1 = "self.addEventListener('install', function () { }); self.addEventListener('activate', function (e) { e.waitUntil(clients.claim()); });"
                         "self.addEventListener('fetch', function (e) { if (new URL(e.request.url).pathname === '/version') e.respondWith(new Response('v1')); });"
                         "self.addEventListener('message', function (e) { if (e.data === 'skip') self.skipWaiting(); });";
  std::string v2 = v1;
  v2.replace(v2.find("'v1'"), 4, "'v2'");
  CHECK(visits_are({{"https://app.example/dir/page.html", std::string(kSwPrelude) +
      "navigator.serviceWorker.register('/sw.js').then(function () { return navigator.serviceWorker.ready; }).then(function () { return wait(20); }).then(function () { return fetch('/version'); })"
      ".then(function (r) { return r.text(); }).then(function (t) { log(t); done(); }).catch(fail);"},
      {"https://app.example/dir/page.html", std::string(kSwPrelude) +
      "var reg; navigator.serviceWorker.getRegistration().then(function (r) { reg = r; var found = 0; reg.addEventListener('updatefound', function () { found++; log('updatefound ' + reg.installing.state); });\n"
      "  return reg.update().then(function (same) { log('update ' + (same === reg) + ' found=' + found + ' installing=' + (reg.installing && reg.installing.state)); return wait(50); }); })\n"
      ".then(function () { log('waiting=' + (reg.waiting && reg.waiting.state) + ' active=' + reg.active.state + ' installing=' + reg.installing); return fetch('/version'); }).then(function (r) { return r.text(); })\n"
      ".then(function (t) { log('still ' + t); var changed = new Promise(function (r) { navigator.serviceWorker.addEventListener('controllerchange', r); }); reg.waiting.postMessage('skip'); return changed; })\n"
      ".then(function () { return wait(20); }).then(function () { log('now waiting=' + reg.waiting + ' active=' + reg.active.state); return fetch('/version'); }).then(function (r) { return r.text(); })\n"
      ".then(function (t) { log(t); return reg.update(); }).then(function () { log('same script: installing=' + reg.installing); done(); }).catch(fail);",
       "", [v2](FakeEnvironment& env) { serve(env, "/sw.js", "application/javascript", v2); }}},
      "v1 || updatefound installing update true found=1 installing=installing waiting=installed active=activated installing=null still v1 now waiting=null active=activated v2 same script: installing=null",
      [v1](FakeEnvironment& env) { serve(env, "/sw.js", "application/javascript", v1); }));

  // a worker with an interval (YouTube's listens to cookieStore, which polls): events are run to their end without running the interval ahead (it used to tick
  // some 25000 times for every fetch and move the worker's clock hours on)
  const std::string ticking = "var ticks = 0, born = Date.now(); setInterval(function () { ticks++; }, 250);"
                              "self.addEventListener('activate', function (e) { e.waitUntil(clients.claim()); });"
                              "self.addEventListener('fetch', function (e) { if (new URL(e.request.url).pathname === '/ticks') e.respondWith(new Promise(function (r) { setTimeout(function () { r(new Response(ticks + ' ' + (Date.now() - born < 60000))); }, 10); })); });";
  CHECK(visits_are({{"https://app.example/dir/page.html", std::string(kSwPrelude) +
      "navigator.serviceWorker.register('/sw.js').then(function () { return navigator.serviceWorker.ready; }).then(function () { return wait(20); }).then(function () { return fetch('/ticks'); })"
      ".then(function (r) { return r.text(); }).then(function (t) { var n = +t.split(' ')[0]; log((n < 40) + ' ' + t.split(' ')[1]); return fetch('/ticks'); })"
      ".then(function (r) { return r.text(); }).then(function (t) { var n = +t.split(' ')[0]; log((n < 40) + ' ' + t.split(' ')[1]); done(); }).catch(fail);"}},
      "true true true true",
      [ticking](FakeEnvironment& env) { serve(env, "/sw.js", "application/javascript", ticking); }));

  // what register() refuses
  CHECK(visits_are({{"https://app.example/dir/page.html", std::string(kSwPrelude) +
      "function attempt(url, options) { return navigator.serviceWorker.register(url, options).then(function () { return 'ok'; }, function (e) { return e.name; }); }\n"
      "attempt('/missing.js').then(function (r) { log('404 ' + r); return attempt('/html.js'); }).then(function (r) { log('mime ' + r); return attempt('/dir/sw.js', { scope: '/' }); })\n"
      ".then(function (r) { log('scope ' + r); return attempt('/dir/allowed.js', { scope: '/' }); }).then(function (r) { log('allowed ' + r); return attempt('https://other.example/sw.js'); })\n"
      ".then(function (r) { log('origin ' + r); return attempt('/syntax.js'); }).then(function (r) { log('syntax ' + r); return attempt('/throws.js'); }).then(function (r) { log('throws ' + r); return attempt('/imports.js'); })\n"
      ".then(function (r) { log('imports ' + r); return attempt('/dir/ok.js', { scope: '/dir/x/' }); }).then(function (r) { log('inner ' + r); return attempt('/dir/ok.js', { type: 'bogus' }); })\n"
      ".then(function (r) { log('type ' + r); return navigator.serviceWorker.getRegistrations(); }).then(function (l) { log(l.map(function (r) { return r.scope; }).join()); done(); }).catch(fail);"}},
      "404 TypeError mime SecurityError scope SecurityError allowed ok origin SecurityError syntax TypeError throws TypeError imports TypeError inner ok type TypeError https://app.example/,https://app.example/dir/x/",
      [](FakeEnvironment& env) {
        serve(env, "/html.js", "text/html", "x");
        serve(env, "/dir/sw.js", "application/javascript", "");
        serve(env, "/dir/allowed.js", "application/javascript", "", 200, "Service-Worker-Allowed: /\r\n");
        serve(env, "/syntax.js", "application/javascript", "function (");
        serve(env, "/throws.js", "application/javascript", "throw new Error('boom');");
        serve(env, "/imports.js", "application/javascript", "importScripts('/nothing.js');");
        serve(env, "/dir/ok.js", "application/javascript", "");
      }));
  // a page that is not in a secure context has no service workers; a local one has
  CHECK(visits_are({{"http://app.example/page.html", "console.log(typeof navigator.serviceWorker, isSecureContext)"}}, "undefined false"));
  CHECK(visits_are({{"http://localhost/page.html", "console.log(typeof navigator.serviceWorker, isSecureContext)"}}, "object true"));

  // a worker that fails to install is redundant and takes its registration along
  CHECK(visits_are({{"https://app.example/dir/page.html", std::string(kSwPrelude) +
      "navigator.serviceWorker.register('/sw.js').then(function (reg) { var w = reg.installing; var seen = []; w.addEventListener('statechange', function () { seen.push(w.state); });\n"
      "  return wait(100).then(function () { log(seen.join() + ' ' + reg.installing + ' ' + reg.waiting + ' ' + reg.active); return navigator.serviceWorker.getRegistration(); }); })\n"
      ".then(function (r) { log('registration ' + r); done(); }).catch(fail);"}},
      "redundant null null null registration undefined",
      [](FakeEnvironment& env) { serve(env, "/sw.js", "application/javascript", "self.addEventListener('install', function (e) { e.waitUntil(Promise.reject(new Error('no'))); });"); }));

  // unregister(): the registration is gone at once; the document it controls keeps its worker until it is closed; the next one is not controlled
  CHECK(visits_are({{"https://app.example/dir/page.html", register_basic},
                    {"https://app.example/dir/page.html", std::string(kSwPrelude) +
      "navigator.serviceWorker.getRegistration().then(function (reg) { return reg.unregister().then(function (b) { log('unregistered ' + b); return navigator.serviceWorker.getRegistration(); }); })\n"
      ".then(function (r) { log('now ' + r + ' controller ' + !!navigator.serviceWorker.controller); return fetch('/shell'); }).then(function (r) { return r.text(); }).then(function (t) { log(t); done(); }).catch(fail);"},
                    {"https://app.example/dir/page.html", std::string(kSwPrelude) +
      "log('controller ' + navigator.serviceWorker.controller); fetch('/shell').then(function (r) { log(r.status); return caches.match('/shell'); }).then(function (r) { return r.text(); }).then(function (t) { log('cache kept ' + t); done(); }).catch(fail);"}},
      "registered || unregistered true now undefined controller true shell-body || controller null 404 cache kept shell-body",
      site_basic));

  // scopes: the longest one that holds the address is in charge
  CHECK(visits_are({{"https://app.example/dir/page.html", std::string(kSwPrelude) +
      "var swa = \"self.addEventListener('install', function () { self.skipWaiting(); }); self.addEventListener('activate', function (e) { e.waitUntil(clients.claim()); }); self.addEventListener('fetch', function (e) { if (new URL(e.request.url).pathname === '/who') e.respondWith(new Response('%')); });\";\n"
      "Promise.all([navigator.serviceWorker.register('/a.js', { scope: '/' }), navigator.serviceWorker.register('/b.js', { scope: '/dir/' }), navigator.serviceWorker.register('/c.js', { scope: '/other/' })])\n"
      ".then(function () { return wait(100); }).then(function () { return Promise.all([navigator.serviceWorker.getRegistration(), navigator.serviceWorker.getRegistration('/other/x'), navigator.serviceWorker.getRegistration('/zzz'), navigator.serviceWorker.getRegistrations()]); })\n"
      ".then(function (r) { log(r[0].scope + ' ' + r[1].scope + ' ' + r[2].scope + ' ' + r[3].length + ' ' + r[0].active.scriptURL); done(); }).catch(fail);"},
      {"https://app.example/dir/page.html", std::string(kSwPrelude) + "fetch('/who').then(function (r) { return r.text(); }).then(function (t) { log('dir page: ' + t + ' ' + navigator.serviceWorker.controller.scriptURL); done(); });"},
      {"https://app.example/page.html", std::string(kSwPrelude) + "fetch('/who').then(function (r) { return r.text(); }).then(function (t) { log('root page: ' + t + ' ' + navigator.serviceWorker.controller.scriptURL); done(); });"},
      {"https://elsewhere.example/page.html", std::string(kSwPrelude) + "log(navigator.serviceWorker.controller); navigator.serviceWorker.getRegistrations().then(function (l) { log(l.length); done(); });"}},
      "https://app.example/dir/ https://app.example/other/ https://app.example/ 3 https://app.example/b.js || dir page: b https://app.example/b.js || root page: a https://app.example/a.js || null 0",
      [](FakeEnvironment& env) {
        const char* names[3] = {"a", "b", "c"};
        for (const char* n : names) {
          std::string body = "self.addEventListener('install', function () { self.skipWaiting(); }); self.addEventListener('activate', function (e) { e.waitUntil(clients.claim()); });"
                             "self.addEventListener('fetch', function (e) { if (new URL(e.request.url).pathname === '/who') e.respondWith(new Response('" + std::string(n) + "')); });";
          serve(env, (std::string("/") + n + ".js").c_str(), "application/javascript", body);
        }
      }));

  // stale-while-revalidate: the second answer comes from the cache and the cache is refreshed from the network after it went out (waitUntil)
  CHECK(visits_are({{"https://app.example/dir/page.html", register_basic},
                    {"https://app.example/dir/page.html", std::string(kSwPrelude) +
      "fetch('/swr').then(function (r) { return r.text(); }).then(function (t) { log(t); return fetch('/swr'); }).then(function (r) { return r.text(); }).then(function (t) { log(t); return wait(50); })"
      ".then(function () { return caches.open('swr'); }).then(function (c) { return c.match('/swr'); }).then(function (r) { return r.text(); }).then(function (t) { log('cached ' + t); done(); }).catch(fail);"}},
      "registered || swr-net swr-net cached swr-net",
      [](FakeEnvironment& env) { site_basic(env); }));
  {   // (how many times the network was asked: once for the first answer, once for the refresh behind the second)
    TestAllocator a;
    {
      FakeEnvironment env(a);
      site_basic(env);
      MediaEnvironment media;
      {
        Page page(a, env, "https://app.example/dir/page.html", media, true);
        page.load(("<html><body><script>" + std::string(kSwPrelude) + "navigator.serviceWorker.register('/sw.js').then(function () { return navigator.serviceWorker.ready; }).then(function () { return wait(20); }).then(function () { done(); });</script></body></html>").c_str());
        settle_page(page, env);
      }
      Page page(a, env, "https://app.example/dir/page.html", media, true);
      page.load(("<html><body><script>" + std::string(kSwPrelude) + "fetch('/swr').then(function (r) { return r.text(); }).then(function () { return fetch('/swr'); }).then(function (r) { return r.text(); }).then(function () { done(); });</script></body></html>").c_str());
      settle_page(page, env);
      int asked = 0;
      for (const std::string& s : env.net.sent)
        if (s.find("GET https://app.example/swr\n") == 0) ++asked;
      CHECK(asked == 2);
      // a navigation to an address in the scope is answered by the worker too, with no document asking
      FetchOptions options;
      options.url = "https://app.example/shell";
      options.mode = FetchOptions::Mode::Navigate;
      NetResponse response(a);
      CHECK(env.workers.controls("https://app.example/anything"));
      CHECK(env.workers.intercept(0, options, "document", true, &response) == ServiceWorkerHub::Intercept::Responded && response.status == 200 && StringView(response.body.view()).equals("shell-body"));
      options.url = "https://elsewhere.example/shell";
      CHECK(!env.workers.controls("https://elsewhere.example/shell") && env.workers.intercept(0, options, "document", true, &response) == ServiceWorkerHub::Intercept::Pass);
      // the hub saves what it keeps and a hub of another browser brings it back: the worker is active again and answers without having been fetched
      List<SavedRegistration> saved(a);
      env.workers.snapshot(&saved);
      CHECK(saved.count() == 1 && saved[0].scope.view().equals("https://app.example/") && saved[0].source.view().contains("addEventListener"));
      FakeEnvironment other(a);
      CHECK(other.workers.restore(static_cast<SavedRegistration&&>(saved[0])));
      Page restored(a, other, "https://app.example/dir/page.html", media, true);
      restored.load(("<html><body><script>" + std::string(kSwPrelude) + "log(!!navigator.serviceWorker.controller); fetch('/gen', { method: 'PUT', body: 'q' }).then(function (r) { return r.text(); }).then(function (t) { log(t); return navigator.serviceWorker.ready; })"
                     ".then(function (reg) { log(reg.active.state + ' ' + reg.scope); done(); }).catch(fail);</script></body></html>").c_str());
      settle_page(restored, other);
      std::string log(restored.log().data(), restored.log().size());
      CHECK(log == "true PUT|cors|||q|true activated https://app.example/\n");
      CHECK(other.net.sent.empty());   // (nothing was fetched: not the script, and the worker answered itself)
      // a Clear-Site-Data for the origin takes the registrations (and the caches) away
      other.workers.clear_origin("https://app.example");
      Page after(a, other, "https://app.example/dir/page.html", media, true);
      after.load(("<html><body><script>navigator.serviceWorker.getRegistrations().then(function (l) { console.log(l.length, !!navigator.serviceWorker.controller); });</script></body></html>"));
      settle_page(after, other);
      CHECK(std::string(after.log().data(), after.log().size()) == "0 false\n");
    }
    CHECK(a.live == 0);
  }

  {   // what the browser saved is read back with care: a truncated or damaged record never crashes the hub (it keeps what it can use)
    TestAllocator a;
    {
      FakeEnvironment env(a);
      const std::string imports = "https://app.example/one.js\n12\nvar one = 1;\nhttps://app.example/two.js\n9\nvar t = 2;";
      for (size_t cut = 0; cut <= imports.size(); ++cut) {
        SavedRegistration saved(a);
        saved.origin.assign("https://app.example");
        saved.scope.assign("https://app.example/");
        saved.script_url.assign("https://app.example/sw.js");
        saved.update_via_cache.assign("imports");
        saved.type.assign("classic");
        saved.source.assign("importScripts('https://app.example/one.js');");
        saved.imports.assign(StringView(imports.data(), cut));
        env.workers.restore(static_cast<SavedRegistration&&>(saved));
      }
      for (size_t at = 0; at < imports.size(); ++at)
        for (int bit = 0; bit < 8; bit += 3) {
          std::string flipped = imports;
          flipped[at] = static_cast<char>(flipped[at] ^ (1 << bit));
          SavedRegistration saved(a);
          saved.origin.assign("https://app.example");
          saved.scope.assign("https://app.example/x/");
          saved.script_url.assign("https://app.example/sw.js");
          saved.source.assign("1;");
          saved.imports.assign(StringView(flipped.data(), flipped.size()));
          env.workers.restore(static_cast<SavedRegistration&&>(saved));
        }
      List<SavedRegistration> kept(a);
      env.workers.snapshot(&kept);
      CHECK(kept.count() > 0 && kept.count() <= ServiceWorkerHub::kMaxRegistrations);
    }
    CHECK(a.live == 0);
  }

  // background sync fires the sync event; a worker that is idle is stopped and started again for the next event (its globals start over)
  CHECK(visits_are({{"https://app.example/dir/page.html", std::string(kSwPrelude) +
      "navigator.serviceWorker.addEventListener('message', function (e) { log('msg ' + e.data); });\n"
      "navigator.serviceWorker.register('/sw.js').then(function () { return navigator.serviceWorker.ready; }).then(function (reg) { return reg.sync.register('outbox').then(function () { return reg.sync.getTags(); }); })\n"
      ".then(function (tags) { log('tags ' + tags.join()); return wait(100); }).then(function () { return navigator.serviceWorker.ready; }).then(function (reg) { return reg.sync.getTags(); }).then(function (t) { log('left ' + t.length);\n"
      "  return reg0(); }).then(function () { done(); }).catch(fail);\n"
      "function reg0() { return navigator.serviceWorker.getRegistration().then(function (r) { return r.periodicSync.register('p').catch(function (e) { log('periodic ' + e.name); return r.pushManager.subscribe().catch(function (e2) { log('push ' + e2.name); return r.showNotification('x').catch(function (e3) { log('notify ' + e3.name); }); }); }); }); }"}},
      "tags outbox msg sync:outbox left 0 periodic NotAllowedError push NotAllowedError notify TypeError",
      site_basic));

  {   // Notifications and Push: permission, page notifications and their events, a worker's notifications and clicks, push subscriptions and delivery
    TestAllocator a;
    {
      FakeEnvironment env(a);
      env.prompt_answer = -1;   // (the user answers later)
      serve(env, "/sw.js", "application/javascript",
            "self.addEventListener('install', function () { self.skipWaiting(); }); self.addEventListener('activate', function (e) { e.waitUntil(clients.claim()); });\n"
            "self.addEventListener('push', function (e) { var t = e.data ? e.data.text() : '(none)'; e.waitUntil(self.registration.showNotification('pushed', { body: t, tag: 'p', data: { n: 7 } })); });\n"
            "self.addEventListener('notificationclick', function (e) { e.notification.close(); e.waitUntil(clients.matchAll().then(function (l) { l[0].postMessage('click:' + e.notification.title + ':' + e.notification.data.n + ':' + e.notification.body + ':' + e.action); })); });\n"
            "self.addEventListener('notificationclose', function (e) { e.waitUntil(clients.matchAll().then(function (l) { l[0].postMessage('close:' + e.notification.title); })); });\n"
            "self.addEventListener('pushsubscriptionchange', function (e) { e.waitUntil(clients.matchAll().then(function (l) { l[0].postMessage('change:' + !!e.oldSubscription + ':' + e.newSubscription); })); });");
      MediaEnvironment media;
      Page page(a, env, "https://app.example/dir/page.html", media, true);
      page.load(("<html><body><script>" + std::string(kSwPrelude) +
                 "finished = true; function log(x) { console.log(String(x)); } function emit() { }\n"
                 "navigator.serviceWorker.addEventListener('message', function (e) { log('msg ' + e.data); });\n"
                 "var statuses = []; navigator.permissions.query({ name: 'notifications' }).then(function (s) { s.onchange = function () { log('perm-change ' + s.state); }; log('query ' + s.state); });\n"
                 "log('start ' + Notification.permission);\n"
                 "var asked = Notification.requestPermission().then(function (p) { log('asked ' + p + ' ' + Notification.permission); });\n"
                 "var early = new Notification('early'); early.onerror = function () { log('early-error'); };\n"
                 "window.go = function () { navigator.serviceWorker.register('/sw.js').then(function () { return navigator.serviceWorker.ready; }).then(function (reg) { window.reg = reg;\n"
                 "  return reg.pushManager.permissionState({ userVisibleOnly: true }); }).then(function (st) { log('state ' + st);\n"
                 "  return window.reg.pushManager.subscribe({ userVisibleOnly: false }).catch(function (e) { log('uvo ' + e.name); return window.reg.pushManager.subscribe({ userVisibleOnly: true, applicationServerKey: 'nope' }).catch(function (e2) { log('key ' + e2.name); }); }); })\n"
                 ".then(function () { return window.reg.pushManager.getSubscription(); }).then(function (none) { log('sub ' + none); return window.reg.pushManager.subscribe({ userVisibleOnly: true }); })\n"
                 ".then(function (sub) { log('endpoint ' + sub.endpoint); log('keys ' + sub.getKey('p256dh').byteLength + ' ' + sub.getKey('auth').byteLength + ' ' + Object.keys(sub.toJSON().keys).join());\n"
                 "  return window.reg.pushManager.getSubscription().then(function (again) { log('same ' + (again.endpoint === sub.endpoint)); }); })\n"
                 ".then(function () { return window.reg.showNotification('Hello', { body: 'there', tag: 't1', data: { n: 3 }, requireInteraction: true, actions: [{ action: 'a', title: 'A' }] }); })\n"
                 ".then(function () { return window.reg.showNotification('Hello again', { tag: 't1' }); })\n"
                 ".then(function () { return window.reg.getNotifications(); }).then(function (l) { log('list ' + l.length + ' ' + l[0].title + ' ' + l[0].tag + ' ' + l[0].actions.length + ' ' + l[0].data); })\n"
                 ".then(function () { var n = new Notification('Page', { body: 'text', data: [1, 2] }); window.n = n; n.onshow = function () { log('show ' + n.title + ' ' + n.body + ' ' + n.data.length); }; n.onclick = function () { log('click'); }; n.onclose = function () { log('close'); };\n"
                 "  try { new Notification('x', { actions: [{ action: 'a', title: 'A' }] }); } catch (e) { log(e.name); } })\n"
                 ".then(emit).catch(fail); };\n"
                 "window.step_bye = function () { window.reg.showNotification('bye').then(function () { log('shown-bye'); emit(); }); };\n"
                 "window.step_unsub = function () { window.reg.pushManager.getSubscription().then(function (s) { return s.unsubscribe(); }).then(function (r) { log('unsub ' + r); return window.reg.pushManager.getSubscription(); })"
                 ".then(function (s) { log('after ' + s); return window.reg.pushManager.subscribe({ userVisibleOnly: true }); }).then(function (s) { log('endpoint2 ' + s.endpoint); emit(); }); };\n"
                 "window.step_act = function () { window.reg.showNotification('act', { data: { n: 9 }, actions: [{ action: 'archive', title: 'Archive' }, { action: 'later', title: 'Later' }, { action: 'extra', title: 'Extra' }] }).then(emit); };\n"
                 "window.step_final = function () { log('final ' + Notification.permission); emit(); };\n"
                 "</script></body></html>").c_str());
      settle_page(page, env);
      std::string log(page.log().data(), page.log().size());
      CHECK(log.find("start default") != std::string::npos && log.find("query prompt") != std::string::npos);
      CHECK(log.find("early-error") != std::string::npos && env.shown.empty() && env.prompts == 1);   // (no permission yet: nothing shown, and the user was asked once)
      CHECK(log.find("asked ") == std::string::npos);                                                 // (the answer is still awaited)
      env.workers.set_notification_permission("https://app.example", true);                            // (the user says yes)
      settle_page(page, env);
      page.call_global("go", nullptr, 0);
      settle_page(page, env);
      log.assign(page.log().data(), page.log().size());
      CHECK(log.find("perm-change granted") != std::string::npos && log.find("asked granted granted") != std::string::npos);
      CHECK(log.find("state granted") != std::string::npos && log.find("uvo NotAllowedError") != std::string::npos && log.find("key InvalidAccessError") != std::string::npos);
      CHECK(log.find("sub null") != std::string::npos && log.find("keys 65 16 p256dh,auth") != std::string::npos && log.find("same true") != std::string::npos);
      CHECK(log.find("list 1 Hello again t1 0 null") != std::string::npos);   // (the second one replaced the first)
      CHECK(log.find("InvalidAccessError") == std::string::npos || log.find("TypeError") != std::string::npos);
      CHECK(log.find("TypeError") != std::string::npos);                     // (actions on a notification of a page)
      CHECK(log.find("show Page text 2") != std::string::npos);
      CHECK(env.shown.size() == 3 && env.shown[0].title == "Hello" && env.shown[0].sticky && env.shown[1].title == "Hello again" && !env.shown[1].sticky && env.shown[2].title == "Page");
      CHECK(env.closed_numbers.size() == 1 && env.closed_numbers[0] == env.shown[0].number);   // (the replaced one went away)
      // a click on the page's notification: click, then close
      env.workers.notification_activated(env.shown[2].number);
      settle_page(page, env);
      log.assign(page.log().data(), page.log().size());
      CHECK(log.find("click\nclose") != std::string::npos);
      // the endpoint gets a message: the worker shows a notification, the click comes back to the worker
      const size_t at = log.find("endpoint ");
      CHECK(at != std::string::npos);
      const size_t end = log.find_first_of(" \n", at + 9);
      const std::string endpoint = log.substr(at + 9, end - at - 9);
      CHECK(!env.workers.push_deliver("https://push.example/none", "x", true));
      CHECK(env.workers.push_deliver(StringView(endpoint.data(), endpoint.size()), "hi there", true));
      CHECK(env.shown.size() == 4 && env.shown[3].title == "pushed" && env.shown[3].body == "hi there");
      CHECK(env.workers.push_deliver(StringView(endpoint.data(), endpoint.size()), "", false));
      CHECK(env.shown.size() == 5 && env.shown[4].body == "(none)" && env.closed_numbers.size() == 2);   // (the same tag: replaced)
      env.workers.notification_activated(env.shown[4].number);
      settle_page(page, env);
      env.workers.notification_closed(env.shown[3].number);   // (already replaced: nothing to tell)
      log.assign(page.log().data(), page.log().size());
      CHECK(log.find("msg click:pushed:7:(none):\n") != std::string::npos || log.find("msg click:pushed:7:(none): ") != std::string::npos);
      CHECK(log.find("msg close:") == std::string::npos);
      // a notice sent away by the user is a notificationclose for the worker
      page.call_global("step_bye", nullptr, 0);
      settle_page(page, env);
      CHECK(env.shown.size() == 6);
      env.workers.notification_closed(env.shown[5].number);
      settle_page(page, env);
      log.assign(page.log().data(), page.log().size());
      CHECK(log.find("msg close:bye") != std::string::npos);
      // a notice with buttons: they are handed to the browser, and a click on one names it in the event
      page.call_global("step_act", nullptr, 0);
      settle_page(page, env);
      CHECK(env.shown.size() == 7 && env.shown[6].title == "act" && env.shown[6].actions == "Archive\nLater");   // (at most two)
      env.workers.notification_activated(env.shown[6].number, 1);
      settle_page(page, env);
      log.assign(page.log().data(), page.log().size());
      CHECK(log.find("msg click:act:9::later") != std::string::npos);
      // unsubscribing, and the push service dropping a subscription
      page.call_global("step_unsub", nullptr, 0);
      settle_page(page, env);
      log.assign(page.log().data(), page.log().size());
      CHECK(log.find("unsub true") != std::string::npos && log.find("after null") != std::string::npos && log.find("endpoint2 ") != std::string::npos);
      CHECK(!env.workers.push_deliver(StringView(endpoint.data(), endpoint.size()), "old", true));   // (the old endpoint is dead)
      const size_t at2 = log.find("endpoint2 ");
      const std::string endpoint2 = log.substr(at2 + 10, log.find_first_of(" \n", at2 + 10) - at2 - 10);
      CHECK(endpoint2 != endpoint && env.workers.push_expire(StringView(endpoint2.data(), endpoint2.size())));
      settle_page(page, env);
      log.assign(page.log().data(), page.log().size());
      CHECK(log.find("msg change:true:null") != std::string::npos);
      CHECK(!env.workers.push_expire(StringView(endpoint2.data(), endpoint2.size())));
      // blocking the origin takes its notifications away
      const size_t open = env.shown.size() - env.closed_numbers.size();
      CHECK(open > 0);
      env.workers.set_notification_permission("https://app.example", false);
      CHECK(env.closed_numbers.size() >= env.shown.size() - 4);
      page.call_global("step_final", nullptr, 0);
      CHECK(std::string(page.log().data(), page.log().size()).find("final denied") != std::string::npos);
    }
    CHECK(a.live == 0);
  }

  {   // The push service: an application server sends encrypted, signed messages to the endpoint of a subscription
    using namespace browser;
    struct CountRandom final : crypto::IRandom {
      uint8_t n = 1;
      bool fill(ByteView out) override { for (uint64_t i = 0; i < out.size(); ++i) out[i] = n++; return true; }
    };
    // RFC 8291 appendix A: the message from the standard decrypts
    {
      TestAllocator a;
      ByteBuffer priv(a), pub(a), auth(a), body(a), plain(a);
      CHECK(base64url_decode("q1dXpw3UpT5VOmu_cf_v6ih07Aems3njxI-JWgLcM94", &priv) && base64url_decode("BCVxsr7N_eNgVRqvHtD0zTZsEc6-VV-JvLexhqUzORcxaOzi6-AYWXvTBHm4bjyPjs7Vd8pZGH6SRpkNtoIAiw4", &pub) &&
            base64url_decode("BTBZMqHH6r4Tts7J_aSIgg", &auth));
      CHECK(base64url_decode("DGv6ra1nlYgDCS1FRnbzlwAAEABBBP4z9KsN6nGRTbVYI_c7VJSPQTBtkgcy27mlmlMoZIIgDll6e3vCYLocInmYWAmS6TlzAC8wEqKK6PBru3jl7A_yl95bQpu6cVPTpK4Mqgkf1CXztLVBSt2Ks3oZwbuwXPXLWyouBWLVWGNWQexSgSxsj_Qulcy4a-fN", &body));
      CHECK(webpush_decrypt(priv.view().data(), pub.view(), auth.view(), body.view(), &plain));
      CHECK(std::string(reinterpret_cast<const char*>(plain.view().data()), plain.size()) == "When I grow up, I want to be a watermelon");
      // cut or changed, it never decrypts and never reads outside the body
      for (uint64_t cut = 0; cut < body.size(); ++cut) {
        ByteBuffer part(a);
        part.append(body.view().first(cut));
        CHECK(!webpush_decrypt(priv.view().data(), pub.view(), auth.view(), part.view(), &plain));
      }
      for (uint64_t at = 0; at < body.size(); ++at) {
        ByteBuffer flipped(a);
        flipped.append(body.view());
        flipped.writable_view()[at] ^= 0x10;
        CHECK(!webpush_decrypt(priv.view().data(), pub.view(), auth.view(), flipped.view(), &plain));
      }
      // several records
      uint8_t as_priv[32], salt[16];
      for (int i = 0; i < 32; ++i) as_priv[i] = static_cast<uint8_t>(0x11 + i);
      for (int i = 0; i < 16; ++i) salt[i] = static_cast<uint8_t>(i);
      std::string long_text(1000, 'x');
      CHECK(webpush_encrypt(pub.view(), auth.view(), ConstByteView(reinterpret_cast<const uint8_t*>(long_text.data()), long_text.size()), as_priv, ConstByteView(salt, 16), 200, &body));
      CHECK(webpush_decrypt(priv.view().data(), pub.view(), auth.view(), body.view(), &plain) && plain.size() == 1000);
    }
    TestAllocator a;
    {
      FakeEnvironment env(a);
      uint8_t vapid_priv[32], vapid_pub[65];
      for (int i = 0; i < 32; ++i) vapid_priv[i] = static_cast<uint8_t>(0x22 + i);
      CHECK(crypto::ec_public_key(crypto::EcCurve::P256, vapid_priv, vapid_pub));
      String vapid_text(a);
      base64url_encode(ConstByteView(vapid_pub, 65), &vapid_text);
      serve(env, "/sw.js", "application/javascript",
            "self.addEventListener('install', function () { self.skipWaiting(); }); self.addEventListener('activate', function (e) { e.waitUntil(clients.claim()); });\n"
            "self.addEventListener('push', function (e) { e.waitUntil(self.registration.showNotification('push', { body: e.data ? e.data.text() : '(none)' })); });");
      MediaEnvironment media;
      Page page(a, env, "https://app.example/dir/page.html", media, true);
      env.workers.set_notification_permission("https://app.example", true);
      page.load(("<html><body><script>" + std::string(kSwPrelude) +
                 "navigator.serviceWorker.register('/sw.js').then(function () { return navigator.serviceWorker.ready; }).then(function (reg) {\n"
                 "  return reg.pushManager.subscribe({ userVisibleOnly: true, applicationServerKey: '" + std::string(vapid_text.view().data(), vapid_text.size()) + "' }); })\n"
                 ".then(function (sub) { var k = sub.toJSON(); log('E ' + sub.endpoint + ' ' + k.keys.p256dh + ' ' + k.keys.auth + ' '); done(); }).catch(fail);</script></body></html>").c_str());
      settle_page(page, env);
      const std::string log(page.log().data(), page.log().size());
      CHECK(log.rfind("E https://push.theorycraft.invalid/wpush/v2/", 0) == 0);
      std::vector<std::string> parts;
      for (size_t from = 2, to; (to = log.find(' ', from)) != std::string::npos; from = to + 1) parts.push_back(log.substr(from, to - from));
      CHECK(parts.size() == 3);
      const std::string endpoint = parts[0];
      ByteBuffer ua_pub(a), auth(a), body(a);
      CHECK(base64url_decode(StringView(parts[1].data(), parts[1].size()), &ua_pub) && ua_pub.size() == 65 && ua_pub.view()[0] == 4 && crypto::ec_point_valid(crypto::EcCurve::P256, ua_pub.view()));   // (a real P-256 key)
      CHECK(base64url_decode(StringView(parts[2].data(), parts[2].size()), &auth) && auth.size() == 16);
      uint8_t as_priv[32], salt[16];
      for (int i = 0; i < 32; ++i) as_priv[i] = static_cast<uint8_t>(0x41 + i);
      for (int i = 0; i < 16; ++i) salt[i] = static_cast<uint8_t>(0xA0 + i);
      auto jwt = [&](const char* aud, uint64_t exp, bool good_signature) {
        String head(a), claims(a), signed_text(a);
        const char* h = "{\"typ\":\"JWT\",\"alg\":\"ES256\"}";
        std::string c = std::string("{\"aud\":\"") + aud + "\",\"exp\":" + std::to_string(exp) + ",\"sub\":\"mailto:ops@app.example\"}";
        base64url_encode(ConstByteView(reinterpret_cast<const uint8_t*>(h), strlen(h)), &head);
        base64url_encode(ConstByteView(reinterpret_cast<const uint8_t*>(c.data()), c.size()), &claims);
        signed_text.append(head.view());
        signed_text.append(".");
        signed_text.append(claims.view());
        uint8_t digest[32], sig[64];
        crypto::hash(crypto::HashKind::Sha256, ConstByteView(reinterpret_cast<const uint8_t*>(signed_text.view().data()), signed_text.size()), digest);
        CountRandom random;
        CHECK(crypto::ecdsa_sign(crypto::EcCurve::P256, vapid_priv, digest, 32, random, sig));
        if (!good_signature) sig[5] ^= 1;
        String sig_text(a);
        base64url_encode(ConstByteView(sig, 64), &sig_text);
        std::string out = "vapid t=" + std::string(signed_text.view().data(), signed_text.size()) + "." + std::string(sig_text.view().data(), sig_text.size()) + ", k=" + std::string(vapid_text.view().data(), vapid_text.size());
        return out;
      };
      const uint64_t now_s = env.now_ms() / 1000;
      auto post = [&](const std::string& url, const std::string& headers, ConstByteView data, const char* method = "POST") {
        FetchOptions o;
        o.method = method;
        o.url = StringView(url.data(), url.size());
        o.headers = StringView(headers.data(), headers.size());
        o.body = data;
        NetResponse r(a);
        env.workers.push_request(o, &r);
        return r.status;
      };
      const std::string plain = "hello push";
      CHECK(webpush_encrypt(ua_pub.view(), auth.view(), ConstByteView(reinterpret_cast<const uint8_t*>(plain.data()), plain.size()), as_priv, ConstByteView(salt, 16), 4096, &body));
      const std::string ok_headers = "TTL: 60\r\nContent-Encoding: aes128gcm\r\nUrgency: high\r\nTopic: news\r\nAuthorization: " + jwt("https://push.theorycraft.invalid", now_s + 3600, true) + "\r\n";
      CHECK(env.workers.push_handles(StringView(endpoint.data(), endpoint.size())) && !env.workers.push_handles("https://app.example/x"));
      CHECK(post(endpoint, ok_headers, body.view()) == 201);
      CHECK(env.shown.size() == 1 && env.shown[0].body == "hello push");
      CHECK(post(endpoint, "TTL: 0\r\nAuthorization: " + jwt("https://push.theorycraft.invalid", now_s + 60, true) + "\r\n", ConstByteView()) == 201);   // (no payload)
      CHECK(env.shown.size() == 2 && env.shown[1].body == "(none)");
      // what is refused, and how
      const std::string no_ttl = "Content-Encoding: aes128gcm\r\nAuthorization: " + jwt("https://push.theorycraft.invalid", now_s + 3600, true) + "\r\n";
      CHECK(post(endpoint, no_ttl, body.view()) == 400);
      CHECK(post(endpoint, "TTL: 60\r\nContent-Encoding: aes128gcm\r\n", body.view()) == 401);                                                         // (not signed)
      CHECK(post(endpoint, "TTL: 60\r\nContent-Encoding: aes128gcm\r\nAuthorization: " + jwt("https://push.theorycraft.invalid", now_s + 3600, false) + "\r\n", body.view()) == 403);
      CHECK(post(endpoint, "TTL: 60\r\nContent-Encoding: aes128gcm\r\nAuthorization: " + jwt("https://other.example", now_s + 3600, true) + "\r\n", body.view()) == 403);
      if (now_s) {
        CHECK(post(endpoint, "TTL: 60\r\nContent-Encoding: aes128gcm\r\nAuthorization: " + jwt("https://push.theorycraft.invalid", now_s - 1, true) + "\r\n", body.view()) == 403);        // expired
        CHECK(post(endpoint, "TTL: 60\r\nContent-Encoding: aes128gcm\r\nAuthorization: " + jwt("https://push.theorycraft.invalid", now_s + 3 * 86400, true) + "\r\n", body.view()) == 403);   // too long
      }
      const std::string auth_header = "Authorization: " + jwt("https://push.theorycraft.invalid", now_s + 3600, true) + "\r\n";
      CHECK(post(endpoint, "TTL: 60\r\nUrgency: now\r\n" + auth_header, ConstByteView()) == 400);
      CHECK(post(endpoint, "TTL: 60\r\nTopic: no spaces\r\n" + auth_header, ConstByteView()) == 400);
      CHECK(post(endpoint, "TTL: 60\r\n" + auth_header, body.view()) == 400);   // (a body without the content coding)
      CHECK(post(endpoint, "TTL: 60\r\nContent-Encoding: aes128gcm\r\n" + auth_header, ua_pub.view()) == 400);   // (not an encrypted message)
      ByteBuffer big(a);
      big.put_zeros(kWebPushMaxBody + 1);
      CHECK(post(endpoint, "TTL: 60\r\nContent-Encoding: aes128gcm\r\n" + auth_header, big.view()) == 413);
      CHECK(post(endpoint, "TTL: 60\r\n", ConstByteView(), "GET") == 405 && post(endpoint, "", ConstByteView(), "OPTIONS") == 204);
      CHECK(post("https://push.theorycraft.invalid/wpush/v2/nothing", ok_headers, body.view()) == 404 && post("https://push.theorycraft.invalid/other", ok_headers, body.view()) == 404);
      for (uint64_t cut = 1; cut < body.size(); cut += 7) {   // (a message cut anywhere is refused; the page is not shown anything)
        CHECK(post(endpoint, ok_headers, body.view().first(cut)) == 400);
      }
      for (uint64_t at = 0; at < body.size(); at += 5) {
        ByteBuffer flipped(a);
        flipped.append(body.view());
        flipped.writable_view()[at] ^= 0x04;
        CHECK(post(endpoint, ok_headers, flipped.view()) == 400);
      }
      CHECK(env.shown.size() == 2);
      // a message to a subscription that was given up: gone (a later document of the site gives it up: a Page holds one document)
      Page later(a, env, "https://app.example/dir/page.html", media, true);
      later.load(("<html><body><script>" + std::string(kSwPrelude) + "navigator.serviceWorker.ready.then(function (reg) { return reg.pushManager.getSubscription(); }).then(function (s) { return s.unsubscribe(); }).then(function (r) { log(r); done(); }).catch(fail);</script></body></html>").c_str());
      settle_page(later, env);
      CHECK(page_log(later) == "true");
      CHECK(post(endpoint, ok_headers, body.view()) == 410);
    }
    CHECK(a.live == 0);
  }

  // navigation preload: the worker's preloadResponse is the network answer for a navigation, with the header the page asked for
  CHECK(visits_are({{"https://app.example/dir/page.html", std::string(kSwPrelude) +
      "navigator.serviceWorker.register('/sw.js').then(function () { return navigator.serviceWorker.ready; }).then(function (reg) { var m = reg.navigationPreload;\n"
      "  return m.getState().then(function (s) { log(JSON.stringify(s)); return m.enable(); }).then(function () { return m.setHeaderValue('yes'); }).then(function () { return m.getState(); }); })\n"
      ".then(function (s) { log(JSON.stringify(s)); done(); }).catch(fail);"}},
      "{\"enabled\":false,\"headerValue\":\"true\"} {\"enabled\":true,\"headerValue\":\"yes\"}",
      [](FakeEnvironment& env) {
        serve(env, "/sw.js", "application/javascript",
              "self.addEventListener('install', function () { self.skipWaiting(); }); self.addEventListener('activate', function (e) { e.waitUntil(clients.claim()); });"
              "self.addEventListener('fetch', function (e) { e.respondWith(e.preloadResponse.then(function (r) { return r || fetch(e.request); })); });");
      }));
  {   // ...and a navigation does get a preload response and the header
    TestAllocator a;
    {
      FakeEnvironment env(a);
      serve(env, "/sw.js", "application/javascript",
            "self.addEventListener('install', function () { self.skipWaiting(); }); self.addEventListener('activate', function (e) { e.waitUntil(clients.claim()); });"
            "self.addEventListener('fetch', function (e) { e.respondWith(e.preloadResponse.then(function (r) { return r ? r.text().then(function (t) { return new Response('preloaded:' + t + ':' + e.request.mode + ':' + e.request.destination); }) : new Response('none'); })); });");
      serve(env, "/doc", "text/html", "network-document");
      MediaEnvironment media;
      Page page(a, env, "https://app.example/dir/page.html", media, true);
      page.load(("<html><body><script>" + std::string(kSwPrelude) + "navigator.serviceWorker.register('/sw.js').then(function () { return navigator.serviceWorker.ready; }).then(function (reg) { return reg.navigationPreload.enable(); }).then(function () { done(); });</script></body></html>").c_str());
      settle_page(page, env);
      FetchOptions options;
      options.url = "https://app.example/doc";
      options.mode = FetchOptions::Mode::Navigate;
      NetResponse response(a);
      CHECK(env.workers.intercept(0, options, "document", true, &response) == ServiceWorkerHub::Intercept::Responded && StringView(response.body.view()).equals("preloaded:network-document:navigate:document"));
      bool sent_header = false;
      for (const std::string& s : env.net.sent)
        if (s.find("GET https://app.example/doc") == 0 && s.find("service-worker-navigation-preload: true") != std::string::npos) sent_header = true;
      if (!sent_header) for (const std::string& s : env.net.sent) { std::string e; for (char c : s) { if (c == '\n') e += "\\n"; else if (c == '\r') e += "\\r"; else e += c; } printf("   sent: %s\n", e.c_str()); }
      CHECK(sent_header);
    }
    CHECK(a.live == 0);
  }
}

// WebRTC: the script interface over the real engine, two pages talking over an in-memory network.
static void run_pages(Page& a, FakeEnvironment& ea, Page& b, FakeEnvironment& eb, FakeWire& wire, uint32_t ms) {
  for (uint32_t t = 0; t < ms; t += 5) {
    wire.now += 5;
    ea.clock = eb.clock = wire.now;
    a.run_due_timers(ea.clock);
    b.run_due_timers(eb.clock);
  }
}

static std::string between(const std::string& log, const std::string& from) {
  const size_t at = log.find(from);
  if (at == std::string::npos) return "";
  const size_t start = at + from.size(), end = log.find('\n', start);
  return log.substr(start, end == std::string::npos ? std::string::npos : end - start);
}

static void test_webrtc() {
  TestAllocator a;
  {   // the interface without a peer: checks, states, errors
    FakeWire wire;
    wire.alloc = &a;
    FakeEnvironment env(a);
    env.clock = wire.now = 1700000000000ull;
    env.enable_rtc(wire, a, Ipv4Address::make(192, 168, 1, 10), 1);
    MediaEnvironment media;
    Page page(a, env, "https://app.example/page.html", media, true);
    page.load(
        "<html><body><script>"
        "var out = []; function log(x) { console.log(String(x)); }\n"
        "log('types ' + [typeof RTCPeerConnection, typeof RTCDataChannel, typeof RTCSessionDescription, typeof RTCIceCandidate, typeof RTCStatsReport].join());\n"
        "var pc = new RTCPeerConnection({ iceServers: [{ urls: ['stun:stun.test:3478', 'turn:turn.test'] }] });\n"
        "log('initial ' + [pc.signalingState, pc.connectionState, pc.iceConnectionState, pc.iceGatheringState, pc.localDescription, pc.remoteDescription, pc.canTrickleIceCandidates, pc.sctp].join());\n"
        "try { new RTCPeerConnection({ iceServers: [{ urls: 'http://x' }] }); } catch (e) { log('bad url ' + e.name); }\n"
        "try { new RTCSessionDescription({ type: 'bogus' }); } catch (e) { log('bad type ' + e.name); }\n"
        "try { new RTCIceCandidate({ candidate: 'x' }); } catch (e) { log('bad cand ' + e.name); }\n"
        "var c = new RTCIceCandidate({ candidate: 'candidate:1 1 udp 2113937151 192.168.1.5 50000 typ srflx raddr 10.0.0.1 rport 4000', sdpMid: '0', sdpMLineIndex: 0 });\n"
        "log('cand ' + [c.foundation, c.component, c.protocol, c.priority, c.address, c.port, c.type, c.relatedAddress, c.relatedPort].join());\n"
        "var dc = pc.createDataChannel('chat', { protocol: 'p', ordered: false, maxRetransmits: 3 });\n"
        "log('channel ' + [dc.label, dc.protocol, dc.ordered, dc.maxRetransmits, dc.maxPacketLifeTime, dc.negotiated, dc.id, dc.readyState, dc.bufferedAmount, dc.binaryType].join());\n"
        "try { pc.createDataChannel('x', { maxRetransmits: 1, maxPacketLifeTime: 1 }); } catch (e) { log('both ' + e.name); }\n"
        "try { pc.createDataChannel('x', { negotiated: true }); } catch (e) { log('no id ' + e.name); }\n"
        "try { dc.send('x'); } catch (e) { log('send early ' + e.name); }\n"
        "try { dc.binaryType = 'text'; } catch (e) { log('binaryType ' + e.name); }\n"
        "pc.onnegotiationneeded = function () { log('negotiationneeded'); };\n"
        "pc.onsignalingstatechange = function () { log('signaling ' + pc.signalingState); };\n"
        "pc.createOffer().then(function (o) { log('offer ' + o.type + ' ' + (o instanceof RTCSessionDescription) + ' ' + o.sdp.indexOf('m=application') + ' ' + /a=fingerprint:sha-256 ([0-9A-F]{2}:){31}[0-9A-F]{2}/.test(o.sdp));\n"
        "  return pc.setRemoteDescription({ type: 'answer', sdp: 'v=0' }).catch(function (e) { log('early answer ' + e.name); return pc.setLocalDescription(o); }); })\n"
        "  .then(function () { log('local ' + pc.signalingState + ' ' + pc.localDescription.type + ' ' + (pc.pendingLocalDescription !== null) + ' ' + (pc.currentLocalDescription === null)); return pc.getStats(); })\n"
        "  .then(function (r) { var types = []; r.forEach(function (v) { types.push(v.type); }); log('stats ' + (r instanceof RTCStatsReport) + ' ' + types.join()); pc.close(); log('closed ' + pc.signalingState + ' ' + pc.connectionState + ' ' + dc.readyState); return pc.createOffer(); })\n"
        "  .catch(function (e) { log('after close ' + e.name); });\n"
        "try { pc.addTrack({}); } catch (e) { log('addTrack ' + e.name); }\n"
        "</script></body></html>");
    for (int i = 0; i < 100; ++i) {
      wire.now += 10;
      env.clock = wire.now;
      page.run_due_timers(env.clock);
    }
    const std::string log(page.log().data(), page.log().size());
    CHECK(log.find("types function,function,function,function,function") != std::string::npos);
    CHECK(log.find("initial stable,new,new,new,,,,") != std::string::npos);
    CHECK(log.find("bad url SyntaxError") != std::string::npos && log.find("bad type TypeError") != std::string::npos && log.find("bad cand TypeError") != std::string::npos);
    CHECK(log.find("cand 1,rtp,udp,2113937151,192.168.1.5,50000,srflx,10.0.0.1,4000") != std::string::npos);
    CHECK(log.find("channel chat,p,false,3,,false,,connecting,0,blob") != std::string::npos);
    CHECK(log.find("both SyntaxError") != std::string::npos && log.find("no id TypeError") != std::string::npos && log.find("send early InvalidStateError") != std::string::npos && log.find("binaryType SyntaxError") != std::string::npos);
    CHECK(log.find("negotiationneeded") != std::string::npos);
    CHECK(log.find("offer offer true") != std::string::npos && log.find("early answer InvalidStateError") != std::string::npos);
    CHECK(log.find("local have-local-offer offer true true") != std::string::npos);
    CHECK(log.find("stats true peer-connection,transport,data-channel") != std::string::npos);
    CHECK(log.find("closed closed closed closed") != std::string::npos && log.find("after close InvalidStateError") != std::string::npos && log.find("addTrack TypeError") != std::string::npos);
  }
  {   // two pages: offer, answer, a data channel with text and binary messages
    FakeWire wire;
    wire.alloc = &a;
    FakeEnvironment ea(a), eb(a);
    ea.clock = eb.clock = wire.now = 1700000000000ull;
    ea.enable_rtc(wire, a, Ipv4Address::make(192, 168, 1, 10), 1);
    eb.enable_rtc(wire, a, Ipv4Address::make(192, 168, 1, 20), 2);
    MediaEnvironment media;
    Page pa(a, ea, "https://a.example/page.html", media, true), pb(a, eb, "https://b.example/page.html", media, true);
    pa.load(
        "<html><body><script>"
        "function log(x) { console.log(String(x)); }\n"
        "var pc = new RTCPeerConnection(), dc = pc.createDataChannel('chat');\n"
        "function gathered() { return new Promise(function (r) { if (pc.iceGatheringState === 'complete') r(); else pc.onicegatheringstatechange = function () { if (pc.iceGatheringState === 'complete') r(); }; }); }\n"
        "dc.binaryType = 'arraybuffer';\n"
        "dc.onopen = function () { log('A open ' + dc.readyState + ' ' + (dc.id !== null)); dc.send('hello from A'); dc.send(new Uint8Array([9, 8, 7])); dc.bufferedAmountLowThreshold = 0; };\n"
        "dc.onmessage = function (e) { log('A got ' + (typeof e.data === 'string' ? e.data : 'bytes ' + (function (u) { var t = []; for (var i = 0; i < u.length; i++) t.push(u[i]); return t.join('-'); }(new Uint8Array(e.data))))); };\n"
        "dc.onclose = function () { log('A channel closed'); };\n"
        "pc.onconnectionstatechange = function () { log('A connection ' + pc.connectionState); };\n"
        "pc.oniceconnectionstatechange = function () { log('A ice ' + pc.iceConnectionState); };\n"
        "window.start = function () { return pc.createOffer().then(function (o) { return pc.setLocalDescription(o); }).then(gathered).then(function () { console.log('OFFER:' + JSON.stringify(pc.localDescription)); }); };\n"
        "window.finish = function (answer) { return pc.setRemoteDescription(JSON.parse(answer)); };\n"
        "window.stats = function () { return pc.getStats().then(function (r) { var o = []; r.forEach(function (v) { if (v.type === 'data-channel') o.push(v.label + ':' + v.state + ':' + v.messagesSent + ':' + v.messagesReceived); if (v.type === 'candidate-pair') o.push('pair:' + v.state); }); log('A stats ' + o.join()); }); };\n"
        "window.closeChannel = function () { dc.close(); log('A closing ' + dc.readyState); };\n"
        "</script></body></html>");
    pb.load(
        "<html><body><script>"
        "function log(x) { console.log(String(x)); }\n"
        "var pc = new RTCPeerConnection(), channel = null;\n"
        "function gathered() { return new Promise(function (r) { if (pc.iceGatheringState === 'complete') r(); else pc.onicegatheringstatechange = function () { if (pc.iceGatheringState === 'complete') r(); }; }); }\n"
        "pc.ondatachannel = function (e) { channel = e.channel; log('B channel ' + channel.label + ' ' + channel.readyState); channel.binaryType = 'arraybuffer';\n"
        "  channel.onmessage = function (m) { if (typeof m.data === 'string') { log('B got ' + m.data); channel.send('echo: ' + m.data); } else { log('B got bytes ' + new Uint8Array(m.data).length); channel.send(m.data); } };\n"
        "  channel.onclose = function () { log('B channel closed'); }; };\n"
        "pc.onconnectionstatechange = function () { log('B connection ' + pc.connectionState); };\n"
        "window.accept = function (offer) { return pc.setRemoteDescription(JSON.parse(offer)).then(function () { return pc.createAnswer(); }).then(function (a) { return pc.setLocalDescription(a); }).then(gathered).then(function () { console.log('ANSWER:' + JSON.stringify(pc.localDescription)); }); };\n"
        "</script></body></html>");
    pa.call_global("start", nullptr, 0);
    run_pages(pa, ea, pb, eb, wire, 1000);
    std::string offer = between(std::string(pa.log().data(), pa.log().size()), "OFFER:");
    CHECK(offer.find("webrtc-datachannel") != std::string::npos && offer.find("a=candidate:") != std::string::npos);
    DomBindings::HookArg arg = DomBindings::HookArg::of(StringView(offer.data(), offer.size()));
    pb.call_global("accept", &arg, 1);
    run_pages(pa, ea, pb, eb, wire, 1000);
    std::string answer = between(std::string(pb.log().data(), pb.log().size()), "ANSWER:");
    CHECK(answer.find("a=setup:active") != std::string::npos);
    arg = DomBindings::HookArg::of(StringView(answer.data(), answer.size()));
    pa.call_global("finish", &arg, 1);
    run_pages(pa, ea, pb, eb, wire, 4000);
    std::string la(pa.log().data(), pa.log().size()), lb(pb.log().data(), pb.log().size());
    CHECK(la.find("A open open true") != std::string::npos && la.find("A connection connected") != std::string::npos && la.find("A ice completed") != std::string::npos);
    CHECK(lb.find("B channel chat open") != std::string::npos && lb.find("B connection connected") != std::string::npos);
    CHECK(lb.find("B got hello from A") != std::string::npos && lb.find("B got bytes 3") != std::string::npos);
    CHECK(la.find("A got echo: hello from A") != std::string::npos && la.find("A got bytes 9-8-7") != std::string::npos);
    pa.call_global("stats", nullptr, 0);
    run_pages(pa, ea, pb, eb, wire, 50);
    pa.call_global("closeChannel", nullptr, 0);
    run_pages(pa, ea, pb, eb, wire, 2000);
    la.assign(pa.log().data(), pa.log().size());
    lb.assign(pb.log().data(), pb.log().size());
    CHECK(la.find("A stats pair:succeeded,chat:open:2:2") != std::string::npos);
    CHECK(la.find("A closing closing") != std::string::npos && la.find("A channel closed") != std::string::npos && lb.find("B channel closed") != std::string::npos);
  }
  {   // audio: getUserMedia, addTrack, ontrack, srcObject
    FakeWire wire;
    wire.alloc = &a;
    FakeEnvironment ea(a), eb(a);
    ea.clock = eb.clock = wire.now = 1700000000000ull;
    ea.enable_rtc(wire, a, Ipv4Address::make(192, 168, 1, 10), 1);
    eb.enable_rtc(wire, a, Ipv4Address::make(192, 168, 1, 20), 2);
    MediaEnvironment media;
    Page pa(a, ea, "https://a.example/page.html", media, true), pb(a, eb, "https://b.example/page.html", media, true);
    ea.rtc_devices->permission = -1;   // (the user has not decided: the page waits)
    pa.load(
        "<html><body><script>"
        "function log(x) { console.log(String(x)); }\n"
        "var pc = new RTCPeerConnection(), stream = null;\n"
        "function gathered() { return new Promise(function (r) { if (pc.iceGatheringState === 'complete') r(); else pc.onicegatheringstatechange = function () { if (pc.iceGatheringState === 'complete') r(); }; }); }\n"
        "navigator.mediaDevices.getUserMedia({ video: true }).catch(function (e) { log('video ' + e.name); });\n"
        "navigator.mediaDevices.getUserMedia({}).catch(function (e) { log('nothing ' + e.name); });\n"
        "navigator.mediaDevices.enumerateDevices().then(function (l) { log('devices ' + l.map(function (d) { return d.kind + ':' + d.label; }).join()); });\n"
        "navigator.permissions.query({ name: 'microphone' }).then(function (s) { log('permission ' + s.state); });\n"
        "navigator.mediaDevices.getUserMedia({ audio: true }).then(function (s) { stream = s; var t = s.getAudioTracks()[0];\n"
        "  log('gum ' + s.getTracks().length + ' ' + s.active + ' ' + t.kind + ' ' + t.readyState + ' ' + t.enabled + ' ' + t.label + ' ' + (t instanceof MediaStreamTrack));\n"
        "  var sender = pc.addTrack(t, s); log('sender ' + (sender.track === t) + ' ' + pc.getSenders().length + ' ' + pc.getTransceivers()[0].direction);\n"
        "  try { pc.addTrack(t, s); } catch (e) { log('twice ' + e.name); } });\n"
        "pc.ontrack = function (e) { log('A track ' + e.track.kind + ' ' + e.streams[0].id); };\n"
        "pc.onconnectionstatechange = function () { log('A connection ' + pc.connectionState); };\n"
        "window.start = function () { return pc.createOffer().then(function (o) { return pc.setLocalDescription(o); }).then(gathered).then(function () { console.log('OFFER:' + JSON.stringify(pc.localDescription)); }); };\n"
        "window.finish = function (answer) { return pc.setRemoteDescription(JSON.parse(answer)); };\n"
        "window.mute = function () { stream.getAudioTracks()[0].enabled = false; log('muted ' + stream.getAudioTracks()[0].enabled); };\n"
        "window.stop = function () { var t = stream.getAudioTracks()[0]; t.stop(); log('stopped ' + t.readyState + ' ' + stream.active); pc.removeTrack(pc.getSenders()[0]); log('removed ' + (pc.getSenders()[0].track === null)); };\n"
        "</script></body></html>");
    pb.load(
        "<html><body><audio id=out></audio><script>"
        "function log(x) { console.log(String(x)); }\n"
        "var pc = new RTCPeerConnection(), got = null;\n"
        "function gathered() { return new Promise(function (r) { if (pc.iceGatheringState === 'complete') r(); else pc.onicegatheringstatechange = function () { if (pc.iceGatheringState === 'complete') r(); }; }); }\n"
        "pc.ontrack = function (e) { got = e; var t = e.track; log('B track ' + t.kind + ' ' + t.readyState + ' ' + t.muted + ' ' + e.streams.length + ' ' + e.transceiver.direction + ' ' + (e.receiver.track === t));\n"
        "  t.onunmute = function () { log('B unmute'); }; document.getElementById('out').srcObject = e.streams[0]; log('srcObject ' + (document.getElementById('out').srcObject === e.streams[0])); };\n"
        "pc.onconnectionstatechange = function () { log('B connection ' + pc.connectionState); };\n"
        "window.accept = function (offer) { return pc.setRemoteDescription(JSON.parse(offer)).then(function () { return pc.createAnswer(); }).then(function (a) { return pc.setLocalDescription(a); }).then(gathered).then(function () { console.log('ANSWER:' + JSON.stringify(pc.localDescription)); }); };\n"
        "window.info = function () { var t = pc.getTransceivers()[0]; log('B info ' + pc.getTransceivers().length + ' ' + t.direction + ' ' + t.currentDirection + ' ' + t.mid + ' ' + pc.getReceivers().length + ' ' + got.track.muted); };\n"
        "window.detach = function () { document.getElementById('out').srcObject = null; log('detached ' + document.getElementById('out').srcObject); };\n"
        "</script></body></html>");
    run_pages(pa, ea, pb, eb, wire, 600);
    std::string la(pa.log().data(), pa.log().size());
    CHECK(la.find("video NotFoundError") != std::string::npos && la.find("nothing TypeError") != std::string::npos && la.find("gum ") == std::string::npos);   // (still waiting for the user)
    CHECK(la.find("devices audioinput:,audiooutput:") != std::string::npos && la.find("permission prompt") != std::string::npos);
    run_pages(pa, ea, pb, eb, wire, 2000);
    la.assign(pa.log().data(), pa.log().size());
    CHECK(la.find("gum 1 true audio live true Microphone true") != std::string::npos && la.find("sender true 1 sendrecv") != std::string::npos && la.find("twice InvalidAccessError") != std::string::npos);
    pa.call_global("start", nullptr, 0);
    run_pages(pa, ea, pb, eb, wire, 1000);
    std::string offer = between(std::string(pa.log().data(), pa.log().size()), "OFFER:");
    CHECK(offer.find("m=audio 9 UDP/TLS/RTP/SAVPF 0 8") != std::string::npos && offer.find("a=sendrecv") != std::string::npos);
    DomBindings::HookArg arg = DomBindings::HookArg::of(StringView(offer.data(), offer.size()));
    pb.call_global("accept", &arg, 1);
    run_pages(pa, ea, pb, eb, wire, 1000);
    std::string lb(pb.log().data(), pb.log().size());
    CHECK(lb.find("B track audio live true 1 recvonly true") != std::string::npos && lb.find("srcObject true") != std::string::npos);
    std::string answer = between(lb, "ANSWER:");
    CHECK(answer.find("a=recvonly") != std::string::npos && answer.find("m=audio 9 UDP/TLS/RTP/SAVPF 0\\r\\n") != std::string::npos);
    arg = DomBindings::HookArg::of(StringView(answer.data(), answer.size()));
    pa.call_global("finish", &arg, 1);
    run_pages(pa, ea, pb, eb, wire, 3000);
    la.assign(pa.log().data(), pa.log().size());
    lb.assign(pb.log().data(), pb.log().size());
    CHECK(la.find("A connection connected") != std::string::npos && lb.find("B connection connected") != std::string::npos && lb.find("B unmute") != std::string::npos);
    const std::vector<int16_t>& heard = eb.rtc_devices->heard;   // B's speaker: A's tone (440 Hz)
    CHECK(heard.size() > 16000);
    if (heard.size() > 16000) {
      size_t n = 0;
      for (size_t i = 8001; i < 16000; ++i) n += (heard[i - 1] < 0) != (heard[i] < 0);
      CHECK(n > 840 && n < 920);   // (880 crossings a second for 440 Hz)
    }
    CHECK(ea.rtc_devices->heard.empty());   // (nothing plays on A)
    pb.call_global("info", nullptr, 0);
    pa.call_global("mute", nullptr, 0);
    run_pages(pa, ea, pb, eb, wire, 500);
    lb.assign(pb.log().data(), pb.log().size());
    CHECK(lb.find("B info 1 recvonly recvonly 0 1 false") != std::string::npos);
    const size_t before = heard.size();
    int loud = 0;
    run_pages(pa, ea, pb, eb, wire, 1000);
    for (size_t i = before; i < heard.size(); ++i) loud += heard[i] > 100 || heard[i] < -100;
    CHECK(heard.size() > before + 6000 && loud == 0);   // (a disabled track sends silence)
    pb.call_global("detach", nullptr, 0);
    pa.call_global("stop", nullptr, 0);
    run_pages(pa, ea, pb, eb, wire, 500);
    la.assign(pa.log().data(), pa.log().size());
    lb.assign(pb.log().data(), pb.log().size());
    CHECK(la.find("stopped ended false") != std::string::npos && la.find("removed true") != std::string::npos && lb.find("detached null") != std::string::npos);
  }
  {   // the user says no
    FakeWire wire;
    wire.alloc = &a;
    FakeEnvironment env(a);
    env.clock = wire.now = 1700000000000ull;
    env.enable_rtc(wire, a, Ipv4Address::make(192, 168, 1, 10), 1);
    env.rtc_devices->permission = 0;
    MediaEnvironment media;
    Page page(a, env, "https://app.example/page.html", media, true);
    page.load("<html><body><script>navigator.mediaDevices.getUserMedia({ audio: true }).catch(function (e) { console.log('denied ' + e.name); });\n"
              "navigator.permissions.query({ name: 'microphone' }).then(function (s) { console.log('state ' + s.state); });\n"
              "var pc = new RTCPeerConnection(); pc.addTransceiver('audio', { direction: 'recvonly' }); console.log('tx ' + pc.getTransceivers().length + ' ' + pc.getTransceivers()[0].direction + ' ' + pc.getReceivers()[0].track.kind);\n"
              "try { pc.addTransceiver('video'); } catch (e) { console.log('video ' + e.name); }\n"
              "console.log(JSON.stringify(RTCRtpSender.getCapabilities('audio').codecs.map(function (c) { return c.mimeType; })) + ' ' + RTCRtpSender.getCapabilities('video'));\n"
              "</script></body></html>");
    for (int i = 0; i < 100; ++i) {
      wire.now += 10;
      env.clock = wire.now;
      page.run_due_timers(env.clock);
    }
    const std::string log(page.log().data(), page.log().size());
    CHECK(log.find("denied NotAllowedError") != std::string::npos && log.find("state denied") != std::string::npos && log.find("tx 1 recvonly audio") != std::string::npos);
    CHECK(log.find("video NotSupportedError") != std::string::npos && log.find("[\"audio/PCMU\",\"audio/PCMA\"] null") != std::string::npos);
  }
  {   // the setters of the interface attributes change the node they are called on (ShadyDOM writes through Object.getOwnPropertyDescriptor(Node.prototype, ...).set.call)
    FakeEnvironment env(a);
    MediaEnvironment media;
    Page page(a, env, "https://app.example/page.html", media, true);
    page.load("<html><body><script>\n"
              "var el = document.createElement('div'); el.innerHTML = '<b>x</b><i>y</i>';\n"
              "Object.getOwnPropertyDescriptor(Node.prototype, 'textContent').set.call(el, 'hello');\n"
              "console.log('tc ' + el.innerHTML + ' ' + el.childNodes.length);\n"
              "Object.getOwnPropertyDescriptor(Element.prototype, 'innerHTML').set.call(el, '<p>z</p>');\n"
              "console.log('ih ' + el.innerHTML + ' ' + el.firstChild.nodeName);\n"
              "el.id = 'viaAccessor'; Object.getOwnPropertyDescriptor(Element.prototype, 'className').set.call(el, 'k');\n"
              "console.log('cls ' + el.getAttribute('class') + ' ' + el.className);\n"
              "</script></body></html>");
    const std::string log(page.log().data(), page.log().size());
    CHECK(log.find("tc hello 1") != std::string::npos && log.find("ih <p>z</p> P") != std::string::npos && log.find("cls k k") != std::string::npos);
  }
  {   // a prototype the page puts in front of the interfaces' answers first (ShadyDOM gives a stamped fragment ShadyRoot.prototype with __proto__ = and its own
      // firstChild and textContent); the interfaces' accessors still reach the node itself
    FakeEnvironment env(a);
    MediaEnvironment media;
    Page page(a, env, "https://app.example/page.html", media, true);
    page.load("<html><body><div id=host></div><script>\n"
              "var Root = function () {}; Root.prototype = Object.create(DocumentFragment.prototype);\n"
              "var host = document.getElementById('host'), sets = [];\n"
              "Object.defineProperty(Root.prototype, 'firstChild', {get: function () { return host.firstChild; }, configurable: true});\n"
              "Object.defineProperty(Root.prototype, 'textContent', {get: function () { return 'logical'; }, set: function (v) { sets.push(v); host.textContent = v; }, configurable: true});\n"
              "var frag = document.createDocumentFragment(); frag.appendChild(document.createElement('span'));\n"
              "frag.__proto__ = Root.prototype; host.appendChild(document.createElement('em'));\n"
              "frag.textContent = 'composed';\n"
              "var native = Object.getOwnPropertyDescriptor(Node.prototype, 'firstChild').get.call(frag);\n"
              "console.log('root ' + frag.firstChild.nodeName + ' ' + frag.textContent + ' ' + sets.join() + ' host=' + host.innerHTML + ' native=' + (native && native.nodeName));\n"
              "var plain = document.createElement('div'); plain.textContent = 'x'; console.log('plain ' + plain.firstChild.nodeName + ' ' + plain.textContent);\n"
              "class XTitle extends HTMLElement { get title() { return 'mine'; } } customElements.define('x-title', XTitle);\n"
              "var t = document.createElement('x-title'); t.setAttribute('title', 'attr'); console.log('ce ' + t.title + ' ' + t.getAttribute('title'));\n"
              "</script></body></html>");
    const std::string log(page.log().data(), page.log().size());
    CHECK(log.find("root #text logical composed host=composed native=SPAN") != std::string::npos);
    CHECK(log.find("plain #text x") != std::string::npos && log.find("ce mine attr") != std::string::npos);
  }
  {   // YouTube's masthead: an input given only a width keeps its own height (no aspect ratio); a flex container is as wide as the content of an item that grows
      // from a basis of 0; the url() of a mask is fetched with the picture and drawn through
    FakeEnvironment env(a);
    env.clock = 1700000000000ull;
    env.blobs["https://app.example/icon.png"] = make_picture(a, 8, 8, 0xFF000000u);
    MediaEnvironment media;
    Page page(a, env, "https://app.example/page.html", media, true);
    font::FontSet fonts(a);
    fonts.add_bundled_fonts();
    page.set_layout_fonts(&fonts);
    page.load("<html><body style='margin:0'><form style='display:flex;width:500px'><input id=i style='font-size:16px;line-height:22px;border:0;padding:0;width:100%'></form>"
              "<div style='display:flex'><div id=f style='display:flex'><span style='flex:1 1 0px'>Sign in</span></div><div id=g style='display:flex'><span style='flex:0 1 0px'>x</span></div></div>"
              "<div id=m style='width:8px;height:8px;background:red;-webkit-mask:url(icon.png) no-repeat center / cover'></div>"
              "<script>setTimeout(function () { var i = document.getElementById('i');\n"
              "  console.log('sizes ' + i.offsetWidth + 'x' + i.offsetHeight + ' ' + (document.getElementById('f').offsetWidth > 20) + ' ' + document.getElementById('g').offsetWidth);\n"
              "}, 10);</script></body></html>");
    PagePicture picture(a);
    CHECK(page.render_picture(&picture, fonts));
    for (int i = 0; i < 3; ++i) {
      env.clock += 10;
      page.run_due_timers(env.clock);
    }
    const std::string log(page.log().data(), page.log().size());
    const size_t at = log.find("sizes 500x");
    CHECK(at != std::string::npos && atoi(log.c_str() + at + 10) >= 18 && atoi(log.c_str() + at + 10) <= 24 && log.find(" true 0", at) != std::string::npos);   // (one line tall, not 500 x 21/147)
    bool fetched_icon = false;
    for (const std::string& f : env.fetched) fetched_icon |= f == "https://app.example/icon.png";
    CHECK(fetched_icon);
    bool mask = false;
    for (uint64_t k = 0; k < picture.list.count(); ++k) mask |= picture.list.op(k).kind == paint::OpKind::PushMask && picture.list.text(picture.list.op(k)).equals("icon.png");
    CHECK(mask);
    int32_t w = 0, h = 0;
    CHECK(page.objects().background_image_size(0, "icon.png", &w, &h) && w == 8 && h == 8);
  }
  {   // YouTube's icon loader: DOM lists are not arrays (it copies a list with concat only when `instanceof Array` is false), writing Attr.value changes the
      // attribute, and an svg keeps the case of its attribute names through setAttribute and cloneNode
    FakeEnvironment env(a);
    MediaEnvironment media;
    Page page(a, env, "https://app.example/page.html", media, true);
    page.load("<html><body><div id=d><svg viewBox='0 0 2 2' id=s><path id=p d='M0 0'/></svg></div><script>\n"
              "var s = document.getElementById('s'), all = s.getElementsByTagName('*');\n"
              "var list = [s].concat(all instanceof Array ? all : Array.from(all));\n"
              "console.log('lists ' + (all instanceof Array) + ' ' + (document.body.childNodes instanceof Array) + ' ' + (s.attributes instanceof Array) + ' ' + list.length + ' ' + list[1].localName + ' ' + typeof all.map + ' ' + typeof document.body.childNodes.forEach + ' ' + [].concat(Array.from(all)).length);\n"
              "var at = s.attributes; for (var i = 0; i < at.length; i++) if (at[i].name === 'id') at[i].value += '_yt1';\n"
              "console.log('attr ' + s.id + ' ' + (at[0] instanceof Attr) + ' ' + at[0].value);\n"
              "s.setAttribute('preserveAspectRatio', 'none'); var c = s.cloneNode(true);\n"
              "console.log('case ' + c.outerHTML.indexOf('viewBox=') + ' ' + c.outerHTML.indexOf('preserveAspectRatio=') + ' ' + c.getAttribute('viewbox'));\n"
              "var e = document.createElement('div'); e.setAttribute('DATA-X', '1'); console.log('html ' + e.outerHTML);\n"
              "</script></body></html>");
    const std::string log(page.log().data(), page.log().size());
    CHECK(log.find("lists false false false 2 path undefined function 1") != std::string::npos);
    CHECK(log.find("attr s_yt1 true 0 0 2 2") != std::string::npos);
    CHECK(log.find("case 5 ") != std::string::npos && log.find("case 5 -1") == std::string::npos && log.find(" 0 0 2 2\n", log.find("case ")) != std::string::npos);
    CHECK(log.find("html <div data-x=\"1\"></div>") != std::string::npos);
  }
  {   // a script that measures an element it just added gets the size the page lays out now, not the last picture's (YouTube's grid sizes itself that way)
    for (int with_fonts = 0; with_fonts < 2; ++with_fonts) {
      FakeEnvironment env(a);
      env.clock = 1700000000000ull;
      MediaEnvironment media;
      Page page(a, env, "https://app.example/page.html", media, true);
      font::FontSet fonts(a);
      fonts.add_bundled_fonts();
      if (with_fonts) page.set_layout_fonts(&fonts);
      page.load("<html><body><div id=first style='width:200px;height:30px'></div>"
                "<script>setTimeout(function () {\n"
                "  var d = document.createElement('div'); d.style.width = '123px'; d.style.height = '45px'; document.body.appendChild(d);\n"
                "  console.log('measured ' + d.offsetWidth + 'x' + d.offsetHeight + ' ' + document.getElementById('first').offsetWidth);\n"
                "}, 10);</script></body></html>");
      PagePicture picture(a);
      CHECK(page.render_picture(&picture, fonts));   // (the first picture: scripts can measure from now on)
      for (int i = 0; i < 5; ++i) {
        env.clock += 10;
        page.run_due_timers(env.clock);
      }
      const std::string log(page.log().data(), page.log().size());
      CHECK(with_fonts ? log.find("measured 123x45 200") != std::string::npos : log.find("measured 0x0 200") != std::string::npos);
    }
  }
  {   // the collector runs in an event listener: a listener that makes much more garbage than the page may hold at once finishes (YouTube builds its whole results page
      // in one); what the dispatch itself keeps - the path, the listeners left to call - survives
    FakeEnvironment env(a);
    MediaEnvironment media;
    Page page(a, env, "https://app.example/page.html", media, true);
    page.set_script_limits(200000000, 24u << 20);
    page.load("<html><body><div id=d></div><script>\n"
              "var d = document.getElementById('d'), calls = [];\n"
              "d.addEventListener('work', function () { var keep = 0; for (var i = 0; i < 300000; i++) { var o = {a: [i, i + 1], s: 'x' + i}; keep += o.a.length; } calls.push('first ' + keep); });\n"
              "d.addEventListener('work', function () { calls.push('second'); });\n"
              "document.body.addEventListener('work', function (e) { calls.push('bubbled ' + (e.target === d)); });\n"
              "d.dispatchEvent(new CustomEvent('work', {bubbles: true}));\n"
              "console.log('gc ' + calls.join(','));\n"
              "</script></body></html>");
    const std::string log(page.log().data(), page.log().size());
    CHECK(log.find("gc first 600000,second,bubbled true") != std::string::npos && page.errors() == 0);
  }
  {   // layouts for scripts are held to a fifth of the time, but an element made since the last one is laid out at once: one read as 0 x 0 kept YouTube's
      // feed empty (its grid waits for a resize that never comes)
    FakeEnvironment env(a);
    env.clock = 1700000000000ull;
    env.monotonic_step = 1000;   // (every layout seems to take a millisecond, and the next one comes a millisecond after it: within the budget)
    MediaEnvironment media;
    Page page(a, env, "https://app.example/page.html", media, true);
    font::FontSet fonts(a);
    fonts.add_bundled_fonts();
    page.set_layout_fonts(&fonts);
    page.load("<html><body><div id=first style='width:200px;height:30px'></div>"
              "<script>setTimeout(function () {\n"
              "  var a = document.createElement('div'); a.style.width = '123px'; document.body.appendChild(a); var aw = a.offsetWidth;\n"
              "  var b = document.createElement('div'); b.style.width = '77px'; document.body.appendChild(b);\n"
              "  console.log('fresh ' + aw + ' ' + b.offsetWidth + ' ' + b.clientWidth);\n"
              "}, 10);</script></body></html>");
    PagePicture picture(a);
    CHECK(page.render_picture(&picture, fonts));
    for (int i = 0; i < 5; ++i) {
      env.clock += 10;
      page.run_due_timers(env.clock);
    }
    const std::string log(page.log().data(), page.log().size());
    CHECK(log.find("fresh 123 77 77") != std::string::npos);
  }
  {   // offsetParent / offsetLeft / offsetTop, the client sizes (the padding box) and the resolved width and height of getComputedStyle come from the layout
    FakeEnvironment env(a);
    env.clock = 1700000000000ull;
    env.monotonic_step = 1000;
    MediaEnvironment media;
    Page page(a, env, "https://app.example/page.html", media, true);
    font::FontSet fonts(a);
    fonts.add_bundled_fonts();
    page.set_layout_fonts(&fonts);
    page.load("<!doctype html><html><body style='margin:0'><div id=rel style='position:relative; margin:20px; border:5px solid red; padding:10px; width:200px; height:100px'>"
              "<div id=abs style='position:absolute; left:30px; top:40px; width:50px; height:20px; border:2px solid blue; box-sizing:border-box'>a</div><span id=sp>inline</span>"
              "<p id=stat style='margin:0'>static</p></div><div id=gone style='display:none; width:10px'></div>"
              "<script>setTimeout(function () {\n"
              "  var $ = function (id) { return document.getElementById(id); }, r = $('rel'), ab = $('abs'), st = $('stat'), sp = $('sp');\n"
              "  console.log('geo ' + [r.offsetLeft, r.offsetTop, r.offsetWidth, r.clientWidth, r.clientLeft, r.clientTop, r.offsetParent.tagName, ab.offsetLeft, ab.offsetTop, ab.offsetParent.id, ab.clientWidth,\n"
              "    getComputedStyle(r).width, getComputedStyle(r).height, getComputedStyle(ab).width, st.offsetParent.id, st.offsetLeft, st.offsetTop > 0, sp.clientWidth, getComputedStyle(sp).width,\n"
              "    document.body.offsetParent, $('gone').offsetParent, getComputedStyle($('gone')).width].join(' '));\n"
              "}, 10);</script></body></html>");
    PagePicture picture(a);
    CHECK(page.render_picture(&picture, fonts));
    for (int i = 0; i < 5; ++i) {
      env.clock += 10;
      page.run_due_timers(env.clock);
    }
    const std::string log(page.log().data(), page.log().size());
    if (getenv("SHOW_GEO")) printf("%s\n", log.c_str());
    CHECK(log.find("geo 20 20 230 220 5 5 BODY 30 40 rel 46 200px 100px 50px rel 10 true 0 auto   10px") != std::string::npos);
  }
  {   // the timing line of a page that fetched and ran nothing (the slowest file and script names are empty)
    FakeEnvironment env(a);
    MediaEnvironment media;
    Page page(a, env, "https://app.example/page.html", media, true);
    page.load("<html><body><p>plain</p></body></html>");
    String t(a);
    page.timing_summary(&t);
    CHECK(t.size() > 0 && t.view().find("load ") == 0);
  }
  CHECK(a.live == 0);
}

// --- web-platform-tests derived suites ----------------------------------------------------------------------------------------------------

// The files of tests/data/wpt are written in the style of web-platform-tests (testharness.js: test(), async_test(), promise_test(), assert_*) and are ports of what WPT
// checks for the base platform: dom/nodes, dom/events, dom/lists, url, fetch/api + FileAPI + encoding, html/webappapis + domparsing + ranges + observers, css selectors and
// cssom, html forms/tables, custom elements/shadow dom/templates, messaging, streams, history, webcrypto, xhr. harness.js reports "FAIL name: reason" for a failing test and
// "XPASS name" for a known gap (xfail("name") in the file) that started to work, so fixing an engine gap makes this test ask for its xfail line to be removed.
// The site the suites fetch from (https://app.example/wpt/): the scripts of workers, modules and what they load.
static void wpt_site(FakeEnvironment& env) {
  const std::string site = "https://app.example/wpt/";
  const char* js = "Content-Type: text/javascript\r\n";
  auto& answers = env.net.answers;
  answers["GET " + site + "where.js?a=1"] = {200, js, "postMessage([location.href, location.protocol, location.host, location.hostname, location.port, location.pathname, location.search, location.hash, location.origin]);"};
  answers["GET " + site + "relative.js"] = {200, js, "fetch('data.json').then(function (r) { return r.json().then(function (j) { var x = new XMLHttpRequest(); x.open('GET', './file.txt', false); x.send(); postMessage([r.status, j.n, x.responseText]); }); });"};
  answers["GET " + site + "data.json"] = {200, "Content-Type: application/json\r\n", "{\"n\":42,\"list\":[1,2,3]}"};
  answers["GET " + site + "file.txt"] = {200, "Content-Type: text/plain\r\n", "text of the file\n"};
  answers["POST " + site + "api"] = {201, "Content-Type: application/octet-stream\r\nX-Reply: posted\r\n", std::string("\x00\xff\x80\n\r\xc8", 6)};
  answers["GET " + site + "lib.js"] = {200, js, "var libOrder = ['lib']; var libValue = 'lib'; function libFunction() { return this; }"};
  answers["GET " + site + "lib2.js"] = {200, js, "libOrder.push('lib2'); var lib2Value = 'lib2 after ' + libValue;"};
  answers["GET " + site + "throws.js"] = {200, js, "throw new Error('thrown by the script');"};
  answers["GET " + site + "dep.js"] = {200, js, "export const name = 'dep'; export function twice(n) { return n * 2; } export default 'default export';"};
  answers["GET " + site + "module.js"] = {200, js,
      "import { name, twice } from './dep.js';\n"
      "var noImport; try { importScripts('lib.js'); noImport = 'no throw'; } catch (e) { noImport = e.name; }\n"
      "postMessage([name, twice(21), import.meta.url, typeof this, typeof window, noImport, Object.prototype.toString.call(self)]);\n"
      "self.onmessage = function () { import('./dep.js').then(function (m) { return import('./dep.js').then(function (again) { postMessage(['dynamic ' + m.name, m.default, m === again]); }); }); };"};
  answers["GET " + site + "bad-import.js"] = {200, js, "import './nowhere.js'; postMessage('ran');"};
}

// importScripts in a dedicated worker fetches without CORS: another site's script runs, and its errors reach the worker's error event and onerror as
// "Script error." (no file, line 0, column 0, error null); a script of the worker's own origin keeps all of it.
static void test_worker_import_muting() {
  const std::string log = run_async(
      "var w = new Worker('https://app.example/w/worker.js'); w.onmessage = function (e) { console.log(e.data); };",
      "https://app.example/dir/page.html", [](FakeEnvironment& env) {
        const char* js = "Content-Type: text/javascript\r\n";
        env.net.answers["GET https://app.example/w/worker.js"] = {200, js,
            "onerror = function (m, s, l, c, e) { postMessage(['onerror', m, s, l, c, e === null ? 'null' : e.message].join('|')); return true; };\n"
            "importScripts('https://cdn.other/w-lib.js');\n"
            "postMessage('ran ' + typeof otherLib);\n"
            "try { otherFail(); } catch (e) { postMessage('caught ' + e.message); reportError(e); }\n"
            "try { importScripts('https://cdn.other/w-throw.js'); } catch (e) { reportError(e); }\n"
            "try { importScripts('https://cdn.other/w-syntax.js'); } catch (e) { reportError(e); }\n"
            "try { importScripts('own.js'); } catch (e) { reportError(e); }\n"
            "try { importScripts('https://cdn.other/w-text.txt'); } catch (e) { postMessage('text ' + e.name); }\n"
            "try { importScripts('https://cdn.other/w-missing.js'); } catch (e) { postMessage('missing ' + e.name); }\n"
            "postMessage('end');"};
        env.net.answers["GET https://cdn.other/w-text.txt"] = {200, "Content-Type: text/plain\r\n", "var notScript = 1;"};
        env.net.answers["GET https://cdn.other/w-missing.js"] = {404, js, "var notFound = 1;"};
        env.net.answers["GET https://cdn.other/w-lib.js"] = {200, js, "var otherLib = 1;\nfunction otherFail() {\n  throw new Error('secret in lib');\n}"};
        env.net.answers["GET https://cdn.other/w-throw.js"] = {200, js, "throw new TypeError('secret thrown');"};
        env.net.answers["GET https://cdn.other/w-syntax.js"] = {200, js, "var = secret;"};
        env.net.answers["GET https://app.example/w/own.js"] = {200, js, "var own = 1;\n  throw new RangeError('own detail');"};
      });
  if (getenv("SHOWLOG")) printf("IMPORTS %s\n", log.c_str());
  CHECK(log.find("ran number") != std::string::npos);
  CHECK(log.find("caught secret in lib") != std::string::npos);   // (what the worker catches is the error itself: only what is reported is muted)
  size_t muted = 0;
  for (size_t at = 0; (at = log.find("onerror|Script error.||0|0|null", at)) != std::string::npos; ++at) ++muted;
  CHECK(muted == 3);
  CHECK(log.find("onerror|Uncaught RangeError: own detail|https://app.example/w/own.js|2|3|own detail") != std::string::npos);
  CHECK(log.find("secret") == log.find("caught secret in lib") + 7 && log.rfind("secret") == log.find("secret"));   // (no other trace of the other site's messages)
  CHECK(log.find("text NetworkError") != std::string::npos);      // (of another origin, opaque: what it really was still decides, as HTML says)
  CHECK(log.find("missing NetworkError") != std::string::npos);
  CHECK(log.find("end") != std::string::npos);
}

static void test_wpt() {
  const std::string harness = read_text_file("tests/data/wpt/harness.js");
  CHECK(!harness.empty());
  static const char* const files[] = {"dom_nodes", "dom_events", "dom_lists", "url", "fetch_api", "html_platform", "css_selectors", "cssom", "html_forms", "components", "messaging_streams", "js_language", "js_strict", "js_builtins", "html_parser", "css_conformance", "wasm_jsapi", "dom_ranges_traversal", "web_apis", "web_apis_behavior", "workers", "js_modules", "dom_svg", "web_audio", "web_animations", "css_animations", "css_font_loading"};
  for (const char* name : files) {
    const std::string source = read_text_file((std::string("tests/data/wpt/") + name + ".js").c_str());
    CHECK(!source.empty());
    const std::string log = run_async((harness + "\n" + source).c_str(), "https://app.example/dir/page.html", wpt_site, 4000);
    const bool done = log.find("DONE ") != std::string::npos;
    if (!done) printf("   wpt %s never finished: %s\n", name, log.substr(0, 400).c_str());
    CHECK(done);
    for (size_t at = 0; (at = log.find("FAIL ", at)) != std::string::npos; ++at) {
      if (at != 0 && log.compare(at - 3, 3, " | ") != 0) continue;   // (only a line that starts with it)
      size_t end = log.find(" | ", at);
      printf("   wpt %s: %s\n", name, log.substr(at, end == std::string::npos ? std::string::npos : end - at).c_str());
      ++g_failed;
    }
    for (size_t at = 0; (at = log.find("XPASS ", at)) != std::string::npos; ++at) {
      size_t end = log.find(" | ", at);
      printf("   wpt %s fixed a known gap (remove its xfail): %s\n", name, log.substr(at + 6, end == std::string::npos ? std::string::npos : end - at - 6).c_str());
      ++g_failed;
    }
  }
}

// WPT_ROOT=<checkout> WPT_REAL_FILE=<path in it>: one test file of the real web-platform-tests is loaded as https://app.example/<path> (the checkout is the site) and its
// harness results are printed as "WPT ..." lines. .html and .htm are pages; .window.js and .any.js get the page that wpt serves for them (META: script lines included);
// a .worker.js file runs as the dedicated worker of such a page, and so does an .any.js file that is not for windows (// META: global=dedicatedworker), or every
// .any.js file that allows workers when WPT_ANY_WORKER is set (what wpt serves as .any.worker.html).
static int run_real_wpt(const char* root, const char* file) {
  auto read_all = [](const std::string& path) { std::string s; if (FILE* f = fopen(path.c_str(), "rb")) { int c; while ((c = fgetc(f)) != EOF) s.push_back(static_cast<char>(c)); fclose(f); } return s; };
  const std::string whole = file;   // (a variant of the test is named as file?query: the file is read without the query, the page has it)
  const std::string path = whole.substr(0, whole.find('?')), source = read_all(std::string(root) + "/" + path);
  if (source.empty()) { printf("WPTDONE MISSING no such file\n"); return 1; }
  auto ends = [&](const char* suffix) { const size_t n = strlen(suffix); return path.size() >= n && path.compare(path.size() - n, n, suffix) == 0; };
  std::string html = source;
  const std::string leaf = path.substr(path.rfind('/') == std::string::npos ? 0 : path.rfind('/') + 1);
  const char* harness_page = "<!doctype html><meta charset=utf-8><script src=\"/resources/testharness.js\"></script><script src=\"/resources/testharnessreport.js\"></script>";
  std::string worker_script;   // WPT_ANY_WORKER: the script wpt serves as <name>.any.worker.js, which runs an .any.js file in a dedicated worker
  if (ends(".worker.js")) {   // a test that is the script of a dedicated worker: the page wpt serves for it collects its results
    html = std::string(harness_page) + "<script>fetch_tests_from_worker(new Worker(\"" + leaf + "\"));</script>";
  }
  // An .any.js file names the scopes it is for (// META: global=window,dedicatedworker): one that is not for windows runs in a dedicated worker.
  bool any_in_worker = getenv("WPT_ANY_WORKER") != nullptr;
  if (const size_t meta = source.find("// META: global="); ends(".any.js") && meta != std::string::npos) {
    const std::string globals = "," + source.substr(meta + 16, source.find('\n', meta) - meta - 16) + ",";
    const bool window = globals.find(",window,") != std::string::npos, worker = globals.find(",worker,") != std::string::npos || globals.find(",dedicatedworker,") != std::string::npos;
    if (!window && worker) any_in_worker = true;
    if (!worker) any_in_worker = false;
  }
  if (ends(".worker.js")) {
  } else if (ends(".any.js") && any_in_worker) {
    worker_script = "importScripts(\"/resources/testharness.js\");\n";
    for (size_t at = 0; at < source.size();) {
      size_t end = source.find('\n', at);
      if (end == std::string::npos) end = source.size();
      const std::string line = source.substr(at, end - at);
      if (line.compare(0, 16, "// META: script=") == 0) worker_script += "importScripts(\"" + line.substr(16) + "\");\n";
      else if (line.compare(0, 2, "//") != 0 && !line.empty()) break;
      at = end + 1;
    }
    worker_script += "importScripts(\"/" + path + "\");\ndone();\n";
    html = std::string(harness_page) + "<script>fetch_tests_from_worker(new Worker(\"" + leaf.substr(0, leaf.size() - 3) + ".worker.js\"));</script>";
  } else if (ends(".window.js") || ends(".any.js")) {
    html = "<!doctype html><meta charset=utf-8><script src=\"/resources/testharness.js\"></script><script src=\"/resources/testharnessreport.js\"></script>";
    for (size_t at = 0; at < source.size();) {
      size_t end = source.find('\n', at);
      if (end == std::string::npos) end = source.size();
      const std::string line = source.substr(at, end - at);
      if (line.compare(0, 16, "// META: script=") == 0) html += "<script src=\"" + line.substr(16) + "\"></script>";
      else if (line.compare(0, 2, "//") != 0 && !line.empty()) break;
      at = end + 1;
    }
    html += "<script src=\"" + path.substr(path.rfind('/') == std::string::npos ? 0 : path.rfind('/') + 1) + "\"></script>";   // (the file is next to the page)
  }
  setenv("PROBE_ROOT", root, 1);
  TestAllocator a;
  {
    FakeEnvironment env(a);
    MediaEnvironment media;
    if (!worker_script.empty()) env.net.answers["GET https://app.example/" + path.substr(0, path.size() - 3) + ".worker.js"] = {200, "Content-Type: text/javascript\r\n", worker_script};
    Page page(a, env, (std::string("https://app.example/") + whole).c_str(), media, true);
    // a conformance page may build tens of thousands of tests (WPT_BUDGET: millions of instructions, WPT_MEMORY: megabytes)
    page.set_script_limits(static_cast<uint64_t>(getenv("WPT_BUDGET") ? atof(getenv("WPT_BUDGET")) : 200) * 1000000, static_cast<uint64_t>(getenv("WPT_MEMORY") ? atof(getenv("WPT_MEMORY")) : 768) * (1u << 20));
    // the bytes of the file are read the way a browser reads a page: by the charset of its Content-Type (the .headers file next to it), a byte order mark or a <meta>
    const std::string headers = read_all(std::string(root) + "/" + path + ".headers");
    std::string content_type;
    for (size_t at = 0; at < headers.size();) {
      size_t end = headers.find('\n', at);
      if (end == std::string::npos) end = headers.size();
      if (headers.compare(at, 13, "Content-Type:") == 0) content_type = headers.substr(at + 13, end - at - 13);
      at = end + 1;
    }
    if (ends(".html") || ends(".htm")) {
      String decoded{a};
      dom::Encoding used;
      dom::decode_document(ConstByteView(reinterpret_cast<const uint8_t*>(html.data()), html.size()), StringView(content_type.data(), content_type.size()), &decoded, &used);
      html.assign(decoded.view().data(), decoded.view().size());
      page.set_character_set(used);
    }
    page.load(html.c_str());
    for (int i = 0; i < 20000; ++i) {
      page.load_frames_all();   // (what the desktop does when it draws: frames that were pointed somewhere load, and tell the page)
      double due;
      if (!page.next_timer(&due)) break;
      if (due > env.clock) env.clock = static_cast<uint64_t>(ceil(due));   // (up: a timer due at 1198.6 ms is not due at 1198)
      page.run_due_timers(env.clock);
      if (!env.console_lines.empty() && env.console_lines.back().compare(0, 7, "WPTDONE") == 0) break;
    }
    // (the page keeps only the start of its log: what the reporter wrote is read from the console)
    std::string log;
    for (const std::string& line : env.console_lines) log += line + "\n";
    printf("%s", log.c_str());
    if (log.find("WPTDONE") == std::string::npos) {
      printf("WPTDONE NOFINISH the harness did not finish (%u script errors, clock %llu)\n", page.errors(), static_cast<unsigned long long>(env.clock));
      if (getenv("WPT_ERRORS")) printf("first error: %.*s\n", static_cast<int>(page.first_error().size()), page.first_error().data());   // (what stopped it, when somebody asks)
    }
  }
  fflush(stdout);
  _Exit(0);   // (no leak check, no teardown: the runs are for the list of results)
}

// PAGE_TEST=test_name runs only that one.
#define RUN(test) do { const char* only = getenv("PAGE_TEST"); if (!only || !strcmp(only, #test)) test(); } while (0)

int main(int argc, char** argv) {
  if (const char* real = getenv("WPT_REAL_FILE")) return run_real_wpt(getenv("WPT_ROOT") ? getenv("WPT_ROOT") : ".", real);
  if (const char* html_file = getenv("PROBE_HTML")) {   // loads a saved page as the document at https://app.example/ (PROBE_ROOT serves its files) and prints the log
    if (getenv("PROBE_PROFILE")) probe_profile::start();
    if (getenv("PROBE_PROFILE_FROM")) probe_profile::g_on = false;
    if (getenv("PROBE_VERIFY_GC")) {   // (every minor collection checks that no store missed Vm::barrier: slow)
      script::Vm::verify_generations = true;
      script::Vm::generation_error = [](const char* what) {
        printf("%s\n", what);
        fflush(stdout);
        abort();
      };
    }
    std::string html;
    if (FILE* f = fopen(html_file, "rb")) { int c; while ((c = fgetc(f)) != EOF) html.push_back(static_cast<char>(c)); fclose(f); }
    TestAllocator a;
    {
      FakeEnvironment env(a);
      if (getenv("PROBE_WALLCLOCK")) env.clock = static_cast<uint64_t>(time(nullptr)) * 1000u;   // (the page's clock starts at the real time: a server that looks at times sent to it sees today's)
      MediaEnvironment media;
      media.width = getenv("PROBE_WIDTH") ? atoi(getenv("PROBE_WIDTH")) : 1280;   // (the browser window's page area: PROBE_WIDTH / PROBE_HEIGHT)
      media.height = getenv("PROBE_HEIGHT") ? atoi(getenv("PROBE_HEIGHT")) : 800;
      if (getenv("PROBE_SCREEN_WIDTH")) media.screen_width = atoi(getenv("PROBE_SCREEN_WIDTH"));   // (the screen around it: PROBE_SCREEN_WIDTH / PROBE_SCREEN_HEIGHT)
      if (getenv("PROBE_SCREEN_HEIGHT")) media.screen_height = atoi(getenv("PROBE_SCREEN_HEIGHT"));
      Page page(a, env, getenv("PROBE_URL") ? getenv("PROBE_URL") : "https://app.example/", media, true);   // (PROBE_URL: the address it was saved from, on app.example)
      font::FontSet probe_fonts(a);   // (what scripts measure with once the page has changed; the probe's pictures use their own)
      probe_fonts.add_bundled_fonts();
      page.set_layout_fonts(&probe_fonts);
      if (getenv("PROBE_MEMORY") || getenv("PROBE_BUDGET")) page.set_script_limits(static_cast<uint64_t>(getenv("PROBE_BUDGET") ? atof(getenv("PROBE_BUDGET")) : 8) * 1000000, static_cast<uint64_t>(getenv("PROBE_MEMORY") ? atof(getenv("PROBE_MEMORY")) : 48) * (1u << 20));   // (megainstructions, MiB)
      struct rusage r0, r1;
      getrusage(RUSAGE_SELF, &r0);
      const bool loaded = page.load(html.c_str()); (void)loaded;
      getrusage(RUSAGE_SELF, &r1);
      printf("heap after load %llu KiB (peak %llu)\nload returned %d\nrss start %ld KiB, after load %ld KiB\n", (unsigned long long)(a.bytes >> 10), (unsigned long long)(a.peak >> 10), loaded ? 1 : 0, r0.ru_maxrss, r1.ru_maxrss);
      { String t(a); page.timing_summary(&t); printf("timing after load: %.*s\n", static_cast<int>(t.size()), t.view().data()); }
      if (getenv("PROBE_FIRSTDRAW")) {   // what the browser does before the timers run: the first picture
        font::FontSet fonts0(a);
        fonts0.add_bundled_fonts();
        PagePicture first(a);
        const bool ok0 = page.render_picture(&first, fonts0);
        String t(a);
        page.timing_summary(&t);
        printf("first draw %d: %.*s\n", ok0 ? 1 : 0, static_cast<int>(t.size()), t.view().data());
        fflush(stdout);
      }
      if (getenv("PROBE_BROWSER")) {   // what the desktop's browser does: timers, then the videos and pictures step, then a new picture when the page changed (10 a second at most)
        font::FontSet loop_fonts(a);
        loop_fonts.add_bundled_fonts();
        const int rounds = getenv("PROBE_SETTLE") ? atoi(getenv("PROBE_SETTLE")) : 20000;
        const uint64_t until = env.clock + static_cast<uint64_t>(atof(getenv("PROBE_BROWSER")) * 1000);   // (seconds of page time)
        uint64_t last_draw = 0;
        uint32_t draws = 0;
        // PROBE_REALTIME=1: the page's clock is this machine's (a slow frame delays the next, as in the browser), moved forward only over idle time
        const bool realtime = getenv("PROBE_REALTIME") != nullptr;
        auto wall_ms = []() { struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts); return static_cast<uint64_t>(ts.tv_sec) * 1000u + static_cast<uint64_t>(ts.tv_nsec) / 1000000u; };
        const uint64_t wall_start = wall_ms(), clock_start = env.clock;
        uint64_t skipped = 0;
        for (int i = 0; i < rounds && env.clock < until; ++i) {
          double due;
          if (!page.next_timer(&due)) due = static_cast<double>(env.clock + 33);
          if (due > static_cast<double>(env.clock + 33)) due = static_cast<double>(env.clock + 33);   // (a frame at least every 33 ms, as a playing video wants)
          if (realtime) {
            const uint64_t now = clock_start + (wall_ms() - wall_start) + skipped;
            if (due > now) skipped += static_cast<uint64_t>(ceil(due)) - now;   // (nothing to do until then: no need to wait for it)
            env.clock = clock_start + (wall_ms() - wall_start) + skipped;
          } else if (due > env.clock) env.clock = static_cast<uint64_t>(ceil(due));
          if (getenv("PROBE_PROFILE_FROM")) {
            const double t = static_cast<double>(env.clock - 1700000000000ull) / 1000;
            probe_profile::g_on = t >= atof(getenv("PROBE_PROFILE_FROM")) && (!getenv("PROBE_PROFILE_TO") || t < atof(getenv("PROBE_PROFILE_TO")));
          }
          if (const char* resize = getenv("PROBE_RESIZE_AT")) {   // (PROBE_RESIZE_AT=<ms>:<width>x<height>: the browser window changes size then)
            uint64_t at = 0;
            uint32_t w = 0, h = 0;
            if (sscanf(resize, "%llu:%ux%u", reinterpret_cast<unsigned long long*>(&at), &w, &h) == 3 && env.clock - clock_start >= at) {
              media.width = w;
              media.height = h;
              page.set_media(media);
              printf("probe: resized to %u x %u at +%llu ms\n", w, h, static_cast<unsigned long long>(env.clock - clock_start));
              unsetenv("PROBE_RESIZE_AT");
            }
          }
          page.run_due_timers(env.clock);
          page.step_objects(static_cast<double>(env.clock));
          if (env.clock / 5000 != (env.clock - 1) / 5000 || i == 0) {   // (every 5 s of page time: how much CPU those 5 s took)
            static double last_cpu = 0;
            struct rusage ru;
            getrusage(RUSAGE_SELF, &ru);
            const double cpu = ru.ru_utime.tv_sec + ru.ru_utime.tv_usec / 1e6 + ru.ru_stime.tv_sec + ru.ru_stime.tv_usec / 1e6;
            printf("browser loop: page +%llu ms, cpu %.2f s since the last line, %u draws\n", static_cast<unsigned long long>(env.clock - 1700000000000ull), cpu - last_cpu, draws);
            fflush(stdout);
            last_cpu = cpu;
          }
          const char* png_at = getenv("PROBE_PNG_AT");   // (PROBE_PNG_AT=<ms of page time>: the page then, painted with its videos, to PROBE_PNG)
          const bool snap = png_at && env.clock - clock_start >= static_cast<uint64_t>(atoll(png_at)) && getenv("PROBE_PNG");
          if ((page.changed() && env.clock >= last_draw + 100) || snap) {
            PagePicture pic(a);
            const bool drew = page.render_picture(&pic, loop_fonts);
            last_draw = env.clock;
            ++draws;
            if (snap && drew) {
              const int32_t w = static_cast<int32_t>(media.width), h = static_cast<int32_t>(media.height);
              media::Image image(a);
              image.create(static_cast<uint32_t>(w), static_cast<uint32_t>(h));
              graphics::Surface surface = image.surface(0);
              graphics::SoftwareRenderer2D renderer(surface, nullptr, &a);
              renderer.set_blend(graphics::BlendMode::Replace);
              renderer.fill_rect(graphics::Rect2D{0, 0, w, h}, pic.list.background() ? pic.list.background() : 0xFFFFFFFFu);
              paint::DisplayPainter painter(a, loop_fonts, &page.objects());
              painter.paint(renderer, pic.list, 0, 0, graphics::Rect2D{0, 0, w, h});
              ByteBuffer png(a);
              if (media::encode_png(image, 6, &png))
                if (FILE* f = fopen(getenv("PROBE_PNG"), "wb")) { fwrite(png.view().data(), 1, png.view().size(), f); fclose(f); }
              printf("probe: painted the page at +%llu ms to %s\n", static_cast<unsigned long long>(env.clock - clock_start), getenv("PROBE_PNG"));
              unsetenv("PROBE_PNG_AT");
            }
          }
        }
#ifdef PROBE_REAL_MEDIA
        printf("probe media: %llu pictures decoded in %.2f s, %llu copied, %llu copies refused\n", (unsigned long long)probe_media::decoded_frames, probe_media::decode_us / 1e6, (unsigned long long)probe_media::copies, (unsigned long long)probe_media::copy_failures);
#endif
        printf("browser loop: %u draws, clock +%llu ms\n", draws, static_cast<unsigned long long>(env.clock - 1700000000000ull));
      } else
      settle_page(page, env, getenv("PROBE_SETTLE") ? atoi(getenv("PROBE_SETTLE")) : 20000);
      { String t(a); page.timing_summary(&t); printf("timing after timers (clock %llu): %.*s\n", static_cast<unsigned long long>(env.clock), static_cast<int>(t.size()), t.view().data()); }
      if (getenv("PROBE_RENDER")) {
        struct rusage before;
        getrusage(RUSAGE_SELF, &before);
        printf("before render: peak rss %ld KiB\n", before.ru_maxrss);
        font::FontSet fonts(a);
        fonts.add_bundled_fonts();
        {   // (pictures are fetched when the page is drawn and their load events then change the page: drawn once, the events run, then drawn for the result, as the browser does)
          PagePicture first_pass(a);
          if (page.render_picture(&first_pass, fonts)) settle_page(page, env, 2000);
        }
        for (const char* k = getenv("PROBE_KEYS"); k && *k; ++k) {   // keys pressed first: t Tab, o F4 (a picker), e Enter, < > ^ v the arrows, everything else itself
          using Key = Page::FormKey;
          const Key key = *k == 't' ? Key::Tab : *k == 'o' ? Key::F4 : *k == 'e' ? Key::Enter : *k == '<' ? Key::Left : *k == '>' ? Key::Right : *k == '^' ? Key::Up : *k == 'v' ? Key::Down : Key::Character;
          page.key(key, *k, 0);
        }
        PagePicture picture(a);
        const bool ok = page.render_picture(&picture, fonts);
        struct rusage ru;
        getrusage(RUSAGE_SELF, &ru);
        { String t(a); page.timing_summary(&t); printf("timing: %.*s\n", static_cast<int>(t.size()), t.view().data()); }
        printf("render_picture %d, peak rss %ld KiB, heap now %llu KiB peak %llu KiB\n", ok ? 1 : 0, ru.ru_maxrss, (unsigned long long)(a.bytes >> 10), (unsigned long long)(a.peak >> 10));
        if (ok && getenv("PROBE_PNG")) {   // the page as a picture (the top of the viewport), written to the file
          const int32_t w = static_cast<int32_t>(media.width), h = static_cast<int32_t>(media.height);
          media::Image image(a);
          image.create(static_cast<uint32_t>(w), static_cast<uint32_t>(h));
          graphics::Surface surface = image.surface(0);
          graphics::SoftwareRenderer2D renderer(surface, nullptr, &a);
          renderer.set_blend(graphics::BlendMode::Replace);
          renderer.fill_rect(graphics::Rect2D{0, 0, w, h}, picture.list.background() ? picture.list.background() : 0xFFFFFFFFu);
          paint::DisplayPainter painter(a, fonts, &page.objects());
          painter.paint(renderer, picture.list, 0, 0, graphics::Rect2D{0, 0, w, h});
          ByteBuffer png(a);
          if (media::encode_png(image, 6, &png))
            if (FILE* f = fopen(getenv("PROBE_PNG"), "wb")) { fwrite(png.view().data(), 1, png.view().size(), f); fclose(f); }
          printf("page %d x %d, %llu display ops\n", picture.width(), picture.height(), (unsigned long long)picture.list.count());
          if (getenv("PROBE_OPS"))
            for (uint64_t i = 0; i < picture.list.count(); ++i) {
              const paint::Op& op = picture.list.op(i);
              const StringView t = op.kind == paint::OpKind::Text ? picture.list.text(op) : StringView();
              printf("op %llu kind %d rect %d,%d %dx%d color %08x node %u %.*s\n", (unsigned long long)i, static_cast<int>(op.kind), op.rect.x, op.rect.y, op.rect.width, op.rect.height, op.color, op.node, static_cast<int>(t.size()), t.data());
            }
        }
      }
      printf("%.*s\nerrors: %u\n", static_cast<int>(page.log().size()), page.log().data(), page.errors());
      printf("fetched %zu, console %zu\n", env.fetched.size(), env.console_lines.size());
      for (const std::string& f : env.fetched) printf("fetched: %.120s\n", f.c_str());
      for (const std::string& l : env.console_lines) printf("console: %.300s\n", l.c_str());
      for (const std::string& r : env.net.sent) printf("sent: %.*s\n", static_cast<int>(r.find('\n')), r.c_str());
      if (getenv("PROBE_PROFILE")) probe_profile::report();
      fflush(stdout);
      _Exit(0);
    }
  }
  if (const char* probe = getenv("PROBE")) {   // runs script files (comma separated: one document after the other) and prints what they logged (for looking at what an API has)
    std::vector<Visit> list;
    std::string names = probe;
    for (size_t at = 0; at <= names.size();) {
      size_t comma = names.find(',', at);
      if (comma == std::string::npos) comma = names.size();
      std::string script;
      if (FILE* f = fopen(names.substr(at, comma - at).c_str(), "rb")) { int c; while ((c = fgetc(f)) != EOF) script.push_back(static_cast<char>(c)); fclose(f); }
      list.push_back(Visit{"https://app.example/dir/page.html", script});
      at = comma + 1;
    }
    printf("%s\n", visits(list).c_str());
    return 0;
  }
  setvbuf(stdout, nullptr, _IONBF, 0);
  if (getenv("ONLY_GL")) {   // (just the WebGL and WebGPU tests)
    test_webgl();
    test_webgpu();
  RUN(test_webgpu_mapping);
  RUN(test_webgpu_compressed);
  RUN(test_webgpu_rg11b10);
  RUN(test_etc2_eac);
  RUN(test_webgpu_sliced_3d);
  RUN(test_webgl_pbo);
  RUN(test_webgl_compressed);
  RUN(test_webgl_bptc_astc);
    printf(g_failed ? "%d check(s) failed\n" : "webgl and webgpu tests passed\n", g_failed);
    return g_failed ? 1 : 0;
  }
  if (getenv("ONLY_MODULES")) {   // (just the ES module tests)
    test_modules();
    test_inserted_classic_scripts();
    printf(g_failed ? "%d check(s) failed\n" : "module tests passed\n", g_failed);
    return g_failed ? 1 : 0;
  }
  if (getenv("ONLY_WPT")) {   // (just the web-platform-tests derived suites)
    test_wpt();
    printf(g_failed ? "%d check(s) failed\n" : "wpt tests passed\n", g_failed);
    return g_failed ? 1 : 0;
  }
  if (getenv("ONLY_IFRAME")) {   // (just the frame tests)
    test_iframe();
    test_frame_pictures();
    test_interface_surface();
    test_reference_surface();
    printf(g_failed ? "%d check(s) failed\n" : "frame tests passed\n", g_failed);
    return g_failed ? 1 : 0;
  }
  if (getenv("ONLY_SW")) {   // (just the Cache API and service worker tests)
    test_cache_api();
    if (getenv("ONLY_SW")[0] == '2') test_service_workers(), test_service_worker_pictures();
    if (getenv("ONLY_SW")[0] == '3') test_webrtc();
    printf(g_failed ? "%d check(s) failed\n" : "service worker tests passed\n", g_failed);
    return g_failed ? 1 : 0;
  }
  if (getenv("ONLY_FONTS")) {   // (just the fonts of pages)
    test_page_fonts();
    test_script_fonts();
  RUN(test_font_settings);
    test_canvas_fonts();
    printf(g_failed ? "%d check(s) failed\n" : "page font tests passed\n", g_failed);
    return g_failed ? 1 : 0;
  }
  if (getenv("ONLY_LAYOUT")) {   // (just measuring while the page loads)
    test_early_layout();
  RUN(test_control_looks);
  RUN(test_sticky_wheel_direction);
  RUN(test_fixed_boxes);
    printf(g_failed ? "%d check(s) failed\n" : "measuring tests passed\n", g_failed);
    return g_failed ? 1 : 0;
  }
  if (getenv("ONLY_SMALL")) {
    test_sticky_wheel_direction();
    test_fixed_boxes();
    test_frame_pictures();
    test_transformed_geometry();
    test_kept_layout();
    test_sideways_and_lazy();
    test_many_frames();
    printf(g_failed ? "%d check(s) failed\n" : "sticky, wheel and direction tests passed\n", g_failed);
    return g_failed ? 1 : 0;
  }
  if (getenv("ONLY_FORMS")) {   // (just the looks of form controls)
    test_control_looks();
    printf(g_failed ? "%d check(s) failed\n" : "form control tests passed\n", g_failed);
    return g_failed ? 1 : 0;
  }
  if (getenv("ONLY_SVG")) {   // (just the filters and the text of drawings)
    test_styled_svg();
    test_svg_filters_and_text();
    test_svg_web_font();
    printf(g_failed ? "%d check(s) failed\n" : "drawing tests passed\n", g_failed);
    return g_failed ? 1 : 0;
  }
  if (argc > 1) {   // (a scratch: PageTest 'script' prints what the script logs, with timers run)
    printf("%s\n", run_async(argv[1], "https://app.example/dir/page.html", wpt_site, 4000).c_str());
    return 0;
  }
  RUN(test_tree);
  RUN(test_attributes);
  RUN(test_style);
  RUN(test_selectors_js);
  RUN(test_events);
  RUN(test_event_handler_properties);
  RUN(test_timers_and_window);
  RUN(test_shadow_rendering);
  RUN(test_url);
  RUN(test_search_params);
  RUN(test_headers);
  RUN(test_blob_text);
  RUN(test_abort);
  RUN(test_fetch);
  RUN(test_xhr);
  RUN(test_fetch_wire);
  RUN(test_storage);
  RUN(test_cookies_web);
  RUN(test_navigation);
  RUN(test_clipboard);
  RUN(test_wasm);
  RUN(test_cache_api);
  RUN(test_service_workers);
  RUN(test_service_worker_pictures);
  RUN(test_webrtc);
  RUN(test_messaging);
  RUN(test_history_api);
  RUN(test_scripts_during_load);
  RUN(test_page_rendering);
  RUN(test_pointer_events);
  RUN(test_clicks_and_resize);
  RUN(test_external_and_errors);
  RUN(test_document_encoding);
  RUN(test_modules);
  RUN(test_inserted_classic_scripts);
  RUN(test_canvas_taint);
  RUN(test_crossorigin_scripts_and_styles);
  RUN(test_internal_names_hidden);
  RUN(test_inline_script_lines);
  RUN(test_worker_import_muting);
  RUN(test_script_error_muting);
  RUN(test_images);
  RUN(test_page_fonts);
  RUN(test_script_fonts);
  RUN(test_inner_scrolling);
  RUN(test_keyboard_focus);
  RUN(test_early_layout);
  RUN(test_ranges_and_points);
  RUN(test_base_href);
  RUN(test_control_looks);
  RUN(test_sticky_wheel_direction);
  RUN(test_fixed_boxes);
  RUN(test_frame_pictures);
  RUN(test_transformed_geometry);
  RUN(test_kept_layout);
  RUN(test_sideways_and_lazy);
  RUN(test_inline_handlers);
  RUN(test_right_to_left_overflow);
  RUN(test_svg_motion);
  RUN(test_foreign_object);
  RUN(test_webgl_drawing_buffer_after_composite);
  RUN(test_foreign_object_painting);
  RUN(test_svg_geometry);
  RUN(test_caret_by_pointer);
  RUN(test_date_parts);
  RUN(test_color_panel);
  RUN(test_many_frames);
  RUN(test_styled_svg);
  RUN(test_svg_transforms_and_masks);
  RUN(test_svg_filters_and_text);
  RUN(test_svg_web_font);
  RUN(test_canvas_fonts);
  RUN(test_picture_paint);
  RUN(test_canvas_scripts);
  RUN(test_canvas_to_blob);
  RUN(test_webgl);
  RUN(test_webgpu);
  RUN(test_webgpu_mapping);
  RUN(test_webgpu_compressed);
  RUN(test_webgpu_rg11b10);
  RUN(test_etc2_eac);
  RUN(test_webgpu_sliced_3d);
  RUN(test_webgl_pbo);
  RUN(test_webgl_compressed);
  RUN(test_webgl_bptc_astc);
  RUN(test_page_text);
  RUN(test_page_text_right_to_left);
  RUN(test_streamed_video);
  RUN(test_video);
  RUN(test_audio);
  RUN(test_media_api);
  RUN(test_mse);
  RUN(test_eme);
  RUN(test_eme_playback);
  RUN(test_blob_media);
  RUN(test_webm_page);
  RUN(test_text_tracks);
  RUN(test_dash_page);
  RUN(test_dashjs);
  RUN(test_fullscreen);
  RUN(test_fullscreen_more);
  RUN(test_picture_in_picture);
  RUN(test_platform);
  RUN(test_fetch_xhr_full);
  RUN(test_streams);
  RUN(test_forms);
  RUN(test_table_wrap);
  RUN(test_details_and_dialog);
  RUN(test_template);
  RUN(test_iframe);
  RUN(test_interface_surface);
  RUN(test_reference_surface);
  RUN(test_svg);
  RUN(test_svg_references);
  RUN(test_input_more);
  RUN(test_date_values);
  RUN(test_date_picker);
  RUN(test_resize_handle);
  RUN(test_image_button);
  RUN(test_wpt);
  if (g_failed) {
    printf("%d check(s) failed\n", g_failed);
    return 1;
  }
  printf("page tests passed\n");
  return 0;
}
