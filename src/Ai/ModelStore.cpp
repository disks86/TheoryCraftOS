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

#include "Ai/ModelStore.hpp"
#include "Ai/MediaEncoder.hpp"
#include "Desktop/AppMan/InstallFiles.hpp"
#include "FileSystem/SystemLayout.hpp"
#include "Kernel/Delay.hpp"
#include "Kernel/Thread.hpp"
#include "Utility/Move.hpp"

namespace ai {

namespace {

using filesystem::OpenMode;
using filesystem::Status;
namespace shared = desktop::appman;      // (the installers' helpers for folders and small files)

constexpr StringView kRecordFile = "model.json", kNewRecordFile = "model.json.new", kStateFile = "download.json";
constexpr uint64_t kMaxSmallFile = 1u << 20, kWriteBuffer = 1u << 20, kFlushEvery = 64u << 20, kMaxParts = 1000;
constexpr uint32_t kTellEveryMs = 200, kMeasureEveryMs = 1000;

// "model.007" or "media.007" at the end of a path.
bool append_part(ModelFile file, uint64_t index, String* path) {
  const char digits[3] = {static_cast<char>('0' + index / 100 % 10), static_cast<char>('0' + index / 10 % 10), static_cast<char>('0' + index % 10)};
  return path->append(file == ModelFile::Media ? "/media." : "/model.") && path->append(StringView(digits, 3));
}

// The text member `key`, which must be there if `needed`.
bool take_text(const Value& object, StringView key, bool needed, String* out) {
  const Value& v = object.get(key);
  if (!v.is_text()) return !needed && !v.defined();
  return out->assign(v.as_text());
}

// A size from outside.
bool take_bytes(const Value& object, StringView key, uint64_t* out) {
  const Value& v = object.get(key);
  if (!v.is_int() || v.as_int() <= 0 || static_cast<uint64_t>(v.as_int()) > kMaxModelBytes) return false;
  *out = static_cast<uint64_t>(v.as_int());
  return true;
}

bool belongs_to(StringView name, StringView folder, allocators::IAllocator& allocator) {
  ModelName parsed(allocator);
  return parse_model_name(name, &parsed) && parsed.folder.view().equals_ignore_case(folder);
}

}  // namespace

StringView result_text(ModelResult result) {
  switch (result) {
    case ModelResult::Ok: return "The model is ready.";
    case ModelResult::Cancelled: return "Stopped. What has been downloaded is kept, so you can go on later.";
    case ModelResult::BadName: return "This is not the name of a model. Type a name such as qwen3:4b, or paste the link of a model's page or .gguf file.";
    case ModelResult::NoConnection: return "The server cannot be reached. Check the network connection and try again; what has been downloaded is kept.";
    case ModelResult::NoSuchModel: return "The server has no model of this name. Check the spelling and the part after the colon.";
    case ModelResult::NeedsLogin: return "This model is only given to people who signed in and accepted its terms. "
                                         "Choose another model, or download the file in the browser and add it from there.";
    case ModelResult::ServerError: return "The server gave an answer that cannot be used. Try again in a few minutes.";
    case ModelResult::NotAModel: return "There is no model file here that can run on this computer (a GGUF file is needed). Choose another model.";
    case ModelResult::MediaPart: return "This is only the part of a model that sees or hears. Choose the model's own file: this one is taken along if it lies beside it.";
    case ModelResult::SplitModel: return "This model is published in several files, which cannot be used. Choose another size or quantization of it.";
    case ModelResult::Unsupported: return "The assistant cannot run this kind of model yet. Choose another one, for example from the list.";
    case ModelResult::OtherVersion: return "A different version of this model is already on this computer. Delete it first, then download it again.";
    case ModelResult::NotEnoughSpace: return "There is not enough free space for this model. Delete files or models you do not need, or choose a smaller model.";
    case ModelResult::DiskFull: return "The disk is full. Free some space and try again; what has been downloaded is kept.";
    case ModelResult::FileError: return "The model's files cannot be read or written. Check the disk and try again.";
    case ModelResult::Damaged: return "The file arrived damaged and was deleted. Download it again.";
    case ModelResult::OutOfMemory: return "There is not enough memory. Close some programs and try again.";
  }
  return "";
}

ModelResult file_result(Status status) {
  return status == Status::NoSpace ? ModelResult::DiskFull : status == Status::OutOfMemory ? ModelResult::OutOfMemory : ModelResult::FileError;
}

bool valid_digest(StringView digest) {
  if (digest.size() != 71 || !digest.starts_with("sha256:")) return false;
  for (char c : digest.without_prefix(7))
    if (static_cast<uint8_t>(c - '0') >= 10 && static_cast<uint8_t>(c - 'a') >= 6) return false;
  return true;
}

bool digest_text(crypto::Hasher& hasher, String* out) {
  constexpr char kHex[] = "0123456789abcdef";
  uint8_t hash[crypto::kMaxHashSize] = {};
  hasher.finish(hash);
  if (!out->assign("sha256:")) [[unlikely]] return false;
  for (uint8_t b : ArrayView<const uint8_t>(hash).first(32))
    if (!out->push_back(kHex[b >> 4]) || !out->push_back(kHex[b & 15])) [[unlikely]] return false;
  return true;
}

// ---- time and progress ------------------------------------------------------------------------------------------------------------------------------

uint64_t ModelClock::now() const { return now_ms ? now_ms(context) : hardware::uptime_us() / 1000; }
void ModelClock::sleep(uint32_t ms) const {
  if (sleep_ms) sleep_ms(context, ms);
  else kernel::sleep_ms(ms);
}

void ProgressReporter::tell(uint64_t now) {
  told_ms_ = now;
  if (progress_->changed) progress_->changed(progress_->context, *progress_);
}

void ProgressReporter::phase(ModelPhase phase, uint64_t done, uint64_t total) {
  if (!progress_) return;
  __atomic_store_n(&progress_->phase, phase, __ATOMIC_RELAXED);
  __atomic_store_n(&progress_->done, done, __ATOMIC_RELAXED);
  __atomic_store_n(&progress_->total, total, __ATOMIC_RELAXED);
  __atomic_store_n(&progress_->bytes_per_second, 0, __ATOMIC_RELAXED);
  measured_ms_ = clock_.now();
  measured_bytes_ = done;
  tell(measured_ms_);
}

void ProgressReporter::advance(uint64_t done) {
  if (!progress_) return;
  __atomic_store_n(&progress_->done, done, __ATOMIC_RELAXED);
  const uint64_t now = clock_.now(), elapsed = now - measured_ms_;
  if (elapsed >= kMeasureEveryMs) {      // (smoothed: the number should not jump about)
    const uint64_t fresh = (done - measured_bytes_) * 1000 / elapsed, old = progress_->speed();
    __atomic_store_n(&progress_->bytes_per_second, old ? (old * 3 + fresh) / 4 : fresh, __ATOMIC_RELAXED);
    measured_ms_ = now;
    measured_bytes_ = done;
  }
  if (now - told_ms_ >= kTellEveryMs) tell(now);
}

// ---- writing parts ----------------------------------------------------------------------------------------------------------------------------------

Status PartWriter::append(ConstByteView bytes) {
  while (!bytes.empty()) {
    const ConstByteView piece = bytes.at_most(kWriteBuffer - buffer_.size());
    if (!buffer_.append(piece)) [[unlikely]] return Status::OutOfMemory;
    bytes = bytes.dropped(piece.size());
    if (buffer_.size() < kWriteBuffer) break;
    const Status s = write_buffer();
    if (s != Status::Ok) [[unlikely]] return s;
  }
  return Status::Ok;
}

Status PartWriter::write_buffer() {
  ConstByteView left = buffer_.view();
  while (!left.empty()) {
    const uint64_t part = written_ / part_bytes_, offset = written_ % part_bytes_;
    if (part != open_part_) {
      if (file_) {
        const Status s = file_->flush();
        if (s != Status::Ok) [[unlikely]] return s;
      }
      file_ = UniquePointer<filesystem::IFile>();
      String path(buffer_.allocator());
      if (part >= kMaxParts) [[unlikely]] return Status::InvalidArgument;
      if (!path.assign(folder_) || !append_part(which_, part, &path)) [[unlikely]] return Status::OutOfMemory;
      const Status s = files_.open_file(path, offset ? OpenMode::ReadWrite : OpenMode::CreateTruncate, &file_);      // (a stray part from before is emptied)
      if (s != Status::Ok) [[unlikely]] return s;
      open_part_ = part;
    }
    const ConstByteView piece = left.at_most(part_bytes_ - offset);
    uint64_t done = 0;
    const Status s = file_->write(offset, piece, &done);
    if (s != Status::Ok || done != piece.size()) [[unlikely]] return s == Status::Ok ? Status::NoSpace : s;      // (a short write: the volume filled up)
    hasher_.update(piece);
    written_ += done;
    unflushed_ += done;
    left = left.dropped(done);
  }
  buffer_.clear();
  if (unflushed_ < kFlushEvery) return Status::Ok;      // (now and then, so that a power cut does not cost everything)
  unflushed_ = 0;
  return file_->flush();
}

Status PartWriter::flush() {
  const Status s = write_buffer();
  if (s != Status::Ok) [[unlikely]] return s;
  unflushed_ = 0;
  return file_ ? file_->flush() : Status::Ok;
}

// ---- the small files --------------------------------------------------------------------------------------------------------------------------------

bool write_model_record(const ModelRecord& r, String* out) {
  allocators::IAllocator& a = out->allocator();
  Value v = Value::object(a);
  const bool media = !r.media_bytes || (v.set("media_bytes", Value::integer(static_cast<int64_t>(r.media_bytes))) && v.set_text("media_digest", r.media_digest) && v.set("pictures", Value::boolean(r.pictures)) &&
                                        v.set("sounds", Value::boolean(r.sounds)));
  if (!media || (!r.media_problem.empty() && !v.set_text("media_problem", r.media_problem))) [[unlikely]] return false;
  return v.set("version", Value::integer(1)) && v.set_text("name", r.name) && v.set_text("family", r.family) && v.set_text("parameters", r.parameters) &&
         v.set_text("quantization", r.quantization) && v.set("bytes", Value::integer(static_cast<int64_t>(r.bytes))) && v.set_text("digest", r.digest) &&
         v.set_text("system", r.system) && (!r.params.is_object() || v.set("params", r.params)) && write_json(v, JsonStyle{2, false}, out);
}

bool parse_model_record(StringView text, StringView folder, ModelRecord* out) {
  allocators::IAllocator& a = out->name.allocator();
  const Value v = parse_json(a, text);
  ModelRecord r(a);
  if (v.get("version").as_int() != 1 || !take_text(v, "name", true, &r.name) || !take_text(v, "family", false, &r.family) ||
      !take_text(v, "parameters", false, &r.parameters) || !take_text(v, "quantization", false, &r.quantization) || !take_text(v, "system", false, &r.system) ||
      !take_text(v, "digest", true, &r.digest) || !take_bytes(v, "bytes", &r.bytes) || !take_text(v, "media_digest", false, &r.media_digest) ||
      !take_text(v, "media_problem", false, &r.media_problem))
    return false;
  if (v.has("media_bytes") && (!take_bytes(v, "media_bytes", &r.media_bytes) || !valid_digest(r.media_digest))) return false;
  r.pictures = r.media_bytes && v.get("pictures").as_bool(), r.sounds = r.media_bytes && v.get("sounds").as_bool();
  r.params = v.get("params").is_object() ? v.get("params") : Value::object(a);
  if (!valid_digest(r.digest) || !belongs_to(r.name, folder, a) || !r.folder.assign(folder)) return false;
  *out = util::move(r);
  return true;
}

bool write_download_state(const ModelStore::State& state, String* out) {
  Value v = Value::object(out->allocator());
  if (state.media_total && (!v.set_text("media_digest", state.media_digest) || !v.set("media_total", Value::integer(static_cast<int64_t>(state.media_total))))) [[unlikely]] return false;
  return v.set("version", Value::integer(1)) && v.set_text("name", state.name) && v.set_text("digest", state.digest) &&
         v.set("total", Value::integer(static_cast<int64_t>(state.total))) && write_json(v, JsonStyle{2, false}, out);
}

bool parse_download_state(StringView text, StringView folder, ModelStore::State* out) {
  allocators::IAllocator& a = out->name.allocator();
  const Value v = parse_json(a, text);
  ModelStore::State s(a);
  if (v.get("version").as_int() != 1 || !take_text(v, "name", true, &s.name) || !take_text(v, "digest", false, &s.digest) || !take_bytes(v, "total", &s.total) || !take_text(v, "media_digest", false, &s.media_digest) ||
      (v.has("media_total") && !take_bytes(v, "media_total", &s.media_total)) || (s.media_total ? !valid_digest(s.media_digest) : !s.media_digest.empty()))
    return false;
  if ((!s.digest.empty() && !valid_digest(s.digest)) || !belongs_to(s.name, folder, a)) return false;      // (a copy has no digest yet)
  *out = util::move(s);
  return true;
}

// ---- the store --------------------------------------------------------------------------------------------------------------------------------------

bool ModelStore::path_of(StringView folder, StringView file, String* out) const {
  return out->assign(filesystem::layout::kAssistantModels) && out->push_back('/') && out->append(folder) && (file.empty() || (out->push_back('/') && out->append(file)));
}

bool ModelStore::read_record(StringView folder, ModelRecord* out) {
  String path(allocator_), text(allocator_);
  return path_of(folder, kRecordFile, &path) && shared::read_text_file(files_, allocator_, path, kMaxSmallFile, &text) && parse_model_record(text, folder, out);
}

bool ModelStore::read_state(StringView folder, State* out) {
  String path(allocator_), text(allocator_);
  return path_of(folder, kStateFile, &path) && shared::read_text_file(files_, allocator_, path, kMaxSmallFile, &text) && parse_download_state(text, folder, out);
}

// Calls use(folder name) for every folder in the models folder; false if use() says so or the folder cannot be read.
template <class F>
bool ModelStore::each_folder(F&& use) {
  UniquePointer<filesystem::IDirectory> listing;
  const Status s = files_.open_directory(filesystem::layout::kAssistantModels, &listing);
  if (s == Status::NotFound) return true;
  if (s != Status::Ok) [[unlikely]] return false;
  for (filesystem::DirectoryEntry entry;;) {
    const Status next = listing->next(&entry);
    if (next == Status::EndOfDirectory) return true;
    if (next != Status::Ok) [[unlikely]] return false;
    if (entry.type == filesystem::NodeType::Directory && !entry.is_symlink && !use(entry.name.view())) [[unlikely]] return false;
  }
}

bool ModelStore::list(List<ModelRecord>* out) {
  out->clear();
  return each_folder([&](StringView folder) {
    ModelRecord record(allocator_);
    if (!read_record(folder, &record)) return true;      // (unfinished: not listed here)
    uint64_t at = 0;
    while (at < out->count() && (*out)[at].name.view() < record.name.view()) ++at;
    return out->insert(at, util::move(record));
  });
}

bool ModelStore::list_unfinished(List<Unfinished>* out) {
  out->clear();
  return each_folder([&](StringView folder) {
    ModelRecord record(allocator_);
    if (read_record(folder, &record)) return true;
    Unfinished item(allocator_);
    ModelName name(allocator_);
    State state(allocator_);
    if (!model_name_of_folder(folder, &name)) return true;      // (not one of ours)
    const bool known = read_state(folder, &state);
    item.name = util::move(known ? state.name : name.display);
    item.done = bytes_there(folder) + bytes_there(folder, ModelFile::Media);
    item.total = state.total + state.media_total;
    item.resumable = known && name.source != ModelName::Source::Local;
    uint64_t at = 0;
    while (at < out->count() && (*out)[at].name.view() < item.name.view()) ++at;
    return out->insert(at, util::move(item));
  });
}

bool ModelStore::find(StringView name, ModelRecord* out) {
  ModelName parsed(allocator_);
  return parse_model_name(name, &parsed) && read_record(parsed.folder, out);
}

uint64_t ModelStore::bytes_there(StringView folder, ModelFile file) {
  uint64_t bytes = 0;
  for (uint64_t i = 0; i < kMaxParts; ++i) {
    String path(allocator_);
    filesystem::DirectoryEntry entry;
    if (!path_of(folder, {}, &path) || !append_part(file, i, &path)) [[unlikely]] return bytes;
    if (files_.stat(path, &entry) != Status::Ok || entry.type != filesystem::NodeType::File || entry.size > part_bytes_) return bytes;
    bytes += entry.size;
    if (entry.size < part_bytes_) return bytes;
  }
  return bytes;
}

UniquePointer<SplitFileSource> ModelStore::open_parts(StringView folder, uint64_t bytes, ModelFile which) {
  UniquePointer<SplitFileSource> source = UniquePointer<SplitFileSource>::make(allocator_, allocator_);
  if (!source) [[unlikely]] return {};
  for (uint64_t i = 0; i < kMaxParts && source->size() < bytes; ++i) {
    String path(allocator_);
    UniquePointer<filesystem::IFile> file;
    if (!path_of(folder, {}, &path) || !append_part(which, i, &path) || files_.open_file(path, OpenMode::Read, &file) != Status::Ok || file->size() == 0 ||
        !source->add(util::move(file)))
      return {};
  }
  return source->size() == bytes ? util::move(source) : UniquePointer<SplitFileSource>();
}

UniquePointer<SplitFileSource> ModelStore::open(const ModelRecord& model) { return open_parts(model.folder, model.bytes); }

UniquePointer<SplitFileSource> ModelStore::open_media(const ModelRecord& model) { return open_parts(model.folder, model.media_bytes, ModelFile::Media); }

bool ModelStore::remove_folder(StringView folder) {
  String first(allocator_), record(allocator_), path(allocator_);
  if (folder.empty() || !path_of(folder, {}, &path) || !path_of(folder, kRecordFile, &record) || !path_of(folder, {}, &first) || !append_part(ModelFile::Weights, 0, &first)) [[unlikely]]
    return false;
  // The first part first: while the engine has the model open this is refused, and nothing is lost. Then what makes it a model.
  const Status s = files_.remove(first), r = s == Status::Ok || s == Status::NotFound ? files_.remove(record) : s;
  return (r == Status::Ok || r == Status::NotFound) && shared::remove_tree(files_, allocator_, path);
}

bool ModelStore::remove(StringView name) {
  ModelName parsed(allocator_);
  return parse_model_name(name, &parsed) && remove_folder(parsed.folder);
}

ModelResult ModelStore::begin(StringView folder, const State& state) {
  String path(allocator_), file(allocator_), text(allocator_);
  if (!path_of(folder, {}, &path) || !path_of(folder, kStateFile, &file) || !write_download_state(state, &text)) [[unlikely]] return ModelResult::OutOfMemory;
  if (!remove_folder(folder) || !shared::make_folders(files_, path) || !shared::write_text_file(files_, file, text)) [[unlikely]] return ModelResult::FileError;
  return ModelResult::Ok;
}

ModelResult ModelStore::finish(const ModelRecord& record) {
  String fresh(allocator_), path(allocator_), state(allocator_), text(allocator_);
  if (!path_of(record.folder, kNewRecordFile, &fresh) || !path_of(record.folder, kRecordFile, &path) || !path_of(record.folder, kStateFile, &state) ||
      !write_model_record(record, &text)) [[unlikely]]
    return ModelResult::OutOfMemory;
  // Written aside and then given its name: a half-written record is never taken for a finished one.
  if (!shared::write_text_file(files_, fresh, text)) [[unlikely]] return ModelResult::FileError;
  const Status old = files_.remove(path);
  if ((old != Status::Ok && old != Status::NotFound) || files_.rename(fresh, path) != Status::Ok) [[unlikely]] return ModelResult::FileError;
  (void)files_.remove(state);      // (one left behind does no harm)
  return files_.flush() == Status::Ok ? ModelResult::Ok : ModelResult::FileError;
}

ModelResult ModelStore::check_space(uint64_t bytes) {
  const uint64_t free = files_.info_at(filesystem::layout::kAssistantModels).free_bytes;
  return free && free < bytes + bytes / 128 ? ModelResult::NotEnoughSpace : ModelResult::Ok;      // (a little more than the file, for the file system itself)
}

void ModelStore::remove_media(StringView folder) {
  for (uint64_t i = 0; i < kMaxParts; ++i) {
    String path(allocator_);
    if (!path_of(folder, {}, &path) || !append_part(ModelFile::Media, i, &path) || files_.remove(path) != Status::Ok) return;
  }
}

ModelResult ModelStore::check_media(ModelRecord* record) {
  record->pictures = record->sounds = false;
  if (!record->media_bytes) return ModelResult::Ok;
  {
    const UniquePointer<SplitFileSource> weights = open(*record), media = open_media(*record);
    if (!weights || !media) [[unlikely]] return ModelResult::FileError;
    MediaEncoder encoder(allocator_);
    GgufFile model(allocator_);
    String why(allocator_), key(allocator_);
    bool ok = encoder.open(*media, &record->media_problem) && model.open(*weights, &why);
    if (ok) {
      if (!key.assign(model.text("general.architecture")) || !key.append(".embedding_length")) [[unlikely]] return ModelResult::OutOfMemory;
      ok = model.integer(key, 0) == encoder.shape().out_width;
      if (!ok && !record->media_problem.assign("The part for pictures or sound belongs to another model.")) [[unlikely]] return ModelResult::OutOfMemory;
    }
    if (ok) {
      record->pictures = encoder.shape().pictures(), record->sounds = encoder.shape().sounds();
      record->media_problem.clear();
      return ModelResult::Ok;
    }
    if (record->media_problem.empty() && !record->media_problem.assign(why)) [[unlikely]] return ModelResult::OutOfMemory;
  }
  remove_media(record->folder);      // (hundreds of megabytes that are of no use)
  record->media_bytes = 0;
  record->media_digest.clear();
  return ModelResult::Ok;
}

namespace {

// How many of the words in a file's name, "gemma-3-4b-it-Q4_K_M.gguf", are in another's.
uint32_t words_shared(StringView name, StringView other) {
  uint32_t count = 0;
  for (uint64_t at = 0; at < name.size();) {
    uint64_t end = at;
    while (end < name.size() && name[end] != '-' && name[end] != '_' && name[end] != '.') ++end;
    count += end - at >= 2 && other.contains(name.substr(at, end - at));
    at = end + 1;
  }
  return count;
}

}  // namespace

// The file beside `path` that is the part of the same model that sees or hears. Its vectors must be as wide as the model's, and among several the one whose name
// is most like the model's is taken. False: none.
bool ModelStore::find_media(StringView path, StringView folder, String* media, uint64_t* bytes) {
  const uint64_t slash = path.rfind('/');
  if (slash == StringView::npos) return false;
  const StringView place = slash ? path.first(slash) : StringView("/"), name = path.without_prefix(slash + 1);
  String key(allocator_), error(allocator_);
  uint64_t width = 0;
  {
    const UniquePointer<SplitFileSource> weights = open_parts(folder, bytes_there(folder));
    GgufFile model(allocator_);
    if (!weights || !model.open(*weights, &error) || !key.assign(model.text("general.architecture")) || !key.append(".embedding_length")) return false;
    width = model.integer(key, 0);
  }
  UniquePointer<filesystem::IDirectory> listing;
  if (files_.open_directory(place, &listing) != Status::Ok) return false;
  uint32_t best = 0;
  for (filesystem::DirectoryEntry entry; listing->next(&entry) == Status::Ok;) {
    const StringView other = entry.name.view();
    const uint32_t likeness = 1 + words_shared(name, other);
    if (entry.type != filesystem::NodeType::File || !other.contains("mmproj") || !other.ends_with(".gguf") || likeness <= best || entry.size > kMaxModelBytes) continue;
    String full(allocator_);
    UniquePointer<filesystem::IFile> file;
    SplitFileSource source(allocator_);
    MediaEncoder encoder(allocator_);
    if (!full.assign(path.first(slash + 1)) || !full.append(other) || files_.open_file(full, OpenMode::Read, &file) != Status::Ok || !source.add(util::move(file)) || !encoder.open(source, &error) ||
        encoder.shape().out_width != width)
      continue;
    best = likeness, *bytes = source.size();
    *media = util::move(full);
  }
  return best > 0;
}

// Copies a whole file into the model's folder. `before`: the bytes copied before it, for the progress.
ModelResult ModelStore::copy_file(StringView path, StringView folder, ModelFile which, uint64_t bytes, uint64_t before, ProgressReporter& report, String* digest) {
  String to(allocator_);
  ByteBuffer buffer(allocator_);
  UniquePointer<filesystem::IFile> source;
  if (!buffer.put_zeros(kWriteBuffer) || !path_of(folder, {}, &to)) [[unlikely]] return ModelResult::OutOfMemory;
  if (files_.open_file(path, OpenMode::Read, &source) != Status::Ok) return ModelResult::FileError;
  crypto::Hasher hasher(crypto::HashKind::Sha256);
  PartWriter writer(allocator_, files_, to, part_bytes_, 0, hasher, which);
  while (writer.size() < bytes) {
    const ByteView piece = buffer.writable_view().at_most(bytes - writer.size());
    uint64_t got = 0;
    if (report.cancelled()) return ModelResult::Cancelled;
    if (source->read(writer.size(), piece, &got) != Status::Ok || got != piece.size()) [[unlikely]] return ModelResult::FileError;
    if (const Status s = writer.append(piece); s != Status::Ok) [[unlikely]] return file_result(s);
    report.advance(before + writer.size());
  }
  if (const Status s = writer.flush(); s != Status::Ok) [[unlikely]] return file_result(s);
  return digest_text(hasher, digest) ? ModelResult::Ok : ModelResult::OutOfMemory;
}

ModelResult ModelStore::import_file(StringView path, ModelRecord* record, ModelProgress* progress) {
  ProgressReporter report(progress, clock_);
  ModelName name(allocator_);
  if (!(record->name.empty() ? local_model_name(path, &name) : parse_model_name(record->name, &name))) return ModelResult::BadName;
  State state(allocator_);
  {
    UniquePointer<filesystem::IFile> source;
    uint8_t start[4] = {};
    uint64_t got = 0;
    if (files_.open_file(path, OpenMode::Read, &source) != Status::Ok) return ModelResult::FileError;
    state.total = source->size();
    if (source->read(0, ByteView(start), &got) != Status::Ok) [[unlikely]] return ModelResult::FileError;
    if (got != 4 || StringView(ConstByteView(start)) != "GGUF" || state.total > kMaxModelBytes) return ModelResult::NotAModel;
    SplitFileSource whole(allocator_);
    GgufFile head(allocator_);
    String error(allocator_);
    if (whole.add(util::move(source)) && head.open(whole, &error) && head.text("general.architecture") == "clip") return ModelResult::MediaPart;
  }
  ModelRecord existing(allocator_);
  if (read_record(name.folder, &existing)) return ModelResult::OtherVersion;
  const ModelResult space = check_space(state.total);
  if (space != ModelResult::Ok) return space;
  if (!state.name.assign(name.display) || !record->name.assign(name.display) || !record->folder.assign(name.folder)) [[unlikely]] return ModelResult::OutOfMemory;
  ModelResult result = begin(name.folder, state);
  if (result != ModelResult::Ok) [[unlikely]] return result;

  report.phase(ModelPhase::Copying, 0, state.total);
  record->bytes = state.total;
  result = copy_file(path, name.folder, ModelFile::Weights, state.total, 0, report, &record->digest);
  String media(allocator_);
  if (result == ModelResult::Ok && find_media(path, name.folder, &media, &record->media_bytes)) {
    report.phase(ModelPhase::Copying, state.total, state.total + record->media_bytes);
    result = check_space(record->media_bytes);
    if (result == ModelResult::Ok) result = copy_file(media, name.folder, ModelFile::Media, record->media_bytes, state.total, report, &record->media_digest);
    if (result == ModelResult::Ok) result = check_media(record);
  }
  if (result == ModelResult::Ok) result = finish(*record);
  if (result != ModelResult::Ok) (void)remove_folder(name.folder);
  return result;
}

}  // namespace ai
