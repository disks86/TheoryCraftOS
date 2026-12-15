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

#include "Ai/ModelDownload.hpp"
#include "Utility/Move.hpp"

namespace ai {

namespace {

using filesystem::Status;

constexpr StringView kManifestType = "application/vnd.docker.distribution.manifest.v2+json";
constexpr uint64_t kMaxManifest = 256u << 10, kMaxSmallBlob = 64u << 10, kMaxPointer = 1024, kMaxRepositoryInfo = 4u << 20;
constexpr uint64_t kHashPiece = 1u << 20, kRealProgress = 1u << 20;
constexpr uint32_t kAskRetries = 2, kPauseSliceMs = 100;

bool join(String* out, ArrayView<const StringView> pieces) {
  out->clear();
  for (StringView piece : pieces)
    if (!out->append(piece)) [[unlikely]] return false;
  return true;
}

// {"digest": "sha256:...", "size": n}
bool take_blob(const Value& v, uint64_t limit, ModelManifest::Blob* out) {
  const Value& size = v.get("size");
  if (!valid_digest(v.get("digest").as_text()) || !size.is_int() || size.as_int() <= 0 || static_cast<uint64_t>(size.as_int()) > limit) return false;
  out->bytes = static_cast<uint64_t>(size.as_int());
  return out->digest.assign(v.get("digest").as_text());
}

// "model-00001-of-00003.gguf": one of several files that only work together.
bool is_split_part(StringView file) {
  const uint64_t of = file.find("-of-");
  if (of == StringView::npos || of < 5 || file.size() < of + 9) return false;
  uint64_t number = 0;
  return file.substr(of - 5, 5).parse_uint(&number) && file.substr(of + 4, 5).parse_uint(&number);
}

// "4.0B", "752M" from a count, as the registries write it.
bool write_count(uint64_t count, String* out) {
  const bool billions = count >= 1000000000;
  const uint64_t tenths = count / (billions ? 100000000 : 100000);
  out->clear();
  return out->append_uint(tenths / 10) && (!billions || (out->push_back('.') && out->append_uint(tenths % 10))) && out->push_back(billions ? 'B' : 'M');
}

// What the bytes of a download go through: those before `expect` are here already (the server ignored the range) and are left out, those after `total` are
// not part of the file.
struct Receiver {
  PartWriter& writer;
  ProgressReporter& report;
  uint64_t total, start = 0;
  uint64_t position = 0;      // within what this request brings
  Status status = Status::Ok;
  bool nonsense = false;      // it began behind what was asked for
};

bool receive(void* context, ConstByteView bytes) {
  Receiver& r = *static_cast<Receiver*>(context);
  if (r.report.cancelled()) return false;
  const uint64_t have = r.writer.size();
  if (r.start > have) [[unlikely]] {
    r.nonsense = true;
    return false;
  }
  const uint64_t at = r.start + r.position;      // (at most `have`: it starts there at the latest, and everything new is appended)
  const ConstByteView wanted = bytes.at_most(r.total - at);
  r.position += wanted.size();
  const uint64_t known = have - at;
  if (known < wanted.size()) {
    r.status = r.writer.append(wanted.dropped(known));
    r.report.advance(r.writer.size());
  }
  return r.status == Status::Ok && wanted.size() == bytes.size();
}

}  // namespace

// ---- what the servers say ---------------------------------------------------------------------------------------------------------------------------

ModelResult parse_manifest(StringView text, ModelManifest* out) {
  allocators::IAllocator& a = out->model.digest.allocator();
  const Value v = parse_json(a, text);
  const Value& layers = v.get("layers");
  ModelManifest m(a);
  if (!layers.is_array()) return ModelResult::ServerError;
  for (uint64_t i = 0; i < layers.size(); ++i) {
    const Value& layer = layers.at(i);
    const StringView type = layer.get("mediaType").as_text();
    if (type == "application/vnd.ollama.image.model") {
      if (!m.model.digest.empty()) return ModelResult::SplitModel;
      if (!take_blob(layer, kMaxModelBytes, &m.model)) return ModelResult::ServerError;
    } else if (type == "application/vnd.ollama.image.adapter") {
      return ModelResult::Unsupported;
    } else if (type == "application/vnd.ollama.image.params" || type == "application/vnd.ollama.image.system") {
      // (an empty one, or one too long to make sense, is as good as none)
      if (!take_blob(layer, kMaxSmallBlob, type.ends_with("params") ? &m.params : &m.system)) continue;
    }
  }
  if (m.model.digest.empty()) return ModelResult::NotAModel;      // (one that runs only on the maker's servers, or in another format)
  if (!take_blob(v.get("config"), kMaxSmallBlob, &m.config)) return ModelResult::ServerError;
  *out = util::move(m);
  return ModelResult::Ok;
}

bool parse_model_config(StringView text, ModelRecord* out) {
  const Value v = parse_json(out->name.allocator(), text);
  if (!v.is_object()) return false;
  const StringView family = v.get("model_family").as_text(), type = v.get("file_type").as_text();
  if (!v.get("model_format").as_text().equals("gguf") && v.has("model_format")) return false;
  return out->family.assign(family) && out->parameters.assign(v.get("model_type").as_text()) &&
         out->quantization.assign(type == "unknown" ? StringView() : type);      // (Hugging Face says "unknown" for most repositories)
}

bool parse_lfs_pointer(StringView text, ModelManifest::Blob* out) {
  ModelManifest::Blob blob(out->digest.allocator());
  if (!text.starts_with("version https://git-lfs.github.com/spec/")) return false;
  for (StringView line; text.next_token('\n', &line);) {
    StringView key, value;
    if (!line.trimmed().split_once(' ', &key, &value)) continue;
    if (key == "oid" && (!valid_digest(value) || !blob.digest.assign(value))) return false;
    if (key == "size" && (!value.parse_uint(&blob.bytes) || blob.bytes == 0 || blob.bytes > kMaxModelBytes)) return false;
  }
  if (blob.digest.empty() || blob.bytes == 0) return false;
  *out = util::move(blob);
  return true;
}

// ---- asking -----------------------------------------------------------------------------------------------------------------------------------------

void ModelDownload::explain(StringView what, StringView why) {
  const StringView pieces[] = {what, why.empty() ? StringView() : StringView(": "), why};
  (void)join(&detail_, pieces);      // (without memory there is no detail)
}

// Waits before try number `attempt` + 1. False if the user cancelled meanwhile.
bool ModelDownload::pause(uint32_t attempt, ProgressReporter& report) {
  const uint32_t ms = attempt < 5 ? 1000u << attempt : 30000u;
  for (uint32_t waited = 0; waited < ms && !report.cancelled(); waited += kPauseSliceMs) store_.clock().sleep(kPauseSliceMs);
  return !report.cancelled();
}

ModelResult ModelDownload::fetch(StringView url, StringView accept, uint64_t limit, ProgressReporter& report, String* body) {
  for (uint32_t attempt = 0;; ++attempt) {
    if (report.cancelled()) return ModelResult::Cancelled;
    uint32_t status = 0;
    body->clear();
    const bool arrived = network_.fetch(url, accept, limit, body, &status);
    if (arrived && status >= 200 && status < 300) return ModelResult::Ok;
    if (arrived && status) {
      String reason(store_.allocator());
      (void)(reason.append("the server answered ") && reason.append_uint(status));
      explain(url, reason);
    } else {
      explain(url, network_.last_error());
    }
    if (status == 404) return ModelResult::NoSuchModel;
    // Hugging Face says 401 for a repository that does not exist too: only the text tells that from one with terms to accept. It explains a 400 in words.
    if (status == 401 || status == 403) return body->view().contains("Invalid username") ? ModelResult::NoSuchModel : ModelResult::NeedsLogin;
    if (status == 400) {
      if (body->view().contains("sharded")) return ModelResult::SplitModel;
      return body->view().contains("not GGUF") ? ModelResult::NotAModel : ModelResult::NoSuchModel;      // (the rest: a tag that is no quantization)
    }
    const bool passing = status == 0 || status == 429 || status >= 500;      // (worth another try)
    if (!passing || attempt == kAskRetries) return status ? ModelResult::ServerError : ModelResult::NoConnection;
    if (!pause(attempt, report)) return ModelResult::Cancelled;
  }
}

ModelResult ModelDownload::fetch_blob(const ModelName& name, const ModelManifest::Blob& blob, ProgressReporter& report, String* body) {
  String url(store_.allocator()), digest(store_.allocator());
  const StringView pieces[] = {"https://", name.host, "/v2/", name.space, "/", name.repository, "/blobs/", blob.digest};
  if (!join(&url, pieces)) [[unlikely]] return ModelResult::OutOfMemory;
  const ModelResult r = fetch(url, "*/*", kMaxSmallBlob, report, body);
  if (r != ModelResult::Ok) return r;
  crypto::Hasher hasher(crypto::HashKind::Sha256);
  hasher.update(body->view().bytes());
  if (!digest_text(hasher, &digest)) [[unlikely]] return ModelResult::OutOfMemory;
  if (body->size() == blob.bytes && digest == blob.digest) return ModelResult::Ok;
  explain(url, "the checksum is wrong");
  return ModelResult::ServerError;
}

ModelResult ModelDownload::ask_registry(const ModelName& name, ProgressReporter& report, ModelRecord* record, String* url) {
  String body(store_.allocator());
  const StringView manifest_url[] = {"https://", name.host, "/v2/", name.space, "/", name.repository, "/manifests/", name.tag};
  if (!join(url, manifest_url)) [[unlikely]] return ModelResult::OutOfMemory;
  ModelResult r = fetch(*url, kManifestType, kMaxManifest, report, &body);
  if (r != ModelResult::Ok) return r;
  ModelManifest manifest(store_.allocator());
  r = parse_manifest(body, &manifest);
  if (r != ModelResult::Ok) {
    explain(*url, "no usable manifest");
    return r;
  }
  r = fetch_blob(name, manifest.config, report, &body);
  if (r != ModelResult::Ok) return r;
  if (!parse_model_config(body, record)) {
    explain(*url, "no usable model description");
    return ModelResult::NotAModel;
  }
  if (options_.supported && !options_.supported(options_.context, record->family)) return ModelResult::Unsupported;
  if (!manifest.params.digest.empty()) {
    r = fetch_blob(name, manifest.params, report, &body);
    if (r != ModelResult::Ok) return r;
    const Value params = parse_json(store_.allocator(), body);
    if (params.is_object()) record->params = params;
  }
  if (!manifest.system.digest.empty()) {
    r = fetch_blob(name, manifest.system, report, &record->system);
    if (r != ModelResult::Ok) return r;
  }
  record->bytes = manifest.model.bytes;
  record->digest = util::move(manifest.model.digest);
  const StringView blob_url[] = {"https://", name.host, "/v2/", name.space, "/", name.repository, "/blobs/", record->digest};
  return join(url, blob_url) ? ModelResult::Ok : ModelResult::OutOfMemory;
}

// A file no tag can name: its size and checksum are in what the repository has in its place, and the architecture in the site's description of the repository.
ModelResult ModelDownload::ask_file(const ModelName& name, ProgressReporter& report, ModelRecord* record, String* url) {
  String body(store_.allocator());
  const StringView pointer_url[] = {"https://", name.host, "/", name.space, "/", name.repository, "/raw/", name.revision, "/", name.path};
  if (!join(url, pointer_url)) [[unlikely]] return ModelResult::OutOfMemory;
  ModelResult r = fetch(*url, "*/*", kMaxPointer, report, &body);
  if (r != ModelResult::Ok) return r;
  ModelManifest::Blob blob(store_.allocator());
  if (!parse_lfs_pointer(body, &blob)) {
    explain(*url, "not a large file");
    return ModelResult::NotAModel;
  }
  const StringView info_url[] = {"https://", name.host, "/api/models/", name.space, "/", name.repository, "?expand%5B%5D=gguf"};
  if (!join(url, info_url)) [[unlikely]] return ModelResult::OutOfMemory;
  r = fetch(*url, "application/json", kMaxRepositoryInfo, report, &body);
  if (r == ModelResult::Cancelled) return r;
  if (r == ModelResult::Ok) {      // (it is only a description: without it the download goes on)
    const Value info = parse_json(store_.allocator(), body);
    const Value& gguf = info.get("gguf");
    const int64_t count = gguf.get("total").as_int();
    if (!record->family.assign(gguf.get("architecture").as_text()) || (count > 0 && !write_count(static_cast<uint64_t>(count), &record->parameters))) [[unlikely]]
      return ModelResult::OutOfMemory;
  }
  if (options_.supported && !options_.supported(options_.context, record->family)) return ModelResult::Unsupported;
  record->bytes = blob.bytes;
  record->digest = util::move(blob.digest);
  const StringView file_url[] = {"https://", name.host, "/", name.space, "/", name.repository, "/resolve/", name.revision, "/", name.path};
  return join(url, file_url) ? ModelResult::Ok : ModelResult::OutOfMemory;
}

ModelResult ModelDownload::ask(const ModelName& name, ProgressReporter& report, ModelRecord* record, String* url) {
  if (name.source == ModelName::Source::Local) return ModelResult::NoSuchModel;      // (there is no server to get it from)
  const bool file = name.source == ModelName::Source::File;
  const StringView named = file ? name.path.view() : name.tag.view();
  if (is_split_part(named)) return ModelResult::SplitModel;
  record->params = Value::object(store_.allocator());
  if (!record->params.defined() || !record->name.assign(name.display) || !record->folder.assign(name.folder)) [[unlikely]] return ModelResult::OutOfMemory;
  const ModelResult r = file ? ask_file(name, report, record, url) : ask_registry(name, report, record, url);
  if (r == ModelResult::Ok && record->quantization.empty() && !record->quantization.assign(quantization_in(named))) [[unlikely]] return ModelResult::OutOfMemory;
  return r;
}

// ---- fetching ---------------------------------------------------------------------------------------------------------------------------------------

ModelResult ModelDownload::run(StringView name, ModelProgress* progress, ModelRecord* record) {
  allocators::IAllocator& a = store_.allocator();
  ProgressReporter report(progress, store_.clock());
  ModelName parsed(a);
  ModelRecord wanted(a), existing(a);
  String url(a);
  detail_.clear();
  if (!parse_model_name(name, &parsed)) {
    explain(name);
    return ModelResult::BadName;
  }
  report.phase(ModelPhase::Asking, 0, 0);
  ModelResult r = ask(parsed, report, &wanted, &url);
  if (r != ModelResult::Ok) return r;

  if (store_.find(name, &existing) && store_.open(existing)) {      // (one whose parts are not all there any more is fetched again)
    if (existing.digest != wanted.digest) return ModelResult::OtherVersion;
    if (record) *record = util::move(existing);
    return ModelResult::Ok;
  }
  r = transfer(wanted, url, report);
  if (r == ModelResult::Ok) r = store_.finish(wanted);
  // A wrong file is of no use, and neither is a folder with nothing in it.
  if (r == ModelResult::Damaged || (r != ModelResult::Ok && store_.bytes_there(wanted.folder) == 0)) (void)store_.remove_folder(wanted.folder);
  if (r == ModelResult::Ok) {
    detail_.clear();      // (of a connection that broke on the way)
    if (record) *record = util::move(wanted);
  }
  return r;
}

ModelResult ModelDownload::transfer(const ModelRecord& record, StringView url, ProgressReporter& report) {
  allocators::IAllocator& a = store_.allocator();
  String folder(a), digest(a);
  ModelStore::State state(a);
  if (!store_.path_of(record.folder, {}, &folder)) [[unlikely]] return ModelResult::OutOfMemory;

  // What an earlier try left counts only if it is of the same file.
  uint64_t have = 0;
  const bool known = store_.read_state(record.folder, &state) && state.digest == record.digest && state.total == record.bytes;
  if (known) have = store_.bytes_there(record.folder);
  if (have > record.bytes) have = 0;
  const ModelResult space = store_.check_space(record.bytes - have);
  if (space != ModelResult::Ok) return space;
  if (have == 0) {
    state.total = record.bytes;
    if (!state.name.assign(record.name) || !state.digest.assign(record.digest)) [[unlikely]] return ModelResult::OutOfMemory;
    const ModelResult r = store_.begin(record.folder, state);
    if (r != ModelResult::Ok) [[unlikely]] return r;
  }

  crypto::Hasher hasher(crypto::HashKind::Sha256);
  if (have) {
    report.phase(ModelPhase::Checking, 0, have);
    const UniquePointer<SplitFileSource> parts = store_.open_parts(record.folder, have);
    ByteBuffer buffer(a);
    if (!buffer.put_zeros(kHashPiece)) [[unlikely]] return ModelResult::OutOfMemory;
    if (!parts) [[unlikely]] return ModelResult::FileError;
    for (uint64_t at = 0; at < have;) {
      const ByteView piece = buffer.writable_view().at_most(have - at);
      if (report.cancelled()) return ModelResult::Cancelled;
      if (!parts->read(at, piece)) [[unlikely]] return ModelResult::FileError;
      hasher.update(piece);
      at += piece.size();
      report.advance(at);
    }
  }

  PartWriter writer(a, store_.files(), folder, store_.part_bytes(), have, hasher);
  for (uint32_t attempt = 0; writer.size() < record.bytes; ++attempt) {
    const uint64_t before = writer.size();
    report.phase(ModelPhase::Downloading, before, record.bytes);
    Receiver receiver{writer, report, record.bytes};
    (void)network_.download(url, before, &receiver.start, &receive, &receiver, report.cancel_flag());      // (what arrived counts, not how it ended)
    const Status flushed = receiver.status == Status::Ok ? writer.flush() : receiver.status;
    if (flushed != Status::Ok) [[unlikely]] {
      explain(folder, filesystem::status_name(flushed));
      return file_result(flushed);
    }
    if (report.cancelled()) return ModelResult::Cancelled;
    if (writer.size() == record.bytes) break;
    explain(url, receiver.nonsense ? StringView("the server sent something else than was asked for") : network_.last_error());
    if (receiver.nonsense) return ModelResult::ServerError;
    if (writer.size() - before >= kRealProgress) attempt = 0;
    if (attempt >= options_.retries) return ModelResult::NoConnection;
    if (!pause(attempt, report)) return ModelResult::Cancelled;
  }
  const Status flushed = writer.flush();
  if (flushed != Status::Ok) [[unlikely]] return file_result(flushed);
  if (!digest_text(hasher, &digest)) [[unlikely]] return ModelResult::OutOfMemory;
  if (digest == record.digest) return ModelResult::Ok;
  explain(url, "the checksum is wrong");
  return ModelResult::Damaged;
}

}  // namespace ai
