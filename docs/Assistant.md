# Assistant

The Assistant (Start menu > Assistant) is a chat with a language model that runs on this computer. Nothing that is said leaves the machine:
the network is used to download models, and to read a web page when the user has allowed that. Everything is written for this system
(`src/Ai`, `src/Desktop/AssistantWindow`, `src/Desktop/ChatView`); llama.cpp, its description of the GGUF file format and the Strata
projects were read as references, and nothing was copied from them.

## Using it

- **Conversation** holds the conversations kept so far, the one that is open, and the line to say something in. Enter sends, Shift+Enter
  starts a new line, Esc stops the answer. What the model does with a tool is shown where it happens; *View > Thoughts and Tool Results*
  shows the details. The model is loaded with the first message and freed when the window closes (or with *Model > Free Memory*).
- **Models** is where models come from: one list with those on this computer, downloads that stopped, and well-known ones to get. Typing
  narrows it; a name that is in no list can be downloaded as well:

  | Typed | Meaning |
  | --- | --- |
  | `qwen3`, `qwen3:4b`, `user/model:tag` | the Ollama library |
  | `hf.co/user/repository:Q4_K_M`, or the address of a `.gguf` file there | Hugging Face |
  | `registry.example.com/space/model:tag` | another registry with the same protocol |

  Downloads are checked against their SHA-256, go on where they stopped (also after a restart), and wait for each other. *Import File...*
  copies a `.gguf` file of the user's own. The first model that arrives is chosen by itself.
- **Settings** has the user's own instructions, the length of conversations, how much memory a model may take, whether models that can
  should think first, *Use only the CPU*, and which tools the assistant may use.

## Tools

| Tool | Asks first |
| --- | --- |
| `get_time`, `calculate`, `get_system_information` | no |
| `list_folder`, `find_files`, `read_file` | not inside `/Desktop` |
| `write_file`, `create_folder` | always |
| `open_application` (an entry of the Start menu, except those that end in "...") | no |
| `read_web_page` (off until turned on in Settings) | always, with the whole address |

`ToolBox::check` decides, before anything is done and from the cleaned path. *Don't Allow* is what the keyboard meets first. What a file or a
page says is given to the model as a tool's answer, with the names of control tokens in it disarmed (`PromptWriter`), so text cannot pretend
to be the user or the system; it can still mislead a model, which is why everything that changes something asks.

Models write their calls in different ways; `AnswerReader` knows those of Qwen, Hermes, Granite, Phi, Mistral and Llama 3. A model whose
template has no place for tools is told of none.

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

## Formats

GGUF versions 2 and 3; the architectures `llama` (also Mistral, SmolLM), `qwen2`, `qwen3`, `qwen2moe`, `qwen3moe`, `granite`, `granitemoe`,
`olmoe`, `gemma3`, `phi3`; weights as F32, F16, BF16, Q8_0, Q6_K, Q5_K, Q5_0, Q5_1, Q4_K, Q4_0, Q4_1, Q3_K, Q2_K, IQ4_NL and IQ4_XS; byte-level
and sentence-piece vocabularies; chat templates in the Jinja language (`src/Ai/Template`).

## Files

`/AppStore/Assistant`: `settings.json`, `Chats/<number>.json` with `index.json`, and `Models/<model>/` with `model.json` and the model in parts of
at most 2 GiB (the primary volume is FAT32).

## Open gaps

- No neural or tensor unit computes yet: the drivers in the tree start an NPU and read it out, but running a network on one needs the
  maker's compiler and firmware. Such a machine uses its GPU. The neural unit's path is tested with a simulated one.
- The GPU is used through the 3D devices that have storage buffers and compute shaders. With a device that has none (the CPU renderer, for
  one) the model runs on the CPU.
- IQ1, IQ2 and IQ3 weights are refused by name. Contexts stretched with YaRN are limited to the length the model was trained with.
- Checked with real models: `llama` (SmolLM2), `qwen3` and `granitemoe`. The other architectures are written from their descriptions and checked only with
  small made-up models, and the GPU only with AMD's (on the host, and from the kernel through Venus).
- Pictures and sound cannot be given to a model.

## Tests

- `tests/run_host_tests.sh AiEngineTest AiAssistantTest AiModelStoreTest AiTemplateTest UiGuideTest`: arithmetic, files (cut short and with bits
  flipped), streaming against a whole model, the neural unit's path, downloads, templates, the service with real threads (also ThreadSanitizer), the window.
- `tests/ai_run.sh [--chat] <model.gguf> "..."`: a real model on the development machine's GPU or CPU.
- `tests/assistant_qemu.sh [model]`: the kernel fetches a model from the network, loads it and is asked questions. `MEMORY=<MB>`
  lets it take less of the device than it needs, so that it is streamed; `TARGET=run-std` has no GPU, so that it runs on the CPU.
