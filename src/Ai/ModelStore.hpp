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

// Where the assistant keeps its models. Each has a folder of its own, /AppStore/Assistant/Models/<folder> (ModelName::folder), with
//
//   model.000, model.001, ...   the GGUF file, cut into parts of at most 2 GiB: the primary volume is FAT32, whose files end at 4 GiB
//   media.000, ...              the model's part that sees or hears (MediaEncoder.hpp), another GGUF file, if it has one
//   model.json                  what the model is (ModelRecord). Written last, so a folder without it is an unfinished download or copy
//   download.json               while unfinished: which file the parts are of, so that a later try can go on where this one stopped (ModelDownload)
//
// What the files say is checked like anything from outside: a damaged one makes the model "unfinished", which the user can fetch again or delete.
// The functions may be called from several threads, but only one at a time may download or import a given model.
#pragma once
#include <stdint.h>
#include "Ai/ModelName.hpp"
#include "Ai/ModelSource.hpp"
#include "Ai/Value.hpp"
#include "Allocators/IAllocator.hpp"
#include "Crypto/Crypto.hpp"
#include "FileSystem/IFileSystem.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/ByteBuffer.hpp"
#include "Utility/String.hpp"
#include "Utility/UniquePointer.hpp"

namespace ai {

constexpr uint64_t kModelPartBytes = uint64_t{2} << 30;
constexpr uint64_t kMaxModelBytes = uint64_t{1} << 40;      // (larger than any model there is: a size beyond it is nonsense)

// The files a model has.
enum class ModelFile : uint8_t { Weights, Media };

struct ModelRecord {
  explicit ModelRecord(allocators::IAllocator& a) : name(a), folder(a), family(a), parameters(a), quantization(a), system(a), digest(a), media_digest(a), media_problem(a) {}
  String name;             // ModelName::display
  String folder;
  String family;           // the GGUF architecture: "qwen3"; "" if not known
  String parameters;       // "4B"
  String quantization;     // "Q4_K_M"
  uint64_t bytes = 0;
  String system;           // the system prompt that came with it
  Value params;            // an object with the sampling settings that came with it (temperature, top_p, stop, ...)
  String digest;           // "sha256:<64 hex digits>" of the whole file
  // The part that sees or hears.
  uint64_t media_bytes = 0;      // 0: none
  String media_digest;
  bool pictures = false, sounds = false;      // what it takes
  String media_problem;    // why one that was there cannot be used, in plain words
};

// What stopped a download or an import, or Ok. result_text() says it to the user.
enum class ModelResult : uint8_t {
  Ok,
  Cancelled,
  BadName,          // not the name of a model
  NoConnection,     // the server cannot be reached, or the connection kept breaking
  NoSuchModel,      // the server does not know it
  NeedsLogin,       // only for people who signed in or accepted terms
  ServerError,      // the server's answer makes no sense, or it says it has trouble
  NotAModel,        // no GGUF file in it
  MediaPart,        // only the part of a model that sees or hears
  SplitModel,       // published as several files
  Unsupported,      // an architecture the engine cannot run
  OtherVersion,     // a different file of the same name is already here
  NotEnoughSpace,   // found out before it began
  DiskFull,         // while writing
  FileError,
  Damaged,          // the checksum is wrong
  OutOfMemory,
};
// Plain words: what happened and what to do about it.
StringView result_text(ModelResult result);

enum class ModelPhase : uint8_t { Idle, Asking, Checking, Downloading, Copying, Preparing };      // (Preparing: what was downloaded is made into something else)

// How far it is, shared by the thread that works and the one that draws. The worker writes everything but `cancel`, which the other thread sets: use the
// functions. `changed` is called on the worker's thread, at most about five times a second (and at each new phase).
struct ModelProgress {
  ModelPhase phase = ModelPhase::Idle;      // Checking: the part that is already here is read again before the download goes on
  bool cancel = false;
  uint64_t done = 0, total = 0;             // bytes
  uint64_t bytes_per_second = 0;            // 0: not known (yet)
  void (*changed)(void* context, const ModelProgress& progress) = nullptr;
  void* context = nullptr;

  ModelPhase current_phase() const { return __atomic_load_n(&phase, __ATOMIC_RELAXED); }
  uint64_t bytes_done() const { return __atomic_load_n(&done, __ATOMIC_RELAXED); }
  uint64_t bytes_total() const { return __atomic_load_n(&total, __ATOMIC_RELAXED); }
  uint64_t speed() const { return __atomic_load_n(&bytes_per_second, __ATOMIC_RELAXED); }
  void request_cancel() { __atomic_store_n(&cancel, true, __ATOMIC_RELAXED); }
  bool cancelled() const { return __atomic_load_n(&cancel, __ATOMIC_RELAXED); }
};

// Time, for tests to replace: the kernel's clock and sleep when null.
struct ModelClock {
  uint64_t (*now_ms)(void* context) = nullptr;
  void (*sleep_ms)(void* context, uint32_t ms) = nullptr;
  void* context = nullptr;
  uint64_t now() const;
  void sleep(uint32_t ms) const;
};

// The worker's side of a ModelProgress (which may be null): limits how often `changed` is called and works out the speed.
class ProgressReporter {
 public:
  ProgressReporter(ModelProgress* progress, const ModelClock& clock) : progress_(progress), clock_(clock) {}
  void phase(ModelPhase phase, uint64_t done, uint64_t total);
  void advance(uint64_t done);
  bool cancelled() const { return progress_ && progress_->cancelled(); }
  const bool* cancel_flag() const { return progress_ ? &progress_->cancel : nullptr; }

 private:
  void tell(uint64_t now);
  ModelProgress* progress_;
  const ModelClock& clock_;
  uint64_t told_ms_ = 0, measured_ms_ = 0, measured_bytes_ = 0;
};

// Writes a model's parts one after the other, through a buffer, and hashes what it wrote.
class PartWriter {
 public:
  // `folder` is the path of the model's folder and must outlive this. The parts already there hold `have` bytes, which `hasher` was fed.
  PartWriter(allocators::IAllocator& allocator, filesystem::IFileSystem& files, StringView folder, uint64_t part_bytes, uint64_t have, crypto::Hasher& hasher, ModelFile file = ModelFile::Weights)
      : files_(files), folder_(folder), which_(file), part_bytes_(part_bytes), written_(have), hasher_(hasher), buffer_(allocator) {}
  [[nodiscard]] filesystem::Status append(ConstByteView bytes);
  // Writes what is in the buffer and pushes it to the medium.
  [[nodiscard]] filesystem::Status flush();
  uint64_t size() const { return written_ + buffer_.size(); }

 private:
  filesystem::Status write_buffer();
  filesystem::IFileSystem& files_;
  StringView folder_;
  ModelFile which_;
  uint64_t part_bytes_, written_, unflushed_ = 0;
  crypto::Hasher& hasher_;
  ByteBuffer buffer_;
  UniquePointer<filesystem::IFile> file_;
  uint64_t open_part_ = ~uint64_t{0};
};

class ModelStore {
 public:
  // A download or copy that stopped on the way.
  struct Unfinished {
    explicit Unfinished(allocators::IAllocator& a) : name(a) {}
    String name;
    uint64_t done = 0, total = 0;      // bytes; total 0: not known
    bool resumable = false;            // a download can go on (a copy starts again)
  };
  // What download.json says.
  struct State {
    explicit State(allocators::IAllocator& a) : name(a), digest(a), media_digest(a) {}
    String name, digest, media_digest;      // (the last empty: no such file)
    uint64_t total = 0, media_total = 0;
  };

  ModelStore(allocators::IAllocator& allocator, filesystem::IFileSystem& files, uint64_t part_bytes = kModelPartBytes, const ModelClock& clock = {})
      : allocator_(allocator), files_(files), part_bytes_(part_bytes ? part_bytes : kModelPartBytes), clock_(clock) {}

  // The finished models, by name. False if the folder cannot be read or memory ran out (no folder yet: no models).
  [[nodiscard]] bool list(List<ModelRecord>* out);
  [[nodiscard]] bool list_unfinished(List<Unfinished>* out);
  // The finished model of that name (any way of writing it that parse_model_name() takes).
  [[nodiscard]] bool find(StringView name, ModelRecord* out);
  // The model's bytes. Null if the parts are not all there.
  [[nodiscard]] UniquePointer<SplitFileSource> open(const ModelRecord& model);
  // Those of its part that sees or hears.
  [[nodiscard]] UniquePointer<SplitFileSource> open_media(const ModelRecord& model);
  // Deletes a model, finished or not. True if it is gone; false also while it is in use (then nothing was deleted).
  [[nodiscard]] bool remove(StringView name);
  // Copies a GGUF file the user has into the store. record->name is the name it gets ("" : made from the file's name, "local/..."); family, parameters,
  // quantization, system and params are kept as the caller filled them in; the rest is filled in here. A copy that does not finish is deleted.
  // Its part that sees or hears is taken along if it lies beside it: a file with "mmproj" in its name that fits the model.
  [[nodiscard]] ModelResult import_file(StringView path, ModelRecord* record, ModelProgress* progress);

  // ---- for ModelDownload
  allocators::IAllocator& allocator() const { return allocator_; }
  filesystem::IFileSystem& files() const { return files_; }
  uint64_t part_bytes() const { return part_bytes_; }
  const ModelClock& clock() const { return clock_; }
  // "<models folder>/<folder>" or "<models folder>/<folder>/<file>".
  [[nodiscard]] bool path_of(StringView folder, StringView file, String* out) const;
  // Empties the model's folder (making it if it is missing) and writes its download.json.
  [[nodiscard]] ModelResult begin(StringView folder, const State& state);
  [[nodiscard]] bool read_state(StringView folder, State* out);
  // Writes model.json and deletes download.json: from here on the model is there.
  [[nodiscard]] ModelResult finish(const ModelRecord& record);
  // The bytes the parts of an unfinished model hold: full parts and one that may be shorter. (What is behind that one is of no use.)
  [[nodiscard]] uint64_t bytes_there(StringView folder, ModelFile file = ModelFile::Weights);
  // Looks at the part for pictures or sound that was stored: says in *record what it takes, or, if it cannot be used with this model, deletes it and says why.
  [[nodiscard]] ModelResult check_media(ModelRecord* record);
  void remove_media(StringView folder);
  // The first `bytes` bytes' parts joined. Null if they do not add up to exactly that.
  [[nodiscard]] UniquePointer<SplitFileSource> open_parts(StringView folder, uint64_t bytes, ModelFile file = ModelFile::Weights);
  [[nodiscard]] bool remove_folder(StringView folder);
  // Ok if `bytes` more fit on the volume, as far as it says.
  [[nodiscard]] ModelResult check_space(uint64_t bytes);

 private:
  ModelResult copy_file(StringView path, StringView folder, ModelFile which, uint64_t bytes, uint64_t before, ProgressReporter& report, String* digest);
  bool find_media(StringView path, StringView folder, String* media, uint64_t* bytes);
  bool read_record(StringView folder, ModelRecord* out);
  template <class F>
  bool each_folder(F&& use);
  allocators::IAllocator& allocator_;
  filesystem::IFileSystem& files_;
  uint64_t part_bytes_;
  ModelClock clock_;
};

// "sha256:" and 64 lower-case hex digits.
bool valid_digest(StringView digest);
// The digest of everything `hasher` was fed.
[[nodiscard]] bool digest_text(crypto::Hasher& hasher, String* out);
// DiskFull, OutOfMemory or FileError.
ModelResult file_result(filesystem::Status status);

// model.json and download.json as text, and back. `folder` is the folder the text was found in: one that belongs to another name is refused.
[[nodiscard]] bool write_model_record(const ModelRecord& record, String* out);
[[nodiscard]] bool parse_model_record(StringView text, StringView folder, ModelRecord* out);
[[nodiscard]] bool write_download_state(const ModelStore::State& state, String* out);
[[nodiscard]] bool parse_download_state(StringView text, StringView folder, ModelStore::State* out);

}  // namespace ai
