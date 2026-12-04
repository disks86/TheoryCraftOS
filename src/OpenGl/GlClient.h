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

/* The user-mode side of the kernel's OpenGL, shared by every personality's library (opengl32.dll; the host tests): GL's types and the command buffer that the generated entry
 * points (src/OpenGl/generated/GlEntries.inc) write into. The includer provides
 *   GlStream *gl_stream_current(void)                       the calling thread's buffer (never null)
 *   uint64_t gl_stream_submit(const uint32_t *words, uint32_t count)   sends `count` words to the kernel and returns the last result (0 with no current context)
 * The wire format is in src/OpenGl/GlStream.hpp. Plain C so a C library can include it. */
#ifndef TCOS_GL_CLIENT_H
#define TCOS_GL_CLIENT_H
#include <stddef.h>
#include <stdint.h>

#ifndef GLAPI
#define GLAPI
#endif
#ifndef APIENTRY
#define APIENTRY
#endif

typedef unsigned int GLenum;
typedef unsigned char GLboolean;
typedef unsigned int GLbitfield;
typedef void GLvoid;
typedef signed char GLbyte;
typedef short GLshort;
typedef int GLint;
typedef int GLclampx;
typedef unsigned char GLubyte;
typedef unsigned short GLushort;
typedef unsigned int GLuint;
typedef int GLsizei;
typedef float GLfloat;
typedef float GLclampf;
typedef double GLdouble;
typedef double GLclampd;
typedef char GLchar;
typedef char GLcharARB;
typedef unsigned short GLhalf;
typedef unsigned short GLhalfARB;
typedef unsigned short GLhalfNV;
typedef int GLfixed;
typedef unsigned int GLhandleARB;
typedef int64_t GLint64;
typedef int64_t GLint64EXT;
typedef uint64_t GLuint64;
typedef uint64_t GLuint64EXT;
typedef intptr_t GLintptr;
typedef intptr_t GLintptrARB;
typedef intptr_t GLsizeiptr;
typedef intptr_t GLsizeiptrARB;
typedef struct __GLsync *GLsync;
typedef void *GLeglImageOES;
typedef void *GLeglClientBufferEXT;
typedef intptr_t GLvdpauSurfaceNV;
struct _cl_context;
struct _cl_event;
typedef void (APIENTRY *GLDEBUGPROC)(GLenum source, GLenum type, GLuint id, GLenum severity, GLsizei length, const GLchar *message, const void *userParam);
typedef GLDEBUGPROC GLDEBUGPROCARB;
typedef GLDEBUGPROC GLDEBUGPROCKHR;
typedef void (APIENTRY *GLDEBUGPROCAMD)(GLuint id, GLenum category, GLenum severity, GLsizei length, const GLchar *message, void *userParam);
typedef void (APIENTRY *GLVULKANPROCNV)(void);

#define GL_STREAM_WORDS 16384u      /* kMaxStreamWords */
#define GL_WIDE_POINTERS 1024u      /* the pointers of one array a client with 4-byte pointers widens for the kernel (scripts/gen-opengl.py) */

/* What the library keeps of the program's memory for commands that wait in the stream: the values of glUniform*v and glUniformMatrix*v, the data of
 * glBufferData and glBufferSubData, the list of glDrawBuffers - copied when the command is called (the program may change its array the moment the call
 * returns), which the queued command then points at. Empty again after every submission. What does not fit is sent at once with the program's own pointer. */
#define GL_KEPT_BYTES 1048576u

/* A library whose streams a worker runs hands them over in pieces of this many words rather than when the buffer is full (GlStream.handover): the worker
 * then draws while the program goes on, and a command the program waits for finds little left to run in its own call. */
#define GL_HANDOVER_WORDS 1024u

typedef struct GlStream {
  uint32_t used;
  uint32_t handover;      /* 0, or the words queued at which the stream is handed over without waiting (set by the library while its context's streams are) */
  uint32_t kept_used;
  uint32_t words[GL_STREAM_WORDS];
  uint8_t kept[GL_KEPT_BYTES];
} GlStream;

GlStream *gl_stream_current(void);
uint64_t gl_stream_submit(const uint32_t *words, uint32_t count);
/* The same for a submission nothing waits for (the buffer is full, the context changes, a swap follows): a library whose kernel side queues such streams
 * (opengl32.dll: the worker, docs/OpenGL.md) returns before they have run; another runs them as gl_stream_submit does. */
void gl_stream_submit_queued(const uint32_t *words, uint32_t count);

/* ---- What a context has bound, as far as it decides whether a draw reads the program's memory. A draw that does not - its arrays are buffer objects, its
 * indices an element array buffer's - waits in the stream like any other command, and the stream it is in may be handed over without waiting for it; one that
 * does is sent at once, as every draw was: the program may change its arrays the moment the call returns.
 * The library keeps this for each context (gl_track_current: NULL where it keeps none, and every draw is then sent at once):
 *   unknown        something happened that the library does not follow (glPopClientAttrib, a persistently mapped buffer, feedback and selection buffers, more
 *                  vertex array objects than it keeps): from then on every draw of the context is sent at once, and so is every stream;
 *   client_arrays  an array was set from the program's memory (a pointer with no array buffer bound): from then on every draw is sent at once;
 *   array_buffer   GL_ARRAY_BUFFER's binding; vao: the vertex array object bound; vaos: the element array buffer of each one that has one bound;
 *   draw_framebuffer, read_framebuffer   the framebuffer objects bound. glGetIntegerv of these bindings is answered from here (gl_track_get_integer) - a
 *                  program that saves and restores the binding around each of its passes asks dozens of times a frame, and every answer from the kernel
 *                  waits for all that is queued. glBindFramebuffer of a name that glGenFramebuffers did not give (nor glBindFramebufferEXT made) fails
 *                  and leaves the binding: the library remembers the names made (fbo_made).
 * It errs to the safe side only: a draw it sends at once although nothing of the program's memory is read costs time, nothing else. */
#define GLTRACK_VAOS 512u
/* A framebuffer object as the library saw it set up: what is attached where (0 .. 7 the colours, 8 the depth, 9 the stencil), the draw buffers and the read
 * buffer. It is the key the status of the object is remembered by (GlTrackStatus) - see gl_track_status_get. */
#define GLTRACK_FBOS 64u
#define GLTRACK_STATUSES 128u
typedef struct GlTrackAttachment { uint32_t kind, name, level, layer, face; } GlTrackAttachment;      /* kind: 0 nothing, 1 a texture, 2 a renderbuffer */
typedef struct GlTrackFbo {
  uint32_t name, unknown;
  GlTrackAttachment at[10];
  uint32_t draw_count, draw[8], read;
} GlTrackFbo;
typedef struct GlTrackStatus { uint32_t epoch, status; GlTrackFbo fbo; } GlTrackStatus;
/* A buffer object the library has seen mapped for writing: its own copy of the buffer's bytes (`data`, `size` of them; `valid`: they are what the buffer
 * holds), which a write-only mapping hands out and whose written range goes to the kernel as a queued glBufferSubData when it is unmapped - see
 * gl_track_map_range. `foreign`: the buffer was bound where OpenGL itself writes buffers (a pixel pack buffer, transform feedback ...): never copied. */
#define GLTRACK_BUFFERS 256u
#define GLTRACK_TARGETS 16u
#define GLTRACK_UNITS 32u              /* the texture units whose bindings are followed (GlTrack.tex_bound) */
#define GLTRACK_TEX_KINDS 11u          /* the texture targets a unit binds: gl_track_tex_kind */
#define GLTRACK_NAMES 65536u            /* the names whose making is remembered (GlTrack.buffer_made, fbo_made) */
#define GLTRACK_COPY_BYTES (64u << 20)  /* the largest buffer the library copies */
typedef struct GlTrackBuffer {
  uint32_t name, foreign, valid, mapped, map_access;
  uint64_t size, map_offset, map_length;
  uint8_t *data;
} GlTrackBuffer;
typedef struct GlTrack {
  uint32_t unknown, client_arrays;
  uint32_t strict_names;      /* a core profile context: binding a name that was not generated is an error there (the binding stays): see fbo_made */
  uint32_t draw_framebuffer, read_framebuffer;
  uint32_t array_buffer, vao;
  uint32_t count;
  struct { uint32_t vao, element; } vaos[GLTRACK_VAOS];
  /* glCheckFramebufferStatus remembered: see gl_track_status_get */
  uint32_t status_off;        /* a framebuffer object was changed in a way the library does not follow: every status is asked for */
  uint32_t epoch;             /* a number for everything else a status depends on: new with every command that is not known to leave it alone */
  uint32_t fbo_count, status_next;
  GlTrackFbo fbos[GLTRACK_FBOS];
  GlTrackStatus statuses[GLTRACK_STATUSES];
  /* the names glGenFramebuffers and glGenBuffers gave the context (a bit each): what a core profile context can bind */
  uint32_t fbo_made[GLTRACK_NAMES / 32], buffer_made[GLTRACK_NAMES / 32];
  /* the buffers glBufferStorage gave their storage (a bit each): glBufferData of one fails and leaves it - gl_track_buffer_data */
  uint32_t buffer_fixed[GLTRACK_NAMES / 32];
  /* buffers: what is bound to the targets other than GL_ARRAY_BUFFER and GL_ELEMENT_ARRAY_BUFFER, and the copies (gl_track_map_range) */
  uint32_t maps_off;          /* buffers are not followed well enough to copy them (the context shares its objects, too many buffers or targets ...) */
  uint32_t bound_count, buffer_count;
  struct { uint32_t target, name; } bound[GLTRACK_TARGETS];
  GlTrackBuffer buffers[GLTRACK_BUFFERS];
  /* textures: which one a command that gives a texture a new image means (glTexImage2D of the texture bound to its target on the active unit), so that only
   * the remembered statuses of framebuffer objects with that texture attached go, not every one - see gl_track_texture_defined. tex_unit: the active unit
   * (GLTRACK_UNITS and above: not followed); tex_bound: the texture of each kind of target on each unit; tex_kind: the kind a name was first bound as, plus
   * one (binding it as another kind fails and leaves the binding); tex_made: the names glGenTextures gave (a core profile context binds no others);
   * tex_off: the bindings are not followed (a command that binds otherwise, a context that shares its objects) - every such command renews `epoch`. */
  uint32_t tex_off, tex_unit;
  uint32_t tex_bound[GLTRACK_UNITS][GLTRACK_TEX_KINDS];
  uint32_t tex_made[GLTRACK_NAMES / 32];
  uint8_t tex_kind[GLTRACK_NAMES];
} GlTrack;
GlTrack *gl_track_current(void);
/* Memory of the library's own for the copies of buffers (zeroed; NULL when there is none), and its release. */
void *gl_client_alloc(uint64_t bytes);
void gl_client_free(void *memory);
/* (the generated entry points the library itself calls) */
GLAPI void APIENTRY glGetBufferParameteriv(GLenum target, GLenum name, GLint *value);
GLAPI void APIENTRY glGetBufferSubData(GLenum target, GLintptr offset, GLsizeiptr size, void *data);
GLAPI void APIENTRY glBufferSubData(GLenum target, GLintptr offset, GLsizeiptr size, const void *data);
GLAPI void APIENTRY glNamedBufferSubData(GLuint buffer, GLintptr offset, GLsizeiptr size, const void *data);

static inline int gl_track_made_bit(const uint32_t *made, uint32_t name) { return name < GLTRACK_NAMES && (made[name / 32] >> (name % 32) & 1); }
/* glGenFramebuffers (kind 0), glGenBuffers and glCreateBuffers (kind 1), glGenTextures (kind 2), once the kernel has written the names. */
static inline void gl_track_made(int kind, int32_t n, const uint32_t *names) {
  GlTrack *t = gl_track_current();
  if (!t || !names) return;
  uint32_t *made = kind == 2 ? t->tex_made : kind ? t->buffer_made : t->fbo_made;
  for (int32_t i = 0; i < n; ++i) {
    if (names[i] && names[i] < GLTRACK_NAMES) made[names[i] / 32] |= 1u << (names[i] % 32);
    else if (names[i] && kind == 2) t->tex_off = 1;  /* (a name past what is remembered: texture bindings are not followed from here on) */
    else if (names[i] && kind) t->maps_off = 1;      /* (... nor buffers) */
    else if (names[i]) t->unknown = 1;               /* (... nor the framebuffer bindings) */
  }
}
static inline void gl_track_unknown(void) {
  GlTrack *t = gl_track_current();
  if (t) t->unknown = 1;
}
/* Where the element array buffer of a vertex array object is kept (made if it is not there and `make`); NULL: not kept. */
static inline uint32_t *gl_track_element_of(GlTrack *t, uint32_t vao, int make) {
  for (uint32_t i = 0; i < t->count; ++i)
    if (t->vaos[i].vao == vao) return &t->vaos[i].element;
  if (!make) return 0;
  if (t->count >= GLTRACK_VAOS) {
    t->unknown = 1;
    return 0;
  }
  t->vaos[t->count].vao = vao;
  t->vaos[t->count].element = 0;
  return &t->vaos[t->count++].element;
}
/* The copy the library keeps of a buffer (made if `make`); NULL: none, or no room (buffers are then not followed: maps_off). */
static inline GlTrackBuffer *gl_track_buffer(GlTrack *t, uint32_t name, int make) {
  if (!name) return 0;
  for (uint32_t i = 0; i < t->buffer_count; ++i)
    if (t->buffers[i].name == name) return &t->buffers[i];
  if (!make) return 0;
  if (t->buffer_count >= GLTRACK_BUFFERS) {
    t->maps_off = 1;
    return 0;
  }
  GlTrackBuffer *b = &t->buffers[t->buffer_count++];
  __builtin_memset(b, 0, sizeof *b);
  b->name = name;
  return b;
}
/* A target OpenGL itself never writes the bound buffer through (it writes pixel pack, transform feedback, copy write, shader storage, atomic counter and
 * query buffers): a buffer bound only to such targets changes only by the buffer commands, which the library sees. */
static inline int gl_track_quiet_target(uint32_t target) {
  return target == 0x8892u /* ARRAY */ || target == 0x8893u /* ELEMENT_ARRAY */ || target == 0x8A11u /* UNIFORM */ || target == 0x8F36u /* COPY_READ */ ||
         target == 0x8C2Au /* TEXTURE */ || target == 0x8F3Fu /* DRAW_INDIRECT */ || target == 0x88ECu /* PIXEL_UNPACK */ || target == 0x90EEu /* DISPATCH_INDIRECT */;
}
/* A buffer bound to `target` (glBindBuffer; glBindBufferBase and glBindBufferRange bind the target itself too). */
static inline void gl_track_bound_set(GlTrack *t, uint32_t target, uint32_t buffer) {
  /* (a core profile context refuses a name nobody made; one another context of its share group made the library has not seen made) */
  if (t->strict_names && buffer && !gl_track_made_bit(t->buffer_made, buffer)) t->maps_off = 1;
  if (buffer && !gl_track_quiet_target(target)) {
    GlTrackBuffer *b = gl_track_buffer(t, buffer, 1);
    if (b) b->foreign = 1, b->valid = 0;
  }
  if (target == 0x8892u || target == 0x8893u) return;      /* (kept with the arrays: array_buffer, the vertex array objects) */
  for (uint32_t i = 0; i < t->bound_count; ++i)
    if (t->bound[i].target == target) {
      t->bound[i].name = buffer;
      return;
    }
  if (t->bound_count >= GLTRACK_TARGETS) {
    t->maps_off = 1;
    return;
  }
  t->bound[t->bound_count].target = target;
  t->bound[t->bound_count++].name = buffer;
}
static inline void gl_track_bind_buffer(uint32_t target, uint32_t buffer) {
  GlTrack *t = gl_track_current();
  if (!t) return;
  gl_track_bound_set(t, target, buffer);
  if (target == 0x8892u /* GL_ARRAY_BUFFER */) t->array_buffer = buffer;
  else if (target == 0x8893u /* GL_ELEMENT_ARRAY_BUFFER */) {
    uint32_t *element = gl_track_element_of(t, t->vao, buffer != 0);
    if (element) *element = buffer;
  }
}
/* glBindBufferBase, glBindBufferRange (their targets are not the two the arrays use). */
static inline void gl_track_bind_indexed(uint32_t target, uint32_t buffer) {
  GlTrack *t = gl_track_current();
  if (t && target != 0x8892u && target != 0x8893u) gl_track_bound_set(t, target, buffer);
}
/* The buffer bound to a target; 0: none, or a target the library has not seen bound. */
static inline uint32_t gl_track_bound(GlTrack *t, uint32_t target) {
  if (target == 0x8892u) return t->array_buffer;
  if (target == 0x8893u) {
    const uint32_t *element = gl_track_element_of(t, t->vao, 0);
    return element ? *element : 0;
  }
  for (uint32_t i = 0; i < t->bound_count; ++i)
    if (t->bound[i].target == target) return t->bound[i].name;
  return 0;
}
static inline void gl_track_bind_vao(uint32_t vao) {
  GlTrack *t = gl_track_current();
  if (t) t->vao = vao;
}
static inline void gl_track_element(uint32_t vao, uint32_t buffer) {
  GlTrack *t = gl_track_current();
  if (!t) return;
  uint32_t *element = gl_track_element_of(t, vao, buffer != 0);
  if (element) *element = buffer;
}
/* An array set at `pointer`: the program's memory when no array buffer is bound. */
static inline void gl_track_pointer(const void *pointer) {
  GlTrack *t = gl_track_current();
  if (t && !t->array_buffer && pointer) t->client_arrays = 1;
}
/* glDeleteBuffers: a deleted buffer is no longer bound where the context has it bound - GL_ARRAY_BUFFER, and the bound vertex array object's element array. */
static inline void gl_track_delete_buffers(int32_t n, const uint32_t *buffers) {
  GlTrack *t = gl_track_current();
  if (!t || !buffers) return;
  for (int32_t i = 0; i < n; ++i) {
    if (!buffers[i]) continue;
    if (t->array_buffer == buffers[i]) t->array_buffer = 0;
    uint32_t *element = gl_track_element_of(t, t->vao, 0);
    if (element && *element == buffers[i]) *element = 0;
    for (uint32_t k = 0; k < t->bound_count; ++k)
      if (t->bound[k].name == buffers[i]) t->bound[k].name = 0;
    if (buffers[i] < GLTRACK_NAMES) t->buffer_made[buffers[i] / 32] &= ~(1u << (buffers[i] % 32));
    if (buffers[i] < GLTRACK_NAMES) t->buffer_fixed[buffers[i] / 32] &= ~(1u << (buffers[i] % 32));
    for (uint32_t k = 0; k < t->buffer_count; ++k)      /* (the library's copy goes with the buffer) */
      if (t->buffers[k].name == buffers[i]) {
        gl_client_free(t->buffers[k].data);
        t->buffers[k] = t->buffers[--t->buffer_count];
        break;
      }
  }
}
/* glDeleteVertexArrays: the objects are forgotten (a name made again is a new object), and one that was bound leaves the default one bound. */
static inline void gl_track_delete_vaos(int32_t n, const uint32_t *arrays) {
  GlTrack *t = gl_track_current();
  if (!t || !arrays) return;
  for (int32_t i = 0; i < n; ++i) {
    if (!arrays[i]) continue;
    if (t->vao == arrays[i]) t->vao = 0;
    for (uint32_t k = 0; k < t->count; ++k)
      if (t->vaos[k].vao == arrays[i]) {
        t->vaos[k] = t->vaos[--t->count];
        break;
      }
  }
}
static inline void gl_track_bind_framebuffer(uint32_t target, uint32_t framebuffer) {
  GlTrack *t = gl_track_current();
  if (!t) return;
  /* (only a name glGenFramebuffers gave, or one glBindFramebufferEXT made, is bound: another is an error in every profile, and what was bound stays) */
  if (framebuffer && !gl_track_made_bit(t->fbo_made, framebuffer)) return;
  if (target == 0x8D40u /* GL_FRAMEBUFFER */ || target == 0x8CA9u /* GL_DRAW_FRAMEBUFFER */) t->draw_framebuffer = framebuffer;
  if (target == 0x8D40u || target == 0x8CA8u /* GL_READ_FRAMEBUFFER */) t->read_framebuffer = framebuffer;
}
/* glBindFramebufferEXT (EXT_framebuffer_object): binding a name makes the object, in every profile. */
static inline void gl_track_bind_framebuffer_ext(uint32_t target, uint32_t framebuffer) {
  if (framebuffer) gl_track_made(0, 1, &framebuffer);
  gl_track_bind_framebuffer(target, framebuffer);
}
/* glDeleteFramebuffers: a deleted framebuffer object that is bound leaves the default framebuffer bound. */
static inline void gl_track_delete_framebuffers(int32_t n, const uint32_t *framebuffers) {
  GlTrack *t = gl_track_current();
  if (!t || !framebuffers) return;
  for (int32_t i = 0; i < n; ++i) {
    if (!framebuffers[i]) continue;
    if (t->draw_framebuffer == framebuffers[i]) t->draw_framebuffer = 0;
    if (t->read_framebuffer == framebuffers[i]) t->read_framebuffer = 0;
    if (framebuffers[i] < GLTRACK_NAMES) t->fbo_made[framebuffers[i] / 32] &= ~(1u << (framebuffers[i] % 32));
    for (uint32_t k = 0; k < t->fbo_count; ++k)      /* (the name made again is a new object) */
      if (t->fbos[k].name == framebuffers[i]) {
        t->fbos[k] = t->fbos[--t->fbo_count];
        break;
      }
  }
}
/* glGetIntegerv of a binding the library follows: the value into `out` and 1; 0: the kernel is asked. */
static inline int gl_track_get_integer(uint32_t name, int32_t *out) {
  GlTrack *t = gl_track_current();
  if (!t || t->unknown || !out) return 0;
  switch (name) {
    case 0x8CA6u: *out = (int32_t)t->draw_framebuffer; return 1;      /* GL_DRAW_FRAMEBUFFER_BINDING (GL_FRAMEBUFFER_BINDING) */
    case 0x8CAAu: *out = (int32_t)t->read_framebuffer; return 1;      /* GL_READ_FRAMEBUFFER_BINDING */
    case 0x8894u:                                                     /* GL_ARRAY_BUFFER_BINDING */
      /* (a core profile context may have refused the bind - a name another context of its share group made is fine, one nobody made is not: the kernel knows) */
      if (t->strict_names) return 0;
      *out = (int32_t)t->array_buffer;
      return 1;
    default: return 0;
  }
}
/* ---- glCheckFramebufferStatus remembered. A program that sets its framebuffer object up again for every pass and checks it each time asks dozens of times
 * a frame, and each answer from the kernel waits for all that is queued. The status depends on the object's attachments, draw buffers and read buffer -
 * which the library follows exactly (GlTrackFbo: glFramebufferTexture*, glFramebufferRenderbuffer, glDrawBuffer(s), glReadBuffer; a deleted texture or
 * renderbuffer leaves the bound objects) - and on the images attached, which it does not: so an answer is remembered for the set-up it was given for and only
 * while `epoch` stands, which every command renews that is not known to leave images and framebuffer objects alone (scripts/gen-opengl.py, STATUS_KEEPERS).
 * A framebuffer command the library does not follow turns the remembering off for the context (status_off). */
static inline void gl_track_epoch(void) {
  GlTrack *t = gl_track_current();
  if (t) ++t->epoch;
}
/* ---- Which texture a texture command means. A program that uploads a texture now and then would otherwise make the library forget every framebuffer status
 * it remembers (the upload may have changed an attached image), and the frame after asks the kernel for each again. */
static inline int gl_track_tex_kind(uint32_t target) {
  switch (target) {
    case 0x0DE1u: return 0;      /* GL_TEXTURE_2D */
    case 0x0DE0u: return 1;      /* GL_TEXTURE_1D */
    case 0x806Fu: return 2;      /* GL_TEXTURE_3D */
    case 0x8513u: case 0x8515u: case 0x8516u: case 0x8517u: case 0x8518u: case 0x8519u: case 0x851Au: return 3;      /* GL_TEXTURE_CUBE_MAP and its faces */
    case 0x8C1Au: return 4;      /* GL_TEXTURE_2D_ARRAY */
    case 0x84F5u: return 5;      /* GL_TEXTURE_RECTANGLE */
    case 0x9100u: return 6;      /* GL_TEXTURE_2D_MULTISAMPLE */
    case 0x8C18u: return 7;      /* GL_TEXTURE_1D_ARRAY */
    case 0x9009u: return 8;      /* GL_TEXTURE_CUBE_MAP_ARRAY */
    case 0x9102u: return 9;      /* GL_TEXTURE_2D_MULTISAMPLE_ARRAY */
    case 0x8C2Au: return 10;     /* GL_TEXTURE_BUFFER */
    default: return -1;
  }
}
/* A command that binds textures in a way the library does not follow (glBindTextures, glBindTextureUnit, glCreateTextures, glPopAttrib ...). */
static inline void gl_track_tex_off(void) {
  GlTrack *t = gl_track_current();
  if (t) t->tex_off = 1;
}
/* glActiveTexture: a unit past the ones followed (or one OpenGL refuses, which leaves the active unit - not known here) is "not followed". */
static inline void gl_track_active_texture(uint32_t texture) {
  GlTrack *t = gl_track_current();
  if (t) t->tex_unit = texture - 0x84C0u;
}
/* glBindTexture: as OpenGL takes it - not a target it has not, not a name that was bound as another kind of texture, in a core profile context not a name
 * glGenTextures did not give; all of those fail and leave the binding. */
static inline void gl_track_bind_texture(uint32_t target, uint32_t name) {
  GlTrack *t = gl_track_current();
  if (!t || t->tex_off) return;
  const int kind = gl_track_tex_kind(target);
  if (kind < 0 || target >= 0x8515u && target <= 0x851Au) return;      /* (a cube's face is no binding target) */
  if (name >= GLTRACK_NAMES) {
    t->tex_off = 1;
    return;
  }
  if (name) {
    if (t->strict_names && !gl_track_made_bit(t->tex_made, name)) return;
    if (t->tex_kind[name] && t->tex_kind[name] != (uint8_t)(kind + 1)) return;
    t->tex_kind[name] = (uint8_t)(kind + 1);
  }
  if (t->tex_unit < GLTRACK_UNITS) t->tex_bound[t->tex_unit][kind] = name;
}
/* glTexImage*, glCompressedTexImage*, glCopyTexImage*, glTexStorage*, glGenerateMipmap (by target): the texture bound there has other images. The statuses
 * remembered for framebuffer objects it is attached to go; when the library does not know which texture it is, every status goes (`epoch`). */
static inline void gl_track_texture_defined(uint32_t target) {
  GlTrack *t = gl_track_current();
  if (!t) return;
  const int kind = gl_track_tex_kind(target);
  if (t->tex_off || kind < 0 || t->tex_unit >= GLTRACK_UNITS) {
    ++t->epoch;
    return;
  }
  const uint32_t name = t->tex_bound[t->tex_unit][kind];
  if (!name) return;      /* (the default texture: it cannot be attached) */
  for (uint32_t i = 0; i < GLTRACK_STATUSES; ++i) {
    GlTrackStatus *s = &t->statuses[i];
    for (uint32_t k = 0; k < 10 && s->status; ++k)
      if (s->fbo.at[k].kind == 1 && s->fbo.at[k].name == name) s->status = 0;
  }
}
static inline void gl_track_status_off(void) {
  GlTrack *t = gl_track_current();
  if (t) t->status_off = 1;
}
static inline GlTrackFbo *gl_track_fbo(GlTrack *t, uint32_t name) {
  if (!name) return 0;      /* (the default framebuffer: not followed) */
  for (uint32_t i = 0; i < t->fbo_count; ++i)
    if (t->fbos[i].name == name) return &t->fbos[i];
  if (t->fbo_count >= GLTRACK_FBOS) {
    t->status_off = 1;
    return 0;
  }
  GlTrackFbo *f = &t->fbos[t->fbo_count++];
  __builtin_memset(f, 0, sizeof *f);
  f->name = name;
  f->draw_count = 1;
  f->draw[0] = f->read = 0x8CE0u;      /* GL_COLOR_ATTACHMENT0: what a new framebuffer object draws to and reads */
  return f;
}
static inline GlTrackFbo *gl_track_fbo_of(GlTrack *t, uint32_t target) {
  if (target == 0x8D40u || target == 0x8CA9u) return gl_track_fbo(t, t->draw_framebuffer);
  if (target == 0x8CA8u) return gl_track_fbo(t, t->read_framebuffer);
  return 0;
}
/* glFramebufferTexture*, glFramebufferRenderbuffer: `kind` 1 a texture, 2 a renderbuffer (a name of 0 detaches). */
static inline void gl_track_attach(uint32_t target, uint32_t attachment, uint32_t kind, uint32_t name, uint32_t level, uint32_t layer, uint32_t face) {
  GlTrack *t = gl_track_current();
  if (!t) return;
  GlTrackFbo *f = gl_track_fbo_of(t, target);
  if (!f) return;
  GlTrackAttachment a;
  a.kind = name ? kind : 0;
  a.name = name;
  a.level = name ? level : 0;
  a.layer = name ? layer : 0;
  a.face = name ? face : 0;
  if (attachment >= 0x8CE0u && attachment < 0x8CE8u) f->at[attachment - 0x8CE0u] = a;
  else if (attachment == 0x8D00u /* GL_DEPTH_ATTACHMENT */) f->at[8] = a;
  else if (attachment == 0x8D20u /* GL_STENCIL_ATTACHMENT */) f->at[9] = a;
  else if (attachment == 0x821Au /* GL_DEPTH_STENCIL_ATTACHMENT */) f->at[8] = f->at[9] = a;
  else f->unknown = 1;
}
static inline void gl_track_draw_buffers(int32_t n, const uint32_t *buffers) {
  GlTrack *t = gl_track_current();
  if (!t) return;
  GlTrackFbo *f = gl_track_fbo(t, t->draw_framebuffer);
  if (!f) return;
  if (n < 0 || n > 8 || (n && !buffers)) {
    f->unknown = 1;
    return;
  }
  f->draw_count = (uint32_t)n;
  for (uint32_t i = 0; i < 8; ++i) f->draw[i] = i < (uint32_t)n ? buffers[i] : 0;
}
static inline void gl_track_draw_buffer(uint32_t buffer) { gl_track_draw_buffers(1, &buffer); }
static inline void gl_track_read_buffer(uint32_t buffer) {
  GlTrack *t = gl_track_current();
  if (!t) return;
  GlTrackFbo *f = gl_track_fbo(t, t->read_framebuffer);
  if (f) f->read = buffer;
}
/* glDeleteTextures (kind 1), glDeleteRenderbuffers (kind 2): the object leaves the framebuffer objects that are bound, as OpenGL has it; `epoch` is renewed by
 * the command itself. */
static inline void gl_track_delete_attached(uint32_t kind, int32_t n, const uint32_t *names) {
  GlTrack *t = gl_track_current();
  if (!t || !names) return;
  for (int which = 0; which < 2; ++which) {
    GlTrackFbo *f = gl_track_fbo(t, which ? t->read_framebuffer : t->draw_framebuffer);
    if (!f) continue;
    for (int32_t i = 0; i < n; ++i)
      for (uint32_t k = 0; k < 10; ++k)
        if (names[i] && f->at[k].kind == kind && f->at[k].name == names[i]) __builtin_memset(&f->at[k], 0, sizeof f->at[k]);
  }
  if (kind != 1) return;
  /* (a deleted texture leaves the units it is bound to, and its name is nobody's kind any more) */
  for (int32_t i = 0; i < n; ++i) {
    if (!names[i] || names[i] >= GLTRACK_NAMES) continue;
    t->tex_kind[names[i]] = 0;
    t->tex_made[names[i] / 32] &= ~(1u << (names[i] % 32));
    for (uint32_t u = 0; u < GLTRACK_UNITS; ++u)
      for (uint32_t k = 0; k < GLTRACK_TEX_KINDS; ++k)
        if (t->tex_bound[u][k] == names[i]) t->tex_bound[u][k] = 0;
  }
}
/* glPopAttrib: it may put back draw buffers, read buffers and texture parameters the library did not see saved. */
static inline void gl_track_pop_attrib(void) {
  GlTrack *t = gl_track_current();
  if (!t) return;
  ++t->epoch;
  t->tex_off = 1;      /* (the texture bindings and the active unit too) */
  GlTrackFbo *f = gl_track_fbo(t, t->draw_framebuffer);
  if (f) f->unknown = 1;
  f = gl_track_fbo(t, t->read_framebuffer);
  if (f) f->unknown = 1;
}
/* glTexParameteri / f: the levels a texture has decide whether an attached level is there. */
static inline void gl_track_tex_parameter(uint32_t name) {
  if (name == 0x813Cu /* GL_TEXTURE_BASE_LEVEL */ || name == 0x813Du /* GL_TEXTURE_MAX_LEVEL */) gl_track_epoch();
}
static inline GlTrackFbo *gl_track_status_fbo(GlTrack *t, uint32_t target) {
  if (!t || t->unknown || t->status_off) return 0;
  GlTrackFbo *f = gl_track_fbo_of(t, target);
  return f && !f->unknown ? f : 0;
}
/* The remembered status of the framebuffer object bound to `target` as it is set up now: into *status and 1; 0: the kernel is asked. */
static inline int gl_track_status_get(uint32_t target, uint32_t *status) {
  GlTrack *t = gl_track_current();
  const GlTrackFbo *f = gl_track_status_fbo(t, target);
  if (!f) return 0;
  for (uint32_t i = 0; i < GLTRACK_STATUSES; ++i) {
    const GlTrackStatus *s = &t->statuses[i];
    if (s->status && s->epoch == t->epoch && s->fbo.name == f->name && __builtin_memcmp(&s->fbo, f, sizeof *f) == 0) {
      *status = s->status;
      return 1;
    }
  }
  return 0;
}
/* ... and what the kernel answered, to remember (0: an error, not a status). */
static inline void gl_track_status_put(uint32_t target, uint32_t status) {
  GlTrack *t = gl_track_current();
  const GlTrackFbo *f = gl_track_status_fbo(t, target);
  if (!f || !status) return;
  GlTrackStatus *s = &t->statuses[t->status_next++ % GLTRACK_STATUSES];
  s->epoch = t->epoch;
  s->status = status;
  s->fbo = *f;
}
/* ---- Buffers mapped for writing. A program that fills its dynamic vertex buffers through glMapBufferRange maps and unmaps dozens of times a frame, and
 * each map answered by the kernel waits for all that is queued. A mapping for writing only - no reading, not persistent, without explicit flushes - of the
 * buffer bound to GL_ARRAY_BUFFER or GL_ELEMENT_ARRAY_BUFFER is the library's own: it hands out a pointer into its copy of the buffer (GlTrackBuffer; made
 * when the buffer is first mapped so: the size asked of the kernel once, and the bytes too unless the mapping invalidates the buffer), and unmapping queues the
 * mapped range as a glBufferSubData. The bytes the program does not write are what the buffer held, as OpenGL has it - the copy holds them.
 * The copy stays right because everything that writes the buffer is seen: glBufferSubData goes into the copy as well; glBufferData, glBufferStorage, a
 * kernel mapping, glCopyBufferSubData and the commands that name the buffer make the copy stale (it is fetched again when next needed); a buffer ever bound
 * where OpenGL writes by itself is never copied (foreign); a context that shares its objects, or whose bindings the library cannot follow, copies none. */
static inline void gl_track_buffer_stale(GlTrackBuffer *b) {
  if (b) b->valid = 0, b->mapped = 0;
}
/* A buffer whose storage is glBufferStorage's from now on (a name past the ones remembered: buffers are not followed any more). */
static inline void gl_track_buffer_fixed(GlTrack *t, uint32_t name) {
  if (name && name < GLTRACK_NAMES) t->buffer_fixed[name / 32] |= 1u << (name % 32);
  else if (name) t->maps_off = 1;
}
/* glBufferStorage (by target): the buffer is another size, with other bytes, and keeps that storage. */
static inline void gl_track_buffer_define(uint32_t target) {
  GlTrack *t = gl_track_current();
  if (t) gl_track_buffer_fixed(t, gl_track_bound(t, target));
  GlTrackBuffer *b = t ? gl_track_buffer(t, gl_track_bound(t, target), 0) : 0;
  if (!b) return;
  gl_client_free(b->data);
  b->data = 0;
  b->size = 0;
  gl_track_buffer_stale(b);
}
/* glBufferData: the same - but a program that gives its buffer new storage before it fills it (every frame, so the device need not wait for the draws of
 * the old) says the size and the bytes here, and the copy is made from them: the next mapping asks the kernel nothing. Only where the call cannot fail but
 * for memory: a size the copy takes, a usage OpenGL has and a buffer whose storage glBufferStorage did not fix (a refused call leaves the buffer as it
 * was, which the copy would then not be). */
static inline void gl_track_buffer_data(uint32_t target, int64_t size, const void *data, uint32_t usage) {
  GlTrack *t = gl_track_current();
  GlTrackBuffer *b = t ? gl_track_buffer(t, gl_track_bound(t, target), 0) : 0;
  if (!b) return;
  const int known = usage >= 0x88E0u && usage <= 0x88EAu && usage != 0x88E3u && usage != 0x88E7u &&      /* GL_STREAM_DRAW ... GL_DYNAMIC_COPY */
                    !gl_track_made_bit(t->buffer_fixed, b->name);
  const uint8_t *from = (const uint8_t *)data;
  /* (the bytes may be the copy's own - a program may hand back what it was given: copied before the copy goes) */
  uint8_t *fresh = known && !b->foreign && !t->maps_off && size > 0 && (uint64_t)size <= GLTRACK_COPY_BYTES ? (uint8_t *)gl_client_alloc((uint64_t)size) : 0;
  if (fresh && from) __builtin_memcpy(fresh, from, (size_t)size);
  gl_client_free(b->data);
  b->data = fresh;
  b->size = fresh ? (uint64_t)size : 0;
  b->mapped = 0;
  b->valid = fresh != 0;      /* (without bytes given the buffer's are undefined: the copy's zeros are as good as any) */
}
/* A command that names the buffer it writes or maps (glNamedBufferData ... glMapNamedBuffer, glCopyNamedBufferSubData's write buffer). */
static inline void gl_track_buffer_named(uint32_t name) {
  GlTrack *t = gl_track_current();
  if (t) gl_track_buffer_fixed(t, name);      /* (glNamedBufferStorage is one of them: taken as fixed whichever it was - the kernel is then asked) */
  GlTrackBuffer *b = t ? gl_track_buffer(t, name, 0) : 0;
  if (!b) return;
  gl_client_free(b->data);
  b->data = 0;
  b->size = 0;
  gl_track_buffer_stale(b);
}
/* glCopyBufferSubData: the buffer bound to its write target changed. */
static inline void gl_track_buffer_target(uint32_t target) {
  GlTrack *t = gl_track_current();
  if (t) gl_track_buffer_stale(gl_track_buffer(t, gl_track_bound(t, target), 0));
}
/* glBufferSubData: the bytes go into the copy too (the queued write of an unmapped range is the copy's own bytes: nothing to do). */
static inline void gl_track_buffer_write(uint32_t target, int64_t offset, int64_t size, const void *data) {
  GlTrack *t = gl_track_current();
  GlTrackBuffer *b = t ? gl_track_buffer(t, gl_track_bound(t, target), 0) : 0;
  if (!b || !b->data || !b->valid) return;
  const uint8_t *from = (const uint8_t *)data;
  if (from >= b->data && from < b->data + b->size) return;
  if (!from || offset < 0 || size < 0 || (uint64_t)offset > b->size || (uint64_t)size > b->size - (uint64_t)offset) {
    b->valid = 0;      /* (a write OpenGL refuses, or one this cannot follow) */
    return;
  }
  __builtin_memcpy(b->data + offset, from, (size_t)size);
}
/* glMapBufferRange (length below 0: glMapBuffer for writing - the whole buffer): the pointer of a mapping the library does itself, or NULL: the kernel maps. */
static inline void *gl_track_map_range(uint32_t target, int64_t offset, int64_t length, uint32_t access) {
  GlTrack *t = gl_track_current();
  if (access & 0x0040u) gl_track_unknown();      /* (GL_MAP_PERSISTENT_BIT: the program's memory that draws read while it is mapped) */
  if (!t) return 0;
  GlTrackBuffer *b = (target == 0x8892u || target == 0x8893u) && !t->unknown && !t->maps_off ? gl_track_buffer(t, gl_track_bound(t, target), 1) : 0;
  /* write only, and nothing that needs the kernel to see the mapping: GL_MAP_READ_BIT 1, FLUSH_EXPLICIT 0x10, PERSISTENT 0x40, COHERENT 0x80 */
  int own = b && !t->maps_off && !b->foreign && !b->mapped && (access & 0x0002u) && !(access & 0x00D1u) && offset >= 0 && length != 0;
  if (own && !b->data) {
    GLint size = 0;
    glGetBufferParameteriv(target, 0x8764u /* GL_BUFFER_SIZE */, &size);
    if (size > 0 && (uint32_t)size <= GLTRACK_COPY_BYTES) b->data = (uint8_t *)gl_client_alloc((uint64_t)size);
    b->size = b->data ? (uint64_t)size : 0;
    b->valid = 0;
    own = b->data != 0;
  }
  if (own && length < 0) length = (int64_t)b->size - offset;
  if (own && ((uint64_t)offset > b->size || length <= 0 || (uint64_t)length > b->size - (uint64_t)offset)) own = 0;      /* (a range OpenGL refuses) */
  if (own && !b->valid) {
    /* (the buffer's bytes - or, for a mapping that gives the whole buffer up, GL_MAP_INVALIDATE_BUFFER_BIT, whatever the copy holds: they are undefined) */
    if (!(access & 0x0008u)) glGetBufferSubData(target, 0, (GLsizeiptr)b->size, b->data);
    b->valid = 1;
  }
  if (!own) {
    /* (the kernel maps: what the program writes there the copy does not have) */
    gl_track_buffer_stale(gl_track_buffer(t, gl_track_bound(t, target), 0));
    return 0;
  }
  b->mapped = 1;
  b->map_offset = (uint64_t)offset;
  b->map_length = (uint64_t)length;
  b->map_access = access;
  return b->data + offset;
}
/* glMapBuffer: GL_WRITE_ONLY is a mapping of the whole buffer for writing. */
static inline void *gl_track_map_whole(uint32_t target, uint32_t access) {
  if (access == 0x88B9u /* GL_WRITE_ONLY */) return gl_track_map_range(target, 0, -1, 0x0002u);
  GlTrack *t = gl_track_current();
  if (t) gl_track_buffer_stale(gl_track_buffer(t, gl_track_bound(t, target), 0));
  return 0;
}
/* glUnmapBuffer: 1 when the mapping was the library's (the mapped range is queued as the buffer's new bytes); 0: the kernel unmaps. */
static inline int gl_track_unmap(uint32_t target) {
  GlTrack *t = gl_track_current();
  GlTrackBuffer *b = t ? gl_track_buffer(t, gl_track_bound(t, target), 0) : 0;
  if (!b || !b->mapped) return 0;
  b->mapped = 0;
  glBufferSubData(target, (GLintptr)b->map_offset, (GLsizeiptr)b->map_length, b->data + b->map_offset);
  return 1;
}
/* glUnmapNamedBuffer of a buffer the library mapped (through its target). */
static inline int gl_track_unmap_named(uint32_t name) {
  GlTrack *t = gl_track_current();
  GlTrackBuffer *b = t ? gl_track_buffer(t, name, 0) : 0;
  if (!b || !b->mapped) return 0;
  b->mapped = 0;
  glNamedBufferSubData(name, (GLintptr)b->map_offset, (GLsizeiptr)b->map_length, b->data + b->map_offset);
  return 1;
}
/* What glGetBufferParameteriv says of a mapping while the library holds it (the kernel knows of none): 1 and the value, or 0: the kernel answers. */
static inline int gl_track_buffer_parameter(uint32_t target, uint32_t name, int64_t *value) {
  GlTrack *t = gl_track_current();
  const GlTrackBuffer *b = t ? gl_track_buffer(t, gl_track_bound(t, target), 0) : 0;
  if (!b || !b->mapped) return 0;
  switch (name) {
    case 0x88BCu: *value = 1; return 1;                              /* GL_BUFFER_MAPPED */
    case 0x88BBu: *value = 0x88B9; return 1;                         /* GL_BUFFER_ACCESS: GL_WRITE_ONLY */
    case 0x911Fu: *value = (int64_t)b->map_access; return 1;         /* GL_BUFFER_ACCESS_FLAGS */
    case 0x9121u: *value = (int64_t)b->map_offset; return 1;         /* GL_BUFFER_MAP_OFFSET */
    case 0x9120u: *value = (int64_t)b->map_length; return 1;         /* GL_BUFFER_MAP_LENGTH */
    default: return 0;
  }
}
/* ... and glGetBufferPointerv (GL_BUFFER_MAP_POINTER). */
static inline int gl_track_buffer_pointer(uint32_t target, void **pointer) {
  GlTrack *t = gl_track_current();
  const GlTrackBuffer *b = t ? gl_track_buffer(t, gl_track_bound(t, target), 0) : 0;
  if (!b || !b->mapped) return 0;
  *pointer = b->data + b->map_offset;
  return 1;
}
/* glMapNamedBufferRange: a persistent mapping (GL_MAP_PERSISTENT_BIT) is the program's memory that draws read while it is mapped. */
static inline void gl_track_map(uint32_t access) {
  if (access & 0x0040u) gl_track_unknown();
}
/* Whether a draw may wait in the stream: nothing of the program's memory is read when it runs. `indexed`: its indices are the element array buffer's. */
static inline int gl_track_draw_waits(int indexed) {
  GlTrack *t = gl_track_current();
  if (!t || t->unknown || t->client_arrays) return 0;
  if (!indexed) return 1;
  const uint32_t *element = gl_track_element_of(t, t->vao, 0);
  return element && *element;
}

static inline uint32_t *gl_stream_begin(uint32_t op, uint32_t words) {
  GlStream *s = gl_stream_current();
  if (s->used + words > GL_STREAM_WORDS) {
    gl_stream_submit_queued(s->words, s->used);
    s->used = 0;
    s->kept_used = 0;
  }
  uint32_t *at = &s->words[s->used];
  at[0] = op | words << 16;
  return at;
}
static inline void gl_stream_end(uint32_t words) {
  GlStream *s = gl_stream_current();
  s->used += words;
  if (s->handover && s->used >= s->handover) {
    gl_stream_submit_queued(s->words, s->used);
    s->used = 0;
    s->kept_used = 0;
  }
}
static inline uint64_t gl_stream_sync(uint32_t words) {
  GlStream *s = gl_stream_current();
  s->used += words;
  const uint64_t r = gl_stream_submit(s->words, s->used);
  s->used = 0;
  s->kept_used = 0;
  return r;
}
/* Sends what is queued (before the thread's context changes, a swap, a flush). */
static inline void gl_stream_flush(void) {
  GlStream *s = gl_stream_current();
  if (s->used) gl_stream_submit_queued(s->words, s->used);
  s->used = 0;
  s->kept_used = 0;
}
/* A copy of `bytes` bytes at `data` that stays as it is until the stream is next submitted, for a command of `words` words that is about to be queued: where the
 * copy is, or NULL when it cannot be kept (no data, or more than the library keeps) - the command is then sent at once with the program's own pointer. What is
 * queued is submitted first when the copy or the command would not fit, so that the command and its copy go in the same submission. */
static inline const void *gl_stream_keep(const void *data, uint64_t bytes, uint32_t words) {
  GlStream *s = gl_stream_current();
  if (!data || bytes == 0 || bytes > GL_KEPT_BYTES) return 0;
  const uint32_t rounded = ((uint32_t)bytes + 7u) & ~7u;
  if (rounded > GL_KEPT_BYTES - s->kept_used || s->used + words > GL_STREAM_WORDS) gl_stream_flush();
  uint8_t *at = &s->kept[s->kept_used];
  __builtin_memcpy(at, data, (size_t)bytes);
  s->kept_used += rounded;
  return at;
}
static inline uint32_t gl_stream_f32(float f) {
  union { float f; uint32_t u; } v;
  v.f = f;
  return v.u;
}
static inline void gl_stream_u64(uint32_t *at, uint64_t v) { at[0] = (uint32_t)v; at[1] = (uint32_t)(v >> 32); }
static inline void gl_stream_f64(uint32_t *at, double d) {
  union { double d; uint64_t u; } v;
  v.d = d;
  gl_stream_u64(at, v.u);
}
/* An array of a size the registry fixes: its bytes, rounded up to words (the tail of the last word is zero). */
static inline void gl_stream_copy(uint32_t *at, const void *from, uint32_t bytes) {
  const unsigned char *p = (const unsigned char *)from;
  uint32_t i;
  for (i = 0; i < (bytes + 3) / 4; ++i) at[i] = 0;
  for (i = 0; i < bytes; ++i) at[i / 4] |= (uint32_t)p[i] << (8 * (i % 4));
}

#endif
