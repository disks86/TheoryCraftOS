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

// The assistant without its window: it loads a model onto the best device there is, holds the conversation with it, carries out the tools the model calls (after
// asking the user where that is due), fetches models, and keeps settings and conversations.
//
// Everything that takes long happens on two threads of its own, one for the conversation and one for downloads and copies, which exist only while there is
// something to do. The functions here return at once and may be called from any thread; `changed` is called (on those threads, or the caller's) whenever there
// is something new to show. Without kernel threads (the tests) the work is done inside the call.
#pragma once
#include "Ai/ChatStore.hpp"
#include "Ai/Compute.hpp"
#include "Ai/Engine.hpp"
#include "Ai/MediaInput.hpp"
#include "Ai/ModelDownload.hpp"
#include "Ai/ModelStore.hpp"
#include "Ai/Sampler.hpp"
#include "Ai/Tools.hpp"
#include "Kernel/Sync.hpp"

namespace ai {

// What the assistant needs from the system around it.
struct AssistantHost {
  filesystem::IFileSystem* files = nullptr;      // (required)
  IModelNetwork* network = nullptr;              // for models; without it none can be fetched
  ToolHost tools;                                // (its network must be another one than `network`: both may be busy at once)
  void* context = nullptr;
  // What there is to compute with, asked for each time a model is loaded; and told when it is no longer used.
  bool (*hardware)(void* context, ComputeHardware* out) = nullptr;
  void (*release_hardware)(void* context) = nullptr;
  void (*changed)(void* changed_context) = nullptr;
  void* changed_context = nullptr;
  ModelClock clock;                              // (the kernel's if empty)
  uint64_t (*seconds)(void* context) = nullptr;  // seconds since 1970, for the conversations' dates
};

enum class Activity : uint8_t {
  Idle,
  Loading,       // a model is brought to the device: AssistantStatus::permille
  Reading,       // the model reads what is new in the conversation: permille
  Looking,       // a picture is made into what the model reads: permille
  Listening,     // the same for a recording
  Answering,
  UsingTool,
  Asking,        // the user must say whether a tool may be used: AssistantStatus::question, answer_question()
};

struct AssistantStatus {
  explicit AssistantStatus(allocators::IAllocator& a) : model(a), device(a), error(a), question(a), download(a), download_result(a) {}
  Activity activity = Activity::Idle;
  uint32_t permille = 0;
  String model;                          // that is loaded (or being loaded); "": none
  String device;                         // what it runs on: "GPU (AMD Radeon RX 9070)"
  String error;                          // what went wrong last, in plain words; "" after the next success
  String question;
  uint64_t question_serial = 0;      // counts the questions asked
  double tokens_per_second = 0;          // of the last answer
  uint32_t used = 0, context = 0;        // tokens of the conversation, and how many the model can remember
  uint32_t forgotten = 0;                // messages at the start of the conversation that no longer fit
  bool model_has_tools = false, model_can_think = false;
  bool model_takes_pictures = false, model_takes_sounds = false;
  WeightStoreStatus weights;
  uint64_t chat = 0;                     // the conversation's number; 0: not saved yet
  uint32_t messages = 0;
  // Downloads and copies, one after the other.
  String download;                       // the model's name; "": nothing to do
  uint32_t downloads_waiting = 0;
  bool copying = false;                  // a file of the user's, not a download
  ModelPhase phase = ModelPhase::Idle;
  uint64_t done = 0, total = 0, speed = 0;
  String download_result;                // how the last one ended
  bool download_failed = false;
  // These change when there is something new in what they count: the conversation, the list of conversations, the models, the settings.
  uint32_t message_serial = 0, chats_serial = 0, models_serial = 0, settings_serial = 0;
  bool busy = false;                     // send() would refuse
};

class Assistant {
 public:
  static constexpr uint32_t kMaxRounds = 40;          // answers with tool calls in a row, after which the model is stopped
  static constexpr uint64_t kMaxMessage = 1 << 20;    // bytes of what the user says
  static constexpr uint64_t kMaxAttachments = 8;      // to one message

  Assistant(allocators::IAllocator& allocator, const AssistantHost& host);
  ~Assistant();
  Assistant(const Assistant&) = delete;
  Assistant& operator=(const Assistant&) = delete;

  // Reads the settings and the list of conversations. To be called once, before anything else.
  void start();

  [[nodiscard]] bool status(AssistantStatus* out) const;
  // use(ConversationView) with the conversation as it is at this moment; it must be quick and call nothing here.
  template <class F>
  void with_messages(F&& use) const {
    kernel::ScopedMutex guard(lock_);
    use(messages_.view());
  }
  template <class F>
  void with_chats(F&& use) const {
    kernel::ScopedMutex guard(lock_);
    use(chats_.chats());
  }

  // Says something to the model (which is loaded first if need be). False if it is busy, no model is chosen, or the text is too long, or empty with no files.
  // `files`: the paths of pictures and recordings (Attachment::kind_of) that belong to it; they are copied.
  bool send(StringView text, ArrayView<const String> files = {});
  // Keeps a picture that is no file (from the clipboard), as PNG: *path is what send() takes; forget_file() if it is not sent after all.
  [[nodiscard]] bool keep_picture(ConstByteView png, String* path);
  void forget_file(StringView path);
  // Takes the last answer back and has it written anew.
  bool retry();
  void stop();
  void answer_question(bool allowed);

  void new_chat();
  void open_chat(uint64_t number);
  void delete_chat(uint64_t number);

  [[nodiscard]] bool settings(AssistantSettings* out) const;
  // Takes effect with the next answer. Choosing a model here loads it at once.
  bool change_settings(const AssistantSettings& settings);
  bool choose_model(StringView name);
  // Gives the device's memory back; the next message loads the model again.
  void unload();

  // The models that are here, and the downloads that stopped.
  [[nodiscard]] bool models(List<ModelRecord>* finished, List<ModelStore::Unfinished>* unfinished);
  // Fetches a model (also one whose download stopped, which goes on), or copies a .gguf file of the user's.
  bool download(StringView name);
  bool import_file(StringView path);
  void cancel_download();               // the one in progress; those waiting go on
  void delete_model(StringView name);

 private:
  struct Job {
    enum class Kind : uint8_t { Answer, Load, Unload, NewChat, OpenChat, DeleteChat, DeleteModel, SaveSettings };
    explicit Job(allocators::IAllocator& a) : text(a) {}
    Kind kind = Kind::Answer;
    uint64_t number = 0;
    String text;
  };
  struct Fetch {
    explicit Fetch(allocators::IAllocator& a) : name(a) {}
    String name;
    bool file = false;
  };
  enum class Permission : uint8_t { Open, Allowed, Denied };

  bool post(Job::Kind kind, uint64_t number = 0, StringView text = StringView());      // with lock_ held
  void wake_worker();          // without it
  void wake_fetcher();
  static void worker_main(void* self) { static_cast<Assistant*>(self)->work(); }
  static void fetcher_main(void* self) { static_cast<Assistant*>(self)->fetch(); }
  void work();
  void fetch();
  void carry_out(const Job& job);
  void fetch_one(const Fetch& what);

  // On the worker's thread:
  void answer();
  bool load_model();           // the chosen one, unless it is loaded already
  bool load_on(DeviceKind first, const ModelRecord& record, uint32_t context, DeviceKind* used, String* error);
  void unload_model();
  void read_parameters(const ModelRecord& record);
  bool write_answer(bool again = false);      // again: the first try came to nothing; without thinking this time
  bool fit_prompt(bool think, List<TokenId>* prompt, bool* thinking);
  // Attachments, as what the model reads.
  struct SeenPart {
    UniquePointer<MediaPart> part;      // its data goes once there are values
    UniquePointer<List<float>> values;  // null: not computed yet, or given up for others
    TokenId id = 0;                     // what stands for each of its places in a prompt
  };
  struct Seen {
    explicit Seen(allocators::IAllocator& a) : file(a), parts(a) {}
    String file;
    bool sound = false;
    List<UniquePointer<SeenPart>> parts;
  };
  bool keep_attachments();
  bool prepare_attachments(PromptWriter::Request* request);
  Seen* seen(const Attachment& attachment);
  bool prepare_file(Seen* to, String* error);
  static bool place_attachment(void* self, const Attachment& attachment, List<TokenId>* out);
  bool read_attachment(TokenId id);
  void make_room(uint64_t floats, const Seen* keep);
  void open_encoder(const ModelRecord& record);
  bool run_tool(const ToolCall& call);
  const ToolCall* open_call() const;      // the first call of the last answer that has no result yet
  bool add_tool_message(StringView tool, StringView text, bool failed);
  void close_calls(StringView why);
  void save_chat();
  bool instructions(String* out) const;

  void set_activity(Activity activity, uint32_t permille = 0);
  void set_error(StringView error, StringView detail = StringView());
  void tell() const;
  bool cancelled() const { return __atomic_load_n(&cancel_, __ATOMIC_RELAXED); }

  allocators::IAllocator& allocator_;
  AssistantHost host_;
  ModelStore store_;
  ToolBox tools_;

  mutable kernel::Mutex lock_;      // of everything up to the next comment. (What only a worker changes it may read without.)
  AssistantStatus status_;
  AssistantSettings settings_;
  ChatStore chats_;
  Conversation messages_;
  List<UniquePointer<Job>> jobs_;
  List<UniquePointer<Fetch>> fetches_;
  Permission permission_ = Permission::Open;
  bool working_ = false, fetching_ = false, closing_ = false;
  uint32_t threads_ = 0;            // running (atomic)
  bool cancel_ = false;             // (atomic)
  ModelProgress progress_;

  // The worker's own.
  ComputeDevice compute_;
  UniquePointer<SplitFileSource> source_, media_source_;
  UniquePointer<Engine> engine_;
  UniquePointer<MediaEncoder> encoder_;      // null: the model only reads
  List<UniquePointer<Seen>> seen_;
  TokenId next_id_ = 0;
  bool uses_tools_ = false;      // of the loaded model
  UniquePointer<PromptWriter> writer_;
  String loaded_;                   // the model's name
  String loaded_folder_, loaded_system_;
  uint32_t loaded_context_ = 0;
  uint64_t loaded_memory_ = 0;
  bool loaded_on_processor_ = false;
  SamplerOptions sampling_;
  List<String> stops_;
  List<TokenId> read_;              // what the engine has read
  uint32_t first_ = 0;              // the first message that still fits
  bool uses_hardware_ = false;

  // With lock_ held too.
  String asked_;                    // the question the user was asked last: what they allowed is that and nothing else
  List<uint32_t> granted_;          // the windows they let the assistant use until it has finished this answer
};

}  // namespace ai
