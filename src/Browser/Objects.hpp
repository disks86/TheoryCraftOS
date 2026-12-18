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

// The pictures, videos and canvases of a page. An <img>, a <video> and a <canvas> are *objects*: they take a rectangle of the page, in pixels, that
// PageLayout reserves and PageView draws into. PageObjects keeps what is behind them:
//
//   <img>     the picture is fetched (an address, a data: URL, a srcset / <picture> choice), decoded by the image codecs (PNG, JPEG, GIF - animated too -
//             BMP, WebP lossless, QOI, TGA, TIFF, PNM) and shown scaled to its place; one that cannot be had is shown as its alternative text. load and
//             error events are queued for the page to fire.
//   <video>   the file is fetched and handed to the environment to play (IVideoClip: AVI, MP4 / MOV with H.264, GIF, APNG, WebP, Y4M - on the video
//             hardware where the machine has some); the current picture is drawn, a poster before that, and a control bar when the element asks for
//             controls. play() / pause() / currentTime / volume / muted / playbackRate and the media events are the script side of the same thing: the
//             element's readyState, networkState, error, seeking, buffered / seekable / played ranges follow what the file and the clip are doing. The
//             file is fetched whole (fetch_bytes), so it is buffered from the moment it opens; a clip that cannot play at another speed is made to by
//             seeking (with its sound muted), see update().
//   <audio>   the same, without a picture: the file (MP3, AAC / M4A, Ogg Vorbis, FLAC, WAV, AIFF, AU, MIDI ...) is handed to the environment to play
//             (open_audio()); only an element with controls takes room on the page - a bar with play / pause, a position and the time. `new Audio(src)` too.
//   <canvas>  a CanvasBitmap (see Canvas.hpp), drawn by the renderer the page is shown on - the GPU's when the machine has one.
//
// All of it is shared between the thread the page runs on and the one that draws, so every call takes the object lock (a recursive one: scripts hold it
// across a sequence of calls through Lock).
#pragma once
#include "Browser/Canvas.hpp"
#include "Browser/ElementFetch.hpp"
#include "Browser/CanvasText.hpp"
#include "Browser/Svg.hpp"
#include "Browser/SvgMotion.hpp"
#include "Browser/ObjectTypes.hpp"
#include "Browser/Media.hpp"
#include "Dom/Dom.hpp"
#include "Graphics/Graphics2D/IRenderer2D.hpp"
#include "Kernel/Sync.hpp"
#include "Media/ByteSource.hpp"
#include "Media/Image.hpp"
#include "Media/Dash.hpp"
#include "Media/Eme.hpp"
#include "Media/Mse.hpp"
#include "Media/WebVtt.hpp"
#include "Browser/DrawingParts.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/ByteBuffer.hpp"
#include "Utility/String.hpp"
#include "Utility/UniquePointer.hpp"

namespace browser {

class MseClip;
class DashEnvironmentFetcher;

// A video the environment is playing for a page.
class IVideoClip {
 public:
  virtual bool play() = 0;
  virtual void pause() = 0;
  virtual void seek(int64_t microseconds) = 0;
  virtual void set_looping(bool looping) = 0;
  virtual void set_volume(double volume, bool muted) = 0;
  // Plays at `rate` times the normal speed; false if this clip only plays at normal speed (it does for 1). The page then follows the clock itself by seeking.
  virtual bool set_rate(double rate) { return rate == 1; }
  virtual bool playing() = 0;
  virtual int64_t position_us() = 0;
  // The length in microseconds; -1 if it is not known (NaN to script), INT64_MAX for a stream that does not end (Infinity).
  virtual int64_t duration_us() = 0;
  virtual uint32_t width() = 0;
  virtual uint32_t height() = 0;
  // Does what playing takes (decodes, follows the clock); called every few milliseconds.
  virtual void update() = 0;
  // Copies the current picture (width() x height(), 0xAARRGGBB, `pitch` pixels per row, so `dest` needs pitch * height() pixels) and says which picture it
  // is; false if there is none or `dest` is too small.
  virtual bool copy_picture(ArrayView<uint32_t> dest, uint32_t pitch, uint32_t* serial) = 0;

  // --- For a clip that is fed while it plays (a media source); a file that is all there needs none of this.
  // Do its readiness and ranges change by themselves? The page then watches them and fires the events (loadedmetadata, canplay, waiting, progress ...).
  virtual bool dynamic() { return false; }
  // HAVE_NOTHING 0 .. HAVE_ENOUGH_DATA 4.
  virtual uint8_t ready_state() { return 4; }
  // The buffered and the seekable time ranges, as start and end seconds one after the other (at most pairs.size() / 2); how many ranges there are.
  virtual uint32_t buffered(ArrayView<double> pairs) { (void)pairs; return 0; }
  virtual uint32_t seekable(ArrayView<double> pairs) { (void)pairs; return 0; }
  // A MediaError code (2 network, 3 decode, 4 not supported) if the clip cannot go on, else 0.
  virtual uint8_t error() { return 0; }
  // Is it stopped for want of a key to decrypt what comes next (an encrypted stream, Encrypted Media Extensions)? "waitingforkey" is fired when it is.
  virtual bool waiting_for_key() { return false; }
  // The pictures shown so far and the ones that were due but dropped because decoding fell behind (getVideoPlaybackQuality: players step down a quality
  // when they see frames dropped); false if the clip does not count them.
  virtual bool frame_counts(uint64_t* presented, uint64_t* dropped) { (void)presented; (void)dropped; return false; }
  // For a clip opened on a file that is a snapshot of a stream still being received: carries on with `data`, a later snapshot of the same stream (it may
  // begin later, at a picture that needs no earlier one, and usually ends later; its time 0 is `shift_us` after the old file's), with no break in what is
  // shown - nothing is decoded again. True if it did, and `data` was taken; false (with `data` untouched and the clip as it was) if this clip cannot, or
  // the new file does not go on from where the clip is: the caller then opens a new clip on it.
  virtual bool extend(UniquePointer<ByteBuffer>* data, int64_t shift_us) { (void)data; (void)shift_us; return false; }

 protected:
  IVideoClip() = default;
  ~IVideoClip() = default;
};

// What the objects need from the browser.
class IObjectEnvironment {
 public:
  // The bytes at an address (an image, a video), at most `limit`. False if they cannot be had.
  virtual bool fetch_bytes(StringView address, uint64_t limit, ByteBuffer* out) = 0;
  // The content of an address as something that is read while it plays, so that its size does not matter. Null if it has to be fetched whole (or is not there).
  virtual UniquePointer<media::IByteSource> open_source(StringView address) { (void)address; return UniquePointer<media::IByteSource>(); }
  // An element's resource (see ElementFetch.hpp): the bytes, and whether they are CORS-same-origin for the page (*cors_same_origin), so that a canvas that
  // draws them can be tainted. False if they cannot be had, a CORS request among them (crossorigin) that the server did not allow. An environment that cannot
  // tell where an answer came from says it is not CORS-same-origin, and one that cannot make CORS requests fails them: neither ever guesses in the page's favour.
  virtual bool fetch_element(const ElementFetch& request, ByteBuffer* out, bool* cors_same_origin) {
    *cors_same_origin = false;
    if (request.cors != CorsSetting::None) return false;
    return fetch_bytes(request.address, request.limit, out);
  }
  // The same for a file read while it plays (open_source()); null when it has to be fetched whole with fetch_element() (a CORS request is, unless it stays at home).
  virtual UniquePointer<media::IByteSource> open_element_source(const ElementFetch& request, bool* cors_same_origin) {
    *cors_same_origin = false;
    if (request.cors != CorsSetting::None) return UniquePointer<media::IByteSource>();
    return open_source(request.address);
  }
  // open_video() and open_audio() for such a source.
  virtual UniquePointer<IVideoClip> open_video_source(UniquePointer<media::IByteSource> source) { (void)source; return UniquePointer<IVideoClip>(); }
  virtual UniquePointer<IVideoClip> open_audio_source(UniquePointer<media::IByteSource> source) { (void)source; return UniquePointer<IVideoClip>(); }
  // Opens a video file for playing; the clip keeps `data` as long as it needs it. Null if this machine cannot play it.
  virtual UniquePointer<IVideoClip> open_video(UniquePointer<ByteBuffer> data) { (void)data; return UniquePointer<IVideoClip>(); }
  // The same for a sound file: a clip whose width() and height() are 0 and that has no picture. Null if this machine cannot play it.
  virtual UniquePointer<IVideoClip> open_audio(UniquePointer<ByteBuffer> data) { (void)data; return UniquePointer<IVideoClip>(); }
  // Does a video engine of this machine (not the CPU) decode `codec` ("h264", "hevc", "vp8", "vp9", "av1") at that size? (navigator.mediaCapabilities)
  virtual bool video_decode_accelerated(StringView codec, uint32_t width, uint32_t height) { (void)codec; (void)width; (void)height; return false; }

 protected:
  IObjectEnvironment() = default;
  ~IObjectEnvironment() = default;
};

// Decodes a data: URL ("data:image/png;base64,....") into its bytes and media type. False if it is not one.
bool decode_data_url(allocators::IAllocator& allocator, StringView url, ByteBuffer* out, String* media_type);

class PageObjects final : public IObjectSource, public IObjectPainter {
 public:
  static constexpr uint32_t kMaxImages = 64, kMaxVideos = 8, kMaxLazyImages = 4096;
  static constexpr uint64_t kMaxImageBytes = 24u << 20, kMaxVideoBytes = 96u << 20, kMaxImagePixels = 16u << 20, kMaxTotalImagePixels = 24u << 20, kMaxCanvasPixels = 96u << 20;

  explicit PageObjects(allocators::IAllocator& allocator);
  ~PageObjects();
  void set_canvas_fonts(ICanvasFonts* fonts) { fonts_ = fonts; }
  // The font of a context's state, to draw `text` with. False if there are no fonts.
  [[nodiscard]] bool canvas_font(const CanvasState& state, StringView text, CanvasFont* out);
  PageObjects(const PageObjects&) = delete;
  PageObjects& operator=(const PageObjects&) = delete;

  // Holds the object lock for as long as it lives.
  class Lock {
   public:
    explicit Lock(PageObjects& objects) : mutex_(objects.mutex_) { mutex_.lock(); }
    ~Lock() { mutex_.unlock(); }
    Lock(const Lock&) = delete;
    Lock& operator=(const Lock&) = delete;

   private:
    kernel::RecursiveMutex& mutex_;
  };

  // --- The page's side
  // Looks through the document for pictures, videos and canvases: fetches what has not been fetched (relative to `base`), opens videos, forgets what is gone.
  void sync(dom::Document& doc, IObjectEnvironment& env, StringView base, const MediaEnvironment& media, ISvgStyles* styles = nullptr);
  // --- <img loading="lazy">: its picture is not fetched by sync() until the page has said that it is near what the window shows. (Not while this is off, as it is for
  // a page without scripts, which would tell the server how far somebody reads, and for one whose elements have no places.)
  void set_lazy_images(bool on) { lazy_images_ = on; }
  // The serials of the elements that wait and are not due yet. False if memory ran out.
  [[nodiscard]] bool waiting_images(List<uint32_t>* out);
  void image_due(uint32_t serial);   // the next sync() loads it
  bool images_due();
  // --- Pictures far from the window: while the decoded pictures take much of kMaxTotalImagePixels (pictures_crowded()), the page says which of the
  // <img> elements that show one are far from the window (shown_images(), set_image_far()); those give their pixels back when others need the room, and are
  // decoded again by sync() when they come near.
  bool pictures_crowded();
  [[nodiscard]] bool shown_images(List<uint32_t>* out);
  void set_image_far(uint32_t serial, bool far);
  uint64_t image_pixels_held();   // (for tests)
  // The encoded copies of the pictures kept, so that one that gave its pixels back is decoded again from them, not fetched again (which a revoked blob:
  // address could not be): at most kMaxEncodedBytes for the page. When a new copy does not fit, those of pictures on show give theirs up first (they only
  // need it once they are far), then those of pictures that gave their pixels back, the oldest first; such a picture is fetched again when it comes near
  // (from the browser's cache, usually), and one that cannot be any more (a revoked blob:, a failed fetch) stays blank at its size. data: addresses hold
  // their bytes themselves: they keep no copy.
  static constexpr uint64_t kMaxEncodedBytes = 32u << 20;
  uint64_t encoded_bytes_held();   // (for tests)
  struct Event {
    uint32_t serial = 0;
    const char* type = "";
    uint32_t source = 0;   // not 0: the event is for the MediaSource with that number (sourceopen, sourceclose), `serial` is not used
  };
  // The next event to fire at an element (load, error, loadedmetadata, play, pause, ended, timeupdate ...) or a MediaSource; false when there is none.
  bool take_event(Event* out);
  // Moves the videos along (the host clock, in ms); queues the events that follow.
  void update(uint64_t now_ms);
  // Is something moving (a video playing, a picture animated) so that the page needs drawing often?
  bool animating();
  // Did something visible change since the last call (a canvas drawn, a video frame, an animation frame)?
  bool take_dirty();
  // The same, told more exactly: 0 if nothing changed; kChangedEverything if the page has to be drawn again (a picture loaded, a canvas drawn,
  // more elements changed than `nodes` holds ...); else the number of elements whose picture alone changed (a video's frame, an animated
  // picture's), their serials in `nodes`: only where those are drawn needs drawing again. Clears what it reports, as take_dirty() does.
  static constexpr uint32_t kChangedEverything = 0xFFFFFFFFu;
  uint32_t take_changes(ArrayView<uint32_t> nodes);
  // Did an animation move a <foreignObject> since the last call, so that the page has to be laid out again (where its HTML is: hit-testing,
  // getBoundingClientRect)? Clears what it reports.
  bool take_parts_moved() {
    Lock lock(*this);
    const bool moved = parts_moved_;
    parts_moved_ = false;
    return moved;
  }
  // Whether take_changes() would report something (without taking it).
  bool has_changes() {
    Lock lock(*this);
    return dirty_ || changed_count_ != 0;
  }
  void mark_dirty() {
    Lock lock(*this);
    dirty_ = true;
  }

  // --- IObjectSource, IObjectPainter
  bool object_info(const dom::Node* element, ObjectInfo* out) override;
  // Whose styles the drawings have.
  void set_styles(ISvgStyles* styles) { styles_ = styles; }
  [[nodiscard]] bool drawing_parts(const dom::Node* svg, List<DrawingPart>* out) override;
  // The pictures of what the page's <foreignObject>s hold, painted by the page after each layout (null: they stay empty). Kept, not owned.
  void set_part_pictures(PartPictures* pictures) { part_pictures_ = pictures; }
  void paint_object(graphics::IRenderer2D& r, uint32_t node, ObjectKind kind, int32_t x, int32_t y, uint32_t w, uint32_t h, const Rect2D& clip) override;
  bool background_image_size(uint32_t node, StringView url, int32_t* width, int32_t* height) override;
  void paint_background_image(graphics::IRenderer2D& r, uint32_t node, StringView url, int32_t x, int32_t y, uint32_t w, uint32_t h, const Rect2D& clip) override;
  // --- CSS pictures (the url() layers of background-image and mask-image): the page names those its display list uses (the address as the style wrote it),
  // then has the ones not tried yet fetched (relative to `base`) before the list is painted. One that cannot be had is not drawn (a mask of it hides its box).
  // The effects of the elements in the page's drawings on a box of the page (make_group_effect).
  SharedPointer<const paint::IGroupEffect> group_effect(const dom::Node* element, const Style& style, const StyleSheet& sheet, const paint::EffectBoxes& boxes, const paint::IRect& drawn, ISvgStyles* styles,
                                                        IObjectEnvironment& env, StringView base);
  void want_css_image(StringView url);
  void fetch_css_images(IObjectEnvironment& env, StringView base);
  // A click inside a video's rectangle w x h at (lx, ly): the control bar or the picture act on the player. True if something was done.
  bool object_clicked(uint32_t serial, int32_t lx, int32_t ly, uint32_t w, uint32_t h);
  void set_accelerated(bool accelerated) { accelerated_ = accelerated; }
  bool accelerated() const { return accelerated_; }
  void set_now(uint64_t now_ms) { now_ms_ = now_ms; }

  // --- Drawings (<svg>): what moves in them, and where their shapes are
  // Draws those again whose animations have gone on; after update().
  void animate(dom::Document& doc, ISvgStyles* styles, IObjectEnvironment& env, StringView base);
  // How long until animate() has something to do, in ms; below 0: nothing moves by itself.
  double motion_wait();
  // An event happened at an element: animations may wait for it.
  void heard(dom::Document& doc, const dom::Node* target, StringView type, bool bubbles, uint64_t now_ms);
  // The elements at a place of a drawing (svg_elements_at).
  [[nodiscard]] bool elements_in_svg(dom::Document& doc, uint32_t serial, double fx, double fy, ISvgStyles* styles, List<uint32_t>* out);
  // What scripts ask of the animations. Of an <svg>: its time, setting it, pausing. Of an animation element: beginning and ending it, its times.
  enum class MotionCall : uint8_t { Time, SetTime, Pause, Resume, Paused, Begin, End, StartTime, Duration, Target };
  // False if there is no answer (no such animation, or no time).
  bool motion_call(dom::Document& doc, const dom::Node* element, MotionCall what, double argument, double* answer);
  // What the animations make of an attribute at this time (animVal). False if they leave it alone.
  // Where an element of a drawing on the page is in it, as the animations have it now. False if it is in none, or not shown there.
  [[nodiscard]] bool place_in_svg(dom::Document& doc, const dom::Node* element, ISvgStyles* styles, SvgPlace* out);
  bool motion_value(dom::Document& doc, const dom::Node* element, StringView attribute, ISvgStyles* styles, String* out);

  // --- Pictures (script side)
  struct ImageState {
    bool known = false, complete = false, broken = false;
    uint32_t width = 0, height = 0;
    String current_source;
    explicit ImageState(allocators::IAllocator& a) : current_source(a) {}
  };
  void image_state(const dom::Node* img, ImageState* out);
  // The picture to draw from (the frame showing now for an animation). False if the element has none. Valid until the next sync(). `origin_clean`: is the
  // picture CORS-same-origin (a canvas that draws one that is not is tainted)?
  bool image_pixels(uint32_t serial, ImageSource* out, bool* origin_clean);
  // The current picture of a video, for drawImage() (valid until the next call). False if there is none.
  bool video_pixels(uint32_t serial, ImageSource* out, bool* origin_clean);

  // --- Canvases (script side)
  // The canvas of an element with that size; made if it was not (null if memory or the total size limit ran out). A different size starts a new one.
  CanvasBitmap* canvas(uint32_t serial, uint32_t width, uint32_t height);
  CanvasBitmap* existing_canvas(uint32_t serial);
  // The canvas's origin-clean flag (HTML): true until something that is not CORS-same-origin is drawn on it (taint_canvas()); then for as long as the element
  // lives, whatever its size becomes. Its pixels may only be read back (toDataURL, toBlob, getImageData, convertToBlob, WebGL and WebGPU uploads) while it is set.
  bool canvas_origin_clean(uint32_t serial);
  void taint_canvas(uint32_t serial);
  // The one place the flag is set back: an ImageBitmapRenderingContext's canvas takes the flag of the bitmap it is given (true for none).
  void set_bitmap_renderer_origin_clean(uint32_t serial, bool clean);
  // Queues an event for an element that is not an object (a <link> whose style sheet loaded or failed): it is fired with the objects' events.
  void queue_event(uint32_t serial, const char* type) {
    Lock lock(*this);
    queue(serial, type);
  }

  // --- Videos (script side)
  // --- Media sources (the MediaSource and SourceBuffer objects of script work on this; the element plays what they hold)
  media::MseHub& mse() { return mse_; }
  // --- Blob URLs: URL.createObjectURL(blob) hands the bytes over, so that <img>, <video> and <audio> can show them (bounded; a blob too big is only
  // left out here, fetch() still reaches it). Revoking the address forgets them; what an element has loaded stays.
  bool register_blob(StringView url, ConstByteView bytes);
  void revoke_blob(StringView url);

  // --- Encrypted media: the keys of the MediaKeys objects, and which of them an element decrypts with (setMediaKeys(); 0 for none).
  media::EmeHub& eme() { return eme_; }
  void video_set_keys(uint32_t serial, uint32_t keys);
  // Where playback is for the element a media source is attached to (microseconds; 0 if it is not attached to one).
  int64_t mse_playhead(uint32_t source);

  struct VideoState {
    bool known = false, ready = false, paused = true, ended = false, loop = false, muted = false, seeking = false;
    double current_time = 0, duration = 0, volume = 1, rate = 1, default_rate = 1;
    double buffered_end = 0, played_end = 0;   // seconds; the buffered and seekable range is 0 to buffered_end, the played one 0 to played_end
    static constexpr uint32_t kMaxRanges = 16;
    double buffered_ranges[kMaxRanges * 2], seekable_ranges[kMaxRanges * 2];   // start, end seconds; a media source says which (else: 0 to buffered_end)
    uint32_t buffered_count = 0, seekable_count = 0;
    bool dynamic = false;
    uint32_t width = 0, height = 0;
    uint8_t ready_state = 0;     // HAVE_NOTHING 0 .. HAVE_ENOUGH_DATA 4
    uint8_t network_state = 0;   // NETWORK_EMPTY 0, IDLE 1, LOADING 2, NO_SOURCE 3
    uint8_t error_code = 0;      // MediaError.code, 0 for none
  };
  void video_state(uint32_t serial, VideoState* out);
  // getVideoPlaybackQuality(): the pictures shown and the ones dropped so far (0 and 0 for a clip that does not count them).
  void video_quality(uint32_t serial, uint64_t* presented, uint64_t* dropped);
  // False if there is nothing that could play (no source, or one that failed): play() then rejects with NotSupportedError.
  // (`audio` and `has_source` say what the element is and whether it names a file: they are known to the script before the page has been through sync().)
  bool video_play(uint32_t serial, bool audio, bool has_source);
  void video_pause(uint32_t serial);
  void video_seek(uint32_t serial, double seconds);   // clamped to 0 .. duration; the position is kept for a file that has not opened yet
  void video_set_volume(uint32_t serial, double volume);
  void video_set_muted(uint32_t serial, bool muted);
  void video_set_loop(uint32_t serial, bool loop);
  void video_set_rate(uint32_t serial, double rate);           // playbackRate, 0 .. 16 (the caller checks)
  void video_set_default_rate(uint32_t serial, double rate);   // defaultPlaybackRate: what playbackRate is after load()
  void video_load(uint32_t serial);   // fetch again
  // --- Picture-in-Picture: the video that is shown in a window of its own. The page shows a note in its place; paint_pip() draws the picture for the window.
  void set_pip(uint32_t serial) {
    Lock lock(*this);
    pip_serial_ = serial;
    dirty_ = true;
  }
  uint32_t pip() const { return pip_serial_; }
  void paint_pip(graphics::IRenderer2D& r, uint32_t serial, int32_t x, int32_t y, uint32_t w, uint32_t h, const Rect2D& clip);
  void video_toggle(uint32_t serial);   // play or pause (a click on the window)
  // The DASH client playing the element's manifest (null if it plays something else), and where playback is (microseconds).
  media::DashClient* video_dash(uint32_t serial, int64_t* playhead_us);

  // --- Text tracks (WebVTT): script owns the tracks and their cues; this holds a copy of what is not disabled, to draw the cues of the tracks that are
  // showing and to tell script when the cues that are active (the position is within start .. end) change.
  struct TrackCue {
    explicit TrackCue(allocators::IAllocator& a) : cue(a) {}
    media::VttCue cue;
    bool showing = false;   // the track's mode is "showing" (otherwise "hidden": events but no drawing)
  };
  // Replaces the cues of the video (in the order they are drawn and numbered).
  void video_set_cues(uint32_t serial, List<UniquePointer<TrackCue>>&& cues);

 private:
  struct Scaled {
    ArrayView<uint32_t> pixels;
    uint32_t width = 0, height = 0, frame = 0xFFFFFFFFu;
  };
  struct CachedImage {
    explicit CachedImage(allocators::IAllocator& a) : url(a), image(a) {}
    String url;
    media::Image image;
    UniquePointer<SvgFile> moving;   // (a drawing with animations: it is drawn again as they go on)
    UniquePointer<SvgFileParts> moving_parts;   // (... with the pictures of its <foreignObject>s; goes before it)
    uint32_t drawings = 0;           // how often that was
    bool ok = false;
    // A picture far from the window gives its pixels back when the pictures near it need the room (kMaxTotalImagePixels), and is decoded again when it
    // comes near. Its size stays known meanwhile, so the page does not move.
    bool released = false;           // loaded (`ok`), but `image` holds no pixels now
    uint32_t width = 0, height = 0, frames = 0;   // its natural size and the frames kept, whether or not the pixels are here
    uint64_t held = 0;               // the pixels it counts in image_pixels_
    uint64_t started_ms = 0;
    UniquePointer<ByteBuffer> encoded;   // the file it was decoded from (kMaxEncodedBytes), or none
    uint64_t encoded_order = 0;          // (when it was kept: the oldest go first)
    // How it was asked for (an element's crossorigin), and whether what came is CORS-same-origin. The same address asked for in another mode is another entry:
    // a no-cors answer is never handed to a CORS request (nor the other way), as the server may answer them differently (Vary: Origin).
    CorsSetting cors = CorsSetting::None;
    bool cors_same_origin = false;
  };
  struct ImageSlot {
    explicit ImageSlot(allocators::IAllocator& a) : url(a), source(a), next(a) {}
    uint32_t serial = 0;
    String url;                  // of the picture that is shown
    String source, next;         // the address the page gave last, as written and resolved: that of `url`, or of the picture that is to take its place
    bool waiting = false, due = false;   // loading="lazy": `next` is not loaded yet; but is to be
    int32_t cache = -1;
    uint8_t state = 0;           // 0 nothing to show yet, 1 loaded, 2 failed
    CorsSetting cors = CorsSetting::None;   // as `url` was asked for
    bool announced = false, seen = false;
    bool far = false;            // the page said that it is far from what the window shows (its picture may be released)
    Scaled scaled;
  };
  struct VideoSlot {
    explicit VideoSlot(allocators::IAllocator& a) : url(a), poster(a), cues(a) {}
    uint32_t serial = 0;
    String url, poster;
    int32_t poster_cache = -1;
    UniquePointer<IVideoClip> clip;
    UniquePointer<media::DashClient> dash;   // plays a DASH manifest through `mse_source`
    UniquePointer<DashEnvironmentFetcher> dash_fetcher;
    uint32_t dash_source = 0, dash_epoch = 0;
    List<UniquePointer<TrackCue>> cues;
    uint64_t active_signature = 0;   // which of the cues were active at the last update()
    uint64_t track_signature = 0;    // of the <track> children (their serials and attributes), to tell script when they change
    uint8_t state = 0;           // 0 nothing yet, 1 ready, 2 failed
    bool audio = false, seen = false, controls = false, loop = false, muted = false, autoplay = false, ended = false, was_playing = false, announced = false, wants_play = false;
    bool has_source = false;     // the element names a file (it may not be fetched yet)
    uint32_t mse_source = 0;     // the MediaSource it plays (its address is a blob: one made from one)
    MseClip* mse_clip = nullptr;   // (the clip, when it is that kind)
    uint32_t keys = 0;           // the MediaKeys it decrypts with (EmeHub number), 0 for none
    uint64_t presented = ~uint64_t{0};   // the clip's frames shown at the last update() (a new one: the element is drawn again)
    bool waiting_key_sent = false;
    uint8_t last_ready = 0;      // (a clip that is fed while it plays) what readyState was at the last update, and what has been announced
    bool loaded_data = false, waiting_sent = false;
    int64_t last_duration_us = -2;
    double last_progress = -1;
    bool seeking = false;        // a seek was made; "seeked" follows at the next update()
    bool play_pending = false;   // "play" was fired while the file was still on its way; "playing" is owed
    bool emulate_rate = false;   // the clip cannot play at `rate`: update() keeps it on time by seeking
    bool throttled = false;      // (emulating a rate below 1) the clip is paused for a moment to let the clock catch up
    uint8_t error_code = 0;
    double volume = 1, rate = 1, default_rate = 1;
    int64_t pending_seek_us = -1, played_end_us = 0, anchor_us = 0;
    uint64_t anchor_ms = 0;      // the host clock and the clip's position when it last started playing, or changed speed or place
    uint64_t last_timeupdate_ms = 0;
    ArrayView<uint32_t> picture;
    uint32_t picture_serial = 0xFFFFFFFFu;
    bool have_picture = false;
    // Is what it plays CORS-same-origin (the file, or every part of a DASH stream: see dash_fetcher)? Set when the file is opened; a canvas that draws a
    // frame of one that is not is tainted.
    bool cors_same_origin = false;
    CorsSetting cors = CorsSetting::None;   // (the crossorigin it was fetched with: another one fetches it again)
    Scaled scaled, poster_scaled;
    int64_t position_us = 0;
  };
  struct SvgSlot {
    explicit SvgSlot(allocators::IAllocator& a) : motion(a) {}
    uint32_t serial = 0, width = 0, height = 0;
    uint64_t version = 0;       // the version of the document it was drawn for
    uint64_t fonts = 0;         // (and ICanvasFonts::fonts_version())
    uint64_t parts = 0;         // (and PartPictures::fingerprint())
    uint64_t part_places = 0;   // where its <foreignObject>s were laid out (drawing_parts: a hash of the places, animations applied)
    bool has_parts = false;     // ... it has some, so an animation that moves them has the page laid out again
    bool seen = false;
    UniquePointer<CanvasBitmap> bitmap;
    SvgMotion motion;
    uint64_t motion_version = 0;   // the version of the document the animations were read from
    uint64_t clock_ms = 0;         // until when they have been moved along
    double due = SvgMotion::kNever;   // when it looks different next, in the time of the drawing
  };
  struct CssImage {
    explicit CssImage(allocators::IAllocator& a) : url(a) {}
    String url;                  // as the style wrote it
    int32_t cache = -1;
    uint8_t state = 0;           // 0 not fetched yet, 1 loaded, 2 failed
    Scaled scaled;
  };
  struct CanvasSlot {
    CanvasSlot() = default;
    uint32_t serial = 0;
    UniquePointer<CanvasBitmap> bitmap;
    uint32_t width = 0, height = 0;
    bool origin_clean = true;   // (kept when the bitmap is made again at another size: HTML never sets it back)
  };

  PartPictures* part_pictures_ = nullptr;
  ImageSlot* find_image(uint32_t serial);
  VideoSlot* find_video(uint32_t serial);
  VideoSlot* ensure_video(uint32_t serial);   // (a script can set the volume or the rate of an element before the page has been drawn: the slot is made then)
  CanvasSlot* find_canvas(uint32_t serial);
  SvgSlot* find_svg(uint32_t serial);
  void paint_svg(SvgSlot& slot, dom::Node* n, ISvgStyles* styles, IObjectEnvironment& env, StringView base);
  // The slot of the drawing an element is in, its animations read from the document as it is now and moved along to now. Null if it has none.
  SvgSlot* drawing_of(dom::Document& doc, const dom::Node* n);
  void move_svg(SvgSlot& slot);
  void sync_svg(dom::Document& doc, dom::Node* n, ISvgStyles* styles, IObjectEnvironment& env, StringView base);
  // The picture of an <image> or <feImage> in a drawing. (A class of its own hands them out, with what is needed to load them.)
  class SvgPictures;
  bool svg_picture(const dom::Node* element, StringView address, IObjectEnvironment& env, StringView base, ImageSource* out);
  CanvasSlot* find_canvas_slot(uint32_t serial);
  CssImage* find_css_image(StringView url);
  int32_t load_image_url(IObjectEnvironment& env, StringView url, CorsSetting cors, bool* failed, bool lazy = false);
  bool has_picture(StringView url) const;   // one that was loaded and decoded is kept for this address
  // Fetches (again) and decodes the picture of an entry (its pixels are not counted yet: `held` says how many there are). False if it could not be.
  bool decode_entry(CachedImage& entry, IObjectEnvironment& env);
  // Gives back the pixels of an entry that is kept (it is decoded again when wanted).
  void release_entry(CachedImage& entry);
  void drop_pixels(CachedImage& entry);   // (the same for one whose pixels are not counted in image_pixels_)
  // Keeps `bytes` as the encoded copy of the entry, making room under kMaxEncodedBytes (see there); does nothing if they cannot fit.
  void keep_encoded(CachedImage& entry, UniquePointer<ByteBuffer> bytes);
  bool entry_releasable(int32_t index) const;   // only pictures far from the window that nothing else draws
  // Releases far pictures until `pixels` more fit under kMaxTotalImagePixels. False if they do not.
  bool make_room(uint64_t pixels, int32_t keep);
  void restore_pictures(IObjectEnvironment& env);   // decodes again the released pictures that are wanted now
  void sync_image(dom::Node* n, IObjectEnvironment& env, StringView base, const MediaEnvironment& media, uint32_t* fetched);
  void sync_video(dom::Node* n, IObjectEnvironment& env, StringView base, const MediaEnvironment& media, uint32_t* fetched);
  // The media element algorithms; the script side and the control bar both go through them, so the events are the same.
  bool play_slot(VideoSlot& v);
  void pause_slot(VideoSlot& v);
  void seek_slot(VideoSlot& v, int64_t microseconds);
  void apply_rate(VideoSlot& v);
  void apply_volume(VideoSlot& v);
  void reanchor(VideoSlot& v);
  void start_dash(VideoSlot& v, dom::Node* n, StringView address, IObjectEnvironment& env);
  void attach_mse(VideoSlot& v, dom::Node* n, uint32_t source, StringView address, IObjectEnvironment& env);
  void release_mse(VideoSlot& v);
  void watch_dynamic(VideoSlot& v);
  void ensure_picture(VideoSlot& v);
  void follow_clock(VideoSlot& v);
  static bool slot_playing(const VideoSlot& v) { return v.clip && (v.clip->playing() || v.throttled); }
  bool choose_source(const dom::Node* img, const MediaEnvironment& media, String* out);
  void queue(uint32_t serial, const char* type);
  void draw_scaled(graphics::IRenderer2D& r, Scaled& cache, const ImageSource& src, uint32_t frame, int32_t x, int32_t y, uint32_t w, uint32_t h, const Rect2D& clip,
                   bool fit);
  void draw_cues(graphics::IRenderer2D& r, VideoSlot& v, int32_t x, int32_t y, uint32_t w, uint32_t h);
  void draw_video(graphics::IRenderer2D& r, VideoSlot& v, int32_t x, int32_t y, uint32_t w, uint32_t h, const Rect2D& clip, bool pip_view = false);
  uint32_t image_frame(const CachedImage& c) const;
  uint32_t image_key(const CachedImage& c) const;
  void release_scaled(Scaled* s);

  allocators::IAllocator& allocator_;
  kernel::RecursiveMutex mutex_;
  List<UniquePointer<CachedImage>> cache_;
  List<UniquePointer<ImageSlot>> images_;
  uint32_t pip_serial_ = 0;
  List<UniquePointer<VideoSlot>> videos_;
  List<UniquePointer<CanvasSlot>> canvases_;
  List<UniquePointer<SvgSlot>> svgs_;
  List<UniquePointer<CssImage>> css_images_;
  // The addresses of the <image> elements whose load or error event is out.
  struct SvgPicture {
    explicit SvgPicture(allocators::IAllocator& a) : url(a) {}
    uint32_t serial = 0;
    String url;
  };
  List<SvgPicture> svg_pictures_;
  static constexpr uint32_t kMaxCssImages = 256;
  List<Event> events_;
  media::MseHub mse_;
  media::EmeHub eme_;
  struct BlobEntry {
    explicit BlobEntry(allocators::IAllocator& a) : url(a), data(a) {}
    String url;
    ByteBuffer data;
  };
  List<UniquePointer<BlobEntry>> blobs_;
  uint64_t blob_bytes_ = 0;
  static constexpr uint64_t kMaxBlobBytes = 128u << 20;
  bool fetch_blob(StringView url, ByteBuffer* out);   // (a blob: address)
  uint64_t canvas_pixels_ = 0, now_ms_ = 0;
  uint32_t fetched_images_ = 0, lazy_fetches_ = 0;
  bool lazy_images_ = false;
  bool restore_due_ = false;   // a released picture is wanted again: the next sync() decodes it
  MediaEnvironment media_;     // of the last sync()
  uint64_t encoded_bytes_ = 0, encoded_order_ = 0;   // (keep_encoded)
  uint64_t image_pixels_ = 0;   // the decoded pixels of the pictures kept (frames counted): a page of many photos stays under kMaxTotalImagePixels
  ICanvasFonts* fonts_ = nullptr;
  ISvgStyles* styles_ = nullptr;
  bool dirty_ = false, accelerated_ = false;   // (dirty_: everything is to be drawn again)
  bool parts_moved_ = false;                    // (take_parts_moved)
  // The elements whose picture alone changed since take_changes() (a video frame): only where they are is drawn again. A full list is everything.
  static constexpr uint32_t kMaxChanged = 16;
  uint32_t changed_[kMaxChanged] = {};
  uint32_t changed_count_ = 0;
  void mark_changed(uint32_t serial);   // (under the lock)
  bool draw_frame_on_gpu(graphics::IRenderer2D& r, const ImageSource& src, int32_t x, int32_t y, uint32_t w, uint32_t h, const Rect2D& clip);
};

}  // namespace browser
