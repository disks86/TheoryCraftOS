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

// Fetches a model by its name (ModelName.hpp) into the store (ModelStore.hpp):
//
//   ModelDownload download(store, network, options);
//   ModelRecord record(allocator);
//   const ModelResult r = download.run("qwen3:4b", &progress, &record);      // takes as long as it takes: on a thread of its own
//   if (r != ModelResult::Ok) show(result_text(r), download.detail());
//
// The registries (registry.ollama.ai, and Hugging Face, which answers the same way for every repository with GGUF files) speak the protocol container
// images are distributed with: GET /v2/<namespace>/<repository>/manifests/<tag> answers with a list of files, each named by its SHA-256 ("digest"), and
// /v2/<namespace>/<repository>/blobs/<digest> gives one. Everything that arrives is checked against its digest.
//
// A download that stops (cancelled, network gone, power cut) leaves what it has, and the next run() of the same name goes on from there if the server still
// offers the same file. A broken connection is taken up again a few times before giving up.
#pragma once
#include <stdint.h>
#include "Ai/ModelName.hpp"
#include "Ai/ModelStore.hpp"
#include "Ai/Value.hpp"
#include "Allocators/IAllocator.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/String.hpp"
#include "Utility/StringView.hpp"

namespace ai {

// The way to the servers (HttpModelNetwork; the tests have a pretended one).
class IModelNetwork {
 public:
  using Sink = bool (*)(void* context, ConstByteView bytes);
  // Small answers. True if one arrived whole, whatever its status; *status is the HTTP status (0: no connection) and *body what came with it, also for an error.
  virtual bool fetch(StringView url, StringView accept, uint64_t max_bytes, String* body, uint32_t* status) = 0;
  // POSTs `body` with `content_type`. True if an answer arrived whole, whatever its status, as fetch() says.
  virtual bool post(StringView url, StringView content_type, ConstByteView body, uint64_t max_bytes, String* answer, uint32_t* status) = 0;
  // Streams the bytes from `offset` on (a Range request). *start says, before the first bytes are given to `sink`, where what comes really starts: 0 if the
  // server ignored the range. `cancel` (may be null) is watched at least a few times a second, also while nothing arrives. True if all of it arrived; the body
  // of an error answer is not given to `sink`.
  virtual bool download(StringView url, uint64_t offset, uint64_t* start, Sink sink, void* context, const bool* cancel) = 0;
  // Why the last call failed, for the status line.
  virtual StringView last_error() const = 0;

 protected:
  constexpr IModelNetwork() = default;
  ~IModelNetwork() = default;
};

// What a manifest lists, as far as it is of use here. Empty digest: not there.
struct ModelManifest {
  explicit ModelManifest(allocators::IAllocator& a) : model(a), media(a), config(a), params(a), system(a) {}
  struct Blob {
    explicit Blob(allocators::IAllocator& a) : digest(a) {}
    String digest;
    uint64_t bytes = 0;
  };
  Blob model, media, config, params, system;      // media: its part that sees or hears
};
// Ok, ServerError (not a manifest), NotAModel (no GGUF file in it), SplitModel, Unsupported (an adapter for another model) or OutOfMemory.
[[nodiscard]] ModelResult parse_manifest(StringView text, ModelManifest* out);
// The config blob: family, parameters and quantization of *out. False if it is not one.
[[nodiscard]] bool parse_model_config(StringView text, ModelRecord* out);
// The few lines a Git repository keeps in place of a large file ("version https://git-lfs...", "oid sha256:...", "size ...").
// Which of a repository's files ({"siblings": [{"rfilename": ...}]}) is the part that sees or hears of the model in `file`: one named "mmproj..." in the same folder, the one with
// 16-bit numbers if there are several. "": none.
[[nodiscard]] bool choose_media_file(const Value& info, StringView file, String* out);
[[nodiscard]] bool parse_lfs_pointer(StringView text, ModelManifest::Blob* out);

struct DownloadOptions {
  // Asked before anything large is fetched: can the engine run this GGUF architecture ("qwen3")? "" when the server does not say. Null: everything is fetched.
  bool (*supported)(void* context, StringView family) = nullptr;
  void* context = nullptr;
  // How often a connection that breaks (without having brought at least a megabyte) is tried again: after 1, 2, 4, 8, 16, 30, 30... seconds.
  uint32_t retries = 5;
};

class ModelDownload {
 public:
  ModelDownload(ModelStore& store, IModelNetwork& network, const DownloadOptions& options = {})
      : store_(store), network_(network), options_(options), detail_(store.allocator()) {}

  // Fetches the model. `progress` may be null; *record (may be null) is what was stored. Ok at once if the store already has exactly this file.
  [[nodiscard]] ModelResult run(StringView name, ModelProgress* progress, ModelRecord* record = nullptr);
  // After a failure: the technical reason (an address, what the network said), or "".
  StringView detail() const { return detail_; }

 private:
  ModelResult ask(const ModelName& name, ProgressReporter& report, ModelRecord* record, String* url, String* media_url);
  ModelResult ask_registry(const ModelName& name, ProgressReporter& report, ModelRecord* record, String* url, String* media_url);
  ModelResult ask_file(const ModelName& name, ProgressReporter& report, ModelRecord* record, String* url, String* media_url);
  ModelResult ask_pointer(const ModelName& name, StringView file, ProgressReporter& report, ModelManifest::Blob* blob, String* url);
  ModelResult fetch(StringView url, StringView accept, uint64_t limit, ProgressReporter& report, String* body);
  ModelResult fetch_blob(const ModelName& name, const ModelManifest::Blob& blob, ProgressReporter& report, String* body);
  // One of the model's files: what is missing of it. `before`: the bytes of those before it.
  struct Piece {
    ModelFile file;
    StringView folder, digest, url;
    uint64_t bytes, before, all;
  };
  ModelResult prepare(const ModelRecord& record);
  ModelResult transfer(const Piece& piece, ProgressReporter& report);
  bool pause(uint32_t attempt, ProgressReporter& report);
  void explain(StringView what, StringView why = {});

  ModelStore& store_;
  IModelNetwork& network_;
  DownloadOptions options_;
  String detail_;
};

}  // namespace ai
