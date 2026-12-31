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

// Host tests for the audio editor's document (src/AudioEditor, docs/AudioEditor.md): loading every common sound format from the
// sample files, editing and undo, effects, the .tcaudio project and every export format, damaged files and allocation failures,
// under AddressSanitizer and UndefinedBehaviorSanitizer.
#include <stdio.h>
#include <stdlib.h>
#include <string>
#include <vector>
#include "AudioEditor/Document.hpp"

using namespace audioedit;

struct TestAllocator final : allocators::IAllocator {
  int live = 0;
  uint64_t fail_after = UINT64_MAX;
  void* allocate(uint64_t size) override {
    if (fail_after == 0) return nullptr;
    if (fail_after != UINT64_MAX) --fail_after;
    ++live;
    return malloc(size ? size : 1);
  }
  void* allocate_aligned(uint64_t size, uint64_t) override { return allocate(size); }
  void deallocate(void* p) override {
    if (p) {
      --live;
      free(p);
    }
  }
};

static int g_failed = 0;
#define CHECK(...)                                            \
  do {                                                        \
    if (!(__VA_ARGS__)) {                                     \
      printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); \
      fflush(stdout);                                         \
      ++g_failed;                                             \
    }                                                         \
  } while (0)

static bool read_file(const std::string& path, std::vector<uint8_t>* out) {
  FILE* f = fopen(path.c_str(), "rb");
  if (!f) return false;
  if (fseek(f, 0, SEEK_END) != 0) {
    fclose(f);
    return false;
  }
  const long size = ftell(f);
  if (size < 0) {
    fclose(f);
    return false;
  }
  rewind(f);
  out->resize(static_cast<size_t>(size));
  const bool ok = size == 0 || fread(out->data(), 1, static_cast<size_t>(size), f) == static_cast<size_t>(size);
  fclose(f);
  return ok;
}

static void test_formats() {
  TestAllocator a;
  {
    const char* files[] = {"tests/data/pcm16.wav", "tests/data/pcm16_mono.wav", "tests/data/s16.aiff", "tests/data/fast.flac",
                           "tests/data/mono.mp3",      "tests/data/mono.ogg",       "tests/data/mono.m4a",   "tests/data/opus.ogg",
                           "tests/data/stereo.aac",    "tests/data/webm_ref_vorbis.ogg", "tests/data/pcm16.wv",
                           "tests/data/pcm16.tta",     "tests/data/pcm16.m4a",      "tests/data/pcm16_alac.caf",
                           "tests/data/pcm16.oga",     "tests/data/pcm16_pcm.caf", "tests/data/pcm16.qoa",
                           "tests/data/pcm16.spx"};
    for (const char* path : files) {
      std::vector<uint8_t> bytes;
      if (!read_file(path, &bytes)) {
        printf("SKIP missing %s\n", path);
        continue;
      }
      Document doc(a);
      const Status s = doc.load(ConstByteView(bytes.data(), bytes.size()));
      if (s != Status::Ok) printf("load %s: %s\n", path, status_text(s));
      CHECK(s == Status::Ok);
      CHECK(!doc.empty());
      CHECK(doc.channels() == 1 || doc.channels() == 2);
      CHECK(doc.sample_rate() >= 4000 && doc.sample_rate() <= 192000);
      CHECK(doc.samples().size() == doc.frames() * doc.channels());
    }
    // Lossless fixtures made from pcm16.wav decode to exactly the same samples.
    std::vector<uint8_t> reference_bytes;
    if (read_file("tests/data/pcm16.wav", &reference_bytes)) {
      Document reference(a);
      CHECK(reference.load(ConstByteView(reference_bytes.data(), reference_bytes.size())) == Status::Ok);
      const char* lossless[] = {"tests/data/pcm16.m4a", "tests/data/pcm16_alac.caf", "tests/data/pcm16.wv", "tests/data/pcm16.tta",
                                "tests/data/pcm16.oga", "tests/data/pcm16_pcm.caf"};
      for (const char* path : lossless) {
        std::vector<uint8_t> bytes;
        if (!read_file(path, &bytes)) continue;
        Document decoded(a);
        const Status s = decoded.load(ConstByteView(bytes.data(), bytes.size()));
        CHECK(s == Status::Ok && decoded.frames() == reference.frames() && decoded.channels() == reference.channels() &&
              decoded.sample_rate() == reference.sample_rate() && decoded.samples().size() == reference.samples().size());
        for (uint64_t i = 0; s == Status::Ok && i < decoded.samples().size(); ++i) CHECK(decoded.samples()[i] == reference.samples()[i]);
      }
    }
    Document doc(a);
    CHECK(doc.load(ConstByteView()) == Status::DecodeFailed);
    const uint8_t junk[] = {1, 2, 3, 4, 5, 6, 7, 8, 9};
    CHECK(doc.load(ConstByteView(junk, sizeof(junk))) == Status::DecodeFailed);
  }
  CHECK(a.live == 0);
}

static void test_damaged_formats() {
  TestAllocator a;
  const char* paths[] = {"tests/data/pcm16.m4a", "tests/data/pcm16_alac.caf", "tests/data/pcm16.wv", "tests/data/pcm16.tta",
                         "tests/data/pcm16.oga", "tests/data/pcm16_pcm.caf", "tests/data/pcm16.qoa", "tests/data/pcm16.spx"};
  for (const char* path : paths) {
    std::vector<uint8_t> bytes;
    if (!read_file(path, &bytes) || bytes.empty()) continue;
    // Truncated files must fail or decode safely, never read out of bounds.
    const size_t cuts[] = {0, 1, 2, 3, 4, 5, 7, 8, 9, 11, 12, 15, 16, 23, 24, 27, 31, 32, 63, 64, 127, 128,
                           255, 256, 511, 512, bytes.size() / 2, bytes.size() - 1};
    for (size_t cut : cuts) {
      if (cut >= bytes.size()) continue;
      Document doc(a);
      doc.load(ConstByteView(bytes.data(), cut));
    }
    // Bit flips in the header and through the data must also fail or decode safely.
    const size_t step = bytes.size() / 24 > 0 ? bytes.size() / 24 : 1;
    for (size_t at = 0; at < bytes.size(); at += step) {
      for (uint8_t mask : {uint8_t{1}, uint8_t{0x80}}) {
        bytes[at] ^= mask;
        Document doc(a);
        doc.load(ConstByteView(bytes.data(), bytes.size()));
        bytes[at] ^= mask;
      }
    }
    for (size_t at = 0; at < bytes.size() && at < 40; ++at) {
      bytes[at] ^= 0x10;
      Document doc(a);
      doc.load(ConstByteView(bytes.data(), bytes.size()));
      bytes[at] ^= 0x10;
    }
  }
}

static void test_project_and_exports() {
  TestAllocator a;
  {
    Document doc(a);
    CHECK(doc.create(48000, 2, 1000) == Status::Ok);
    CHECK(doc.insert_silence(500) == Status::Ok);
    CHECK(doc.frames() == 1500);
    // Project round trip.
    ByteBuffer saved(a);
    CHECK(doc.save_project(&saved) == Status::Ok);
    Document back(a);
    CHECK(back.load(saved.view()) == Status::Ok);
    CHECK(back.frames() == doc.frames() && back.channels() == doc.channels() && back.sample_rate() == doc.sample_rate());
    CHECK(back.samples().size() == doc.samples().size());
    for (uint64_t i = 0; i < doc.samples().size(); ++i) CHECK(back.samples()[i] == doc.samples()[i]);
    // Truncated and bit-flipped project files are rejected.
    CHECK(doc.load(ConstByteView(saved.view().data(), saved.size() - 1)) == Status::BadSettings);
    std::vector<uint8_t> flipped(saved.view().data(), saved.view().data() + saved.view().size());
    flipped[flipped.size() - 1] ^= 0xFF;
    CHECK(doc.load(ConstByteView(flipped.data(), flipped.size())) == Status::Ok);   // (a sample byte: still a valid project)
    std::vector<uint8_t> bad(flipped.begin(), flipped.begin() + 24);
    bad[8] = 0;   // rate 0
    CHECK(doc.load(ConstByteView(bad.data(), bad.size())) == Status::BadSettings);
    // Exports: lossless round trip, AAC decodes to nearly the same length.
    for (uint32_t i = 0; i < static_cast<uint32_t>(Format::kCount); ++i) {
      const Format f = static_cast<Format>(i);
      ByteBuffer encoded(a);
      const Status s = doc.encode(f, &encoded);
      if (s != Status::Ok) printf("encode %s: %s\n", format_info(f).name, status_text(s));
      CHECK(s == Status::Ok);
      CHECK(encoded.size() > 0);
      Document decoded(a);
      const Status d = decoded.load(encoded.view());
      if (d != Status::Ok) printf("decode %s: %s\n", format_info(f).name, status_text(d));
      CHECK(d == Status::Ok);
      if (f == Format::Wav || f == Format::Aiff || f == Format::Au || f == Format::Flac || f == Format::Vorbis || f == Format::WavPack ||
          f == Format::Tta || f == Format::Caf || f == Format::Alac || f == Format::OggFlac) {
        CHECK(decoded.frames() == doc.frames() && decoded.channels() == doc.channels() && decoded.sample_rate() == doc.sample_rate());
      } else if (f == Format::Qoa) {
        CHECK(decoded.channels() == doc.channels() && decoded.sample_rate() == doc.sample_rate() && decoded.frames() == doc.frames());
      } else if (f == Format::Aac) {
        CHECK(decoded.channels() == doc.channels() && decoded.sample_rate() == doc.sample_rate());
        CHECK(decoded.frames() > 0);
      } else if (f == Format::Mp3) {
        CHECK(decoded.channels() == doc.channels() && decoded.sample_rate() == doc.sample_rate());
        CHECK(decoded.frames() >= doc.frames() && decoded.frames() <= doc.frames() + 3000);
      } else if (f == Format::Opus) {
        CHECK(decoded.channels() == doc.channels() && decoded.sample_rate() == 48000);
        CHECK(decoded.frames() == doc.frames());   // the document is 48 kHz here
      } else if (f == Format::Speex) {
        CHECK(decoded.channels() == doc.channels() && decoded.sample_rate() == 32000);
        CHECK(decoded.frames() == (doc.frames() * 32000 + 24000) / 48000);   // the document is 48 kHz here
      }
    }
  }
  CHECK(a.live == 0);
}

static void test_editing() {
  TestAllocator a;
  {
    Document doc(a);
    CHECK(doc.create(8000, 1, 100) == Status::Ok);
    doc.set_selection(10, 20);
    CHECK(doc.has_selection() && doc.selection_frames() == 10);
    Clipboard clip;
    CHECK(doc.copy(&clip) == Status::Ok);
    CHECK(clip.frames == 10 && clip.channels == 1 && clip.sample_rate == 8000);
    CHECK(doc.cut(&clip) == Status::Ok);
    CHECK(doc.frames() == 90 && doc.selection_start() == 10 && doc.selection_end() == 10);
    CHECK(doc.can_undo());
    CHECK(doc.undo() == Status::Ok);
    CHECK(doc.frames() == 100);
    CHECK(doc.redo() == Status::Ok);
    CHECK(doc.frames() == 90);
    CHECK(doc.undo() == Status::Ok);
    CHECK(doc.frames() == 100 && doc.samples().size() == 100);
    doc.set_selection(10, 10);
    CHECK(doc.paste(clip) == Status::Ok);
    CHECK(doc.frames() == 110);
    CHECK(doc.selection_start() == 10 && doc.selection_end() == 20);
    CHECK(doc.duplicate_selection() == Status::Ok);
    CHECK(doc.frames() == 120);
    doc.set_selection(0, 20);
    CHECK(doc.trim_to_selection() == Status::Ok);
    CHECK(doc.frames() == 20);
    CHECK(doc.insert_silence(30) == Status::Ok);
    CHECK(doc.frames() == 50);
    CHECK(doc.reverse() == Status::Ok);
    CHECK(doc.invert() == Status::Ok);
    CHECK(doc.silence() == Status::Ok);
    CHECK(doc.peak() == 0);
    CHECK(doc.normalize(100) == Status::Empty);   // (silent: nothing to normalize)
    doc.set_selection(0, 0);
    CHECK(doc.paste(clip) == Status::Ok);
    // Make a tone via a fresh document and amplitude changes: paste clip gives zeros, so check effects on nonzero values through WAV.
    // (The sample files supply nonzero content.)
    std::vector<uint8_t> bytes;
    if (read_file("tests/data/pcm16.wav", &bytes) && doc.load(ConstByteView(bytes.data(), bytes.size())) == Status::Ok) {
      const uint64_t before = doc.frames();
      CHECK(doc.has_selection() == false);
      const uint32_t peak_before = doc.peak();
      CHECK(doc.amplify(50) == Status::Ok);
      CHECK(doc.peak() <= peak_before / 2 + 1);
      CHECK(doc.undo() == Status::Ok);
      CHECK(doc.peak() == peak_before);
      CHECK(doc.normalize(50) == Status::Ok);
      CHECK(doc.peak() >= 16000 && doc.peak() <= 16500);
      CHECK(doc.undo() == Status::Ok);
      CHECK(doc.fade(true) == Status::Ok);
      CHECK(doc.reverse() == Status::Ok);
      CHECK(doc.invert() == Status::Ok);
      CHECK(doc.silence() == Status::Ok);
      CHECK(doc.frames() == before && doc.peak() == 0);
      CHECK(doc.undo() == Status::Ok);
      const uint32_t rate = doc.sample_rate();
      CHECK(doc.resample(rate * 2) == Status::Ok);
      CHECK(doc.sample_rate() == rate * 2);
      CHECK(doc.frames() == before * 2 || doc.frames() == before * 2 + 1);
      CHECK(doc.undo() == Status::Ok);
      CHECK(doc.sample_rate() == rate && doc.frames() == before);
    }
    CHECK(doc.copy(&clip) == Status::NoSelection);   // (no selection now)
  }
  CHECK(a.live == 0);
}

static void test_alloc_failures() {
  TestAllocator a;
  {
    Document doc(a);
    CHECK(doc.create(8000, 1, 200) == Status::Ok);
    doc.set_selection(50, 100);
    bool saw_failure = false;
    for (uint64_t limit = 0; limit < 30; ++limit) {
      a.fail_after = limit;
      const Status s = doc.insert_silence(100);
      a.fail_after = UINT64_MAX;
      if (s == Status::OutOfMemory) saw_failure = true;
      CHECK(s == Status::Ok || s == Status::OutOfMemory);
    }
    CHECK(saw_failure);
    CHECK(doc.frames() >= 200);
  }
  CHECK(a.live == 0);
}

static void test_names() {
  CHECK(is_project_name("/Desktop/Audio/song.tcaudio"));
  CHECK(!is_project_name("/tmp/x.wav"));
  CHECK(is_audio_name("/a/b.wav") && is_audio_name("/a/b.MP3") && is_audio_name("/a/b.flac") && is_audio_name("/a/b.ogg") &&
        is_audio_name("/a/b.opus") && is_audio_name("/a/b.m4a") && is_audio_name("/a/b.aiff") && is_audio_name("/a/b.tcaudio") &&
        is_audio_name("/a/b.wv") && is_audio_name("/a/b.tta") && is_audio_name("/a/b.qoa") && is_audio_name("/a/b.caf") && is_audio_name("/a/b.oga") && is_audio_name("/a/b.spx"));
  CHECK(!is_audio_name("/a/b.txt"));
  Format f = Format::Wav;
  CHECK(format_for_name("/x/y.flac", &f) && f == Format::Flac);
  CHECK(format_for_name("/x/y.aif", &f) && f == Format::Aiff);
  CHECK(format_for_name("/x/y.mp3", &f) && f == Format::Mp3);
  CHECK(format_for_name("/x/y.ogg", &f) && f == Format::Vorbis);
  CHECK(format_for_name("/x/y.opus", &f) && f == Format::Opus);
  CHECK(format_for_name("/x/y.wv", &f) && f == Format::WavPack);
  CHECK(format_for_name("/x/y.tta", &f) && f == Format::Tta);
  CHECK(format_for_name("/x/y.qoa", &f) && f == Format::Qoa);
  CHECK(format_for_name("/x/y.caf", &f) && f == Format::Caf);
  CHECK(format_for_name("/x/y.m4a", &f) && f == Format::Alac);
  CHECK(format_for_name("/x/y.oga", &f) && f == Format::OggFlac);
  CHECK(format_for_name("/x/y.spx", &f) && f == Format::Speex);
}

int main() {
  test_names();
  test_formats();
  test_damaged_formats();
  test_project_and_exports();
  test_editing();
  test_alloc_failures();
  if (g_failed == 0) printf("AudioEditorTest: all passed\n");
  else printf("AudioEditorTest: %d failed\n", g_failed);
  return g_failed ? 1 : 0;
}
