# Assistant

The Assistant (Start menu > Assistant) is a chat with a language model that runs on this computer. Nothing that is said leaves the machine:
the network is used to download models, and to read a web page or to use ComfyUI when the user has allowed that. Everything is written for this system
(`src/Ai`, `src/Desktop/AssistantWindow`, `src/Desktop/ChatView`); llama.cpp, its description of the GGUF file format and the Strata
projects were read as references, and nothing was copied from them.

## Using it

- **Conversation** holds the conversations kept so far, the one that is open, and the line to say something in. Enter sends, Shift+Enter
  starts a new line, Esc stops the answer. What the model does with a tool is shown where it happens; *View > Thoughts and Tool Results*
  shows the details. The model is loaded with the first message and freed when the window closes (or with *Model > Free Memory*).
  With a model that sees or hears, *Attach...* (Ctrl+O), a file dropped on the conversation, or a picture pasted (Ctrl+V) goes along with what is
  said next. The files are copied, so a conversation keeps them when the original is moved, and they are deleted with it.
- **Models** is where models come from: one list with those on this computer, downloads that stopped, and well-known ones to get. Typing
  narrows it; a name that is in no list can be downloaded as well:

  | Typed | Meaning |
  | --- | --- |
  | `qwen3`, `qwen3:4b`, `user/model:tag` | the Ollama library |
  | `hf.co/user/repository:Q4_K_M`, or the address of a `.gguf` file there | Hugging Face |
  | `registry.example.com/space/model:tag` | another registry with the same protocol |

  Downloads are checked against their SHA-256, go on where they stopped (also after a restart), and wait for each other. *Import File...*
  copies a `.gguf` file of the user's own. The part of a model that sees or hears (a second file, `mmproj...`) is fetched or copied with it; if it cannot
  be used, the model is there all the same and the page says why it does not see. The first model that arrives is chosen by itself.
- **ComfyUI** browses, edits and runs ComfyUI workflows without the chat: the workflow files in `/Desktop/Documents/ComfyUI` (a file that cannot be
  read is listed with the reason) and the templates of the ComfyUI repository, narrowed as you type in the search box. *Edit...* (Ctrl+E) opens a
  workflow file here in a dialog that shows its node diagram the way ComfyUI does: colored group panels, node boxes with their values and the wires
  between them. Choose a node in the diagram (or with the arrow keys) to list its values (steps, cfg, prompts, model files and the like), change one
  and select *Save* to write the file; *All Values* shows every value, including those of subgraph nodes. A value is also changed right in the
  diagram: click its field in a node, type the new value and press Enter (Escape puts the old value back; Enter on a selected node edits its first
  value). Drag the diagram, use the wheel or the scroll bars to look around. *Run* (Ctrl+R) runs the chosen workflow on the ComfyUI server and shows each step and the result, with the saved
  files named; *Download* fetches a template into that folder and asks before it replaces a file of the same name; *Stop* (Esc) stops a run or
  download; *Refresh* (F5) reads the workflows and the templates again. The list has a context menu and the menu bar has a *ComfyUI* menu with the same
  commands. The templates are read when the page is first opened. This page needs neither a model nor the ComfyUI tools to be turned on (those stay for
  the chat and off until turned on in Settings).
- **Settings** has the user's own instructions, the length of conversations, how much memory a model may take, whether models that can
  should think first, *Use only the CPU*, and which tools the assistant may use (including ComfyUI workflows, off until turned on).

## Tools

| Tool | Asks first |
| --- | --- |
| `get_time`, `calculate`, `get_system_information` | no |
| `list_folder`, `find_files`, `read_file` | not inside `/Desktop` |
| `write_file`, `create_folder` | always |
| `list_applications` (the entries of the Start menu, except those that end in "..."), `list_open_applications`, `open_application` | no |
| `list_controls` (what a window shows; with a control: all its properties and items) | once per window and answer |
| `click_control`, `type_text`, `press_keys`, `close_application` | Text Editor, Word Processor, Spreadsheet, Presenter, Paint, Calculator, Calendar, To-Do, Media Player: once per window and answer, together with looking. All other windows, and every dialog: always, with the exact click, text or keys |
| `read_web_page` (off until turned on in Settings) | always, with the whole address |
| `list_comfyui_workflows` (ComfyUI tools, off until turned on in Settings) | no (it only reads the public list of the ComfyUI template repository) |
| `open_comfyui_workflow` | not inside `/Desktop` |
| `download_comfyui_workflow` | always, with the workflow name |
| `download_comfyui_model` | always, with the folder, file name and exact address |
| `run_comfyui_workflow` | always, with the ComfyUI server address and the workflow file |

`ToolBox::check` decides, before anything is done and from the cleaned path. *Don't Allow* is what the keyboard meets first. What a file or a
page says is given to the model as a tool's answer, with the names of control tokens in it disarmed (`PromptWriter`), so text cannot pretend
to be the user or the system; it can still mislead a model, which is why everything that changes something asks.

### Using applications

`ToolHost::applications` is an `IApplications` (`src/Ai/Applications.hpp`); the desktop's is `AssistantApplications`
(`src/Desktop/AssistantApplications.cpp`). It sees windows and controls the way a screen reader would: every control tells what it is, what it
says and holds, its state and the things inside it (rows, menu items, tabs, cells, links) through `gui::Control::describe()`
(`src/Gui/ControlDescription.hpp`). **A new control must override `describe()`**; `UiGuideTest` opens every application and fails for one that does not.
Windows and controls have numbers (`Control::serial()`) that are never used again for another one; names work too where only one thing has that name.

- Clicks and keys go through `Window::mouse_button()` and `Window::key()` like the user's, so what is disabled, covered or behind a dialog cannot
  be used. What is scrolled away is scrolled to first, and a menu or list is opened for an item in it. A key is only sent while the window it is
  meant for is in front and has the keyboard, and no click while the user holds a mouse button.
- The assistant's own window and its questions are out of bounds whatever the user said, or it could give itself leave. So are the keys of the
  desktop (Alt+Tab, Alt+F4, Ctrl+Esc, ...). What a password box holds is never told.
- The answer of a click or key tells what it changed: the control itself, a menu or dialog that opened, and in the applications where the leave
  covers looking, up to four other controls that show something else now (a calculator's display, a status line).
- What the user allowed is the question they read: if the call would mean something else by then, they are asked again. Leave for a window
  ends with the answer.
- When another window was brought to the front, or a dialog is open, the question appears as a dialog of its own (`AssistantQuestion`).
- The windows of Windows and Linux programs are listed and can be closed, but not used: only the program knows what is in them.
- Typing is limited to what the keyboard has keys for (US layout); other characters are refused, and typographic quotes and dashes are typed as the plain ones.

### ComfyUI workflows

`src/Ai/ComfyUI` (work shared by the tools and the assistant's ComfyUI page: `src/Ai/ComfyUIService.hpp`, `src/Ai/ComfyUIService.cpp`) lets the assistant
and the user work with a local ComfyUI installation: it reads the workflows ComfyUI saves
(its UI format with `nodes` and `links`, and the API prompt format `{id: {class_type, inputs}}`), converts a UI workflow into an API prompt with the
ComfyUI server's `/object_info` (widgets, `control_after_generate`, linked inputs, dynamic combo and autogrow `COMFY_*_V3` inputs, named widget values,
socketless inputs, reroutes, primitive nodes, Get/Set nodes, muted and bypassed nodes, and subgraphs with promoted widgets), queues it on the server, waits for it
and saves the results.

- **Workflows from the ComfyUI repository**: `list_comfyui_workflows` searches `templates/index.json` of `Comfy-Org/workflow_templates` (the repository
  ComfyUI's own template browser uses); `download_comfyui_workflow` fetches `templates/<name>.json` into `/Desktop/Documents/ComfyUI/`. `open_comfyui_workflow`
  shows a workflow's prompts, node types and the model files it names.
- **Models**: `download_comfyui_model` streams a model file into `/Linux/opt/ComfyUI/models/<directory>/<name>` as ComfyUI's model folders are laid out,
  checks the SHA-256 when the workflow gives one, and writes to a `.part` file that is renamed only when whole. The workflow's loader nodes name the models;
  template model lists carry the address and hash. Old-style loaders that name a model without an address can be downloaded by name with a URL the model supplies.
- **Running**: `run_comfyui_workflow` talks to a ComfyUI server at `http://127.0.0.1:8188` by default (`ToolHost::comfyui_server`, `ToolHost::comfyui_folder`):
  `GET /object_info`, `POST /upload/image` for pictures, videos and sounds that `LoadImage`, `LoadImageMask`, `LoadVideo`, `VHS_LoadVideo` and `LoadAudio`
  nodes name when the files are on this computer (in ComfyUI's input folder or in `/Desktop`, by full path or by a name in `/Desktop/Pictures`, `/Desktop/Video`
  or `/Desktop/Audio`), `POST /prompt`, `GET /history/<id>` while it runs (up to an hour, watching `cancel`), and `GET /view` for each output. Before anything
  is uploaded or queued, the workflow is checked against `/object_info`: if the server does not have a node type the workflow uses, or a model file its loader
  inputs name in a combo list (`checkpoints/...`, `loras/...`), or a picture, video or sound that `LoadImage`, `LoadImageMask`, `LoadVideo`, `VHS_LoadVideo` or
  `LoadAudio` names is neither on this computer (ComfyUI's input folder or `/Desktop`) nor in the server's list for that input, the tool stops and names every
  missing node type, model file and input file. Files found on this computer are uploaded only after this check passes. When the user
  cancels, it stops the job on the server: `POST /queue` with `{"delete": [<id>]}` removes it when it is waiting, and `POST /interrupt` with
  `{"prompt_id": <id>}` stops it when it is running, so it does not keep the GPU busy. Input files
  outside `/Desktop` and ComfyUI's input folder are refused. Every file list in an output entry is saved (for example `images`, `a_images`, `b_images`,
  `audio`, `video`); previews of inputs (`input_images`) are skipped. Pictures and GIFs go to `/Desktop/Pictures`, sounds to `/Desktop/Audio`, videos to
  `/Desktop/Video`; an existing file is not overwritten, a number is added to the name. There is no diffusion engine in this system: the workflow runs on a
  ComfyUI server the user has running.
- **Limits**: the index may be 32 MiB, workflow files and `/object_info` 64 MiB, a model's address is checked to be `http://` or `https://`, model names may not
  leave their folder, and the assistant's own files are refused. Prompt data is checked with a timeout of an hour while waiting, and every tool's answer is cut
  to the model's result limit.
- **Live template check** (opt-in, not in `run_host_tests.sh`): `tests/comfy_templates_live.sh [--server URL] [--templates URL]` fetches `/object_info` from
  a running ComfyUI server and the current template index from `Comfy-Org/workflow_templates`, downloads every template and converts each one the server's
  node types support. It fails on a template that does not parse or convert, and lists the node types that caused templates to be skipped. Needs `curl` and
  a C++ compiler.

Models write their calls in different ways; `AnswerReader` knows those of Qwen, Hermes, Granite, Phi, Mistral and Llama 3. A model whose
template has no place for tools is told of none, and neither is Llama 3.2 1B (and what is made from it, such as Ultravox): once it knows of tools it calls
them whatever it is asked, and never answers.

## What it runs on

`ComputeDevice` takes the first of these the machine has and that works, and goes on to the next when one fails:

1. a **tensor unit** (`ComputeHardware::tensor_unit`, an `ITensorDevice` that its driver brings),
2. a **neural unit** (`INeuralProcessingUnit` with `computes_in_hardware()`; matrices in 8 bits, the rest on the CPU),
3. the **GPU** (`GpuTensorDevice`: compute shaders on `IGraphicsDevice`, any accelerated device with storage buffers),
4. the **CPU** (`CpuTensorDevice`: all cores, AVX2 where there is).

## Models larger than the memory

`WeightStore` cuts a model into its layers, its output and, for a mixture of experts, its experts:

- What fits on the device stays there. As many layers as possible are kept for good; the others take turns in two slots, and while the
  device computes with one, a thread brings the next. (A cache that dropped the oldest would always just have dropped the one needed next.)
- Experts are used very unevenly, so the memory left is a cache of the ones used most. The counts age, and are kept with the model
  (`usage.bin`), so the next session starts with the right ones.
- Copies of what does not fit are kept in RAM where the device has memory of its own; the rest is read from the file each time.
- The conversation's attention cache stays from answer to answer, so only what is new is read. If the memory is too short for the chosen
  conversation length, the length is halved until it fits.

How much of the model is in the device's memory is on the Settings page.

## Pictures and sound

`MediaInput` makes a file into what an encoder takes, and `MediaEncoder` makes that into vectors that the language model reads in place of words
(`Engine::read_values`), on the same device as the model:

| Kind (`clip.projector_type`) | Models | What it gets |
| --- | --- | --- |
| `idefics3` | SmolVLM, Idefics 3 | the picture in up to 4 x 4 squares, then as a whole |
| `gemma3` | Gemma 3 from 4B | the picture as one square, whose parts see each other in the language model too |
| `ultravox` | Ultravox | the loudness of 80 or 128 bands of pitch, 100 times a second, in pieces of 30 s; at most 30 minutes |

Pictures: PNG, JPEG, WebP, GIF (its first frame), BMP, TIFF, QOI, TGA, PNM. Sound: WAV, MP3, Ogg Vorbis, Opus, FLAC, Ogg FLAC, AAC, ALAC/M4A, AIFF, AU, WavPack, TTA, QOA, CAF, Ogg Speex. The encoder's layers
take turns on the device like the model's if they do not all fit. Its results are kept while the model is loaded, so that going on with a conversation
does not need them computed again. A model that does not see or hear is told the attachment's name and that it cannot perceive it.

## Formats

GGUF versions 2 and 3; the architectures `llama` (also Mistral, SmolLM), `qwen2`, `qwen3`, `qwen2moe`, `qwen3moe`, `granite`, `granitemoe`,
`olmoe`, `gemma3`, `phi3`; weights as F32, F16, BF16, Q8_0, Q6_K, Q5_K, Q5_0, Q5_1, Q4_K, Q4_0, Q4_1, Q3_K, Q2_K, IQ4_NL, IQ4_XS, IQ3_XXS, IQ3_S, IQ2_XXS,
IQ2_XS, IQ2_S, IQ1_S and IQ1_M; contexts stretched by a factor, with YaRN, or with Phi 3's and Llama 3's factors; byte-level
and sentence-piece vocabularies; chat templates in the Jinja language (`src/Ai/Template`).

## Files

`/AppStore/Assistant`: `settings.json`, `Chats/<number>.json` with `index.json`, `Attachments/<number>.<extension>`, and `Models/<model>/` with `model.json` and the
model in parts (`model.000`, ..., and `media.000`, ... for what sees or hears) of at most 2 GiB (the primary volume is FAT32).

ComfyUI tools: downloaded workflows in `/Desktop/Documents/ComfyUI`, output files in `/Desktop/Pictures`, `/Desktop/Audio` and `/Desktop/Video`, and ComfyUI's
models under `/Linux/opt/ComfyUI/models/<directory>/` (`filesystem::layout::kComfyUIWorkflows`, `kComfyUIModels`, `kComfyUIInput`, `kComfyUIOutput`).

## Open gaps

- The neural unit: AMD's XDNA 2 (Ryzen AI 300 and Max, [AmdNpu.md](AmdNpu.md)) and Intel's of Meteor, Arrow and Lunar Lake ([IntelNpu.md](IntelNpu.md)) have
  drivers and compilers, which have run only on simulated NPUs so far: a test multiplication at the start decides whether they are used. AMD's first NPU and Intel's from
  Panther Lake on are started and read out, but there is no compiler for them. There is no driver for a tensor unit. Such machines use their GPU.
- The GPU is used through the 3D devices that have storage buffers and compute shaders. With a device that has none (the CPU renderer, for
  one) the model runs on the CPU.
- Checked with real models: `llama` (SmolLM2, Llama 3.2), `qwen3`, `granitemoe` and `gemma3`, and all three kinds of encoder. The other architectures are
  written from their descriptions and checked only with small made-up models, and the GPU only with AMD's (on the host, and from the kernel through Venus).
- IQ1 and the smallest IQ2 weights cost a small model its sense. Llama 3.2 1B's loss on a text is 2.39 with Q8_0, 2.49 with IQ3_S, 2.91 with IQ2_S, 3.71 with
  IQ2_XXS, 4.84 with IQ1_M and 6.58 with IQ1_S. They are meant for very large models, with which they were not tried here.
- Other encoders are refused in plain words: those of LLaVA, Qwen2-VL and Qwen2.5-VL (whose language model needs positions in three directions), Voxtral,
  Pixtral and others. Files that hold the encoder and the language model in one (some of Ollama's own) are used for text only.
- Ultravox was checked with speech of up to 11 seconds.
- The conversation shows an attachment's name, not the picture.
- ComfyUI workflows and tools are tested against a pretended server in the host tests, and were also tried against a real local ComfyUI 0.50.0 (CPU) server:
  `/object_info` (1174 nodes), template download, HTTPS model download into its models folder, a simple image workflow, the multi-subgraph `basic_image_color_adjustment`
  template (GLSL shader nodes), `ImageCompare` output names, and server validation and execution errors. Of the 822 repository templates whose nodes the base
  server has now, all 822 convert. `Load3D` and `Preview3DAdvanced` viewport widgets (including `Load3D`'s front-end button values and old saves with no widget
  values) keep their empty viewport slot, and a required input missing on a node that no output node leads to stays out of the prompt, as the front-end writes
  it (the stray unconnected `ImageStitch` node). ComfyUI only validates and runs nodes that lead to an output node. A promoted subgraph widget with no value on
  its host instance takes the value of its interior source widget, which then feeds every target input of that promoted input, plain sockets included. A
  subgraph output whose inner link is missing is dropped, so the outer input stays out of the prompt (`image_ernie_image`, `image_ernie_image_turbo` and
  `video_ltx2_i2v_lora`). The front-end normally fills the 3D viewport state from its live viewer when it queues a workflow; a converted workflow therefore
  has an empty viewport state, and `Load3D` needs that live capture to render its scene images. Templates with custom nodes that are not installed are not
  counted.

## Tests

- `tests/run_host_tests.sh AiEngineTest AiMediaTest AiAssistantTest AiModelStoreTest AiTemplateTest ComfyUITest UiGuideTest`: arithmetic, files (cut short and with bits
  flipped), streaming against a whole model, the neural unit's path, the encoders against the same calculation written down plainly, downloads, templates, ComfyUI
  workflows (reading, conversion including dynamic combos, autogrow, socketless and bypassed links, promoted subgraph values and dangling outputs, 3D
  viewport widgets, unconnected nodes, template
  repository, tools with a pretended server and different output key names, damaged files), the service with real threads (also ThreadSanitizer), the window.
- `tests/ai_run.sh [--chat] <model.gguf> "..."`: a real model on the development machine's GPU or CPU; `--chat <model.gguf> --media <mmproj.gguf> --file <picture or
  recording> "..."` gives it something to see or hear. `--measure-iq` works out the tables of the IQ weight types (`src/Ai/IqTables.inc`) from a model
  in two forms.
- `tests/assistant_qemu.sh [model]`: the assistant's tools open the calculator and the text editor, work them and close them; then the kernel fetches a model from the network, loads it and asks it questions, and shows a picture to one that sees. `MEMORY=<MB>`
  lets it take less of the device than it needs, so that it is streamed; `TARGET=run-std` has no GPU, so that it runs on the CPU.
