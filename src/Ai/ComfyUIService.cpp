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

#include "Ai/ComfyUIService.hpp"
#include "Ai/Tools.hpp"
#include "Desktop/AppMan/InstallFiles.hpp"
#include "FileSystem/Path.hpp"
#include "FileSystem/SystemLayout.hpp"
#include "Kernel/Thread.hpp"
#include "Utility/ByteBuffer.hpp"
#include "Utility/Move.hpp"

namespace ai {

namespace {

namespace layout = filesystem::layout;
using filesystem::Status;
namespace shared = desktop::appman;      // (the installers' helpers for folders and small files)

// Whether `path` is `folder` or below it, as a file system that ignores case sees it.
bool is_within(StringView path, StringView folder) {
  if (path.size() < folder.size() || (path.size() > folder.size() && path[folder.size()] != '/')) return false;
  for (uint64_t i = 0; i < folder.size(); ++i) {
    const char a = path[i], b = folder[i];
    const char al = a >= 'A' && a <= 'Z' ? static_cast<char>(a + 32) : a, bl = b >= 'A' && b <= 'Z' ? static_cast<char>(b + 32) : b;
    if (al != bl) return false;
  }
  return true;
}

bool failed(String* out, StringView what, StringView path, StringView reason) {
  out->clear();
  (void)(out->append(what) && out->append(" ") && out->append(path) && out->append(" because ") && out->append(reason) && out->append("."));
  return false;
}

// True when /object_info lists `value` among the choices of the node input; also true when the input is not a combo list (then the server
// accepts the name as it is).
bool server_lists_input(const Value& object_info, StringView type, StringView input, StringView value) {
  const Value& schema = object_info.get(type);
  if (!schema.is_object()) return true;      // (a missing node type is reported on its own)
  const Value& spec_value = schema.get("input").get("required").get(input);
  const Value& spec = spec_value.defined() ? spec_value : schema.get("input").get("optional").get(input);
  if (!spec.is_array() || spec.size() == 0) return true;
  const Value& first = spec.at(0);
  const Value& choices = first.is_array() ? first : (first.as_text() == StringView("COMBO") && spec.size() > 1 ? spec.at(1).get("options") : Value());
  if (!choices.is_array()) return true;
  for (uint64_t i = 0; i < choices.size(); ++i)
    if (choices.at(i).is_text() && choices.at(i).as_text() == value) return true;
  return false;
}

// Names what the ComfyUI server does not have for a workflow: missing node types, missing model files and missing input files.
bool missing_workflow_report(String* out, const List<ComfyMissing>& missing) {
  out->clear();
  bool any_node = false, any_model = false, any_input = false;
  for (const ComfyMissing& m : missing) {
    if (m.kind == ComfyMissingKind::NodeType) any_node = true;
    else if (m.kind == ComfyMissingKind::ModelFile) any_model = true;
    else any_input = true;
  }
  if (!out->append("The ComfyUI server does not have what this workflow needs.")) return false;
  if (any_node) {
    if (!out->append("\nMissing node types: ")) return false;
    bool first = true;
    for (const ComfyMissing& m : missing) {
      if (m.kind != ComfyMissingKind::NodeType) continue;
      if (!first && !out->append(", ")) return false;
      if (!out->append(m.node_type.view())) return false;
      first = false;
    }
    if (!out->push_back('.')) return false;
  }
  if (any_model) {
    if (!out->append("\nMissing model files: ")) return false;
    bool first = true;
    for (const ComfyMissing& m : missing) {
      if (m.kind != ComfyMissingKind::ModelFile) continue;
      if (!first && !out->append(", ")) return false;
      if (!m.folder.empty() && !(out->append(m.folder.view()) && out->push_back('/'))) return false;
      if (!out->append(m.name.view())) return false;
      if (!m.node_type.empty() && !(out->append(" (") && out->append(m.node_type.view()) && out->push_back(')'))) return false;
      first = false;
    }
    if (!out->push_back('.')) return false;
  }
  if (any_input) {
    if (!out->append("\nMissing input files: ")) return false;
    bool first = true;
    for (const ComfyMissing& m : missing) {
      if (m.kind != ComfyMissingKind::InputFile) continue;
      if (!first && !out->append(", ")) return false;
      if (!out->append(m.name.view())) return false;
      if (!m.node_type.empty() && !(out->append(" (") && out->append(m.node_type.view()) && out->push_back(')'))) return false;
      first = false;
    }
    if (!out->push_back('.')) return false;
  }
  return true;
}

bool ends_with_json(StringView name) {
  if (name.size() < 5) return false;
  const StringView tail = name.without_prefix(name.size() - 5);
  const char a = tail[0], b = tail[1], c = tail[2], d = tail[3], e = tail[4];
  auto low = [](char ch) { return ch >= 'A' && ch <= 'Z' ? static_cast<char>(ch + 32) : ch; };
  return low(a) == '.' && low(b) == 'j' && low(c) == 's' && low(d) == 'o' && low(e) == 'n';
}

int compare_text(StringView a, StringView b) {
  const uint64_t n = a.size() < b.size() ? a.size() : b.size();
  for (uint64_t i = 0; i < n; ++i) {
    auto low = [](char ch) { return ch >= 'A' && ch <= 'Z' ? static_cast<char>(ch + 32) : ch; };
    const char x = low(a[i]), y = low(b[i]);
    if (x != y) return x < y ? -1 : 1;
  }
  return a.size() == b.size() ? 0 : a.size() < b.size() ? -1 : 1;
}

}  // namespace

// --- Running and downloading (the work behind the tools too) ---------------------------------------------------------------------------

bool comfy_run_workflow_file(const ComfyUIHost& host, allocators::IAllocator& allocator, StringView given_path, const bool* cancel, ComfyProgress progress,
                             void* progress_context, String* out) {
  if (!host.files || !host.network) return out->append("There is no network or file system."), false;
  const auto stage = [&](StringView text) {
    if (progress) progress(progress_context, text);
  };
  String path(allocator), text(allocator), error(allocator), server(allocator);
  if (!clean_path(given_path, &path)) return out->append("The path is not valid."), false;
  if (is_within(path.view(), layout::kAssistantFolder)) return out->append("The assistant's own files cannot be used."), false;
  if (!shared::read_text_file(*host.files, allocator, path.view(), 64ull << 20, &text)) return failed(out, "Could not read", path.view(), "it does not exist or is too long");
  ComfyWorkflow workflow(allocator);
  if (!parse_comfy_workflow(allocator, text.view(), &workflow, &error)) return out->append("Could not open the ComfyUI workflow: ") && out->append(error.view()) && out->append("."), false;
  if (!comfy_normalize_server(host.server, &server)) return out->append("The ComfyUI server address is not valid."), false;
  stage("Checking the ComfyUI server...");
  Value object_info;
  if (!comfy_fetch_object_info(*host.network, allocator, server.view(), &object_info, &error))
    return out->append("Could not talk to the ComfyUI server at ") && out->append(server.view()) && out->append(": ") && out->append(error.view()) && out->append(" Is ComfyUI running?"), false;
  stage("Checking the workflow...");
  // Check the workflow before anything is uploaded or queued: name every node type and model file the server does not have.
  List<ComfyMissing> missing(allocator);
  Value prompt;
  if (!comfy_check_prompt(allocator, workflow, object_info, &prompt, missing, &error))
    return out->append("Could not make a prompt from the workflow: ") && out->append(error.view()), false;
  // Pictures, videos and sounds that loader nodes name must be files on this computer (ComfyUI's input folder, or /Desktop by a full path or by
  // a name in the matching /Desktop folder) or files the server lists for that node input. Names found nowhere are reported by name.
  String input_folder(allocator);
  if (!(input_folder.assign(host.folder) && input_folder.append("/input"))) return out->append("There is not enough memory."), false;
  const auto is_file = [&](StringView path) {
    filesystem::DirectoryEntry entry;
    return host.files->stat(path, &entry) == Status::Ok && entry.type == filesystem::NodeType::File;
  };
  const auto media_folder = [](StringView type, StringView* field, StringView* desktop_folder) {
    if (type == "LoadImage" || type == "LoadImageMask") *field = "image", *desktop_folder = layout::kPictures;
    else if (type == "LoadVideo") *field = "file", *desktop_folder = layout::kVideo;
    else if (type == "VHS_LoadVideo") *field = "video", *desktop_folder = layout::kVideo;
    else if (type == "LoadAudio") *field = "audio", *desktop_folder = layout::kAudio;
    else return false;
    return true;
  };
  // 1 = file on this computer (in *source), 0 = not here, -1 = path not valid, -2 = path outside /Desktop and ComfyUI's input folder.
  const auto find_local = [&](StringView named, StringView desktop_folder, String* source) -> int {
    if (named.starts_with("/") || named.starts_with("~")) {
      if (!clean_path(named, source)) return -1;
      if (!is_within(source->view(), layout::kDesktop) && !is_within(source->view(), input_folder.view())) return -2;
      return is_file(source->view()) ? 1 : 0;
    }
    const auto find_in = [&](StringView base) {
      String joined(allocator), cleaned(allocator);
      if (!(joined.assign(base) && joined.push_back('/') && joined.append(named)) || !clean_path(joined.view(), &cleaned)) return false;
      if (!is_within(cleaned.view(), base) || !is_file(cleaned.view())) return false;
      *source = util::move(cleaned);
      return true;
    };
    return find_in(input_folder.view()) || find_in(desktop_folder) || find_in(layout::kDesktop) ? 1 : 0;
  };
  for (uint64_t i = 0; i < prompt.size(); ++i) {
    const Value& node = prompt.at(i);
    const StringView type = node.get("class_type").as_text();
    StringView field, desktop_folder;
    if (!media_folder(type, &field, &desktop_folder)) continue;
    const StringView named = node.get("inputs").get(field).as_text();
    if (named.empty() || named.find('\0') != StringView::npos) continue;
    String source(allocator);
    const int local = find_local(named, desktop_folder, &source);
    if (local == -1) return out->append("The workflow names an input file with a path that is not valid."), false;
    if (local == -2)
      return out->append("The workflow names an input file outside your files and ComfyUI's input folder: ") && out->append(source.view()) && out->append("."), false;
    if (local == 1 || server_lists_input(object_info, type, field, named)) continue;
    bool seen = false;
    for (const ComfyMissing& m : missing)
      if (m.kind == ComfyMissingKind::InputFile && m.name == named) seen = true;
    if (seen) continue;
    ComfyMissing m(allocator);
    m.kind = ComfyMissingKind::InputFile;
    if (!m.node_type.assign(type) || !m.name.assign(named) || !missing.push_back(util::move(m))) return out->append("There is not enough memory."), false;
  }
  if (!missing.empty()) return (void)missing_workflow_report(out, missing), false;
  stage("Uploading input files...");
  // Files on this computer are uploaded before the prompt is queued.
  bool uploaded_any = false;
  for (uint64_t i = 0; i < prompt.size(); ++i) {
    Value node = prompt.at(i);
    const StringView type = node.get("class_type").as_text();
    StringView field, desktop_folder;
    if (!media_folder(type, &field, &desktop_folder)) continue;
    const StringView named = node.get("inputs").get(field).as_text();
    if (named.empty() || named.find('\0') != StringView::npos) continue;
    String source(allocator);
    if (find_local(named, desktop_folder, &source) != 1) continue;
    if (!uploaded_any) uploaded_any = true;
    UniquePointer<filesystem::IFile> file;
    if (host.files->open_file(source.view(), filesystem::OpenMode::Read, &file) != Status::Ok) return out->append("Could not read the file ") && out->append(source.view()) && out->append("."), false;
    const uint64_t size = file->size();
    if (size > (512ull << 20)) return out->append("The file ") && out->append(source.view()) && out->append(" is too large to upload."), false;
    ByteBuffer bytes(allocator);
    if (!bytes.append_unwritten(size)) return out->append("There is not enough memory to upload the file."), false;
    uint64_t got = 0;
    if (file->read(0, bytes.writable_view(), &got) != Status::Ok || got != size) return out->append("Could not read the file ") && out->append(source.view()) && out->append("."), false;
    file.reset();
    String stored(allocator);
    if (!comfy_upload_file(*host.network, allocator, server.view(), source.view(), bytes.view(), &stored, &error))
      return out->append("Could not upload the file to ComfyUI: ") && out->append(error.view()), false;
    Value inputs = node.get("inputs"), uploaded;
    if (!(uploaded = Value::text(allocator, stored.view())).defined() || !inputs.set(field, uploaded) || !node.set("inputs", inputs))
      return out->append("There is not enough memory."), false;
  }
  stage("Waiting for ComfyUI to run the workflow...");
  String prompt_id(allocator);
  if (!comfy_submit_prompt(*host.network, allocator, server.view(), prompt, &prompt_id, &error)) return out->append("ComfyUI did not take the workflow: ") && out->append(error.view()), false;
  constexpr uint32_t kMaxPolls = 18000;      // (an hour at 200 ms)
  Value entry;
  bool finished = false;
  for (uint32_t poll = 0; poll < kMaxPolls; ++poll) {
    if (cancel && __atomic_load_n(cancel, __ATOMIC_RELAXED)) {
      String stop_error(allocator);
      if (!comfy_cancel_prompt(*host.network, allocator, server.view(), prompt_id.view(), &stop_error))
        return out->append("Stopped waiting for ComfyUI to run the workflow, but the job could not be stopped on the server: ") && out->append(stop_error.view()), false;
      return out->append("Stopped waiting for ComfyUI to run the workflow. ComfyUI was asked to stop the job."), false;
    }
    Value history;
    bool done = false, failed_flag = false;
    String why_text(allocator);
    if (!comfy_get_history(*host.network, allocator, server.view(), prompt_id.view(), &history, &done, &failed_flag, &why_text))
      return out->append("Could not ask ComfyUI how the workflow is doing: ") && out->append(why_text.view()), false;
    if (failed_flag) return out->append(why_text.view().empty() ? StringView("ComfyUI could not run the workflow.") : why_text.view()), false;
    if (done) {
      entry = history;
      finished = true;
      break;
    }
    kernel::sleep_us(200000);
  }
  if (!finished) return out->append("ComfyUI did not finish the workflow in time. It is still queued as ") && out->append(prompt_id.view()) && out->append("."), false;
  stage("Saving the results...");
  // Saves what came out: pictures, sounds and videos, each in the user's folder for it.
  String saved(allocator), failed_files(allocator);
  uint32_t kept = 0;
  const Value& outputs = entry.get("outputs");
  const auto lower = [](char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c + 32) : c; };
  const auto has_text = [&](StringView text, StringView word) {
    if (word.empty() || word.size() > text.size()) return false;
    for (uint64_t i = 0; i + word.size() <= text.size(); ++i) {
      uint64_t j = 0;
      while (j < word.size() && lower(text[i + j]) == lower(word[j])) ++j;
      if (j == word.size()) return true;
    }
    return false;
  };
  const auto folder_for = [&](StringView key, StringView filename) {
    StringView ext;
    const uint64_t dot = filename.rfind('.');
    if (dot != StringView::npos && dot + 1 < filename.size() && filename.size() - dot <= 9) ext = filename.without_prefix(dot + 1);
    char low[9] = {};
    for (uint64_t i = 0; i < ext.size(); ++i) low[i] = lower(ext[i]);
    const StringView e(low, ext.size());
    const bool audio = has_text(key, "audio") || e == "mp3" || e == "wav" || e == "flac" || e == "ogg" || e == "m4a" || e == "aac" || e == "opus" || e == "aiff";
    const bool video = !audio && (has_text(key, "video") || e == "mp4" || e == "webm" || e == "mov" || e == "mkv" || e == "avi" || e == "m4v" || e == "mpeg" || e == "mpg");
    if (audio) return "Audio";
    if (video) return "Video";
    return "Pictures";
  };
  for (uint64_t o = 0; o < outputs.size(); ++o) {
    const Value& node = outputs.at(o);
    for (uint64_t k = 0; k < node.size(); ++k) {
      const StringView key = node.key_at(k);
      if (key == "input_images") continue;      // previews of what went in, not results
      const Value& files_here = node.at(k);
      for (uint64_t j = 0; files_here.is_array() && j < files_here.size(); ++j) {
        const Value& item = files_here.at(j);
        const StringView filename = item.get("filename").as_text();
        if (filename.empty()) continue;
        String name(allocator);
        const uint64_t slash = filename.rfind('/');
        if (!name.assign(slash == StringView::npos ? filename : filename.without_prefix(slash + 1)) || !filesystem::valid_name(name.view()) || filesystem::is_dot(name.view())) continue;
        const uint64_t dot = name.view().rfind('.');
        StringView ext;
        if (dot != StringView::npos && dot + 1 < name.size() && name.size() - dot <= 9) ext = name.view().without_prefix(dot + 1);
        char low_ext[9] = {};
        for (uint64_t i = 0; i < ext.size(); ++i) low_ext[i] = lower(ext[i]);
        const StringView e(low_ext, ext.size());
        const bool known_media = e == "png" || e == "jpg" || e == "jpeg" || e == "webp" || e == "bmp" || e == "gif" || e == "tif" || e == "tiff" || e == "mp3" || e == "wav" || e == "flac" ||
                                 e == "ogg" || e == "m4a" || e == "aac" || e == "opus" || e == "aiff" || e == "mp4" || e == "webm" || e == "mov" || e == "mkv" || e == "avi" || e == "m4v" ||
                                 e == "mpeg" || e == "mpg";
        const bool known_key = key == "images" || key == "gifs" || key == "audio" || key == "video";
        if (!known_media && !known_key) continue;
        String url(allocator), enc(allocator);
        if (!(url.assign(server.view()) && url.append("/view?filename=") && comfy_url_encode(filename, &enc) && url.append(enc.view()) && url.append("&subfolder=") &&
              comfy_url_encode(item.get("subfolder").as_text(), &enc) && url.append(enc.view()) && url.append("&type=") &&
              comfy_url_encode(item.get("type").as_text().empty() ? StringView("output") : item.get("type").as_text(), &enc) && url.append(enc.view())))
          return out->append("There is not enough memory."), false;
        String bytes(allocator);
        uint32_t status = 0;
        if (!host.network->fetch(url.view(), "*/*", 512ull << 20, &bytes, &status) || status == 0 || status >= 400) {
          (void)(failed_files.append("\n  ") && failed_files.append(filename) && failed_files.append(" (could not be fetched from ComfyUI)"));
          continue;
        }
        String folder(allocator);
        if (!(folder.assign(layout::kDesktop) && folder.push_back('/') && folder.append(folder_for(key, filename)) && shared::make_folders(*host.files, folder.view()))) {
          (void)(failed_files.append("\n  ") && failed_files.append(filename) && failed_files.append(" (could not make the folder for it)"));
          continue;
        }
        const StringView stem = dot == StringView::npos || dot == 0 ? name.view() : name.view().first(dot);
        const StringView extension = dot == StringView::npos || dot == 0 ? StringView() : name.view().without_prefix(dot);
        String target(allocator);
        filesystem::DirectoryEntry existing;
        for (uint32_t n = 0; n < 1000; ++n) {
          if (!(target.assign(folder.view()) && target.push_back('/') && target.append(stem) && (n == 0 || (target.push_back('-') && target.append_uint(n))) && target.append(extension))) return out->append("There is not enough memory."), false;
          if (host.files->stat(target.view(), &existing) == Status::NotFound) break;
        }
        UniquePointer<filesystem::IFile> file;
        uint64_t done = 0;
        Status s = host.files->open_file(target.view(), filesystem::OpenMode::CreateTruncate, &file);
        if (s == Status::Ok) s = file->write(0, ConstByteView(reinterpret_cast<const uint8_t*>(bytes.data()), bytes.size()), &done);
        if (s == Status::Ok && done != bytes.size()) s = Status::NoSpace;
        if (s == Status::Ok) s = file->flush();
        file.reset();
        if (s != Status::Ok) {
          (void)host.files->remove(target.view());
          (void)(failed_files.append("\n  ") && failed_files.append(filename) && failed_files.append(" (could not be saved)"));
          continue;
        }
        ++kept;
        if (!(saved.append("\n  ") && saved.append(target.view()))) return out->append("There is not enough memory."), false;
      }
    }
  }
  out->clear();
  (void)(out->append("ComfyUI ran the workflow (job ") && out->append(prompt_id.view()) && out->append(")."));
  if (kept) (void)(out->append("\nSaved files:") && out->append(saved.view()));
  else (void)out->append("\nNo files came out of it.");
  if (!failed_files.empty()) (void)(out->append("\nNot saved:") && out->append(failed_files.view()));
  return true;
}

bool comfy_download_workflow_template(const ComfyUIHost& host, allocators::IAllocator& allocator, StringView name, const bool* cancel, String* out) {
  if (!host.files || !host.network) return out->append("There is no network or file system."), false;
  if (!comfy_valid_template_name(name)) return out->append("That is not a valid ComfyUI workflow name."), false;
  if (cancel && __atomic_load_n(cancel, __ATOMIC_RELAXED)) return out->append("The download was stopped."), false;
  String url(allocator), body(allocator), error(allocator);
  if (!(url.append(kComfyUITemplatesUrl) && url.append(name) && url.append(".json"))) return out->append("There is not enough memory."), false;
  uint32_t status = 0;
  if (!host.network->fetch(url.view(), "application/json", 32ull << 20, &body, &status)) return failed(out, "Could not fetch", url.view(), host.network->last_error());
  if (status == 0 || status >= 400) return out->append("The ComfyUI repository answered with error ") && out->append_uint(status) && out->append(" for ") && out->append(name) && out->append("."), false;
  if (cancel && __atomic_load_n(cancel, __ATOMIC_RELAXED)) return out->append("The download was stopped."), false;
  ComfyWorkflow workflow(allocator);
  if (!parse_comfy_workflow(allocator, body.view(), &workflow, &error)) return out->append("What the repository sent is not a ComfyUI workflow: ") && out->append(error.view()) && out->append("."), false;
  String folder(allocator), target(allocator);
  if (!(folder.assign(layout::kComfyUIWorkflows) && shared::make_folders(*host.files, folder.view()) && target.assign(folder.view()) && target.push_back('/') && target.append(name) && target.append(".json") &&
        shared::write_text_file(*host.files, target.view(), body.view())))
    return out->append("Could not save the workflow in ") && out->append(layout::kComfyUIWorkflows) && out->append("."), false;
  out->clear();
  (void)(out->append("Downloaded the ComfyUI workflow \"") && out->append(name) && out->append("\" to ") && out->append(target.view()) && out->append(".\n\n"));
  String summary(allocator);
  if (comfy_workflow_summary(workflow, target.view(), &summary)) (void)out->append(summary.view());
  return true;
}

// --- The service ------------------------------------------------------------

ComfyUIService::ComfyUIService(allocators::IAllocator& a, const ComfyUIHost& host)
    : allocator_(a), host_(host), status_(a), workflows_(a), templates_(a) {}

ComfyUIService::~ComfyUIService() {
  {
    kernel::ScopedMutex guard(lock_);
    closing_ = true;
    job_.reset();
    __atomic_store_n(&cancel_, true, __ATOMIC_RELAXED);
  }
  while (__atomic_load_n(&threads_, __ATOMIC_ACQUIRE) != 0) kernel::sleep_us(1000);
}

void ComfyUIService::start() {
  List<ComfyUILocalWorkflow> fresh(allocator_);
  if (read_workflows(&fresh)) {
    kernel::ScopedMutex guard(lock_);
    (void)workflows_.swap(fresh);
    ++status_.workflows_serial;
  }
}

bool ComfyUIService::refresh_workflows() {
  List<ComfyUILocalWorkflow> fresh(allocator_);
  const bool read = read_workflows(&fresh);
  {
    kernel::ScopedMutex guard(lock_);
    if (read) {
      (void)workflows_.swap(fresh);
      ++status_.workflows_serial;
    }
  }
  tell();
  return read;
}

bool ComfyUIService::read_workflows(List<ComfyUILocalWorkflow>* out) const {
  if (!host_.files) return false;
  UniquePointer<filesystem::IDirectory> folder;
  const Status s = host_.files->open_directory(layout::kComfyUIWorkflows, &folder);
  if (s == Status::NotFound) return true;      // (no workflow yet: an empty list)
  if (s != Status::Ok) return false;
  filesystem::DirectoryEntry entry;
  while (folder->next(&entry) == Status::Ok) {
    const StringView file = entry.name.view();
    if (file == "." || file == ".." || entry.type != filesystem::NodeType::File || !ends_with_json(file)) continue;
    UniquePointer<ComfyUILocalWorkflow> w = UniquePointer<ComfyUILocalWorkflow>::make(allocator_, allocator_);
    if (!w) return false;
    const uint64_t stem_size = file.size() - 5;
    if (!w->name.assign(file.first(stem_size)) || !w->path.assign(layout::kComfyUIWorkflows) || !w->path.push_back('/') || !w->path.append(file)) return false;
    String text(allocator_), error(allocator_);
    if (!shared::read_text_file(*host_.files, allocator_, w->path.view(), 64ull << 20, &text)) {
      (void)(w->problem.assign("It cannot be read.") && w->brief.assign("Cannot be read"));
    } else {
      ComfyWorkflow workflow(allocator_);
      if (!parse_comfy_workflow(allocator_, text.view(), &workflow, &error)) {
        (void)(w->problem.assign("It is not a workflow: ") && w->problem.append(error.view()) && w->brief.assign("Not a workflow"));
      } else {
        (void)(comfy_workflow_summary(workflow, w->path.view(), &w->details));
        (void)(w->brief.assign(workflow.api_format ? "API prompt" : "UI workflow") && w->brief.append(", ") && w->brief.append_uint(workflow.node_types.count()) && w->brief.append(" node types"));
        if (!workflow.models.empty()) {
          (void)(w->brief.append(", ") && w->brief.append_uint(workflow.models.count()) && w->brief.append(workflow.models.count() == 1 ? " model" : " models"));
        }
      }
    }
    if (w->details.empty() && !w->problem.empty()) (void)w->details.assign(w->problem.view());
    if (!w->brief.empty()) {
      // (sorted by name)
      uint64_t at = 0;
      while (at < out->count() && compare_text((*out)[at].name.view(), w->name.view()) <= 0) ++at;
      if (!out->insert(at, util::move(*w))) return false;
    }
  }
  return true;
}

bool ComfyUIService::begin(Job::Kind kind, StringView name) {
  if (!host_.files) return false;
  if (kind != Job::Kind::Templates && (kind == Job::Kind::Download && !comfy_valid_template_name(name))) return false;
  if (kind != Job::Kind::Templates && !host_.network) return false;
  {
    kernel::ScopedMutex guard(lock_);
    if (closing_ || working_ || job_) return false;
    UniquePointer<Job> job = UniquePointer<Job>::make(allocator_, allocator_);
    if (!job || !job->name.assign(name)) return false;
    job->kind = kind;
    job_ = util::move(job);
    working_ = true;
    __atomic_store_n(&cancel_, false, __ATOMIC_RELAXED);
    status_.job = kind == Job::Kind::Templates ? ComfyUIJob::Templates : kind == Job::Kind::Download ? ComfyUIJob::Download : ComfyUIJob::Run;
    (void)status_.name.assign(kind == Job::Kind::Templates ? StringView() : name);
    (void)status_.stage.assign(kind == Job::Kind::Templates ? "Loading the list of ComfyUI workflows..." : kind == Job::Kind::Download ? "Downloading..." : "Opening the workflow...");
    status_.result.clear();
    status_.failed = false, status_.stopping = false;
    status_.permille = 0;
    ++status_.status_serial;
  }
  tell();
  wake_worker();
  return true;
}

void ComfyUIService::wake_worker() {
  {
    kernel::ScopedMutex guard(lock_);
    if (!working_ || closing_ || !job_) return;
    // (the thread count is held by the caller only when it runs work() here)
  }
  kernel::Thread* thread = nullptr;
  if (kernel::running()) {
    __atomic_fetch_add(&threads_, 1u, __ATOMIC_ACQ_REL);
    thread = kernel::spawn(&ComfyUIService::worker_main, this, "comfyui");
    if (thread) kernel::detach(thread);
    else __atomic_fetch_sub(&threads_, 1u, __ATOMIC_ACQ_REL);
  }
  if (!thread) work();
}

void ComfyUIService::work() {
  while (true) {
    {
      kernel::ScopedMutex guard(lock_);
      if (closing_ || !job_) {
        job_.reset();
        working_ = false;
        break;
      }
      // The job stays in job_ while it runs, so that no second one starts meanwhile.
    }
    carry_out(*job_);
    {
      kernel::ScopedMutex guard(lock_);
      job_.reset();
      status_.job = ComfyUIJob::None;
      status_.name.clear();
      status_.stage.clear();
      status_.stopping = false;
      status_.permille = 0;
      ++status_.status_serial;
      if (closing_) {
        working_ = false;
        tell();
        break;
      }
    }
    tell();
  }
}

void ComfyUIService::describe_progress(StringView text) {
  {
    kernel::ScopedMutex guard(lock_);
    (void)status_.stage.assign(text);
    if (text == StringView("Checking the ComfyUI server...")) status_.permille = 100;
    else if (text == StringView("Checking the workflow...")) status_.permille = 250;
    else if (text == StringView("Uploading input files...")) status_.permille = 400;
    else if (text == StringView("Waiting for ComfyUI to run the workflow...")) status_.permille = 600;
    else if (text == StringView("Saving the results...")) status_.permille = 900;
    ++status_.status_serial;
  }
  tell();
}

void ComfyUIService::carry_out(const Job& job) {
  String out(allocator_);
  bool good = false;
  switch (job.kind) {
    case Job::Kind::Templates: {
      if (!host_.network) {
        (void)out.assign("There is no network.");
      } else {
        String body(allocator_), error(allocator_);
        uint32_t status = 0;
        List<ComfyTemplate> fresh(allocator_);
        if (!host_.network->fetch(kComfyUITemplatesIndexUrl, "application/json", 32ull << 20, &body, &status))
          (void)(out.assign("Could not fetch ") && out.append(kComfyUITemplatesIndexUrl) && out.append(" because ") && out.append(host_.network->last_error()) && out.append("."));
        else if (status == 0 || status >= 400)
          (void)(out.assign("The server answered with error ") && out.append_uint(status) && out.append("."));
        else if (!parse_comfy_template_index(allocator_, body.view(), &fresh, &error))
          (void)(out.assign("Could not read the list of ComfyUI workflows: ") && out.append(error.view()) && out.append("."));
        else {
          good = true;
          (void)(out.assign("Loaded ") && out.append_uint(fresh.count()) && out.append(fresh.count() == 1 ? " ComfyUI workflow from the repository." : " ComfyUI workflows from the repository."));
          kernel::ScopedMutex guard(lock_);
          (void)templates_.swap(fresh);
          status_.templates_loaded = true;
          ++status_.templates_serial;
        }
      }
      break;
    }
    case Job::Kind::Download:
      good = comfy_download_workflow_template(host_, allocator_, job.name.view(), &cancel_, &out);
      if (good) {
        List<ComfyUILocalWorkflow> fresh(allocator_);
        if (read_workflows(&fresh)) {
          kernel::ScopedMutex guard(lock_);
          (void)workflows_.swap(fresh);
          ++status_.workflows_serial;
        }
      }
      break;
    case Job::Kind::Run:
      good = comfy_run_workflow_file(host_, allocator_, job.name.view(), &cancel_, &ComfyUIService::progress_trampoline, this, &out);
      break;
  }
  {
    kernel::ScopedMutex guard(lock_);
    set_result_under_lock(out.view(), !good);
  }
}

void ComfyUIService::set_result_under_lock(StringView text, bool failed_flag) {
  (void)status_.result.assign(text);
  status_.failed = failed_flag;
  status_.stopping = false;
  ++status_.status_serial;
}

bool ComfyUIService::load_templates() {
  if (!host_.network) return false;
  return begin(Job::Kind::Templates, StringView());
}

bool ComfyUIService::download_template(StringView name) { return begin(Job::Kind::Download, name); }

bool ComfyUIService::run_workflow(StringView given) {
  if (!host_.files) return false;
  String path(allocator_);
  if (!clean_path(given, &path) || !is_within(path.view(), layout::kDesktop)) return false;
  filesystem::DirectoryEntry entry;
  if (host_.files->stat(path.view(), &entry) != Status::Ok || entry.type != filesystem::NodeType::File) return false;
  return begin(Job::Kind::Run, path.view());
}

void ComfyUIService::cancel() {
  {
    kernel::ScopedMutex guard(lock_);
    if (!job_ || job_->kind == Job::Kind::Templates || status_.stopping) return;
    __atomic_store_n(&cancel_, true, __ATOMIC_RELAXED);
    status_.stopping = true;
    (void)status_.stage.assign("Stopping...");
    ++status_.status_serial;
  }
  tell();
}

bool ComfyUIService::status(ComfyUIServiceStatus* out) const {
  kernel::ScopedMutex guard(lock_);
  out->job = status_.job, out->failed = status_.failed, out->templates_loaded = status_.templates_loaded, out->stopping = status_.stopping, out->permille = status_.permille;
  out->workflows_serial = status_.workflows_serial, out->templates_serial = status_.templates_serial, out->status_serial = status_.status_serial;
  return out->name.assign(status_.name) && out->stage.assign(status_.stage) && out->result.assign(status_.result);
}

}  // namespace ai
