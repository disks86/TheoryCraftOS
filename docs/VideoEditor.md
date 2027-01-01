# Video Editor

Video Editor is the kernel-mode application for cutting videos, sounds, pictures and titles together on a timeline, in the manner of
Kdenlive: media go into a bin, clips of them are laid on video and audio tracks, trimmed, split, moved, faded and mixed with
transitions, and the result is played in the monitor and exported as an MP4 video (H.264 picture, AAC sound) or a WAV sound. It is in
the Start menu, opens `.tcvideo` projects and Kdenlive's `.kdenlive` projects (and MLT's `.mlt` documents) from the file explorer, saves in
either format, and keeps its projects wherever the user saves them (by default in `/Desktop/Video`, where exported videos go too).

## Folders

| Path | What is there |
| --- | --- |
| `src/VideoEditor/Project.hpp` | The model: tracks, clips, media, effects, transitions, guides, settings; every change checked and undoable; the `.tcvideo` XML |
| `src/VideoEditor/Media.hpp` | What a media file holds (`probe_media`), and its pictures and sound read while the timeline is shown or exported (`MediaSource`, `SourcePool`) |
| `src/VideoEditor/Render.hpp` | `Renderer`: one frame of the project at any size (tracks laid over each other, effects, transitions, titles), and its sound mixed |
| `src/VideoEditor/Export.hpp` | `Exporter`: the project (or a part of it) as an MP4 or WAV file, a frame at a time |
| `src/VideoEditor/Kdenlive.hpp` | Kdenlive projects: `kdenlive::read` (a `.kdenlive` or `.mlt` document into a project) and `kdenlive::write`, with a `Report` of what is not carried over |
| `src/Media/Mp4Writer.hpp` | `media::Mp4Writer`: an MP4 file of an H.264 track and an AAC track (`moov` at the end, no fragments) |
| `src/Media/VideoContainer.hpp` | `VideoContainerFile`: the readers of Ogg Theora, MPEG TS/PS, FLV, IVF and raw MPEG video |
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
here: AVI, MP4/MOV/3GP, WebM/Matroska, Ogg Theora, MPEG transport streams (`.ts`, `.m2ts`, `.mts`) and program streams (`.mpg`,
`.mpeg`, `.vob`), FLV (H.264/HEVC/VP9/AV1), IVF (VP8/VP9/AV1), raw MPEG/H.264 video (`.m2v`, `.m1v`, `.mpv`, `.h264`, `.264`),
Y4M and animated GIF/APNG/WebP files. The video codecs are Theora, H.264, H.265, MPEG-1/2, MPEG-4 Part 2, H.263, VC-1, VP8, VP9,
AV1, Motion JPEG and raw pictures. Sounds through `media::open_audio_stream` (and the AVI file's own stream).

Every change is checked first (a clip must fit where it goes, its media must reach) and leaves the project as it was when it fails.
Everything can be undone: the project keeps snapshots of its XML, grouped where one command makes several changes (paste, detach
audio, ripple delete). Projects are saved as XML (`.tcvideo`) holding the paths of the media, not the media themselves; a project
file is at most 64 MB.

## Kdenlive projects

File > Open reads Kdenlive projects (`.kdenlive`) and plain MLT documents (`.mlt`); File > Save As writes one when its name ends in
`.kdenlive` or `.mlt` (pick "Kdenlive Projects" in the dialog, or type the extension), and File > Save then keeps writing that format.
What does not carry over is never dropped in silence: `kdenlive::Report` lists it, one line each with how often it happened, and the
editor shows the list in a notice after opening (and after saving, when the list changed). A document that is no MLT project, or holds
no track the editor can use, is refused and the open project stays as it was; a Kdenlive project is read into a project of its own
first, then taken over whole.

**Reading.** The document is an MLT XML tree: producers and chains (the media), playlists (a track's two layers), a tractor per track,
the sequence's tractor that stacks them over the black track, and in Kdenlive 23.04 and later the project's tractor around the sequence.
The reader takes the sequence the bin names as active (`kdenlive:docproperties.activetimeline` and the tractor's `kdenlive:uuid`), or
otherwise the last tractor, entered through tractors that hold only one tractor, so that a Kdenlive 20.08 to 22.12 file (tracks straight
in the last tractor) and a hand-made MLT file both work. Then:

| Kdenlive / MLT | Video Editor |
| --- | --- |
| `<profile>` width, height, `frame_rate_num`/`den` | the project's size (made even, 16 to 8192) and frame rate (1 to 240; else 30, said) |
| bin entries of `main_bin`, and any other producer a track uses | media items, in the bin's order; `kdenlive:clipname` is the name |
| `avformat`, `avformat-novalidate`, `loader` (`video_index`, `audio_index` -1 = none, `length`, `meta.media.width`/`height`) | video or sound files; with the media services the file is probed for its real length and size |
| `qimage`, `pixbuf` | pictures (slideshows of a folder or numbered files: left out, said) |
| `color` / `colour` (`0xRRGGBBAA`, `#RRGGBB`, `#AARRGGBB`) | colours |
| `kdenlivetitle` (`xmldata`) | titles: the first text item's text, `font-pixel-size` (in the title's height, scaled to 1080), `font-weight` (bold from 600 in Qt 6 units, 63 to 99 in Qt 5 units), `font-color`, `alignment`, the third of the frame it stands in, and a rectangle item's `brushcolor` as the box (other items, outline, shadow, italics, typewriter: said) |
| `timewarp` producers (`warp_speed`, `warp_resource`, or a `speed:path` resource) | the clip's speed (10 to 1000 %; reversed clips play forwards, said); `in` is scaled from the warped frames |
| a track tractor with `hide="video"` playlists or `kdenlive:audio_track` = 1 | an audio track, else a video track; `kdenlive:track_name`, `kdenlive:locked_track` |
| the sequence's `<track hide="both">` | a muted audio track, a hidden video track |
| entries (`in`/`out` inclusive) and blanks; times as frames, clock times (`hh:mm:ss.sss`, counted the way MLT does: floor(fps x h x 3600) + floor(fps x m x 60) + round(fps x s)) or SMPTE time codes (`;`: drop-frame) | clips where they stand |
| two clips of a track's two playlists that overlap, with a `luma` (video) or `mix` (sound) transition over them | the later clip's transition over the overlap; the earlier clip is cut where the later starts (its media goes on under the transition in the editor, as it does in Kdenlive) |
| luma `resource` empty / `linear_x.pgm` or `luma01.pgm` / `linear_y.pgm` or `luma02.pgm`, `reverse` | dissolve / wipe from the left (`reverse`: right) / from the top (`reverse`: bottom); other luma files become dissolves, said |
| `qtblend` (or `affine`) `rect` "x y w h opacity" (pixels or %) | size (the smaller of the width and height shares), offset of its middle, opacity; a value that moves (two keyframes or more): the first, said (one keyframe, as Kdenlive saves a still transform, is no animation); rotation and blend modes: said |
| `avfilter.eq` `av.brightness`, `av.contrast`, `av.saturation` | the settings that give the same picture (see writing, below): contrast c from the factor f = 256/255 x `av.contrast`: (100 - 100/f)/0.9 for f >= 1, 100f - 100 below; then brightness and saturation for that contrast (gamma: said) |
| `brightness` (Kdenlive's Brightness, a factor) | brightness (factor - 1) x 50: a middle grey matches, said |
| `fade_from_black` / `fade_to_black` / `fadein` / `fadeout` | fade in / out over the filter's length (a fade through black, Kdenlive's "Fade from Black" switch, becomes a fade to the tracks below, said: the same on the lowest track) |
| `volume` `level` (dB; -100 or less is silence) or `gain` | volume (to 400 %) |
| a video track's clips | muted when their media has sound: Kdenlive keeps a clip's sound on an audio track, which is read as a clip of its own |
| `set.test_audio` on an audio track's producer (a disabled clip) | a muted clip |
| guides (`kdenlive:sequenceproperties.guides`, or the bin's `kdenlive:docproperties.guides`: JSON `[{"comment", "pos", "type"}]`) | guides |

Said and left out: other effects and compositions, effects on whole tracks or the timeline, more than one sequence (only the open one is
read), sequences used as clips, time remapping, QML and other generators, clip groups, tracks beyond 32. A file named where it was on
another machine is looked for next to the project (by its name) and taken from there when it is found, which is said too. Relative paths
go from the project's folder (MLT's `root` names a folder on the machine that wrote the file).

**Writing.** The editor writes a document of version 1.1, the layout of Kdenlive 23.04 and later: the profile, a producer per bin item
(`<chain>` for files, as Kdenlive does) with `kdenlive:id`, `kdenlive:clip_type` and `kdenlive:clipname`, a timeline producer per item,
kind of track and speed (a video track's with `set.test_audio`, an audio track's with `set.test_image`, a muted sound clip's with both
off; `timewarp` producers for speeds other than 100 %), the black track, a tractor of two playlists per track (with the volume, panner
and level filters Kdenlive puts on each audio track), the sequence tractor (`kdenlive:uuid`, `kdenlive:producer_type` 17, its
properties and guides, and Kdenlive's own `mix` and `qtblend` compositing of each track), `main_bin` with the document's properties,
and the project's tractor around the sequence. Media paths inside the project's folder are written relative to it. The same project is
always written the same way (the uuid is made from it).

The mapping is the reading table the other way round, with these choices:

- A clip that comes in over the clip before it on its track becomes a Kdenlive mix: the clip before is lengthened by the transition's
  length (as far as its media reaches; a shorter mix is said), and the two go in the track's two playlists. A run of mixes alternates
  between the playlists, and Kdenlive reverses a mix whose incoming clip is in the first one, which mirrors a linear wipe; so each run
  starts in the playlist that lets most of its wipes run the right way, and wipes that still come out mirrored are said.
- A mix's transition runs from the incoming clip's start to the outgoing clip's end, one past its last frame, as Kdenlive writes and
  rewrites it on loading: MLT then shows o / (n + 1) of the new clip on frame o of an n-frame mix, and the editor's renderer counts
  transitions the same way. Sound goes the same way: MLT's mix ramps the gain within each frame from the frame before's share to this
  frame's, so the new sound is silent through the first frame and still coming in through the frame after the mix (the old clip has
  ended there); the editor mixes its sound so, sample for sample.
- A transition over the tracks below (no clip right before it) becomes a fade in to transparency (`fade_from_black` with the alpha
  keyframed, to (n - 1) / (n + 1) on its last frame as a mix goes), which is what a dissolve over the tracks below is; a wipe there shows
  as a dissolve in Kdenlive, said. The filter carries a `tcos:transition` property that Kdenlive ignores, so the editor reads it back as
  the transition it was.
- The sound of clips on video tracks is written on audio tracks of their own ("V1 sound"), between the audio and video tracks, with the
  clip's volume and fades and crossfades for its mixes, as Kdenlive keeps it; the video track's copy has its sound off. Reading it back
  gives those audio tracks and muted video clips (the same sound, but an extra track).
- Transform: `qtblend` with the frame scaled about its middle and moved, in fractions of pixels.
- Brightness, contrast and saturation: Kdenlive's Video Equalizer (`avfilter.eq`, ffmpeg's eq), with the settings that give the
  editor's picture. eq works on the studio-range brightness Y (16 to 235): Y' = 256 (`av.contrast` (Y/255 - 1/2) + 1/2 +
  `av.brightness`), and multiplies the colour (U, V) by `av.saturation`. The editor stretches R, G and B about 128 by its contrast factor
  f, adds its brightness B (0 to 255 for 0 to 100 %) and then pulls the colours to grey by its saturation s, which is Y' = f (Y - 128)
  + 128 + B with the colour times f s. So the writer uses `av.contrast` = 255 f / 256, `av.brightness` = (219/255 (128 (1 - f) + B)
  + 111.5 f - 112) / 256 and `av.saturation` = f s. Where that is beyond eq (saturation over 3, brightness beyond 1), it is held at the
  limit, said.
- Volume: a `volume` filter in dB; fades: `fade_from_black`/`fade_to_black` with the alpha keyframed and the level at 1 (Kdenlive's
  default, a fade to the tracks below, the editor's fade), `fadein`/`fadeout` on sound, ending where the clip is cut (not where it runs
  on under the next clip's mix). As in Kdenlive, frame o of an n-frame fade shows o / (n - 1) of the clip: none on its first frame, all
  of it on its last (the other way round for a fade out); the editor's renderer counts fades the same way. A sound fade's gain is
  ramped within each frame from the frame before's level, as MLT's `volume` filter does: silent through the first frame of a fade in.
- Speed: a `timewarp` producer; MLT shows media at o x speed on frame o of the clip (the start of the frame), and so does the editor.
- Colour space: the profile's `colorspace` is 601 below 720 lines and 709 from there up. MLT converts every frame to the profile's colour
  space and takes untagged media to be 601 when they are under 720 lines, so a 709 profile would shift the colours of SD video by up to
  6 %; the editor does no conversion, so this keeps the two the same.
- Titles: a `kdenlivetitle` producer laid out by the renderer's own `layout_title` (the same fonts, line height and text widths): a
  text item 5 % in from the sides, as wide as the frame less those margins, aligned as the title is, at the top, middle or bottom with
  the editor's margins, in Liberation Sans (the editor's sans-serif, which Kdenlive's Flatpak and most Linux systems have); the box is a
  rectangle item exactly where the renderer fills it.
- Wipes use MLT's own lumas, `luma01.pgm` (a horizontal bar) and `luma02.pgm` (a vertical bar), which MLT 7 makes when they are asked
  for and Kdenlive takes as present wherever it is installed. Its own `linear_x.pgm`/`linear_y.pgm` are in a different folder for each
  kind of installation (`/usr/share/kdenlive/lumas/HD`, `/app/share/...` in the Flatpak, the AppImage's mount): when the path is wrong,
  Kdenlive's document checker finds the file, but rendering without a window (`kdenlive --render`) keeps the wrong path and the wipe
  comes out as another one.
- The profile is named in `kdenlive:docproperties.profile` (`atsc_1080p_25`, `atsc_720p_30`, `uhd_2160p_25`, ...; `custom_<rate>`
  for other sizes, which Kdenlive saves as a custom profile of its own): without the name, Kdenlive calls the project's profile
  corrupted and uses its default one. Kdenlive takes whole frame rates and 23.98, 29.97 and 59.94 only; it warns about others, said.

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
  the start of the request), and three seconds of a 1920 x 1080 project were exported in about 10 seconds (788 KB). The project is also
  saved as a Kdenlive project and opened from it.
- `KDENLIVE_DUMP=<file> tests/run_host_tests.sh VideoEditorTest` keeps the Kdenlive document of the round-trip test, to open in Kdenlive
  or to play with MLT's `melt`.
- Checked against Kdenlive itself on 2026-12-17 (Kdenlive 26.12.0 and MLT 7.43 from Flathub, `org.kde.kdenlive`):
  `KDENLIVE_SCENARIOS=<folder> KDENLIVE_SCENARIOS_ALL=1 tests/run_host_tests.sh VideoEditorTest` writes four projects with the editor's
  picture of every frame and its sound beside them: `mixes`, `effects` and `titles` of colour clips and titles (every kind of mix,
  transforms, opacity, colours, fades, a dissolve over the track below, three titles), and `media` with files the test writes (a Y4M
  video, at normal and double speed, a PNG picture, and two WAV sounds with volume, fades and a crossfade). Kdenlive opened them with no
  complaint (`kdenlive --verify-file`) and rendered them (`kdenlive --render`; `QT_QPA_PLATFORM=offscreen` hangs on any dialog, Qt's
  `vnc` platform shows it): all 660 frames match the editor's within a mean of 2 of 255 (the edges of wipes and of text differ by a
  pixel), and `melt`'s WAV of the media project matches the editor's sound within 1 in every frame (Kdenlive's own MP4 differs by
  AAC's loss only). They were then opened in Kdenlive's window and saved from there; those files are kept in `tests/data/kdenlive` (the
  machine's paths replaced) and `test_kdenlive_saved_by_kdenlive` reads them back to the same clips, effects, transitions and titles
  with nothing to report, and reads copies cut short and with bytes changed without harm.

## Open gaps

- Kdenlive projects were checked in Kdenlive 26.12 only, with Y4M, PNG and WAV media the test writes: video with its own sound (a
  video clip's sound track), MP4 and other compressed media, and projects saved by Kdenlive versions before 26.12 (beyond the
  hand-written 22.12 sample) were not tried. Clip groups (Kdenlive links a clip's picture and sound) are not written, so Kdenlive moves
  the two apart. The editor converts no colour spaces: SD media tagged as BT.709 (or HD media as 601) look up to 6 % different in
  Kdenlive.
- Export is MP4 (H.264 and AAC) and WAV only: no WebM, no AVI, no Ogg Theora and no FLV export, and no hardware encoder is chosen on purpose (the
  system's video codecs decide).
- Sound of another sample rate is resampled linearly.
- One clip is selected at a time; there are no groups, no keyframed effects, no thumbnails or waveforms in the timeline clips, and no
  proxy clips for large media.
- Each change of a property box is an undo step of its own, and playback restarts from the playhead after an edit.
- Not tried on real hardware, only under QEMU and on the host.
