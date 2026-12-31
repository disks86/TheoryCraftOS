# Audio Editor

Audio Editor is the kernel-mode application for editing sounds in the manner of Audacity: a sound is opened (or silence
is inserted to start a new one), its waveform is shown, a range is selected and cut, copied, pasted, trimmed, duplicated,
amplified, normalized, faded, reversed, inverted, silenced or resampled, played through the sound mixer, and saved as an
Audio Editor project (`.tcaudio`) or exported as WAV, AIFF, AU, FLAC, AAC, MP3, Ogg Vorbis, Ogg Opus, WavPack, TTA, QOA,
CAF, ALAC (in M4A) or Ogg FLAC. It is in the Start menu, opens `.tcaudio` files from the file explorer (other sounds
open in Media Player), and also opens sounds with File > Open or by dropping them on its window.

## Folders

| Path | What is there |
| --- | --- |
| `src/AudioEditor/Document.hpp` | `Format`, `Clipboard`, `Document` and its `Status`: samples, selection, undo and redo, edits, effects, files |
| `src/Gui/Controls/WaveformView.hpp` | The waveform view: zoom levels, peak cache, selection drag, playhead and scroll bar |
| `src/Desktop/AudioEditorDialogs.hpp` | `ExportAudioDialog` (file, format, bitrate for AAC/MP3/Opus, selection only) and `AudioValueDialog` (one number) |
| `src/Desktop/AudioEditor.hpp` | The application window: menus, waveform, status bar, playback and files |
| `tests/AudioEditorTest.cpp` | Host test of the document, all sound formats, edits, effects, projects, exports and allocation failures |
| `tests/UiGuide/Editors.inc` | The UI guideline test of the window, menus, dialogs, keyboard use and closing |

The document does not depend on the GUI; the waveform view depends only on the document.

## Sounds and formats

A document holds 16-bit signed samples in one or two channels (mono or stereo), interleaved, at a sample rate from 4000
to 192000 Hz. `Document::load` accepts:

- Wave, AIFF and AU, with their usual sample sizes converted to 16 bits;
- FLAC (native and in Ogg), Ogg Vorbis, Ogg Opus, MP3, AAC (raw and ADTS), M4A/MP4, WebM and other containers the
  media decoders read;
- ALAC (in M4A/MP4 or CAF), CAF PCM and A-law/mu-law, WavPack (lossless), TTA and QOA;
- `.tcaudio` projects.

Decoding uses `media::decode_audio`, so every format the machine's media decoders know opens. Encoding uses
`media::encode_audio` and the dedicated container encoders, with encoders for WAV, AIFF, AU, FLAC, AAC, MP3, Ogg
Vorbis, Ogg Opus, WavPack, TTA, QOA, CAF, ALAC (in M4A) and Ogg FLAC. The MP3 encoder takes 8000-48000 Hz; the Opus
encoder writes 48 kHz (other rates are resampled). The Export dialog offers the fourteen formats it can write. A document
is at most 512 MB of file and 100000000 frames.

The additional formats are openly specified: ALAC, WavPack, FLAC, Ogg Vorbis, Ogg Opus, QOA, TTA and CAF; MP3's patents have
expired. Formats with proprietary or active patent licensing (for example WMA, AC-3, DTS and AMR) are not included.
AAC support is kept from the earlier editor work; AAC patent licensing is separate from the open formats above.

A `.tcaudio` project is lossless: the 8-byte magic `TCAUDIO1`, the sample rate and channel count (little-endian 32-bit),
the frame count (little-endian 64-bit), then the interleaved 16-bit samples. A file with the wrong magic or size, a
sample rate out of range, a channel count other than 1 or 2, or a frame count that does not match the bytes is refused
and the document stays as it was.

## Editing and undo

The selection is a range of frames or none. Copy copies the selection to the clipboard, cut copies and deletes it, paste
replaces the selection (or inserts at the playhead when there is none) with the clipboard, resampling it when its rate or
channel count differs from the document's, delete removes the selection, duplicate inserts a copy of the selection after
it, trim keeps only the selection, and Insert Silence adds silence at the selection or playhead. Amplify scales the
selection (or the whole sound) by a percentage (0 to 1000), Normalize scales the peak to a percentage of full scale (1 to
100), Fade In and Fade Out ramp the selection (or whole sound) linearly, Reverse flips it in time, Invert flips its sign,
Silence zeroes it, and Change Sample Rate resamples linearly to a new rate (4000 to 192000 Hz).

Every change first records a snapshot of the whole sound and selection (at most 32; the oldest is dropped beyond that).
Undo and redo restore a snapshot, and a failed allocation leaves the sound as it was.

## The view and playback

`WaveformView` shows the peak of each channel in a plot with a horizontal scroll bar. The zoom levels range from one
sample per pixel to 4096 frames per pixel with 4x steps; peaks are cached per 256-frame bin. Clicking places the
playhead and clears the selection; dragging selects a range; left and right step the playhead (Ctrl: one second, Shift:
selects a range), Page Up and Page Down move by a screen, Home and End go to the start and end, and the wheel scrolls.

Play / Pause plays from the playhead through `audio::AudioPlayer` over the document's samples in a `MemoryPcmSource`;
the waveform view requests a frame every 33 ms and fires a tick, and the window moves the playhead from the player's
position and stops when the sound ends. Any edit, file change or close stops playback first.

## The application

The window has the menu bar (File: New, Open, Save, Save As, Export, Exit; Edit: Undo, Redo, Cut, Copy, Paste, Delete,
Select All, Select None, Duplicate, Trim to Selection, Insert Silence; View: Zoom In, Zoom Out, Fit to Window, Go to
Start, Go to End; Effect: Amplify, Normalize, Fade In, Fade Out, Reverse, Invert, Silence, Change Sample Rate; Transport:
Play / Pause, Stop; Help: About Audio Editor), the waveform in the middle, and a status bar with the format and selection
at the right, the playhead and length time in the middle, and the last command at the left. A menu item that cannot work
right now is disabled, Play shows a check mark while playing, and the title is "Name - Audio Editor".

Shortcuts: Ctrl+N, Ctrl+O, Ctrl+S, Ctrl+Shift+S, Ctrl+E, Ctrl+Z, Ctrl+Y, Ctrl+X, Ctrl+C, Ctrl+V, Del, Ctrl+A, Ctrl+D,
Ctrl+=, Ctrl+-, Ctrl+0, Home, End, Space and Esc. Save writes the `.tcaudio` project (an unknown extension gets
`.tcaudio`; `.wav`, `.aiff`, `.au`, `.flac`, `.aac`, `.mp3`, `.ogg`, `.opus`, `.wv`, `.tta`, `.qoa`, `.caf`, `.m4a`, `.oga` and
`.spx` write that format). A modified sound asks Save, Don't Save or Cancel before New, Open or Exit, using the document
frame's prompt. Export opens a dialog with the file name, the format, the bitrate when AAC, MP3 or Opus is chosen, and
whether to export the selection only; the default file name follows the chosen format's extension.
