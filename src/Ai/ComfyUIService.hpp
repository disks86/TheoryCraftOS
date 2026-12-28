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

// ComfyUI outside the chat: the workflows kept in /Desktop/Documents/ComfyUI, the templates of the ComfyUI repository, and running a workflow on the local
// ComfyUI server. This is the work behind the assistant's ComfyUI page (src/Desktop/AssistantWindow) and the shared part of the ComfyUI tools
// (src/Ai/Tools.cpp). Work that can take a while runs on a thread of its own while there is something to do; `changed` says there is something new to show.
// Without threads (kernel::running() is false: the tests) it is done inside the call.
#pragma once
#include <stdint.h>
#include "Ai/ComfyUI.hpp"
#include "Ai/ModelDownload.hpp"
#include "Allocators/IAllocator.hpp"
#include "FileSystem/IFileSystem.hpp"
#include "Kernel/Sync.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/String.hpp"
#include "Utility/StringView.hpp"

namespace ai {

// What the ComfyUI work needs from the system around it.
struct ComfyUIHost {
  filesystem::IFileSystem* files = nullptr;
  IModelNetwork* network = nullptr;      // null: only the workflows that are already here can be used
  StringView server = kComfyUIDefaultServer;
  StringView folder = "/Linux/opt/ComfyUI";
  void (*changed)(void* context) = nullptr;
  void* context = nullptr;
};

// Called with a few words about the step a run is in ("Checking the ComfyUI server...").
using ComfyProgress = void (*)(void* context, StringView stage);

// Runs a workflow file on the ComfyUI server: converts and checks it against /object_info, uploads the media files on this computer, queues it on /prompt,
// waits on /history and saves what /view gives. `cancel` stops it and asks the server to stop the job. This is the work behind run_comfyui_workflow.
[[nodiscard]] bool comfy_run_workflow_file(const ComfyUIHost& host, allocators::IAllocator& allocator, StringView path, const bool* cancel, ComfyProgress progress,
                                           void* progress_context, String* out);
// Downloads one template of the ComfyUI repository into /Desktop/Documents/ComfyUI, as download_comfyui_workflow does.
[[nodiscard]] bool comfy_download_workflow_template(const ComfyUIHost& host, allocators::IAllocator& allocator, StringView name, const bool* cancel, String* out);

// A workflow file in /Desktop/Documents/ComfyUI.
struct ComfyUILocalWorkflow {
  explicit ComfyUILocalWorkflow(allocators::IAllocator& a) : name(a), path(a), brief(a), details(a), problem(a) {}
  String name;       // the file name without ".json"
  String path;       // the whole path
  String brief;      // one line: "UI workflow, 5 nodes, 2 models" (or why it is no workflow)
  String details;    // what open_comfyui_workflow says about it; empty if it cannot be read
  String problem;    // why it cannot be read or is not a workflow; empty if it can
  [[nodiscard]] bool valid() const { return problem.empty(); }
};

enum class ComfyUIJob : uint8_t { None, Templates, Download, Run };

struct ComfyUIServiceStatus {
  explicit ComfyUIServiceStatus(allocators::IAllocator& a) : name(a), stage(a), result(a) {}
  ComfyUIJob job = ComfyUIJob::None;
  String name;             // the workflow or template it works on; empty for the template list, or when there is no job
  String stage;            // where the work is now, in a few words
  String result;           // how the last download, run or template fetch ended
  bool failed = false;      // the last result is an error
  bool templates_loaded = false;      // the list of the ComfyUI repository is here
  bool stopping = false;    // Stop was pressed and the work has not ended yet
  uint32_t permille = 0;    // 0..1000 through a run's steps
  uint32_t workflows_serial = 0, templates_serial = 0, status_serial = 0;
};

class ComfyUIService {
 public:
  ComfyUIService(allocators::IAllocator& allocator, const ComfyUIHost& host);
  ~ComfyUIService();
  ComfyUIService(const ComfyUIService&) = delete;
  ComfyUIService& operator=(const ComfyUIService&) = delete;

  // Reads the workflows in /Desktop/Documents/ComfyUI. To be called once, before anything else.
  void start();
  [[nodiscard]] bool has_network() const { return host_.network != nullptr; }
  // Reads the folder of workflows again. True if the list could be read (an absent folder is an empty list).
  bool refresh_workflows();
  // Starts fetching the repository's list of templates. False: no network, or work is in progress.
  bool load_templates();
  // Starts downloading one template into the folder of workflows. False: no network, not a valid template name, or work is in progress.
  bool download_template(StringView name);
  // Starts running one workflow file in /Desktop. False: work is in progress, the path is not under /Desktop, or it is not a file.
  bool run_workflow(StringView path);
  // Asks the run or download in progress to stop.
  void cancel();

  [[nodiscard]] bool status(ComfyUIServiceStatus* out) const;
  template <class F>
  void with_workflows(F&& use) const {
    kernel::ScopedMutex guard(lock_);
    use(static_cast<const List<ComfyUILocalWorkflow>&>(workflows_).view());
  }
  template <class F>
  void with_templates(F&& use) const {
    kernel::ScopedMutex guard(lock_);
    use(static_cast<const List<ComfyTemplate>&>(templates_).view());
  }
  bool search_templates(StringView query, uint64_t limit, List<const ComfyTemplate*>* out) const {
    kernel::ScopedMutex guard(lock_);
    return search_comfy_templates(templates_, query, limit, out);
  }

 private:
  struct Job {
    enum class Kind : uint8_t { Templates, Download, Run };
    explicit Job(allocators::IAllocator& a) : name(a) {}
    Kind kind = Kind::Templates;
    String name;
  };

  bool begin(Job::Kind kind, StringView name);
  void wake_worker();
  void work();
  static void worker_main(void* self) {
    ComfyUIService* service = static_cast<ComfyUIService*>(self);
    service->work();
    __atomic_fetch_sub(&service->threads_, 1u, __ATOMIC_ACQ_REL);      // (the last thing done with it)
  }
  void carry_out(const Job& job);
  void describe_progress(StringView stage);
  static void progress_trampoline(void* self, StringView stage) { static_cast<ComfyUIService*>(self)->describe_progress(stage); }
  bool read_workflows(List<ComfyUILocalWorkflow>* out) const;
  void set_result_under_lock(StringView text, bool failed);
  void tell() const { if (host_.changed) host_.changed(host_.context); }

  allocators::IAllocator& allocator_;
  ComfyUIHost host_;

  mutable kernel::Mutex lock_;      // of everything up to the next comment
  ComfyUIServiceStatus status_;
  List<ComfyUILocalWorkflow> workflows_;
  List<ComfyTemplate> templates_;
  UniquePointer<Job> job_;      // the one that is queued or running; null: none
  bool working_ = false, closing_ = false;
  uint32_t threads_ = 0;            // running (atomic)
  bool cancel_ = false;             // (atomic)
};

}  // namespace ai
