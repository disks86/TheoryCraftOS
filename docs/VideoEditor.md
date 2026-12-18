# Video Editor

Video Editor is the kernel-mode application for cutting videos, sounds, pictures and titles together on a timeline, in the manner of
Kdenlive: media go into a bin, clips of them are laid on video and audio tracks, trimmed, split, moved, faded and mixed with
transitions, and the result is played in the monitor and exported as an MP4 video (H.264 picture, AAC sound) or a WAV sound. It is in
the Start menu, opens `.tcvideo` projects from the file explorer, and keeps its projects wherever the user saves them (by default in
`/Desktop/Video`, where exported videos go too).

## Folders

| Path | What is there |
| --- | --- |
| `src/VideoEditor/Project.hpp` | The model: tracks, clips, media, effects, transitions, guides, settings; every change checked and undoable; the `.tcvideo` XML |
| `src/VideoEditor/Media.hpp` | What a media file holds (`probe_media`), and its pictures and sound read while the timeline is shown or exported (`MediaSource`, `SourcePool`) |
| `src/VideoEditor/Render.hpp` | `Renderer`: one frame of the project at any size (tracks laid over each other, effects, transitions, titles), and its sound mixed |
| `src/VideoEditor/Export.hpp` | `Exporter`: the project (or a part of it) as an MP4 or WAV file, a frame at a time |
| `src/Media/Mp4Writer.hpp` | `media::Mp4Writer`: an MP4 file of an H.264 track and an AAC track (`moov` at the end, no fragments) |
| `src/Media/ByteSink.hpp` | `media::IByteSink`, where written files go (a file, or memory in the tests) |
| `src/Gui/Controls/TimelineView.hpp` | The timeline control: ruler, track headers with mute/hide/lock switches, clips moved, trimmed and dropped, zone, guides, snapping, zoom |
| `src/Gui/Controls/VideoMonitor.hpp` | The monitor: the picture under the playhead, and the frames while playing |
| `src/Gui/Controls/ToolButton.hpp` | The tool bar's picture buttons (eight glyphs were added: Add Media, Play, Go to Start, Previous/Next Frame, Go to End, Split Clip, Export) |
| `src/Desktop/VideoEditor.hpp` | The application window: menus, tool bar, bin, properties, monitor, timeline, status bar, files, playback and export threads |
| `src/Desktop/VideoEditorDialogs.hpp` | The Export and Title dialogs |
| `tests/VideoEditorTest.cpp` | Host test of the model, the media, the renderer, the exporter and the MP4 writer (round trips, damaged projects, failed allocations) |
| `tests/GuiViewsTest.cpp` (`test_video_editor`) | Host test of the application |
| `tests/UiGuide/Editors.inc` (`ui_guide_video_editor`) | The application against the user interface guidelines |
| `tests/video_editor_qemu.sh` | The application in the real kernel under QEMU (`TCOS_VIDEO_EDITOR_SELFTEST`) |

The model, the renderer and the exporter do not depend on the GUI; the two controls depend only on the model.

## The project

Tracks are shown top to bottom; a new project has two video tracks over two audio tracks. Pictures of a video track are laid over
those of the video tracks below it; its clips' sound plays as well. Time is counted in frames of the project's frame rate (24, 25, 30,
50, 60, 23.976, 29.97 or 59.94 a second), and the frame size is one of HD, Full HD, 4K, upright (1080 x 1920) or square (Project menu).

A clip shows a piece of one media item from frame `in`, for `length` frames, at a speed of 10 to 1000 percent. Its effects are
opacity, brightness, contrast, saturation, size and place in the frame, fades in and out, and volume, and it may come in with a
transition (dissolve, or a wipe in one of four directions) over the clip before it or the tracks below. Media are video files, sound
files, still pictures, plain colours and titles (text drawn by the editor, with size, boldness, colour, alignment, place and an
optional dark box). Video files are read through the media player's `video::VideoPlayer`, so every format and decoder it has works
here; sounds through `media::open_audio_stream` (and the AVI file's own stream).

Every change is checked first (a clip must fit where it goes, its media must reach) and leaves the project as it was when it fails.
Everything can be undone: the project keeps snapshots of its XML, grouped where one command makes several changes (paste, detach
audio, ripple delete). Projects are saved as XML (`.tcvideo`) holding the paths of the media, not the media themselves; a project
file is at most 64 MB.

## The window

- **Bin** (left): the project's media, with their kind and length. Enter puts the selected item at the playhead; it can be dragged
  onto a track; F2 renames it; Delete removes it (and its clips) from the project.
- **Monitor** (middle): the frame under the playhead, at the project's aspect; while playing, the frames as they come.
- **Clip properties** (right): position, speed and the effects of the selected clip, its transition and whether its sound is muted.
- **Timeline** (bottom): click or drag in the ruler to move the playhead; drag clips to move them (also to another track), drag
  their edges to trim them; Alt+arrows move the selected clip a frame or a track; I and O set the zone, G a guide.
- **Status bar**: what happened and what to do next, the time under the playhead, and the progress of an export.

Everything works from the keyboard: Space plays and pauses, Left/Right step a frame (Shift: a second, Ctrl: to the previous or next
cut), Home/End go to the start or end, Page Up/Down to the guides, Ctrl+K splits, Delete and Shift+Delete delete (the latter closes the
gap), Ctrl+Z/Ctrl+Y undo and redo, Ctrl+X/C/V cut, copy and paste clips, Ctrl+I adds media, Ctrl+T a title, Ctrl+E exports,
Ctrl+=/Ctrl+-/Ctrl+0 zoom, Alt+Enter opens the clip's properties, and F6 goes around the bin, the timeline, the properties and the
tool bar.

Playing runs on a thread of its own, which never waits for the window: it renders each frame into a mailbox the monitor takes it
from when it is drawn, and queues the sound about 150 ms ahead in the mixer. An export runs on a thread of its own too; the window
can be used meanwhile (File > Stop Export ends it and deletes the unfinished file), and it cannot be closed until the export ends.

## Testing

- `tests/run_host_tests.sh VideoEditorTest` — the engine, with the sanitizers.
- `tests/run_host_tests.sh GuiViewsTest` and `UiGuideTest` — the application.
- `tests/video_editor_qemu.sh` — the real kernel under QEMU: a clip and a sound made there are put on the timeline, played (the player's
  thread and the mixer), exported as MP4 (the export's thread), and the video is read back; the project is saved and opened again.
  On 2026-12-17 (`run-std`, software H.264): playback kept up with the clock (frame 44 after 1.5 s at 30 frames a second, counted from
  the start of the request), and three seconds of a 1920 x 1080 project were exported in about 10 seconds (788 KB).

## Open gaps

- Kdenlive's own project files (MLT XML) are not read or written; projects are `.tcvideo` only.
- Export is MP4 (H.264 and AAC) and WAV only: no WebM, no AVI, no other codecs, and no hardware encoder is chosen on purpose (the
  system's video codecs decide).
- Sound of another sample rate is resampled linearly.
- One clip is selected at a time; there are no groups, no keyframed effects, no thumbnails or waveforms in the timeline clips, and no
  proxy clips for large media.
- Each change of a property box is an undo step of its own, and playback restarts from the playhead after an edit.
- Not tried on real hardware, only under QEMU and on the host.
