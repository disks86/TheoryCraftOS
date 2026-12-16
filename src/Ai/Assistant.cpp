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

#include "Ai/Assistant.hpp"
#include "FileSystem/SystemLayout.hpp"
#include "Kernel/Thread.hpp"
#include "Utility/ByteBuffer.hpp"
#include "Utility/ByteStream.hpp"

namespace ai {

namespace {
constexpr uint32_t kReadAtOnce = 256;           // tokens between two looks at how far it is
constexpr uint32_t kLeastContext = 2048;        // tokens: less is not tried when memory is short
constexpr StringView kUsageFile = "usage.bin";  // how often each expert was used, for the next time the model is loaded
constexpr uint64_t kMaxExperts = 1 << 20;
constexpr TokenId kMediaToken = 0x80000000u;    // the tokens that stand for parts of pictures and recordings (no model has that many words)
constexpr uint64_t kMostSeen = 64u << 20;       // floats of them that are kept, so that going on with a conversation does not need them computed again
constexpr uint64_t kMaxPreparedFile = ChatStore::kMaxFile;

constexpr StringView kInstructions = "You are a helpful assistant on a TheoryCraftOS computer. Answer from what you know, clearly and briefly.";
constexpr StringView kToolInstructions =
    " You also have tools: call one when the user asks for something only a tool can do or find out, such as the time, a calculation, or anything about their files, or wants something done in an application. Most questions need no tool.";
}  // namespace

Assistant::Assistant(allocators::IAllocator& allocator, const AssistantHost& host)
    : allocator_(allocator), host_(host), store_(allocator, *host.files, kModelPartBytes, host.clock), tools_(allocator, host.tools), status_(allocator), settings_(allocator), chats_(allocator, *host.files),
      messages_(allocator), jobs_(allocator), fetches_(allocator), compute_(allocator), seen_(allocator), loaded_(allocator), loaded_folder_(allocator), loaded_system_(allocator), stops_(allocator), read_(allocator), asked_(allocator), granted_(allocator) {
  progress_.context = this;
  progress_.changed = [](void* self, const ModelProgress& p) {
    Assistant& a = *static_cast<Assistant*>(self);
    {
      kernel::ScopedMutex guard(a.lock_);
      a.status_.phase = p.current_phase(), a.status_.done = p.bytes_done(), a.status_.total = p.bytes_total(), a.status_.speed = p.speed();
    }
    a.tell();
  };
}

Assistant::~Assistant() {
  {
    kernel::ScopedMutex guard(lock_);
    closing_ = true;
    jobs_.clear();
    fetches_.clear();
    __atomic_store_n(&cancel_, true, __ATOMIC_RELAXED);
    progress_.request_cancel();
  }
  while (__atomic_load_n(&threads_, __ATOMIC_ACQUIRE) != 0) kernel::sleep_us(1000);
  unload_model();
}

void Assistant::start() {
  kernel::ScopedMutex guard(lock_);
  (void)chats_.load_settings(&settings_);      // (what cannot be read is as it is at first)
  (void)chats_.load();
  ++status_.chats_serial, ++status_.models_serial, ++status_.settings_serial;
}

void Assistant::tell() const {
  if (host_.changed) host_.changed(host_.changed_context);
}

void Assistant::set_activity(Activity activity, uint32_t permille) {
  {
    kernel::ScopedMutex guard(lock_);
    if (status_.activity == activity && status_.permille == permille) return;
    status_.activity = activity, status_.permille = permille;
  }
  tell();
}

void Assistant::set_error(StringView error, StringView detail) {
  {
    kernel::ScopedMutex guard(lock_);
    (void)(status_.error.assign(error) && (detail.empty() || (status_.error.append(" (") && status_.error.append(detail) && status_.error.append(")"))));
  }
  tell();
}

bool Assistant::status(AssistantStatus* out) const {
  kernel::ScopedMutex guard(lock_);
  const AssistantStatus& s = status_;
  out->activity = s.activity, out->permille = s.permille, out->tokens_per_second = s.tokens_per_second, out->used = s.used, out->context = s.context, out->forgotten = s.forgotten;
  out->model_has_tools = s.model_has_tools, out->model_can_think = s.model_can_think, out->model_takes_pictures = s.model_takes_pictures, out->model_takes_sounds = s.model_takes_sounds, out->weights = s.weights, out->chat = s.chat, out->messages = static_cast<uint32_t>(messages_.count());
  out->copying = s.copying, out->phase = s.phase, out->done = s.done, out->total = s.total, out->speed = s.speed, out->download_failed = s.download_failed;
  out->question_serial = s.question_serial, out->message_serial = s.message_serial, out->chats_serial = s.chats_serial, out->models_serial = s.models_serial, out->settings_serial = s.settings_serial;
  const bool starting = s.download.empty() && fetches_.count() > 0;      // (asked for, and its thread has not looked yet)
  out->downloads_waiting = static_cast<uint32_t>(fetches_.count()) - starting;
  out->busy = s.activity != Activity::Idle || working_;
  return out->model.assign(s.model) && out->device.assign(s.device) && out->error.assign(s.error) && out->question.assign(s.question) && out->download.assign(starting ? fetches_[0]->name : s.download) &&
         out->download_result.assign(s.download_result);
}

bool Assistant::settings(AssistantSettings* out) const {
  kernel::ScopedMutex guard(lock_);
  return out->copy_from(settings_);
}

// --- The threads ------------------------------------------------------------

bool Assistant::post(Job::Kind kind, uint64_t number, StringView text) {
  UniquePointer<Job> job = UniquePointer<Job>::make(allocator_, allocator_);
  if (!job || closing_) [[unlikely]] return false;
  job->kind = kind, job->number = number;
  return job->text.assign(text) && jobs_.push_back(util::move(job));
}

void Assistant::wake_worker() {
  {
    kernel::ScopedMutex guard(lock_);
    if (working_ || closing_ || jobs_.count() == 0) return;
    working_ = true;
    __atomic_fetch_add(&threads_, 1u, __ATOMIC_ACQ_REL);
  }
  kernel::Thread* thread = kernel::running() ? kernel::spawn(&Assistant::worker_main, this, "assistant") : nullptr;
  if (thread) kernel::detach(thread);
  else work();
}

void Assistant::wake_fetcher() {
  {
    kernel::ScopedMutex guard(lock_);
    if (fetching_ || closing_ || fetches_.count() == 0) return;
    fetching_ = true;
    __atomic_fetch_add(&threads_, 1u, __ATOMIC_ACQ_REL);
  }
  kernel::Thread* thread = kernel::running() ? kernel::spawn(&Assistant::fetcher_main, this, "assistant-download") : nullptr;
  if (thread) kernel::detach(thread);
  else fetch();
}

void Assistant::work() {
  while (true) {
    UniquePointer<Job> job;
    {
      kernel::ScopedMutex guard(lock_);
      if (jobs_.count() && !closing_) {
        job = util::move(jobs_[0]);
        (void)jobs_.remove_at(0);
        __atomic_store_n(&cancel_, false, __ATOMIC_RELAXED);
      } else {
        working_ = false;
      }
    }
    if (!job) break;
    carry_out(*job);
  }
  tell();
  __atomic_fetch_sub(&threads_, 1u, __ATOMIC_ACQ_REL);      // (the last thing done with `this`)
}

void Assistant::fetch() {
  while (true) {
    UniquePointer<Fetch> what;
    {
      kernel::ScopedMutex guard(lock_);
      if (fetches_.count() && !closing_) {
        what = util::move(fetches_[0]);
        (void)fetches_.remove_at(0);
        (void)status_.download.assign(what->name);
        status_.copying = what->file, status_.phase = ModelPhase::Asking, status_.done = status_.total = status_.speed = 0;
        __atomic_store_n(&progress_.cancel, false, __ATOMIC_RELAXED);
      } else {
        fetching_ = false;
        status_.download.clear();
        status_.phase = ModelPhase::Idle;
      }
    }
    tell();
    if (!what) break;
    fetch_one(*what);
  }
  __atomic_fetch_sub(&threads_, 1u, __ATOMIC_ACQ_REL);
}

void Assistant::carry_out(const Job& job) {
  switch (job.kind) {
    case Job::Kind::Answer:
      answer();
      break;
    case Job::Kind::Load:
      (void)load_model();
      set_activity(Activity::Idle);
      break;
    case Job::Kind::Unload:
      unload_model();
      break;
    case Job::Kind::NewChat:
    case Job::Kind::OpenChat: {
      Conversation fresh(allocator_);
      const bool ok = job.kind == Job::Kind::NewChat || chats_.read(job.number, &fresh);
      if (!ok) {
        set_error("This conversation could not be read.");
        break;
      }
      kernel::ScopedMutex guard(lock_);
      messages_.clear();
      for (UniquePointer<ChatMessage>& m : fresh)
        if (!messages_.push_back(util::move(m))) [[unlikely]] break;
      status_.chat = job.number, status_.forgotten = 0, status_.used = 0;
      status_.error.clear();
      first_ = 0;
      ++status_.message_serial;
      break;
    }
    case Job::Kind::DeleteChat: {
      bool ok;
      {
        kernel::ScopedMutex guard(lock_);
        ok = chats_.remove(job.number);
        if (ok && status_.chat == job.number) {
          messages_.clear();
          status_.chat = 0, status_.forgotten = 0, status_.used = 0;
          first_ = 0;
          ++status_.message_serial;
        }
        ++status_.chats_serial;
      }
      if (!ok) set_error("This conversation could not be deleted.");
      break;
    }
    case Job::Kind::DeleteModel: {
      if (loaded_ == job.text) unload_model();
      const bool ok = store_.remove(job.text);
      {
        kernel::ScopedMutex guard(lock_);
        ++status_.models_serial;
        if (ok && settings_.model == job.text) {
          settings_.model.clear();
          ++status_.settings_serial;
          (void)chats_.save_settings(settings_);
        }
      }
      if (!ok) set_error("The model could not be deleted.");
      break;
    }
    case Job::Kind::SaveSettings: {
      AssistantSettings s(allocator_);
      if (!settings(&s) || !chats_.save_settings(s)) set_error("The settings could not be saved.");
      break;
    }
  }
  tell();
}

// --- What the window calls --------------------------------------------------

bool Assistant::keep_picture(ConstByteView png, String* path) { return chats_.keep_bytes(png, "png", path); }

void Assistant::forget_file(StringView path) {
  const uint64_t slash = path.rfind('/');
  if (slash != StringView::npos && path.first(slash) == filesystem::layout::kAssistantAttachments) chats_.remove_file(path.without_prefix(slash + 1));
}

bool Assistant::send(StringView text, ArrayView<const String> files) {
  text = text.trimmed();
  if ((text.empty() && files.empty()) || text.size() > kMaxMessage || files.size() > kMaxAttachments) return false;
  UniquePointer<ChatMessage> message = UniquePointer<ChatMessage>::make(allocator_, allocator_);
  if (!message || !message->text.assign(text)) [[unlikely]] return false;
  for (const String& path : files) {
    Attachment a(allocator_);
    const uint64_t slash = path.view().rfind('/');
    if (slash == StringView::npos || !Attachment::kind_of(path, &a.kind)) return false;
    if (!a.name.assign(path.view().without_prefix(slash + 1)) || !a.source.assign(path) || !message->attachments.push_back(util::move(a))) [[unlikely]] return false;
  }
  {
    kernel::ScopedMutex guard(lock_);
    if (working_ || jobs_.count() || status_.activity != Activity::Idle || settings_.model.empty()) return false;
    if (!messages_.push_back(util::move(message))) [[unlikely]] return false;
    if (!post(Job::Kind::Answer)) [[unlikely]] {
      (void)messages_.remove_at(messages_.count() - 1);
      return false;
    }
    granted_.clear(), permission_ = Permission::Open;
    status_.activity = Activity::Reading, status_.permille = 0;
    status_.error.clear();
    ++status_.message_serial;
  }
  tell();
  wake_worker();
  return true;
}

bool Assistant::retry() {
  {
    kernel::ScopedMutex guard(lock_);
    if (working_ || jobs_.count() || status_.activity != Activity::Idle || settings_.model.empty() || messages_.count() == 0) return false;
    uint64_t last = messages_.count();
    while (last > 0 && messages_[last - 1]->role != ChatMessage::Role::User) --last;
    if (last == 0 || !post(Job::Kind::Answer)) return false;
    while (messages_.count() > last) (void)messages_.remove_at(messages_.count() - 1);
    granted_.clear(), permission_ = Permission::Open;
    status_.activity = Activity::Reading, status_.permille = 0;
    status_.error.clear();
    ++status_.message_serial;
  }
  tell();
  wake_worker();
  return true;
}

void Assistant::stop() {
  bool was_asking = false;
  {
    kernel::ScopedMutex guard(lock_);
    __atomic_store_n(&cancel_, true, __ATOMIC_RELAXED);
    for (uint64_t i = jobs_.count(); i-- > 0;)
      if (jobs_[i]->kind == Job::Kind::Answer) {      // (asked for, but not begun)
        (void)jobs_.remove_at(i);
        status_.activity = Activity::Idle;
      }
    was_asking = status_.activity == Activity::Asking;
  }
  if (was_asking) {      // the model is told that the user did not want it, but not asked what it has to say to that
    {
      kernel::ScopedMutex guard(lock_);
      status_.activity = Activity::Idle;
      status_.question.clear();
    }
    close_calls("The user stopped this.");
    save_chat();
  }
  tell();
}

void Assistant::answer_question(bool allowed) {
  {
    kernel::ScopedMutex guard(lock_);
    if (status_.activity != Activity::Asking || !post(Job::Kind::Answer)) return;
    permission_ = allowed ? Permission::Allowed : Permission::Denied;
    status_.activity = allowed ? Activity::UsingTool : Activity::Reading;
    status_.permille = 0;
    status_.question.clear();
  }
  tell();
  wake_worker();
}

void Assistant::new_chat() {
  stop();
  {
    kernel::ScopedMutex guard(lock_);
    (void)post(Job::Kind::NewChat);
  }
  wake_worker();
}

void Assistant::open_chat(uint64_t number) {
  stop();
  {
    kernel::ScopedMutex guard(lock_);
    (void)post(Job::Kind::OpenChat, number);
  }
  wake_worker();
}

void Assistant::delete_chat(uint64_t number) {
  bool current;
  {
    kernel::ScopedMutex guard(lock_);
    current = status_.chat == number;
  }
  if (current) stop();
  {
    kernel::ScopedMutex guard(lock_);
    (void)post(Job::Kind::DeleteChat, number);
  }
  wake_worker();
}

bool Assistant::change_settings(const AssistantSettings& settings) {
  {
    kernel::ScopedMutex guard(lock_);
    const bool other_model = !(settings_.model == settings.model) && !settings.model.empty();
    if (!settings_.copy_from(settings) || !post(Job::Kind::SaveSettings)) [[unlikely]] return false;
    if (other_model && !post(Job::Kind::Load)) [[unlikely]] return false;
    ++status_.settings_serial;
  }
  tell();
  wake_worker();
  return true;
}

bool Assistant::choose_model(StringView name) {
  AssistantSettings s(allocator_);
  return settings(&s) && s.model.assign(name) && change_settings(s);
}

void Assistant::unload() {
  {
    kernel::ScopedMutex guard(lock_);
    (void)post(Job::Kind::Unload);
  }
  wake_worker();
}

bool Assistant::models(List<ModelRecord>* finished, List<ModelStore::Unfinished>* unfinished) { return store_.list(finished) && store_.list_unfinished(unfinished); }

bool Assistant::download(StringView name) {
  ModelName parsed(allocator_);
  UniquePointer<Fetch> what = UniquePointer<Fetch>::make(allocator_, allocator_);
  if (!host_.network || !what || !parse_model_name(name, &parsed) || !what->name.assign(parsed.display)) return false;
  {
    kernel::ScopedMutex guard(lock_);
    bool there = fetching_ && status_.download == what->name.view();
    for (const UniquePointer<Fetch>& f : fetches_) there |= f->name == what->name.view();
    if (there) return true;      // (it is on its way)
    if (!fetches_.push_back(util::move(what))) [[unlikely]] return false;
    status_.download_result.clear();
  }
  wake_fetcher();
  return true;
}

bool Assistant::import_file(StringView path) {
  UniquePointer<Fetch> what = UniquePointer<Fetch>::make(allocator_, allocator_);
  if (!what || path.empty() || !what->name.assign(path)) return false;
  what->file = true;
  {
    kernel::ScopedMutex guard(lock_);
    if (!fetches_.push_back(util::move(what))) [[unlikely]] return false;
    status_.download_result.clear();
  }
  wake_fetcher();
  return true;
}

void Assistant::cancel_download() { progress_.request_cancel(); }

void Assistant::delete_model(StringView name) {
  {
    kernel::ScopedMutex guard(lock_);
    (void)post(Job::Kind::DeleteModel, 0, name);
  }
  wake_worker();
}

// --- Downloads --------------------------------------------------------------

void Assistant::fetch_one(const Fetch& what) {
  ModelRecord record(allocator_);
  String detail(allocator_);
  ModelResult result;
  if (what.file) {
    result = store_.import_file(what.name, &record, &progress_);
  } else {
    DownloadOptions options;
    options.supported = [](void*, StringView family) { return family.empty() || architecture_supported(family); };
    ModelDownload download(store_, *host_.network, options);
    result = download.run(what.name, &progress_, &record);
    (void)detail.assign(download.detail());
  }
  bool choose = false;
  {
    kernel::ScopedMutex guard(lock_);
    String& r = status_.download_result;
    status_.download_failed = result != ModelResult::Ok && result != ModelResult::Cancelled;
    r.clear();
    if (result == ModelResult::Ok) (void)(r.append(record.name) && r.append(" is ready to use."));
    else (void)(r.append(result_text(result)) && (detail.empty() || (r.append(" (") && r.append(detail) && r.append(")"))));
    ++status_.models_serial;
    choose = result == ModelResult::Ok && settings_.model.empty();      // the first model there is, is the one to talk to
  }
  if (choose) (void)choose_model(record.name);
  tell();
}

// --- Loading a model --------------------------------------------------------

void Assistant::unload_model() {
  if (engine_ && engine_->expert_usage().size()) {
    ByteBuffer bytes(allocator_);
    String path(allocator_);
    bool ok = store_.path_of(loaded_folder_, kUsageFile, &path);
    for (const uint32_t n : engine_->expert_usage()) ok = ok && bytes.put32(n);
    UniquePointer<filesystem::IFile> file;
    uint64_t done = 0;
    if (ok && host_.files->open_file(path, filesystem::OpenMode::CreateTruncate, &file) == filesystem::Status::Ok) (void)file->write(0, bytes.view(), &done);      // (only a hint: without it the cache starts cold)
  }
  writer_.reset();
  encoder_.reset();      // (before the device goes)
  media_source_.reset();
  seen_.clear();
  engine_.reset();
  source_.reset();
  compute_.close();
  loaded_.clear();
  read_.clear();
  if (uses_hardware_ && host_.release_hardware) host_.release_hardware(host_.context);
  uses_hardware_ = false;
  {
    kernel::ScopedMutex guard(lock_);
    status_.model.clear(), status_.device.clear();
    status_.weights = WeightStoreStatus{};
    status_.context = 0, status_.used = 0;
    status_.model_has_tools = status_.model_can_think = status_.model_takes_pictures = status_.model_takes_sounds = false;
  }
}

void Assistant::read_parameters(const ModelRecord& record) {
  sampling_ = SamplerOptions{};
  const Value& p = record.params;
  const auto number = [&](StringView name, float* to, double least, double most) {
    const double v = p.get(name).as_number(*to);
    if (v >= least && v <= most) *to = static_cast<float>(v);
  };
  number("temperature", &sampling_.temperature, 0, 5);
  number("top_p", &sampling_.top_p, 0, 1);
  number("min_p", &sampling_.min_p, 0, 1);
  number("repeat_penalty", &sampling_.repeat_penalty, 0.1, 10);
  const int64_t k = p.get("top_k").as_int(sampling_.top_k), last = p.get("repeat_last_n").as_int(sampling_.repeat_last);
  sampling_.top_k = k >= 0 && k <= 1000000 ? static_cast<uint32_t>(k) : sampling_.top_k;
  sampling_.repeat_last = last >= 0 && last <= 65536 ? static_cast<uint32_t>(last) : sampling_.repeat_last;
  stops_.clear();
  const Value& stops = p.get("stop");
  for (uint64_t i = 0; stops.is_array() && i < stops.size() && i < 32; ++i) {
    String s(allocator_);
    if (!stops.at(i).as_text().empty() && s.assign(stops.at(i).as_text())) (void)stops_.push_back(util::move(s));
  }
}

// The part that sees or hears, if the model has one. Without it, it still talks.
void Assistant::open_encoder(const ModelRecord& record) {
  if (!record.media_bytes) return;
  String why(allocator_);
  media_source_ = store_.open_media(record);
  encoder_ = UniquePointer<MediaEncoder>::make(allocator_, allocator_);
  if (media_source_ && encoder_ && encoder_->open(*media_source_, &why)) return;
  encoder_.reset();
  media_source_.reset();
}

bool Assistant::load_on(DeviceKind first, const ModelRecord& record, uint32_t context, DeviceKind* used, String* error) {
  ComputeHardware hardware;
  if (!host_.hardware || !host_.hardware(host_.context, &hardware) || !compute_.open(hardware, first)) {
    (void)error->assign("There is not enough memory to run a model.");
    return false;
  }
  uses_hardware_ = true;
  *used = compute_.device()->kind();
  source_ = store_.open(record);
  engine_ = UniquePointer<Engine>::make(allocator_, allocator_, *compute_.device());
  writer_ = UniquePointer<PromptWriter>::make(allocator_, allocator_);
  if (!source_) {
    (void)error->assign("The model's files are damaged or missing. Delete it and download it again.");
    return false;
  }
  if (!engine_ || !writer_) [[unlikely]] {
    (void)error->assign("There is not enough memory to run a model.");
    return false;
  }
  // Which experts were used most the last time.
  List<uint32_t> usage(allocator_);
  String path(allocator_);
  UniquePointer<filesystem::IFile> file;
  if (store_.path_of(record.folder, kUsageFile, &path) && host_.files->open_file(path, filesystem::OpenMode::Read, &file) == filesystem::Status::Ok && file->size() <= kMaxExperts * 4) {
    ByteBuffer bytes(allocator_);
    uint64_t got = 0;
    if (bytes.append_unwritten(file->size()) && file->read(0, bytes.writable_view(), &got) == filesystem::Status::Ok && got == bytes.size()) {
      ByteReader r(bytes.view());
      for (uint64_t i = 0; i < got / 4; ++i)
        if (!usage.push_back(r.le32())) [[unlikely]] break;
    }
  }
  file.reset();
  EngineOptions options;
  options.context = context;
  options.device_memory = loaded_memory_;
  open_encoder(record);
  if (encoder_) {
    // What it needs while it works stays free; the rest is the model's. What that leaves is then the encoder's, to keep its weights there.
    const ITensorDevice& device = *compute_.device();
    const uint64_t most = device.memory_bytes() - device.memory_bytes() / 8, all = loaded_memory_ && loaded_memory_ < most ? loaded_memory_ : most, need = encoder_->memory_needed(device);
    options.device_memory = all > 2 * need ? all - need : all / 2;
    encoder_->use(*compute_.device(), all);
    if (encoder_->shape().kind == MediaShape::Kind::Gemma3 && options.batch < encoder_->shape().tokens()) options.batch = encoder_->shape().tokens();      // (its pictures are read at once)
  }
  options.host_memory = compute_.device()->shares_memory() ? 0 : compute_.host_memory();
  Engine::Loading loading;
  loading.expert_usage = usage.view();
  loading.progress = [](void* self, uint32_t permille) { static_cast<Assistant*>(self)->set_activity(Activity::Loading, permille); };
  loading.context = this;
  loading.cancel = &cancel_;
  return engine_->load(*source_, options, loading, error) && writer_->load(engine_->file(), engine_->tokenizer(), error);
}

bool Assistant::load_model() {
  AssistantSettings s(allocator_);
  if (!settings(&s)) [[unlikely]] return false;
  if (s.model.empty()) {
    set_error("No model is chosen.");
    return false;
  }
  if (engine_ && loaded_ == s.model.view() && loaded_context_ == s.context && loaded_memory_ == s.device_memory && loaded_on_processor_ == s.only_processor) return true;
  unload_model();
  {
    kernel::ScopedMutex guard(lock_);
    (void)status_.model.assign(s.model);
    status_.error.clear();
  }
  set_activity(Activity::Loading);
  ModelRecord record(allocator_);
  String error(allocator_), first_error(allocator_);
  bool ok = store_.find(s.model, &record);
  DeviceKind used = s.only_processor ? DeviceKind::Processor : DeviceKind::TensorUnit;
  if (!ok) (void)error.assign("The model is not on this computer any more. Choose another one.");
  else {
    loaded_context_ = s.context, loaded_memory_ = s.device_memory, loaded_on_processor_ = s.only_processor;
    // A model the best device cannot run is tried on the next one; where the memory is too small for the conversation's length, a shorter one is better than none.
    for (DeviceKind first = used;; first = static_cast<DeviceKind>(static_cast<uint32_t>(used) + 1)) {
      for (uint32_t context = s.context;; context /= 2) {
        encoder_.reset(), media_source_.reset(), writer_.reset(), engine_.reset(), source_.reset();
        ok = load_on(first, record, context, &used, &error);
        if (ok || cancelled() || !uses_hardware_ || context / 2 < kLeastContext) break;
        first = used;
      }
      if (first_error.empty()) (void)first_error.assign(error);
      if (ok || cancelled() || !uses_hardware_ || used == DeviceKind::Processor) break;
    }
  }
  if (!ok) {
    unload_model();
    if (cancelled()) set_error("Loading the model was stopped.");
    else set_error(!first_error.empty() ? first_error.view() : !error.empty() ? error.view() : StringView("The model could not be loaded."));
    return false;
  }
  read_parameters(record);
  // Llama 3.2 1B, and what is made from it (Ultravox): its template knows tools, but once there are any it calls them whatever it is asked, and never answers.
  const ModelShape& shape = engine_->shape();
  uses_tools_ = writer_->supports_tools() && !(shape.layers == 16 && shape.width == 2048 && shape.vocabulary == 128256);
  (void)(loaded_.assign(record.name) && loaded_folder_.assign(record.folder) && loaded_system_.assign(record.system));
  tools_.set_max_result(uint64_t{engine_->context()} * 3 / 4);      // (about a quarter of what it can remember)
  {
    kernel::ScopedMutex guard(lock_);
    const ITensorDevice& d = *compute_.device();
    status_.device.clear();
    (void)(status_.device.append(device_kind_name(d.kind())) && (d.name() == device_kind_name(d.kind()) || d.name().empty() || (status_.device.append(" (") && status_.device.append(d.name()) && status_.device.append(")"))));
    status_.context = engine_->context();
    status_.model_has_tools = uses_tools_, status_.model_can_think = writer_->supports_thinking();
    status_.model_takes_pictures = encoder_ && encoder_->shape().pictures(), status_.model_takes_sounds = encoder_ && encoder_->shape().sounds();
    status_.weights = engine_->weights_status();
  }
  tell();
  return true;
}

// --- The conversation -------------------------------------------------------

const ToolCall* Assistant::open_call() const {
  uint64_t last = messages_.count();
  while (last > 0 && messages_[last - 1]->role == ChatMessage::Role::Tool) --last;
  if (last == 0 || messages_[last - 1]->role != ChatMessage::Role::Assistant) return nullptr;
  const List<ToolCall>& calls = messages_[last - 1]->calls;
  const uint64_t answered = messages_.count() - last;
  return answered < calls.count() ? &calls[answered] : nullptr;
}

bool Assistant::add_tool_message(StringView tool, StringView text, bool failed) {
  UniquePointer<ChatMessage> m = UniquePointer<ChatMessage>::make(allocator_, allocator_);
  if (!m || !m->tool.assign(tool) || !m->text.assign(text)) [[unlikely]] return false;
  m->role = ChatMessage::Role::Tool, m->failed = failed;
  {
    kernel::ScopedMutex guard(lock_);
    if (!messages_.push_back(util::move(m))) [[unlikely]] return false;
    ++status_.message_serial;
  }
  tell();
  return true;
}

void Assistant::close_calls(StringView why) {
  while (const ToolCall* call = open_call())
    if (!add_tool_message(call->name, why, true)) [[unlikely]] return;
}

void Assistant::save_chat() {
  bool ok;
  {
    kernel::ScopedMutex guard(lock_);
    ok = messages_.count() == 0 || chats_.write(&status_.chat, messages_.view(), host_.seconds ? host_.seconds(host_.context) : 0);
    ++status_.chats_serial;
  }
  if (!ok) set_error("The conversation could not be saved.");
}

bool Assistant::instructions(String* out) const {
  AssistantSettings s(allocator_);
  if (!settings(&s)) [[unlikely]] return false;
  bool ok = out->append(kInstructions) && (!uses_tools_ || out->append(kToolInstructions));
  TemplateClock t;
  if (host_.tools.now && host_.tools.now(host_.tools.context, &t))      // (the day only: it must not change with every message, or all would have to be read again)
    ok = ok && out->append(" Today is ") && out->append_int(t.year) && out->append(t.month < 10 ? "-0" : "-") && out->append_int(t.month) && out->append(t.day < 10 ? "-0" : "-") && out->append_int(t.day) && out->append(".");
  if (!loaded_system_.empty()) ok = ok && out->append("\n\n") && out->append(loaded_system_);
  if (!s.instructions.empty()) ok = ok && out->append("\n\n") && out->append(s.instructions);
  return ok;
}

// --- Pictures and recordings ------------------------------------------------

// Copies those that were just added. False (and the turn is over) if one cannot be read.
bool Assistant::keep_attachments() {
  bool all = true;
  String name(allocator_);
  for (UniquePointer<ChatMessage>& m : messages_)
    for (Attachment& a : m->attachments.view()) {
      if (a.source.empty()) continue;
      String file(allocator_);
      const bool ok = chats_.keep_file(a.source, &file);
      kernel::ScopedMutex guard(lock_);
      if (!ok) all = !name.assign(a.name);
      a.failed = !ok;
      a.file = util::move(file);
      a.source.clear();
    }
  if (!all) set_error("This file could not be read, or is too large. What you said was kept: press Try Again to have it answered without the file.", name);
  return all;
}

Assistant::Seen* Assistant::seen(const Attachment& attachment) {
  for (UniquePointer<Seen>& s : seen_)
    if (s->file == attachment.file.view()) return s.get();
  return nullptr;
}

// Makes the file's parts, without what they mean to the model.
bool Assistant::prepare_file(Seen* to, String* error) {
  String path(allocator_);
  UniquePointer<filesystem::IFile> file;
  ByteBuffer bytes(allocator_);
  MediaParts parts(allocator_);
  uint64_t got = 0;
  if (!chats_.path_of_file(to->file, &path) || host_.files->open_file(path, filesystem::OpenMode::Read, &file) != filesystem::Status::Ok || file->size() > kMaxPreparedFile || !bytes.append_unwritten(file->size()) ||
      file->read(0, bytes.writable_view(), &got) != filesystem::Status::Ok || got != bytes.size()) {
    (void)error->assign("The file could not be read.");
    return false;
  }
  if (!(to->sound ? prepare_sound(bytes.view(), encoder_->shape(), &parts, error) : prepare_picture(bytes.view(), encoder_->shape(), &parts, error))) return false;
  const bool again = to->parts.count() == parts.count();      // (its values were given up: the parts keep their names)
  for (uint64_t i = 0; i < parts.count(); ++i) {
    if (!again) {
      UniquePointer<SeenPart> p = UniquePointer<SeenPart>::make(allocator_);
      if (!p || !to->parts.push_back(util::move(p))) [[unlikely]] return (void)error->assign("There is not enough memory for this picture or recording."), false;
      to->parts[i]->id = kMediaToken | (next_id_++ & (kMediaToken - 1));
    }
    if (!to->parts[i]->values) to->parts[i]->part = util::move(parts[i]);
  }
  return true;
}

// Gets what the request has to say about the conversation's attachments. False if one turned out to be damaged.
bool Assistant::prepare_attachments(PromptWriter::Request* request) {
  if (!encoder_) return true;
  const MediaShape& shape = encoder_->shape();
  request->pictures = shape.pictures(), request->sounds = shape.sounds();
  request->picture_word = shape.kind == MediaShape::Kind::Gemma3 ? StringView("<start_of_image>") : shape.kind == MediaShape::Kind::Idefics3 ? StringView("<image>") : StringView();
  request->place = &Assistant::place_attachment;
  request->context = this;
  for (const UniquePointer<ChatMessage>& m : request->messages)
    for (Attachment& a : m->attachments.view()) {
      if (!request->takes(a) || seen(a)) continue;
      UniquePointer<Seen> fresh = UniquePointer<Seen>::make(allocator_, allocator_);
      String error(allocator_);
      if (!fresh || !fresh->file.assign(a.file)) [[unlikely]] return set_error("There is not enough memory for this conversation."), false;
      fresh->sound = a.kind == Attachment::Kind::Sound;
      if (cancelled()) return false;
      if (!prepare_file(fresh.get(), &error)) {
        {
          kernel::ScopedMutex guard(lock_);
          a.failed = true;
        }
        set_error(error, a.name);
        return false;
      }
      if (!seen_.push_back(util::move(fresh))) [[unlikely]] return set_error("There is not enough memory for this conversation."), false;
    }
  return true;
}

bool Assistant::place_attachment(void* self, const Attachment& attachment, List<TokenId>* out) {
  Assistant& a = *static_cast<Assistant*>(self);
  const Seen* s = a.seen(attachment);
  if (!s) [[unlikely]] return false;
  const Tokenizer& tokenizer = a.engine_->tokenizer();
  for (const UniquePointer<SeenPart>& p : s->parts) {
    if (!tokenizer.encode(p->part->before, true, out)) [[unlikely]] return false;
    for (uint32_t i = 0; i < p->part->tokens; ++i)
      if (!out->push_back(p->id)) [[unlikely]] return false;
    if (!tokenizer.encode(p->part->after, true, out)) [[unlikely]] return false;
  }
  return true;
}

// Gives up values of other attachments, the oldest first, so that `floats` more are not too many.
void Assistant::make_room(uint64_t floats, const Seen* keep) {
  uint64_t all = floats;
  for (const UniquePointer<Seen>& s : seen_)
    for (const UniquePointer<SeenPart>& p : s->parts) all += p->values ? p->values->count() : 0;
  for (UniquePointer<Seen>& s : seen_) {
    if (all <= kMostSeen) return;
    if (s.get() == keep) continue;
    for (UniquePointer<SeenPart>& p : s->parts) all -= p->values ? p->values->count() : 0, p->values.reset();
  }
}

// The engine reads the part `id` stands for.
bool Assistant::read_attachment(TokenId id) {
  Seen* owner = nullptr;
  SeenPart* part = nullptr;
  uint64_t at = 0;
  for (UniquePointer<Seen>& s : seen_)
    for (uint64_t i = 0; i < s->parts.count(); ++i)
      if (s->parts[i]->id == id) owner = s.get(), part = s->parts[i].get(), at = i;
  if (!part || !encoder_) [[unlikely]] return false;
  const MediaShape& shape = encoder_->shape();
  if (!part->values) {
    String error(allocator_);
    set_activity(owner->sound ? Activity::Listening : Activity::Looking, static_cast<uint32_t>(at * 1000 / owner->parts.count()));
    if (!part->part->data && !prepare_file(owner, &error)) return set_error(error), false;
    const uint64_t floats = uint64_t{part->part->tokens} * shape.out_width;
    make_room(floats, owner);
    UniquePointer<List<float>> values = UniquePointer<List<float>>::make(allocator_, allocator_);
    if (!values || !values->resize(floats)) [[unlikely]] return false;
    const MediaPart& p = *part->part;
    const bool ok = owner->sound ? encoder_->encode_sound(p.bands(), p.frames, values->view(), &cancel_) : encoder_->encode_picture(p.pixels(), values->view(), &cancel_);
    if (!ok) return false;
    part->values = util::move(values);
    part->part->data.reset();
  }
  return engine_->read_values(part->values->view(), shape.kind == MediaShape::Kind::Gemma3, &cancel_);
}

// The conversation as tokens, without its first messages if it is too long.
bool Assistant::fit_prompt(bool think, List<TokenId>* prompt, bool* thinking) {
  AssistantSettings s(allocator_);
  String system(allocator_), error(allocator_);
  if (!settings(&s) || !instructions(&system)) [[unlikely]] return set_error("There is not enough memory for this conversation."), false;
  PromptWriter::Request request;
  request.system = system;
  request.think = s.think && think;
  if (uses_tools_) request.tools = tools_.definitions(s.tools);
  if (host_.tools.now) (void)host_.tools.now(host_.tools.context, &request.now);
  const uint32_t context = engine_->context(), reserve = context / 4 < 1024 ? context / 4 : 1024;
  uint32_t limit = context - reserve;
  while (true) {
    request.messages = messages_.view().dropped(first_);
    if (!prepare_attachments(&request)) return false;
    if (!writer_->write(request, engine_->tokenizer(), prompt, thinking, &error)) return set_error(error), false;
    if (prompt->count() <= limit) break;
    // Forget from the start on, up to a question of the user's; then more than need be, so that it does not happen again at once (all must be read anew each time).
    limit = context / 2;
    uint64_t next = first_ + 1;
    while (next < messages_.count() && messages_[next]->role != ChatMessage::Role::User) ++next;
    if (next >= messages_.count()) {
      if (prompt->count() <= context - reserve) break;
      if (request.tools.defined()) {      // (what the model is told about its tools is a good thousand tokens: in a short memory they go first)
        request.tools = Value();
        continue;
      }
      return set_error("This is more than the model can remember at once. Say it in fewer words, or raise the conversation length in the settings."), false;
    }
    first_ = static_cast<uint32_t>(next);
  }
  kernel::ScopedMutex guard(lock_);
  status_.forgotten = first_;
  return true;
}

// Has the model write one message. False if it broke off (and the turn is over).
bool Assistant::write_answer(bool again) {
  List<TokenId> prompt(allocator_);
  bool thinking = false;
  set_activity(Activity::Reading);
  if (!fit_prompt(!again, &prompt, &thinking)) return false;
  // What the engine has read already and is still the same need not be read again (but the last token must, for its logits).
  uint64_t same = 0;
  while (same + 1 < prompt.count() && same < read_.count() && prompt[same] == read_[same]) ++same;
  while (same > 0 && (prompt[same] & kMediaToken) && prompt[same] == prompt[same - 1]) --same;      // (a part of a picture is read whole)
  engine_->rewind(static_cast<uint32_t>(same));
  while (read_.count() > same) (void)read_.remove_at(read_.count() - 1);
  const ArrayView<const TokenId> fresh = prompt.view().dropped(same);
  for (uint64_t at = 0; at < fresh.size();) {
    const bool media = fresh[at] & kMediaToken;
    uint64_t n = 1;      // up to where something else begins
    while (at + n < fresh.size() && (media ? fresh[at + n] == fresh[at] : n < kReadAtOnce && !(fresh[at + n] & kMediaToken))) ++n;
    const ArrayView<const TokenId> part = fresh.subview(at, n);
    if (!(media ? read_attachment(part[0]) : engine_->read(part, &cancel_))) {
      engine_->rewind(static_cast<uint32_t>(read_.count()));
      if (!cancelled()) set_error(media ? "There is not enough memory for the model to take in this picture or recording. Try a smaller model, or a shorter conversation length in the settings." : "The model stopped working while it read the conversation.");
      return false;
    }
    for (const TokenId t : part)
      if (!read_.push_back(t)) [[unlikely]] return set_error("There is not enough memory for this conversation."), false;
    at += part.size();
    set_activity(Activity::Reading, static_cast<uint32_t>(at * 1000 / fresh.size()));
  }

  UniquePointer<ChatMessage> made = UniquePointer<ChatMessage>::make(allocator_, allocator_);
  if (!made) [[unlikely]] return set_error("There is not enough memory for this conversation."), false;
  ChatMessage& message = *made;      // (it stays where it is)
  message.role = ChatMessage::Role::Assistant;
  {
    kernel::ScopedMutex guard(lock_);
    if (!messages_.push_back(util::move(made))) [[unlikely]] return false;
    ++status_.message_serial;
  }
  set_activity(Activity::Answering);
  const Tokenizer& tokenizer = engine_->tokenizer();
  AnswerReader reader(allocator_, message, uses_tools_, thinking);
  const uint64_t start = host_.clock.now();
  Sampler sampler(allocator_, sampling_, start * 0x9E3779B97F4A7C15ull + read_.count());
  String piece(allocator_);
  uint32_t made_tokens = 0;
  bool ok = true, stopped = false, full = false;
  while (ok && !stopped) {
    if (cancelled()) break;
    const TokenId token = sampler.pick(engine_->logits(), read_.view());
    if (token == kNoToken) [[unlikely]] {
      set_error("The model gave no usable answer.");
      ok = false;
      break;
    }
    if (tokenizer.ends_answer(token)) break;
    piece.clear();
    const bool control = tokenizer.is_control(token);
    if (!control || AnswerReader::knows(tokenizer.bytes(token))) ok = tokenizer.decode(token, control, &piece);
    ++made_tokens;
    const uint64_t now = host_.clock.now();
    {
      kernel::ScopedMutex guard(lock_);
      ok = ok && reader.add(piece);
      for (const String& stop : stops_) {
        const uint64_t at = message.text.view().find(stop.view());
        if (at == StringView::npos) continue;
        message.text.truncate(at);
        stopped = true;
      }
      status_.used = engine_->position() + (engine_->position() < engine_->context());
      status_.tokens_per_second = now > start ? static_cast<double>(made_tokens) * 1000 / static_cast<double>(now - start) : 0;
      ++status_.message_serial;
    }
    if (!ok) [[unlikely]] {
      set_error("There is not enough memory for this conversation.");
      break;
    }
    tell();
    if (stopped) break;
    full = engine_->position() >= engine_->context();
    if (full) break;
    if (!engine_->read(ArrayView<const TokenId>(&token, 1), &cancel_)) {
      engine_->rewind(static_cast<uint32_t>(read_.count()));
      if (cancelled()) break;
      set_error("The model stopped working while it wrote the answer.");
      ok = false;
      break;
    }
    if (!read_.push_back(token)) [[unlikely]] {
      engine_->rewind(static_cast<uint32_t>(read_.count()));
      ok = false;
    }
  }
  const bool broke_off = cancelled() || !ok || full;
  bool empty, retry;
  {
    kernel::ScopedMutex guard(lock_);
    ok = reader.finish() && ok;
    message.failed = broke_off;
    status_.weights = engine_->weights_status();
    empty = message.text.empty() && message.calls.count() == 0;
    retry = empty && !broke_off && !again;      // (small models do that now and then: they think, and forget to say it)
    if (retry || (empty && message.thinking.empty())) (void)messages_.remove_at(messages_.count() - 1);      // nothing to keep
    ++status_.message_serial;
  }
  if (retry) return write_answer(true);
  if (full) set_error("The answer was cut off: the conversation is as long as the model can remember.");
  else if (empty && !broke_off) set_error("The model gave an empty answer. Try again, or ask in another way.");
  tell();
  return ok && !broke_off && !empty;
}

// Does (or asks about) one call. False if the user has to say something first.
bool Assistant::run_tool(const ToolCall& call) {
  AssistantSettings s(allocator_);
  String text(allocator_);
  if (call.name.empty()) return add_tool_message("", "This was not a valid tool call: it must be a JSON object with \"name\" and \"arguments\".", true);
  if (!settings(&s)) [[unlikely]] return false;
  // (asked again after the user agreed: what the call is about may have changed meanwhile, and then they are asked about what it is now)
  List<uint32_t> granted(allocator_);
  uint32_t grants = 0;
  {
    kernel::ScopedMutex guard(lock_);
    if (!granted.append(granted_.view())) [[unlikely]] return false;
  }
  const ToolBox::Ask ask = tools_.check(s.tools, call.name, call.arguments, &text, granted.view(), &grants);
  Permission permission;
  {
    kernel::ScopedMutex guard(lock_);
    permission = permission_;
    permission_ = Permission::Open;
    if (ask == ToolBox::Ask::Yes && permission == Permission::Allowed && asked_ != text.view()) permission = Permission::Open;
    if (ask == ToolBox::Ask::Yes && permission == Permission::Allowed && grants && !granted_.push_back(grants)) [[unlikely]] return false;
    if (ask == ToolBox::Ask::Yes && permission == Permission::Open) {
      if (!asked_.assign(text) || !status_.question.assign(text)) [[unlikely]] return false;
      status_.activity = Activity::Asking;
      ++status_.question_serial;
    }
  }
  if (ask == ToolBox::Ask::Refused) return add_tool_message(call.name, text, true);
  if (ask == ToolBox::Ask::Yes) {
    if (permission == Permission::Open) return tell(), false;
    if (permission == Permission::Denied) return add_tool_message(call.name, "The user did not allow this.", true);
  }
  set_activity(Activity::UsingTool);
  const bool done = tools_.run(call.name, call.arguments, &cancel_, &text);
  return add_tool_message(call.name, text.empty() ? StringView("It did not work.") : text.view(), !done);
}

void Assistant::answer() {
  bool going = keep_attachments() && load_model();
  while (going) {
    if (cancelled()) break;
    if (const ToolCall* call = open_call()) {
      going = run_tool(*call);
      if (!going) {
        kernel::ScopedMutex guard(lock_);
        if (status_.activity == Activity::Asking) return;      // (answer_question() goes on here)
      }
      continue;
    }
    if (messages_.count() == 0 || messages_[messages_.count() - 1]->role == ChatMessage::Role::Assistant) break;
    uint32_t rounds = 0;
    for (uint64_t i = messages_.count(); i-- > 0 && messages_[i]->role != ChatMessage::Role::User;) rounds += messages_[i]->role == ChatMessage::Role::Assistant;
    if (rounds >= kMaxRounds) {
      set_error("The model kept using tools without coming to an answer, so it was stopped.");
      break;
    }
    going = write_answer();
  }
  close_calls("The user stopped this.");      // (every call needs an answer, or the model would be confused the next time)
  save_chat();
  set_activity(Activity::Idle);
}

}  // namespace ai
